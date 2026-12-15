#pragma once
// ============================================================================
//  Mendoza | GTA VI — Bink2 Decoded Frame Plane Bridge (audio/bink -> gpu_dx12)
//  v0.11 (Ronda 1): tabla multi-instancia (hasta 8 handles bnk) con
//  discriminador determinista FMV fullscreen vs TV in-world.
// ============================================================================

#include <cstdint>

namespace mendoza::bink {

struct BinkFramePlaneInfo {
    uint64_t bnk                 = 0;
    uint64_t y_ptr        = 0;
    uint64_t cr_ptr       = 0;
    uint64_t cb_ptr       = 0;
    uint32_t y_w          = 0;
    uint32_t y_h          = 0;
    uint32_t y_pitch      = 0;
    uint32_t c_w          = 0;
    uint32_t c_h          = 0;
    uint32_t c_pitch      = 0;
    uint32_t frame_slot   = 0;
    uint32_t total_frames = 0;
    uint64_t decode_seq   = 0;
    // v0.11 Ronda 1: discriminador FMV vs TV
    uint32_t hdr_flags            = 0; // hdr[8] leido de bnk+0x20 (bit0=1 => TV in-world)
    uint64_t last_decode_tick_ms  = 0;
    uint32_t active_movie_count   = 0;
    uint32_t suppressed_inworld_count = 0;
    uint32_t suppressed_w         = 0;
    uint32_t suppressed_h         = 0;
    bool     active       = false;
    bool     paused       = false;
};

/// Resultado de clasificacion multi-instancia para el overlay de PresentX.
struct BinkCandidates {
    BinkFramePlaneInfo any{};       // principal: mayor area entre activos decodificando
    BinkFramePlaneInfo fmv{};       // FMV fullscreen calificado (si has_fmv)
    bool     has_any        = false;
    bool     has_fmv        = false;
    uint32_t active_movie_count        = 0;
    uint32_t suppressed_inworld_count  = 0;
    uint32_t suppressed_w              = 0;
    uint32_t suppressed_h              = 0;
};

bool get_active_frame_planes(BinkFramePlaneInfo& out);

/// Clasifica handles activos. `in_active_3d_world` = actividad 3D pre-skip del frame
/// en curso (draws/mesh grabados antes de aplicar skip_hidden_gfx_draws).
bool get_bink_candidates(bool in_active_3d_world, BinkCandidates& out);

/// Lock-free query indicating whether a Bink2 video is actively playing (unpaused).
bool is_bink_video_active() noexcept;

} // namespace mendoza::bink
