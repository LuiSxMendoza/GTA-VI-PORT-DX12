#pragma once
// ============================================================================
//  Mendoza | GTA VI — Native DX12 FrameDump & Pass Inspector (M3 — Hito D)
//  Activated via MENDOZA_FRAMEDUMP=1. Captures executed graphics/clear passes
//  and PRESENT_BB to logs/framedump_dx12_f<frame>/ (passes.json + RGBA8 PNGs)
//  with nonzero_px, mean_rgb, PSO key and DXIL/bindless diagnostics.
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d12.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace mendoza::gpu {

struct FrameDumpPassRecord {
    uint32_t    pass_idx    = 0;
    std::string kind;       // "CLEAR_RTV", "DRAW", "PRESENT_BB"
    uint64_t    pso_key     = 0;
    bool        is_fallback = false;
    uint32_t    vtx_count   = 0;
    uint64_t    rt_va       = 0;
    uint32_t    width       = 0;
    uint32_t    height      = 0;
    uint32_t    dxgi_format = 0;
    uint64_t    nonzero_px  = 0;
    uint64_t    total_px    = 0;
    double      nonzero_pct = 0.0;
    double      mean_r      = 0.0;
    double      mean_g      = 0.0;
    double      mean_b      = 0.0;
    std::string png_file;
};

struct FrameDumpSummary {
    bool        enabled          = false;
    bool        completed        = false;
    uint64_t    captured_frame   = 0;
    uint32_t    passes_recorded  = 0;
    uint32_t    pngs_written     = 0;
    uint32_t    nonzero_pngs     = 0;
    uint64_t    present_bb_nz    = 0;
    std::string dump_dir;
    std::string passes_json_path;
};

class Dx12FrameDump {
public:
    static constexpr uint32_t kMaxPassPngs = 12;

    static Dx12FrameDump& instance();

    bool initialize();
    void shutdown();

    [[nodiscard]] bool is_enabled() const {
        return enabled_.load(std::memory_order_acquire);
    }

    /// Called at the start of PresentX(frame) before rendering the frame.
    void on_frame_begin(uint64_t frame);

    /// True if the current submit/frame should record pass snapshots.
    [[nodiscard]] bool is_capturing_passes() const {
        return capturing_passes_.load(std::memory_order_acquire);
    }

    [[nodiscard]] uint32_t min_draws() const { return min_draws_; }

    /// Capture a single RenderTarget texture via an isolated GPU readback copy.
    /// Safe to call after the GPU work writing `rt_res` has completed or with
    /// an explicit state transition from `current_state` -> COPY_SOURCE -> `current_state`.
    bool capture_texture_pass(const char* kind,
                              uint64_t pso_key,
                              bool is_fallback,
                              uint32_t vtx_count,
                              uint64_t rt_va,
                              ID3D12Resource* rt_res,
                              D3D12_RESOURCE_STATES current_state);

    /// Capture the presented backbuffer (guest ppResources[0] or swapchain BB)
    /// and flush passes.json to disk.
    bool finalize_present_bb(uint64_t frame,
                             const char* source_label,
                             ID3D12Resource* bb_res,
                             D3D12_RESOURCE_STATES current_state,
                             uint32_t dx12_draws,
                             uint32_t dxil_ok,
                             uint32_t dx12_pso,
                             uint64_t invalid_guest_descs);

    [[nodiscard]] FrameDumpSummary summary() const;

private:
    Dx12FrameDump() = default;
    ~Dx12FrameDump() = default;

    bool ensure_dump_dir(uint64_t frame);
    bool readback_texture_to_rgba8(ID3D12Resource* src_res,
                                   D3D12_RESOURCE_STATES current_state,
                                   std::vector<uint8_t>& out_rgba,
                                   uint32_t& out_w,
                                   uint32_t& out_h,
                                   DXGI_FORMAT& out_fmt);
    bool write_passes_json_locked(uint64_t frame,
                                  const char* present_source,
                                  uint32_t dx12_draws,
                                  uint32_t dxil_ok,
                                  uint32_t dx12_pso,
                                  uint64_t invalid_guest_descs);

    std::atomic<bool> enabled_{false};
    std::atomic<bool> initialized_{false};
    std::atomic<bool> capturing_passes_{false};
    std::atomic<bool> completed_{false};

    uint64_t target_frame_  = 0; // 0 = auto (first frame with DX12 draws, fallback at frame 180)
    uint32_t min_draws_     = 0;
    uint64_t active_frame_  = 0;
    uint32_t pngs_written_  = 0;
    uint32_t nonzero_pngs_  = 0;
    uint64_t present_bb_nz_ = 0;

    mutable std::mutex               mtx_;
    std::filesystem::path            dump_dir_;
    std::string                      passes_json_path_;
    std::vector<FrameDumpPassRecord> passes_;
    FrameDumpPassRecord              present_bb_{};
    bool                             has_present_bb_ = false;

    // Dedicated copy/readback helper objects (isolated from guest & swapchain cmdlists)
    ID3D12CommandAllocator*    copy_alloc_ = nullptr;
    ID3D12GraphicsCommandList* copy_cmd_   = nullptr;
    ID3D12Fence*               copy_fence_ = nullptr;
    HANDLE                     copy_event_ = nullptr;
    uint64_t                   fence_val_  = 1;
};

} // namespace mendoza::gpu
