#pragma once
// ============================================================================
//  Mendoza | GTA VI — D3D12.X CommandList / Queue / Fence Bridge (Skeleton)
// ============================================================================

#include <cstdint>

namespace mendoza::gpu {

struct Dx12CommandBridgeStats {
    uint64_t command_lists_submitted = 0;
    uint64_t mesh_dispatches         = 0;
    uint64_t indirect_executions     = 0;
    uint64_t enhanced_barriers       = 0;
};

class Dx12CommandBridge {
public:
    static Dx12CommandBridge& instance();

    bool initialize();
    void shutdown();
    [[nodiscard]] Dx12CommandBridgeStats stats() const { return stats_; }

private:
    Dx12CommandBridge() = default;
    ~Dx12CommandBridge() = default;

    Dx12CommandBridgeStats stats_{};
};

} // namespace mendoza::gpu
