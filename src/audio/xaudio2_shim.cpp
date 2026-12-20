// ============================================================================
//  Mendoza | GTA VI — XAudio2 / AcpHal / chad / xapu Shims Implementation
// ============================================================================

#include "xaudio2_shim.h"
#include "bink_video_bridge.h"
#include "../hooks/hook_engine.h"
#include "../os_vfs/memory_emulation.h"

#include <xaudio2.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <spatialaudioclient.h>
#include <combaseapi.h>
#include <mmsystem.h>
#include <intrin.h>

#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#if __has_include(<opus/opus.h>)
#include <opus/opus.h>
#define MENDOZA_XAPU_HAS_OPUS 1
#elif __has_include(<opus.h>)
#include <opus.h>
#define MENDOZA_XAPU_HAS_OPUS 1
#else
#define MENDOZA_XAPU_HAS_OPUS 0
#endif

namespace mendoza::audio {

static ma_engine g_audio_engine;
static bool g_engine_valid = false;
static std::atomic<uint64_t> g_audio_cmd_count{0};

// ── High-level audio telemetry counters ────────────────────────────────────
struct AudioTelemetryCounters {
    std::atomic<uint64_t> xa2_create{0};
    std::atomic<uint64_t> xa2_sys_create{0};
    std::atomic<uint64_t> xa2_sys_create_ver{0};
    std::atomic<uint64_t> xa2_sys_create_sh{0};
    std::atomic<uint64_t> wasapi_clients{0};
    std::atomic<uint64_t> wasapi_start{0};
    std::atomic<uint64_t> wasapi_stop{0};
    std::atomic<uint64_t> wasapi_reset{0};
    std::atomic<uint64_t> wasapi_rel_win{0};
    std::atomic<uint64_t> wasapi_frm_win{0};
    std::atomic<uint64_t> wasapi_aud_win{0};
    std::atomic<uint64_t> wasapi_sil_win{0};
    std::atomic<uint64_t> wasapi_silflag_win{0};
    std::atomic<uint64_t> wasapi_noinfo_win{0};
    std::atomic<uint32_t> wasapi_peak_x1000_win{0};
    std::atomic<uint64_t> waveout_open{0};
    std::atomic<uint64_t> waveout_write{0};
    std::atomic<uint64_t> xa2_master_create{0};
    std::atomic<uint64_t> xa2_submix_create{0};
    std::atomic<uint64_t> xa2_src_create{0};
    std::atomic<uint64_t> xa2_src_create_fail{0};
    std::atomic<uint64_t> xa2_src_destroy{0};
    std::atomic<uint64_t> xa2_src_start{0};
    std::atomic<uint64_t> xa2_src_stop{0};
    std::atomic<uint64_t> xa2_src_flush{0};
    std::atomic<uint64_t> xa2_src_discont{0};
    std::atomic<uint64_t> xa2_src_submit{0};
    std::atomic<uint64_t> xa2_src_submit_fail{0};
    std::atomic<uint64_t> xa2_src_submit_bytes{0};
    std::atomic<uint64_t> xa2_src_getstate{0};
    std::atomic<uint64_t> xa2_cb_pass{0};
    std::atomic<uint64_t> xa2_cb_buf_start{0};
    std::atomic<uint64_t> xa2_cb_buf_end{0};
    std::atomic<uint64_t> xa2_cb_stream_end{0};
    std::atomic<uint64_t> xa2_cb_loop_end{0};
    std::atomic<uint64_t> xa2_cb_err{0};
    std::atomic<uint64_t> xa2_eng_pass{0};
    std::atomic<uint64_t> xa2_eng_err{0};
    std::atomic<uint64_t> xa2_eng_start{0};
    std::atomic<uint64_t> xa2_eng_stop{0};
    std::atomic<uint64_t> acp_connect{0};
    std::atomic<uint64_t> acp_disconnect{0};
    std::atomic<uint64_t> acp_submit{0};
    std::atomic<uint64_t> acp_pop{0};
    std::atomic<uint64_t> acp_getnum{0};
    std::atomic<uint64_t> acp_hi_slots{0};
    std::atomic<uint64_t> apu_alloc{0};
    std::atomic<uint64_t> apu_free{0};
    std::atomic<uint64_t> apu_map_apu{0};
    std::atomic<uint64_t> apu_map_va{0};
    std::atomic<uint64_t> apu_valid{0};
    std::atomic<uint64_t> xdsp_connect{0};
    std::atomic<uint64_t> xdsp_activate{0};
    std::atomic<uint64_t> xdsp_submit{0};
    std::atomic<uint64_t> xapu_connect{0};
    std::atomic<uint64_t> xapu_enqueue{0};
    std::atomic<uint64_t> xapu_dequeue{0};
    std::atomic<uint64_t> xapu_get_rcnt{0};
    std::atomic<uint64_t> bink_open{0};
    std::atomic<uint64_t> bink_doframe{0};
    std::atomic<uint64_t> bink_nextframe{0};
    std::atomic<uint64_t> bink_snd_onoff{0};
    std::atomic<uint64_t> bink_snd_resync_sup{0};
    std::atomic<uint64_t> mf_startup{0};
    std::atomic<uint64_t> mf_reader{0};
    std::atomic<uint64_t> sa_streams{0};
    std::atomic<uint64_t> sa_start{0};
    std::atomic<uint64_t> sa_stop{0};
    std::atomic<uint64_t> sa_reset{0};
    std::atomic<uint64_t> sa_begin_win{0};
    std::atomic<uint64_t> sa_end_win{0};
    std::atomic<uint64_t> sa_err_win{0};
    std::atomic<uint64_t> sa_act_obj_win{0};
    std::atomic<uint64_t> sa_eos_win{0};
    std::atomic<uint64_t> sa_frm_win{0};
    std::atomic<uint64_t> sa_aud_win{0};
    std::atomic<uint64_t> sa_sil_win{0};
    std::atomic<uint32_t> sa_peak_x1000_win{0};
    std::array<std::atomic<uint64_t>, 16> acp_slot_hits{};
};

static AudioTelemetryCounters g_tel;

static std::string guid_to_str(REFGUID g) {
    char buf[48]{};
    std::snprintf(buf, sizeof(buf), "{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
                  static_cast<unsigned long>(g.Data1), g.Data2, g.Data3,
                  g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3],
                  g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
    return std::string(buf);
}

static std::string addr_to_module(const void* addr) {
    if (!addr) return "?";
    HMODULE hm = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCSTR>(addr), &hm) || !hm) {
        return "?";
    }
    char path[MAX_PATH]{};
    DWORD len = GetModuleFileNameA(hm, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return "?";
    const char* slash = std::strrchr(path, '\\');
    return slash ? std::string(slash + 1) : std::string(path);
}

static bool is_readable_memory_range(const void* ptr, size_t bytes) {
    if (!ptr || bytes == 0) return false;
    const uintptr_t start = reinterpret_cast<uintptr_t>(ptr);
    if (start < 0x10000ULL) return false;
    if (start > (std::numeric_limits<uintptr_t>::max)() - bytes) return false;
    const uintptr_t end = start + bytes;
    uintptr_t cur = start;
    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi)) == 0) return false;
        if (mbi.State != MEM_COMMIT) return false;
        const DWORD prot = mbi.Protect;
        if (prot == 0 || (prot & (PAGE_NOACCESS | PAGE_GUARD)) != 0) return false;
        const DWORD base_prot = prot & 0xFFu;
        const bool readable =
            base_prot == PAGE_READONLY ||
            base_prot == PAGE_READWRITE ||
            base_prot == PAGE_WRITECOPY ||
            base_prot == PAGE_EXECUTE_READ ||
            base_prot == PAGE_EXECUTE_READWRITE ||
            base_prot == PAGE_EXECUTE_WRITECOPY;
        if (!readable) return false;
        const uintptr_t region_end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (region_end <= cur) return false;
        cur = region_end;
    }
    return true;
}

static bool safe_read_cstr(const char* ptr, std::string& out, size_t max_len = 160) {
    out.clear();
    if (!ptr || reinterpret_cast<uintptr_t>(ptr) < 0x10000ULL) return false;
    const uintptr_t base = reinterpret_cast<uintptr_t>(ptr);
    uintptr_t verified_end = base;
    __try {
        for (size_t i = 0; i < max_len; ++i) {
            const uintptr_t cur = base + i;
            if (cur >= verified_end) {
                MEMORY_BASIC_INFORMATION mbi{};
                if (VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi)) == 0 ||
                    mbi.State != MEM_COMMIT ||
                    (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
                    out.clear();
                    return false;
                }
                const DWORD bp = mbi.Protect & 0xFFu;
                if (bp != PAGE_READONLY && bp != PAGE_READWRITE && bp != PAGE_WRITECOPY &&
                    bp != PAGE_EXECUTE_READ && bp != PAGE_EXECUTE_READWRITE && bp != PAGE_EXECUTE_WRITECOPY) {
                    out.clear();
                    return false;
                }
                verified_end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
                if (verified_end <= cur) {
                    out.clear();
                    return false;
                }
            }
            char c = ptr[i];
            if (c == '\0') return true;
            if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7E) return false;
            out.push_back(c);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out.clear();
        return false;
    }
}

static bool safe_read_u32_array(const void* ptr, uint32_t* out, size_t count) {
    if (!ptr || !out || count == 0 || reinterpret_cast<uintptr_t>(ptr) < 0x10000ULL) return false;
    if (count > ((std::numeric_limits<size_t>::max)() / sizeof(uint32_t))) return false;
    if (!is_readable_memory_range(ptr, count * sizeof(uint32_t))) return false;
    __try {
        const auto* src = static_cast<const uint32_t*>(ptr);
        for (size_t i = 0; i < count; ++i) out[i] = src[i];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ── Native XAudio2_9.dll live voice & callback observer ───────────────────
struct TrackedVoice {
    uint32_t id = 0;
    uint16_t format_tag = 0;
    uint16_t channels = 0;
    uint32_t sample_rate = 0;
    uint16_t bits_per_sample = 0;
    uint32_t create_flags = 0;
    bool     has_client_cb = false;
    std::atomic<bool>     started{false};
    std::atomic<uint32_t> submits{0};
    std::atomic<uint64_t> submit_bytes{0};
    std::atomic<uint32_t> cb_start{0};
    std::atomic<uint32_t> cb_end{0};
    std::atomic<uint32_t> cb_stream_end{0};
    std::atomic<uint32_t> cb_pass{0};
    std::atomic<uint32_t> cb_err{0};
    std::atomic<uint32_t> last_queued{0};
    std::atomic<uint64_t> last_samples{0};
    std::atomic<uint32_t> last_bytes_req{0};
    std::atomic<float>    last_volume{1.0f};
    std::atomic<double>   last_submit_t{0.0};
};

static std::chrono::steady_clock::time_point g_tel_start{};
static std::atomic<bool> g_tel_start_init{false};

static double tel_elapsed_sec() {
    if (!g_tel_start_init.load(std::memory_order_acquire)) {
        g_tel_start = std::chrono::steady_clock::now();
        g_tel_start_init.store(true, std::memory_order_release);
    }
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_tel_start).count();
}

class TelemetryVoiceCallback final : public IXAudio2VoiceCallback {
public:
    TelemetryVoiceCallback(std::shared_ptr<TrackedVoice> v, IXAudio2VoiceCallback* inner)
        : voice_(std::move(v)), inner_(inner) {}

    void STDMETHODCALLTYPE OnVoiceProcessingPassStart(UINT32 BytesRequired) override {
        g_tel.xa2_cb_pass.fetch_add(1, std::memory_order_relaxed);
        voice_->cb_pass.fetch_add(1, std::memory_order_relaxed);
        voice_->last_bytes_req.store(BytesRequired, std::memory_order_relaxed);
        if (inner_) inner_->OnVoiceProcessingPassStart(BytesRequired);
    }
    void STDMETHODCALLTYPE OnVoiceProcessingPassEnd() override {
        if (inner_) inner_->OnVoiceProcessingPassEnd();
    }
    void STDMETHODCALLTYPE OnStreamEnd() override {
        g_tel.xa2_cb_stream_end.fetch_add(1, std::memory_order_relaxed);
        const uint32_t n = voice_->cb_stream_end.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n <= 8) {
            spdlog::info("[AudioEvent] t={:.1f}s XA2::Voice#{} OnStreamEnd(#{})", tel_elapsed_sec(), voice_->id, n);
        }
        if (inner_) inner_->OnStreamEnd();
    }
    void STDMETHODCALLTYPE OnBufferStart(void* pBufferContext) override {
        g_tel.xa2_cb_buf_start.fetch_add(1, std::memory_order_relaxed);
        const uint32_t n = voice_->cb_start.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n <= 4) {
            spdlog::info("[AudioEvent] t={:.1f}s XA2::Voice#{} OnBufferStart(#{})", tel_elapsed_sec(), voice_->id, n);
        }
        if (inner_) inner_->OnBufferStart(pBufferContext);
    }
    void STDMETHODCALLTYPE OnBufferEnd(void* pBufferContext) override {
        g_tel.xa2_cb_buf_end.fetch_add(1, std::memory_order_relaxed);
        const uint32_t n = voice_->cb_end.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n <= 4) {
            spdlog::info("[AudioEvent] t={:.1f}s XA2::Voice#{} OnBufferEnd(#{})", tel_elapsed_sec(), voice_->id, n);
        }
        if (inner_) inner_->OnBufferEnd(pBufferContext);
    }
    void STDMETHODCALLTYPE OnLoopEnd(void* pBufferContext) override {
        g_tel.xa2_cb_loop_end.fetch_add(1, std::memory_order_relaxed);
        spdlog::info("[AudioEvent] t={:.1f}s XA2::Voice#{} OnLoopEnd()", tel_elapsed_sec(), voice_->id);
        if (inner_) inner_->OnLoopEnd(pBufferContext);
    }
    void STDMETHODCALLTYPE OnVoiceError(void* pBufferContext, HRESULT Error) override {
        g_tel.xa2_cb_err.fetch_add(1, std::memory_order_relaxed);
        voice_->cb_err.fetch_add(1, std::memory_order_relaxed);
        spdlog::warn("[AudioEvent] t={:.1f}s XA2::Voice#{} OnVoiceError(hr=0x{:08X})",
                     tel_elapsed_sec(), voice_->id, static_cast<uint32_t>(Error));
        if (inner_) inner_->OnVoiceError(pBufferContext, Error);
    }

private:
    std::shared_ptr<TrackedVoice> voice_;
    IXAudio2VoiceCallback* inner_ = nullptr;
};

class TelemetryEngineCallback final : public IXAudio2EngineCallback {
public:
    explicit TelemetryEngineCallback(IXAudio2EngineCallback* inner) : inner_(inner) {}

    void STDMETHODCALLTYPE OnProcessingPassStart() override {
        g_tel.xa2_eng_pass.fetch_add(1, std::memory_order_relaxed);
        if (inner_) inner_->OnProcessingPassStart();
    }
    void STDMETHODCALLTYPE OnProcessingPassEnd() override {
        if (inner_) inner_->OnProcessingPassEnd();
    }
    void STDMETHODCALLTYPE OnCriticalError(HRESULT Error) override {
        g_tel.xa2_eng_err.fetch_add(1, std::memory_order_relaxed);
        spdlog::warn("[AudioEvent] t={:.1f}s XA2::Engine OnCriticalError(hr=0x{:08X})",
                     tel_elapsed_sec(), static_cast<uint32_t>(Error));
        if (inner_) inner_->OnCriticalError(Error);
    }
    IXAudio2EngineCallback* inner() const { return inner_; }

private:
    IXAudio2EngineCallback* inner_ = nullptr;
};

static std::mutex g_xa2_mtx;
static std::atomic<uint32_t> g_next_voice_id{1};
static std::unordered_map<IXAudio2SourceVoice*, std::shared_ptr<TrackedVoice>> g_voices;
static std::unordered_map<IXAudio2SourceVoice*, std::unique_ptr<TelemetryVoiceCallback>> g_voice_cbs;
static std::unordered_map<IXAudio2EngineCallback*, std::unique_ptr<TelemetryEngineCallback>> g_eng_cbs;
static std::atomic<bool> g_xa2_vtbl_hooked{false};
static std::atomic<bool> g_src_vtbl_hooked{false};

// Originals for native XAudio2_9.dll functions and COM methods
using FnXAudio2Create = HRESULT (WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR);
using FnXAudio2CreateWithVer = HRESULT (WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR, DWORD);
using FnXAudio2CreateShared = HRESULT (WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR, uintptr_t, uintptr_t);
using FnRegCb = HRESULT (STDMETHODCALLTYPE*)(IXAudio2*, IXAudio2EngineCallback*);
using FnUnregCb = void (STDMETHODCALLTYPE*)(IXAudio2*, IXAudio2EngineCallback*);
using FnCreateSrc = HRESULT (STDMETHODCALLTYPE*)(IXAudio2*, IXAudio2SourceVoice**, const WAVEFORMATEX*, UINT32, float,
                                                 IXAudio2VoiceCallback*, const XAUDIO2_VOICE_SENDS*, const XAUDIO2_EFFECT_CHAIN*);
using FnCreateSubmix = HRESULT (STDMETHODCALLTYPE*)(IXAudio2*, IXAudio2SubmixVoice**, UINT32, UINT32, UINT32, UINT32,
                                                    const XAUDIO2_VOICE_SENDS*, const XAUDIO2_EFFECT_CHAIN*);
using FnCreateMaster = HRESULT (STDMETHODCALLTYPE*)(IXAudio2*, IXAudio2MasteringVoice**, UINT32, UINT32, UINT32, LPCWSTR,
                                                    const XAUDIO2_EFFECT_CHAIN*, AUDIO_STREAM_CATEGORY);
using FnStartEng = HRESULT (STDMETHODCALLTYPE*)(IXAudio2*);
using FnStopEng = void (STDMETHODCALLTYPE*)(IXAudio2*);

using FnVoiceSetVol = HRESULT (STDMETHODCALLTYPE*)(IXAudio2Voice*, float, UINT32);
using FnVoiceDestroy = void (STDMETHODCALLTYPE*)(IXAudio2Voice*);
using FnSrcStart = HRESULT (STDMETHODCALLTYPE*)(IXAudio2SourceVoice*, UINT32, UINT32);
using FnSrcStop = HRESULT (STDMETHODCALLTYPE*)(IXAudio2SourceVoice*, UINT32, UINT32);
using FnSrcSubmit = HRESULT (STDMETHODCALLTYPE*)(IXAudio2SourceVoice*, const XAUDIO2_BUFFER*, const XAUDIO2_BUFFER_WMA*);
using FnSrcFlush = HRESULT (STDMETHODCALLTYPE*)(IXAudio2SourceVoice*);
using FnSrcDiscont = HRESULT (STDMETHODCALLTYPE*)(IXAudio2SourceVoice*);
using FnSrcGetState = void (STDMETHODCALLTYPE*)(IXAudio2SourceVoice*, XAUDIO2_VOICE_STATE*, UINT32);

static FnXAudio2Create        g_orig_xa2_create = nullptr;
static FnXAudio2CreateWithVer g_orig_xa2_create_ver = nullptr;
static FnXAudio2CreateShared  g_orig_xa2_create_sh = nullptr;
static FnRegCb                g_orig_xa2_reg_cb = nullptr;
static FnUnregCb              g_orig_xa2_unreg_cb = nullptr;
static FnCreateSrc            g_orig_xa2_create_src = nullptr;
static FnCreateSubmix         g_orig_xa2_create_submix = nullptr;
static FnCreateMaster         g_orig_xa2_create_master = nullptr;
static FnStartEng             g_orig_xa2_start_eng = nullptr;
static FnStopEng              g_orig_xa2_stop_eng = nullptr;

static FnVoiceSetVol          g_orig_src_setvol = nullptr;
static FnVoiceDestroy         g_orig_src_destroy = nullptr;
static FnSrcStart             g_orig_src_start = nullptr;
static FnSrcStop              g_orig_src_stop = nullptr;
static FnSrcSubmit            g_orig_src_submit = nullptr;
static FnSrcFlush             g_orig_src_flush = nullptr;
static FnSrcDiscont           g_orig_src_discont = nullptr;
static FnSrcGetState          g_orig_src_getstate = nullptr;

static std::shared_ptr<TrackedVoice> find_tracked_voice(IXAudio2SourceVoice* v) {
    std::lock_guard lk(g_xa2_mtx);
    auto it = g_voices.find(v);
    return it != g_voices.end() ? it->second : nullptr;
}

static HRESULT STDMETHODCALLTYPE Hooked_SrcSetVolume(IXAudio2Voice* self, float vol, UINT32 opSet) {
    if (auto tv = find_tracked_voice(static_cast<IXAudio2SourceVoice*>(self))) {
        const float prev = tv->last_volume.exchange(vol, std::memory_order_relaxed);
        if ((prev > 0.001f && vol <= 0.001f) || (prev <= 0.001f && vol > 0.001f)) {
            spdlog::info("[AudioEvent] t={:.1f}s XA2::Voice#{} SetVolume({:.3f} -> {:.3f})",
                         tel_elapsed_sec(), tv->id, prev, vol);
        }
    }
    return g_orig_src_setvol(self, vol, opSet);
}

static void STDMETHODCALLTYPE Hooked_SrcDestroyVoice(IXAudio2Voice* self) {
    auto* sv = static_cast<IXAudio2SourceVoice*>(self);
    std::shared_ptr<TrackedVoice> tv;
    {
        std::lock_guard lk(g_xa2_mtx);
        auto it = g_voices.find(sv);
        if (it != g_voices.end()) {
            tv = it->second;
            g_voices.erase(it);
        }
    }
    if (tv) {
        g_tel.xa2_src_destroy.fetch_add(1, std::memory_order_relaxed);
        spdlog::info("[AudioEvent] t={:.1f}s XA2::Voice#{} DestroyVoice(submits={}, cb_end={}, samples={})",
                     tel_elapsed_sec(), tv->id, tv->submits.load(), tv->cb_end.load(), tv->last_samples.load());
    }
    g_orig_src_destroy(self);
    if (tv) {
        std::lock_guard lk(g_xa2_mtx);
        g_voice_cbs.erase(sv);
    }
}

