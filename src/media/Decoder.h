// Montage — FFmpeg-based media probing and decoding.
#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "CameraRaw.h"
#include "Image.h"
#include "core/Interpretation.h"
#include "core/Model.h"

struct AVFormatContext;
struct AVCodecContext;
struct AVFrame;
struct AVPacket;
struct AVBufferRef;
struct AVStream;
struct SwsContext;

namespace montage {

// What a file's header alone says of its rate and length, as the media plays (at the rate it is set to): what a project
// saved before Montage looked at the frames' own times holds of it. Invalid, 0 where it does not say.
struct HeaderFacts {
    Rational fps{0, 1};
    double duration = 0;
};
// Fills `out` (kind, duration, dimensions, codecs...) from the file at `path`, and `header` (if given).
bool probeMedia(const std::string& path, MediaItem& out, std::string* error = nullptr, HeaderFacts* header = nullptr);
// Whether MV-HEVC spatial video is read as two eyes (FFmpeg 7.1 and later); without it such a file is its first view.
bool multiviewDecoding();
// What probing says about a file (duration, picture size and rate, streams, codecs, stereo packing), as opposed to
// what a project sets on its media: copied over when the file changes on disk (`length` false keeps the duration, as a
// subclip's range is its own), and compared.
void copyProbedFacts(MediaItem& to, const MediaItem& from, bool length = true);
bool sameProbedFacts(const MediaItem& a, const MediaItem& b, bool length = true);
// `now`, the same recording as `was` probed again (moved, or grown), with the rate, frame lead and length `was` has kept
// where they still describe it: those its header states, as an older project read them, or the length it had when its
// container's says so. (What Montage reads of a file has changed; the clips cut from it stay as they were.)
void keepReading(MediaItem& now, const MediaItem& was, const HeaderFacts& header);
// A project saved before Montage read stereo packing (or MV-HEVC spatial video): its stereo video files (side-by-side or
// top-and-bottom metadata, or HEVC of two views) are found from their headers and read again, so their items say so and give one eye's size, as they would imported
// now. Nothing happens once a project has been checked (Project::stereoChecked). ProRes RAW media saved by a build
// that read them differently (with or without FFmpeg 9's colour) are probed again every time. A project saved while
// untagged 4:2:2 was read with its chroma centred (Project::chromaChecked) has such footage marked to be read so
// still (Interpretation::chroma), once; and one saved before clips filmed mirrored were shown mirrored, and sound was
// placed by its file's times (Project::footageChecked), has those it makes a difference to marked likewise
// (Interpretation::orientation and sound), also those whose files are away or would have to be read through to tell.
void checkStereoMedia(Project& p);

// The names of those marked, of which nobody has been told yet (Project::footageToLookAt).
std::vector<std::string> footageReadAsBefore(const Project& p);

// Whether a video file asks for its picture to be mirrored (its display matrix); from its header alone. `opened` (if
// given) says whether it could be asked.
bool askedMirrored(const std::string& path, bool* opened = nullptr);
// Whether a file's sound is placed otherwise by its times than laid end to end (gaps, overlaps, a clock that drifts).
// `quick` looks at the file's index alone, and answers Unknown where that does not say; else the file is read through.
enum class SoundPlacing { Same, Differs, Unknown };
SoundPlacing soundPlacing(const std::string& path, bool quick, const std::atomic<bool>* cancel = nullptr);

// Captions carried inside a video (the A/53 caption data of H.264, HEVC and MPEG-2 frames, as broadcast and camera
// files carry them): CTA-708 service 1 (core/Cea708.h) or CEA-608 caption channel 1; Auto takes 708 when it holds
// pop-on captions, else 608 (roll-up and paint-on read from 608 when it has them). Timed in frames at `fps` of the media's own time. The whole video is read. False (with `error`)
// if it holds none of the kind asked for.
enum class CaptionStandard { Auto, Cea608, Cea708 };
bool readEmbeddedCaptions(const std::string& path, Rational fps, std::vector<Caption>& out,
                          const std::function<void(double)>& progress = {}, const std::atomic<bool>* cancel = nullptr,
                          std::string* error = nullptr, CaptionStandard standard = CaptionStandard::Auto);

struct ImageSequence;
struct PulldownMap;
class MlvReader;
class JxlAnimationReader;
class Av2Reader;
class JxsReader;
namespace dcp {
class ImfTrackReader;
}

// Frame-accurate video decoder. Not thread safe: use one per thread
// (MediaPool hands them out).
class VectorDocument;

class VideoDecoder {
public:
    VideoDecoder();
    ~VideoDecoder();
    VideoDecoder(const VideoDecoder&) = delete;
    VideoDecoder& operator=(const VideoDecoder&) = delete;

