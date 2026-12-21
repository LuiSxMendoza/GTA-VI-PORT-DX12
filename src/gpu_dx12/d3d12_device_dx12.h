#pragma once
// ============================================================================
//  Mendoza | GTA VI — DX12.X → Native DirectX 12 Translation Device (Skeleton)
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <guiddef.h>

#include <cstdint>

namespace mendoza::gpu {

struct D3D12FrameStats {
    uint64_t present_count = 0;
    float    present_fps = 0.0f;
    uint64_t draw_calls_total = 0;
    uint64_t draw_calls_last_frame = 0;
    uint64_t dispatch_calls_total = 0;
    uint64_t clear_calls_total = 0;
    uint64_t pso_created_total = 0;
    uint64_t shaders_registered = 0;
    uint64_t shaders_translated = 0;
    uint64_t dx12_pipelines_created = 0;
    uint64_t dx12_draws_submitted = 0;
    uint32_t backbuffer_width = 0;
    uint32_t backbuffer_height = 0;
    uint32_t backbuffer_format = 0;
    uint64_t backbuffer_va = 0;
    float    clear_color[4] = {0.06f, 0.06f, 0.08f, 1.0f};
    bool     has_clear_color = false;
};

D3D12FrameStats get_d3d12_frame_stats();

bool begin_gpu_shutdown(uint32_t max_pool_wait_ms = 1500u);
void shutdown_gpu_resources();
void shutdown_gpu_resources_from_present();

HRESULT d3d12_xbox_create_device(
    void* pAdapter,
    void* pParameters,
    REFIID riid,
    void** ppDevice);

} // namespace mendoza::gpu
