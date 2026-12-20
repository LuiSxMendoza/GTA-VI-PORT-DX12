#pragma once
// ============================================================================
//  Mendoza | GTA VI — GPU Detiling Pipeline (SW_4KB_S -> Linear via CS 6.6)
//  Compiles & signs the HLSL cs_6_6 detile kernel in-process using dynamically
//  loaded dxcompiler.dll + dxil.dll (no hardcoded host paths), caches DXIL in
//  cache/dxil/, and reads tiled guest data from the Upload Ring (never
//  OpenExistingHeapFromAddress on VirtualAlloc2 placeholders).
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d12.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace mendoza::gpu {

struct DetileStats {
    bool     initialized         = false;
    bool     dxil_cached         = false;
    bool     dxil_signed         = false;
    bool     smoke_dispatch_ok   = false;
    uint32_t dxil_bytes          = 0;
    uint64_t dispatches_total    = 0;
    uint64_t bytes_detiled       = 0;
    uint64_t xg_hooks_seen       = 0;
    uint64_t xg_dispatches_gpu   = 0;
    uint64_t dstorage_dirty_seen = 0;
};

struct DetileSubresourceDesc {
    uint32_t    width_pixels   = 1;
    uint32_t    height_pixels  = 1;
    DXGI_FORMAT format         = DXGI_FORMAT_UNKNOWN;
    uint32_t    subresource    = 0;
    bool        is_linear      = false;
    uint32_t    src_row_pitch  = 0;
    const void* src_data       = nullptr;
    size_t      src_bytes      = 0;
};

class Dx12DetilePipeline {
public:
    static Dx12DetilePipeline& instance();

    bool initialize();
    void shutdown();

    bool is_ready() const { return ready_.load(std::memory_order_acquire); }

    /// Execute GPU detile (SW_4KB_S -> linear) into a promoted native ID3D12Resource*.
    /// Uploads source data through Dx12MemoryManager::alloc_upload_ring() and dispatches cs_6_6.
    bool detile_to_native_texture(ID3D12Resource* dst_texture,
                                  D3D12_RESOURCE_STATES current_state,
                                  const DetileSubresourceDesc& desc);

    /// Hook called from xg_xs::CopyIntoSubresource when guest writes a subresource.
    void on_xg_subresource_upload(uint64_t texture_base_va,
                                  uint32_t width_pixels,
                                  uint32_t height_pixels,
                                  DXGI_FORMAT format,
                                  uint32_t subresource,
                                  bool is_tiled_4kb_s,
                                  const void* src_data,
                                  size_t src_bytes,
                                  uint32_t src_row_pitch = 0u);

    /// Telemetry hook called from DStorage (ttdb/BCPack) on texture streaming writes.
    void on_dstorage_texture_write(uint64_t dst_va, size_t bytes, uint32_t swizzle_mode, uint32_t bcpack_mode);

    DetileStats stats() const;

private:
    Dx12DetilePipeline() = default;
    ~Dx12DetilePipeline() { shutdown(); }

    bool load_dxc_libraries();
    bool compile_or_load_dxil(std::vector<uint8_t>& out_dxil, bool& out_cached, bool& out_signed);
    bool create_pipeline_objects(const std::vector<uint8_t>& dxil);
    bool run_smoke_dispatch();
    bool ensure_scratch_uav_locked(size_t required_bytes);
    bool submit_and_wait_locked();

    mutable std::mutex          mtx_;
    std::atomic<bool>           ready_{false};

    HMODULE                     dxil_mod_        = nullptr;
    HMODULE                     dxcompiler_mod_  = nullptr;
    std::string                 dxc_source_dir_;

    ID3D12RootSignature*        root_sig_        = nullptr;
    ID3D12PipelineState*        pso_             = nullptr;
    ID3D12CommandAllocator*     cmd_alloc_       = nullptr;
    ID3D12GraphicsCommandList*  cmd_list_        = nullptr;
    ID3D12Fence*                fence_           = nullptr;
    HANDLE                      fence_event_     = nullptr;
    uint64_t                    fence_value_     = 0;

    ID3D12Resource*             scratch_uav_     = nullptr;
    size_t                      scratch_uav_sz_  = 0;

    bool                        dxil_cached_     = false;
    bool                        dxil_signed_     = false;
    bool                        smoke_ok_        = false;
    uint32_t                    dxil_bytes_      = 0;

    std::atomic<uint64_t>       dispatches_total_{0};
    std::atomic<uint64_t>       bytes_detiled_{0};
    std::atomic<uint64_t>       xg_hooks_seen_{0};
    std::atomic<uint64_t>       xg_dispatches_gpu_{0};
    std::atomic<uint64_t>       dstorage_dirty_seen_{0};
};

} // namespace mendoza::gpu
