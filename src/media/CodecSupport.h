// Montage — which of the newer codecs this build's FFmpeg reads and writes, and why not when it cannot: VVC (H.266),
// written through VVenC (BSD-3-Clause-Clear, FFmpeg's libvvenc wrapper, FFmpeg 7.1 and later) and read by FFmpeg's
// own decoder (FFmpeg 7.1 and later), and xHE-AAC (MPEG-D USAC, audio object type 42), read by FFmpeg's own AAC
// decoder from FFmpeg 7.1. Nothing here needs a library that is not GPL-compatible: an AAC library whose licence is not
// is never used.
#pragma once

#include <cstdint>
#include <string>

struct AVCodecParameters;

namespace montage {

bool vvcEncoderAvailable();   // FFmpeg has libvvenc
bool vvcDecoderAvailable();   // FFmpeg has a VVC decoder
bool usacDecoderAvailable();  // FFmpeg's AAC decoder reads USAC (xHE-AAC): libavcodec 61.19 (FFmpeg 7.1) or later

// The audio object type an AAC AudioSpecificConfig states (2 for AAC LC, 5 SBR, 29 PS, 42 USAC), 0 when it is too
// short to say.
int aacObjectType(const uint8_t* config, int size);

// Why a stream cannot be decoded here, when it is one of the codecs above and this FFmpeg lacks its decoder: a
// sentence naming the codec and the FFmpeg that reads it; empty for anything else.
std::string missingDecoderReason(const AVCodecParameters* par);

// Why VVC cannot be written here (empty when it can).
std::string vvcEncoderReason();

}  // namespace montage
