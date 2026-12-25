#pragma once
// ============================================================================
//  Mendoza | GTA VI — Unified PresentX Pipeline (Bink2 4K YUV + ImGui DX12)
//  Composites Bink2 4K CPU planes (Y/Cr/Cb) via fenced Upload Ring -> DEFAULT
//  DX12 textures + fullscreen YUV->RGB shader and renders ImGui_ImplSDL3 +
//  ImGui_ImplDX12 in the exact same PresentX command list & RTV pass.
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

namespace mendoza::gpu {

struct PresentOverlayStats {
    uint64_t frame_count         = 0;
    double   fps                 = 0.0;
    uint32_t draws               = 0;
    uint32_t dx12_draws          = 0;
    uint32_t dxil_ok             = 0;
    uint32_t dx12_pso            = 0;
    uint64_t invalid_guest_descs = 0;
    uint64_t bink_decode_seq     = 0;
    uint32_t bink_w              = 0;
    uint32_t bink_h              = 0;
    uint8_t  bink_mode           = 0; // BinkOverlayMode
    uint32_t bink_suppressed_count = 0;
    uint32_t bink_suppressed_w     = 0;
    uint32_t bink_suppressed_h     = 0;
    bool     bink_active         = false;
    bool     guest_blitted       = false;
    bool     in_3d_world         = false;
    uint64_t iat_hooks           = 0;
    uint64_t vram_budget_mb      = 7054;
};

enum class BinkOverlayMode : uint8_t { Auto = 0, ForceOff = 1, ForceOn = 2 };

const char* bink_overlay_mode_name(BinkOverlayMode m) noexcept;
BinkOverlayMode bink_overlay_mode_from_env() noexcept;

/// True solo si el overlay dibujo un FMV calificado sustituyendo el blit del swapchain
/// (Auto/ForceOn sobre FMV). Lo lee el executor para el candado de skip de draws.
bool bink_overlay_replacing_swapchain() noexcept;

class Dx12BinkOverlay {
public:
    static constexpr uint32_t kSlotsInFlight          = 3;
    static constexpr uint32_t kGuestSrvBase           = 3; // 3..5 per-frame guest PresentX SRV
    static constexpr uint32_t kLoadingSnapshotSrvSlot = 6; // 6 dedicated GPU loading backdrop snapshot SRV
    static constexpr uint32_t kImGuiSrvBase           = 7; // 7..63 ImGui
    static constexpr uint32_t kSrvHeapSize            = 64; // 0..2 Bink, 3..5 Guest, 6 LoadingSnap, 7..63 ImGui

    static Dx12BinkOverlay& instance();

    /// Must be called on the presentation thread after Dx12Swapchain is initialized.
    bool initialize();

    /// Pump SDL3 events, poll InputBridge, upload Bink2 planes (or blit guest ppResources[0]),
    /// draw ImGui in the same PresentX command list, present, and finalize FrameDump if active.
    bool render_and_present(uint64_t present_frame,
                            double fps,
                            uint32_t draws,
                            uint32_t dx12_draws,
                            uint32_t dxil_ok,
                            uint32_t dx12_pso,
                            uint64_t guest_present_va,
                            uint64_t invalid_guest_descs,
                            bool& out_bink_active,
                            bool& out_guest_blitted,
                            uint32_t& out_bink_w,
                            uint32_t& out_bink_h);

    /// R3 Bloque 3 (Mode A): Blocking 30 FPS PresentX precompile gate during 3D loading.
    /// Invoked BEFORE presenting the frame; strictly locked out during Bink2 4K and Onboarding.
    void run_precompile_gate_if_needed(uint64_t present_frame,
                                       double fps,
                                       uint32_t draws,
                                       uint32_t dx12_draws,
                                       uint64_t guest_present_va,
                                       uint64_t invalid_guest_descs);

    void shutdown();

