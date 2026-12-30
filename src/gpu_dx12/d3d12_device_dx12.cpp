// ============================================================================
//  Mendoza | GTA VI — DX12.X → Native DirectX 12 Translation Device (M1)
// ============================================================================

#include "d3d12_device_dx12.h"
#include "dx12_cmdlist_draw.h"
#include "dx12_com_wrappers.h"
#include "dx12_command_list.h"
#include "dx12_context.h"
#include "dx12_descriptors.h"
#include "dx12_detile.h"
#include "dx12_framedump.h"
#include "dx12_memory.h"
#include "dx12_pipeline.h"
#include "dx12_render_pass_graph.h"
#include "dx12_resource_tracker.h"
#include "dx12_stage_inspector.h"
#include "dx12_slot70.h"
#include "dx12_swapchain.h"
#include "../os_vfs/runtime_config.h"

#include <spdlog/spdlog.h>

#include <atomic>

namespace mendoza::gpu {

D3D12FrameStats get_d3d12_frame_stats() {
    D3D12FrameStats st{};
    uint64_t frame = 0;
    double fps = 0.0;
    uint32_t draws = 0;
    get_present_x_stats(frame, fps, draws);
    st.present_count = frame;
    st.present_fps = static_cast<float>(fps);
    st.draw_calls_last_frame = draws;

    const auto& sc = Dx12Swapchain::instance();
    if (sc.is_valid()) {
        st.backbuffer_width = sc.width();
        st.backbuffer_height = sc.height();
        st.backbuffer_format = static_cast<uint32_t>(sc.format());
    }
    return st;
}

bool begin_gpu_shutdown(uint32_t max_pool_wait_ms) {
    (void)max_pool_wait_ms;
    static std::atomic<bool> s_gpu_shutdown_started{false};
    return !s_gpu_shutdown_started.exchange(true, std::memory_order_acq_rel);
}

static void shutdown_gpu_resources_impl(bool from_present) {
    if (from_present) {
        shutdown_dx12_present_pipeline_unlocked();
    } else {
        shutdown_dx12_present_pipeline();
    }
    Dx12StageInspector::instance().shutdown();
    Dx12RenderPassGraph::instance().shutdown();
    Dx12FrameDump::instance().shutdown();
    Dx12CommandExecutor::instance().shutdown();
    const bool dev_lost = (Dx12ContextManager::instance().device_lost_count() > 0u);
    if (!dev_lost) {
        // Release DEFAULT/slab/ring GPU resources BEFORE PipelineLibrary::Serialize()
        // so the temporary ~430 MB serialize buffer does not push PrivateUsage > 16384 MB.
        Dx12DescriptorManager::instance().log_stats_summary("Shutdown");
        Dx12CommandBridge::instance().shutdown();
        Dx12DetilePipeline::instance().shutdown();
        dx12_slot70_shutdown();
        Dx12DescriptorManager::instance().shutdown();
        Dx12ResourceTracker::instance().shutdown();
        Dx12MemoryManager::instance().shutdown();
    }
    Dx12PipelineManager::instance().shutdown();
    if (Dx12PipelineManager::instance().wants_fast_exit()) {
        if (dev_lost) {
            Dx12DescriptorManager::instance().log_stats_summary("FastExit");
        }
        return;
    }
    if (dev_lost) {
        Dx12CommandBridge::instance().shutdown();
        Dx12DetilePipeline::instance().shutdown();
        dx12_slot70_shutdown();
        Dx12DescriptorManager::instance().shutdown();
        Dx12ResourceTracker::instance().shutdown();
        Dx12MemoryManager::instance().shutdown();
    }
}

void shutdown_gpu_resources() {
    shutdown_gpu_resources_impl(false);
}

void shutdown_gpu_resources_from_present() {
    shutdown_gpu_resources_impl(true);
}

HRESULT d3d12_xbox_create_device(
    void* pAdapter,
    void* pParameters,
    REFIID riid,
    void** ppDevice) {
    (void)pAdapter;
    (void)pParameters;
    (void)riid;
    if (!ppDevice) return E_POINTER;

    const auto cfg = mendoza::os::load_runtime_config();
    auto& ctx_mgr = Dx12ContextManager::instance();
    if (!ctx_mgr.is_valid() && !ctx_mgr.initialize(cfg.vram_budget_mb)) {
        spdlog::error("[d3d12_xs.dll] D3D12XboxCreateDevice failed: Dx12ContextManager init error");
        *ppDevice = nullptr;
        return E_FAIL;
    }

    Dx12MemoryManager::instance().initialize(cfg.vram_budget_mb);
    Dx12ResourceTracker::instance().initialize();
    Dx12DescriptorManager::instance().initialize();
    Dx12DetilePipeline::instance().initialize();
    Dx12CommandBridge::instance().initialize();
    Dx12PipelineManager::instance().initialize();
    Dx12CommandExecutor::instance().initialize();
    Dx12FrameDump::instance().initialize();
    Dx12RenderPassGraph::instance().initialize();
    Dx12StageInspector::instance().initialize();

    MendozaDeviceX* dev = create_mendoza_device_x();
    *ppDevice = dev;
    spdlog::info("[d3d12_xs.dll] D3D12XboxCreateDevice -> ID3D12DeviceX created (id={}, adapter='{}')",
                 dev->id, ctx_mgr.ctx().adapter_name);
    return S_OK;
}

} // namespace mendoza::gpu
