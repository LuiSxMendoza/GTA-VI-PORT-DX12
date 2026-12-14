// ============================================================================
//  Mendoza | GTA VI — Discord Rich Presence (asynchronous IPC implementation)
//
//  Wire protocol (identical to discord-rpc / discord-game-sdk IPC transport):
//    pipe   : \\.\pipe\discord-ipc-0 .. discord-ipc-9
//    frame  : [uint32 opcode][uint32 length][UTF-8 JSON payload]
//    opcode : 0 HANDSHAKE, 1 FRAME, 2 CLOSE, 3 PING, 4 PONG
//
//  Threading model:
//    * One background thread (BELOW_NORMAL priority) owns the pipe.
//    * Every 250 ms it calls discord_update_state(), which samples counters
//      that the render thread already maintains (no new hooks on PresentX).
//    * SET_ACTIVITY is rate-limited (Discord allows 5 updates / 20 s):
//        - phase change  → sent after >= 4 s since the previous update
//        - telemetry-only → sent after >= 15 s
//    * No Discord → CreateFileW fails instantly → retry every 15 s, silently.
// ============================================================================

#include "discord_rich_presence.h"
#include "runtime_config.h"

#include "../gpu_dx12/d3d12_device_dx12.h"
#include "../audio/xaudio2_shim.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>

// ════════════════════════════════════════════════════════════════════════════
//  ▼▼▼  CONFIGURACIÓN EDITABLE (también sobrescribible en config.local.json) ▼▼▼
// ════════════════════════════════════════════════════════════════════════════
namespace mendoza::os::discord_defaults {
// Application ID del Discord Developer Portal (pegar aquí o en
// config.local.json → "discord_client_id"). Vacío = Rich Presence en espera.
inline constexpr const char* kClientId        = "";
inline constexpr const char* kDetails         = "Mendoza | GTA VI";
// Claves de assets subidos en Developer Portal → Rich Presence → Art Assets
//   "mendoza_logo" → Logo M      (assets/mendoza_discord.png)
//   "game_logo"    → Logo Secundario
inline constexpr const char* kLargeImage      = "mendoza_logo";
inline constexpr const char* kLargeText       = "Mendoza | GTA VI — Xbox Series → PC (DX12.X → DirectX 12)";
inline constexpr const char* kSmallImage      = "game_logo";
inline constexpr const char* kSmallTextPrefix = "DirectX 12";
// Textos de cada fase
inline constexpr const char* kStateLoading    = "Cargando el launcher";
inline constexpr const char* kStateProfile    = "Selector de Perfil";
inline constexpr const char* kStateCinematic  = "Cinemática Inicial";
inline constexpr const char* kStatePlaying    = "Jugando / En el menú";
} // namespace mendoza::os::discord_defaults
// ════════════════════════════════════════════════════════════════════════════

namespace mendoza::os {

namespace {

using Clock = std::chrono::steady_clock;

constexpr DWORD    kPollIntervalMs        = 250;
constexpr auto     kReconnectInterval     = std::chrono::seconds(15);
constexpr auto     kBadClientBackoff      = std::chrono::seconds(120);
constexpr auto     kMinPhaseUpdateGap     = std::chrono::seconds(4);
constexpr auto     kMinTelemetryUpdateGap = std::chrono::seconds(15);
constexpr uint32_t kMaxFrameBytes         = 64u * 1024u;
constexpr size_t   kPeakWindowSamples     = 8;  // 8 x 250 ms = 2 s

enum Opcode : uint32_t { kHandshake = 0, kFrame = 1, kClose = 2, kPing = 3, kPong = 4 };

// ── Shared state ───────────────────────────────────────────────────────────
DiscordPresenceConfig g_cfg;                 // written once before thread start
HANDLE                g_thread     = nullptr;
HANDLE                g_stop_event = nullptr;
HANDLE                g_done_event = nullptr;
std::atomic<bool>     g_started{false};
int64_t               g_start_unix = 0;      // activity start (elapsed timer)

struct DesiredActivity {
    DiscordPhase phase = DiscordPhase::LoadingLauncher;
    std::string  state;
    std::string  small_text;
};
std::mutex       g_desired_mutex;
DesiredActivity  g_desired;
std::atomic<uint64_t> g_desired_seq{0};

// Sampler state (protected by try_lock → never blocks a foreign caller)
std::mutex                              g_sampler_mutex;
std::array<uint64_t, kPeakWindowSamples> g_draw_window{};
size_t                                   g_draw_window_pos = 0;
DiscordPhase                             g_phase = DiscordPhase::LoadingLauncher;
uint64_t                                 g_cinematic_frame = 0;
uint64_t                                 g_last_audio_count = 0;
Clock::time_point                        g_last_audio_tick{};

// ── Helpers ────────────────────────────────────────────────────────────────
std::string json_escape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (unsigned char c : in) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04X", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));  // UTF-8 passthrough
                }
        }
    }
    return out;
}

