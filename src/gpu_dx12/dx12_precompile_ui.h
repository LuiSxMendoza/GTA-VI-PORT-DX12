#pragma once
// ============================================================================
//  Mendoza | GTA VI — Vice City Pipeline Compilation Popup UI (Ronda 3 Bloque 3)
//  Unified Top-Center ImGui card for:
//    - Mode A: Blocking 3D loading gate (30 FPS mini-loop in PresentX)
//    - Mode B: Non-blocking live in-game toast (~1.0 s smooth fade-out)
// ============================================================================

#include "dx12_pipeline.h"

#include <cstdint>

struct ImFont;

namespace mendoza::gpu {

enum class PrecompileUiMode : uint8_t {
    Hidden        = 0,
    BlockingGateA = 1,
    InGameToastB  = 2,
};

struct PrecompileUiRenderState {
    PrecompileUiMode           mode                = PrecompileUiMode::Hidden;
    PrecompileProgressSnapshot snap{};
    uint64_t                   display_done        = 0;
    uint64_t                   display_total       = 0;
    uint64_t                   display_fallbacks   = 0;
    double                     elapsed_sec         = 0.0;
    float                      alpha_scale         = 1.0f;
    bool                       draw_loading_backdrop = false;
    bool                       is_pre_3d_toast     = false;
};

class Dx12PrecompileUI {
public:
    static Dx12PrecompileUI& instance();

    /// Call BEFORE ImGui_ImplDX12_Init() so the DX12 font atlas bakes Segoe UI Bold/Regular.
    void load_fonts();
    void reset_fonts();

    /// R3 Bloque 4: prewarm printable ASCII glyphs for title/body fonts on the very first
    /// ImGui frame (during startup/Bink2 while GPU is idle) so Mode A never triggers a
    /// synchronous ImGui_ImplDX12_UpdateTexture() wait during 3D PSO creation.
    void prewarm_fonts_if_needed();

    /// Mode B state machine (called once per normal PresentX frame after ImGui::NewFrame()).
    /// Strict Gate 1 lock: never draws while Bink2 4K is active.
    /// Allows non-blocking precompile toast during Onboarding/menus once the intro FMV ends.
    void draw_live_toast_if_needed(bool in_3d_world, bool bink_active, bool allow_pre_3d_toast,
                                   const PrecompileProgressSnapshot& snap);

    bool is_toast_active() const noexcept { return toast_active_; }

    /// Direct draw helper used by both Mode A (blocking gate) and Mode B (toast).
    void draw_popup(const PrecompileUiRenderState& state);

    /// Full-screen Vice City loading backdrop with animated neon spinner.
    /// Used during Mode A and during post-Terms asset loading while the guest RT is flat gray (#20202C).
    void draw_loading_backdrop_and_spinner(float alpha_scale, double anim_time_sec, const char* subtitle = nullptr);

private:
    Dx12PrecompileUI() = default;

    ImFont*  title_font_        = nullptr;
    ImFont*  body_font_         = nullptr;
    bool     fonts_prewarmed_   = false;

    // Mode B toast tracking
    bool     toast_active_      = false;
    uint64_t toast_base_done_   = 0;
    uint64_t toast_peak_total_  = 0;
    uint64_t toast_base_fb_     = 0;
    double   toast_start_time_  = 0.0;
    double   toast_zero_time_   = -1.0;
};

} // namespace mendoza::gpu
