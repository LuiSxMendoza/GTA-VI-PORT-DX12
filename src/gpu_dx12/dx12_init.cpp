// ============================================================================
//  Mendoza | GTA VI — Native DirectX 12 Initialization (Skeleton)
// ============================================================================

#include "dx12_init.h"

#include <spdlog/spdlog.h>

namespace mendoza::gpu {

Dx12Init& Dx12Init::instance() {
    static Dx12Init inst;
    return inst;
}

bool Dx12Init::initialize(uint64_t vram_budget_mb) {
    if (ctx_.valid) return true;
    ctx_.vram_budget_mb = vram_budget_mb;
    // Full DXGI/D3D12 device & Agility SDK bring-up deferred until architecture review.
    spdlog::info("[Dx12Init] Skeleton initialized (vram_budget={} MB)", vram_budget_mb);
    return true;
}

void Dx12Init::shutdown() {
    ctx_ = Dx12Context{};
    spdlog::info("[Dx12Init] Skeleton shutdown");
}

} // namespace mendoza::gpu
