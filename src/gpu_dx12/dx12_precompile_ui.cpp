// ============================================================================
//  Mendoza | GTA VI — Vice City Pipeline Compilation Popup UI (Ronda 3 Bloque 3)
// ============================================================================

#include "dx12_precompile_ui.h"

#include "dx12_context.h"

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <filesystem>

namespace mendoza::gpu {

namespace {

const char* stage_short_name(uint8_t stage_kind) noexcept {
    switch (stage_kind) {
        case 1u: return "VS";
        case 2u: return "PS";
        case 3u: return "CS";
        case 4u: return "MS";
        case 5u: return "PSO";
        default: return "DXIL";
    }
}

ImU32 scale_alpha(ImU32 col, float a_scale) noexcept {
    const uint32_t a = (col >> 24) & 0xFFu;
    const uint32_t na = static_cast<uint32_t>(std::clamp(static_cast<float>(a) * a_scale, 0.0f, 255.0f));
    return (col & 0x00FFFFFFu) | (na << 24);
}

ImU32 lerp_color(ImU32 c0, ImU32 c1, float t, float a_scale) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    const float r0 = static_cast<float>((c0 >> 0) & 0xFFu);
    const float g0 = static_cast<float>((c0 >> 8) & 0xFFu);
    const float b0 = static_cast<float>((c0 >> 16) & 0xFFu);
    const float a0 = static_cast<float>((c0 >> 24) & 0xFFu);
    const float r1 = static_cast<float>((c1 >> 0) & 0xFFu);
    const float g1 = static_cast<float>((c1 >> 8) & 0xFFu);
    const float b1 = static_cast<float>((c1 >> 16) & 0xFFu);
    const float a1 = static_cast<float>((c1 >> 24) & 0xFFu);
    const uint32_t r = static_cast<uint32_t>(r0 + (r1 - r0) * t);
    const uint32_t g = static_cast<uint32_t>(g0 + (g1 - g0) * t);
    const uint32_t b = static_cast<uint32_t>(b0 + (b1 - b0) * t);
    const uint32_t a = static_cast<uint32_t>(std::clamp((a0 + (a1 - a0) * t) * a_scale, 0.0f, 255.0f));
    return IM_COL32(r, g, b, a);
}

// Draw miniature Art Deco chamfered octagonal shield + geometric "M" (with cyan "I" right pillar)
// harmonized with assets/mendoza.ico. Pure ImDrawList vector primitives, zero font atlas impact.
void draw_mendoza_emblem(ImDrawList* dl, ImVec2 center, float r, float a_scale) noexcept {
    if (!dl || r <= 2.0f || a_scale <= 0.01f) return;

    const auto pt = [&](float nx, float ny) -> ImVec2 {
        return ImVec2(center.x + nx * r, center.y + ny * r);
    };

    // Chamfered Art Deco octagon background (#0B0617)
    const float c = 0.62f;
    ImVec2 oct[8] = {
        pt(-c, -1.0f), pt( c, -1.0f),
        pt( 1.0f, -c), pt( 1.0f,  c),
        pt( c,  1.0f), pt(-c,  1.0f),
        pt(-1.0f,  c), pt(-1.0f, -c)
    };
    dl->AddConvexPolyFilled(oct, 8, scale_alpha(IM_COL32(0x0B, 0x06, 0x17, 245), a_scale));

    // Dual neon border: magenta left/top-left -> cyan right/bottom-right
    const ImU32 c_pink = scale_alpha(IM_COL32(0xFF, 0x2E, 0x97, 255), a_scale);
    const ImU32 c_gold = scale_alpha(IM_COL32(0xFF, 0xB8, 0x4D, 255), a_scale);
    const ImU32 c_cyan = scale_alpha(IM_COL32(0x00, 0xF0, 0xFF, 255), a_scale);
    const float border_w = (std::max)(1.2f, r * 0.095f);
    for (int i = 0; i < 8; ++i) {
        const ImVec2 p0 = oct[i];
        const ImVec2 p1 = oct[(i + 1) & 7];
        const float mx = ((p0.x + p1.x) * 0.5f - center.x) / r;
        const float my = ((p0.y + p1.y) * 0.5f - center.y) / r;
        const float t = std::clamp(0.5f + 0.45f * mx + 0.20f * my, 0.0f, 1.0f);
        dl->AddLine(p0, p1, lerp_color(IM_COL32(0xFF, 0x2E, 0x97, 255),
                                       IM_COL32(0x00, 0xF0, 0xFF, 255), t, a_scale), border_w);
    }

    // Geometric "M" monogram: Left pillar + Central "V" (sunset magenta->gold) + Right pillar "I" (neon cyan)
    // Left pillar
    dl->AddQuadFilled(pt(-0.56f, -0.48f), pt(-0.36f, -0.48f),
                      pt(-0.36f,  0.48f), pt(-0.56f,  0.48f), c_pink);
    // Subtle lower gold warm accent on left pillar
    dl->AddQuadFilled(pt(-0.56f,  0.04f), pt(-0.36f,  0.04f),
                      pt(-0.36f,  0.48f), pt(-0.56f,  0.48f),
                      scale_alpha(IM_COL32(0xFF, 0xB8, 0x4D, 165), a_scale));
    // Central "V" left arm & right arm
    dl->AddQuadFilled(pt(-0.52f, -0.48f), pt(-0.33f, -0.48f),
                      pt( 0.06f,  0.28f), pt(-0.08f,  0.28f), c_gold);
    dl->AddQuadFilled(pt( 0.33f, -0.48f), pt( 0.48f, -0.48f),
                      pt( 0.08f,  0.28f), pt(-0.06f,  0.28f), c_pink);
    // Central V apex bright accent
    ImVec2 v_tip[3] = { pt(-0.10f, 0.16f), pt(0.10f, 0.16f), pt(0.0f, 0.34f) };
    dl->AddConvexPolyFilled(v_tip, 3, c_gold);
    // Right pillar "I" in electric Vice cyan (#00F0FF) with bright specular core
    dl->AddQuadFilled(pt(0.36f, -0.48f), pt(0.56f, -0.48f),
                      pt(0.56f,  0.48f), pt(0.36f,  0.48f), c_cyan);
    if (r >= 16.0f) {
        dl->AddLine(pt(0.46f, -0.38f), pt(0.46f, 0.38f),
                    scale_alpha(IM_COL32(255, 255, 255, 190), a_scale), (std::max)(1.0f, r * 0.06f));
    }
}

} // namespace

