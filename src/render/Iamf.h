// Montage — immersive sound as IAMF (the Alliance for Open Media's Immersive Audio Model and Formats, v1.1), the format
// YouTube takes immersive and ambisonic uploads in: an MP4 whose audio track is IAMF (beside the sequence's picture, for
// one upload), or the bare IAMF stream.
//
// A surround or immersive sequence (5.1, 7.1, 5.1.2, 5.1.4, 7.1.2, 7.1.4) becomes a channel-based audio element in its
// own loudspeaker layout, its objects rendered into the bed as the mix pans them; an ambisonic sequence (first to third
// order, AmbiX) a scene-based one, each component a substream (sixteen at third order, within IAMF's simple profile).
// A bed can be scalable: lower layouts carried as layers below it (stereo, 3.1.2, 5.1...), each a downmix of the one
// above by IAMF's rules, with the demixing parameters a decoder takes the upper layers back apart by, so a player plays
// the layer its speakers have. One mix presentation plays it, rendered binaurally on headphones (or as stereo), and
// carries the loudness it measures at (BS.1770 integrated loudness, sample peak and true peak) in each layer's layout and
// in stereo, so players level it as delivery loudness does. FLAC by default (lossless; YouTube re-encodes it), 24-bit
// PCM, Opus or AAC-LC. 48 kHz.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/Model.h"
#include "render/Exporter.h"