    bool open(const std::string& path, std::string* error = nullptr);
    void close();
    bool isOpen() const {
        return ctx_ != nullptr || vector_ != nullptr || raw_ != nullptr || rawSequence_ != nullptr || mlv_ != nullptr || exr_ != nullptr || imf_ != nullptr || av2_ != nullptr || jxs_ != nullptr ||
               jxl_ != nullptr || jxlAnimation_ != nullptr || !jxlFile_.empty();
    }

    // Frame displayed at media time `t` (seconds from the start of the file; of the conformed file when the path carries
    // an interpretation, core/Interpretation.h), converted to RGBA16 at exactly targetW x targetH (0 = native display size).
    // With `planes`, a frame of Y′CbCr is handed out as decoded (Frame16::planes) where nothing else is done to it but
    // the conversion (no turn, no alpha interpretation), for the GPU to convert.
    Frame16Ptr frameAt(double t, int targetW = 0, int targetH = 0, bool highQuality = false, bool planes = false);

    int displayWidth() const { return dispW_; }
    int displayHeight() const { return dispH_; }
    double fps() const { return pulldown_ ? pulldownFps_ : fps_ / timeScale_; }
    double duration() const { return duration_ / timeScale_; }
    bool isStill() const { return still_; }
    // Media time of the most recently decoded frame (for pool scheduling).
    double position() const { return curPts_ / timeScale_; }
    // How far `t` is from what it has decoded, reading on (0: a frame it holds, however long that is shown); -1 before that.
    double ahead(double t) const;
    // Whether the frame last handed out only stands in for one the file could not be read as far as (a drive that went
    // away): asked for again, it may be there.
    bool stoodIn() const { return readFailed_ && ended_ && !cutOff_; }
    // The hardware device decoding this stream ("videotoolbox", "d3d11va"...), or "" for software.
    const std::string& hardware() const { return hwName_; }
    const std::string& path() const { return path_; }

private:
    bool openCodec(bool tryHardware, std::string* error);
    void freeCodec();
    static int pickFormat(AVCodecContext* ctx, const int* formats);
    bool decodeNext(AVFrame* into);  // false at EOF / error
    bool seek(double t);
    Frame16Ptr convert(const AVFrame* f, double pts, int w, int h, bool hq, bool planes = false);
    std::shared_ptr<Frame16> convertFixed(const AVFrame* f, double pts, int sw, int sh, bool hq);
    std::shared_ptr<Frame16> resizeRgba64(const Frame16& in, int w, int h);
    // The file's frame shown at `t` (its own time), decoded (cur_ or next_), with its time in `pts`; null when there is
    // none. `readTo` is one try, which a read that fails can stop short.
    const AVFrame* decodedAt(double t, double* pts);
    const AVFrame* readTo(double t, double* pts);

