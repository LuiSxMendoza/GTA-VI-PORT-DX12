// ============================================================================
//  Mendoza | GTA VI — Real-Time Debug Overlay (ImGui + DirectX 12 + SDL3)
//  In M1+, ImGui renders inside the unified PresentX pass (Dx12BinkOverlay)
//  on the presentation thread to share a single swapchain & SDL3 window.
// ============================================================================

#include "debug_overlay.h"

#include "gpu_dx12/dx12_bink_overlay.h"

#include <spdlog/spdlog.h>

namespace mendoza::diagnostics {

DebugOverlay& DebugOverlay::instance() {
    static DebugOverlay inst;
    return inst;
}

DebugOverlay::~DebugOverlay() {
    stop();
}

bool DebugOverlay::start_async() {
    if (running_.load()) return true;
    stop_requested_.store(false);
    auto& overlay = mendoza::gpu::Dx12BinkOverlay::instance();
    overlay.set_iat_hook_count(iat_hooks_.load());
    overlay.set_vram_budget_mb(vram_budget_mb_.load());
    running_.store(true);
    spdlog::info("[DebugOverlay] Bound to unified PresentX ImGui DX12 pass (iat_hooks={}, vram_budget={} MB)",
                 iat_hooks_.load(), vram_budget_mb_.load());
    return true;
}

void DebugOverlay::stop() {
    stop_requested_.store(true);
    if (ui_thread_.joinable()) {
        ui_thread_.join();
    }
    running_.store(false);
    window_ = nullptr;
}

void DebugOverlay::run_loop() {
    running_.store(false);
}

} // namespace mendoza::diagnostics