Dx12PrecompileUI& Dx12PrecompileUI::instance() {
    static Dx12PrecompileUI inst;
    return inst;
}

void Dx12PrecompileUI::load_fonts() {
    ImGuiIO& io = ImGui::GetIO();
    // Keep default font at index 0 so the existing F1 HUD keeps its exact layout.
    io.Fonts->AddFontDefault();

    ImFontConfig cfg{};
    cfg.OversampleH = 2;
    cfg.OversampleV = 2;
    cfg.PixelSnapH  = true;

    std::error_code ec;
    constexpr const char* kTitlePath = "C:\\Windows\\Fonts\\segoeuib.ttf";
    constexpr const char* kBodyPath  = "C:\\Windows\\Fonts\\segoeui.ttf";

    title_font_ = nullptr;
    body_font_  = nullptr;
    if (std::filesystem::exists(kTitlePath, ec) && !ec) {
        title_font_ = io.Fonts->AddFontFromFileTTF(kTitlePath, 14.5f, &cfg);
    }
    if (std::filesystem::exists(kBodyPath, ec) && !ec) {
        body_font_ = io.Fonts->AddFontFromFileTTF(kBodyPath, 12.0f, &cfg);
    }
    if (!title_font_) title_font_ = body_font_;
    if (!body_font_)  body_font_  = title_font_;

    spdlog::info("[Dx12PrecompileUI] Fonts loaded (title={} body={})",
                 title_font_ ? "segoeuib_14.5px" : "default",
                 body_font_ ? "segoeui_12px" : "default");
}