    std::string path_;
    AVFormatContext* fmt_ = nullptr;
    AVCodecContext* ctx_ = nullptr;
    AVPacket* pkt_ = nullptr;
    AVFrame* cur_ = nullptr;   // latest frame with pts <= requested time
    AVFrame* next_ = nullptr;  // look-ahead frame (pts > requested time)
    bool haveCur_ = false;
    bool haveNext_ = false;
    double curPts_ = -1;
    double nextPts_ = -1;
    bool eof_ = false;
    bool ended_ = false;     // cur_ is the last frame: nothing was left to decode after it
    bool readFailed_ = false;   // reading stopped at an error, not at the file's end...
    bool cutOff_ = false;       // ... which is where the file was cut off, the same each time
    std::chrono::steady_clock::time_point retryAt_{};  // when a file that cannot be read is tried again
    int stream_ = -1;
    double timeBase_ = 0;
    double origin_ = 0;      // file start time, seconds
    double fps_ = 25;
    double duration_ = 0;
    int rotation_ = 0;       // degrees clockwise to apply (0/90/180/270)
    bool mirrored_ = false;  // ... mirrored left to right first
    int dispW_ = 0, dispH_ = 0;
    bool still_ = false;
    Frame16Ptr stillFrame_;
    bool stillHq_ = true;  // stillFrame_ scaled with high quality (an MLV frame's)
    SwsContext* sws_ = nullptr;
    int swsKey_[8] = {};  // the conversion sws_ was made for: sizes, source format, flags, chroma siting
    SwsContext* resize_ = nullptr;  // 16-bit RGBA resized (a high-quality frame at another size, converted at its own)
    int resizeKey_[4] = {};
    // Hardware decoding: the device's pixel format (-1 = software), the frame
    // hardware frames are copied into, and whether a copy failed (reopen in software).
    int hwPixFmt_ = -1;
    bool hwSlot_ = false;
    bool hwBroken_ = false;
    std::string hwName_;
    AVFrame* hwTransfer_ = nullptr;
    // Hardware frames kept in the device's memory for the GPU (YcbcrPlanes::hw) that are still held (the frame cache's),
    // counted down as each goes; past kMaxKeptHwFrames frames are copied back instead.
    std::shared_ptr<std::atomic<int>> hwKept_ = std::make_shared<std::atomic<int>>(0);
    bool hwKeep_ = false;  // (opened while the GPU mapped its device's frames: kept, its pool made larger for them)
    // (Tests: software frames uploaded to a device's frames, media/HwAccel's setHwUploadForTesting.)
    std::string hwUpload_;
    AVBufferRef* hwUploadFrames_ = nullptr;
    bool uploadForTesting(AVFrame* f);
    // `f`, or when it is a hardware frame its copy in memory (in hwTransfer_, counted). Null if it cannot be copied.
    const AVFrame* inMemory(const AVFrame* f);
    // Interpret Footage (core/Interpretation.h): file seconds per media second, pixel aspect (0 = the file's), how alpha
    // and fields are read.
    double timeScale_ = 1;
    double par_ = 0;
    std::string alpha_, fields_;
    Interpretation interp_;
    std::string stereo_;  // stereoscopic footage's packing ("sbs", "sbs_half", "tb", "tb_half", "mv"), "" = flat
    int eye_ = 0;         // the eye read (0 left, 1 right), after any swap
    int viewId_ = -1;     // MV-HEVC: the view decoded when not the base view
    std::shared_ptr<VectorDocument> vector_;  // a Lottie animation or SVG, rendered instead of decoded
    AVFrame* raw_ = nullptr;                  // a camera raw still, developed once (RGB48), or a CinemaDNG run's current frame
    std::unique_ptr<ImageSequence> rawSequence_;  // a run of camera raw frames (media/ImageSequence.h)
    int rawFrame_ = -1;                       // the run's (or Magic Lantern Video's) frame in raw_
    std::unique_ptr<MlvReader> mlv_;          // Magic Lantern Video: each frame's mosaic developed (media/Mlv.h)
    std::shared_ptr<const dcp::ImfTrackReader> imf_;  // an IMF picture track file: each frame decoded with OpenJPEG, its codes kept
    std::unique_ptr<Av2Reader> av2_;          // AV2 decoded with dav2d (media/Av2.h)
    std::unique_ptr<JxsReader> jxs_;          // JPEG XS decoded with SVT-JPEG-XS (media/JpegXs.h)
    std::unique_ptr<ImageSequence> exr_;      // OpenEXR read with OpenEXR (a layer, or a compression FFmpeg lacks): its frames
    std::string exrFile_;                     // (a single file: first = last = 0)
    std::vector<float> exrRgba_;              // its frame rawFrame_, straight float RGBA (JPEG XL's too)
    std::unique_ptr<ImageSequence> jxl_;      // JPEG XL read with libjxl (media/Jxl.h): a numbered run's frames,
    std::unique_ptr<JxlAnimationReader> jxlAnimation_;  // an animation's,
    std::string jxlFile_;                     // or a still
    int exrW_ = 0, exrH_ = 0;
    // Pulldown removed (media/Pulldown.h): the frames the cadence gives, their rate, and the last one woven.
    std::shared_ptr<const PulldownMap> pulldown_;
    double pulldownFps_ = 0;
    AVFrame* woven_ = nullptr;
    int64_t wovenIndex_ = -1;
    std::string exrLayer_;                    // the layer shown (with no main picture and none chosen, the file's first)
    bool rawHalf_ = false;                    // raw_ developed at half size
    RawSettings rawSettings_;                 // how raw pictures are developed (Interpret Footage)
    bool proResRaw_ = false;                  // ProRes RAW: each frame's mosaic developed (media/ProResRaw.h)
    bool imfFullRange_ = false;               // IMF ProRes whose descriptor says full range (QE.2)
    bool rawFrame(int width, int height, std::string* error, int format = -1);  // raw_ allocated at this size (RGB48)
    bool loadRaw(const RawImage& img, std::string* error);
};

// Tests: the video decoders' reads fail `count` times, as a drive's do that goes away for a moment, after `after` more
// packets have been read; with a path, those of that file alone. With `sound`, the reads of what decodes sound instead.
void failReadsForTesting(int after, int count, const std::string& path = {}, bool sound = false);

struct AudioBuffer {
    int sampleRate = 48000;
    int channels = 2;            // 2, or 4 for an ambisonic field (W, Y, Z, X)
    std::vector<float> samples;  // interleaved stereo (or `channels`)
    bool cutShort = false;       // the file goes on, but could not be read further (decodeAudio's takeShort)
    int64_t frames() const { return int64_t(samples.size() / size_t(std::max(1, channels))); }
};
using AudioBufferPtr = std::shared_ptr<const AudioBuffer>;

// Opens media for reading with FFmpeg: a file, or a numbered image sequence's path (media/ImageSequence.h).
int openMediaInput(struct AVFormatContext** fmt, const std::string& path);

// Every audio stream with its own channels at `sampleRate`, the first `seconds` of each (sample 0 is media time 0),
// handed to `sink` as it is decoded: `channel` is the stream's first channel (numbered across the streams as
// Clip::channels numbers them), `count` its channels, `samples` `frames` interleaved frames. A stream that cannot be
// decoded is passed over, its channels keeping their numbers. `channels` (if given) gets how many there are in all.
// False with `error` if the file cannot be read (or not all that was asked of it), or when cancelled; `unread` (if given)
// then says whether a read failed, or the file is gone, so that it may be read whole another time.
bool decodeSourceChannels(const std::string& path, int sampleRate, double seconds,
                          const std::function<void(int channel, int count, const float* samples, size_t frames)>& sink,
                          int* channels = nullptr, std::string* error = nullptr, const std::atomic<bool>* cancel = nullptr,
                          bool* unread = nullptr);

// Decodes the whole first audio stream to stereo float at `sampleRate`,
// aligned so that sample 0 is media time 0 (same origin as VideoDecoder).
// With `channels` (indexes across every audio stream, Clip::channels), those
// channels instead: one in the centre, two as left and right, more summed
// alternately left and right. A read that fails is tried again; where the file still cannot be read, null with why, or
// with `takeShort` the sound up to there (AudioBuffer::cutShort). A file that was cut off ends where it was.
AudioBufferPtr decodeAudio(const std::string& path, int sampleRate, std::string* error = nullptr,
                           const std::atomic<bool>* cancel = nullptr, const std::vector<int>& channels = {}, bool takeShort = false);

// The main audio stream as mono (the stereo mix's two sides averaged) at `sampleRate`, aligned like decodeAudio, handed
// to `sink` `block` frames at a time (the last block may be shorter): for long files, without holding all of it. False
// from `sink` stops early (still a success).
bool decodeAudioBlocks(const std::string& path, int sampleRate, size_t block, const std::function<bool(const std::vector<float>& mono)>& sink,
                       std::string* error = nullptr, const std::atomic<bool>* cancel = nullptr);
// The same in stereo (interleaved, `block` frames at a time), or with `channels` those channels, as decodeAudio reads
// them (a conformed file's sound too), without holding all of it; from `from` seconds (the first block starts there;
// the file is read from a little before, except a conformed file's sound with its pitch kept, made from its start).
bool decodeAudioStereoBlocks(const std::string& path, int sampleRate, size_t block,
                             const std::function<bool(const std::vector<float>& stereo)>& sink, std::string* error = nullptr,
                             const std::atomic<bool>* cancel = nullptr, const std::vector<int>& channels = {}, double from = 0);

// The ambisonic field (ACN order, SN3D: W, Y, Z, X and on) of the audio stream decodeAudio mixes from, to the highest
// order its channels hold or `maxOrder`, whichever is lower (fifth at most: 4, 9, 16, 25 or 36 channels), in ACN order
// (an MP4 or MOV file's Spatial Audio box's channel map followed). Aligned like decodeAudio. A file in another
// normalisation is read as AmbiX: "fuma" (Furse-Malham: channels W X Y Z R S T U V K L M N O P Q, W 3 dB down, to
// third order at most; its channels in the file's order) or "n3d" (ACN order, each order l √(2l + 1) louder). A file
// whose Spatial Audio box says it holds head-locked stereo (a pair after the field, played as it is whichever way the
// listener turns) gives that pair after the field's channels: two more, so never a whole field's count.
AudioBufferPtr decodeAmbisonic(const std::string& path, int sampleRate, std::string* error = nullptr,
                               const std::atomic<bool>* cancel = nullptr, int maxOrder = 5, const std::string& normalisation = {},
                               bool takeShort = false);

// Min/max envelope for waveform drawing: one (min, max) pair per bucket.
struct Peaks {
    int samplesPerBucket = 256;
    int sampleRate = 48000;
    std::vector<float> minmax;  // 2 floats per bucket (mono mix)
};
using PeaksPtr = std::shared_ptr<const Peaks>;
PeaksPtr computePeaks(const AudioBuffer& buf, int samplesPerBucket = 256);

// Rotates an RGBA16 frame clockwise by 90/180/270 degrees.
Frame16 rotateFrame(const Frame16& f, int degrees);
// Whether a video stream is shown turned or mirrored (its display matrix), so its pictures are not shown as coded.
bool shownTurned(const AVStream* st);
// Turns a frame over left to right, as a mirror shows it.
void mirrorFrame(Frame16& f);

// Deinterlacing: a frame flagged as
// interlaced keeps its first field, and each line of the other field is
// rebuilt from the lines either side only where it combs (lies outside them),
// so still detail stays sharp and motion loses its teeth. Works on planar and
// semi-planar YUV (8 to 16 bits) in place; returns whether it changed anything.
bool deinterlaceFrame(AVFrame* f);
// `f`'s planes as they are, held by a reference to the frame, when it is software Y′CbCr the GPU converts (8 to 16
// bits, little-endian, three planes or Cb and Cr alternating in a second, no alpha; 4:2:0, 4:2:2 or 4:4:4), with its
// matrix, range and chroma siting; null otherwise.
std::shared_ptr<const YcbcrPlanes> ycbcrPlanesOf(const AVFrame* f);
// A hardware frame's planes as its device holds them (YcbcrPlanes::hw, held by a reference to the frame): the layout of
// its frames' format in memory, as ycbcrPlanesOf has it; null when that is not one the GPU converts. `kept` counts the
// frame while it is held.
std::shared_ptr<const YcbcrPlanes> hwPlanesOf(const AVFrame* f, std::shared_ptr<std::atomic<int>> kept = {});
// 0 progressive, 1 top field first, 2 bottom field first.
int fieldDominance(const AVFrame* f);
void setFieldDominance(AVFrame* f, int dominance);
// Interpret Footage's alpha on a decoded frame (straight alpha): "ignore" makes it opaque, "invert" turns it over,
// "premultiplied" divides the colour by it.
void interpretAlpha(Frame16& f, const std::string& mode);

}  // namespace montage
