// Montage — how large an export is likely to be, and how long it has left.
#include "render/ExportEstimate.h"

#include <algorithm>
#include <cmath>
#include <set>

#include "core/EditOps.h"
#include "core/Surround.h"
#include "media/ProResEncoder.h"
#include "render/RateConversion.h"
#include "render/SegmentedExport.h"

namespace montage {

namespace {

// A codec whose size its pictures decide: what a frame comes to, and how far either way simple or busy pictures take it.
struct Guess {
    double bytes = 0, low = 0, high = 0;
    bool exact = false;
};
Guess exactly(double bytes) { return {bytes, bytes, bytes, true}; }
Guess about(double bytes, double least, double most) { return {bytes, bytes * least, bytes * most, false}; }

// Bits a second of 1920 x 1080 at 25 frames a second that ordinary footage takes in a codec at quality `at`, halved for
// every `step` its quality number rises. Larger and faster pictures take less than in proportion: neighbouring pixels
// and frames are more alike.
struct Quality {
    double bits, at, step;
};
double qualityBits(const Quality& q, double crf, double pixels, double fps) {
    return q.bits * std::pow(2.0, (q.at - crf) / q.step) * std::pow(pixels / (1920.0 * 1080.0), 0.75) * std::pow(fps / 25.0, 0.6);
}

Guess videoFrame(const ExportSettings& s, int w, int h, double fps) {
    const std::string& c = s.videoCodec;
    const double pixels = double(w) * h;
    auto rate = [&](double bitsPerSecond) { return bitsPerSecond / 8 / fps; };  // bytes a frame
    if (c == "dnxhd") {
        // DNxHR codes every frame into the same number of bytes, by its flavour and size (SMPTE ST 2019-1).
        const std::string p = s.profile.empty() ? "dnxhr_hq" : s.profile;
        const double scale = p == "dnxhr_444" ? 57344 : p == "dnxhr_sq" ? 18944 : p == "dnxhr_lb" ? 5888 : 28672;
        const int64_t blocks = int64_t((w + 15) / 16) * ((h + 15) / 16);
        const int64_t bytes = (int64_t(double(blocks) * scale / 255) + 2048) / 4096 * 4096;
        return exactly(double(std::max<int64_t>(bytes, 8192)));
    }
    if (c == "v210") return exactly(double((w + 47) / 48 * 128) * h);
    if (c == "dpx") return exactly(2048 + pixels * 4);
    if (c == "jpegxs") {
        if (s.jpegXsLossless) return about(pixels * 20 / 8 * 0.5, 0.4, 1.8);
        return exactly(pixels * (s.jpegXsBpp > 0 ? s.jpegXsBpp : 5) / 8);
    }
    if (c == "libx264" && s.profile == "avci100") return exactly(rate(113.6e6));
    if (c == "mpeg2video") {
        const Mpeg2Vbv vbv = exportMpeg2Vbv(s);
        return vbv.cbr ? exactly(rate(double(vbv.rate))) : about(rate(double(vbv.rate) * 0.7), 0.3, 1 / 0.7);
    }
    if (s.hrd == "cbr") return exactly(rate(double(s.vbvMaxrate > 0 ? s.vbvMaxrate : s.videoBitrate)));
    if (s.videoBitrate > 0) return about(rate(double(s.videoBitrate)), 0.9, 1.1);
    if (c == "prores_ks") {
        // ProRes aims each frame at its flavour's rate, and codes simple pictures in less.
        const std::string& p = s.profile;
        const int flavour = p == "proxy" ? 1 : p == "lt" ? 2 : p == "standard" ? 3 : p == "4444" ? 5 : p == "4444xq" ? 6 : 4;
        const double target = double(prores::targetFrameBytes(flavour, w, h)) * (s.alpha ? 1.05 : 1.0);
        return about(target * 0.95, 0.2, 1.15);
    }
    if (c == "hw_h264" || c == "hw_hevc") {
        const double bits = std::clamp(pixels * fps * (c == "hw_hevc" ? 0.10 : 0.16), 2e6, 150e6);  // (as the exporter asks)
        return about(rate(bits * 0.8), 0.2, 2);
    }
    if (c == "ffv1") return about(pixels * 20 / 8 * 0.5, 0.3, 1.8);
    if (c == "cfhd") return about(pixels * (s.alpha ? 48 : 20) / 8 * 0.18, 0.4, 2);
    if (c == "mjpeg") return about(pixels * 0.25, 0.4, 2.5);
    if (c == "gif") return about(pixels * 0.35, 0.1, 2.5);
    if (c == "png") {
        const double raw = pixels * (s.alpha ? 4 : 3) * (s.pngBits == 16 ? 2 : 1);
        return s.pngCompression == 0 ? exactly(raw) : about(raw * 0.4, 0.05, 2);
    }
    if (c == "tiff") return about(pixels * 6, 0.05, 1.05);
    if (c == "exr") return about(pixels * 6 * 0.7, 0.05, 1.4);
    if (c == "jxl") return about(pixels * 6 * (s.jxlDistance > 0 ? 0.06 / s.jxlDistance : 0.4), 0.1, 2);
    Quality q{4.4e6, 23, 6};  // H.264
    if (c == "libx265") q = {2.6e6, 23, 6};
    else if (c == "libvpx-vp9") q = {2.4e6, 32, 9};
    else if (c == "libsvtav1" || c == "libaom-av1" || c == "librav1e") q = {2.0e6, 32, 9};
    else if (c == "libvvenc") q = {1.6e6, 32, 6};
    else if (c == "av2") q = {1.6e6, 32, 9};
    else if (c == "liboapv") q = {220e6 * (s.profile == "4444" ? 1.6 : 1), 20, 8};
    Guess g = about(rate(qualityBits(q, s.crf, pixels, fps)), 0.15, 2.5);  // (a slow pan over a still place takes a quarter)
    if (s.hrd == "vbr" && s.vbvMaxrate > 0) {
        const double most = rate(double(s.vbvMaxrate));
        g.bytes = std::min(g.bytes, most), g.low = std::min(g.low, most), g.high = std::min(g.high, most);
    }
    return g;
}

// Bytes a second of the sound, all its streams together.
Guess soundSecond(const Sequence& seq, const ExportSettings& s) {
    const std::string& c = s.audioCodec;
    if (c.empty() || c == "none") return exactly(0);
    const std::string layout = s.downmixStereo ? "stereo" : s.monoAudioTracks > 0 ? seq.audioLayout : exportAudioLayout(seq.audioLayout, c);
    const int channels = std::max(1, layoutChannels(layout));
    const int streams = 1 + int(s.extraAudio.size()) + (s.describedStream ? 1 : 0);
    const double rate = c == "libopus" ? 48000 : s.sampleRate > 0 ? s.sampleRate : seq.sampleRate;
    const double wide = std::max(channels * streams, s.monoAudioTracks);
    if (c == "pcm_s16le") return exactly(rate * wide * 2);
    if (c == "pcm_s24le") return exactly(rate * wide * 3);
    if (c == "flac") return about(rate * wide * 3 * 0.6, 0.1, 1.5);
    if (c == "ac3" || c == "eac3")
        return exactly(std::clamp(double(s.audioBitrate) * std::max(2, channels) / 2, 96000.0, c == "ac3" ? 640000.0 : 1024000.0) / 8 * streams);
    // (these hold a rate on average, and take less where there is little to code: silence, a single tone)
    const double asked = double(s.audioBitrate) / 8 * streams;
    if (c == "aac") return about(asked, 0.8, 1.03);
    if (c == "libopus") return about(asked, 0.6, 1.15);
    return exactly(asked);
}

}  // namespace

ExportSize estimateExportSize(const Sequence& seq, const ExportSettings& s) {
    ExportSize e;
    const FrameTime in = std::max<FrameTime>(0, s.in), out = s.out >= 0 ? s.out : seq.duration();
    const double fps = seq.fpsValue();
    if (out <= in || fps <= 0) return e;
    int64_t frames = out - in;
    double delivered = fps;
    if (RateConversion conv; planRateConversion(seq, s, conv, nullptr) && conv.active()) {
        frames = deliveredFrames(conv, frames);
        delivered = conv.to.toDouble();
    }
    e.seconds = double(frames) / delivered;
    if (!s.videoCodec.empty() && s.videoCodec != "none") {
        int w = 0, h = 0;
        codedPictureSize(seq, s, w, h);
        if (s.videoCodec == "gif") {  // (small and slow unless told otherwise)
            w = s.width > 0 ? s.width : std::min(seq.width, 480);
            h = s.height > 0 ? s.height : int(std::lround(double(w) * seq.height / std::max(1, seq.width)));
            delivered = s.fps > 0 ? s.fps : std::min(15.0, fps);
            frames = std::max<int64_t>(1, int64_t(e.seconds * delivered));
        }
        const Guess g = videoFrame(s, w, h, delivered);
        e.bytes = g.bytes * double(frames), e.low = g.low * double(frames), e.high = g.high * double(frames);
        // (the file's own tables: an entry or two a frame, and MXF's partitions and keys)
        if (!exportIsImageSequence(s)) e.bytes += double(frames) * 24, e.low += double(frames) * 24, e.high += double(frames) * 24;
    }
    const Guess sound = soundSecond(seq, s);
    e.bytes += sound.bytes * e.seconds, e.low += sound.low * e.seconds, e.high += sound.high * e.seconds;
    e.exact = e.high - e.low <= 0.02 * e.bytes;  // (a coded sound beside pictures of a fixed rate moves it by less)
    return e;
}

double ExportSize::corrected(double written, double done) const {
    if (seconds <= 0) return written;
    done = std::clamp(done, 0.0, seconds);
    if (done >= seconds) return written;
    // The rate seen so far, with the guess counting as two seconds of it (or a tenth of a short export).
    const double doubt = exact ? seconds : std::min(2.0, seconds / 10);
    const double rate = (written + bytes / seconds * doubt) / (done + doubt);
    return written + rate * (seconds - done);
}

// ---- The time left --------------------------------------------------------------------------------------------------

double exportFrameWeight(const Project& p, const Sequence& seq, FrameTime t) {
    // Coding the frame counts as one; each picture decoded and drawn, and each effect on it, as part of that.
    double w = 1;
    static thread_local int depth = 0;
    auto effects = [](const std::vector<Effect>& list) {
        double n = 0;
        for (const Effect& e : list) n += e.enabled ? 0.5 : 0;
        return n;
    };
    for (const Track& track : seq.videoTracks) {
        if (track.muted) continue;
        for (const Clip& c : track.clips) {
            if (!c.enabled || !c.contains(t)) continue;
            w += c.isGenerator() ? 0.2 : 0.6;
            w += effects(c.effects) + 0.2 * double(c.composite.nodes.size());
            if (const MediaItem* m = c.mediaId ? p.findMedia(c.mediaId) : nullptr) {
                if (m->kind == MediaKind::Sequence && depth < 4)
                    if (const Sequence* inner = p.findSequence(m->sequenceId)) {
                        ++depth;
                        w += exportFrameWeight(p, *inner, std::clamp<FrameTime>(FrameTime(c.sourceFrameAt(t)), 0, std::max<FrameTime>(0, inner->duration() - 1))) - 1;
                        --depth;
                    }
                // (a picture larger than the sequence's takes longer to decode)
                if (m->width > 0 && seq.width > 0) w += 0.6 * std::clamp(double(m->width) * m->height / (double(seq.width) * seq.height) - 1, 0.0, 8.0);
            }
        }
        for (const Transition& x : track.transitions) {
            FrameTime a = 0, b = 0;
            if (edit::transitionRange(track, x, a, b) && t >= a && t < b) w += 0.8;
        }
    }
    return w;
}

void ExportTimeLeft::start(const Project& p, const Sequence& seq, FrameTime in, FrameTime out) {
    *this = ExportTimeLeft();
    in_ = in, out_ = std::max(in, out);
    std::set<FrameTime> edits{in_};
    for (const Track& t : seq.videoTracks) {
        for (const Clip& c : t.clips) edits.insert(c.start), edits.insert(c.end());
        for (const Transition& x : t.transitions) {
            FrameTime a = 0, b = 0;
            if (edit::transitionRange(t, x, a, b)) edits.insert(a), edits.insert(b);
        }
    }
    for (auto it = edits.lower_bound(in_); it != edits.end() && *it < out_; ++it) {
        const auto next = std::next(it);
        Stretch s;
        s.start = *it, s.end = next == edits.end() ? out_ : std::min(out_, *next);
        s.weight = exportFrameWeight(p, seq, s.start + (s.end - s.start) / 2);
        stretches_.push_back(s);
    }
}

void ExportTimeLeft::at(double fraction, FrameTime frame, double seconds) {
    if (out_ <= in_) return;
    fraction = std::clamp(fraction, 0.0, 1.0);
    frame = std::clamp(frame, in_, out_ - 1);
    if (frame < frame_) {
        // Its range again: another pass, whose stretches take their own times, most likely as unlike as in this one.
        passFrom_ = fraction_;
        frame_ = -1;
        std::vector<double> costs;
        for (const Stretch& s : stretches_) costs.push_back(frameCost(s));
        for (size_t i = 0; i < costs.size(); ++i) stretches_[i].before = costs[i], stretches_[i].seconds = stretches_[i].frames = 0;
    }
    const FrameTime from = frame_ < 0 ? in_ : frame_ + 1, to = frame + 1;  // the frames made since the last time told
    if (frame_ < 0) {
        // (the first told of a pass: what was made ready before it, as the mix measured, is not the frames' time)
        frame_ = frame;
    } else if (to > from) {
        double weight = 0;
        for (const Stretch& s : stretches_) weight += s.weight * double(std::max<FrameTime>(0, std::min(to, s.end) - std::max(from, s.start)));
        const double took = std::max(0.0, seconds - seconds_);
        for (Stretch& s : stretches_) {
            const double n = double(std::max<FrameTime>(0, std::min(to, s.end) - std::max(from, s.start)));
            if (n <= 0 || weight <= 0) continue;
            s.frames += n;
            s.seconds += took * n * s.weight / weight;
        }
        frame_ = frame;
    }
    fraction_ = std::max(fraction_, fraction);
    seconds_ = seconds;
    const double through = double(frame_ + 1 - in_) / double(out_ - in_);
    if (through > 0) passShare_ = std::clamp((fraction_ - passFrom_) / through, 0.0, 1 - passFrom_);
}

double ExportTimeLeft::frameCost(const Stretch& s) const {
    // Its own speed once a few of its frames are made; before, its weight at the speed the others went.
    // In a later pass what the one before took is its weight, and its time too until a second's worth is measured.
    auto weighs = [](const Stretch& o) { return o.before > 0 ? o.before : o.weight; };
    double seconds = 0, weight = 0;
    for (const Stretch& o : stretches_) seconds += o.seconds, weight += weighs(o) * o.frames;
    double guess = weight > 0 ? weighs(s) * seconds / weight : s.before;
    if (s.before > 0 && weight < 1) guess = guess * weight + s.before * (1 - weight);
    if (s.frames <= 0) return guess;
    const double sure = std::min(1.0, s.frames / 12);
    return guess * (1 - sure) + s.seconds / s.frames * sure;
}

double ExportTimeLeft::left() const {
    if (frame_ < 0 || seconds_ < 1 || fraction_ <= 0) return -1;
    double inPass = 0;
    for (const Stretch& s : stretches_) inPass += frameCost(s) * double(std::max<FrameTime>(0, s.end - std::max(s.start, frame_ + 1)));
    // What comes after this pass takes as long for its share as the passes so far did for theirs.
    const double after = 1 - passFrom_ - passShare_;
    const double soFar = seconds_ + inPass, share = passFrom_ + passShare_;
    return inPass + (after > 0.001 && share > 0 ? soFar * after / share : 0);
}

}  // namespace montage
