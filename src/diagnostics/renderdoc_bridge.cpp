// [RDOC] RenderDoc in-application bridge + DirectX 12 debug object naming.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d12.h>

#include "renderdoc_bridge.h"
#include "renderdoc_app.h"

#include <spdlog/spdlog.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace mendoza::diagnostics::rdoc {

namespace {

uint64_t read_env_u64(const char* name) {
    const char* s = std::getenv(name);
    if (!s || !*s) return 0ULL;
    uint64_t v = 0ULL;
    for (const char* p = s; *p; ++p) {
        if (*p >= '0' && *p <= '9') {
            v = v * 10ULL + static_cast<uint64_t>(*p - '0');
        } else if (v != 0ULL) {
            break;
        }
    }
    return v;
}

void log_flush() {
    if (auto lg = spdlog::default_logger()) lg->flush();
}

const uint64_t kTarget    = read_env_u64("MENDOZA_RD_CAPTURE_FRAME");
const uint64_t kCount     = read_env_u64("MENDOZA_RD_CAPTURE_COUNT");
const uint64_t kSpacingMs = read_env_u64("MENDOZA_RD_CAPTURE_SPACING_MS");
const uint64_t kMaxCount  = kCount != 0ULL ? kCount : 5ULL;
const uint64_t kGapMs     = kSpacingMs != 0ULL ? kSpacingMs : 15000ULL;

RENDERDOC_DevicePointer g_rd_dev = nullptr;
RENDERDOC_API_1_6_0* g_api = nullptr;

std::atomic<bool> g_labels{false};
std::atomic<bool> g_capturing{false};
std::atomic<bool> g_saved{false};
std::atomic<bool> g_one_shot_done{false};
std::atomic<uint64_t> g_capture_count{0};
std::atomic<uint64_t> g_last_end_ms{0};
std::atomic<uint32_t> g_completed{0};

void harvest_captures() {
    if (!g_api) return;
    const uint32_t num = g_api->GetNumCaptures();
    const uint32_t seen = g_completed.load(std::memory_order_relaxed);
    if (num <= seen) return;
    for (uint32_t i = seen; i < num; ++i) {
        char path[2048]{};
        uint32_t path_len = static_cast<uint32_t>(sizeof(path));
        const bool have_path =
            g_api->GetCapture(i, path, &path_len, nullptr) != 0 && path[0] != '\0';
        spdlog::info("[RDOC] CAPTURE_SAVED idx={} {}", i,
                     have_path ? path : "<path-unavailable>");
    }
    g_completed.store(num, std::memory_order_relaxed);
    log_flush();
}

bool one_shot_enabled() {
    static const bool on = []() -> bool {
        const char* e = std::getenv("MENDOZA_RDOC_CAPTURE");
        return e && e[0] == '1';
    }();
    return on;
}

} // namespace

bool enabled() {
    return kTarget != 0ULL;
}

uint64_t target_frame() {
    return kTarget;
}

bool api_loaded() {
    return g_api != nullptr;
}

bool is_capturing() {
    return g_capturing.load(std::memory_order_acquire);
}

void init_device(void* d3d12_device) {
    if ((!enabled() && !one_shot_enabled()) || !d3d12_device) return;
    g_rd_dev = d3d12_device;

    HMODULE mod = GetModuleHandleA("renderdoc.dll");
    if (!mod) {
        spdlog::warn("[RDOC] renderdoc.dll not loaded in this process; capture disabled");
        log_flush();
        return;
    }
    auto get_api = reinterpret_cast<pRENDERDOC_GetAPI>(
        reinterpret_cast<void*>(GetProcAddress(mod, "RENDERDOC_GetAPI")));
    if (!get_api) {
        spdlog::warn("[RDOC] RENDERDOC_GetAPI not exported by renderdoc.dll");
        log_flush();
        return;
    }
    void* api_ptr = nullptr;
    if (get_api(eRENDERDOC_API_Version_1_6_0, &api_ptr) != 1 || !api_ptr) {
        spdlog::warn("[RDOC] RENDERDOC_GetAPI(eRENDERDOC_API_Version_1_6_0) failed");
        log_flush();
        return;
    }
    g_api = reinterpret_cast<RENDERDOC_API_1_6_0*>(api_ptr);

    if (const char* path = std::getenv("MENDOZA_RD_CAPTURE_PATH"); path && *path) {
        g_api->SetCaptureFilePathTemplate(path);
    }
    g_api->SetCaptureOptionU32(eRENDERDOC_Option_CaptureCallstacks, 0);
    g_api->SetCaptureOptionU32(eRENDERDOC_Option_RefAllResources, 0);
    g_api->SetCaptureOptionU32(eRENDERDOC_Option_SaveAllInitials, 0);
    g_api->SetCaptureOptionU32(eRENDERDOC_Option_SoftMemoryLimit, 512);

    spdlog::info("[RDOC] API_LOADED (DX12) target_frame={} max_count={} gap_ms={} rd_dev=0x{:X}",
                 kTarget, kMaxCount, kGapMs, reinterpret_cast<uintptr_t>(g_rd_dev));
    log_flush();
}