void Dx12PrecompileUI::reset_fonts() {
    title_font_       = nullptr;
    body_font_        = nullptr;
    fonts_prewarmed_  = false;
    toast_active_     = false;
    toast_base_done_  = 0;
    toast_peak_total_ = 0;
    toast_base_fb_    = 0;
    toast_start_time_ = 0.0;
    toast_zero_time_  = -1.0;
}

void Dx12PrecompileUI::prewarm_fonts_if_needed() {
    if (fonts_prewarmed_) return;
    fonts_prewarmed_ = true;

    // ImGui 1.93 skips rasterization in ImDrawList::AddText when alpha == 0, and can GC
    // unused baked sizes after thousands of frames. Explicitly bake ASCII + Spanish glyphs
    // via GetFontBaked()/FindGlyph() on frame 1 and lock baked sizes so Mode A NEVER triggers
    // a synchronous ImGui_ImplDX12_UpdateTexture() fence wait while 3D workloads are in flight.
    auto bake_glyphs = [](ImFont* font, float explicit_size) -> int {
        if (!font) return 0;
        const float sz = (explicit_size > 0.0f) ? explicit_size
                       : ((font->LegacySize > 0.0f) ? font->LegacySize : 12.0f);
        ImFontBaked* baked = font->GetFontBaked(sz);
        if (!baked) return 0;
        int count = 0;
        for (ImWchar c = 0x20; c <= 0x7E; ++c) {
            baked->FindGlyph(c);
            ++count;
        }
        static constexpr ImWchar kExtraGlyphs[] = {
            0x00A1, 0x00BF, 0x00B0, // ¡ ¿ °
            0x00C1, 0x00C9, 0x00CD, 0x00D1, 0x00D3, 0x00DA, // Á É Í Ñ Ó Ú
            0x00E1, 0x00E9, 0x00ED, 0x00F1, 0x00F3, 0x00FA, // á é í ñ ó ú
            0x2014, 0x2022 // — •
        };
        for (ImWchar c : kExtraGlyphs) {
            baked->FindGlyph(c);
            ++count;
        }
        return count;
    };

    const int n_title = bake_glyphs(title_font_, 14.5f) + bake_glyphs(title_font_, 38.0f);
    const int n_body  = bake_glyphs(body_font_, 12.0f);
    int n_def = 0;
    if (ImFont* def_font = ImGui::GetFont()) {
        n_def = bake_glyphs(def_font, 13.0f);
    }

    if (title_font_) title_font_->Flags |= ImFontFlags_LockBakedSizes;
    if (body_font_)  body_font_->Flags  |= ImFontFlags_LockBakedSizes;

    spdlog::info("[Dx12PrecompileUI] Pre-baked Vice City atlas glyphs (title={} body={} default={}, LockBakedSizes=ON)",
                 n_title, n_body, n_def);
}

