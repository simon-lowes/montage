// Montage — VVC and xHE-AAC support in this build's FFmpeg (see CodecSupport.h).
#include "CodecSupport.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
}

namespace montage {

namespace {

std::string ffmpegNamed() { return std::string("this FFmpeg (") + av_version_info() + ")"; }

}  // namespace

bool vvcEncoderAvailable() { return avcodec_find_encoder_by_name("libvvenc") != nullptr; }

bool vvcDecoderAvailable() { return avcodec_find_decoder(AV_CODEC_ID_VVC) != nullptr; }

bool usacDecoderAvailable() {
    // (FFmpeg's AAC decoder took USAC in libavcodec 61.19, FFmpeg 7.1; an older one refuses the stream as it opens)
    return avcodec_version() >= AV_VERSION_INT(61, 19, 100) && avcodec_find_decoder(AV_CODEC_ID_AAC) != nullptr;
}

int aacObjectType(const uint8_t* config, int size) {
    if (!config || size < 1) return 0;
    const int first = config[0] >> 3;
    if (first != 31) return first;
    // (an escaped type: 31, then six more bits, 32 on)
    if (size < 2) return 0;
    return 32 + (((config[0] & 7) << 3) | (config[1] >> 5));
}

std::string missingDecoderReason(const AVCodecParameters* par) {
    if (!par) return {};
    if (par->codec_id == AV_CODEC_ID_VVC && !vvcDecoderAvailable())
        return "VVC (H.266) video needs FFmpeg 7.1 or later, whose own decoder reads it; " + ffmpegNamed() + " has none";
    if (par->codec_id == AV_CODEC_ID_AAC && aacObjectType(par->extradata, par->extradata_size) == 42 && !usacDecoderAvailable())
        return "xHE-AAC (USAC) sound needs FFmpeg 7.1 or later, whose AAC decoder reads it; " + ffmpegNamed() + " cannot";
    return {};
}

std::string vvcEncoderReason() {
    if (vvcEncoderAvailable()) return {};
    return "VVC (H.266) is written through VVenC: it needs FFmpeg 7.1 or later built with it (--enable-libvvenc), which " +
           ffmpegNamed() + " is not";
}

}  // namespace montage