void name_object(void* d3d12_object, const char* name) {
    if (!d3d12_object || !name || !*name) return;
    auto* obj = static_cast<ID3D12Object*>(d3d12_object);
    int wlen = MultiByteToWideChar(CP_UTF8, 0, name, -1, nullptr, 0);
    if (wlen <= 0) return;
    std::wstring wname(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, name, -1, wname.data(), wlen);
    obj->SetName(wname.c_str());
}

bool labels_active() {
    return g_labels.load(std::memory_order_relaxed);
}

void cmd_insert_label(void* d3d12_cmd_list, const char* name) {
    if (!d3d12_cmd_list || !name || !*name) return;
    if (!g_labels.load(std::memory_order_relaxed)) return;
    auto* cl = static_cast<ID3D12GraphicsCommandList*>(d3d12_cmd_list);
    cl->SetMarker(1u /* PIX_EVENT_ANSI_VERSION */, name, static_cast<UINT>(std::strlen(name) + 1));
}

void on_present(uint64_t frame, uint64_t mesh_draws, uint64_t frame_draws) {
    if (!enabled() || !g_api) return;

    const uint64_t now_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());

    if (g_capturing.load(std::memory_order_acquire)) {
        if (g_api->SetCaptureTitle) {
            char title[128]{};
            std::snprintf(title, sizeof(title),
                          "frame=%llu draws=%llu mesh=%llu",
                          static_cast<unsigned long long>(frame),
                          static_cast<unsigned long long>(frame_draws),
                          static_cast<unsigned long long>(mesh_draws));
            g_api->SetCaptureTitle(title);
        }
        const uint32_t ok = g_api->EndFrameCapture(g_rd_dev, nullptr);
        g_capturing.store(false, std::memory_order_release);
        g_labels.store(false, std::memory_order_relaxed);
        g_last_end_ms.store(now_ms, std::memory_order_relaxed);

        const uint64_t taken = g_capture_count.fetch_add(1ULL, std::memory_order_relaxed) + 1ULL;
        spdlog::info("[RDOC] CAPTURE_END n={}/{} ok={} frame={} frame_draws={} mesh_draws={}",
                     taken, kMaxCount, ok, frame, frame_draws, mesh_draws);
        log_flush();
        harvest_captures();

        if (taken >= kMaxCount && !g_saved.exchange(true, std::memory_order_relaxed)) {
            spdlog::info("[RDOC] DONE captures={} saved={} target={}",
                         taken, g_completed.load(std::memory_order_relaxed), kTarget);
            log_flush();
        }
        return;
    }

    if (g_saved.load(std::memory_order_relaxed)) return;
    const uint64_t taken = g_capture_count.load(std::memory_order_relaxed);
    if (taken >= kMaxCount) return;

    const bool in_3d = (mesh_draws > 0ULL && frame_draws >= 100ULL);
    const uint64_t last_ms = g_last_end_ms.load(std::memory_order_relaxed);
    const bool spaced = (taken == 0ULL) || (now_ms >= last_ms + kGapMs);

    if (frame >= kTarget && in_3d && spaced) {
        g_labels.store(true, std::memory_order_relaxed);
        g_capturing.store(true, std::memory_order_release);
        g_api->StartFrameCapture(g_rd_dev, nullptr);
        spdlog::info("[RDOC] CAPTURE_START n={}/{} frame={} frame_draws={} mesh_draws={}",
                     taken + 1ULL, kMaxCount, frame, frame_draws, mesh_draws);
        log_flush();
    }
}

void maybe_trigger_3d_capture(uint64_t frame, uint64_t mesh_draws, uint32_t world_streak) {
    if (!one_shot_enabled() || !g_api) return;
    if (world_streak < 1u || mesh_draws < 64ULL) return;
    if (g_one_shot_done.exchange(true, std::memory_order_relaxed)) return;
    g_api->TriggerCapture();
    spdlog::info("[RDOC] TRIGGER_CAPTURE frame={} mesh_draws={} world_streak={}",
                 frame, mesh_draws, world_streak);
    log_flush();
}

} // namespace mendoza::diagnostics::rdoc
