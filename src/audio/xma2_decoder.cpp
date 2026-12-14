// ============================================================================
//  Mendoza | GTA VI — XMA2 Decoder Implementation
// ============================================================================

#include "xma2_decoder.h"

#include <spdlog/spdlog.h>

#include <algorithm>

// FFmpeg headers (C API)
// Note: If FFmpeg is not available, the decoder gracefully degrades
#if __has_include(<libavcodec/avcodec.h>)
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#include <libavutil/channel_layout.h>
}
#define MENDOZA_HAS_FFMPEG 1
#else
#define MENDOZA_HAS_FFMPEG 0
#endif

namespace mendoza::audio {

XMA2Decoder& XMA2Decoder::instance() {
    static XMA2Decoder inst;
    return inst;
}

bool XMA2Decoder::initialize() {
#if MENDOZA_HAS_FFMPEG
    spdlog::info("[XMA2Decoder] FFmpeg avcodec available — XMA2 decoding enabled");
    available_ = true;
    return true;
#else
    spdlog::warn("[XMA2Decoder] FFmpeg not available — XMA2 decoding DISABLED");
    available_ = false;
    return false;
#endif
}

void XMA2Decoder::shutdown() {
    available_ = false;
    spdlog::info("[XMA2Decoder] Shutdown");
}

std::vector<int16_t> XMA2Decoder::decode(std::span<const uint8_t> xma2_data,
                                          uint32_t sample_rate,
                                          uint32_t channels) {
    std::vector<int16_t> pcm;

    if (!available_ || xma2_data.empty()) {
        spdlog::warn("[XMA2Decoder] Cannot decode: {} bytes, available={}",
                     xma2_data.size(), available_);
        return pcm;
    }

#if MENDOZA_HAS_FFMPEG
    // Find XMA2 decoder (if FFmpeg was compiled with it)
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_XMA2);
    if (!codec) {
        // Fallback: try XMA1
        codec = avcodec_find_decoder(AV_CODEC_ID_XMA1);
    }
    if (!codec) {
        spdlog::error("[XMA2Decoder] No XMA codec found in FFmpeg build");
        return pcm;
    }

    AVCodecContext* ctx = avcodec_alloc_context3(codec);
    if (!ctx) return pcm;

    ctx->sample_rate    = static_cast<int>(sample_rate);
    ctx->ch_layout.nb_channels = static_cast<int>(channels);

    if (avcodec_open2(ctx, codec, nullptr) < 0) {
        spdlog::error("[XMA2Decoder] Failed to open XMA codec");
        avcodec_free_context(&ctx);
        return pcm;
    }

    AVPacket* pkt = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();

    pkt->data = const_cast<uint8_t*>(xma2_data.data());
    pkt->size = static_cast<int>(xma2_data.size());

    if (avcodec_send_packet(ctx, pkt) >= 0) {
        while (avcodec_receive_frame(ctx, frame) >= 0) {
            // Convert to interleaved int16
            int nb_samples = frame->nb_samples * channels;
            pcm.reserve(pcm.size() + nb_samples);

            for (int i = 0; i < frame->nb_samples; ++i) {
                for (uint32_t ch = 0; ch < channels; ++ch) {
                    int16_t sample = 0;
                    if (frame->format == AV_SAMPLE_FMT_S16P) {
                        sample = reinterpret_cast<int16_t*>(frame->data[ch])[i];
                    } else if (frame->format == AV_SAMPLE_FMT_FLTP) {
                        float f = reinterpret_cast<float*>(frame->data[ch])[i];
                        f = std::max(-1.0f, std::min(1.0f, f));
                        sample = static_cast<int16_t>(f * 32767.0f);
                    }
                    pcm.push_back(sample);
                }
            }
        }
    }

    av_frame_free(&frame);
    av_packet_free(&pkt);
    avcodec_free_context(&ctx);

    spdlog::info("[XMA2Decoder] Decoded {} samples from {} bytes", pcm.size(), xma2_data.size());
#endif

    return pcm;
}

} // namespace mendoza::audio