bool is_valid_client_id(const std::string& id) {
    if (id.size() < 15 || id.size() > 24) return false;
    bool non_zero = false;
    for (char c : id) {
        if (c < '0' || c > '9') return false;
        if (c != '0') non_zero = true;
    }
    return non_zero;
}

std::string env_string(const char* name) {
    char buf[256]{};
    const DWORD n = GetEnvironmentVariableA(name, buf, sizeof(buf));
    return (n > 0 && n < sizeof(buf)) ? std::string(buf, n) : std::string{};
}

// ── IPC connection ─────────────────────────────────────────────────────────
class DiscordIpc {
public:
    ~DiscordIpc() { close(); }

    [[nodiscard]] bool connected() const { return pipe_ != INVALID_HANDLE_VALUE; }

    bool open_pipe() {
        for (int i = 0; i < 10; ++i) {
            wchar_t name[64];
            std::swprintf(name, 64, L"\\\\.\\pipe\\discord-ipc-%d", i);
            HANDLE h = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                   OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                pipe_ = h;
                pipe_index_ = i;
                return true;
            }
            // ERROR_FILE_NOT_FOUND (no Discord) / ERROR_PIPE_BUSY → next index
        }
        return false;
    }

    void close() {
        if (pipe_ != INVALID_HANDLE_VALUE) {
            CloseHandle(pipe_);
            pipe_ = INVALID_HANDLE_VALUE;
        }
        ready_ = false;
    }

    bool write_frame(uint32_t opcode, const std::string& json) {
        if (!connected()) return false;
        std::vector<char> buf(8 + json.size());
        const uint32_t len = static_cast<uint32_t>(json.size());
        std::memcpy(buf.data(), &opcode, 4);
        std::memcpy(buf.data() + 4, &len, 4);
        if (!json.empty()) std::memcpy(buf.data() + 8, json.data(), json.size());
        DWORD written = 0;
        if (!WriteFile(pipe_, buf.data(), static_cast<DWORD>(buf.size()), &written, nullptr) ||
            written != buf.size()) {
            close();
            return false;
        }
        return true;
    }

    /// Non-blocking: reads one complete frame if fully buffered.
    /// Returns 1 = frame read, 0 = nothing available, -1 = connection lost.
    int try_read_frame(uint32_t& opcode, std::string& payload) {
        if (!connected()) return -1;
        uint8_t hdr[8]{};
        DWORD peeked = 0, avail = 0;
        if (!PeekNamedPipe(pipe_, hdr, sizeof(hdr), &peeked, &avail, nullptr)) {
            close();
            return -1;
        }
        if (peeked < 8) return 0;
        uint32_t len = 0;
        std::memcpy(&opcode, hdr, 4);
        std::memcpy(&len, hdr + 4, 4);
        if (len > kMaxFrameBytes) { close(); return -1; }
        if (avail < 8u + len) return 0;

        std::vector<char> buf(8 + len);
        DWORD got = 0;
        if (!ReadFile(pipe_, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr) ||
            got != buf.size()) {
            close();
            return -1;
        }
        payload.assign(buf.data() + 8, len);
        return 1;
    }

    bool ready_ = false;
    int  pipe_index_ = -1;