void Dx12PrecompileUI::draw_live_toast_if_needed(bool in_3d_world, bool bink_active, bool allow_pre_3d_toast,
                                                 const PrecompileProgressSnapshot& snap) {
    // Strict Gate 1 lock: never display while Bink2 4K is playing or after GPU DEVICE_REMOVED.
    // Once the intro FMV ends, allow non-blocking precompile toast over Onboarding/menus.
    if (bink_active || (!in_3d_world && !allow_pre_3d_toast) ||
        Dx12ContextManager::instance().device_lost_count() > 0u) {
        toast_active_    = false;
        toast_zero_time_ = -1.0;
        return;
    }

    const double now = ImGui::GetTime();
    if (snap.pending_total > 0u) {
        if (!toast_active_) {
            toast_active_     = true;
            toast_base_done_  = snap.completed_jobs;
            toast_peak_total_ = snap.pending_total;
            toast_base_fb_    = snap.fallback_uses;
            toast_start_time_ = now;
            toast_zero_time_  = -1.0;
        } else {
            const uint64_t delta_done = (snap.completed_jobs >= toast_base_done_)
                ? (snap.completed_jobs - toast_base_done_) : 0u;
            const uint64_t needed = delta_done + snap.pending_total;
            if (needed > toast_peak_total_) toast_peak_total_ = needed;
            toast_zero_time_ = -1.0;
        }
    } else if (toast_active_) {
        if (toast_zero_time_ < 0.0) {
            toast_zero_time_ = now;
        }
        // Smoothly hide ~1.0 s after pending_total returns to 0.
        if ((now - toast_zero_time_) >= 1.0) {
            toast_active_    = false;
            toast_zero_time_ = -1.0;
            return;
        }
    } else {
        return;
    }

    float alpha = 1.0f;
    if (toast_zero_time_ >= 0.0) {
        const double since_zero = now - toast_zero_time_;
        if (since_zero > 0.65) {
            alpha = static_cast<float>(std::clamp(1.0 - (since_zero - 0.65) / 0.35, 0.0, 1.0));
        }
    }

    const uint64_t total = (std::max<uint64_t>)(toast_peak_total_, 1u);
    const uint64_t done  = (snap.pending_total >= total) ? 0u : (total - snap.pending_total);
    const uint64_t fb    = (snap.fallback_uses >= toast_base_fb_)
        ? (snap.fallback_uses - toast_base_fb_) : 0u;

    PrecompileUiRenderState st{};
    st.mode              = PrecompileUiMode::InGameToastB;
    st.snap              = snap;
    st.display_done      = done;
    st.display_total     = total;
    st.display_fallbacks = fb;
    st.elapsed_sec       = (now >= toast_start_time_) ? (now - toast_start_time_) : 0.0;
    st.alpha_scale       = alpha;
    st.is_pre_3d_toast   = !in_3d_world;
    draw_popup(st);
}

