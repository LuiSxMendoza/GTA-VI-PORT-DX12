#pragma once
// ============================================================================
//  Mendoza | GTA VI — Live 4-Stage Pipeline Inspector & Probe (F3 / F4)
//  Zero-overhead when StageViewMode == Normal and no F4/MENDOZA_STAGE_PROBE
//  capture is armed for the current frame.
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d12.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace mendoza::gpu {

enum class StageViewMode : uint8_t {
    Normal     = 0, // ppResources[0]
    Quad2x2    = 1, // Depth | GBuf0 / SceneColor | Post0
    Depth      = 2,
    GBuf0      = 3,
    GBuf1      = 4,
    SceneColor = 5,
    Post0      = 6,
    Count      = 7,
};

enum class StageSlot : uint8_t {
    Depth      = 0,
    GBuf0      = 1,
    GBuf1      = 2,
    SceneColor = 3,
    Post0      = 4,
    Count      = 5,
};

constexpr size_t kStageSlotCount = static_cast<size_t>(StageSlot::Count);

const char* stage_view_mode_name(StageViewMode m) noexcept;
const char* stage_slot_name(StageSlot s) noexcept;

struct StageHudMetrics {
    bool        valid          = false;
    uint64_t    va             = 0;
    uint32_t    width          = 0;
    uint32_t    height         = 0;
    uint32_t    fmt            = 0;
    uint32_t    writes         = 0;
    uint32_t    real_writes    = 0;
    uint32_t    captured_op_idx = 0;
    float       clear_val[4]   = {0.f, 0.f, 0.f, 1.f};
    double      non_clear_pct  = 0.0;
    double      min_val        = 0.0;
    double      max_val        = 0.0;
    double      mean_val       = 0.0;
    uint64_t    nan_count      = 0;
    uint64_t    inf_count      = 0;
    double      real_pct       = 0.0;
    bool        has_cpu_stats  = false;
};

class Dx12StageInspector {
public:
    static Dx12StageInspector& instance();

    bool initialize();
    void shutdown();

    /// Mode control (F3 / MENDOZA_STAGE_VIEW=0..6).
    [[nodiscard]] StageViewMode view_mode() const noexcept {
        return static_cast<StageViewMode>(view_mode_.load(std::memory_order_relaxed));
    }
    void set_view_mode(StageViewMode m);
    void cycle_view_mode();
    void apply_force_3d_vis_if_needed(bool in_3d_world);

    /// Probe control (F4 / MENDOZA_STAGE_PROBE=1).
    void request_manual_probe();
    void arm_probe_for_frame(uint64_t frame);
    [[nodiscard]] bool probe_env_enabled() const noexcept {
        return probe_env_enabled_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] bool probe_completed() const noexcept {
        return probe_completed_.load(std::memory_order_acquire);
    }

    /// Fast O(1) guard: 0 overhead when Normal and no probe active.
    [[nodiscard]] bool is_recording_active() const noexcept {
        return recording_active_.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool has_any_stage_content() const noexcept;

    /// PresentX lifecycle hooks.
    void on_frame_begin(uint64_t frame, uint32_t prev_dx12_draws, bool bink_active);
    void on_frame_end(uint64_t frame, uint64_t present_va);

    /// Executor hooks (only called when is_recording_active() is true).
    void on_clear_rtv(ID3D12GraphicsCommandList* cmd, uint64_t base_va,
                      ID3D12Resource* nat_res, D3D12_RESOURCE_STATES cur_state,
                      const float clear_color[4], uint32_t w, uint32_t h, DXGI_FORMAT fmt);
    void on_clear_dsv(ID3D12GraphicsCommandList* cmd, uint64_t base_va,
                      ID3D12Resource* nat_res, D3D12_RESOURCE_STATES cur_state,
                      float clear_depth, uint32_t w, uint32_t h, DXGI_FORMAT fmt);
    void on_draw_or_mesh(uint32_t op_idx, bool is_mesh_or_indirect, bool is_fallback,
                         const uint64_t* rtv_vas, const uint32_t* rtv_ws, const uint32_t* rtv_hs,
                         const DXGI_FORMAT* rtv_fmts, uint8_t num_rtvs,
                         bool has_dsv, uint64_t dsv_va, uint32_t dsv_w, uint32_t dsv_h,
                         DXGI_FORMAT dsv_fmt);
    void on_dispatch_compute(uint32_t op_idx, bool is_fallback);
    void on_copy_texture(uint32_t op_idx, uint64_t src_va, uint64_t dst_va,
                         uint32_t dst_w, uint32_t dst_h, DXGI_FORMAT dst_fmt);

    /// Called at the end of execute_recorded_batch() before cmd->Close().
    /// Performs post-producer GPU copies into inspection textures with strict barrier restore.
    void capture_batch_snapshots(ID3D12GraphicsCommandList* cmd);

    /// Renders active StageViewMode (Quad2x2 or single stage) directly to swapchain RTV.
    /// Returns true if rendered (caller skips normal guest blit).
    bool render_view(ID3D12GraphicsCommandList* cmd, uint32_t win_w, uint32_t win_h);

    /// Snapshot metrics for ImGui HUD.
    void get_hud_metrics(std::array<StageHudMetrics, kStageSlotCount>& out,
                         uint64_t& out_probe_frame) const;

private:
    Dx12StageInspector() = default;
    ~Dx12StageInspector() = default;

    struct CandidateInfo {
        uint64_t    va            = 0;
        uint32_t    width         = 0;
        uint32_t    height        = 0;
        DXGI_FORMAT fmt           = DXGI_FORMAT_UNKNOWN;
        bool        is_dsv        = false;
        bool        is_mrt_rt0    = false;
        bool        is_mrt_rt1    = false;
        uint8_t     max_mrt_count = 0;
        bool        has_clear     = false;
        float       clear_val[4]  = {0.f, 0.f, 0.f, 1.f};
        uint32_t    heavy_writes  = 0; // DispatchMesh / ExecuteIndirect
        uint32_t    total_writes  = 0;
        uint32_t    real_writes   = 0;
        uint32_t    last_op_idx   = 0;
        uint32_t    dirty_gen     = 0;
        uint32_t    copied_gen    = 0;
    };

    struct StageTex {
        ID3D12Resource*       tex            = nullptr;
        uint32_t              width          = 0;
        uint32_t              height         = 0;
        DXGI_FORMAT           tex_fmt        = DXGI_FORMAT_UNKNOWN;
        DXGI_FORMAT           srv_fmt        = DXGI_FORMAT_UNKNOWN;
        bool                  is_depth       = false;
        bool                  has_content    = false;
        uint64_t              source_va      = 0;
        uint64_t              captured_frame = 0;
        float                 clear_val[4]   = {0.f, 0.f, 0.f, 1.f};
        uint32_t              writes         = 0;
        uint32_t              real_writes    = 0;
        uint32_t              captured_op    = 0;
    };

    struct PooledStageTex {
        ID3D12Resource* tex        = nullptr;
        StageSlot       slot       = StageSlot::Depth;
        uint32_t        width      = 0;
        uint32_t        height     = 0;
        DXGI_FORMAT     tex_fmt    = DXGI_FORMAT_UNKNOWN;
        DXGI_FORMAT     srv_fmt    = DXGI_FORMAT_UNKNOWN;
        uint64_t        last_frame = 0;
    };

    struct DeferredRelease {
        ID3D12Resource* res          = nullptr;
        uint64_t        retire_frame = 0;
        uint64_t        retire_fence = 0;
    };

    bool ensure_pipeline();
    bool ensure_stage_texture_locked(StageSlot slot, uint32_t w, uint32_t h,
                                     DXGI_FORMAT src_fmt, bool is_depth);
    bool copy_into_stage_locked(ID3D12GraphicsCommandList* cmd, StageSlot slot,
                                uint64_t src_va, ID3D12Resource* src_res,
                                D3D12_RESOURCE_STATES prev_state,
                                const CandidateInfo& cand);
    void classify_stages_locked(uint64_t present_va, std::array<uint64_t, kStageSlotCount>& out_vas) const;
    void run_probe_export(uint64_t frame, uint64_t present_va);
    void update_recording_flag();
    void retire_deferred_releases_locked(uint64_t frame);

    std::atomic<uint8_t>  view_mode_{static_cast<uint8_t>(StageViewMode::Normal)};
    StageViewMode         force_3d_vis_mode_ = StageViewMode::Normal;
    bool                  force_3d_vis_applied_ = false;
    std::atomic<bool>     probe_env_enabled_{false};
    std::atomic<bool>     probe_completed_{false};
    std::atomic<bool>     manual_probe_pending_{false};
    std::atomic<bool>     probe_capturing_{false};
    std::atomic<bool>     any_non_clear_content_{false};
    std::atomic<bool>     recording_active_{false};
    std::atomic<uint64_t> probe_target_frame_{0};
    uint64_t              forced_probe_frame_    = 0;
    uint64_t              current_frame_         = 0;
    uint64_t              last_present_va_       = 0;
    uint32_t              frame_op_seq_          = 0;
    uint32_t              compute_dirty_gen_     = 0;
    uint32_t              sustained_3d_frames_   = 0;
    uint32_t              probe_auto_retries_    = 0;
    uint64_t              next_auto_probe_frame_ = 0;
    bool                  initialized_        = false;
    bool                  pipeline_ready_     = false;
    bool                  pipeline_failed_    = false;

    mutable std::mutex mtx_;
    std::unordered_map<uint64_t, CandidateInfo> candidates_;
    std::array<uint64_t, kStageSlotCount>       prev_frame_vas_{};
    std::array<StageTex, kStageSlotCount>       stages_{};
    std::array<StageHudMetrics, kStageSlotCount> hud_metrics_{};
    uint64_t                                    hud_probe_frame_ = 0;
    std::vector<PooledStageTex>                 stage_tex_pool_;
    std::vector<DeferredRelease>                deferred_releases_;

    // Dedicated visualization pipeline + shader-visible SRV heap (5 stage slots)
    ID3D12DescriptorHeap* srv_heap_   = nullptr;
    UINT                  srv_stride_ = 0;
    ID3D12RootSignature*  vis_rs_     = nullptr;
    ID3D12PipelineState*  vis_pso_    = nullptr;
};

} // namespace mendoza::gpu