    void set_iat_hook_count(uint64_t count) { iat_hooks_.store(count, std::memory_order_relaxed); }
    void set_vram_budget_mb(uint64_t mb) { vram_budget_mb_.store(mb, std::memory_order_relaxed); }
    void toggle_overlay() { show_overlay_ = !show_overlay_; }
    void cycle_bink_mode();
    [[nodiscard]] BinkOverlayMode bink_mode() const noexcept {
        return static_cast<BinkOverlayMode>(bink_mode_.load(std::memory_order_relaxed));
    }
    [[nodiscard]] bool bink_replacing() const noexcept {
        return bink_replacing_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint32_t world3d_frames_seen() const noexcept {
        return world3d_frames_seen_;
    }

    /// ImGui SRV descriptor allocator callbacks (slots 3..kSrvHeapSize-1).
    void alloc_imgui_srv(D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu,
                         D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu);
    void free_imgui_srv(D3D12_CPU_DESCRIPTOR_HANDLE cpu,
                        D3D12_GPU_DESCRIPTOR_HANDLE gpu);

private:
    Dx12BinkOverlay() = default;
    ~Dx12BinkOverlay() = default;

    bool create_bink_pipeline();
    bool try_blit_guest_present(ID3D12GraphicsCommandList* cmd,
                                uint32_t frame_idx,
                                uint64_t guest_va,
                                uint32_t win_w,
                                uint32_t win_h,
                                uint32_t dx12_draws = 0);
    void capture_loading_backdrop_snapshot(ID3D12GraphicsCommandList* cmd, ID3D12Resource* src_rt);
    bool try_blit_loading_snapshot(ID3D12GraphicsCommandList* cmd, uint32_t win_w, uint32_t win_h);
    bool ensure_bink_textures(uint32_t y_w, uint32_t y_h, uint32_t c_w, uint32_t c_h);
    void release_bink_textures();
    bool upload_bink_planes(ID3D12GraphicsCommandList* cmd,
                            uint32_t frame_idx,
                            const void* y_ptr, uint32_t y_pitch,
                            const void* cr_ptr, uint32_t c_pitch,
                            const void* cb_ptr);
    void pump_sdl_events(uint64_t present_frame);
    void draw_imgui_hud(const PresentOverlayStats& st,
                        const struct PrecompileUiRenderState* forced_precompile_ui = nullptr);
    bool should_capture_verify(uint64_t frame, bool bink_active, bool bink_just_changed,
                               uint32_t dx12_draws) const;
    void ensure_graceful_shutdown_event();
    bool check_graceful_shutdown_requested();
    void perform_graceful_shutdown_and_exit();
    void maybe_write_watchdog_heartbeat(bool mode_a_active,
                                        uint64_t present_frame,
                                        uint32_t dx12_draws,
                                        bool in_3d_world);
    bool consume_watchdog_capture_request(uint64_t present_frame, std::string& out_png_path);

    ID3D12DescriptorHeap* srv_heap_        = nullptr;
    UINT                  srv_stride_      = 0;
    std::array<bool, kSrvHeapSize> srv_used_{};
    std::mutex            srv_mtx_;

    // Bink2 YUV420 -> RGBA & Guest PresentX Blit DX12 pipelines (SM 5.0 DXBC)
    ID3D12RootSignature*  bink_rs_         = nullptr;
    ID3D12PipelineState*  bink_pso_        = nullptr;
    ID3D12RootSignature*  guest_blit_rs_   = nullptr;
    ID3D12PipelineState*  guest_blit_pso_  = nullptr;
    std::array<ID3D12Resource*, kSlotsInFlight> guest_blit_keepalive_{};

    // Bink2 VRAM textures (DEFAULT heap) + per-frame Upload Ring buffers
    ID3D12Resource*       tex_y_           = nullptr;
    ID3D12Resource*       tex_cr_          = nullptr;
    ID3D12Resource*       tex_cb_          = nullptr;
    std::array<ID3D12Resource*, kSlotsInFlight> upload_ring_{};
    std::array<uint8_t*, kSlotsInFlight>        upload_mapped_{};
    uint64_t              upload_slot_bytes_ = 0;
    uint32_t              bink_y_w_          = 0;
    uint32_t              bink_y_h_          = 0;
    uint32_t              bink_c_w_          = 0;
    uint32_t              bink_c_h_          = 0;
    uint32_t              bink_y_row_pitch_  = 0;
    uint32_t              bink_c_row_pitch_  = 0;
    uint64_t              bink_cr_off_       = 0;
    uint64_t              bink_cb_off_       = 0;
    uint64_t              last_uploaded_seq_ = 0;
    bool                  bink_textures_ready_ = false;
    bool                  last_bink_active_    = false;

    std::atomic<uint8_t>  bink_mode_{static_cast<uint8_t>(BinkOverlayMode::Auto)};
    std::atomic<bool>     bink_replacing_{false};
    uint32_t              bink_suppressed_count_ = 0;
    uint32_t              bink_suppressed_w_     = 0;
    uint32_t              bink_suppressed_h_     = 0;

    bool                  imgui_ready_      = false;
    bool                  initialized_      = false;
    bool                  show_overlay_     = true;
    bool                  verify_enabled_   = true;
    uint32_t              verify_every_n_   = 180;
    uint32_t              sync_interval_    = 1;

    std::atomic<uint64_t> iat_hooks_{0};
    std::atomic<uint64_t> vram_budget_mb_{7054};

    // [R3-Candado2] Lightweight per-60-frame Bink2 performance breakdown accumulators.
    uint32_t              bink_perf_samples_      = 0;
    double                bink_perf_xinput_ms_    = 0.0;
    double                bink_perf_upload_ms_    = 0.0;
    double                bink_perf_exec_ms_      = 0.0;
    double                bink_perf_exec_det_ms_  = 0.0;
    double                bink_perf_exec_wait_ms_ = 0.0;
    double                bink_perf_exec_dbuf_ms_ = 0.0;
    double                bink_perf_exec_ops_ms_  = 0.0;
    double                bink_perf_exec_uma_ms_  = 0.0;
    double                bink_perf_present_ms_   = 0.0;

    // [R12] Lightweight World3D performance accumulators & auto-capture counter.
    uint32_t              world3d_frames_seen_    = 0;
    uint32_t              world3d_perf_samples_   = 0;
    uint32_t              world3d_slow_logs_      = 0;
    double                world3d_perf_exec_ms_   = 0.0;
    double                world3d_perf_det_ms_    = 0.0;
    double                world3d_perf_wait_ms_   = 0.0;
    double                world3d_perf_dbuf_ms_   = 0.0;
    double                world3d_perf_ops_ms_    = 0.0;
    double                world3d_perf_uma_ms_    = 0.0;
    double                world3d_perf_present_ms_ = 0.0;

    // [R3c Bloque 2 & 3] Strict one-shot Mode A gate + dedicated GPU loading backdrop snapshot
    bool                  precompile_gate_enabled_     = true;
    uint32_t              precompile_gate_max_sec_     = 2400;
    uint32_t              precompile_capture_sec_      = 70;
    uint32_t              precompile_capture_seq_      = 0;
    bool                  mode_a_completed_            = false;
    bool                  post_onboarding_prewarm_done_ = false;
    uint32_t              loading_screen_frames_seen_  = 0;
    uint64_t              last_valid_loading_guest_va_ = 0;
    ID3D12Resource*       loading_backdrop_snapshot_   = nullptr;
    uint32_t              loading_snapshot_w_          = 0;
    uint32_t              loading_snapshot_h_          = 0;
    DXGI_FORMAT           loading_snapshot_fmt_        = DXGI_FORMAT_UNKNOWN;
    uint32_t              loading_snapshot_draws_      = 0;
    bool                  loading_snapshot_valid_      = false;
    bool                  loading_backdrop_retired_    = false;
    // [v0.12 Fase 3 Bloque 4] Irreversible backdrop latch: once the backdrop stops being
    // wanted after having been shown at least once, retire it permanently.
    bool                  loading_backdrop_shown_      = false;
    uint32_t              last_bink_w_                 = 0;
    uint32_t              post_bink4k_black_hold_frames_ = 0;

    // [v0.12 Fase 1 Bloque 1] Graceful shutdown outside DllMain + Watchdog heartbeat
    HANDLE                graceful_shutdown_event_     = nullptr;
    std::atomic<bool>     graceful_shutdown_started_{false};
    uint64_t              last_heartbeat_mono_ms_      = 0;
    uint32_t              watchdog_witness_seq_        = 0;
    bool                  device_lost_title_updated_   = false;
};

/// Keep-alive pulse for the engine's 30s render watchdog during DebugLayer frames.
void pulse_game_watchdog_reset() noexcept;

/// Ref-counted RAII pause for the engine's 30s render watchdog (silent when quiet=true).
class ScopedGameWatchdogHold {
public:
    explicit ScopedGameWatchdogHold(bool enable, bool quiet = true) noexcept;
    ~ScopedGameWatchdogHold() noexcept;
    ScopedGameWatchdogHold(const ScopedGameWatchdogHold&) = delete;
    ScopedGameWatchdogHold& operator=(const ScopedGameWatchdogHold&) = delete;
private:
    bool active_ = false;
    bool quiet_  = true;
};

} // namespace mendoza::gpu
