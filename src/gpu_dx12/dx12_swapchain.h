#pragma once
// ============================================================================
//  Mendoza | GTA VI — DXGI Swapchain & SDL3 Window Manager (M1)
//  Owns the SDL3 window (on the presentation thread), IDXGISwapChain4
//  (triple buffering FLIP_DISCARD + ALLOW_TEARING), RTV heap, per-frame
//  command allocators/fences and backbuffer readback for verify_frame PNGs.
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>

#include <array>
#include <cstdint>
#include <string>

struct SDL_Window;

namespace mendoza::gpu {

struct VerifyCaptureMetrics {
    uint64_t    frame       = 0;
    uint32_t    width       = 0;
    uint32_t    height      = 0;
    uint64_t    nonzero_rgb = 0;
    uint64_t    total_px    = 0;
    double      nonzero_pct = 0.0;
    double      non_bg_pct  = 0.0;
    double      mean_r      = 0.0;
    double      mean_g      = 0.0;
    double      mean_b      = 0.0;
    uint32_t    uniq_qcol   = 0;
    uint64_t    hash        = 0;
    uint32_t    bbox_x0     = 0;
    uint32_t    bbox_y0     = 0;
    uint32_t    bbox_x1     = 0;
    uint32_t    bbox_y1     = 0;
    std::string png_path;
};

class Dx12Swapchain {
public:
    static constexpr uint32_t kBackBufferCount = 3;

    static Dx12Swapchain& instance();

    /// Create SDL3 window (if hwnd == nullptr) and IDXGISwapChain4 on the calling thread.
    bool initialize(HWND hwnd = nullptr, uint32_t width = 1920, uint32_t height = 1080);

    /// Resize swapchain backbuffers after waiting for GPU idle.
    void resize(uint32_t width, uint32_t height);

    /// Wait for the current backbuffer slot's previous GPU work, reset allocator & cmdlist,
    /// and transition the backbuffer from PRESENT -> RENDER_TARGET.
    ID3D12GraphicsCommandList* begin_frame(uint32_t& out_frame_idx,
                                           D3D12_CPU_DESCRIPTOR_HANDLE& out_rtv,
                                           ID3D12Resource*& out_backbuffer);

    /// Transition backbuffer to PRESENT (with optional readback copy), execute cmdlist,
    /// call SwapChain->Present and advance the per-frame fence.
    bool end_frame_and_present(uint32_t frame_idx,
                               uint32_t sync_interval,
                               bool capture_verify_png,
                               uint64_t present_frame_number,
                               const char* source_tag,
                               VerifyCaptureMetrics* out_metrics = nullptr,
                               const char* custom_png_path = nullptr);

    /// Legacy compatibility overload (presents current frame with sync_interval).
    void present(uint32_t sync_interval = 1);

    /// Wait for all in-flight frames on the swapchain fence.
    void wait_all_frames();

    void shutdown();

    [[nodiscard]] bool is_valid() const { return valid_; }
    [[nodiscard]] IDXGISwapChain4* swapchain() const { return swapchain_; }
    [[nodiscard]] SDL_Window* sdl_window() const { return sdl_window_; }
    [[nodiscard]] HWND hwnd() const { return hwnd_; }
    [[nodiscard]] uint32_t width() const { return width_; }
    [[nodiscard]] uint32_t height() const { return height_; }
    [[nodiscard]] DXGI_FORMAT format() const { return format_; }
    [[nodiscard]] uint32_t current_backbuffer_index() const;
    [[nodiscard]] bool quit_requested() const { return quit_requested_; }
    void request_quit() { quit_requested_ = true; }

    /// R3c.1 Bloque 1: Pump Win32 messages if current thread owns hwnd (prevents Window Ghosting / blocked clicks).
    static void pump_hwnd_messages_if_owner(HWND hwnd);
    /// R3c.1 Bloque 1: Wait on an event while pumping Win32 messages if current thread owns hwnd.
    static DWORD wait_event_pumping_hwnd(HANDLE ev, HWND hwnd, DWORD timeout_ms);

private:
    Dx12Swapchain() = default;
    ~Dx12Swapchain() = default;

    bool create_backbuffer_rtvs();
    void release_backbuffers();
    bool ensure_readback_buffer(uint32_t width, uint32_t height);
    bool finalize_readback_and_write_png(uint64_t frame_num,
                                         const char* source_tag,
                                         VerifyCaptureMetrics& out_metrics,
                                         const char* custom_png_path = nullptr);

    SDL_Window*                 sdl_window_   = nullptr;
    bool                        owns_sdl_     = false;
    HWND                        hwnd_         = nullptr;
    IDXGISwapChain4*            swapchain_    = nullptr;
    ID3D12DescriptorHeap*       rtv_heap_     = nullptr;
    UINT                        rtv_stride_   = 0;

    std::array<ID3D12Resource*, kBackBufferCount>         backbuffers_{};
    std::array<ID3D12CommandAllocator*, kBackBufferCount> allocators_{};
    std::array<uint64_t, kBackBufferCount>                frame_fences_{};

    ID3D12GraphicsCommandList*  cmd_list_     = nullptr;
    ID3D12Fence*                fence_        = nullptr;
    HANDLE                      fence_event_  = nullptr;
    uint64_t                    next_fence_   = 1;

    // Optional readback buffer for verify_frame_*.png / FrameDump
    ID3D12Resource*             readback_buf_   = nullptr;
    uint32_t                    readback_w_     = 0;
    uint32_t                    readback_h_     = 0;
    uint32_t                    readback_pitch_ = 0;

    uint32_t                    width_          = 1920;
    uint32_t                    height_         = 1080;
    DXGI_FORMAT                 format_         = DXGI_FORMAT_R8G8B8A8_UNORM;
    bool                        allow_tearing_  = false;
    bool                        valid_          = false;
    bool                        quit_requested_ = false;
};

/// Minimal self-contained RGBA8 -> PNG writer (valid RFC 1950 stored-DEFLATE PNG).
bool write_rgba8_png(const std::string& path,
                     const uint8_t* rgba,
                     uint32_t width,
                     uint32_t height,
                     uint32_t row_pitch_bytes);

} // namespace mendoza::gpu
