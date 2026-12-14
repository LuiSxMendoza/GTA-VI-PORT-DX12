// ============================================================================
//  Mendoza | GTA VI — D3D12.X CommandList / Queue / Fence Bridge (Skeleton)
// ============================================================================

#include "dx12_command_list.h"

namespace mendoza::gpu {

Dx12CommandBridge& Dx12CommandBridge::instance() {
    static Dx12CommandBridge inst;
    return inst;
}

bool Dx12CommandBridge::initialize() {
    return true;
}

void Dx12CommandBridge::shutdown() {
    stats_ = Dx12CommandBridgeStats{};
}

} // namespace mendoza::gpu