void Dx12PrecompileUI::draw_loading_backdrop_and_spinner(float alpha_scale, double anim_time_sec, const char* subtitle) {
    const float a_bg = std::clamp(alpha_scale, 0.0f, 1.0f);
    if (a_bg <= 0.01f) return;

    const ImGuiIO& io = ImGui::GetIO();
    const float vp_w = io.DisplaySize.x > 1.0f ? io.DisplaySize.x : 1920.0f;
    const float vp_h = io.DisplaySize.y > 1.0f ? io.DisplaySize.y : 1080.0f;

    ImDrawList* bg = ImGui::GetBackgroundDrawList();
    const ImU32 c_top = scale_alpha(IM_COL32(0x0B, 0x06, 0x18, 255), a_bg);
    const ImU32 c_mid = scale_alpha(IM_COL32(0x19, 0x0A, 0x2C, 255), a_bg);
    const ImU32 c_bot = scale_alpha(IM_COL32(0x2B, 0x10, 0x3D, 255), a_bg);
    const float mid_y = vp_h * 0.58f;
    bg->AddRectFilledMultiColor(ImVec2(0.0f, 0.0f), ImVec2(vp_w, mid_y), c_top, c_top, c_mid, c_mid);
    bg->AddRectFilledMultiColor(ImVec2(0.0f, mid_y), ImVec2(vp_w, vp_h), c_mid, c_mid, c_bot, c_bot);

    // Subtle Vice City neon horizon glow + horizontal accent line
    const float hy = vp_h * 0.62f;
    const ImU32 c_pink = scale_alpha(IM_COL32(0xFF, 0x2E, 0x97, 210), a_bg);
    const ImU32 c_cyan = scale_alpha(IM_COL32(0x00, 0xF0, 0xFF, 210), a_bg);
    const ImU32 c_glow = scale_alpha(IM_COL32(0xFF, 0x2E, 0x97, 36), a_bg);
    const ImU32 c_zero = IM_COL32(0xFF, 0x2E, 0x97, 0);
    bg->AddRectFilledMultiColor(ImVec2(0.0f, hy - 90.0f), ImVec2(vp_w, hy), c_zero, c_zero, c_glow, c_glow);
    bg->AddRectFilledMultiColor(ImVec2(0.0f, hy), ImVec2(vp_w, hy + 90.0f), c_glow, c_glow, c_zero, c_zero);
    bg->AddRectFilledMultiColor(ImVec2(vp_w * 0.14f, hy - 1.5f), ImVec2(vp_w * 0.86f, hy + 1.5f),
                                c_pink, c_cyan, c_cyan, c_pink);

    // Centered title & loading subtitle
    const char* kMainTitle = "MENDOZA  |  GTA VI";
    const char* kSubTitle  = (subtitle && subtitle[0] != '\0')
        ? subtitle
        : "CARGANDO MUNDO 3D  -  PRECOMPILANDO PIPELINES DIRECTX 12";
    ImFont* f_title = title_font_ ? title_font_ : ImGui::GetFont();
    ImFont* f_body  = body_font_ ? body_font_ : ImGui::GetFont();
    if (f_title) {
        const float t_sz = title_font_ ? 38.0f : 13.0f;
        const ImVec2 t_dim = f_title->CalcTextSizeA(t_sz, FLT_MAX, 0.0f, kMainTitle);
        const ImVec2 t_pos((vp_w - t_dim.x) * 0.5f, hy - t_dim.y - 38.0f);
        // Harmonized Art Deco Mendoza M x GTA VI crest centered above the title
        draw_mendoza_emblem(bg, ImVec2(vp_w * 0.5f, t_pos.y - 44.0f), 28.0f, a_bg);
        bg->AddText(f_title, t_sz, ImVec2(t_pos.x + 2.0f, t_pos.y + 2.0f),
                    scale_alpha(IM_COL32(0xFF, 0x2E, 0x97, 160), a_bg), kMainTitle);
        bg->AddText(f_title, t_sz, t_pos, scale_alpha(IM_COL32(255, 255, 255, 245), a_bg), kMainTitle);
    }
    if (f_body) {
        const float s_sz = body_font_ ? 12.0f : 13.0f;
        const ImVec2 s_dim = f_body->CalcTextSizeA(s_sz, FLT_MAX, 0.0f, kSubTitle);
        const ImVec2 s_pos((vp_w - s_dim.x) * 0.5f, hy + 22.0f);
        bg->AddText(f_body, s_sz, s_pos, scale_alpha(IM_COL32(0xC8, 0xF5, 0xFF, 235), a_bg), kSubTitle);
    }

    // Animated loading spinner rendered over the Vice City backdrop so active loading is always unmistakable.
    {
        const ImVec2 sp_c(vp_w * 0.5f, hy + 86.0f);
        const float sp_r = 22.0f;
        const double t_spin = (anim_time_sec > 0.0) ? anim_time_sec : ImGui::GetTime();
        const float base_ang = static_cast<float>(t_spin * 4.4);
        constexpr float kTwoPi = 6.28318530718f;
        constexpr float kArcSpan = 4.35f; // ~250 deg
        constexpr int kArcSegs = 28;

        bg->AddCircle(sp_c, sp_r, scale_alpha(IM_COL32(0xFF, 0xFF, 0xFF, 45), a_bg), 48, 3.5f);
        for (int i = 0; i < kArcSegs; ++i) {
            const float f0 = static_cast<float>(i) / static_cast<float>(kArcSegs);
            const float f1 = static_cast<float>(i + 1) / static_cast<float>(kArcSegs);
            const float a0 = std::fmod(base_ang + f0 * kArcSpan, kTwoPi);
            const float a1 = std::fmod(base_ang + f1 * kArcSpan, kTwoPi);
            const ImVec2 p0(sp_c.x + std::cos(a0) * sp_r, sp_c.y + std::sin(a0) * sp_r);
            const ImVec2 p1(sp_c.x + std::cos(a1) * sp_r, sp_c.y + std::sin(a1) * sp_r);
            const float tail_alpha = (0.20f + 0.80f * f1) * a_bg;
            const ImU32 seg_col = lerp_color(IM_COL32(0xFF, 0x2E, 0x97, 255),
                                             IM_COL32(0x00, 0xF0, 0xFF, 255), f1, tail_alpha);
            bg->AddLine(p0, p1, seg_col, 4.0f);
        }
        const float head_ang = std::fmod(base_ang + kArcSpan, kTwoPi);
        const ImVec2 head_p(sp_c.x + std::cos(head_ang) * sp_r, sp_c.y + std::sin(head_ang) * sp_r);
        bg->AddCircleFilled(head_p, 5.5f, scale_alpha(IM_COL32(0x00, 0xF0, 0xFF, 95), a_bg), 16);
        bg->AddCircleFilled(head_p, 2.8f, scale_alpha(IM_COL32(255, 255, 255, 245), a_bg), 16);
    }
}

