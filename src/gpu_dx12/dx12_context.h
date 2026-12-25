#pragma once
// ============================================================================
//  Mendoza | GTA VI — Native DirectX 12 Context (Agility SDK 1.618.5)
//  Loads D3D12Core.dll via ID3D12SDKConfiguration1::CreateDeviceFactory,
//  configures DRED + optional ID3D12Debug6/GBV/InfoQueue1, creates
//  ID3D12Device10 + DIRECT/COMPUTE/COPY queues and tracks VRAM budget.
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

namespace mendoza::gpu {

struct Dx12Context {
    ID3D12SDKConfiguration1* sdk_config     = nullptr;
    ID3D12DeviceFactory*     device_factory = nullptr;
    IDXGIFactory6*           factory        = nullptr;
    IDXGIAdapter4*           adapter        = nullptr;
    ID3D12Device10*          device         = nullptr;
    ID3D12InfoQueue1*        info_queue1    = nullptr;
    DWORD                    info_cookie    = 0;

    ID3D12CommandQueue*      direct_queue   = nullptr;
    ID3D12CommandQueue*      compute_queue  = nullptr;
    ID3D12CommandQueue*      copy_queue     = nullptr;

    ID3D12Fence*             idle_fence     = nullptr;
    HANDLE                   idle_event     = nullptr;
    uint64_t                 idle_fence_val = 0;

    std::string              adapter_name;
    std::string              agility_dll_path;
    std::string              agility_dll_version;
    LUID                     adapter_luid{};
    uint64_t                 dedicated_vram_mb         = 0;
    uint64_t                 vram_budget_mb            = 7054;
    uint32_t                 agility_sdk_version       = 0;
    uint32_t                 shader_model              = 0;
    uint32_t                 mesh_shader_tier          = 0;
    bool                     agility_loaded            = false;
    bool                     debug_layer_enabled       = false;
    bool                     gbv_enabled               = false;
    bool                     dred_enabled              = false;
    bool                     supports_enhanced_barriers = false;
    bool                     supports_mesh_shaders     = false;
    bool                     supports_sm_6_6           = false;
    bool                     allow_tearing             = false;
    bool                     valid                     = false;
};

class Dx12ContextManager {
public:
    static Dx12ContextManager& instance();

    bool initialize(uint64_t vram_budget_mb = 7054);
    void shutdown();

    /// Wait until DIRECT, COMPUTE, and COPY queues have finished all queued work.
    void wait_for_gpu_idle();

    /// Query current local VRAM usage (MB) via IDXGIAdapter3::QueryVideoMemoryInfo.
    [[nodiscard]] uint64_t query_vram_usage_mb() const;

    /// Query current non-local (shared system) VRAM usage (MB) via IDXGIAdapter3::QueryVideoMemoryInfo.
    [[nodiscard]] uint64_t query_nonlocal_vram_usage_mb() const;

    /// Dump DRED Auto-Breadcrumbs & Page Faults on DXGI_ERROR_DEVICE_REMOVED.
    void dump_dred_report(HRESULT removed_reason);

    [[nodiscard]] const Dx12Context& ctx() const { return ctx_; }
    [[nodiscard]] bool is_valid() const { return ctx_.valid; }

    [[nodiscard]] uint64_t debug_error_count() const {
        return debug_errors_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint64_t debug_warning_count() const {
        return debug_warnings_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint64_t device_lost_count() const {
        return device_lost_count_.load(std::memory_order_relaxed);
    }

    void on_debug_message(D3D12_MESSAGE_CATEGORY category,
                          D3D12_MESSAGE_SEVERITY severity,
                          D3D12_MESSAGE_ID id,
                          const char* description);

private:
    Dx12ContextManager() = default;
    ~Dx12ContextManager() = default;

    bool init_agility_factory(bool want_debug, bool want_gbv, bool want_dred);
    void inspect_loaded_d3d12core();
    void install_info_queue_callback();
    void shutdown_locked();

    mutable std::mutex mutex_;
    Dx12Context ctx_{};
    std::atomic<uint64_t> debug_errors_{0};
    std::atomic<uint64_t> debug_warnings_{0};
    std::atomic<uint64_t> device_lost_count_{0};
    std::atomic<bool>     dred_reported_{false};
};

} // namespace mendoza::gpu
