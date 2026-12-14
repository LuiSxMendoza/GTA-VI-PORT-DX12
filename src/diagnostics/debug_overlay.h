#pragma once
// ============================================================================
//  Mendoza | GTA VI — Real-Time Debug Overlay (ImGui + DirectX 12 + SDL3)
// ============================================================================

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

struct SDL_Window;

namespace mendoza::diagnostics {

struct OverlayStats {
    uint64_t dx12_stub_calls = 0;
    uint64_t exceptions_caught = 0;
    size_t   iat_hooks = 0;
    size_t   detour_hooks = 0;
    size_t   unified_mem_bytes = 0;
    std::string gpu_name;
    std::string last_exception;
};

class DebugOverlay {
public:
    static DebugOverlay& instance();

    /// Start the SDL3 + DX12 + ImGui window & overlay thread (safe post-DllMain).
    bool start_async();
    void stop();

    void set_iat_hook_count(size_t count) { iat_hooks_.store(count); }
    void set_vram_budget_mb(uint64_t mb) { vram_budget_mb_.store(mb); }
    [[nodiscard]] bool is_running() const { return running_.load(); }

private:
    DebugOverlay() = default;
    ~DebugOverlay();

    void run_loop();

    std::atomic<bool>     running_{false};
    std::atomic<bool>     stop_requested_{false};
    std::atomic<size_t>   iat_hooks_{0};
    std::atomic<uint64_t> vram_budget_mb_{7054};
    std::thread           ui_thread_;
    SDL_Window*           window_ = nullptr;
};

} // namespace mendoza::diagnostics