void Dx12PrecompileUI::draw_popup(const PrecompileUiRenderState& state) {
    if (state.mode == PrecompileUiMode::Hidden || state.alpha_scale <= 0.01f) return;

    const ImGuiIO& io = ImGui::GetIO();
    const float vp_w = io.DisplaySize.x > 1.0f ? io.DisplaySize.x : 1920.0f;
    const float a_bg = std::clamp(state.alpha_scale, 0.0f, 1.0f);

    // Full-screen Vice City loading screen backdrop during Mode A when no guest loading RT is blitted.
    if (state.mode == PrecompileUiMode::BlockingGateA && state.draw_loading_backdrop) {
        draw_loading_backdrop_and_spinner(a_bg, state.elapsed_sec,
                                          "CARGANDO MUNDO 3D  -  PRECOMPILANDO PIPELINES DIRECTX 12");
    }

    ImGui::SetNextWindowPos(ImVec2(vp_w * 0.5f, 18.0f), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 10.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f, 5.0f));

    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_NoInputs |
        ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoBackground;

    if (ImGui::Begin("##MendozaViceCityPrecompile", nullptr, flags)) {
        const ImVec2 win_pos  = ImGui::GetWindowPos();
        const ImVec2 win_size = ImGui::GetWindowSize();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float a  = std::clamp(state.alpha_scale, 0.0f, 1.0f);

        // Palette Vice City
        constexpr ImU32 kCardBg    = IM_COL32(0x12, 0x08, 0x1E, 230); // #12081E alpha ~0.90
        constexpr ImU32 kPink      = IM_COL32(0xFF, 0x2E, 0x97, 255); // #FF2E97
        constexpr ImU32 kCoral     = IM_COL32(0xFF, 0x7B, 0x54, 255); // #FF7B54
        constexpr ImU32 kCyan      = IM_COL32(0x00, 0xF0, 0xFF, 255); // #00F0FF
        constexpr ImU32 kTrackBg   = IM_COL32(0x22, 0x13, 0x36, 235);
        constexpr ImU32 kTrackEdge = IM_COL32(0x66, 0x38, 0x8F, 180);

        const ImVec2 p_min = win_pos;
        const ImVec2 p_max = ImVec2(win_pos.x + win_size.x, win_pos.y + win_size.y);

        // Soft outer neon glow + translucent dark card
        dl->AddRectFilled(ImVec2(p_min.x - 1.5f, p_min.y - 1.5f),
                          ImVec2(p_max.x + 1.5f, p_max.y + 1.5f),
                          scale_alpha(IM_COL32(0xFF, 0x2E, 0x97, 45), a), 9.5f);
        dl->AddRectFilled(p_min, p_max, scale_alpha(kCardBg, a), 8.0f);

        // Gradient border (#FF2E97 -> #00F0FF) drawn in crisp horizontal segments along top/bottom
        // plus solid pink left edge & cyan right edge.
        const float border_t = 1.5f;
        const int segs = 24;
        const float inset = 4.5f;
        const float seg_w = (std::max)(1.0f, (win_size.x - inset * 2.0f) / static_cast<float>(segs));
        for (int i = 0; i < segs; ++i) {
            const float t0 = static_cast<float>(i) / static_cast<float>(segs);
            const float t1 = static_cast<float>(i + 1) / static_cast<float>(segs);
            const float x0 = p_min.x + inset + seg_w * static_cast<float>(i);
            const float x1 = p_min.x + inset + seg_w * static_cast<float>(i + 1);
            const ImU32 c0 = lerp_color(kPink, kCyan, t0, a);
            const ImU32 c1 = lerp_color(kPink, kCyan, t1, a);
            dl->AddRectFilledMultiColor(ImVec2(x0, p_min.y), ImVec2(x1, p_min.y + border_t), c0, c1, c1, c0);
            dl->AddRectFilledMultiColor(ImVec2(x0, p_max.y - border_t), ImVec2(x1, p_max.y), c0, c1, c1, c0);
        }
        dl->AddRectFilled(ImVec2(p_min.x, p_min.y + inset),
                          ImVec2(p_min.x + border_t, p_max.y - inset),
                          scale_alpha(kPink, a));
        dl->AddRectFilled(ImVec2(p_max.x - border_t, p_min.y + inset),
                          ImVec2(p_max.x, p_max.y - inset),
                          scale_alpha(kCyan, a));
        dl->AddRect(p_min, p_max, scale_alpha(IM_COL32(0xFF, 0x2E, 0x97, 90), a), 8.0f, 0, 1.0f);

        const uint64_t total = (std::max<uint64_t>)(state.display_total, 1u);
        const uint64_t done  = (std::min<uint64_t>)(state.display_done, total);
        const double pct     = (state.snap.pending_total == 0u)
            ? 100.0
            : (100.0 * static_cast<double>(done) / static_cast<double>(total));
        const float frac     = static_cast<float>(std::clamp(pct / 100.0, 0.0, 1.0));

        // Title row (miniature harmonized Mendoza M x GTA VI badge preserving -27% compact size)
        if (title_font_) ImGui::PushFont(title_font_);
        {
            const ImVec2 badge_p = ImGui::GetCursorScreenPos();
            constexpr float kBadgeSz = 14.0f;
            ImGui::Dummy(ImVec2(kBadgeSz, kBadgeSz));
            draw_mendoza_emblem(dl, ImVec2(badge_p.x + kBadgeSz * 0.5f, badge_p.y + kBadgeSz * 0.5f + 0.5f),
                                kBadgeSz * 0.5f, a);
        }
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, a), "MENDOZA GTA VI - COMPILANDO PIPELINES");
        ImGui::SameLine(0.0f, 10.0f);
        if (state.mode == PrecompileUiMode::BlockingGateA) {
            ImGui::TextColored(ImVec4(0.0f, 0.94f, 1.0f, a), "[CARGA 3D]");
        } else if (state.is_pre_3d_toast) {
            ImGui::TextColored(ImVec4(0.0f, 0.94f, 1.0f, a), "[PRE-CARGA]");
        } else {
            ImGui::TextColored(ImVec4(0.0f, 0.94f, 1.0f, a), "[EN VIVO]");
        }
        if (title_font_) ImGui::PopFont();

        // Progress bar (390 x 10 px, ~-27% compact scale) with multi-color gradient + animated shimmer
        const float bar_w = 390.0f;
        const float bar_h = 10.0f;
        const ImVec2 bar_min = ImGui::GetCursorScreenPos();
        const ImVec2 bar_max = ImVec2(bar_min.x + bar_w, bar_min.y + bar_h);
        ImGui::Dummy(ImVec2(bar_w, bar_h));

        dl->AddRectFilled(bar_min, bar_max, scale_alpha(kTrackBg, a), 4.0f);
        const float fill_w = bar_w * frac;
        if (fill_w > 2.0f) {
            const float mid_x = bar_min.x + bar_w * 0.5f;
            const float end_x = bar_min.x + fill_w;
            if (end_x <= mid_x) {
                const float t = fill_w / (bar_w * 0.5f);
                const ImU32 c_end = lerp_color(kPink, kCoral, t, a);
                dl->AddRectFilledMultiColor(bar_min, ImVec2(end_x, bar_max.y),
                                            scale_alpha(kPink, a), c_end, c_end, scale_alpha(kPink, a));
            } else {
                const float t = (end_x - mid_x) / (bar_w * 0.5f);
                const ImU32 c_end = lerp_color(kCoral, kCyan, t, a);
                dl->AddRectFilledMultiColor(bar_min, ImVec2(mid_x, bar_max.y),
                                            scale_alpha(kPink, a), scale_alpha(kCoral, a),
                                            scale_alpha(kCoral, a), scale_alpha(kPink, a));
                dl->AddRectFilledMultiColor(ImVec2(mid_x, bar_min.y), ImVec2(end_x, bar_max.y),
                                            scale_alpha(kCoral, a), c_end, c_end, scale_alpha(kCoral, a));
            }

            // Smooth horizontal shimmer across the filled portion
            const double t_now = ImGui::GetTime();
            const float phase = static_cast<float>(std::fmod(t_now * 0.65, 1.35)) - 0.20f;
            const float shim_w = 52.0f;
            const float sx0 = (std::max)(bar_min.x, bar_min.x + phase * fill_w - shim_w * 0.5f);
            const float sx1 = (std::min)(end_x, bar_min.x + phase * fill_w + shim_w * 0.5f);
            if (sx1 > sx0 + 2.0f) {
                const float smid = 0.5f * (sx0 + sx1);
                const ImU32 c_clear = IM_COL32(255, 255, 255, 0);
                const ImU32 c_hi    = scale_alpha(IM_COL32(255, 255, 255, 115), a);
                dl->AddRectFilledMultiColor(ImVec2(sx0, bar_min.y), ImVec2(smid, bar_max.y),
                                            c_clear, c_hi, c_hi, c_clear);
                dl->AddRectFilledMultiColor(ImVec2(smid, bar_min.y), ImVec2(sx1, bar_max.y),
                                            c_hi, c_clear, c_clear, c_hi);
            }
        }
        dl->AddRect(bar_min, bar_max, scale_alpha(kTrackEdge, a), 4.0f, 0, 1.0f);

        // Crisp white status text (#FFFFFF)
        if (body_font_) ImGui::PushFont(body_font_);
        char stage_buf[64]{};
        if (state.snap.active_hash != 0u) {
            std::snprintf(stage_buf, sizeof(stage_buf), "%s 0x%016llX",
                          stage_short_name(state.snap.active_stage),
                          static_cast<unsigned long long>(state.snap.active_hash));
        } else {
            std::snprintf(stage_buf, sizeof(stage_buf), "Sincronizando");
        }

        char line1[256]{};
        std::snprintf(line1, sizeof(line1),
                      "%llu / %llu pipelines (%.1f%%)  |  %s  |  %llu fallbacks",
                      static_cast<unsigned long long>(done),
                      static_cast<unsigned long long>(total),
                      pct,
                      stage_buf,
                      static_cast<unsigned long long>(state.display_fallbacks));
        ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, a), "%s", line1);

        const uint32_t el_sec = static_cast<uint32_t>(std::max(0.0, state.elapsed_sec));
        char line2[256]{};
        std::snprintf(line2, sizeof(line2),
                      "Pend: %llu (DXIL frio: %llu, Cache: %llu, PSO: %llu)  |  ISA: %llu  |  %02u:%02u",
                      static_cast<unsigned long long>(state.snap.pending_total),
                      static_cast<unsigned long long>(state.snap.pending_dxil_jobs),
                      static_cast<unsigned long long>(state.snap.pending_cache_jobs),
                      static_cast<unsigned long long>(state.snap.pending_variant_jobs),
                      static_cast<unsigned long long>(state.snap.isa_persisted_blobs),
                      el_sec / 60u, el_sec % 60u);
        ImGui::TextColored(ImVec4(0.86f, 0.84f, 0.94f, a), "%s", line2);
        if (body_font_) ImGui::PopFont();
    }
    ImGui::End();
    ImGui::PopStyleVar(4);
}

} // namespace mendoza::gpu
