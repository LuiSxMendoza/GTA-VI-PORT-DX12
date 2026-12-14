#pragma once
// ============================================================================
//  Mendoza | GTA VI — XMA2 Decoder (Xbox → PCM via FFmpeg)
// ============================================================================

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace mendoza::audio {

class XMA2Decoder {
public:
    static XMA2Decoder& instance();

    bool initialize();
    void shutdown();

    /// Decode XMA2 compressed audio to PCM.
    /// Returns decoded PCM samples (interleaved, 16-bit signed).
    std::vector<int16_t> decode(std::span<const uint8_t> xma2_data,
                                uint32_t sample_rate = 48000,
                                uint32_t channels = 2);

    [[nodiscard]] bool is_available() const { return available_; }

private:
    XMA2Decoder() = default;
    bool available_ = false;
};

} // namespace mendoza::audio
