#pragma once
// ============================================================================
//  Mendoza | GTA VI — Discord Rich Presence (asynchronous, IPC named pipe)
//
//  Implements the official Discord RPC IPC wire protocol (the same one used by
//  discord-rpc / discord-game-sdk) directly over \\.\pipe\discord-ipc-N, so no
//  extra DLL or vcpkg port is required. All I/O happens on a dedicated
//  low-priority background thread: the render / submit / PresentX path is
//  never touched, locked or blocked.
//
//  If Discord is not running (or the Client ID is not configured) the module
//  silently stays idle and retries periodically — no exceptions, no crashes.
// ============================================================================

#include <cstdint>
#include <string>

namespace mendoza::os {

struct RuntimeConfig;

/// Live game phases reported to Discord (monotonic, except at boot).
enum class DiscordPhase : uint8_t {
    LoadingLauncher = 0,  // frame 0..N, configuring resources
    ProfileSelector,      // "SELECTOR DE PERFIL" (sign-in widget)
    IntroCinematic,       // frame > 1200 with draws >= 16 and audio active
    PlayingMenu,          // later loading stages / front-end / in-game
};

struct DiscordPresenceConfig {
    bool        enabled = true;
    std::string client_id;          // Discord Developer Portal "Application ID"
    std::string details;            // first line   (e.g. "Mendoza | GTA VI")
    std::string large_image;        // asset key    (e.g. "mendoza_logo")
    std::string large_text;         // hover text of the large image
    std::string small_image;        // asset key    (e.g. "game_logo")
    std::string small_text_prefix;  // prefix of the dynamic small-image tooltip

    // Phase heuristics (frames are PresentX counts)
    uint64_t loading_frames         = 100;   // <= N  → "Cargando el launcher"
    uint64_t cinematic_min_frame    = 1200;  // >  N  + draws + audio → cinemática
    uint64_t cinematic_min_draws    = 16;
    uint64_t playing_after_frames   = 1800;  // frames after cinematic → "Jugando"
    uint64_t playing_min_draws      = 64;    // or a heavy frame → "Jugando"
};

/// Snapshot of the game state used to derive the phase (pure input).
struct DiscordGameSample {
    uint64_t frame        = 0;     // PresentX count
    uint64_t peak_draws   = 0;     // max draws/frame over the recent window
    float    fps          = 0.0f;
    bool     audio_active = false;
    uint32_t bb_width     = 0;
    uint32_t bb_height    = 0;
};

/// Build the configuration from defaults (top of discord_rich_presence.cpp)
/// overridden by config.local.json values and MENDOZA_DISCORD* env vars.
DiscordPresenceConfig make_discord_config(const RuntimeConfig& cfg);

/// Pure, side-effect-free phase classifier (exposed for diagnostics/tests).
/// `cinematic_frame` is in/out: frame where the cinematic was first latched.
DiscordPhase discord_classify_phase(const DiscordPresenceConfig& cfg,
                                    const DiscordGameSample& s,
                                    DiscordPhase previous,
                                    uint64_t& cinematic_frame);

const char* discord_phase_name(DiscordPhase p);

/// Spawn the background presence thread. Safe to call from DllMain
/// (never waits on the new thread). Returns false if disabled.
bool discord_initialize(const DiscordPresenceConfig& cfg);

/// Non-blocking: samples GPU/audio counters and publishes the desired
/// activity to the worker. Called internally every ~250 ms by the worker;
/// may also be called from any thread (cheap, lock-free hand-off).
void discord_update_state();

/// Stop the worker. On process exit the OS already killed the thread, so
/// nothing is waited on; otherwise waits briefly (bounded) for a clean close.
void discord_shutdown(bool process_exit);

} // namespace mendoza::os