static HRESULT STDMETHODCALLTYPE Hooked_SrcStart(IXAudio2SourceVoice* self, UINT32 flags, UINT32 opSet) {
    const HRESULT hr = g_orig_src_start(self, flags, opSet);
    g_tel.xa2_src_start.fetch_add(1, std::memory_order_relaxed);
    if (auto tv = find_tracked_voice(self)) {
        tv->started.store(true, std::memory_order_relaxed);
        spdlog::info("[AudioEvent] t={:.1f}s XA2::Voice#{} Start(flags=0x{:X}, op={}) -> 0x{:08X}",
                     tel_elapsed_sec(), tv->id, flags, opSet, static_cast<uint32_t>(hr));
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_SrcStop(IXAudio2SourceVoice* self, UINT32 flags, UINT32 opSet) {
    const HRESULT hr = g_orig_src_stop(self, flags, opSet);
    g_tel.xa2_src_stop.fetch_add(1, std::memory_order_relaxed);
    if (auto tv = find_tracked_voice(self)) {
        tv->started.store(false, std::memory_order_relaxed);
        spdlog::info("[AudioEvent] t={:.1f}s XA2::Voice#{} Stop(flags=0x{:X}, op={}) -> 0x{:08X}",
                     tel_elapsed_sec(), tv->id, flags, opSet, static_cast<uint32_t>(hr));
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_SrcSubmit(IXAudio2SourceVoice* self, const XAUDIO2_BUFFER* pBuf, const XAUDIO2_BUFFER_WMA* pWma) {
    const HRESULT hr = g_orig_src_submit(self, pBuf, pWma);
    note_audio_command();
    g_tel.xa2_src_submit.fetch_add(1, std::memory_order_relaxed);
    if (FAILED(hr)) {
        g_tel.xa2_src_submit_fail.fetch_add(1, std::memory_order_relaxed);
    }
    const uint32_t bytes = pBuf ? pBuf->AudioBytes : 0;
    g_tel.xa2_src_submit_bytes.fetch_add(bytes, std::memory_order_relaxed);
    if (auto tv = find_tracked_voice(self)) {
        const uint32_t n = tv->submits.fetch_add(1, std::memory_order_relaxed) + 1;
        tv->submit_bytes.fetch_add(bytes, std::memory_order_relaxed);
        tv->last_submit_t.store(tel_elapsed_sec(), std::memory_order_relaxed);
        if (n <= 4 || FAILED(hr) || (pBuf && (pBuf->Flags & XAUDIO2_END_OF_STREAM))) {
            spdlog::info("[AudioEvent] t={:.1f}s XA2::Voice#{} Submit(#{}, bytes={}, flags=0x{:X}, loop={}) -> 0x{:08X}",
                         tel_elapsed_sec(), tv->id, n, bytes, pBuf ? pBuf->Flags : 0,
                         pBuf ? pBuf->LoopCount : 0, static_cast<uint32_t>(hr));
        }
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_SrcFlush(IXAudio2SourceVoice* self) {
    const HRESULT hr = g_orig_src_flush(self);
    g_tel.xa2_src_flush.fetch_add(1, std::memory_order_relaxed);
    if (auto tv = find_tracked_voice(self)) {
        spdlog::info("[AudioEvent] t={:.1f}s XA2::Voice#{} FlushSourceBuffers() -> 0x{:08X}",
                     tel_elapsed_sec(), tv->id, static_cast<uint32_t>(hr));
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_SrcDiscont(IXAudio2SourceVoice* self) {
    const HRESULT hr = g_orig_src_discont(self);
    g_tel.xa2_src_discont.fetch_add(1, std::memory_order_relaxed);
    if (auto tv = find_tracked_voice(self)) {
        spdlog::info("[AudioEvent] t={:.1f}s XA2::Voice#{} Discontinuity() -> 0x{:08X}",
                     tel_elapsed_sec(), tv->id, static_cast<uint32_t>(hr));
    }
    return hr;
}

static void STDMETHODCALLTYPE Hooked_SrcGetState(IXAudio2SourceVoice* self, XAUDIO2_VOICE_STATE* pState, UINT32 flags) {
    g_orig_src_getstate(self, pState, flags);
    g_tel.xa2_src_getstate.fetch_add(1, std::memory_order_relaxed);
    if (pState) {
        if (auto tv = find_tracked_voice(self)) {
            tv->last_queued.store(pState->BuffersQueued, std::memory_order_relaxed);
            if (!(flags & XAUDIO2_VOICE_NOSAMPLESPLAYED)) {
                tv->last_samples.store(pState->SamplesPlayed, std::memory_order_relaxed);
            }
        }
    }
}

static void hook_source_voice_vtable(IXAudio2SourceVoice* voice) {
    if (!voice || g_src_vtbl_hooked.exchange(true)) return;
    void** vtbl = *reinterpret_cast<void***>(voice);
    auto& he = mendoza::hooks::HookEngine::instance();
    he.install_hook(vtbl[12], reinterpret_cast<void*>(&Hooked_SrcSetVolume),  reinterpret_cast<void**>(&g_orig_src_setvol),   "XA2Src::SetVolume");
    he.install_hook(vtbl[18], reinterpret_cast<void*>(&Hooked_SrcDestroyVoice), reinterpret_cast<void**>(&g_orig_src_destroy), "XA2Src::DestroyVoice");
    he.install_hook(vtbl[19], reinterpret_cast<void*>(&Hooked_SrcStart),      reinterpret_cast<void**>(&g_orig_src_start),    "XA2Src::Start");
    he.install_hook(vtbl[20], reinterpret_cast<void*>(&Hooked_SrcStop),       reinterpret_cast<void**>(&g_orig_src_stop),     "XA2Src::Stop");
    he.install_hook(vtbl[21], reinterpret_cast<void*>(&Hooked_SrcSubmit),     reinterpret_cast<void**>(&g_orig_src_submit),   "XA2Src::SubmitSourceBuffer");
    he.install_hook(vtbl[22], reinterpret_cast<void*>(&Hooked_SrcFlush),      reinterpret_cast<void**>(&g_orig_src_flush),    "XA2Src::FlushSourceBuffers");
    he.install_hook(vtbl[23], reinterpret_cast<void*>(&Hooked_SrcDiscont),    reinterpret_cast<void**>(&g_orig_src_discont),  "XA2Src::Discontinuity");
    he.install_hook(vtbl[25], reinterpret_cast<void*>(&Hooked_SrcGetState),   reinterpret_cast<void**>(&g_orig_src_getstate), "XA2Src::GetState");
    he.enable_all();
}

static HRESULT STDMETHODCALLTYPE Hooked_XA2RegCb(IXAudio2* self, IXAudio2EngineCallback* pCb) {
    IXAudio2EngineCallback* pass_cb = pCb;
    if (pCb) {
        std::lock_guard lk(g_xa2_mtx);
        auto& slot = g_eng_cbs[pCb];
        if (!slot) slot = std::make_unique<TelemetryEngineCallback>(pCb);
        pass_cb = slot.get();
    }
    const HRESULT hr = g_orig_xa2_reg_cb(self, pass_cb);
    spdlog::info("[AudioEvent] t={:.1f}s XA2::RegisterForCallbacks(cb_nz={}) -> 0x{:08X}",
                 tel_elapsed_sec(), pCb != nullptr ? 1 : 0, static_cast<uint32_t>(hr));
    return hr;
}

static void STDMETHODCALLTYPE Hooked_XA2UnregCb(IXAudio2* self, IXAudio2EngineCallback* pCb) {
    IXAudio2EngineCallback* pass_cb = pCb;
    {
        std::lock_guard lk(g_xa2_mtx);
        auto it = g_eng_cbs.find(pCb);
        if (it != g_eng_cbs.end()) pass_cb = it->second.get();
    }
    g_orig_xa2_unreg_cb(self, pass_cb);
    spdlog::info("[AudioEvent] t={:.1f}s XA2::UnregisterForCallbacks()", tel_elapsed_sec());
}

static HRESULT STDMETHODCALLTYPE Hooked_XA2CreateSourceVoice(
    IXAudio2* self, IXAudio2SourceVoice** ppVoice, const WAVEFORMATEX* pFmt,
    UINT32 flags, float maxFreq, IXAudio2VoiceCallback* pCb,
    const XAUDIO2_VOICE_SENDS* pSends, const XAUDIO2_EFFECT_CHAIN* pEffects) {
    auto tv = std::make_shared<TrackedVoice>();
    tv->id = g_next_voice_id.fetch_add(1, std::memory_order_relaxed);
    if (pFmt) {
        tv->format_tag = pFmt->wFormatTag;
        tv->channels = pFmt->nChannels;
        tv->sample_rate = pFmt->nSamplesPerSec;
        tv->bits_per_sample = pFmt->wBitsPerSample;
    }
    tv->create_flags = flags;
    tv->has_client_cb = (pCb != nullptr);

    auto wrap_cb = std::make_unique<TelemetryVoiceCallback>(tv, pCb);
    const HRESULT hr = g_orig_xa2_create_src(self, ppVoice, pFmt, flags, maxFreq, wrap_cb.get(), pSends, pEffects);
    if (SUCCEEDED(hr) && ppVoice && *ppVoice) {
        g_tel.xa2_src_create.fetch_add(1, std::memory_order_relaxed);
        {
            std::lock_guard lk(g_xa2_mtx);
            g_voices[*ppVoice] = tv;
            g_voice_cbs[*ppVoice] = std::move(wrap_cb);
        }
        hook_source_voice_vtable(*ppVoice);
    } else {
        g_tel.xa2_src_create_fail.fetch_add(1, std::memory_order_relaxed);
    }
    spdlog::info("[AudioEvent] t={:.1f}s XA2::CreateSourceVoice(#{} fmt=0x{:04X} ch={} hz={} bps={} cbSz={} flg=0x{:X} cb={}) -> 0x{:08X}",
                 tel_elapsed_sec(), tv->id, tv->format_tag, tv->channels, tv->sample_rate, tv->bits_per_sample,
                 pFmt ? pFmt->cbSize : 0, flags, pCb ? 1 : 0, static_cast<uint32_t>(hr));
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_XA2CreateSubmixVoice(
    IXAudio2* self, IXAudio2SubmixVoice** ppVoice, UINT32 inCh, UINT32 inRate,
    UINT32 flags, UINT32 stage, const XAUDIO2_VOICE_SENDS* pSends, const XAUDIO2_EFFECT_CHAIN* pEffects) {
    const HRESULT hr = g_orig_xa2_create_submix(self, ppVoice, inCh, inRate, flags, stage, pSends, pEffects);
    g_tel.xa2_submix_create.fetch_add(1, std::memory_order_relaxed);
    spdlog::info("[AudioEvent] t={:.1f}s XA2::CreateSubmixVoice(ch={} hz={} flg=0x{:X} stage={}) -> 0x{:08X}",
                 tel_elapsed_sec(), inCh, inRate, flags, stage, static_cast<uint32_t>(hr));
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_XA2CreateMasteringVoice(
    IXAudio2* self, IXAudio2MasteringVoice** ppVoice, UINT32 inCh, UINT32 inRate,
    UINT32 flags, LPCWSTR szDevId, const XAUDIO2_EFFECT_CHAIN* pEffects, AUDIO_STREAM_CATEGORY cat) {
    const HRESULT hr = g_orig_xa2_create_master(self, ppVoice, inCh, inRate, flags, szDevId, pEffects, cat);
    g_tel.xa2_master_create.fetch_add(1, std::memory_order_relaxed);
    spdlog::info("[AudioEvent] t={:.1f}s XA2::CreateMasteringVoice(ch={} hz={} flg=0x{:X} cat={}) -> 0x{:08X}",
                 tel_elapsed_sec(), inCh, inRate, flags, static_cast<int>(cat), static_cast<uint32_t>(hr));
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_XA2StartEngine(IXAudio2* self) {
    const HRESULT hr = g_orig_xa2_start_eng(self);
    g_tel.xa2_eng_start.fetch_add(1, std::memory_order_relaxed);
    spdlog::info("[AudioEvent] t={:.1f}s XA2::StartEngine() -> 0x{:08X}", tel_elapsed_sec(), static_cast<uint32_t>(hr));
    return hr;
}

static void STDMETHODCALLTYPE Hooked_XA2StopEngine(IXAudio2* self) {
    g_tel.xa2_eng_stop.fetch_add(1, std::memory_order_relaxed);
    spdlog::info("[AudioEvent] t={:.1f}s XA2::StopEngine()", tel_elapsed_sec());
    g_orig_xa2_stop_eng(self);
}

static void hook_xaudio2_vtable(IXAudio2* xa2) {
    if (!xa2 || g_xa2_vtbl_hooked.exchange(true)) return;
    void** vtbl = *reinterpret_cast<void***>(xa2);
    auto& he = mendoza::hooks::HookEngine::instance();
    he.install_hook(vtbl[3], reinterpret_cast<void*>(&Hooked_XA2RegCb),               reinterpret_cast<void**>(&g_orig_xa2_reg_cb),        "XA2::RegisterForCallbacks");
    he.install_hook(vtbl[4], reinterpret_cast<void*>(&Hooked_XA2UnregCb),             reinterpret_cast<void**>(&g_orig_xa2_unreg_cb),      "XA2::UnregisterForCallbacks");
    he.install_hook(vtbl[5], reinterpret_cast<void*>(&Hooked_XA2CreateSourceVoice),   reinterpret_cast<void**>(&g_orig_xa2_create_src),    "XA2::CreateSourceVoice");
    he.install_hook(vtbl[6], reinterpret_cast<void*>(&Hooked_XA2CreateSubmixVoice),   reinterpret_cast<void**>(&g_orig_xa2_create_submix), "XA2::CreateSubmixVoice");
    he.install_hook(vtbl[7], reinterpret_cast<void*>(&Hooked_XA2CreateMasteringVoice),reinterpret_cast<void**>(&g_orig_xa2_create_master), "XA2::CreateMasteringVoice");
    he.install_hook(vtbl[8], reinterpret_cast<void*>(&Hooked_XA2StartEngine),         reinterpret_cast<void**>(&g_orig_xa2_start_eng),     "XA2::StartEngine");
    he.install_hook(vtbl[9], reinterpret_cast<void*>(&Hooked_XA2StopEngine),          reinterpret_cast<void**>(&g_orig_xa2_stop_eng),      "XA2::StopEngine");
    he.enable_all();
}

static HRESULT WINAPI Hooked_Sys_XAudio2Create(IXAudio2** ppXA2, UINT32 flags, XAUDIO2_PROCESSOR proc) {
    g_tel.xa2_sys_create.fetch_add(1, std::memory_order_relaxed);
    const HRESULT hr = g_orig_xa2_create(ppXA2, flags, proc);
    spdlog::info("[AudioEvent] t={:.1f}s Sys::XAudio2Create(flg=0x{:X}, proc=0x{:X}) -> 0x{:08X}",
                 tel_elapsed_sec(), flags, proc, static_cast<uint32_t>(hr));
    if (SUCCEEDED(hr) && ppXA2 && *ppXA2) {
        hook_xaudio2_vtable(*ppXA2);
        static auto s_obs_eng_cb = std::make_unique<TelemetryEngineCallback>(nullptr);
        if (g_orig_xa2_reg_cb) g_orig_xa2_reg_cb(*ppXA2, s_obs_eng_cb.get());
    }
    return hr;
}

static HRESULT WINAPI Hooked_Sys_XAudio2CreateWithVersionInfo(IXAudio2** ppXA2, UINT32 flags, XAUDIO2_PROCESSOR proc, DWORD ver) {
    g_tel.xa2_sys_create_ver.fetch_add(1, std::memory_order_relaxed);
    const HRESULT hr = g_orig_xa2_create_ver(ppXA2, flags, proc, ver);
    spdlog::info("[AudioEvent] t={:.1f}s Sys::XAudio2CreateWithVersionInfo(flg=0x{:X}, proc=0x{:X}, ver=0x{:08X}) -> 0x{:08X}",
                 tel_elapsed_sec(), flags, proc, ver, static_cast<uint32_t>(hr));
    if (SUCCEEDED(hr) && ppXA2 && *ppXA2) {
        hook_xaudio2_vtable(*ppXA2);
        static auto s_obs_eng_cb = std::make_unique<TelemetryEngineCallback>(nullptr);
        if (g_orig_xa2_reg_cb) g_orig_xa2_reg_cb(*ppXA2, s_obs_eng_cb.get());
    }
    return hr;
}

static HRESULT WINAPI Hooked_Sys_XAudio2CreateWithSharedContexts(
    IXAudio2** ppXA2, UINT32 flags, XAUDIO2_PROCESSOR proc, uintptr_t p4, uintptr_t p5) {
    g_tel.xa2_sys_create_sh.fetch_add(1, std::memory_order_relaxed);
    const HRESULT hr = g_orig_xa2_create_sh(ppXA2, flags, proc, p4, p5);
    spdlog::info("[AudioEvent] t={:.1f}s Sys::XAudio2CreateWithSharedContexts(flg=0x{:X}, proc=0x{:X}, p4=0x{:X}) -> 0x{:08X}",
                 tel_elapsed_sec(), flags, proc, p4, static_cast<uint32_t>(hr));
    if (SUCCEEDED(hr) && ppXA2 && *ppXA2) {
        hook_xaudio2_vtable(*ppXA2);
        static auto s_obs_eng_cb = std::make_unique<TelemetryEngineCallback>(nullptr);
        if (g_orig_xa2_reg_cb) g_orig_xa2_reg_cb(*ppXA2, s_obs_eng_cb.get());
    }
    return hr;
}

// ── Native WASAPI live stream & PCM silence/cutoff observer ───────────────
struct WasapiClientInfo {
    uint32_t id = 0;
    uint16_t format_tag = 0;
    uint16_t channels = 0;
    uint32_t sample_rate = 0;
    uint16_t bits_per_sample = 0;
    uint16_t block_align = 0;
    bool     is_float = false;
    bool     started = false;
};

struct WasapiPendingBuf {
    uint8_t* ptr = nullptr;
    uint32_t frames = 0;
};

static std::mutex g_wasapi_mtx;
static std::atomic<uint32_t> g_next_wasapi_id{1};
static std::unordered_map<IAudioClient*, std::shared_ptr<WasapiClientInfo>> g_wasapi_clients;
static std::unordered_map<IAudioRenderClient*, std::shared_ptr<WasapiClientInfo>> g_wasapi_renders;
static std::unordered_map<IAudioRenderClient*, WasapiPendingBuf> g_wasapi_pending;

static std::atomic<bool> g_mmdev_enum_hooked{false};
static std::atomic<bool> g_mmdev_col_hooked{false};
static std::atomic<bool> g_mmdev_hooked{false};
static std::atomic<bool> g_ac_vtbl_hooked{false};
static std::atomic<bool> g_rc_vtbl_hooked{false};
static std::atomic<bool> g_actop_vtbl_hooked{false};
static std::atomic<bool> g_mmdev_dll_hooked{false};
static std::atomic<bool> g_winmm_hooked{false};

using FnCoCreateInstance = HRESULT (WINAPI*)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*);
using FnCoCreateInstanceEx = HRESULT (WINAPI*)(REFCLSID, IUnknown*, DWORD, COSERVERINFO*, DWORD, MULTI_QI*);
using FnActivateAudioIfaceAsync = HRESULT (WINAPI*)(LPCWSTR, REFIID, PROPVARIANT*, IActivateAudioInterfaceCompletionHandler*, IActivateAudioInterfaceAsyncOperation**);
using FnGetActivateResult = HRESULT (STDMETHODCALLTYPE*)(IActivateAudioInterfaceAsyncOperation*, HRESULT*, IUnknown**);
using FnEnumAudioEndpoints = HRESULT (STDMETHODCALLTYPE*)(IMMDeviceEnumerator*, EDataFlow, DWORD, IMMDeviceCollection**);
using FnDevColItem = HRESULT (STDMETHODCALLTYPE*)(IMMDeviceCollection*, UINT, IMMDevice**);
using FnGetDefaultEndpoint = HRESULT (STDMETHODCALLTYPE*)(IMMDeviceEnumerator*, EDataFlow, ERole, IMMDevice**);
using FnGetDevice = HRESULT (STDMETHODCALLTYPE*)(IMMDeviceEnumerator*, LPCWSTR, IMMDevice**);
using FnDeviceActivate = HRESULT (STDMETHODCALLTYPE*)(IMMDevice*, REFIID, DWORD, PROPVARIANT*, void**);
using FnACInit = HRESULT (STDMETHODCALLTYPE*)(IAudioClient*, AUDCLNT_SHAREMODE, DWORD, REFERENCE_TIME, REFERENCE_TIME, const WAVEFORMATEX*, LPCGUID);
using FnACInitShared = HRESULT (STDMETHODCALLTYPE*)(IAudioClient3*, DWORD, UINT32, const WAVEFORMATEX*, LPCGUID);
using FnACStart = HRESULT (STDMETHODCALLTYPE*)(IAudioClient*);
using FnACStop = HRESULT (STDMETHODCALLTYPE*)(IAudioClient*);
using FnACReset = HRESULT (STDMETHODCALLTYPE*)(IAudioClient*);
using FnACGetService = HRESULT (STDMETHODCALLTYPE*)(IAudioClient*, REFIID, void**);
using FnRCGetBuffer = HRESULT (STDMETHODCALLTYPE*)(IAudioRenderClient*, UINT32, BYTE**);
using FnRCReleaseBuffer = HRESULT (STDMETHODCALLTYPE*)(IAudioRenderClient*, UINT32, DWORD);
using FnWaveOutOpen = MMRESULT (WINAPI*)(LPHWAVEOUT, UINT, LPCWAVEFORMATEX, DWORD_PTR, DWORD_PTR, DWORD);
using FnWaveOutWrite = MMRESULT (WINAPI*)(HWAVEOUT, LPWAVEHDR, UINT);

static FnCoCreateInstance        g_orig_co_create = nullptr;
static FnCoCreateInstanceEx      g_orig_co_create_ex = nullptr;
static FnActivateAudioIfaceAsync g_orig_act_audio_async = nullptr;
static FnGetActivateResult       g_orig_get_act_result = nullptr;
static FnEnumAudioEndpoints      g_orig_enum_endpoints = nullptr;
static FnDevColItem              g_orig_devcol_item = nullptr;
static FnGetDefaultEndpoint      g_orig_get_def_ep = nullptr;
static FnGetDevice               g_orig_get_dev = nullptr;
static FnDeviceActivate          g_orig_dev_activate = nullptr;
static FnACInit                  g_orig_ac_init = nullptr;
static FnACInitShared            g_orig_ac_init_shared = nullptr;
static FnACStart                 g_orig_ac_start = nullptr;
static FnACStop                  g_orig_ac_stop = nullptr;
static FnACReset                 g_orig_ac_reset = nullptr;
static FnACGetService            g_orig_ac_get_service = nullptr;
static FnRCGetBuffer             g_orig_rc_get_buf = nullptr;
static FnRCReleaseBuffer         g_orig_rc_rel_buf = nullptr;
static FnWaveOutOpen             g_orig_waveout_open = nullptr;
static FnWaveOutWrite            g_orig_waveout_write = nullptr;
static std::atomic<bool>         g_wasapi_audible_now{false};
static std::atomic<double>       g_wasapi_last_aud_t{0.0};
static std::atomic<bool>         g_loading_audio_mute{false};

static bool is_ieee_float_format(const WAVEFORMATEX* fmt) {
    if (!fmt) return false;
    if (fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return true;
    if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && fmt->cbSize >= 22) {
        static constexpr GUID kIeeeFloatSub = { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(fmt);
        return IsEqualGUID(ext->SubFormat, kIeeeFloatSub) != FALSE;
    }
    return false;
}

static HRESULT STDMETHODCALLTYPE Hooked_RC_GetBuffer(IAudioRenderClient* self, UINT32 numFrames, BYTE** ppData) {
    const HRESULT hr = g_orig_rc_get_buf(self, numFrames, ppData);
    if (SUCCEEDED(hr) && ppData && *ppData) {
        std::lock_guard lk(g_wasapi_mtx);
        g_wasapi_pending[self] = { *ppData, numFrames };
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_RC_ReleaseBuffer(IAudioRenderClient* self, UINT32 numFrames, DWORD dwFlags) {
    uint8_t* buf = nullptr;
    uint32_t req_frames = 0;
    std::shared_ptr<WasapiClientInfo> info;
    {
        std::lock_guard lk(g_wasapi_mtx);
        auto pit = g_wasapi_pending.find(self);
        if (pit != g_wasapi_pending.end()) {
            buf = pit->second.ptr;
            req_frames = pit->second.frames;
            pit->second.ptr = nullptr;
            pit->second.frames = 0;
        }
        auto rit = g_wasapi_renders.find(self);
        if (rit != g_wasapi_renders.end()) info = rit->second;
    }

    if (g_loading_audio_mute.load(std::memory_order_acquire)) {
        if (buf && numFrames > 0 && info && info->channels > 0 && info->bits_per_sample > 0) {
            const uint32_t frames = (std::min)(numFrames, req_frames ? req_frames : numFrames);
            const size_t bytes = static_cast<size_t>(frames) * info->channels * (info->bits_per_sample / 8u);
            if (bytes > 0) {
                std::memset(buf, 0, bytes);
            }
        }
        dwFlags |= AUDCLNT_BUFFERFLAGS_SILENT;
    }

    if (dwFlags & AUDCLNT_BUFFERFLAGS_SILENT) {
        g_tel.wasapi_silflag_win.fetch_add(1, std::memory_order_relaxed);
    } else if (!buf || !info || info->channels == 0) {
        g_tel.wasapi_noinfo_win.fetch_add(1, std::memory_order_relaxed);
    }

    float peak = 0.0f;
    if (buf && numFrames > 0 && !(dwFlags & AUDCLNT_BUFFERFLAGS_SILENT) && info && info->channels > 0) {
        const uint32_t frames = (std::min)(numFrames, req_frames ? req_frames : numFrames);
        const size_t total_samples = static_cast<size_t>(frames) * info->channels;
        if (info->is_float && info->bits_per_sample == 32) {
            const auto* f = reinterpret_cast<const float*>(buf);
            for (size_t i = 0; i < total_samples; ++i) {
                float a = std::fabs(f[i]);
                if (std::isfinite(a) && a > peak) peak = a;
            }
        } else if (info->bits_per_sample == 16) {
            const auto* s = reinterpret_cast<const int16_t*>(buf);
            for (size_t i = 0; i < total_samples; ++i) {
                float a = std::fabs(static_cast<float>(s[i]) / 32768.0f);
                if (a > peak) peak = a;
            }
        }
    }

    g_tel.wasapi_rel_win.fetch_add(1, std::memory_order_relaxed);
    g_tel.wasapi_frm_win.fetch_add(numFrames, std::memory_order_relaxed);
    const double now_t = tel_elapsed_sec();
    if (!(dwFlags & AUDCLNT_BUFFERFLAGS_SILENT) && peak > 0.0001f) {
        g_tel.wasapi_aud_win.fetch_add(numFrames, std::memory_order_relaxed);
        g_wasapi_last_aud_t.store(now_t, std::memory_order_relaxed);
        if (!g_wasapi_audible_now.exchange(true, std::memory_order_relaxed)) {
            spdlog::info("[AudioEvent] t={:.1f}s WASAPI::AUDIBLE_START(ac#{} peak={:.3f} frames={})",
                         now_t, info ? info->id : 0, peak, numFrames);
        }
    } else {
        g_tel.wasapi_sil_win.fetch_add(numFrames, std::memory_order_relaxed);
        if (g_wasapi_audible_now.load(std::memory_order_relaxed)) {
            const double last_t = g_wasapi_last_aud_t.load(std::memory_order_relaxed);
            if ((now_t - last_t) >= 1.0 && g_wasapi_audible_now.exchange(false, std::memory_order_relaxed)) {
                spdlog::info("[AudioEvent] t={:.1f}s WASAPI::AUDIBLE_STOP(ac#{} silent_for={:.1f}s flags=0x{:X})",
                             now_t, info ? info->id : 0, now_t - last_t, dwFlags);
            }
        }
    }
    const uint32_t pk_x1000 = static_cast<uint32_t>((std::min)(peak, 9.999f) * 1000.0f);
    uint32_t cur = g_tel.wasapi_peak_x1000_win.load(std::memory_order_relaxed);
    while (pk_x1000 > cur && !g_tel.wasapi_peak_x1000_win.compare_exchange_weak(cur, pk_x1000, std::memory_order_relaxed)) {}

    return g_orig_rc_rel_buf(self, numFrames, dwFlags);
}

static void hook_render_client_vtable(IAudioRenderClient* rc) {
    if (!rc || g_rc_vtbl_hooked.exchange(true)) return;
    void** vtbl = *reinterpret_cast<void***>(rc);
    auto& he = mendoza::hooks::HookEngine::instance();
    he.install_hook(vtbl[3], reinterpret_cast<void*>(&Hooked_RC_GetBuffer),     reinterpret_cast<void**>(&g_orig_rc_get_buf), "WASAPI::RC::GetBuffer");
    he.install_hook(vtbl[4], reinterpret_cast<void*>(&Hooked_RC_ReleaseBuffer), reinterpret_cast<void**>(&g_orig_rc_rel_buf), "WASAPI::RC::ReleaseBuffer");
    he.enable_all();
}

static std::shared_ptr<WasapiClientInfo> make_wasapi_info(const WAVEFORMATEX* pFmt) {
    auto info = std::make_shared<WasapiClientInfo>();
    info->id = g_next_wasapi_id.fetch_add(1, std::memory_order_relaxed);
    if (pFmt) {
        info->format_tag = pFmt->wFormatTag;
        info->channels = pFmt->nChannels;
        info->sample_rate = pFmt->nSamplesPerSec;
        info->bits_per_sample = pFmt->wBitsPerSample;
        info->block_align = pFmt->nBlockAlign;
        info->is_float = is_ieee_float_format(pFmt);
    }
    return info;
}

static HRESULT STDMETHODCALLTYPE Hooked_AC_Init(
    IAudioClient* self, AUDCLNT_SHAREMODE shareMode, DWORD flags,
    REFERENCE_TIME bufDur, REFERENCE_TIME period, const WAVEFORMATEX* pFmt, LPCGUID sessionGuid) {
    const std::string caller = addr_to_module(_ReturnAddress());
    const HRESULT hr = g_orig_ac_init(self, shareMode, flags, bufDur, period, pFmt, sessionGuid);
    auto info = make_wasapi_info(pFmt);
    if (SUCCEEDED(hr)) {
        g_tel.wasapi_clients.fetch_add(1, std::memory_order_relaxed);
        std::lock_guard lk(g_wasapi_mtx);
        g_wasapi_clients[self] = info;
    }
    spdlog::info("[AudioEvent] t={:.1f}s WASAPI::AC#{} Initialize(from={} mode={} flg=0x{:X} dur={}us per={}us fmt=0x{:X} ch={} hz={} bps={} flt={}) -> 0x{:08X}",
                 tel_elapsed_sec(), info->id, caller, static_cast<int>(shareMode), flags,
                 bufDur / 10, period / 10, info->format_tag, info->channels, info->sample_rate,
                 info->bits_per_sample, info->is_float ? 1 : 0, static_cast<uint32_t>(hr));
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_AC_InitShared(
    IAudioClient3* self, DWORD flags, UINT32 periodFrames, const WAVEFORMATEX* pFmt, LPCGUID sessionGuid) {
    const std::string caller = addr_to_module(_ReturnAddress());
    const HRESULT hr = g_orig_ac_init_shared(self, flags, periodFrames, pFmt, sessionGuid);
    auto info = make_wasapi_info(pFmt);
    if (SUCCEEDED(hr)) {
        g_tel.wasapi_clients.fetch_add(1, std::memory_order_relaxed);
        std::lock_guard lk(g_wasapi_mtx);
        g_wasapi_clients[static_cast<IAudioClient*>(self)] = info;
    }
    spdlog::info("[AudioEvent] t={:.1f}s WASAPI::AC#{} InitShared(from={} flg=0x{:X} perFrm={} fmt=0x{:X} ch={} hz={} bps={} flt={}) -> 0x{:08X}",
                 tel_elapsed_sec(), info->id, caller, flags, periodFrames, info->format_tag, info->channels,
                 info->sample_rate, info->bits_per_sample, info->is_float ? 1 : 0, static_cast<uint32_t>(hr));
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_AC_Start(IAudioClient* self) {
    const HRESULT hr = g_orig_ac_start(self);
    g_tel.wasapi_start.fetch_add(1, std::memory_order_relaxed);
    uint32_t id = 0;
    {
        std::lock_guard lk(g_wasapi_mtx);
        if (auto it = g_wasapi_clients.find(self); it != g_wasapi_clients.end()) {
            it->second->started = true;
            id = it->second->id;
        }
    }
    spdlog::info("[AudioEvent] t={:.1f}s WASAPI::AC#{} Start() -> 0x{:08X}", tel_elapsed_sec(), id, static_cast<uint32_t>(hr));
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_AC_Stop(IAudioClient* self) {
    const HRESULT hr = g_orig_ac_stop(self);
    g_tel.wasapi_stop.fetch_add(1, std::memory_order_relaxed);
    uint32_t id = 0;
    {
        std::lock_guard lk(g_wasapi_mtx);
        if (auto it = g_wasapi_clients.find(self); it != g_wasapi_clients.end()) {
            it->second->started = false;
            id = it->second->id;
        }
    }
    if (id != 0) {
        spdlog::info("[AudioEvent] t={:.1f}s WASAPI::AC#{} Stop() -> 0x{:08X}", tel_elapsed_sec(), id, static_cast<uint32_t>(hr));
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_AC_Reset(IAudioClient* self) {
    const HRESULT hr = g_orig_ac_reset(self);
    g_tel.wasapi_reset.fetch_add(1, std::memory_order_relaxed);
    uint32_t id = 0;
    {
        std::lock_guard lk(g_wasapi_mtx);
        if (auto it = g_wasapi_clients.find(self); it != g_wasapi_clients.end()) id = it->second->id;
    }
    spdlog::info("[AudioEvent] t={:.1f}s WASAPI::AC#{} Reset() -> 0x{:08X}", tel_elapsed_sec(), id, static_cast<uint32_t>(hr));
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_AC_GetService(IAudioClient* self, REFIID riid, void** ppv) {
    const HRESULT hr = g_orig_ac_get_service(self, riid, ppv);
    if (SUCCEEDED(hr) && ppv && *ppv && IsEqualGUID(riid, __uuidof(IAudioRenderClient))) {
        auto* rc = static_cast<IAudioRenderClient*>(*ppv);
        std::shared_ptr<WasapiClientInfo> info;
        {
            std::lock_guard lk(g_wasapi_mtx);
            if (auto it = g_wasapi_clients.find(self); it != g_wasapi_clients.end()) {
                info = it->second;
            }
        }
        if (!info) {
            WAVEFORMATEX* mix = nullptr;
            if (SUCCEEDED(self->GetMixFormat(&mix)) && mix) {
                info = make_wasapi_info(mix);
                CoTaskMemFree(mix);
            } else {
                info = make_wasapi_info(nullptr);
                info->channels = 2;
                info->sample_rate = 48000;
                info->bits_per_sample = 32;
                info->is_float = true;
            }
            g_tel.wasapi_clients.fetch_add(1, std::memory_order_relaxed);
            spdlog::info("[AudioEvent] t={:.1f}s WASAPI::AC#{} GetService(RenderClient mix fmt=0x{:X} ch={} hz={} bps={} flt={})",
                         tel_elapsed_sec(), info->id, info->format_tag, info->channels, info->sample_rate,
                         info->bits_per_sample, info->is_float ? 1 : 0);
            std::lock_guard lk(g_wasapi_mtx);
            g_wasapi_clients[self] = info;
        }
        {
            std::lock_guard lk(g_wasapi_mtx);
            g_wasapi_renders[rc] = info;
        }
        hook_render_client_vtable(rc);
    }
    return hr;
}

static void hook_audio_client_vtable(IAudioClient* ac) {
    if (!ac || g_ac_vtbl_hooked.exchange(true)) return;
    void** vtbl = *reinterpret_cast<void***>(ac);
    auto& he = mendoza::hooks::HookEngine::instance();
    he.install_hook(vtbl[3],  reinterpret_cast<void*>(&Hooked_AC_Init),       reinterpret_cast<void**>(&g_orig_ac_init),        "WASAPI::AC::Initialize");
    he.install_hook(vtbl[10], reinterpret_cast<void*>(&Hooked_AC_Start),      reinterpret_cast<void**>(&g_orig_ac_start),       "WASAPI::AC::Start");
    he.install_hook(vtbl[11], reinterpret_cast<void*>(&Hooked_AC_Stop),       reinterpret_cast<void**>(&g_orig_ac_stop),        "WASAPI::AC::Stop");
    he.install_hook(vtbl[12], reinterpret_cast<void*>(&Hooked_AC_Reset),      reinterpret_cast<void**>(&g_orig_ac_reset),       "WASAPI::AC::Reset");
    he.install_hook(vtbl[14], reinterpret_cast<void*>(&Hooked_AC_GetService), reinterpret_cast<void**>(&g_orig_ac_get_service), "WASAPI::AC::GetService");
    IAudioClient3* ac3 = nullptr;
    if (SUCCEEDED(ac->QueryInterface(__uuidof(IAudioClient3), reinterpret_cast<void**>(&ac3))) && ac3) {
        void** vtbl3 = *reinterpret_cast<void***>(ac3);
        he.install_hook(vtbl3[20], reinterpret_cast<void*>(&Hooked_AC_InitShared), reinterpret_cast<void**>(&g_orig_ac_init_shared), "WASAPI::AC3::InitShared");
        ac3->Release();
    }
    he.enable_all();
}

static bool is_audio_client_iid(REFIID iid) {
    return IsEqualGUID(iid, __uuidof(IAudioClient)) ||
           IsEqualGUID(iid, __uuidof(IAudioClient2)) ||
           IsEqualGUID(iid, __uuidof(IAudioClient3));
}

static bool is_spatial_audio_client_iid(REFIID iid) {
    return IsEqualGUID(iid, __uuidof(ISpatialAudioClient)) ||
           IsEqualGUID(iid, __uuidof(ISpatialAudioClient2));
}

// ── Spatial Audio (ISpatialAudioClient / RenderStream / AudioObject) observer ─
struct SpatialPendingBuf {
    uint8_t* ptr = nullptr;
    uint32_t bytes = 0;
    uint32_t obj_type = 0;
};

static std::mutex g_sa_mtx;
static std::vector<SpatialPendingBuf> g_sa_pending_bufs;
static std::atomic<uint32_t> g_sa_last_frame_count{0};
static std::atomic<uint32_t> g_sa_channels{1};
static std::atomic<uint32_t> g_sa_bits{32};
static std::atomic<bool>     g_sa_is_float{true};
static std::atomic<bool>     g_sa_audible_now{false};
static std::atomic<double>   g_sa_last_aud_t{0.0};

static std::atomic<bool> g_sa_client_hooked{false};
static std::atomic<bool> g_sa_stream_hooked{false};
static std::atomic<bool> g_sa_stream_act_hooked{false};
static std::atomic<bool> g_sa_obj_hooked{false};

using FnSA_GetStaticMask = HRESULT (STDMETHODCALLTYPE*)(ISpatialAudioClient*, AudioObjectType*);
using FnSA_GetMaxDyn     = HRESULT (STDMETHODCALLTYPE*)(ISpatialAudioClient*, UINT32*);
using FnSA_GetMaxFrames  = HRESULT (STDMETHODCALLTYPE*)(ISpatialAudioClient*, const WAVEFORMATEX*, UINT32*);
using FnSA_IsAvail       = HRESULT (STDMETHODCALLTYPE*)(ISpatialAudioClient*, REFIID, const PROPVARIANT*);
using FnSA_ActivateStrm  = HRESULT (STDMETHODCALLTYPE*)(ISpatialAudioClient*, const PROPVARIANT*, REFIID, void**);

using FnSAStream_Start   = HRESULT (STDMETHODCALLTYPE*)(ISpatialAudioObjectRenderStreamBase*);
using FnSAStream_Stop    = HRESULT (STDMETHODCALLTYPE*)(ISpatialAudioObjectRenderStreamBase*);
using FnSAStream_Reset   = HRESULT (STDMETHODCALLTYPE*)(ISpatialAudioObjectRenderStreamBase*);
using FnSAStream_Begin   = HRESULT (STDMETHODCALLTYPE*)(ISpatialAudioObjectRenderStreamBase*, UINT32*, UINT32*);
using FnSAStream_End     = HRESULT (STDMETHODCALLTYPE*)(ISpatialAudioObjectRenderStreamBase*);
using FnSAStream_ActObj  = HRESULT (STDMETHODCALLTYPE*)(ISpatialAudioObjectRenderStream*, AudioObjectType, ISpatialAudioObject**);

using FnSAObj_GetBuf     = HRESULT (STDMETHODCALLTYPE*)(ISpatialAudioObjectBase*, BYTE**, UINT32*);
using FnSAObj_SetEos     = HRESULT (STDMETHODCALLTYPE*)(ISpatialAudioObjectBase*, UINT32);
using FnSAObj_SetVol     = HRESULT (STDMETHODCALLTYPE*)(ISpatialAudioObject*, float);

static FnSA_GetStaticMask g_orig_sa_static_mask = nullptr;
static FnSA_GetMaxDyn     g_orig_sa_max_dyn     = nullptr;
static FnSA_GetMaxFrames  g_orig_sa_max_frames  = nullptr;
static FnSA_IsAvail       g_orig_sa_is_avail    = nullptr;
static FnSA_ActivateStrm  g_orig_sa_act_stream  = nullptr;

static FnSAStream_Start   g_orig_sas_start      = nullptr;
static FnSAStream_Stop    g_orig_sas_stop       = nullptr;
static FnSAStream_Reset   g_orig_sas_reset      = nullptr;
static FnSAStream_Begin   g_orig_sas_begin      = nullptr;
static FnSAStream_End     g_orig_sas_end        = nullptr;
static FnSAStream_ActObj  g_orig_sas_act_obj    = nullptr;

static FnSAObj_GetBuf     g_orig_sao_get_buf    = nullptr;
static FnSAObj_SetEos     g_orig_sao_set_eos    = nullptr;
static FnSAObj_SetVol     g_orig_sao_set_vol    = nullptr;

static HRESULT STDMETHODCALLTYPE Hooked_SAObj_GetBuffer(ISpatialAudioObjectBase* self, BYTE** buf, UINT32* len) {
    const HRESULT hr = g_orig_sao_get_buf(self, buf, len);
    if (SUCCEEDED(hr) && buf && *buf && len && *len > 0) {
        AudioObjectType t = AudioObjectType_None;
        self->GetAudioObjectType(&t);
        std::lock_guard lk(g_sa_mtx);
        g_sa_pending_bufs.push_back({*buf, *len, static_cast<uint32_t>(t)});
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_SAObj_SetEndOfStream(ISpatialAudioObjectBase* self, UINT32 frameCount) {
    const HRESULT hr = g_orig_sao_set_eos(self, frameCount);
    const uint64_t n = g_tel.sa_eos_win.fetch_add(1, std::memory_order_relaxed) + 1;
    static std::atomic<uint32_t> log_n{0};
    if (log_n.fetch_add(1, std::memory_order_relaxed) < 12) {
        AudioObjectType t = AudioObjectType_None;
        self->GetAudioObjectType(&t);
        spdlog::info("[AudioEvent] t={:.1f}s SPATIAL::Obj::SetEndOfStream(#{} type=0x{:X} frm={}) -> 0x{:08X}",
                     tel_elapsed_sec(), n, static_cast<uint32_t>(t), frameCount, static_cast<uint32_t>(hr));
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_SAObj_SetVolume(ISpatialAudioObject* self, float vol) {
    const HRESULT hr = g_orig_sao_set_vol(self, vol);
    static std::atomic<uint32_t> log_n{0};
    if (log_n.fetch_add(1, std::memory_order_relaxed) < 12) {
        spdlog::info("[AudioEvent] t={:.1f}s SPATIAL::Obj::SetVolume(vol={:.3f}) -> 0x{:08X}",
                     tel_elapsed_sec(), vol, static_cast<uint32_t>(hr));
    }
    return hr;
}

static void hook_spatial_audio_object_vtable(ISpatialAudioObject* obj) {
    if (!obj || g_sa_obj_hooked.exchange(true)) return;
    void** vtbl = *reinterpret_cast<void***>(obj);
    auto& he = mendoza::hooks::HookEngine::instance();
    he.install_hook(vtbl[3], reinterpret_cast<void*>(&Hooked_SAObj_GetBuffer),      reinterpret_cast<void**>(&g_orig_sao_get_buf), "SPATIAL::Obj::GetBuffer");
    he.install_hook(vtbl[4], reinterpret_cast<void*>(&Hooked_SAObj_SetEndOfStream), reinterpret_cast<void**>(&g_orig_sao_set_eos), "SPATIAL::Obj::SetEndOfStream");
    he.install_hook(vtbl[8], reinterpret_cast<void*>(&Hooked_SAObj_SetVolume),      reinterpret_cast<void**>(&g_orig_sao_set_vol), "SPATIAL::Obj::SetVolume");
    he.enable_all();
}

static HRESULT STDMETHODCALLTYPE Hooked_SAStream_Start(ISpatialAudioObjectRenderStreamBase* self) {
    const HRESULT hr = g_orig_sas_start(self);
    g_tel.sa_start.fetch_add(1, std::memory_order_relaxed);
    spdlog::info("[AudioEvent] t={:.1f}s SPATIAL::Stream::Start() -> 0x{:08X}",
                 tel_elapsed_sec(), static_cast<uint32_t>(hr));
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_SAStream_Stop(ISpatialAudioObjectRenderStreamBase* self) {
    const HRESULT hr = g_orig_sas_stop(self);
    g_tel.sa_stop.fetch_add(1, std::memory_order_relaxed);
    spdlog::info("[AudioEvent] t={:.1f}s SPATIAL::Stream::Stop() -> 0x{:08X}",
                 tel_elapsed_sec(), static_cast<uint32_t>(hr));
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_SAStream_Reset(ISpatialAudioObjectRenderStreamBase* self) {
    const HRESULT hr = g_orig_sas_reset(self);
    g_tel.sa_reset.fetch_add(1, std::memory_order_relaxed);
    spdlog::info("[AudioEvent] t={:.1f}s SPATIAL::Stream::Reset() -> 0x{:08X}",
                 tel_elapsed_sec(), static_cast<uint32_t>(hr));
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_SAStream_Begin(
    ISpatialAudioObjectRenderStreamBase* self, UINT32* availDyn, UINT32* frameCount) {
    const HRESULT hr = g_orig_sas_begin(self, availDyn, frameCount);
    g_tel.sa_begin_win.fetch_add(1, std::memory_order_relaxed);
    if (SUCCEEDED(hr)) {
        if (frameCount) g_sa_last_frame_count.store(*frameCount, std::memory_order_relaxed);
        static std::atomic<bool> logged_first{false};
        if (!logged_first.exchange(true, std::memory_order_relaxed)) {
            spdlog::info("[AudioEvent] t={:.1f}s SPATIAL::Stream::Begin(availDyn={} frm={}) -> S_OK",
                         tel_elapsed_sec(), availDyn ? *availDyn : 0, frameCount ? *frameCount : 0);
        }
        std::lock_guard lk(g_sa_mtx);
        g_sa_pending_bufs.clear();
    } else {
        g_tel.sa_err_win.fetch_add(1, std::memory_order_relaxed);
        static std::atomic<uint32_t> err_n{0};
        if (err_n.fetch_add(1, std::memory_order_relaxed) < 16) {
            spdlog::info("[AudioEvent] t={:.1f}s SPATIAL::Stream::Begin() FAILED -> 0x{:08X}",
                         tel_elapsed_sec(), static_cast<uint32_t>(hr));
        }
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_SAStream_End(ISpatialAudioObjectRenderStreamBase* self) {
    std::vector<SpatialPendingBuf> bufs;
    {
        std::lock_guard lk(g_sa_mtx);
        bufs.swap(g_sa_pending_bufs);
    }

    if (g_loading_audio_mute.load(std::memory_order_acquire)) {
        for (const auto& b : bufs) {
            if (b.ptr && b.bytes > 0) {
                std::memset(b.ptr, 0, b.bytes);
            }
        }
    }

    float peak = 0.0f;
    const uint32_t bps = g_sa_bits.load(std::memory_order_relaxed);
    const bool is_flt = g_sa_is_float.load(std::memory_order_relaxed);
    for (const auto& b : bufs) {
        if (!b.ptr || b.bytes == 0) continue;
        if (is_flt && bps == 32) {
            const float* f = reinterpret_cast<const float*>(b.ptr);
            const size_t n = b.bytes / sizeof(float);
            for (size_t i = 0; i < n; ++i) {
                float a = std::fabs(f[i]);
                if (std::isfinite(a) && a > peak) peak = a;
            }
        } else if (bps == 16) {
            const int16_t* s = reinterpret_cast<const int16_t*>(b.ptr);
            const size_t n = b.bytes / sizeof(int16_t);
            for (size_t i = 0; i < n; ++i) {
                float a = std::fabs(static_cast<float>(s[i]) / 32768.0f);
                if (a > peak) peak = a;
            }
        }
    }

    const uint32_t frms = g_sa_last_frame_count.load(std::memory_order_relaxed);
    const HRESULT hr = g_orig_sas_end(self);
    g_tel.sa_end_win.fetch_add(1, std::memory_order_relaxed);
    g_tel.sa_frm_win.fetch_add(frms, std::memory_order_relaxed);
    if (FAILED(hr)) {
        g_tel.sa_err_win.fetch_add(1, std::memory_order_relaxed);
        static std::atomic<uint32_t> end_err{0};
        if (end_err.fetch_add(1, std::memory_order_relaxed) < 16) {
            spdlog::info("[AudioEvent] t={:.1f}s SPATIAL::Stream::End() FAILED -> 0x{:08X}",
                         tel_elapsed_sec(), static_cast<uint32_t>(hr));
        }
    }

    const double now_t = tel_elapsed_sec();
    const uint32_t pk_x1000 = static_cast<uint32_t>((std::min)(peak, 9.999f) * 1000.0f);
    if (peak > 0.0001f) {
        g_tel.sa_aud_win.fetch_add(frms, std::memory_order_relaxed);
        g_sa_last_aud_t.store(now_t, std::memory_order_relaxed);
        if (!g_sa_audible_now.exchange(true, std::memory_order_relaxed)) {
            spdlog::info("[AudioEvent] t={:.1f}s SPATIAL::AUDIBLE_START(peak={:.4f} objs={} frm={})",
                         now_t, peak, bufs.size(), frms);
        }
    } else {
        g_tel.sa_sil_win.fetch_add(frms, std::memory_order_relaxed);
        if (g_sa_audible_now.load(std::memory_order_relaxed)) {
            const double last_t = g_sa_last_aud_t.load(std::memory_order_relaxed);
            if ((now_t - last_t) >= 1.0 && g_sa_audible_now.exchange(false, std::memory_order_relaxed)) {
                spdlog::info("[AudioEvent] t={:.1f}s SPATIAL::AUDIBLE_STOP(silent_for={:.1f}s objs={} frm={})",
                             now_t, now_t - last_t, bufs.size(), frms);
            }
        }
    }
    uint32_t cur = g_tel.sa_peak_x1000_win.load(std::memory_order_relaxed);
    while (pk_x1000 > cur && !g_tel.sa_peak_x1000_win.compare_exchange_weak(cur, pk_x1000, std::memory_order_relaxed)) {}

    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_SAStream_ActivateObj(
    ISpatialAudioObjectRenderStream* self, AudioObjectType type, ISpatialAudioObject** obj) {
    const HRESULT hr = g_orig_sas_act_obj(self, type, obj);
    g_tel.sa_act_obj_win.fetch_add(1, std::memory_order_relaxed);
    static std::atomic<uint32_t> act_log{0};
    if (act_log.fetch_add(1, std::memory_order_relaxed) < 16 || FAILED(hr)) {
        spdlog::info("[AudioEvent] t={:.1f}s SPATIAL::Stream::ActivateObj(type=0x{:X}) -> 0x{:08X}",
                     tel_elapsed_sec(), static_cast<uint32_t>(type), static_cast<uint32_t>(hr));
    }
    if (SUCCEEDED(hr) && obj && *obj) {
        hook_spatial_audio_object_vtable(*obj);
    }
    return hr;
}

static void hook_spatial_stream_vtable(void* stream, REFIID riid) {
    if (!stream) return;
    void** vtbl = *reinterpret_cast<void***>(stream);
    auto& he = mendoza::hooks::HookEngine::instance();
    bool hooked = false;
    if (!g_sa_stream_hooked.exchange(true)) {
        he.install_hook(vtbl[5], reinterpret_cast<void*>(&Hooked_SAStream_Start), reinterpret_cast<void**>(&g_orig_sas_start), "SPATIAL::Stream::Start");
        he.install_hook(vtbl[6], reinterpret_cast<void*>(&Hooked_SAStream_Stop),  reinterpret_cast<void**>(&g_orig_sas_stop),  "SPATIAL::Stream::Stop");
        he.install_hook(vtbl[7], reinterpret_cast<void*>(&Hooked_SAStream_Reset), reinterpret_cast<void**>(&g_orig_sas_reset), "SPATIAL::Stream::Reset");
        he.install_hook(vtbl[8], reinterpret_cast<void*>(&Hooked_SAStream_Begin), reinterpret_cast<void**>(&g_orig_sas_begin), "SPATIAL::Stream::Begin");
        he.install_hook(vtbl[9], reinterpret_cast<void*>(&Hooked_SAStream_End),   reinterpret_cast<void**>(&g_orig_sas_end),   "SPATIAL::Stream::End");
        hooked = true;
    }
    if (IsEqualGUID(riid, __uuidof(ISpatialAudioObjectRenderStream)) && !g_sa_stream_act_hooked.exchange(true)) {
        he.install_hook(vtbl[10], reinterpret_cast<void*>(&Hooked_SAStream_ActivateObj), reinterpret_cast<void**>(&g_orig_sas_act_obj), "SPATIAL::Stream::ActivateObj");
        hooked = true;
    }
    if (hooked) he.enable_all();
}

static HRESULT STDMETHODCALLTYPE Hooked_SA_GetStaticMask(ISpatialAudioClient* self, AudioObjectType* mask) {
    const HRESULT hr = g_orig_sa_static_mask(self, mask);
    spdlog::info("[AudioEvent] t={:.1f}s SPATIAL::GetNativeStaticMask() -> mask=0x{:X} hr=0x{:08X}",
                 tel_elapsed_sec(), mask ? static_cast<uint32_t>(*mask) : 0, static_cast<uint32_t>(hr));
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_SA_GetMaxDyn(ISpatialAudioClient* self, UINT32* val) {
    const HRESULT hr = g_orig_sa_max_dyn(self, val);
    spdlog::info("[AudioEvent] t={:.1f}s SPATIAL::GetMaxDynObjCount() -> val={} hr=0x{:08X}",
                 tel_elapsed_sec(), val ? *val : 0, static_cast<uint32_t>(hr));
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_SA_GetMaxFrames(ISpatialAudioClient* self, const WAVEFORMATEX* fmt, UINT32* frms) {
    const HRESULT hr = g_orig_sa_max_frames(self, fmt, frms);
    spdlog::info("[AudioEvent] t={:.1f}s SPATIAL::GetMaxFrameCount(hz={} ch={} bps={}) -> frm={} hr=0x{:08X}",
                 tel_elapsed_sec(), fmt ? fmt->nSamplesPerSec : 0, fmt ? fmt->nChannels : 0,
                 fmt ? fmt->wBitsPerSample : 0, frms ? *frms : 0, static_cast<uint32_t>(hr));
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_SA_IsAvail(ISpatialAudioClient* self, REFIID uuid, const PROPVARIANT* aux) {
    const HRESULT hr = g_orig_sa_is_avail(self, uuid, aux);
    spdlog::info("[AudioEvent] t={:.1f}s SPATIAL::IsStreamAvailable(uuid={}) -> 0x{:08X}",
                 tel_elapsed_sec(), guid_to_str(uuid), static_cast<uint32_t>(hr));
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_SA_ActivateStream(
    ISpatialAudioClient* self, const PROPVARIANT* params, REFIID riid, void** stream) {
    const std::string caller = addr_to_module(_ReturnAddress());
    uint32_t mask = 0, minDyn = 0, maxDyn = 0, cat = 0, hz = 0, ch = 0, bps = 0, fmtTag = 0;
    bool flt = true;
    uintptr_t evt = 0, ntf = 0;
    if (params && params->vt == VT_BLOB && params->blob.pBlobData &&
        params->blob.cbSize >= sizeof(SpatialAudioObjectRenderStreamActivationParams)) {
        const auto* p = reinterpret_cast<const SpatialAudioObjectRenderStreamActivationParams*>(params->blob.pBlobData);
        mask = static_cast<uint32_t>(p->StaticObjectTypeMask);
        minDyn = p->MinDynamicObjectCount;
        maxDyn = p->MaxDynamicObjectCount;
        cat = static_cast<uint32_t>(p->Category);
        evt = reinterpret_cast<uintptr_t>(p->EventHandle);
        ntf = reinterpret_cast<uintptr_t>(p->NotifyObject);
        if (p->ObjectFormat) {
            fmtTag = p->ObjectFormat->wFormatTag;
            ch = p->ObjectFormat->nChannels;
            hz = p->ObjectFormat->nSamplesPerSec;
            bps = p->ObjectFormat->wBitsPerSample;
            flt = is_ieee_float_format(p->ObjectFormat);
        }
    }
    const HRESULT hr = g_orig_sa_act_stream(self, params, riid, stream);
    spdlog::info("[AudioEvent] t={:.1f}s SPATIAL::ActivateStream(from={} riid={} mask=0x{:X} dyn={}..{} cat={} fmt=0x{:X} ch={} hz={} bps={} flt={} evt=0x{:X} ntf=0x{:X}) -> 0x{:08X}",
                 tel_elapsed_sec(), caller, guid_to_str(riid), mask, minDyn, maxDyn, cat,
                 fmtTag, ch, hz, bps, flt ? 1 : 0, evt, ntf, static_cast<uint32_t>(hr));
    if (SUCCEEDED(hr) && stream && *stream) {
        g_tel.sa_streams.fetch_add(1, std::memory_order_relaxed);
        g_sa_channels.store(ch ? ch : 1, std::memory_order_relaxed);
        g_sa_bits.store(bps ? bps : 32, std::memory_order_relaxed);
        g_sa_is_float.store(flt, std::memory_order_relaxed);
        hook_spatial_stream_vtable(*stream, riid);
    }
    return hr;
}

static void hook_spatial_audio_client_vtable(ISpatialAudioClient* sa) {
    if (!sa || g_sa_client_hooked.exchange(true)) return;
    void** vtbl = *reinterpret_cast<void***>(sa);
    auto& he = mendoza::hooks::HookEngine::instance();
    he.install_hook(vtbl[4],  reinterpret_cast<void*>(&Hooked_SA_GetStaticMask),  reinterpret_cast<void**>(&g_orig_sa_static_mask), "SPATIAL::GetNativeStaticMask");
    he.install_hook(vtbl[5],  reinterpret_cast<void*>(&Hooked_SA_GetMaxDyn),      reinterpret_cast<void**>(&g_orig_sa_max_dyn),     "SPATIAL::GetMaxDynObjCount");
    he.install_hook(vtbl[7],  reinterpret_cast<void*>(&Hooked_SA_GetMaxFrames),   reinterpret_cast<void**>(&g_orig_sa_max_frames),  "SPATIAL::GetMaxFrameCount");
    he.install_hook(vtbl[9],  reinterpret_cast<void*>(&Hooked_SA_IsAvail),        reinterpret_cast<void**>(&g_orig_sa_is_avail),    "SPATIAL::IsStreamAvailable");
    he.install_hook(vtbl[10], reinterpret_cast<void*>(&Hooked_SA_ActivateStream), reinterpret_cast<void**>(&g_orig_sa_act_stream),  "SPATIAL::ActivateStream");
    he.enable_all();
}

static HRESULT STDMETHODCALLTYPE Hooked_IMMDevice_Activate(
    IMMDevice* self, REFIID iid, DWORD clsCtx, PROPVARIANT* pParams, void** ppIface) {
    const HRESULT hr = g_orig_dev_activate(self, iid, clsCtx, pParams, ppIface);
    if (SUCCEEDED(hr) && ppIface && *ppIface) {
        if (is_audio_client_iid(iid)) {
            hook_audio_client_vtable(static_cast<IAudioClient*>(*ppIface));
        } else if (is_spatial_audio_client_iid(iid)) {
            hook_spatial_audio_client_vtable(static_cast<ISpatialAudioClient*>(*ppIface));
        }
    }
    return hr;
}

static void hook_mmdevice_vtable(IMMDevice* dev) {
    if (!dev || g_mmdev_hooked.exchange(true)) return;
    void** vtbl = *reinterpret_cast<void***>(dev);
    auto& he = mendoza::hooks::HookEngine::instance();
    he.install_hook(vtbl[3], reinterpret_cast<void*>(&Hooked_IMMDevice_Activate), reinterpret_cast<void**>(&g_orig_dev_activate), "WASAPI::IMMDevice::Activate");
    he.enable_all();
}

static HRESULT STDMETHODCALLTYPE Hooked_DevCol_Item(IMMDeviceCollection* self, UINT idx, IMMDevice** ppDev) {
    const HRESULT hr = g_orig_devcol_item(self, idx, ppDev);
    if (SUCCEEDED(hr) && ppDev && *ppDev) hook_mmdevice_vtable(*ppDev);
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_EnumAudioEndpoints(IMMDeviceEnumerator* self, EDataFlow flow, DWORD stateMask, IMMDeviceCollection** ppCol) {
    const HRESULT hr = g_orig_enum_endpoints(self, flow, stateMask, ppCol);
    if (SUCCEEDED(hr) && ppCol && *ppCol && !g_mmdev_col_hooked.exchange(true)) {
        void** vtbl = *reinterpret_cast<void***>(*ppCol);
        auto& he = mendoza::hooks::HookEngine::instance();
        he.install_hook(vtbl[4], reinterpret_cast<void*>(&Hooked_DevCol_Item), reinterpret_cast<void**>(&g_orig_devcol_item), "WASAPI::DevCol::Item");
        he.enable_all();
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_GetDefaultEndpoint(IMMDeviceEnumerator* self, EDataFlow flow, ERole role, IMMDevice** ppEp) {
    const HRESULT hr = g_orig_get_def_ep(self, flow, role, ppEp);
    if (SUCCEEDED(hr) && ppEp && *ppEp) hook_mmdevice_vtable(*ppEp);
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hooked_GetDevice(IMMDeviceEnumerator* self, LPCWSTR id, IMMDevice** ppDev) {
    const HRESULT hr = g_orig_get_dev(self, id, ppDev);
    if (SUCCEEDED(hr) && ppDev && *ppDev) hook_mmdevice_vtable(*ppDev);
    return hr;
}

static void hook_mmdevice_enum_vtable(IMMDeviceEnumerator* en) {
    if (!en || g_mmdev_enum_hooked.exchange(true)) return;
    void** vtbl = *reinterpret_cast<void***>(en);
    auto& he = mendoza::hooks::HookEngine::instance();
    he.install_hook(vtbl[3], reinterpret_cast<void*>(&Hooked_EnumAudioEndpoints), reinterpret_cast<void**>(&g_orig_enum_endpoints), "WASAPI::Enum::EnumAudioEndpoints");
    he.install_hook(vtbl[4], reinterpret_cast<void*>(&Hooked_GetDefaultEndpoint), reinterpret_cast<void**>(&g_orig_get_def_ep),      "WASAPI::Enum::GetDefaultEndpoint");
    he.install_hook(vtbl[5], reinterpret_cast<void*>(&Hooked_GetDevice),          reinterpret_cast<void**>(&g_orig_get_dev),         "WASAPI::Enum::GetDevice");
    he.enable_all();
}

static HRESULT STDMETHODCALLTYPE Hooked_GetActivateResult(
    IActivateAudioInterfaceAsyncOperation* self, HRESULT* pActHr, IUnknown** ppUnk) {
    const HRESULT hr = g_orig_get_act_result(self, pActHr, ppUnk);
    if (SUCCEEDED(hr) && pActHr && SUCCEEDED(*pActHr) && ppUnk && *ppUnk) {
        IAudioClient* ac = nullptr;
        if (SUCCEEDED((*ppUnk)->QueryInterface(__uuidof(IAudioClient), reinterpret_cast<void**>(&ac))) && ac) {
            hook_audio_client_vtable(ac);
            ac->Release();
        }
        ISpatialAudioClient* sa = nullptr;
        if (SUCCEEDED((*ppUnk)->QueryInterface(__uuidof(ISpatialAudioClient), reinterpret_cast<void**>(&sa))) && sa) {
            hook_spatial_audio_client_vtable(sa);
            sa->Release();
        }
    }
    return hr;
}

static HRESULT WINAPI Hooked_ActivateAudioInterfaceAsync(
    LPCWSTR devPath, REFIID riid, PROPVARIANT* pParams,
    IActivateAudioInterfaceCompletionHandler* pCb, IActivateAudioInterfaceAsyncOperation** ppOp) {
    const std::string caller = addr_to_module(_ReturnAddress());
    const HRESULT hr = g_orig_act_audio_async(devPath, riid, pParams, pCb, ppOp);
    static std::atomic<uint32_t> async_n{0};
    if (async_n.fetch_add(1, std::memory_order_relaxed) < 16) {
        spdlog::info("[AudioEvent] t={:.1f}s ActivateAudioInterfaceAsync(from={} riid={}) -> 0x{:08X}",
                     tel_elapsed_sec(), caller, guid_to_str(riid), static_cast<uint32_t>(hr));
    }
    if (SUCCEEDED(hr) && ppOp && *ppOp && !g_actop_vtbl_hooked.exchange(true)) {
        void** vtbl = *reinterpret_cast<void***>(*ppOp);
        auto& he = mendoza::hooks::HookEngine::instance();
        he.install_hook(vtbl[3], reinterpret_cast<void*>(&Hooked_GetActivateResult), reinterpret_cast<void**>(&g_orig_get_act_result), "WASAPI::ActOp::GetActivateResult");
        he.enable_all();
    }
    return hr;
}

static HRESULT WINAPI Hooked_CoCreateInstanceEx(REFCLSID rclsid, IUnknown* pUnkOuter, DWORD clsCtx, COSERVERINFO* pServer, DWORD dwCount, MULTI_QI* pResults) {
    const HRESULT hr = g_orig_co_create_ex(rclsid, pUnkOuter, clsCtx, pServer, dwCount, pResults);
    if (SUCCEEDED(hr) && pResults && IsEqualGUID(rclsid, __uuidof(MMDeviceEnumerator))) {
        for (DWORD i = 0; i < dwCount; ++i) {
            if (SUCCEEDED(pResults[i].hr) && pResults[i].pItf) {
                IMMDeviceEnumerator* en = nullptr;
                if (SUCCEEDED(pResults[i].pItf->QueryInterface(__uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&en))) && en) {
                    hook_mmdevice_enum_vtable(en);
                    en->Release();
                    break;
                }
            }
        }
    }
    return hr;
}

static MMRESULT WINAPI Hooked_waveOutOpen(LPHWAVEOUT phwo, UINT uDev, LPCWAVEFORMATEX pwfx, DWORD_PTR dwCb, DWORD_PTR dwInst, DWORD fdwOpen) {
    const MMRESULT r = g_orig_waveout_open(phwo, uDev, pwfx, dwCb, dwInst, fdwOpen);
    g_tel.waveout_open.fetch_add(1, std::memory_order_relaxed);
    spdlog::info("[AudioEvent] t={:.1f}s WINMM::waveOutOpen(fmt=0x{:X} ch={} hz={} bps={}) -> {}",
                 tel_elapsed_sec(), pwfx ? pwfx->wFormatTag : 0, pwfx ? pwfx->nChannels : 0,
                 pwfx ? pwfx->nSamplesPerSec : 0, pwfx ? pwfx->wBitsPerSample : 0, r);
    return r;
}

static MMRESULT WINAPI Hooked_waveOutWrite(HWAVEOUT hwo, LPWAVEHDR pwh, UINT cbwh) {
    g_tel.waveout_write.fetch_add(1, std::memory_order_relaxed);
    return g_orig_waveout_write(hwo, pwh, cbwh);
}

static HRESULT WINAPI Hooked_CoCreateInstance(REFCLSID rclsid, LPUNKNOWN pUnkOuter, DWORD clsCtx, REFIID riid, LPVOID* ppv) {
    const HRESULT hr = g_orig_co_create(rclsid, pUnkOuter, clsCtx, riid, ppv);
    if (SUCCEEDED(hr) && ppv && *ppv && IsEqualGUID(rclsid, __uuidof(MMDeviceEnumerator))) {
        IMMDeviceEnumerator* en = nullptr;
        if (SUCCEEDED(static_cast<IUnknown*>(*ppv)->QueryInterface(__uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&en))) && en) {
            hook_mmdevice_enum_vtable(en);
            en->Release();
        }
    }
    return hr;
}

// ── Bink2Scarlett audio resync guard & observers ──────────────────────────
static std::atomic<bool> g_bink_hooked{false};
static std::atomic<bool> g_mf_hooked{false};

using FnBinkSetSoundSystem    = int32_t (WINAPI*)(void*, uintptr_t);
using FnBinkOpenWithOptions   = void*   (WINAPI*)(const char*, const void*, uint32_t);
using FnBinkOpenXAudio2       = void*   (WINAPI*)(uintptr_t);
using FnBinkClose             = void    (WINAPI*)(void*);
using FnBinkPause             = int32_t (WINAPI*)(void*, int32_t);
using FnBinkSetVolume         = void    (WINAPI*)(void*, uint32_t, int32_t);
using FnBinkSetSoundOnOff     = int32_t (WINAPI*)(void*, int32_t);
using FnBinkShouldSkip        = int32_t (WINAPI*)(void*);
using FnBinkWait              = int32_t (WINAPI*)(void*);
using FnBinkGoto              = void    (WINAPI*)(void*, uint32_t, int32_t);
using FnBinkDoFrame           = int32_t (WINAPI*)(void*);
using FnBinkDoFrameAsyncMulti = int32_t (WINAPI*)(void*, uint32_t*, int32_t);
using FnBinkDoFrameAsyncWait  = int32_t (WINAPI*)(void*, int32_t);
using FnBinkDoFramePlane      = int32_t (WINAPI*)(void*, uint32_t);
using FnBinkNextFrame         = void    (WINAPI*)(void*);
using FnBinkGetFrameBufInfo   = void    (WINAPI*)(void*, void*);
using FnBinkRegFrameBufs      = void    (WINAPI*)(void*, void*);
using FnBinkAllocFrameBufs    = void    (WINAPI*)(void*, void*, uint32_t);
using FnBinkGetGpuBufInfo     = void    (WINAPI*)(void*, void*);
using FnBinkRegGpuBufs        = void    (WINAPI*)(void*, void*);
using FnBinkCopyToBuffer      = int32_t (WINAPI*)(void*, void*, int32_t, uint32_t, uint32_t, uint32_t, uint32_t);
using FnBinkCopyToBufferRect  = int32_t (WINAPI*)(void*, void*, int32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
using FnBinkStartAsyncThread  = int32_t (WINAPI*)(int32_t, const void*);
using FnMFStartup             = HRESULT (WINAPI*)(ULONG, DWORD);
using FnMFCreateSrcReader     = HRESULT (WINAPI*)(void*, void*, void**);

static FnBinkSetSoundSystem    g_orig_bink_set_snd = nullptr;
static FnBinkOpenWithOptions   g_orig_bink_open_opt = nullptr;
static FnBinkOpenXAudio2       g_orig_bink_open_xa2 = nullptr;
static FnBinkClose             g_orig_bink_close = nullptr;
static FnBinkPause             g_orig_bink_pause = nullptr;
static FnBinkSetVolume         g_orig_bink_set_vol = nullptr;
static FnBinkSetSoundOnOff     g_orig_bink_snd_onoff = nullptr;
static FnBinkShouldSkip        g_orig_bink_should_skip = nullptr;
static FnBinkWait              g_orig_bink_wait = nullptr;
static FnBinkGoto              g_orig_bink_goto = nullptr;
static FnBinkDoFrame           g_orig_bink_doframe = nullptr;
static FnBinkDoFrameAsyncMulti g_orig_bink_doframe_am = nullptr;
static FnBinkDoFrameAsyncWait  g_orig_bink_doframe_wait = nullptr;
static FnBinkDoFramePlane      g_orig_bink_doframe_plane = nullptr;
static FnBinkNextFrame         g_orig_bink_nextframe = nullptr;
static FnBinkGetFrameBufInfo   g_orig_bink_get_fb_info = nullptr;
static FnBinkRegFrameBufs      g_orig_bink_reg_fb = nullptr;
static FnBinkAllocFrameBufs    g_orig_bink_alloc_fb = nullptr;
static FnBinkGetGpuBufInfo     g_orig_bink_get_gpu_info = nullptr;
static FnBinkRegGpuBufs        g_orig_bink_reg_gpu = nullptr;
static FnBinkCopyToBuffer      g_orig_bink_copy_buf = nullptr;
static FnBinkCopyToBufferRect  g_orig_bink_copy_buf_rect = nullptr;
static FnBinkStartAsyncThread  g_orig_bink_start_async = nullptr;
static FnMFStartup             g_orig_mf_startup = nullptr;
static FnMFCreateSrcReader     g_orig_mf_create_reader = nullptr;

static std::atomic<uintptr_t> g_bink_last_fb_set{0};
static std::atomic<uintptr_t> g_bink_last_y_ptr{0};
static std::atomic<uint32_t>  g_bink_last_y_pitch{0};
static std::atomic<uint32_t>  g_bink_last_y_h{0};

struct BinkPlaneSlot {
    uint64_t y_ptr  = 0;
    uint64_t cr_ptr = 0;
    uint64_t cb_ptr = 0;
};

struct BinkActiveMovie {
    uintptr_t bnk          = 0;
    uintptr_t fb_set       = 0;
    uint32_t  total_frames = 0;
    uint32_t  y_w          = 0;
    uint32_t  y_h          = 0;
    uint32_t  y_pitch      = 0;
    uint32_t  c_w          = 0;
    uint32_t  c_h          = 0;
    uint32_t  c_pitch      = 0;
    uint32_t  active_slot  = 0;
    uint64_t  decode_seq   = 0;
    uint32_t  hdr_flags    = 0; // hdr[8] (bnk+0x20); bit0=1 => TV in-world
    uint64_t  last_decode_tick_ms = 0;
    uint64_t  paused_tick_ms      = 0;
    bool      active       = false;
    bool      paused       = false;
    std::array<BinkPlaneSlot, 4> slots{};
};

static std::mutex g_bink_movie_mtx;
// v0.11 Ronda 1: hasta 8 handles bnk concurrentes (FMV + TVs in-world en paralelo).
static constexpr size_t kMaxBinkMovies = 8;
static std::array<BinkActiveMovie, kMaxBinkMovies> g_bink_movies{};

// Atomicos globales recomputados desde la tabla (declarados antes de su uso).
static std::atomic<uintptr_t> g_bink_active_bnk{0};
static std::atomic<bool> g_bink_video_playing{false};
static std::atomic<uint32_t> g_bink_active_width{0};
static std::atomic<uint64_t> g_bink_decode_seq_atomic{0};
static std::atomic<uint64_t> g_bink_last_decode_tick_ms{0};

static BinkActiveMovie* bink_find_locked(uintptr_t bnk) {
    if (bnk == 0) return nullptr;
    for (auto& m : g_bink_movies) {
        if (m.bnk == bnk) return &m;
    }
    return nullptr;
}

static BinkActiveMovie* bink_find_or_alloc_locked(uintptr_t bnk) {
    if (BinkActiveMovie* found = bink_find_locked(bnk)) return found;
    for (auto& m : g_bink_movies) {
        if (m.bnk == 0 || !m.active) return &m;
    }
    // Tabla llena: reutiliza el slot inactivo mas antiguo (menor seq).
    BinkActiveMovie* best = nullptr;
    for (auto& m : g_bink_movies) {
        if (!m.active && (!best || m.decode_seq < best->decode_seq)) best = &m;
    }
    return best;
}

static uint32_t bink_read_hdr_flags(uintptr_t bnk) {
    uint32_t hdr[9]{};
    if (bnk && safe_read_u32_array(reinterpret_cast<const void*>(bnk), hdr, 9)) {
        return hdr[8];
    }
    return 0;
}

// Recomputa atomicos globales desde la tabla (mayor area FMV activa decodificando; ignora TVs in-world).
static void bink_recompute_globals_locked() {
    const BinkActiveMovie* best = nullptr;
    uint64_t best_area = 0;
    for (const auto& m : g_bink_movies) {
        if (!m.active || m.paused || m.decode_seq == 0) continue;
        if ((m.hdr_flags & 0x1u) != 0u) continue; // TV in-world nunca pausa workers DXIL
        const uint64_t area = static_cast<uint64_t>(m.y_w) * m.y_h;
        if (area > best_area) { best_area = area; best = &m; }
    }
    if (best) {
        g_bink_video_playing.store(true, std::memory_order_release);
        g_bink_active_width.store(best->y_w, std::memory_order_release);
        g_bink_decode_seq_atomic.store(best->decode_seq, std::memory_order_release);
        g_bink_last_decode_tick_ms.store(best->last_decode_tick_ms, std::memory_order_release);
        g_bink_active_bnk.store(best->bnk, std::memory_order_release);
    } else {
        g_bink_video_playing.store(false, std::memory_order_release);
        g_bink_active_width.store(0, std::memory_order_release);
        g_bink_last_decode_tick_ms.store(0, std::memory_order_release);
    }
}
static std::atomic<uint32_t> g_bink_started_threads_mask{0};

static std::atomic<uint64_t> g_bink_skip_calls{0};
static std::atomic<uint64_t> g_bink_skip_yes{0};
static std::atomic<uint64_t> g_bink_wait_calls{0};
static std::atomic<uint64_t> g_bink_wait_yes{0};

static thread_local int g_bink_in_close = 0;
static thread_local int g_bink_in_pause = 0;
static thread_local int g_bink_in_frame = 0;

struct ScopedThreadCounter {
    int& ref;
    explicit ScopedThreadCounter(int& r) : ref(r) { ++ref; }
    ~ScopedThreadCounter() { --ref; }
};

static int32_t WINAPI Hooked_BinkSetSoundSystem(void* openFn, uintptr_t param) {
    const std::string cb_mod = addr_to_module(openFn);
    const int32_t r = g_orig_bink_set_snd(openFn, param);
    spdlog::info("[AudioEvent] t={:.1f}s Bink::SetSoundSystem(fn_mod={} fn=0x{:X} param=0x{:X}) -> {}",
                 tel_elapsed_sec(), cb_mod, reinterpret_cast<uintptr_t>(openFn), param, r);
    return r;
}

static void log_bink_summary(void* bnk, const char* tag) {
    if (!bnk) return;
    uint32_t hdr[14]{};
    if (safe_read_u32_array(bnk, hdr, 14)) {
        spdlog::info("[AudioEvent] t={:.1f}s Bink::Hdr({} {}x{} frames={} cur={} fps={}/{} flg=0x{:X})",
                     tel_elapsed_sec(), tag, hdr[0], hdr[1], hdr[2], hdr[3], hdr[5], hdr[6], hdr[8]);
    }
}

static void* WINAPI Hooked_BinkOpenWithOptions(const char* name, const void* opts, uint32_t flags) {
    void* bnk = g_orig_bink_open_opt(name, opts, flags);
    const uint64_t n = g_tel.bink_open.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 4) {
        std::string nm;
        if (!safe_read_cstr(name, nm)) nm = "<ptr>";
        spdlog::info("[AudioEvent] t={:.1f}s Bink::OpenWithOptions(#{} flags=0x{:X} name='{}') -> 0x{:X}",
                     tel_elapsed_sec(), n, flags, nm, reinterpret_cast<uintptr_t>(bnk));
    }
    return bnk;
}

static void* WINAPI Hooked_BinkOpenXAudio2(uintptr_t param) {
    void* r = g_orig_bink_open_xa2(param);
    spdlog::info("[AudioEvent] t={:.1f}s Bink::OpenXAudio2(param=0x{:X}) -> 0x{:X}",
                 tel_elapsed_sec(), param, reinterpret_cast<uintptr_t>(r));
    return r;
}

static void WINAPI Hooked_BinkClose(void* bnk) {
    ScopedThreadCounter close_guard(g_bink_in_close);
    uintptr_t cur = reinterpret_cast<uintptr_t>(bnk);
    {
        std::lock_guard lk(g_bink_movie_mtx);
        if (cur != 0) {
            // Libera solo el slot del handle cerrado (sin tocar otros clips abiertos).
            if (BinkActiveMovie* m = bink_find_locked(cur)) {
                *m = BinkActiveMovie{};
            }
            bink_recompute_globals_locked();
            bool any_active = false;
            for (const auto& mm : g_bink_movies) any_active = any_active || mm.active;
            if (!any_active) {
                g_bink_last_y_ptr.store(0, std::memory_order_relaxed);
                g_bink_last_y_pitch.store(0, std::memory_order_relaxed);
                g_bink_last_y_h.store(0, std::memory_order_relaxed);
                g_bink_last_fb_set.store(0, std::memory_order_relaxed);
            }
        }
    }
    const bool is_active = (cur != 0) && g_bink_active_bnk.compare_exchange_strong(cur, 0, std::memory_order_relaxed);
    if (is_active) {
        log_bink_summary(bnk, "Close");
        spdlog::info("[AudioEvent] t={:.1f}s Bink::Close(active=1 bnk=0x{:X} frames={} next={})",
                     tel_elapsed_sec(), reinterpret_cast<uintptr_t>(bnk),
                     g_tel.bink_doframe.load(std::memory_order_relaxed),
                     g_tel.bink_nextframe.load(std::memory_order_relaxed));
    }
    g_orig_bink_close(bnk);
}

static int32_t WINAPI Hooked_BinkPause(void* bnk, int32_t pause) {
    ScopedThreadCounter pause_guard(g_bink_in_pause);
    const int32_t r = g_orig_bink_pause(bnk, pause);
    if (bnk) {
        std::lock_guard lk(g_bink_movie_mtx);
        if (BinkActiveMovie* m = bink_find_locked(reinterpret_cast<uintptr_t>(bnk))) {
            if (m->active) {
                m->paused = (pause != 0);
                m->paused_tick_ms = m->paused ? GetTickCount64() : 0ULL;
                bink_recompute_globals_locked();
            }
        }
    }
    if (g_bink_in_close == 0) {
        static std::atomic<uint32_t> n{0};
        if (n.fetch_add(1, std::memory_order_relaxed) < 8) {
            spdlog::info("[AudioEvent] t={:.1f}s Bink::Pause(bnk=0x{:X} pause={}) -> {}",
                         tel_elapsed_sec(), reinterpret_cast<uintptr_t>(bnk), pause, r);
        }
    }
    return r;
}

static void WINAPI Hooked_BinkSetVolume(void* bnk, uint32_t trackId, int32_t vol) {
    static std::atomic<uint32_t> n{0};
    if (n.fetch_add(1, std::memory_order_relaxed) < 8) {
        spdlog::info("[AudioEvent] t={:.1f}s Bink::SetVolume(bnk=0x{:X} trk={} vol={})",
                     tel_elapsed_sec(), reinterpret_cast<uintptr_t>(bnk), trackId, vol);
    }
    g_orig_bink_set_vol(bnk, trackId, vol);
}

// Bink2's internal A/V sync watchdog invokes BinkSetSoundOnOff(bnk, 0) + (bnk, 1)
// whenever video decoding falls behind the movie's nominal 30 FPS rate. On the
// game's custom Spatial Audio sound system, that reset flushes the audio buffer
// and requires ~18-20 decoded frames to refill, causing permanent silence at low FPS.
// Suppress only Bink2Scarlett-internal mid-playback resync toggles while preserving
// all game-initiated mute/unmute calls and BinkClose/BinkPause teardown calls.
static int32_t WINAPI Hooked_BinkSetSoundOnOff(void* bnk, int32_t onoff) {
    const std::string caller = addr_to_module(_ReturnAddress());
    g_tel.bink_snd_onoff.fetch_add(1, std::memory_order_relaxed);
    const bool is_internal_resync =
        (bnk != nullptr) &&
        (caller == "Bink2Scarlett.dll") &&
        (g_bink_in_close == 0) &&
        (g_bink_in_pause == 0);
    if (is_internal_resync) {
        g_tel.bink_snd_resync_sup.fetch_add(1, std::memory_order_relaxed);
    }
    const int32_t r = is_internal_resync ? onoff : g_orig_bink_snd_onoff(bnk, onoff);
    static std::atomic<uint32_t> n{0};
    if (n.fetch_add(1, std::memory_order_relaxed) < 6) {
        uint32_t hdr[8]{};
        safe_read_u32_array(bnk, hdr, 8);
        spdlog::info("[AudioEvent] t={:.1f}s Bink::SetSoundOnOff(from={} onoff={} cur={}/{} fps={}/{} in_frm={} sup={}) -> {}",
                     tel_elapsed_sec(), caller, onoff, hdr[3], hdr[2], hdr[5], hdr[6],
                     g_bink_in_frame > 0 ? 1 : 0, is_internal_resync ? 1 : 0, r);
    }
    return r;
}

static int32_t WINAPI Hooked_BinkShouldSkip(void* bnk) {
    const int32_t r = g_orig_bink_should_skip(bnk);
    g_bink_skip_calls.fetch_add(1, std::memory_order_relaxed);
    if (r) g_bink_skip_yes.fetch_add(1, std::memory_order_relaxed);
    return r;
}

static int32_t WINAPI Hooked_BinkWait(void* bnk) {
    ScopedThreadCounter frame_guard(g_bink_in_frame);
    const int32_t r = g_orig_bink_wait(bnk);
    g_bink_wait_calls.fetch_add(1, std::memory_order_relaxed);
    if (r) g_bink_wait_yes.fetch_add(1, std::memory_order_relaxed);
    return r;
}

static void WINAPI Hooked_BinkGoto(void* bnk, uint32_t frame, int32_t flags) {
    static std::atomic<uint32_t> n{0};
    if (n.fetch_add(1, std::memory_order_relaxed) < 8) {
        spdlog::info("[AudioEvent] t={:.1f}s Bink::Goto(bnk=0x{:X} frame={} flg=0x{:X})",
                     tel_elapsed_sec(), reinterpret_cast<uintptr_t>(bnk), frame, flags);
    }
    g_orig_bink_goto(bnk, frame, flags);
}

static int32_t WINAPI Hooked_BinkDoFrame(void* bnk) {
    ScopedThreadCounter frame_guard(g_bink_in_frame);
    g_bink_active_bnk.store(reinterpret_cast<uintptr_t>(bnk), std::memory_order_relaxed);
    const uint64_t n = g_tel.bink_doframe.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n == 1) {
        spdlog::info("[AudioEvent] t={:.1f}s Bink::DoFrame(#1 bnk=0x{:X})",
                     tel_elapsed_sec(), reinterpret_cast<uintptr_t>(bnk));
        log_bink_summary(bnk, "F1");
    }
    return g_orig_bink_doframe(bnk);
}

static int32_t WINAPI Hooked_BinkDoFrameAsyncMulti(void* bnk, uint32_t* threads, int32_t count) {
    ScopedThreadCounter frame_guard(g_bink_in_frame);
    g_bink_active_bnk.store(reinterpret_cast<uintptr_t>(bnk), std::memory_order_relaxed);
    const uint64_t n = g_tel.bink_doframe.fetch_add(1, std::memory_order_relaxed) + 1;
    uint32_t expanded_threads[8]{};
    uint32_t* use_threads = threads;
    int32_t use_count = count;
    if (bnk && count > 0 && count < 4) {
        bool is_4k_movie = false;
        {
            std::lock_guard lk(g_bink_movie_mtx);
            const BinkActiveMovie* m = bink_find_locked(reinterpret_cast<uintptr_t>(bnk));
            is_4k_movie = m && m->active && m->y_w >= 1920;
        }
        if (is_4k_movie) {
            const uint32_t mask = g_bink_started_threads_mask.load(std::memory_order_relaxed);
            int32_t avail = 0;
            for (uint32_t i = 0; i < 8u && avail < 4; ++i) {
                if (mask & (1u << i)) expanded_threads[avail++] = i;
            }
            if (avail > count) {
                use_threads = expanded_threads;
                use_count = avail;
                static std::atomic<bool> logged_expand{false};
                if (!logged_expand.exchange(true, std::memory_order_relaxed)) {
                    spdlog::info("[Bink2-API] Expanded DoFrameAsyncMulti threads {} -> {} for 4K decode", count, use_count);
                }
            }
        }
    }
    if (n == 1) {
        spdlog::info("[AudioEvent] t={:.1f}s Bink::DoFrameAsyncMulti(#1 bnk=0x{:X} threads={})",
                     tel_elapsed_sec(), reinterpret_cast<uintptr_t>(bnk), use_count);
        log_bink_summary(bnk, "F1");
    }
    return g_orig_bink_doframe_am(bnk, use_threads, use_count);
}

static void WINAPI Hooked_BinkNextFrame(void* bnk) {
    ScopedThreadCounter frame_guard(g_bink_in_frame);
    g_tel.bink_nextframe.fetch_add(1, std::memory_order_relaxed);
    g_orig_bink_nextframe(bnk);
}

static uint32_t bink_probe_nz_stride(uintptr_t ptr, uint32_t pitch, uint32_t h, uint32_t& mid_nz) {
    mid_nz = 0;
    if (ptr < 0x10000ULL) return 0;
    uint32_t nz = 0;
    uint32_t buf[64]{};
    if (safe_read_u32_array(reinterpret_cast<const void*>(ptr), buf, 64)) {
        for (uint32_t v : buf) if (v) ++nz;
    }
    const size_t mid_off = (pitch > 0 && h > 0) ? (static_cast<size_t>(pitch) * (h / 2u)) : (512u * 1024u);
    if (safe_read_u32_array(reinterpret_cast<const void*>(ptr + mid_off), buf, 64)) {
        for (uint32_t v : buf) if (v) ++mid_nz;
    }
    return nz;
}

static void WINAPI Hooked_BinkGetFrameBuffersInfo(void* bnk, void* set) {
    g_orig_bink_get_fb_info(bnk, set);
    static std::atomic<uint32_t> n{0};
    if (n.fetch_add(1, std::memory_order_relaxed) < 8) {
        uint32_t dw[16]{};
        safe_read_u32_array(set, dw, 16);
        spdlog::info("[Bink2-API] GetFrameBuffersInfo(bnk=0x{:X} set=0x{:X}) total={} YA={}x{} cRcB={}x{} frameNum={} dw6..11=[{:X} {:X} {:X} {:X} {:X} {:X}]",
                     reinterpret_cast<uintptr_t>(bnk), reinterpret_cast<uintptr_t>(set),
                     dw[0], dw[1], dw[2], dw[3], dw[4], dw[5],
                     dw[6], dw[7], dw[8], dw[9], dw[10], dw[11]);
    }
}

static void WINAPI Hooked_BinkRegisterFrameBuffers(void* bnk, void* set) {
    uint32_t dw_pre[96]{};
    const bool ok_pre = safe_read_u32_array(set, dw_pre, 96);
    if (ok_pre) {
        const uint32_t total = dw_pre[0];
        const uint32_t y_w   = dw_pre[1];
        const uint32_t y_h   = dw_pre[2];
        const uint32_t c_w   = dw_pre[3];
        const uint32_t c_h   = dw_pre[4];
        if (total >= 1 && total <= 4 && y_w >= 640 && y_h >= 360 && c_w >= 320 && c_h >= 180) {
            const uint64_t y0_ptr  = static_cast<uint64_t>(dw_pre[6])  | (static_cast<uint64_t>(dw_pre[7])  << 32);
            const uint64_t cr0_ptr = static_cast<uint64_t>(dw_pre[10]) | (static_cast<uint64_t>(dw_pre[11]) << 32);
            const uint32_t y_lo = static_cast<uint32_t>(y0_ptr & 0xFFFULL);
            const uint32_t c_lo = static_cast<uint32_t>(cr0_ptr & 0xFFFULL);
            const uint32_t fix_y_pitch = (y_lo >= y_w) ? y_lo : ((y_w + 255u) & ~255u);
            const uint32_t fix_c_pitch = (c_lo >= c_w) ? c_lo : ((c_w + 255u) & ~255u);
            auto* out_dw = reinterpret_cast<uint32_t*>(set);
            bool patched = false;
            for (uint32_t i = 0; i < total; ++i) {
                const uint32_t b = 6u + i * 20u;
                // YPlane (+0x00 ptr, +0x08 Allocate, +0x0C BufferPitch)
                if (dw_pre[b + 2] != 0 && dw_pre[b + 3] < y_w) {
                    out_dw[b + 3] = fix_y_pitch;
                    patched = true;
                }
                // cRPlane
                if (dw_pre[b + 6] != 0 && dw_pre[b + 7] < c_w) {
                    out_dw[b + 7] = fix_c_pitch;
                    patched = true;
                }
                // cBPlane
                if (dw_pre[b + 10] != 0 && dw_pre[b + 11] < c_w) {
                    out_dw[b + 11] = fix_c_pitch;
                    patched = true;
                }
            }
            if (patched) {
                spdlog::info("[Bink2-API] Patched BINKPLANE BufferPitch before RegisterFrameBuffers: Y {} -> {}, Cr/Cb {} -> {} (pre dw[8..13]=[{:X} {:X} {:X} {:X} {:X} {:X}])",
                             dw_pre[9], fix_y_pitch, dw_pre[13], fix_c_pitch,
                             dw_pre[8], dw_pre[9], dw_pre[10], dw_pre[11], dw_pre[12], dw_pre[13]);
            }
        }
    }
    g_orig_bink_reg_fb(bnk, set);
    g_bink_last_fb_set.store(reinterpret_cast<uintptr_t>(set), std::memory_order_relaxed);
    uint32_t dw[96]{};
    const bool ok = safe_read_u32_array(set, dw, 96);
    if (ok) {
        const uint32_t total = dw[0];
        const uint32_t y_w   = dw[1];
        const uint32_t y_h   = dw[2];
        const uint32_t c_w   = dw[3];
        const uint32_t c_h   = dw[4];
        const uint32_t fnum  = dw[5];
        if (total >= 1 && total <= 4 && y_w >= 640 && y_h >= 360 && c_w >= 320 && c_h >= 180) {
            std::array<BinkPlaneSlot, 4> parsed{};
            bool any_valid = false;
            for (uint32_t i = 0; i < total; ++i) {
                const uint32_t b = 6u + i * 20u; // +0x18 + i * 0x50
                parsed[i].y_ptr  = static_cast<uint64_t>(dw[b + 0]) | (static_cast<uint64_t>(dw[b + 1]) << 32);
                parsed[i].cr_ptr = static_cast<uint64_t>(dw[b + 4]) | (static_cast<uint64_t>(dw[b + 5]) << 32);
                parsed[i].cb_ptr = static_cast<uint64_t>(dw[b + 8]) | (static_cast<uint64_t>(dw[b + 9]) << 32);
                if (parsed[i].y_ptr >= 0x10000ULL && parsed[i].cr_ptr >= 0x10000ULL && parsed[i].cb_ptr >= 0x10000ULL) {
                    any_valid = true;
                }
            }
            if (any_valid) {
                const uint32_t y_lo = static_cast<uint32_t>(parsed[0].y_ptr & 0xFFFULL);
                const uint32_t c_lo = static_cast<uint32_t>(parsed[0].cr_ptr & 0xFFFULL);
                const uint32_t y_pitch = (y_lo >= y_w) ? y_lo : ((y_w + 255u) & ~255u);
                const uint32_t c_pitch = (c_lo >= c_w) ? c_lo : ((c_w + 255u) & ~255u);
                std::lock_guard lk(g_bink_movie_mtx);
                const uintptr_t new_bnk = reinterpret_cast<uintptr_t>(bnk);
                BinkActiveMovie* slot = bink_find_or_alloc_locked(new_bnk);
                if (slot) {
                    if (slot->bnk != new_bnk) {
                        slot->decode_seq = 0;
                        slot->last_decode_tick_ms = 0;
                    }
                    *slot = BinkActiveMovie{};
                    slot->bnk          = new_bnk;
                    slot->fb_set       = reinterpret_cast<uintptr_t>(set);
                    slot->total_frames = total;
                    slot->y_w          = y_w;
                    slot->y_h          = y_h;
                    slot->y_pitch      = y_pitch;
                    slot->c_w          = c_w;
                    slot->c_h          = c_h;
                    slot->c_pitch      = c_pitch;
                    slot->active_slot  = fnum % total;
                    slot->slots        = parsed;
                    slot->active       = true;
                    slot->paused       = false;
                    slot->hdr_flags    = bink_read_hdr_flags(new_bnk);
                    bink_recompute_globals_locked();
                    spdlog::info("[Bink2-API] Tracked movie bnk=0x{:X} total={} Y={}x{}(pitch={}) C={}x{}(pitch={}) hdr=0x{:X} s0=[Y=0x{:X} Cr=0x{:X} Cb=0x{:X}]",
                                 slot->bnk, total, y_w, y_h, y_pitch, c_w, c_h, c_pitch, slot->hdr_flags,
                                 parsed[0].y_ptr, parsed[0].cr_ptr, parsed[0].cb_ptr);
                }
            }
        }
    }
    static std::atomic<uint32_t> n{0};
    if (ok && n.fetch_add(1, std::memory_order_relaxed) < 8) {
        spdlog::info("[Bink2-API] RegisterFrameBuffers(bnk=0x{:X} set=0x{:X}) total={} YA={}x{} cRcB={}x{} fnum={}",
                     reinterpret_cast<uintptr_t>(bnk), reinterpret_cast<uintptr_t>(set),
                     dw[0], dw[1], dw[2], dw[3], dw[4], dw[5]);
        for (int q = 6; q + 3 < 64; q += 6) {
            const uint64_t p0 = static_cast<uint64_t>(dw[q + 0]) | (static_cast<uint64_t>(dw[q + 1]) << 32);
            const uint64_t p1 = static_cast<uint64_t>(dw[q + 2]) | (static_cast<uint64_t>(dw[q + 3]) << 32);
            const uint64_t p2 = static_cast<uint64_t>(dw[q + 4]) | (static_cast<uint64_t>(dw[q + 5]) << 32);
            if (p0 >= 0x10000ULL && g_bink_last_y_ptr.load(std::memory_order_relaxed) == 0 && (p0 >> 44) < 0x800ULL) {
                g_bink_last_y_ptr.store(static_cast<uintptr_t>(p0), std::memory_order_relaxed);
                g_bink_last_y_pitch.store(dw[1], std::memory_order_relaxed);
                g_bink_last_y_h.store(dw[2], std::memory_order_relaxed);
            }
            if (p0 || p1 || p2) {
                spdlog::info("[Bink2-API]   RegFB +0x{:02X}: [{:016X} {:016X} {:016X}]",
                             q * 4, p0, p1, p2);
            }
        }
    }
}

static void WINAPI Hooked_BinkAllocateFrameBuffers(void* bnk, void* set, uint32_t min_align) {
    g_orig_bink_alloc_fb(bnk, set, min_align);
    static std::atomic<uint32_t> n{0};
    if (n.fetch_add(1, std::memory_order_relaxed) < 8) {
        spdlog::info("[Bink2-API] AllocateFrameBuffers(bnk=0x{:X} set=0x{:X} align={})",
                     reinterpret_cast<uintptr_t>(bnk), reinterpret_cast<uintptr_t>(set), min_align);
    }
}

static void WINAPI Hooked_BinkGetGPUDataBuffersInfo(void* bnk, void* info) {
    g_orig_bink_get_gpu_info(bnk, info);
    static std::atomic<uint32_t> n{0};
    if (n.fetch_add(1, std::memory_order_relaxed) < 8) {
        uint32_t dw[16]{};
        safe_read_u32_array(info, dw, 16);
        spdlog::info("[Bink2-API] GetGPUDataBuffersInfo(bnk=0x{:X} info=0x{:X}) dw=[{:X} {:X} {:X} {:X} {:X} {:X} {:X} {:X}]",
                     reinterpret_cast<uintptr_t>(bnk), reinterpret_cast<uintptr_t>(info),
                     dw[0], dw[1], dw[2], dw[3], dw[4], dw[5], dw[6], dw[7]);
    }
}

static void WINAPI Hooked_BinkRegisterGPUDataBuffers(void* bnk, void* info) {
    g_orig_bink_reg_gpu(bnk, info);
    static std::atomic<uint32_t> n{0};
    if (n.fetch_add(1, std::memory_order_relaxed) < 8) {
        uint64_t qw[8]{};
        uint32_t dw[16]{};
        safe_read_u32_array(info, dw, 16);
        for (int i = 0; i < 8; ++i) qw[i] = static_cast<uint64_t>(dw[i * 2]) | (static_cast<uint64_t>(dw[i * 2 + 1]) << 32);
        spdlog::info("[Bink2-API] RegisterGPUDataBuffers(bnk=0x{:X} info=0x{:X}) qw=[{:016X} {:016X} {:016X} {:016X}]",
                     reinterpret_cast<uintptr_t>(bnk), reinterpret_cast<uintptr_t>(info),
                     qw[0], qw[1], qw[2], qw[3]);
    }
}

static int32_t WINAPI Hooked_BinkDoFrameAsyncWait(void* bnk, int32_t us) {
    const int32_t r = g_orig_bink_doframe_wait(bnk, us);
    uint32_t slot_now = 0;
    uint64_t cur_y = 0, cur_cr = 0, cur_cb = 0;
    uint32_t cur_yp = 0, cur_yh = 0, cur_cp = 0, cur_ch = 0;
    uint64_t seq_now = 0;
    if (r == 1 && bnk) {
        std::lock_guard lk(g_bink_movie_mtx);
        BinkActiveMovie* m = bink_find_locked(reinterpret_cast<uintptr_t>(bnk));
        if (m && m->active && m->total_frames > 0) {
            uint32_t hdr[6]{};
            if (m->fb_set && safe_read_u32_array(reinterpret_cast<const void*>(m->fb_set), hdr, 6)) {
                m->active_slot = hdr[5] % m->total_frames;
            }
            m->decode_seq++;
            m->paused = false;
            m->paused_tick_ms = 0ULL;
            m->hdr_flags = bink_read_hdr_flags(m->bnk);
            m->last_decode_tick_ms = GetTickCount64();
            bink_recompute_globals_locked();
            slot_now = m->active_slot;
            seq_now  = m->decode_seq;
            cur_y    = m->slots[slot_now].y_ptr;
            cur_cr   = m->slots[slot_now].cr_ptr;
            cur_cb   = m->slots[slot_now].cb_ptr;
            cur_yp   = m->y_pitch;
            cur_yh   = m->y_h;
            cur_cp   = m->c_pitch;
            cur_ch   = m->c_h;
        }
    }
    static std::atomic<uint32_t> n{0};
    const uint32_t c = n.fetch_add(1, std::memory_order_relaxed);
    if (c < 8 || (c % 40u) == 0) {
        uint32_t mid_nz = 0;
        const uintptr_t yptr = cur_y ? static_cast<uintptr_t>(cur_y)
                                     : ((g_bink_in_close == 0) ? g_bink_last_y_ptr.load(std::memory_order_relaxed) : 0);
        const uint32_t top_nz = yptr ? bink_probe_nz_stride(
            yptr, cur_yp ? cur_yp : g_bink_last_y_pitch.load(std::memory_order_relaxed),
            cur_yh ? cur_yh : g_bink_last_y_h.load(std::memory_order_relaxed), mid_nz) : 0u;
        spdlog::info("[Bink2-API] DoFrameAsyncWait(#{} bnk=0x{:X} us={}) -> {} slot={} seq={} yptr=0x{:X} top_nz={} mid_nz={}",
                     c, reinterpret_cast<uintptr_t>(bnk), us, r, slot_now, seq_now, yptr, top_nz, mid_nz);
        if ((c == 3 || c == 40) && cur_y && cur_cr && cur_cb) {
            uint32_t cr_mid = 0, cb_mid = 0, y0_mid = 0;
            const uint32_t cr_top = bink_probe_nz_stride(static_cast<uintptr_t>(cur_cr), cur_cp, cur_ch, cr_mid);
            const uint32_t cb_top = bink_probe_nz_stride(static_cast<uintptr_t>(cur_cb), cur_cp, cur_ch, cb_mid);
            const uint32_t y0_top = bink_probe_nz_stride(static_cast<uintptr_t>(cur_y & ~0xFFFULL), cur_yp, cur_yh, y0_mid);
            uint32_t y_sample[4]{}, y0_sample[4]{};
            safe_read_u32_array(reinterpret_cast<const void*>(cur_y), y_sample, 4);
            safe_read_u32_array(reinterpret_cast<const void*>(cur_y & ~0xFFFULL), y0_sample, 4);
            spdlog::info("[Bink2-API] PlaneProbe(c={} slot={} y=0x{:X} cr_nz={}/{} cb_nz={}/{} y_aligned_nz={}/{} y_dw=[{:08X} {:08X}] y0_dw=[{:08X} {:08X}])",
                         c, slot_now, cur_y, cr_top, cr_mid, cb_top, cb_mid, y0_top, y0_mid,
                         y_sample[0], y_sample[1], y0_sample[0], y0_sample[1]);
        }
    }
    return r;
}

static int32_t WINAPI Hooked_BinkDoFramePlane(void* bnk, uint32_t plane) {
    const int32_t r = g_orig_bink_doframe_plane(bnk, plane);
    static std::atomic<uint32_t> n{0};
    if (n.fetch_add(1, std::memory_order_relaxed) < 8) {
        spdlog::info("[Bink2-API] DoFramePlane(bnk=0x{:X} plane={}) -> {}",
                     reinterpret_cast<uintptr_t>(bnk), plane, r);
    }
    return r;
}

static int32_t WINAPI Hooked_BinkCopyToBuffer(void* bnk, void* dest, int32_t pitch, uint32_t h, uint32_t x, uint32_t y, uint32_t flags) {
    const int32_t r = g_orig_bink_copy_buf(bnk, dest, pitch, h, x, y, flags);
    static std::atomic<uint32_t> n{0};
    if (n.fetch_add(1, std::memory_order_relaxed) < 8) {
        spdlog::info("[Bink2-API] CopyToBuffer(bnk=0x{:X} dst=0x{:X} pitch={} h={} flg=0x{:X}) -> {}",
                     reinterpret_cast<uintptr_t>(bnk), reinterpret_cast<uintptr_t>(dest), pitch, h, flags, r);
    }
    return r;
}

static int32_t WINAPI Hooked_BinkCopyToBufferRect(void* bnk, void* dest, int32_t pitch, uint32_t h, uint32_t x, uint32_t y, uint32_t sx, uint32_t sy, uint32_t sw, uint32_t sh, uint32_t flags) {
    const int32_t r = g_orig_bink_copy_buf_rect(bnk, dest, pitch, h, x, y, sx, sy, sw, sh, flags);
    static std::atomic<uint32_t> n{0};
    if (n.fetch_add(1, std::memory_order_relaxed) < 8) {
        spdlog::info("[Bink2-API] CopyToBufferRect(bnk=0x{:X} dst=0x{:X} pitch={} h={} flg=0x{:X}) -> {}",
                     reinterpret_cast<uintptr_t>(bnk), reinterpret_cast<uintptr_t>(dest), pitch, h, flags, r);
    }
    return r;
}

static int32_t WINAPI Hooked_BinkStartAsyncThread(int32_t idx, const void* param) {
    const int32_t r = g_orig_bink_start_async(idx, param);
    if (r != 0 && idx >= 0 && idx < 8) {
        g_bink_started_threads_mask.fetch_or(1u << static_cast<uint32_t>(idx), std::memory_order_relaxed);
    }
    static std::atomic<uint32_t> n{0};
    if (n.fetch_add(1, std::memory_order_relaxed) < 12) {
        spdlog::info("[Bink2-API] StartAsyncThread(idx={} param=0x{:X}) -> {}",
                     idx, reinterpret_cast<uintptr_t>(param), r);
    }
    return r;
}

static HRESULT WINAPI Hooked_MFStartup(ULONG ver, DWORD flags) {
    const HRESULT hr = g_orig_mf_startup(ver, flags);
    g_tel.mf_startup.fetch_add(1, std::memory_order_relaxed);
    spdlog::info("[AudioEvent] t={:.1f}s MF::Startup(ver=0x{:X} flg=0x{:X}) -> 0x{:08X}",
                 tel_elapsed_sec(), ver, flags, static_cast<uint32_t>(hr));
    return hr;
}

static HRESULT WINAPI Hooked_MFCreateSrcReader(void* pSrc, void* pAttr, void** ppReader) {
    const HRESULT hr = g_orig_mf_create_reader(pSrc, pAttr, ppReader);
    const uint64_t n = g_tel.mf_reader.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 8) {
        spdlog::info("[AudioEvent] t={:.1f}s MF::CreateSourceReader(#{}) -> 0x{:08X}",
                     tel_elapsed_sec(), n, static_cast<uint32_t>(hr));
    }
    return hr;
}

static std::atomic<bool> g_xa2_dll_hooked{false};
static std::atomic<bool> g_com_hooked{false};

static void hook_loaded_audio_dlls(bool allow_load) {
    auto& he = mendoza::hooks::HookEngine::instance();
    bool hooked_any = false;

    if (!g_xa2_dll_hooked.load(std::memory_order_relaxed)) {
        HMODULE hSysXa2 = GetModuleHandleW(L"XAudio2_9.dll");
        if (!hSysXa2 && allow_load) {
            hSysXa2 = LoadLibraryExW(L"XAudio2_9.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        }
        if (hSysXa2 && !g_xa2_dll_hooked.exchange(true)) {
            if (void* fn = reinterpret_cast<void*>(GetProcAddress(hSysXa2, "XAudio2Create"))) {
                if (he.install_hook(fn, reinterpret_cast<void*>(&Hooked_Sys_XAudio2Create),
                                    reinterpret_cast<void**>(&g_orig_xa2_create), "Sys::XAudio2Create") == mendoza::hooks::HookStatus::OK) {
                    hooked_any = true;
                }
            }
            if (void* fn = reinterpret_cast<void*>(GetProcAddress(hSysXa2, "XAudio2CreateWithVersionInfo"))) {
                if (he.install_hook(fn, reinterpret_cast<void*>(&Hooked_Sys_XAudio2CreateWithVersionInfo),
                                    reinterpret_cast<void**>(&g_orig_xa2_create_ver), "Sys::XAudio2CreateWithVersionInfo") == mendoza::hooks::HookStatus::OK) {
                    hooked_any = true;
                }
            }
            if (void* fn = reinterpret_cast<void*>(GetProcAddress(hSysXa2, "XAudio2CreateWithSharedContexts"))) {
                if (he.install_hook(fn, reinterpret_cast<void*>(&Hooked_Sys_XAudio2CreateWithSharedContexts),
                                    reinterpret_cast<void**>(&g_orig_xa2_create_sh), "Sys::XAudio2CreateWithSharedContexts") == mendoza::hooks::HookStatus::OK) {
                    hooked_any = true;
                }
            }
            spdlog::info("[XAudio2Shim] Installed native XAudio2_9.dll hooks (Create/WithVer/WithShared)");
        }
    }

    if (!g_com_hooked.load(std::memory_order_relaxed)) {
        HMODULE hCom = GetModuleHandleW(L"combase.dll");
        if (!hCom) hCom = GetModuleHandleW(L"ole32.dll");
        if (hCom && !g_com_hooked.exchange(true)) {
            if (void* fn = reinterpret_cast<void*>(GetProcAddress(hCom, "CoCreateInstance"))) {
                if (he.install_hook(fn, reinterpret_cast<void*>(&Hooked_CoCreateInstance),
                                    reinterpret_cast<void**>(&g_orig_co_create), "COM::CoCreateInstance") == mendoza::hooks::HookStatus::OK) {
                    hooked_any = true;
                    spdlog::info("[XAudio2Shim] Installed CoCreateInstance WASAPI observer hook");
                }
            }
            if (void* fn = reinterpret_cast<void*>(GetProcAddress(hCom, "CoCreateInstanceEx"))) {
                if (he.install_hook(fn, reinterpret_cast<void*>(&Hooked_CoCreateInstanceEx),
                                    reinterpret_cast<void**>(&g_orig_co_create_ex), "COM::CoCreateInstanceEx") == mendoza::hooks::HookStatus::OK) {
                    hooked_any = true;
                }
            }
        }
    }

    if (!g_winmm_hooked.load(std::memory_order_relaxed)) {
        HMODULE hWinmm = GetModuleHandleW(L"winmm.dll");
        if (hWinmm && !g_winmm_hooked.exchange(true)) {
            if (void* fn = reinterpret_cast<void*>(GetProcAddress(hWinmm, "waveOutOpen"))) {
                if (he.install_hook(fn, reinterpret_cast<void*>(&Hooked_waveOutOpen),
                                    reinterpret_cast<void**>(&g_orig_waveout_open), "WINMM::waveOutOpen") == mendoza::hooks::HookStatus::OK) {
                    hooked_any = true;
                }
            }
            if (void* fn = reinterpret_cast<void*>(GetProcAddress(hWinmm, "waveOutWrite"))) {
                if (he.install_hook(fn, reinterpret_cast<void*>(&Hooked_waveOutWrite),
                                    reinterpret_cast<void**>(&g_orig_waveout_write), "WINMM::waveOutWrite") == mendoza::hooks::HookStatus::OK) {
                    hooked_any = true;
                }
            }
        }
    }

    if (allow_load && !g_mmdev_dll_hooked.load(std::memory_order_relaxed)) {
        HMODULE hMm = GetModuleHandleW(L"MMDevApi.dll");
        if (!hMm) hMm = LoadLibraryExW(L"MMDevApi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (hMm && !g_mmdev_dll_hooked.exchange(true)) {
            if (void* fn = reinterpret_cast<void*>(GetProcAddress(hMm, "ActivateAudioInterfaceAsync"))) {
                if (he.install_hook(fn, reinterpret_cast<void*>(&Hooked_ActivateAudioInterfaceAsync),
                                    reinterpret_cast<void**>(&g_orig_act_audio_async), "MMDevApi::ActivateAudioInterfaceAsync") == mendoza::hooks::HookStatus::OK) {
                    hooked_any = true;
                    spdlog::info("[XAudio2Shim] Installed native MMDevApi.dll hooks");
                }
            }
        }
    }

    if (!g_bink_hooked.load(std::memory_order_relaxed)) {
        HMODULE hBink = GetModuleHandleW(L"Bink2Scarlett.dll");
        if (hBink && !g_bink_hooked.exchange(true)) {
            auto hook_bink = [&](const char* name, void* detour, void** orig) {
                if (void* fn = reinterpret_cast<void*>(GetProcAddress(hBink, name))) {
                    if (he.install_hook(fn, detour, orig, name) == mendoza::hooks::HookStatus::OK) {
                        hooked_any = true;
                    }
                }
            };
            hook_bink("BinkSetSoundSystem",   reinterpret_cast<void*>(&Hooked_BinkSetSoundSystem),   reinterpret_cast<void**>(&g_orig_bink_set_snd));
            hook_bink("BinkOpenWithOptions",  reinterpret_cast<void*>(&Hooked_BinkOpenWithOptions),  reinterpret_cast<void**>(&g_orig_bink_open_opt));
            hook_bink("BinkOpenXAudio2",      reinterpret_cast<void*>(&Hooked_BinkOpenXAudio2),      reinterpret_cast<void**>(&g_orig_bink_open_xa2));
            hook_bink("BinkClose",            reinterpret_cast<void*>(&Hooked_BinkClose),            reinterpret_cast<void**>(&g_orig_bink_close));
            hook_bink("BinkPause",            reinterpret_cast<void*>(&Hooked_BinkPause),            reinterpret_cast<void**>(&g_orig_bink_pause));
            hook_bink("BinkSetVolume",        reinterpret_cast<void*>(&Hooked_BinkSetVolume),        reinterpret_cast<void**>(&g_orig_bink_set_vol));
            hook_bink("BinkSetSoundOnOff",    reinterpret_cast<void*>(&Hooked_BinkSetSoundOnOff),    reinterpret_cast<void**>(&g_orig_bink_snd_onoff));
            hook_bink("BinkShouldSkip",       reinterpret_cast<void*>(&Hooked_BinkShouldSkip),       reinterpret_cast<void**>(&g_orig_bink_should_skip));
            hook_bink("BinkWait",             reinterpret_cast<void*>(&Hooked_BinkWait),             reinterpret_cast<void**>(&g_orig_bink_wait));
            hook_bink("BinkGoto",             reinterpret_cast<void*>(&Hooked_BinkGoto),             reinterpret_cast<void**>(&g_orig_bink_goto));
            hook_bink("BinkDoFrame",          reinterpret_cast<void*>(&Hooked_BinkDoFrame),          reinterpret_cast<void**>(&g_orig_bink_doframe));
            hook_bink("BinkDoFrameAsyncMulti",reinterpret_cast<void*>(&Hooked_BinkDoFrameAsyncMulti),reinterpret_cast<void**>(&g_orig_bink_doframe_am));
            hook_bink("BinkDoFrameAsyncWait", reinterpret_cast<void*>(&Hooked_BinkDoFrameAsyncWait), reinterpret_cast<void**>(&g_orig_bink_doframe_wait));
            hook_bink("BinkDoFramePlane",     reinterpret_cast<void*>(&Hooked_BinkDoFramePlane),     reinterpret_cast<void**>(&g_orig_bink_doframe_plane));
            hook_bink("BinkNextFrame",        reinterpret_cast<void*>(&Hooked_BinkNextFrame),        reinterpret_cast<void**>(&g_orig_bink_nextframe));
            hook_bink("BinkGetFrameBuffersInfo",  reinterpret_cast<void*>(&Hooked_BinkGetFrameBuffersInfo),  reinterpret_cast<void**>(&g_orig_bink_get_fb_info));
            hook_bink("BinkRegisterFrameBuffers", reinterpret_cast<void*>(&Hooked_BinkRegisterFrameBuffers), reinterpret_cast<void**>(&g_orig_bink_reg_fb));
            hook_bink("BinkAllocateFrameBuffers", reinterpret_cast<void*>(&Hooked_BinkAllocateFrameBuffers), reinterpret_cast<void**>(&g_orig_bink_alloc_fb));
            hook_bink("BinkGetGPUDataBuffersInfo",reinterpret_cast<void*>(&Hooked_BinkGetGPUDataBuffersInfo),reinterpret_cast<void**>(&g_orig_bink_get_gpu_info));
            hook_bink("BinkRegisterGPUDataBuffers",reinterpret_cast<void*>(&Hooked_BinkRegisterGPUDataBuffers),reinterpret_cast<void**>(&g_orig_bink_reg_gpu));
            hook_bink("BinkCopyToBuffer",     reinterpret_cast<void*>(&Hooked_BinkCopyToBuffer),     reinterpret_cast<void**>(&g_orig_bink_copy_buf));
            hook_bink("BinkCopyToBufferRect", reinterpret_cast<void*>(&Hooked_BinkCopyToBufferRect), reinterpret_cast<void**>(&g_orig_bink_copy_buf_rect));
            hook_bink("BinkStartAsyncThread", reinterpret_cast<void*>(&Hooked_BinkStartAsyncThread), reinterpret_cast<void**>(&g_orig_bink_start_async));
            spdlog::info("[XAudio2Shim] Installed Bink2Scarlett.dll audio resync guard & observer hooks");
        }
    }

    if (!g_mf_hooked.load(std::memory_order_relaxed)) {
        HMODULE hMf = GetModuleHandleW(L"MFPlat.dll");
        HMODULE hMfrw = GetModuleHandleW(L"MFReadWrite.dll");
        if ((hMf || hMfrw) && !g_mf_hooked.exchange(true)) {
            if (hMf) {
                if (void* fn = reinterpret_cast<void*>(GetProcAddress(hMf, "MFStartup"))) {
                    if (he.install_hook(fn, reinterpret_cast<void*>(&Hooked_MFStartup),
                                        reinterpret_cast<void**>(&g_orig_mf_startup), "MF::Startup") == mendoza::hooks::HookStatus::OK) {
                        hooked_any = true;
                    }
                }
            }
            if (hMfrw) {
                if (void* fn = reinterpret_cast<void*>(GetProcAddress(hMfrw, "MFCreateSourceReaderFromMediaSource"))) {
                    if (he.install_hook(fn, reinterpret_cast<void*>(&Hooked_MFCreateSrcReader),
                                        reinterpret_cast<void**>(&g_orig_mf_create_reader), "MF::CreateSourceReader") == mendoza::hooks::HookStatus::OK) {
                        hooked_any = true;
                    }
                }
            }
        }
    }

    if (hooked_any) {
        he.enable_all();
    }
}

static void try_install_deferred_audio_hooks() {
    hook_loaded_audio_dlls(true);
}

struct ShapeContextSnapshot {
    std::mutex mtx;
    void*    src_array = nullptr;     uint32_t num_src = 0;
    void*    eq_array = nullptr;      uint32_t num_eq = 0;
    void*    filtvol_array = nullptr; uint32_t num_fv = 0;
    void*    dma_array = nullptr;     uint32_t num_dma = 0;
    void*    xma_array = nullptr;     uint32_t num_xma = 0;
    void*    pcm_array = nullptr;     uint32_t num_pcm = 0;
};
static ShapeContextSnapshot g_shape_ctx;

static HANDLE g_tel_thread = nullptr;
static HANDLE g_tel_stop_event = nullptr;

static uint32_t count_nonzero_contexts(const void* base, uint32_t count, size_t stride = 64) {
    if (!base || count == 0) return 0;
    const auto* bytes = static_cast<const uint8_t*>(base);
    uint32_t nz = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* p = bytes + static_cast<size_t>(i) * stride;
        bool any = false;
        for (size_t k = 0; k < stride; ++k) {
            if (p[k] != 0) { any = true; break; }
        }
        if (any) ++nz;
    }
    return nz;
}

static std::string probe_audio_modules() {
    static constexpr const char* kMods[] = {
        "XAudio2_9.dll", "xaudio2_9redist.dll", "Bink2Scarlett.dll",
        "AudioSes.dll", "MMDevApi.dll", "winmm.dll",
        "AcpHal.dll", "chad.dll", "xapu.dll"
    };
    std::string out;
    for (const char* name : kMods) {
        HMODULE h = GetModuleHandleA(name);
        if (!h) continue;
        char path[MAX_PATH]{};
        DWORD len = GetModuleFileNameA(h, path, MAX_PATH);
        if (!out.empty()) out += "; ";
        out += name;
        out += "=";
        out += (len > 0 && len < MAX_PATH) ? std::string(path, len) : "<loaded>";
    }
    return out;
}

static DWORD WINAPI audio_telemetry_thread(LPVOID) {
    SetThreadDescription(GetCurrentThread(), L"Mendoza Audio Telemetry");
    try_install_deferred_audio_hooks();
    std::string last_mods;
    for (;;) {
        const double t_sec = tel_elapsed_sec();

        std::string mods = probe_audio_modules();
        if (mods != last_mods) {
            last_mods = mods;
            spdlog::info("[AudioModules] t={:.1f}s {}", t_sec, mods);
        }

        uint32_t xma_nz = 0, xma_tot = 0;
        uint32_t pcm_nz = 0, pcm_tot = 0;
        uint32_t src_nz = 0, src_tot = 0;
        uint32_t dma_nz = 0, dma_tot = 0;
        uint32_t eq_nz  = 0, eq_tot  = 0;
        uint32_t fv_nz  = 0, fv_tot  = 0;
        {
            std::lock_guard lk(g_shape_ctx.mtx);
            xma_tot = g_shape_ctx.num_xma; xma_nz = count_nonzero_contexts(g_shape_ctx.xma_array, xma_tot);
            pcm_tot = g_shape_ctx.num_pcm; pcm_nz = count_nonzero_contexts(g_shape_ctx.pcm_array, pcm_tot);
            src_tot = g_shape_ctx.num_src; src_nz = count_nonzero_contexts(g_shape_ctx.src_array, src_tot);
            dma_tot = g_shape_ctx.num_dma; dma_nz = count_nonzero_contexts(g_shape_ctx.dma_array, dma_tot);
            eq_tot  = g_shape_ctx.num_eq;  eq_nz  = count_nonzero_contexts(g_shape_ctx.eq_array,  eq_tot);
            fv_tot  = g_shape_ctx.num_fv;  fv_nz  = count_nonzero_contexts(g_shape_ctx.filtvol_array, fv_tot);
        }

        std::string voices_desc;
        size_t active_voices = 0;
        {
            std::lock_guard lk(g_xa2_mtx);
            active_voices = g_voices.size();
            size_t shown = 0;
            for (const auto& [ptr, tv] : g_voices) {
                (void)ptr;
                if (shown >= 6) break;
                if (!voices_desc.empty()) voices_desc += " ";
                voices_desc += "v#" + std::to_string(tv->id) +
                    "(fmt=" + std::to_string(tv->format_tag) +
                    ",st=" + (tv->started.load(std::memory_order_relaxed) ? "1" : "0") +
                    ",sub=" + std::to_string(tv->submits.load(std::memory_order_relaxed)) +
                    ",q=" + std::to_string(tv->last_queued.load(std::memory_order_relaxed)) +
                    ",end=" + std::to_string(tv->cb_end.load(std::memory_order_relaxed)) +
                    ",smp=" + std::to_string(tv->last_samples.load(std::memory_order_relaxed)) +
                    ",err=" + std::to_string(tv->cb_err.load(std::memory_order_relaxed)) + ")";
                ++shown;
            }
        }

        const uint64_t w_rel = g_tel.wasapi_rel_win.exchange(0, std::memory_order_relaxed);
        const uint64_t w_frm = g_tel.wasapi_frm_win.exchange(0, std::memory_order_relaxed);
        const uint64_t w_aud = g_tel.wasapi_aud_win.exchange(0, std::memory_order_relaxed);
        const uint64_t w_sil = g_tel.wasapi_sil_win.exchange(0, std::memory_order_relaxed);
        const uint64_t w_sfg = g_tel.wasapi_silflag_win.exchange(0, std::memory_order_relaxed);
        const uint64_t w_noi = g_tel.wasapi_noinfo_win.exchange(0, std::memory_order_relaxed);
        const uint32_t w_pk  = g_tel.wasapi_peak_x1000_win.exchange(0, std::memory_order_relaxed);

        const uint64_t s_beg = g_tel.sa_begin_win.exchange(0, std::memory_order_relaxed);
        const uint64_t s_end = g_tel.sa_end_win.exchange(0, std::memory_order_relaxed);
        const uint64_t s_err = g_tel.sa_err_win.exchange(0, std::memory_order_relaxed);
        const uint64_t s_act = g_tel.sa_act_obj_win.exchange(0, std::memory_order_relaxed);
        const uint64_t s_eos = g_tel.sa_eos_win.exchange(0, std::memory_order_relaxed);
        const uint64_t s_frm = g_tel.sa_frm_win.exchange(0, std::memory_order_relaxed);
        const uint64_t s_aud = g_tel.sa_aud_win.exchange(0, std::memory_order_relaxed);
        const uint64_t s_sil = g_tel.sa_sil_win.exchange(0, std::memory_order_relaxed);
        const uint32_t s_pk  = g_tel.sa_peak_x1000_win.exchange(0, std::memory_order_relaxed);

        spdlog::info(
            "[AudioTelemetry] t={:.1f}s xa2={}+{}+{} bink(o={} f={} n={} onoff={} sup={} w={}/{} sk={}/{}) "
            "sa(strm={} st={} sp={} rst={} beg={} end={} err={} act={} eos={} frm={} aud={} sil={} pk={:.3f}) "
            "wasapi(cli={} rel={} aud={} pk={:.3f}) "
            "acp(sub={} pop={}) xapu(enq={} deq={} rcnt={}) xma_nz={}/{}",
            t_sec,
            g_tel.xa2_sys_create.load(std::memory_order_relaxed),
            g_tel.xa2_sys_create_ver.load(std::memory_order_relaxed),
            g_tel.xa2_sys_create_sh.load(std::memory_order_relaxed),
            g_tel.bink_open.load(std::memory_order_relaxed),
            g_tel.bink_doframe.load(std::memory_order_relaxed),
            g_tel.bink_nextframe.load(std::memory_order_relaxed),
            g_tel.bink_snd_onoff.load(std::memory_order_relaxed),
            g_tel.bink_snd_resync_sup.load(std::memory_order_relaxed),
            g_bink_wait_yes.load(std::memory_order_relaxed),
            g_bink_wait_calls.load(std::memory_order_relaxed),
            g_bink_skip_yes.load(std::memory_order_relaxed),
            g_bink_skip_calls.load(std::memory_order_relaxed),
            g_tel.sa_streams.load(std::memory_order_relaxed),
            g_tel.sa_start.load(std::memory_order_relaxed),
            g_tel.sa_stop.load(std::memory_order_relaxed),
            g_tel.sa_reset.load(std::memory_order_relaxed),
            s_beg, s_end, s_err, s_act, s_eos, s_frm, s_aud, s_sil,
            static_cast<double>(s_pk) / 1000.0,
            g_tel.wasapi_clients.load(std::memory_order_relaxed),
            w_rel, w_aud,
            static_cast<double>(w_pk) / 1000.0,
            g_tel.acp_submit.load(std::memory_order_relaxed),
            g_tel.acp_pop.load(std::memory_order_relaxed),
            g_tel.xapu_enqueue.load(std::memory_order_relaxed),
            g_tel.xapu_dequeue.load(std::memory_order_relaxed),
            g_tel.xapu_get_rcnt.load(std::memory_order_relaxed),
            xma_nz, xma_tot);
        (void)w_frm; (void)w_sil; (void)w_sfg; (void)w_noi; (void)voices_desc; (void)active_voices;

        if (!g_tel_stop_event || WaitForSingleObject(g_tel_stop_event, 3000) == WAIT_OBJECT_0) {
            break;
        }
    }
    return 0;
}

static void ensure_telemetry_thread_started() {
    static std::atomic<bool> started{false};
    if (started.exchange(true)) return;
    g_tel_start = std::chrono::steady_clock::now();
    g_tel_start_init.store(true, std::memory_order_release);
    if (!g_tel_stop_event) {
        g_tel_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    }
    if (!g_tel_thread && g_tel_stop_event) {
        g_tel_thread = CreateThread(nullptr, 64 * 1024, &audio_telemetry_thread, nullptr,
                                    STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    }
}

void install_audio_hooks() {
    ensure_telemetry_thread_started();
    hook_loaded_audio_dlls(false);
}

uint64_t audio_command_count() { return g_audio_cmd_count.load(std::memory_order_relaxed); }
void     note_audio_command()  { g_audio_cmd_count.fetch_add(1, std::memory_order_relaxed); }

void set_loading_audio_mute(bool muted) {
    const bool prev = g_loading_audio_mute.exchange(muted, std::memory_order_acq_rel);
    if (prev != muted) {
        spdlog::info("[Audio] Loading mute {} (Spatial Audio + WASAPI)", muted ? "ON" : "OFF");
    }
}

bool is_loading_audio_muted() {
    return g_loading_audio_mute.load(std::memory_order_acquire);
}

namespace {

struct ApuMapping {
    uint32_t apu_base;
    uint32_t size;
    uintptr_t host_base;
};

std::mutex g_apu_mutex;
std::vector<ApuMapping> g_apu_mappings;
uint32_t g_next_apu_addr = 0x10000000u;

uint32_t register_apu_mapping(void* host_ptr, uint32_t size) {
    if (!host_ptr) return 0;
    std::lock_guard lock(g_apu_mutex);
    uint32_t aligned = (std::max<uint32_t>(size, 4096u) + 4095u) & ~4095u;
    uint32_t apu_addr = g_next_apu_addr;
    g_next_apu_addr += aligned;
    g_apu_mappings.push_back({apu_addr, aligned, reinterpret_cast<uintptr_t>(host_ptr)});
    return apu_addr;
}

uint32_t lookup_apu_from_host(void* host_ptr) {
    if (!host_ptr) return 0;
    uintptr_t hp = reinterpret_cast<uintptr_t>(host_ptr);
    std::lock_guard lock(g_apu_mutex);
    for (const auto& m : g_apu_mappings) {
        if (hp >= m.host_base && hp < (m.host_base + m.size)) {
            return m.apu_base + static_cast<uint32_t>(hp - m.host_base);
        }
    }
    return 0;
}

void* lookup_host_from_apu(uint32_t apu_addr) {
    if (apu_addr == 0) return nullptr;
    std::lock_guard lock(g_apu_mutex);
    for (const auto& m : g_apu_mappings) {
        if (apu_addr >= m.apu_base && apu_addr < (m.apu_base + m.size)) {
            return reinterpret_cast<void*>(m.host_base + (apu_addr - m.apu_base));
        }
    }
    return nullptr;
}

void unregister_apu_mapping(void* host_ptr) {
    if (!host_ptr) return;
    uintptr_t hp = reinterpret_cast<uintptr_t>(host_ptr);
    std::lock_guard lock(g_apu_mutex);
    std::erase_if(g_apu_mappings, [hp](const ApuMapping& m) { return m.host_base == hp; });
}

} // namespace

XAudio2Shim& XAudio2Shim::instance() {
    static XAudio2Shim inst;
    return inst;
}

bool XAudio2Shim::initialize() {
    if (initialized_) return true;

    spdlog::info("[AudioEvent] t={:.1f}s Mendoza::miniaudio_init(begin)", tel_elapsed_sec());
    ma_engine_config cfg = ma_engine_config_init();
    cfg.channels   = 2;
    cfg.sampleRate = 48000;

    ma_result res = ma_engine_init(&cfg, &g_audio_engine);
    if (res != MA_SUCCESS) {
        spdlog::error("[XAudio2Shim] miniaudio engine init failed: {}", static_cast<int>(res));
        return false;
    }

    g_engine_valid = true;
    initialized_   = true;
    ensure_telemetry_thread_started();
    spdlog::info("[AudioEvent] t={:.1f}s Mendoza::miniaudio_init(end)", tel_elapsed_sec());
    spdlog::info("[XAudio2Shim] miniaudio backend initialized (48kHz stereo)");
    return true;
}

void XAudio2Shim::shutdown() {
    if (g_tel_stop_event) {
        SetEvent(g_tel_stop_event);
    }
    if (g_tel_thread) {
        WaitForSingleObject(g_tel_thread, 1500);
        CloseHandle(g_tel_thread);
        g_tel_thread = nullptr;
    }
    if (g_tel_stop_event) {
        CloseHandle(g_tel_stop_event);
        g_tel_stop_event = nullptr;
    }
    if (g_engine_valid) {
        ma_engine_uninit(&g_audio_engine);
        g_engine_valid = false;
    }
    initialized_ = false;
    spdlog::info("[XAudio2Shim] Shutdown complete");
}

extern "C" {

// ── XAudio2_9.dll ─────────────────────────────────────────────────────────
MENDOZA_API HRESULT __stdcall Mendoza_XAudio2Create(void** ppXAudio2, UINT32 Flags, UINT32 Processor) {
    g_tel.xa2_create.fetch_add(1, std::memory_order_relaxed);
    spdlog::warn("[XAudio2_9.dll] XAudio2Create(Flags=0x{:X}, Processor=0x{:X})", Flags, Processor);
    spdlog::info("[AudioEvent] XAudio2Create(Flags=0x{:X}, Processor=0x{:X})", Flags, Processor);
    XAudio2Shim::instance().initialize();
    if (ppXAudio2) *ppXAudio2 = nullptr;
    return E_NOTIMPL;
}

MENDOZA_API HRESULT __stdcall Mendoza_CreateAudioReverb(void** ppApo) {
    spdlog::warn("[XAudio2_9.dll] CreateAudioReverb -> stub");
    if (ppApo) *ppApo = nullptr;
    return E_NOTIMPL;
}

MENDOZA_API HRESULT __stdcall Mendoza_CreateAudioVolumeMeter(void** ppApo) {
    spdlog::warn("[XAudio2_9.dll] CreateAudioVolumeMeter -> stub");
    if (ppApo) *ppApo = nullptr;
    return E_NOTIMPL;
}

} // extern "C"

// ── AcpHal.dll ────────────────────────────────────────────────────────────
namespace {

HRESULT STDMETHODCALLTYPE acphal_connect(void*, uint32_t cmd_len, uint32_t msg_len) {
    g_tel.acp_connect.fetch_add(1, std::memory_order_relaxed);
    g_tel.acp_slot_hits[0].fetch_add(1, std::memory_order_relaxed);
    spdlog::info("[IAcpHal] Connect(cmdQueueLen={}, msgQueueLen={}) -> S_OK", cmd_len, msg_len);
    spdlog::info("[AudioEvent] IAcpHal::Connect(cmd={}, msg={})", cmd_len, msg_len);
    return S_OK;
}
HRESULT STDMETHODCALLTYPE acphal_disconnect(void*) {
    g_tel.acp_disconnect.fetch_add(1, std::memory_order_relaxed);
    g_tel.acp_slot_hits[1].fetch_add(1, std::memory_order_relaxed);
    spdlog::info("[IAcpHal] Disconnect() -> S_OK");
    spdlog::info("[AudioEvent] IAcpHal::Disconnect()");
    return S_OK;
}
HRESULT STDMETHODCALLTYPE acphal_submit_command(
    void*, uint32_t type, uint32_t cmd_id, uint32_t flags, const void* data, uint32_t size) {
    note_audio_command();
    g_tel.acp_submit.fetch_add(1, std::memory_order_relaxed);
    g_tel.acp_slot_hits[2].fetch_add(1, std::memory_order_relaxed);
    static std::atomic<uint32_t> log_n{0};
    if (log_n.fetch_add(1, std::memory_order_relaxed) < 12) {
        spdlog::info("[AudioEvent] IAcpHal::SubmitCommand(type={}, id=0x{:X}, flags=0x{:X}, data_nz={}, sz={})",
                     type, cmd_id, flags, data != nullptr ? 1 : 0, size);
    }
    return S_OK;
}
HRESULT STDMETHODCALLTYPE acphal_pop_message(void*, void* out_msg) {
    g_tel.acp_pop.fetch_add(1, std::memory_order_relaxed);
    g_tel.acp_slot_hits[3].fetch_add(1, std::memory_order_relaxed);
    static std::atomic<uint32_t> log_n{0};
    if (log_n.fetch_add(1, std::memory_order_relaxed) < 4) {
        spdlog::info("[AudioEvent] IAcpHal::PopMessage(out_nz={})", out_msg != nullptr ? 1 : 0);
    }
    if (out_msg) std::memset(out_msg, 0, 64);
    return S_FALSE; // No pending ACP messages
}
HRESULT STDMETHODCALLTYPE acphal_get_num_messages(void*, uint32_t* out_num) {
    g_tel.acp_getnum.fetch_add(1, std::memory_order_relaxed);
    g_tel.acp_slot_hits[4].fetch_add(1, std::memory_order_relaxed);
    static std::atomic<uint32_t> log_n{0};
    if (log_n.fetch_add(1, std::memory_order_relaxed) < 4) {
        spdlog::info("[AudioEvent] IAcpHal::GetNumMessages(arg_nz={})", out_num != nullptr ? 1 : 0);
    }
    if (out_num) *out_num = 0;
    return S_OK;
}
template <int Slot>
HRESULT STDMETHODCALLTYPE acphal_hi_slot(void*, uint64_t a1, uint64_t a2, uint64_t a3) {
    g_tel.acp_hi_slots.fetch_add(1, std::memory_order_relaxed);
    const uint64_t n = g_tel.acp_slot_hits[Slot].fetch_add(1, std::memory_order_relaxed);
    if (n < 4) {
        spdlog::info("[AudioEvent] IAcpHal::Slot{}(a1=0x{:X}, a2=0x{:X}, a3=0x{:X})", Slot, a1, a2, a3);
    }
    return S_OK;
}

struct MendozaAcpHal {
    const void* const* vtbl;
};

const void* const g_acphal_vtbl[16] = {
    reinterpret_cast<const void*>(&acphal_connect),          // Slot 0 (+0x00)
    reinterpret_cast<const void*>(&acphal_disconnect),       // Slot 1 (+0x08)
    reinterpret_cast<const void*>(&acphal_submit_command),   // Slot 2 (+0x10)
    reinterpret_cast<const void*>(&acphal_pop_message),      // Slot 3 (+0x18)
    reinterpret_cast<const void*>(&acphal_get_num_messages), // Slot 4 (+0x20)
    reinterpret_cast<const void*>(&acphal_hi_slot<5>),       // Slot 5
    reinterpret_cast<const void*>(&acphal_hi_slot<6>),       // Slot 6
    reinterpret_cast<const void*>(&acphal_hi_slot<7>),       // Slot 7
    reinterpret_cast<const void*>(&acphal_hi_slot<8>),       // Slot 8
    reinterpret_cast<const void*>(&acphal_hi_slot<9>),       // Slot 9
    reinterpret_cast<const void*>(&acphal_hi_slot<10>),      // Slot 10
    reinterpret_cast<const void*>(&acphal_hi_slot<11>),      // Slot 11
    reinterpret_cast<const void*>(&acphal_hi_slot<12>),      // Slot 12
    reinterpret_cast<const void*>(&acphal_hi_slot<13>),      // Slot 13
    reinterpret_cast<const void*>(&acphal_hi_slot<14>),      // Slot 14
    reinterpret_cast<const void*>(&acphal_hi_slot<15>),      // Slot 15
};

MendozaAcpHal g_acphal_singleton{g_acphal_vtbl};

} // namespace

extern "C" {

MENDOZA_API HRESULT __stdcall Mendoza_AcpHalCreate(void** ppHal) {
    spdlog::info("[AcpHal.dll] AcpHalCreate(ppHal=0x{:016X}) -> S_OK (IAcpHal=0x{:016X})",
                 reinterpret_cast<uintptr_t>(ppHal),
                 reinterpret_cast<uintptr_t>(&g_acphal_singleton));
    spdlog::info("[AudioEvent] t={:.1f}s AcpHalCreate()", tel_elapsed_sec());
    XAudio2Shim::instance().initialize();
    if (ppHal) *ppHal = &g_acphal_singleton;
    return S_OK;
}

MENDOZA_API HRESULT __stdcall Mendoza_AcpHalAllocateShapeContexts(void* pContexts) {
    if (!pContexts) return E_INVALIDARG;
    struct AcpShapeContexts {
        uint32_t num_src;        // +0x00
        uint32_t num_eq;         // +0x04
        uint32_t num_filtvol;    // +0x08
        uint32_t num_dma;        // +0x0C
        uint32_t num_xma;        // +0x10
        uint32_t num_pcm;        // +0x14
        void*    src_array;      // +0x18
        void*    eq_array;       // +0x20
        void*    filtvol_array;  // +0x28
        void*    dma_array;      // +0x30
        void*    xma_array;      // +0x38 (64 bytes per context)
        void*    pcm_array;      // +0x40
    };
    auto* ctx = static_cast<AcpShapeContexts*>(pContexts);
    auto alloc_ctx_array = [](uint32_t count, size_t stride) -> void* {
        if (count == 0) return nullptr;
        const size_t bytes = static_cast<size_t>(count) * stride;
        void* mem = mendoza::os::MemoryEmulation::instance().allocate_unified(bytes, 64);
        if (mem) {
            std::memset(mem, 0, bytes);
            register_apu_mapping(mem, static_cast<uint32_t>(bytes));
        }
        return mem;
    };

    ctx->src_array     = alloc_ctx_array(ctx->num_src,     64);
    ctx->eq_array      = alloc_ctx_array(ctx->num_eq,      64);
    ctx->filtvol_array = alloc_ctx_array(ctx->num_filtvol, 64);
    ctx->dma_array     = alloc_ctx_array(ctx->num_dma,     64);
    ctx->xma_array     = alloc_ctx_array(ctx->num_xma,     64);
    ctx->pcm_array     = alloc_ctx_array(ctx->num_pcm,     64);

    {
        std::lock_guard lk(g_shape_ctx.mtx);
        g_shape_ctx.src_array     = ctx->src_array;     g_shape_ctx.num_src = ctx->num_src;
        g_shape_ctx.eq_array      = ctx->eq_array;      g_shape_ctx.num_eq  = ctx->num_eq;
        g_shape_ctx.filtvol_array = ctx->filtvol_array; g_shape_ctx.num_fv  = ctx->num_filtvol;
        g_shape_ctx.dma_array     = ctx->dma_array;     g_shape_ctx.num_dma = ctx->num_dma;
        g_shape_ctx.xma_array     = ctx->xma_array;     g_shape_ctx.num_xma = ctx->num_xma;
        g_shape_ctx.pcm_array     = ctx->pcm_array;     g_shape_ctx.num_pcm = ctx->num_pcm;
    }

    spdlog::info("[AcpHal.dll] AcpHalAllocateShapeContexts(src={}, eq={}, fv={}, dma={}, xma={}, pcm={}, xma_ptr=0x{:016X}) -> S_OK",
                 ctx->num_src, ctx->num_eq, ctx->num_filtvol, ctx->num_dma, ctx->num_xma, ctx->num_pcm,
                 reinterpret_cast<uintptr_t>(ctx->xma_array));
    spdlog::info("[AudioEvent] AcpHalAllocateShapeContexts(src={}, eq={}, fv={}, dma={}, xma={}, pcm={})",
                 ctx->num_src, ctx->num_eq, ctx->num_filtvol, ctx->num_dma, ctx->num_xma, ctx->num_pcm);
    return S_OK;
}

MENDOZA_API HRESULT __stdcall Mendoza_AcpHalReleaseShapeContexts(void* pContexts) {
    (void)pContexts;
    spdlog::info("[AudioEvent] AcpHalReleaseShapeContexts()");
    return S_OK;
}

MENDOZA_API HRESULT __stdcall Mendoza_ApuCreateHeap(uint32_t cachedSize, uint32_t nonCachedSize) {
    spdlog::info("[AcpHal.dll] ApuCreateHeap(cached={}, nonCached={}) -> S_OK", cachedSize, nonCachedSize);
    spdlog::info("[AudioEvent] ApuCreateHeap(cached={}, nonCached={})", cachedSize, nonCachedSize);
    return S_OK;
}

MENDOZA_API HRESULT __stdcall Mendoza_ApuAlloc(void** ppVirtAddr, uint32_t* pApuAddr, uint32_t size, uint32_t alignment) {
    g_tel.apu_alloc.fetch_add(1, std::memory_order_relaxed);
    uint32_t alloc_sz = size ? size : 4096u;
    void* mem = mendoza::os::MemoryEmulation::instance().allocate_unified(alloc_sz, alignment ? alignment : 4096u);
    uint32_t apu = register_apu_mapping(mem, alloc_sz);
    spdlog::trace("[AcpHal.dll] ApuAlloc(size={}, align={}) -> va=0x{:016X} apu=0x{:08X}",
                  size, alignment, reinterpret_cast<uintptr_t>(mem), apu);
    if (ppVirtAddr) *ppVirtAddr = mem;
    if (pApuAddr)   *pApuAddr   = apu;
    return mem ? S_OK : E_OUTOFMEMORY;
}

MENDOZA_API void __stdcall Mendoza_ApuFree(void* pVirtAddr) {
    g_tel.apu_free.fetch_add(1, std::memory_order_relaxed);
    spdlog::trace("[AcpHal.dll] ApuFree(0x{:016X})", reinterpret_cast<uintptr_t>(pVirtAddr));
    unregister_apu_mapping(pVirtAddr);
    mendoza::os::MemoryEmulation::instance().free_unified(pVirtAddr);
}

MENDOZA_API BOOL __stdcall Mendoza_ApuIsVirtualAddressValid(const void* pVirtAddr, uint32_t physicalAlignment) {
    g_tel.apu_valid.fetch_add(1, std::memory_order_relaxed);
    (void)physicalAlignment;
    return mendoza::os::MemoryEmulation::instance().query_size(pVirtAddr) > 0 ? TRUE : FALSE;
}

MENDOZA_API uint32_t __stdcall Mendoza_ApuMapApuAddress(void* pVirtAddr) {
    g_tel.apu_map_apu.fetch_add(1, std::memory_order_relaxed);
    return lookup_apu_from_host(pVirtAddr);
}

MENDOZA_API void* __stdcall Mendoza_ApuMapVirtualAddress(uint32_t apuAddr) {
    g_tel.apu_map_va.fetch_add(1, std::memory_order_relaxed);
    return lookup_host_from_apu(apuAddr);
}

// ── chad.dll ──────────────────────────────────────────────────────────────
namespace {
struct alignas(16) XDspStreamState {
    alignas(16) uint32_t status[16]{}; // +0x04 = last_completed_cmd_id, +0x0C = status_code (0=OK)
    std::atomic<uint32_t> next_cmd_id{0};
    std::atomic<bool>     active{false};
};

constexpr size_t kMaxXDspStreams = 256;
XDspStreamState  g_xdsp_streams[kMaxXDspStreams]{};
std::atomic<uint32_t> g_xdsp_next_slot{0};

bool is_valid_xdsp_stream(const void* p) noexcept {
    const auto addr = reinterpret_cast<uintptr_t>(p);
    const auto base = reinterpret_cast<uintptr_t>(&g_xdsp_streams[0]);
    const auto end  = reinterpret_cast<uintptr_t>(&g_xdsp_streams[kMaxXDspStreams]);
    return addr >= base && addr < end && ((addr - base) % sizeof(XDspStreamState) == 0);
}

void xdsp_safe_copy_passthrough(const void* pCommand) noexcept {
    if (!pCommand) return;
    __try {
        const auto* q = reinterpret_cast<const uint64_t*>(pCommand);
        const void* in_buf  = reinterpret_cast<const void*>(q[1]); // +0x08
        void*       out_buf = reinterpret_cast<void*>(q[2]);       // +0x10
        if (in_buf && out_buf && in_buf != out_buf &&
            reinterpret_cast<uintptr_t>(in_buf) >= 0x10000ULL &&
            reinterpret_cast<uintptr_t>(out_buf) >= 0x10000ULL) {
            std::memcpy(out_buf, in_buf, 0x1000);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
} // namespace

MENDOZA_API HRESULT __stdcall Mendoza_XDspActivate(void* p1, void* p2, void** ppStatus, void** ppStream) {
    const uint64_t n = g_tel.xdsp_activate.fetch_add(1, std::memory_order_relaxed);
    // Allocate a persistent stream slot (never freed so status pointer remains always readable)
    XDspStreamState* st = nullptr;
    for (size_t i = 0; i < kMaxXDspStreams; ++i) {
        const uint32_t idx = g_xdsp_next_slot.fetch_add(1, std::memory_order_relaxed) % kMaxXDspStreams;
        bool expected = false;
        if (g_xdsp_streams[idx].active.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
            st = &g_xdsp_streams[idx];
            break;
        }
    }
    if (!st) {
        const uint32_t idx = g_xdsp_next_slot.fetch_add(1, std::memory_order_relaxed) % kMaxXDspStreams;
        st = &g_xdsp_streams[idx];
        st->active.store(true, std::memory_order_release);
    }
    std::memset(st->status, 0, sizeof(st->status));
    st->next_cmd_id.store(0, std::memory_order_relaxed);
    if (ppStatus) *ppStatus = st->status;
    if (ppStream) *ppStream = st;
    if (n < 8) {
        spdlog::info("[chad.dll] XDspActivate(#{}, conn=0x{:016X}, cfg=0x{:016X}, status=0x{:016X}, stream=0x{:016X}) -> S_OK",
                     n + 1, reinterpret_cast<uintptr_t>(p1), reinterpret_cast<uintptr_t>(p2),
                     reinterpret_cast<uintptr_t>(st->status), reinterpret_cast<uintptr_t>(st));
    }
    return S_OK;
}

MENDOZA_API HRESULT __stdcall Mendoza_XDspConnectWithMaximumStreamLimit(
    void* pWorkBuffer, uint32_t workBufferSize, uint32_t maxStreams,
    uint32_t maxCommands, uint32_t flags, void** ppOut) {
    g_tel.xdsp_connect.fetch_add(1, std::memory_order_relaxed);
    static uint64_t fake_dsp = 0x58445350ULL;
    spdlog::info("[chad.dll] XDspConnectWithMaximumStreamLimit(buf=0x{:016X}, sz=0x{:X}, streams={}, cmds={}, flags=0x{:X}, ppOut=0x{:016X}) -> S_OK",
                 reinterpret_cast<uintptr_t>(pWorkBuffer), workBufferSize, maxStreams, maxCommands, flags,
                 reinterpret_cast<uintptr_t>(ppOut));
    spdlog::info("[AudioEvent] XDspConnect(sz=0x{:X}, streams={}, cmds={}, flags=0x{:X})",
                 workBufferSize, maxStreams, maxCommands, flags);
    if (ppOut) *ppOut = &fake_dsp;
    return S_OK;
}

MENDOZA_API HRESULT __stdcall Mendoza_XDspDeactivate(void* p1) {
    if (is_valid_xdsp_stream(p1)) {
        auto* st = reinterpret_cast<XDspStreamState*>(p1);
        st->active.store(false, std::memory_order_release);
    }
    return S_OK;
}

MENDOZA_API HRESULT __stdcall Mendoza_XDspDisconnect(void* p1) {
    spdlog::info("[AudioEvent] XDspDisconnect()");
    (void)p1;
    return S_OK;
}

MENDOZA_API HRESULT __stdcall Mendoza_XDspSubmitCommand(void* p1, void* p2, uint32_t* pOutCmdId) {
    note_audio_command();
    const uint64_t n = g_tel.xdsp_submit.fetch_add(1, std::memory_order_relaxed);
    uint32_t cmd_id = static_cast<uint32_t>((n + 1) & 0x7FFFFFFFu);
    if (cmd_id == 0) cmd_id = 1;
    xdsp_safe_copy_passthrough(p2);
    if (is_valid_xdsp_stream(p1)) {
        auto* st = reinterpret_cast<XDspStreamState*>(p1);
        cmd_id = st->next_cmd_id.fetch_add(1, std::memory_order_acq_rel) + 1;
        if (cmd_id == 0) cmd_id = st->next_cmd_id.fetch_add(1, std::memory_order_acq_rel) + 1;
        st->status[3] = 0; // +0x0C: status/error = 0 (OK)
        std::atomic_thread_fence(std::memory_order_release);
        st->status[1] = cmd_id; // +0x04: last completed command id
    }
    if (pOutCmdId && reinterpret_cast<uintptr_t>(pOutCmdId) >= 0x10000ULL) {
        *pOutCmdId = cmd_id;
    }
    if (n < 8) {
        spdlog::info("[AudioEvent] XDspSubmitCommand(#{}, stream=0x{:016X}, cmd_id={})",
                     n + 1, reinterpret_cast<uintptr_t>(p1), cmd_id);
    }
    return S_OK;
}

// ── xapu.dll (Xbox APU — Opus Hardware Decode Engine) ─────────────────────
namespace {

constexpr uint32_t kXApuSessionMagic = 0x58415055u; // 'XAPU'
constexpr size_t   kXApuResultBytes  = 0x50u;

struct XApuVoice {
    uint32_t voice_id    = 0;
    uint32_t channels    = 1;
    uint32_t sample_rate = 48000;
#if MENDOZA_XAPU_HAS_OPUS
    OpusDecoder* opus_dec = nullptr;
#endif

    bool open(uint32_t id, uint32_t ch) {
        close();
        voice_id = id;
        channels = (ch >= 1u && ch <= 2u) ? ch : 1u;
        sample_rate = 48000u;
#if MENDOZA_XAPU_HAS_OPUS
        int err = OPUS_OK;
        opus_dec = opus_decoder_create(static_cast<opus_int32>(sample_rate), static_cast<int>(channels), &err);
        if (!opus_dec || err != OPUS_OK) {
            spdlog::error("[xapu.dll] opus_decoder_create(rate={}, ch={}) failed (err={}) for voice {}",
                          sample_rate, channels, err, voice_id);
            close();
            return false;
        }
        return true;
#else
        return false;
#endif
    }

    void reset() {
#if MENDOZA_XAPU_HAS_OPUS
        if (opus_dec) {
            opus_decoder_ctl(opus_dec, OPUS_RESET_STATE);
        }
#endif
    }

    void close() {
#if MENDOZA_XAPU_HAS_OPUS
        if (opus_dec) {
            opus_decoder_destroy(opus_dec);
            opus_dec = nullptr;
        }
#endif
    }

    ~XApuVoice() { close(); }

    uint32_t decode_packet(const uint8_t* in_data, uint32_t in_bytes,
                           float* out_floats, uint32_t max_out_floats,
                           float* out_peak = nullptr) {
        if (out_peak) *out_peak = 0.0f;
#if MENDOZA_XAPU_HAS_OPUS
        if (!opus_dec || !in_data || in_bytes == 0 || !out_floats || max_out_floats == 0) {
            return 0u;
        }
        const int max_frame_size = static_cast<int>(max_out_floats / channels);
        if (max_frame_size <= 0) return 0u;

        // First try raw RFC 6716 Opus packet; if invalid and length-prefixed (e.g. Xbox 2-byte header), retry offset +2
        int decoded_per_ch = opus_decode_float(
            opus_dec, in_data, static_cast<opus_int32>(in_bytes), out_floats, max_frame_size, 0);
        if (decoded_per_ch < 0 && in_bytes > 2u) {
            const uint16_t hdr_le = static_cast<uint16_t>(in_data[0]) | (static_cast<uint16_t>(in_data[1]) << 8);
            const uint16_t hdr_be = (static_cast<uint16_t>(in_data[0]) << 8) | static_cast<uint16_t>(in_data[1]);
            if (hdr_le == in_bytes - 2u || hdr_be == in_bytes - 2u) {
                decoded_per_ch = opus_decode_float(
                    opus_dec, in_data + 2, static_cast<opus_int32>(in_bytes - 2u), out_floats, max_frame_size, 0);
            }
        }
        if (decoded_per_ch < 0) {
            static std::atomic<uint32_t> err_logs{0};
            if (err_logs.fetch_add(1, std::memory_order_relaxed) < 8) {
                std::string hex;
                const uint32_t dump_n = (std::min<uint32_t>)(in_bytes, 16u);
                for (uint32_t i = 0; i < dump_n; ++i) {
                    char buf[4];
                    std::snprintf(buf, sizeof(buf), "%02X ", in_data[i]);
                    hex += buf;
                }
                spdlog::warn("[xapu.dll] opus_decode_float failed (err={}, voice={}, in={}B, max={}smp, bytes=[{}])",
                             decoded_per_ch, voice_id, in_bytes, max_frame_size, hex);
            }
            return 0u;
        }

        const uint32_t written_floats = static_cast<uint32_t>(decoded_per_ch) * channels;
        float peak = 0.0f;
        for (uint32_t i = 0; i < written_floats; ++i) {
            peak = (std::max)(peak, std::fabs(out_floats[i]));
        }
        if (out_peak) *out_peak = peak;
        return written_floats * static_cast<uint32_t>(sizeof(float));
#else
        (void)in_data; (void)in_bytes; (void)out_floats; (void)max_out_floats;
        return 0u;
#endif
    }
};

struct XApuSession {
    uint32_t magic = kXApuSessionMagic;
    void*    shared_mem      = nullptr;
    size_t   shared_mem_size = 0;
    std::mutex mtx;
    std::unordered_map<uint32_t, std::unique_ptr<XApuVoice>> voices;
    std::deque<std::array<uint8_t, kXApuResultBytes>> results;
};

static XApuSession* as_xapu_session(void* handle) {
    if (!handle) return nullptr;
    auto* s = static_cast<XApuSession*>(handle);
    uint32_t magic = 0;
    if (!safe_read_u32_array(s, &magic, 1) || magic != kXApuSessionMagic) return nullptr;
    return s;
}

static bool safe_read_bytes_xapu(const void* ptr, void* dst, size_t bytes) {
    if (!ptr || !dst || bytes == 0) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(ptr, &mbi, sizeof(mbi)) == 0) return false;
    if (mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    const uintptr_t start = reinterpret_cast<uintptr_t>(ptr);
    const uintptr_t end   = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    if (start + bytes > end) return false;
    std::memcpy(dst, ptr, bytes);
    return true;
}

static bool is_writable_range_xapu(void* ptr, size_t bytes) {
    if (!ptr || bytes == 0) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(ptr, &mbi, sizeof(mbi)) == 0) return false;
    if (mbi.State != MEM_COMMIT) return false;
    const DWORD prot = mbi.Protect & 0xFFu;
    if (prot != PAGE_READWRITE && prot != PAGE_WRITECOPY && prot != PAGE_EXECUTE_READWRITE) return false;
    const uintptr_t start = reinterpret_cast<uintptr_t>(ptr);
    const uintptr_t end   = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return (start + bytes <= end);
}

} // namespace

MENDOZA_API HRESULT __stdcall Mendoza_XApuConnect(void* pConfig, void** ppSharedMem, void** ppHandle) {
    g_tel.xapu_connect.fetch_add(1, std::memory_order_relaxed);
    uint32_t cfg[4]{};
    const bool has_cfg = safe_read_u32_array(pConfig, cfg, 4);
    const size_t shm_sz = (has_cfg && cfg[3] >= 0x10000u && cfg[3] <= 64u * 1024u * 1024u)
        ? static_cast<size_t>(cfg[3])
        : 0x104000u;

    void* shm = VirtualAlloc(nullptr, shm_sz, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!shm) {
        spdlog::error("[xapu.dll] XApuConnect VirtualAlloc(0x{:X}) failed", shm_sz);
        if (ppSharedMem) *ppSharedMem = nullptr;
        if (ppHandle)    *ppHandle    = nullptr;
        return E_OUTOFMEMORY;
    }

    auto* sess = new XApuSession();
    sess->shared_mem      = shm;
    sess->shared_mem_size = shm_sz;

    if (ppSharedMem) *ppSharedMem = shm;
    if (ppHandle)    *ppHandle    = sess;

    spdlog::info("[AudioEvent] t={:.1f}s XApuConnect(cfg=[0x{:X},0x{:X},0x{:X},0x{:X}]) -> shm=0x{:016X} (0x{:X}B) handle=0x{:016X}",
                 tel_elapsed_sec(), cfg[0], cfg[1], cfg[2], cfg[3],
                 reinterpret_cast<uintptr_t>(shm), shm_sz, reinterpret_cast<uintptr_t>(sess));
    return S_OK;
}

MENDOZA_API HRESULT __stdcall Mendoza_XApuDisconnect(void* handle) {
    spdlog::info("[AudioEvent] t={:.1f}s XApuDisconnect(handle=0x{:016X})",
                 tel_elapsed_sec(), reinterpret_cast<uintptr_t>(handle));
    if (auto* sess = as_xapu_session(handle)) {
        {
            std::lock_guard lk(sess->mtx);
            sess->voices.clear();
            sess->results.clear();
            if (sess->shared_mem) {
                VirtualFree(sess->shared_mem, 0, MEM_RELEASE);
                sess->shared_mem = nullptr;
            }
            sess->magic = 0u;
        }
        delete sess;
    }
    return S_OK;
}

MENDOZA_API HRESULT __stdcall Mendoza_XApuEnqueueCommand(void* handle, const void* pCmd, uint32_t flags) {
    (void)flags;
    note_audio_command();
    const uint64_t n = g_tel.xapu_enqueue.fetch_add(1, std::memory_order_relaxed);
    auto* sess = as_xapu_session(handle);
    if (!sess) {
        return E_INVALIDARG;
    }

    uint8_t raw[kXApuResultBytes]{};
    if (!safe_read_bytes_xapu(pCmd, raw, sizeof(raw))) {
        return E_INVALIDARG;
    }

    auto rd_u32 = [&](size_t off) -> uint32_t {
        uint32_t v = 0;
        std::memcpy(&v, raw + off, 4);
        return v;
    };
    auto rd_u64 = [&](size_t off) -> uint64_t {
        uint64_t v = 0;
        std::memcpy(&v, raw + off, 8);
        return v;
    };
    auto rd_f32 = [&](size_t off) -> float {
        float v = 0.0f;
        std::memcpy(&v, raw + off, 4);
        return v;
    };

    const uint32_t cmd_type = rd_u32(0x00);
    const uint32_t voice_id = rd_u32(0x04);

    std::array<uint8_t, kXApuResultBytes> res{};
    std::memcpy(res.data() + 0x00, &cmd_type, 4);
    std::memcpy(res.data() + 0x04, &voice_id, 4);

    std::lock_guard lk(sess->mtx);

    switch (cmd_type) {
        case 1u: { // CreateVoice
            const uint32_t ch = rd_u32(0x18);
            auto v = std::make_unique<XApuVoice>();
            const bool ok = v->open(voice_id, ch);
            sess->voices[voice_id] = std::move(v);
            if (n < 16) {
                spdlog::info("[XApu] Cmd1 CreateVoice(id={}, ch={}) ok={}", voice_id, ch, ok);
            }
            break;
        }
        case 2u: { // DestroyVoice
            sess->voices.erase(voice_id);
            if (n < 16) {
                spdlog::info("[XApu] Cmd2 DestroyVoice(id={})", voice_id);
            }
            break;
        }
        case 5u: { // ResetVoice
            if (auto it = sess->voices.find(voice_id); it != sess->voices.end() && it->second) {
                it->second->reset();
            }
            if (n < 16) {
                spdlog::info("[XApu] Cmd5 ResetVoice(id={})", voice_id);
            }
            break;
        }
        case 3u: { // Decode Opus packet -> interleaved float32
            const float    sr_f     = rd_f32(0x1C);
            const uint32_t in_bytes = rd_u32(0x28);
            const uint64_t in_ptr   = rd_u64(0x2C);
            const uint32_t out_cap  = rd_u32(0x34);
            const uint64_t out_ptr  = rd_u64(0x38);

            auto it = sess->voices.find(voice_id);
            if (it == sess->voices.end() || !it->second) {
                auto v = std::make_unique<XApuVoice>();
                const uint32_t inferred_ch = (out_cap >= 0x1E00u) ? 2u : 1u;
                v->open(voice_id, inferred_ch);
                it = sess->voices.emplace(voice_id, std::move(v)).first;
            }

            uint32_t out_bytes = 0u;
            float peak = 0.0f;
            if (in_ptr >= 0x10000ULL && out_ptr >= 0x10000ULL && in_bytes > 0u && in_bytes <= 65536u && out_cap >= 4u) {
                std::vector<uint8_t> pkt_buf(in_bytes);
                if (safe_read_bytes_xapu(reinterpret_cast<const void*>(in_ptr), pkt_buf.data(), in_bytes) &&
                    is_writable_range_xapu(reinterpret_cast<void*>(out_ptr), out_cap)) {
                    out_bytes = it->second->decode_packet(
                        pkt_buf.data(), in_bytes,
                        reinterpret_cast<float*>(out_ptr), out_cap / static_cast<uint32_t>(sizeof(float)),
                        &peak);
                }
            }
            std::memcpy(res.data() + 0x34, &out_bytes, 4);

            static std::atomic<uint64_t> dec_cnt{0};
            const uint64_t dc = dec_cnt.fetch_add(1, std::memory_order_relaxed);
            if (dc < 16 || (dc % 500 == 0)) {
                spdlog::info("[XApu] Cmd3 Decode(#{} id={} sr={:.0f} ch={} in={}B -> out={}B/{}B peak={:.3f})",
                             dc + 1, voice_id, sr_f, it->second->channels, in_bytes, out_bytes, out_cap, peak);
            }
            break;
        }
        default: {
            if (n < 16) {
                spdlog::warn("[XApu] Unknown Cmd(type={}, id={})", cmd_type, voice_id);
            }
            break;
        }
    }

    sess->results.push_back(res);
    return S_OK;
}

MENDOZA_API uint32_t __stdcall Mendoza_XApuGetResultCount(void* handle, uint32_t flags) {
    (void)flags;
    g_tel.xapu_get_rcnt.fetch_add(1, std::memory_order_relaxed);
    auto* sess = as_xapu_session(handle);
    if (!sess) return 0u;
    std::lock_guard lk(sess->mtx);
    return static_cast<uint32_t>(sess->results.size());
}

MENDOZA_API HRESULT __stdcall Mendoza_XApuDequeueResult(void* handle, void* pResult) {
    g_tel.xapu_dequeue.fetch_add(1, std::memory_order_relaxed);
    auto* sess = as_xapu_session(handle);
    if (!sess || !pResult) return E_FAIL;
    std::lock_guard lk(sess->mtx);
    if (sess->results.empty()) return E_FAIL;
    std::memcpy(pResult, sess->results.front().data(), kXApuResultBytes);
    sess->results.pop_front();
    return S_OK;
}

} // extern "C"

std::unordered_map<std::string, void*> get_xaudio2_stub_map() {
    return {
        {"XAudio2Create",           reinterpret_cast<void*>(&Mendoza_XAudio2Create)},
        {"CreateAudioReverb",       reinterpret_cast<void*>(&Mendoza_CreateAudioReverb)},
        {"CreateAudioVolumeMeter",  reinterpret_cast<void*>(&Mendoza_CreateAudioVolumeMeter)},
    };
}

} // namespace mendoza::audio

namespace mendoza::bink {

namespace {

BinkFramePlaneInfo bink_fill_info(const audio::BinkActiveMovie& m) {
    BinkFramePlaneInfo info{};
    if (m.total_frames == 0) return info;
    const uint32_t slot = m.active_slot % m.total_frames;
    info.bnk                 = m.bnk;
    info.y_ptr        = m.slots[slot].y_ptr;
    info.cr_ptr       = m.slots[slot].cr_ptr;
    info.cb_ptr       = m.slots[slot].cb_ptr;
    info.y_w          = m.y_w;
    info.y_h          = m.y_h;
    info.y_pitch      = m.y_pitch;
    info.c_w          = m.c_w;
    info.c_h          = m.c_h;
    info.c_pitch      = m.c_pitch;
    info.frame_slot   = slot;
    info.total_frames = m.total_frames;
    info.decode_seq   = m.decode_seq;
    info.hdr_flags            = m.hdr_flags;
    info.last_decode_tick_ms  = m.last_decode_tick_ms;
    info.active       = m.active;
    info.paused       = m.paused;
    return info;
}

bool bink_is_artdeco_closing_hold(const audio::BinkActiveMovie& m, uint64_t now_ms) {
    // Clips Art Deco 2560x1440 (hdr bit0==0, no intro 4K 3840x2160) llaman BinkPause(1)
    // 0.35-1.74 s antes de BinkClose mientras el motor sigue dibujando su quad YCbCr
    // con planos VRAM en cero (verde 0,207,0). Retener el ultimo frame decodificado hasta
    // BinkClose (con techo duro de 2500 ms por seguridad) elimina el flash verde.
    if (!m.active || !m.paused || m.decode_seq == 0) return false;
    if ((m.hdr_flags & 0x1u) != 0u) return false;
    if (m.y_w < 2560u || m.y_w >= 3840u || m.y_h < 1440u) return false;
    if (m.paused_tick_ms == 0ULL || now_ms < m.paused_tick_ms) return false;
    return (now_ms - m.paused_tick_ms) <= 2500ULL;
}

bool bink_planes_valid_atomic(const BinkFramePlaneInfo& i) {
    // Mejor esfuerzo sin I/O: solo rangos genericos ya conocidos de la tabla.
    return i.active && !i.paused && i.decode_seq > 0 && i.total_frames > 0 &&
           i.y_ptr >= 0x10000ULL && i.cr_ptr >= 0x10000ULL && i.cb_ptr >= 0x10000ULL &&
           i.y_w > 0 && i.y_h > 0;
}

bool bink_is_authorized_fullscreen_fmv(const BinkFramePlaneInfo& i, bool in_active_3d_world) {
    if ((i.hdr_flags & 0x1u) != 0u) return false; // TV 0x44453 / vertical 0x444D3
    // R2c Candado 4: cualquier pelicula activa >= 2560x1440 con bit0==0 (intro 4K 3840x2160
    // y FMVs Art Deco 2560x1440 hdr=0x44452/0x444D2) es FMV fullscreen autorizada y NUNCA
    // debe ser vetada por actividad 3D ni etiquetada como In-World TV suppressed.
    if (i.y_w >= 2560u && i.y_h >= 1440u) return true;
    return (i.y_w >= 1920u && i.y_h >= 1080u && !in_active_3d_world);
}

bool bink_is_fmv_candidate(const BinkFramePlaneInfo& i, bool in_active_3d_world, uint64_t now_ms) {
    if (!bink_planes_valid_atomic(i)) return false;
    if (!bink_is_authorized_fullscreen_fmv(i, in_active_3d_world)) return false;
    if (i.last_decode_tick_ms == 0) return false;
    if (now_ms < i.last_decode_tick_ms) return false;
    // En mundo 3D con frames pesados, una FMV >=2560x1440 puede espaciar decodes >500 ms
    // sin estar pausada ni cerrada (Pause/Close ponen active=0 o paused=1 al instante).
    const uint64_t max_age_ms = (i.y_w >= 2560u && i.y_h >= 1440u) ? 4000ULL : 500ULL;
    if ((now_ms - i.last_decode_tick_ms) > max_age_ms) return false;
    return true;
}

bool bink_area_fresher(const BinkFramePlaneInfo& a, const BinkFramePlaneInfo& b) {
    const uint64_t area_a = static_cast<uint64_t>(a.y_w) * a.y_h;
    const uint64_t area_b = static_cast<uint64_t>(b.y_w) * b.y_h;
    if (area_a != area_b) return area_a > area_b;
    return a.last_decode_tick_ms > b.last_decode_tick_ms;
}

} // namespace

bool get_active_frame_planes(BinkFramePlaneInfo& out) {
    BinkCandidates cand{};
    const bool ok = get_bink_candidates(false, cand);
    out = cand.has_any ? cand.any : BinkFramePlaneInfo{};
    out.active_movie_count        = cand.active_movie_count;
    out.suppressed_inworld_count  = cand.suppressed_inworld_count;
    out.suppressed_w              = cand.suppressed_w;
    out.suppressed_h              = cand.suppressed_h;
    return ok && out.y_ptr >= 0x10000ULL && out.cr_ptr >= 0x10000ULL && out.cb_ptr >= 0x10000ULL;
}

bool get_bink_candidates(bool in_active_3d_world, BinkCandidates& out) {
    std::lock_guard lk(mendoza::audio::g_bink_movie_mtx);
    const uint64_t now_ms = GetTickCount64();
    out = {};
    uint32_t active_count = 0;
    for (const auto& m : mendoza::audio::g_bink_movies) {
        if (!m.active) continue;
        ++active_count;
        BinkFramePlaneInfo info = bink_fill_info(m);
        info.active_movie_count = active_count;
        const bool closing_hold = bink_is_artdeco_closing_hold(m, now_ms);
        if (closing_hold) {
            // Mantiene el ultimo frame decodificado visible en el overlay hasta BinkClose
            // (o techo de 2500 ms) para evitar el flash verde YCbCr=0 en el cierre 2560x1440.
            info.paused = false;
        }
        if (!bink_planes_valid_atomic(info)) continue;
        if (!out.has_any || bink_area_fresher(info, out.any)) {
            out.any = info;
            out.has_any = true;
        }
        if (closing_hold || bink_is_fmv_candidate(info, in_active_3d_world, now_ms)) {
            if (!out.has_fmv || bink_area_fresher(info, out.fmv)) {
                out.fmv = info;
                out.has_fmv = true;
            }
        }
    }
    out.active_movie_count = active_count;
    // Suprimidos: unicamente TVs in-world reales (nunca FMVs fullscreen autorizadas >=2560x1440).
    uint32_t suppressed = 0;
    uint32_t sup_w = 0, sup_h = 0;
    uint64_t sup_area = 0;
    for (const auto& m : mendoza::audio::g_bink_movies) {
        if (!m.active) continue;
        BinkFramePlaneInfo info = bink_fill_info(m);
        if (!bink_planes_valid_atomic(info)) continue;
        if (bink_is_authorized_fullscreen_fmv(info, in_active_3d_world)) continue;
        if (info.last_decode_tick_ms == 0 || now_ms < info.last_decode_tick_ms ||
            (now_ms - info.last_decode_tick_ms) > 1500ULL) continue;
        ++suppressed;
        const uint64_t area = static_cast<uint64_t>(info.y_w) * info.y_h;
        if (area > sup_area) { sup_area = area; sup_w = info.y_w; sup_h = info.y_h; }
    }
    out.suppressed_inworld_count = suppressed;
    out.suppressed_w = sup_w;
    out.suppressed_h = sup_h;
    if (out.has_any) {
        out.any.active_movie_count = active_count;
        out.any.suppressed_inworld_count = suppressed;
        out.any.suppressed_w = sup_w;
        out.any.suppressed_h = sup_h;
    }
    if (out.has_fmv) {
        out.fmv.active_movie_count = active_count;
        out.fmv.suppressed_inworld_count = suppressed;
        out.fmv.suppressed_w = sup_w;
        out.fmv.suppressed_h = sup_h;
    }
    return out.has_any;
}

bool is_bink_video_active() noexcept {
    if (!mendoza::audio::g_bink_video_playing.load(std::memory_order_acquire)) {
        return false;
    }
    // R2c: Solo la intro 4K (>= 3840) pausa workers DXIL para garantizar <=15.5 s @ 60 FPS;
    // los clips Art Deco 2560x1440 en mundo 3D NO deben frenar el drenaje de G-Buffer/SceneColor.
    if (mendoza::audio::g_bink_active_width.load(std::memory_order_acquire) < 3840u) {
        return false;
    }
    if (mendoza::audio::g_bink_decode_seq_atomic.load(std::memory_order_acquire) == 0ULL) {
        return false;
    }
    const uint64_t last_ms = mendoza::audio::g_bink_last_decode_tick_ms.load(std::memory_order_acquire);
    if (last_ms == 0ULL) {
        return false;
    }
    const uint64_t now_ms = GetTickCount64();
    if (now_ms >= last_ms && (now_ms - last_ms) > 500ULL) {
        return false;
    }
    return true;
}

} // namespace mendoza::bink