private:
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
};

const char* phase_state_text(DiscordPhase p) {
    using namespace discord_defaults;
    switch (p) {
        case DiscordPhase::LoadingLauncher: return kStateLoading;
        case DiscordPhase::ProfileSelector: return kStateProfile;
        case DiscordPhase::IntroCinematic:  return kStateCinematic;
        case DiscordPhase::PlayingMenu:     return kStatePlaying;
    }
    return kStateLoading;
}

std::string build_small_text(DiscordPhase phase, const DiscordGameSample& s) {
    char buf[128];
    if (phase == DiscordPhase::LoadingLauncher || s.frame == 0) {
        std::snprintf(buf, sizeof(buf), "%s · traduciendo DX12.X → DX12…",
                      g_cfg.small_text_prefix.c_str());
    } else {
        // FPS rounded to 5 → avoids pointless telemetry churn
        const int fps5 = static_cast<int>((s.fps + 2.5f) / 5.0f) * 5;
        const char* res = (s.bb_width >= 3840) ? "4K → 720p crisp"
                        : (s.bb_width >= 1920) ? "1080p" : "dynamic res";
        std::snprintf(buf, sizeof(buf), "%s · %s · ~%d FPS",
                      g_cfg.small_text_prefix.c_str(), res, fps5);
    }
    return buf;
}

std::string build_set_activity(const DesiredActivity& a, uint64_t nonce) {
    std::string j;
    j.reserve(768);
    j += R"({"cmd":"SET_ACTIVITY","args":{"pid":)";
    j += std::to_string(GetCurrentProcessId());
    j += R"(,"activity":{"details":")" + json_escape(g_cfg.details) + "\"";
    j += R"(,"state":")" + json_escape(a.state) + "\"";
    j += R"(,"timestamps":{"start":)" + std::to_string(g_start_unix) + "}";
    j += R"(,"assets":{)";
    bool first = true;
    auto add = [&](const char* key, const std::string& v) {
        if (v.empty()) return;
        if (!first) j += ",";
        first = false;
        j += "\"";
        j += key;
        j += "\":\"" + json_escape(v) + "\"";
    };
    add("large_image", g_cfg.large_image);
    add("large_text",  g_cfg.large_text);
    add("small_image", g_cfg.small_image);
    add("small_text",  a.small_text);
    j += R"(},"instance":false}},"nonce":")" + std::to_string(nonce) + "\"}";
    return j;
}

std::string build_clear_activity(uint64_t nonce) {
    return R"({"cmd":"SET_ACTIVITY","args":{"pid":)" + std::to_string(GetCurrentProcessId()) +
           R"(},"nonce":")" + std::to_string(nonce) + "\"}";
}

bool stop_requested(DWORD wait_ms) {
    return WaitForSingleObject(g_stop_event, wait_ms) == WAIT_OBJECT_0;
}

/// Handles incoming frames (READY, PING, CLOSE, errors). Returns false when
/// the connection was closed. `bad_client` is set on an auth/close error.
bool pump_incoming(DiscordIpc& ipc, bool& bad_client) {
    for (int guard = 0; guard < 16; ++guard) {
        uint32_t op = 0;
        std::string payload;
        const int r = ipc.try_read_frame(op, payload);
        if (r < 0) return false;
        if (r == 0) return true;
        switch (op) {
            case kFrame:
                if (payload.find("\"evt\":\"READY\"") != std::string::npos) {
                    ipc.ready_ = true;
                } else if (payload.find("\"evt\":\"ERROR\"") != std::string::npos) {
                    spdlog::warn("[Discord] RPC error: {}", payload.substr(0, 256));
                }
                break;
            case kPing:
                ipc.write_frame(kPong, payload);
                break;
            case kClose:
                spdlog::warn("[Discord] Conexión cerrada por Discord: {}", payload.substr(0, 256));
                bad_client = payload.find("4000") != std::string::npos ||
                             payload.find("Invalid Client ID") != std::string::npos;
                ipc.close();
                return false;
            default:
                break;
        }
    }
    return true;
}