namespace montage {

struct IamfSettings {
    std::string codec = "flac";  // "flac", "lpcm", "opus" or "aac" (AAC-LC)
    // Opus and AAC: bits a second for each channel (a coupled pair gets twice as many); 0: 64 kb/s for Opus, 96 for AAC.
    int bitrate = 0;
    bool inOut = false;          // only In to Out (both included)
    bool binaural = true;        // on headphones: rendered binaurally (else as stereo)
    std::string title;           // the mix presentation's name
    // A scalable bed: the layouts carried below the sequence's, lowest first ("stereo", "3.1.2", "5.1", "5.1.2", "5.1.4",
    // "7.1", "7.1.2"); each must have no more surround or overhead speakers than the next (iamfLayersValid). Empty: one
    // layer, the sequence's layout.
    std::vector<std::string> layers;
    // How the layers below are downmixed, the demixing mode a decoder is told each frame (IAMF's dmixp_mode: 0, 1 or 2
    // keep the surrounds' weight in a 3.1.2 layer's overhead pair at its least, 4, 5 or 6 at its most; 0 and 4 fold the
    // surrounds in at full level and the back surrounds at -3 dB...: iamfDemixFactors).
    int demixMode = 0;
    // The sequence's picture in the same MP4, coded with these settings (their codec, quality, size...; the path,
    // range and sound are the IAMF export's own). Off: sound alone.
    bool picture = false;
    ExportSettings video;
};

// A demixing mode's factors (IAMF's alpha, beta, gamma and delta) and the way it moves the overhead weight w (-1 or 1);
// false for a mode that is not one (3, 7).
struct IamfDemixFactors {
    double alpha = 1, beta = 1, gamma = 0.707, delta = 0.707;
    int wStep = -1;
};
bool iamfDemixFactors(int mode, IamfDemixFactors& out);
// Whether `layers` (lowest first) can sit below `top` in a scalable bed, and if not why.
bool iamfLayersValid(const std::vector<std::string>& layers, const std::string& top, std::string* why = nullptr);

// One loudness the mix presentation carries: for a layout ("stereo", "7.1.4"...), in LUFS and dBFS / dBTP.
struct IamfLoudness {
    std::string layout;
    double integrated = 0, digitalPeak = 0, truePeak = 0;
};

struct IamfResult {
    std::string path, layout, codec;
    int channels = 0, substreams = 0, coupled = 0;
    int64_t samples = 0;  // per channel, at 48 kHz
    int frames = 0;       // temporal units
    int codecDelay = 0;   // samples the codec puts before the sound (Opus's pre-skip, AAC's priming), trimmed by the file
    std::vector<IamfLoudness> loudness;
    std::vector<std::string> layers;  // the bed's layers, lowest first (one: the layout)
    std::vector<double> outputGainDb;  // each layer's: the gain a decoder puts back on its downmixed channels (0: none)
    std::string videoCodec;            // the picture's encoder ("" without one)
    int64_t videoFrames = 0;
};

// The IAMF loudspeaker layout of a sequence's layout (2 for 5.1 ... 7 for 7.1.4; 1 stereo; 8 the 3.1.2 a scalable bed
// can carry), -1 for an ambisonic or unknown one; and its sound system in mix presentations (BS.2051's A, B, C...: 0, 1,
// 2...; 11 for 3.1.2), -1 when it has none; and the layout's name for a loudspeaker layout.
int iamfLoudspeakerLayout(const std::string& layout);
int iamfSoundSystem(const std::string& layout);
std::string iamfLayoutName(int loudspeakerLayout);
// For each substream, the layout's channels in it (two for a coupled pair), in IAMF's order: the pairs first.
std::vector<std::vector<int>> iamfSubstreams(const std::string& layout);

// Folds a layout's channels to stereo as IAMF's reference renderer (libiamf) plays them: a bed by IAMF's downmix
// matrices, an ambisonic field (to third order) by its decoders.
void iamfDownmixToStereo(const std::string& layout, const float* in, int frames, float* out);

// Writes the sequence's sound to `path`: an MP4 (.mp4, .m4a) or the bare stream (.iamf). Returning false from
// `progress` stops it and removes the file.
bool exportIamf(const Project& p, const Sequence& s, const IamfSettings& settings, const std::string& path,
                IamfResult* result = nullptr, const std::function<bool(double)>& progress = {}, std::string* error = nullptr);

// An IAMF file's descriptors as read back (an MP4's iacb box, or the bare stream's first OBUs), its frames counted and
// their parameter blocks read, and in an MP4 the picture beside it.
struct IamfInfo {
    int primaryProfile = -1, additionalProfile = -1;
    std::string codec;  // the codec config's four characters ("fLaC", "ipcm", "Opus", "mp4a")
    int samplesPerFrame = 0, sampleRate = 0, bitDepth = 0;
    bool sceneBased = false;
    int loudspeakerLayout = -1;  // a channel-based element's
    int ambisonicChannels = 0;   // a scene-based element's
    int substreams = 0, coupled = 0;
    int headphonesMode = -1;  // 0 stereo, 1 binaural
    std::string title;
    std::vector<int> loudnessSoundSystems;  // per loudness: its sound system (-2 binaural)
    std::vector<IamfLoudness> loudness;     // the same order (layout names Montage's where known)
    int frames = 0;                         // temporal units (an MP4's samples)
    int64_t trimmedAtEnd = 0;
    int64_t trimmedAtStart = 0;  // over the first frames
    int rollDistance = 0;        // the codec config's audio_roll_distance
    int preSkip = 0;             // Opus's
    int aacObjectType = 0, aacChannelConfiguration = -1;
    // A channel-based element's layers, lowest first.
    struct Layer {
        int loudspeakerLayout = -1;
        int substreams = 0, coupled = 0;
        int outputGainFlags = 0;  // which of its channels (L, R, Ls, Rs, Ltf, Rtf from the top bit of six) take the gain
        double outputGainDb = 0;
        bool reconGain = false;
    };
    std::vector<Layer> layers;
    // Its demixing parameter: the definition (id, rate, a block's duration) with its defaults, and each temporal unit's
    // mode from its parameter block (in order).
    int demixParameterId = -1, demixRate = 0, demixDuration = 0, defaultDemixMode = -1, defaultW = -1;
    std::vector<int> demixModes;
    // An MP4's tracks: the IAMF track's edit (media time, the samples skipped) and the picture, if there is one (its
    // sample entry's code, size, frames, timescale and length, and its edit's start in seconds).
    int64_t editMediaTime = 0;
    double audioSeconds = 0;  // the IAMF track's length as its edit list (or its media) says
    std::string videoCodec;
    int videoWidth = 0, videoHeight = 0;
    int64_t videoFrames = 0;
    double videoSeconds = 0;
};
bool readIamfInfo(const std::string& path, IamfInfo& out, std::string* error = nullptr);

// Decodes an IAMF file (an MP4's IAMF track, or the bare stream) as its descriptors say: each substream through its
// codec (FLAC, PCM, Opus, AAC), the layers below demixed into the one asked for ("" the highest; a layer's layout name,
// "3.1.2" included) with each layer's output gain put back, and the codec's delay and the padding trimmed. A
// channel-based element's channels come in Montage's order for the layout (3.1.2: L R C LFE Ltf Rtf), a scene-based
// one's components in ACN order.
struct IamfDecoded {
    std::string layout;
    int channels = 0;
    int sampleRate = 48000;
    std::vector<float> samples;  // interleaved
};
bool decodeIamf(const std::string& path, IamfDecoded& out, const std::string& layer = {}, std::string* error = nullptr);

}  // namespace montage
