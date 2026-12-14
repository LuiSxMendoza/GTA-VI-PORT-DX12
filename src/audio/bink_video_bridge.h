#pragma once
// ============================================================================
//  Mendoza | GTA VI — Bink2 Decoded Frame Plane Bridge (audio/bink -> gpu_dx12)
// ============================================================================

#include <cstdint>

namespace mendoza::bink {

struct BinkFramePlaneInfo {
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
    bool     active       = false;
    bool     paused       = false;
};

bool get_active_frame_planes(BinkFramePlaneInfo& out);

/// Lock-free query indicating whether a Bink2 video is actively playing (unpaused).
bool is_bink_video_active() noexcept;

} // namespace mendoza::bink