bool connect_and_handshake(DiscordIpc& ipc, bool& bad_client) {
    if (!ipc.open_pipe()) return false;
    const std::string hs = R"({"v":1,"client_id":")" + json_escape(g_cfg.client_id) + "\"}";
    if (!ipc.write_frame(kHandshake, hs)) return false;

    // Wait (bounded, interruptible) for DISPATCH/READY
    for (int i = 0; i < 60 && !ipc.ready_; ++i) {   // 60 x 50 ms = 3 s
        if (stop_requested(50)) { ipc.close(); return false; }
        if (!pump_incoming(ipc, bad_client)) return false;
    }
    if (!ipc.ready_) {
        spdlog::warn("[Discord] Handshake sin READY en 3 s (pipe discord-ipc-{}); reintento posterior",
                     ipc.pipe_index_);
        ipc.close();
        return false;
    }
    spdlog::info("[Discord] Conectado a discord-ipc-{} (client_id={})", ipc.pipe_index_, g_cfg.client_id);
    return true;
}

void worker_body() {
    DiscordIpc ipc;
    uint64_t nonce = 1;
    uint64_t sent_seq = ~0ULL;
    DiscordPhase sent_phase = DiscordPhase::LoadingLauncher;
    bool has_sent = false;
    Clock::time_point last_send{};
    Clock::time_point next_connect = Clock::now();
    bool logged_absent = false;

    while (!stop_requested(kPollIntervalMs)) {
        discord_update_state();

        const auto now = Clock::now();
        if (!ipc.connected()) {
            if (now < next_connect) continue;
            bool bad_client = false;
            if (!connect_and_handshake(ipc, bad_client)) {
                if (bad_client) {
                    spdlog::warn("[Discord] Client ID rechazado ({}); reintento en 120 s", g_cfg.client_id);
                    next_connect = Clock::now() + kBadClientBackoff;
                } else {
                    if (!logged_absent) {
                        spdlog::info("[Discord] Discord no detectado; Rich Presence en espera (reintento cada 15 s)");
                        logged_absent = true;
                    }
                    next_connect = Clock::now() + kReconnectInterval;
                }
                continue;
            }
            logged_absent = false;
            has_sent = false;  // force immediate publish on (re)connect
        }

        bool bad_client = false;
        if (!pump_incoming(ipc, bad_client)) {
            spdlog::info("[Discord] Conexión perdida; reintentando en 15 s");
            next_connect = Clock::now() + (bad_client ? kBadClientBackoff : kReconnectInterval);
            continue;
        }

        const uint64_t seq = g_desired_seq.load(std::memory_order_acquire);
        if (has_sent && seq == sent_seq) continue;

        DesiredActivity snapshot;
        {
            std::lock_guard lk(g_desired_mutex);
            snapshot = g_desired;
        }
        const bool phase_changed = !has_sent || snapshot.phase != sent_phase;
        const auto gap = now - last_send;
        if (has_sent && phase_changed && gap < kMinPhaseUpdateGap) continue;
        if (has_sent && !phase_changed && gap < kMinTelemetryUpdateGap) continue;

        if (ipc.write_frame(kFrame, build_set_activity(snapshot, nonce++))) {
            if (phase_changed) {
                spdlog::info("[Discord] Presencia → \"{}\" | \"{}\" | {}",
                             g_cfg.details, snapshot.state, snapshot.small_text);
            }
            sent_seq   = seq;
            sent_phase = snapshot.phase;
            has_sent   = true;
            last_send  = now;
        } else {
            next_connect = Clock::now() + kReconnectInterval;
        }
    }

    if (ipc.connected()) {
        ipc.write_frame(kFrame, build_clear_activity(nonce++));
        ipc.close();
    }
}

