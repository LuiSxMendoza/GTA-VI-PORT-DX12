#pragma once
// ============================================================================
//  Mendoza | GTA VI — Native DirectX 12 Initialization (Skeleton)
//  Manages IDXGIFactory6 / IDXGIAdapter4 / ID3D12Device10 + Agility SDK setup.
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>

#include <cstdint>
#include <string>

namespace mendoza::gpu {

struct Dx12Context {
    IDXGIFactory6* factory = nullptr;
    IDXGIAdapter4* adapter = nullptr;
    ID3D12Device*  device  = nullptr;
    ID3D12CommandQueue* direct_queue  = nullptr;
    ID3D12CommandQueue* compute_queue = nullptr;
    ID3D12CommandQueue* copy_queue    = nullptr;

    std::string adapter_name;
    uint64_t    dedicated_vram_mb = 0;
    uint64_t    vram_budget_mb    = 7054;
    bool        supports_mesh_shaders     = false;
    bool        supports_enhanced_barriers = false;
    bool        supports_sm_6_6           = false;
    bool        valid                     = false;
};

class Dx12Init {
public:
    static Dx12Init& instance();

    bool initialize(uint64_t vram_budget_mb = 7054);
    void shutdown();

    [[nodiscard]] const Dx12Context& ctx() const { return ctx_; }

private:
    Dx12Init() = default;
    ~Dx12Init() = default;

    Dx12Context ctx_{};
};

} // namespace mendoza::gpu