DWORD WINAPI discord_thread_proc(LPVOID) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    SetThreadDescription(GetCurrentThread(), L"Mendoza Discord RPC");
    try {
        worker_body();
    } catch (const std::exception& e) {
        spdlog::warn("[Discord] Worker detenido por excepción: {}", e.what());
    } catch (...) {
        spdlog::warn("[Discord] Worker detenido por excepción desconocida");
    }
    SetEvent(g_done_event);
    return 0;
}

} // namespace

// ════════════════════════════════════════════════════════════════════════════
//  Public API
// ════════════════════════════════════════════════════════════════════════════

const char* discord_phase_name(DiscordPhase p) { return phase_state_text(p); }

DiscordPresenceConfig make_discord_config(const RuntimeConfig& cfg) {
    using namespace discord_defaults;
    DiscordPresenceConfig d;
    d.enabled           = cfg.discord_enabled;
    d.client_id         = !cfg.discord_client_id.empty()   ? cfg.discord_client_id   : kClientId;
    d.details           = !cfg.discord_details.empty()     ? cfg.discord_details     : kDetails;
    d.large_image       = !cfg.discord_large_image.empty() ? cfg.discord_large_image : kLargeImage;
    d.large_text        = !cfg.discord_large_text.empty()  ? cfg.discord_large_text  : kLargeText;
    d.small_image       = !cfg.discord_small_image.empty() ? cfg.discord_small_image : kSmallImage;
    d.small_text_prefix = !cfg.discord_small_text.empty()  ? cfg.discord_small_text  : kSmallTextPrefix;
    if (cfg.discord_loading_frames)       d.loading_frames       = cfg.discord_loading_frames;
    if (cfg.discord_cinematic_frame)      d.cinematic_min_frame  = cfg.discord_cinematic_frame;
    if (cfg.discord_cinematic_draws)      d.cinematic_min_draws  = cfg.discord_cinematic_draws;
    if (cfg.discord_playing_after_frames) d.playing_after_frames = cfg.discord_playing_after_frames;

    // Environment overrides (handy for automated test runs)
    if (auto v = env_string("MENDOZA_DISCORD"); !v.empty()) d.enabled = (v[0] != '0');
    if (auto v = env_string("MENDOZA_DISCORD_CLIENT_ID"); !v.empty()) d.client_id = v;
    return d;
}

DiscordPhase discord_classify_phase(const DiscordPresenceConfig& cfg,
                                    const DiscordGameSample& s,
                                    DiscordPhase previous,
                                    uint64_t& cinematic_frame) {
    DiscordPhase computed;
    if (s.frame <= cfg.loading_frames) {
        computed = DiscordPhase::LoadingLauncher;
    } else {
        if (cinematic_frame == 0 && s.frame > cfg.cinematic_min_frame &&
            s.peak_draws >= cfg.cinematic_min_draws && s.audio_active) {
            cinematic_frame = s.frame;
        }
        if (cinematic_frame != 0) {
            const bool playing = s.frame >= cinematic_frame + cfg.playing_after_frames ||
                                 s.peak_draws >= cfg.playing_min_draws;
            computed = playing ? DiscordPhase::PlayingMenu : DiscordPhase::IntroCinematic;
        } else {
            computed = DiscordPhase::ProfileSelector;
        }
    }
    // Monotonic progression: never regress (e.g. a light loading frame
    // during the cinematic must not flip the status back to the selector).
    return (std::max)(computed, previous);
}

void discord_update_state() {
    if (!g_started.load(std::memory_order_acquire)) return;
    std::unique_lock lk(g_sampler_mutex, std::try_to_lock);
    if (!lk.owns_lock()) return;   // another caller is sampling → never block

    const auto st = gpu::get_d3d12_frame_stats();

    g_draw_window[g_draw_window_pos++ % kPeakWindowSamples] = st.draw_calls_last_frame;
    const uint64_t peak = *std::max_element(g_draw_window.begin(), g_draw_window.end());

    // Audio "active": XAudio2/miniaudio engine up and ACP/DSP commands flowing
    // (or simply the engine running, since stubs may not submit commands yet).
    const auto now = Clock::now();
    const uint64_t audio_cmds = audio::audio_command_count();
    if (audio_cmds != g_last_audio_count) {
        g_last_audio_count = audio_cmds;
        g_last_audio_tick = now;
    }
    const bool engine_up = audio::XAudio2Shim::instance().is_initialized();
    const bool audio_active = engine_up || (now - g_last_audio_tick) < std::chrono::seconds(5);

    DiscordGameSample s;
    s.frame        = st.present_count;
    s.peak_draws   = peak;
    s.fps          = st.present_fps;
    s.audio_active = audio_active;
    s.bb_width     = st.backbuffer_width;
    s.bb_height    = st.backbuffer_height;

    const DiscordPhase prev = g_phase;
    g_phase = discord_classify_phase(g_cfg, s, prev, g_cinematic_frame);
    if (g_phase != prev) {
        spdlog::info("[Discord] Fase {} → {} (frame={}, peak_draws={}, audio={}, fps={:.1f})",
                     phase_state_text(prev), phase_state_text(g_phase),
                     s.frame, peak, audio_active, s.fps);
    }

    DesiredActivity next;
    next.phase      = g_phase;
    next.state      = phase_state_text(g_phase);
    next.small_text = build_small_text(g_phase, s);

    std::lock_guard dl(g_desired_mutex);
    if (next.phase != g_desired.phase || next.state != g_desired.state ||
        next.small_text != g_desired.small_text) {
        g_desired = std::move(next);
        g_desired_seq.fetch_add(1, std::memory_order_release);
    }
}

bool discord_initialize(const DiscordPresenceConfig& cfg) {
    if (g_started.load()) return true;
    if (!cfg.enabled) {
        spdlog::info("[Discord] Rich Presence deshabilitado (config/env)");
        return false;
    }
    if (!is_valid_client_id(cfg.client_id)) {
        spdlog::info("[Discord] Client ID no configurado (\"discord_client_id\" en config.local.json "
                     "o kClientId en discord_rich_presence.cpp); Rich Presence en espera");
        return false;
    }

    g_cfg = cfg;
    g_start_unix = static_cast<int64_t>(std::time(nullptr));
    {
        std::lock_guard dl(g_desired_mutex);
        g_desired.phase = DiscordPhase::LoadingLauncher;
        g_desired.state = phase_state_text(DiscordPhase::LoadingLauncher);
        g_desired.small_text = cfg.small_text_prefix + " · traduciendo DX12.X → DX12…";
        g_desired_seq.fetch_add(1, std::memory_order_release);
    }

    g_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_done_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_stop_event || !g_done_event) {
        spdlog::warn("[Discord] CreateEvent falló ({}); Rich Presence deshabilitado", GetLastError());
        return false;
    }
    g_started.store(true, std::memory_order_release);
    // CreateThread from DllMain is legal as long as we never wait on it here.
    g_thread = CreateThread(nullptr, 64 * 1024, &discord_thread_proc, nullptr,
                            STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!g_thread) {
        g_started.store(false);
        spdlog::warn("[Discord] CreateThread falló ({}); Rich Presence deshabilitado", GetLastError());
        return false;
    }
    spdlog::info("[Discord] Rich Presence asíncrono iniciado (large=\"{}\", small=\"{}\", details=\"{}\")",
                 g_cfg.large_image, g_cfg.small_image, g_cfg.details);
    return true;
}

void discord_shutdown(bool process_exit) {
    if (!g_started.exchange(false)) return;
    if (g_stop_event) SetEvent(g_stop_event);
    if (process_exit) {
        // Threads are already terminated by the OS; Discord clears the
        // activity automatically when the pipe handle is closed.
        return;
    }
    if (g_thread) {
        CancelSynchronousIo(g_thread);       // unblock a stuck WriteFile, if any
        WaitForSingleObject(g_done_event, 1500);
        CloseHandle(g_thread);
        g_thread = nullptr;
    }
}

} // namespace mendoza::os
