#include "ReferenceOutput.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>

#include "core/Cea708.h"
#include "core/History.h"
#include "render/ColorSpace.h"
#include "render/MonitorCalibration.h"

namespace montage::output {

namespace {

bool sameRate(Rational a, Rational b) { return int64_t(a.num) * b.den == int64_t(b.num) * a.den; }

std::string rateText(Rational fps) {
    const double v = fps.toDouble();
    char buf[16];
    if (std::fabs(v - std::round(v)) < 1e-6) std::snprintf(buf, sizeof buf, "%d", int(std::lround(v)));
    else std::snprintf(buf, sizeof buf, "%.2f", v);
    return buf;
}

}  // namespace

std::string modeName(int width, int height, Rational fps, bool interlaced) {
    // 16:9 by its height ("1080p25"), others by both sides ("2048x1080p24"); interlaced by its field rate ("1080i50").
    const std::string size = int64_t(width) * 9 == int64_t(height) * 16 ? std::to_string(height)
                                                                        : std::to_string(width) + "x" + std::to_string(height);
    return size + (interlaced ? "i" + rateText({fps.num * 2, fps.den}) : "p" + rateText(fps));
}

std::vector<Mode> standardModes() {
    std::vector<Mode> out;
    auto add = [&](int w, int h, Rational fps, bool interlaced = false) {
        out.push_back({modeName(w, h, fps, interlaced), w, h, fps, interlaced, int64_t(out.size())});
    };
    const Rational hd[] = {{24000, 1001}, {24, 1}, {25, 1}, {30000, 1001}, {30, 1}, {50, 1}, {60000, 1001}, {60, 1}};
    for (Rational r : {Rational{50, 1}, Rational{60000, 1001}, Rational{60, 1}}) add(1280, 720, r);
    for (Rational r : hd) add(1920, 1080, r);
    add(1920, 1080, {25, 1}, true);
    add(1920, 1080, {30000, 1001}, true);
    add(1920, 1080, {30, 1}, true);
    for (Rational r : {Rational{24000, 1001}, Rational{24, 1}, Rational{25, 1}}) add(2048, 1080, r);
    for (Rational r : hd) add(3840, 2160, r);
    for (Rational r : {Rational{24000, 1001}, Rational{24, 1}, Rational{25, 1}, Rational{50, 1}, Rational{60, 1}}) add(4096, 2160, r);
    // SD: 525 lines (486 active, lower field first) at 59.94 fields a second and 625 (576, upper first) at 50; 4:3,
    // and 16:9 anamorphic.
    for (const bool wide : {false, true})
        for (const int h : {486, 576}) {
            const Rational fps = h == 486 ? Rational{30000, 1001} : Rational{25, 1};
            Mode m{modeName(720, h, fps, true) + (wide ? " 16:9" : ""), 720, h, fps, true, int64_t(out.size())};
            m.lowerFirst = h == 486;
            m.pixelAspect = sdPixelAspect(h, wide);
            out.push_back(m);
        }
    return out;
}

Rational sdPixelAspect(int height, bool wide) {
    // (ITU-R BT.601's: 4:3 across 704 of the 720 samples)
    const bool lines525 = height < 540;
    if (wide) return lines525 ? Rational{40, 33} : Rational{16, 11};
    return lines525 ? Rational{10, 11} : Rational{12, 11};
}

const Mode* matchMode(const std::vector<Mode>& modes, int width, int height, Rational fps) {
    const Mode* best = nullptr;
    auto better = [&](const Mode& m) {
        // Its size first, progressive before interlaced; then the smallest that holds the picture; then the largest.
        auto rank = [&](const Mode& x) {
            const bool same = x.width == width && x.height == height;
            const bool holds = x.width >= width && x.height >= height;
            return std::make_tuple(same ? 0 : holds ? 1 : 2, x.interlaced ? 1 : 0,
                                   holds ? int64_t(x.width) * x.height : -int64_t(x.width) * x.height);
        };
        return !best || rank(m) < rank(*best);
    };
    for (const Mode& m : modes)
        if (sameRate(m.fps, fps) && better(m)) best = &m;
    return best;
}

const Mode* findMode(const std::vector<Mode>& modes, const std::string& name) {
    for (const Mode& m : modes)
        if (m.name == name) return &m;
    return nullptr;
}

size_t rowBytes(PixelFormat f, int width) {
    switch (f) {
        case PixelFormat::V210: return video::v210RowBytes(width);
        // (4:2:2 in pairs of pixels: an odd width's last pixel has a pair of its own, its chroma too)
        case PixelFormat::Uyvy8: return size_t((width + 1) / 2) * 4;
        case PixelFormat::P216: return size_t((width + 1) / 2) * 4;
        case PixelFormat::Ycc444:
        case PixelFormat::Rgb48: return size_t(width) * 6;
    }
    return 0;
}

size_t frameBytes(PixelFormat f, int width, int height) {
    return rowBytes(f, width) * size_t(height) * (f == PixelFormat::P216 ? 2 : 1);
}

Timecode timecodeOf(FrameTime frame, Rational fps) {
    Timecode tc;
    const std::string text = formatTimecode(std::max<FrameTime>(0, frame), fps, true);
    char sep = ':';
    std::sscanf(text.c_str(), "%d:%d:%d%c%d", &tc.hours, &tc.minutes, &tc.seconds, &sep, &tc.frames);
    tc.dropFrame = sep == ';';
    return tc;
}

bool signalFor(const Sequence& s, const Config& c, PixelFormat format, Signal& out, std::string* error) {
    out = Signal{};
    out.format = format;
    const std::string id = c.rec709 ? "rec709" : sequenceColorSpace(s).id;
    if (id == "rec2020") {
        out.colorSpace = "rec2020";
    } else if (id == "rec2100pq" || id == "p3d65pq") {
        out.colorSpace = "rec2100pq";
        out.eotf = Eotf::Pq;
    } else if (id == "rec2100hlg") {
        out.colorSpace = "rec2100hlg";
        out.eotf = Eotf::Hlg;
    } else {
        out.colorSpace = "rec709";  // (sRGB and P3 pictures as BT.709 video)
    }
    out.bt2020 = out.colorSpace != "rec709";
    out.matrix = out.bt2020 ? video::YcbcrMatrix::Bt2020 : video::YcbcrMatrix::Bt709;
    if (out.eotf != Eotf::Sdr && format == PixelFormat::Uyvy8) {
        if (error) *error = "HDR needs a 10-bit signal (or the BT.709 picture)";
        return false;
    }
    // HDR10's static metadata as exports state it: mastered on P3-D65 at the sequence's peak, its light levels
    // measured or else the peak's.
    out.hdrMetadata = out.eotf == Eotf::Pq && c.hdrMetadata;
    out.masteringPeak = std::clamp(s.hdrPeakNits, 100.0, 10000.0);
    const bool analysed = s.hdrMaxCll > 0;
    out.maxCll = analysed ? int(std::clamp(std::lround(s.hdrMaxCll), 1L, 10000L)) : int(std::lround(out.masteringPeak));
    out.maxFall = analysed ? int(std::clamp(std::lround(s.hdrMaxFall), 1L, long(out.maxCll)))
                           : int(std::lround(std::min(out.masteringPeak, 400.0)));
    return true;
}

Rect fitRect(int w, int h, int W, int H, Config::Scaling scaling, double pixelAspect) {
    if (w <= 0 || h <= 0) return {0, 0, W, H};
    // (in the monitor's square units: the frame W * pixelAspect wide; 1:1 is a frame pixel for a picture pixel)
    const double pa = pixelAspect > 0 ? pixelAspect : 1, Wd = W * pa;
    double k = 1;
    if (scaling == Config::Scaling::Fit) k = std::min(Wd / w, double(H) / h);
    else if (scaling == Config::Scaling::Fill) k = std::max(Wd / w, double(H) / h);
    Rect r;
    const bool none = scaling == Config::Scaling::None;
    r.width = none ? w : std::max(1, int(std::lround(w * k / pa)));
    r.height = none ? h : std::max(1, int(std::lround(h * k)));
    r.x = (W - r.width) / 2;
    r.y = (H - r.height) / 2;
    return r;
}

Image fitInto(const Image& img, int W, int H, Config::Scaling scaling, double pixelAspect) {
    Image out(W, H);
    if (img.empty()) return out;
    const Rect r = fitRect(img.width, img.height, W, H, scaling, pixelAspect);
    const int x0 = std::max(0, r.x), x1 = std::min(W, r.x + r.width), y0 = std::max(0, r.y), y1 = std::min(H, r.y + r.height);
    if (x0 >= x1 || y0 >= y1) return out;
    const bool same = r.width == img.width && r.height == img.height;
    const double kx = double(img.width) / r.width, ky = double(img.height) / r.height;
    parallelRows(y1 - y0, [&](int a, int b) {
        for (int y = y0 + a; y < y0 + b; ++y) {
            float* o = out.at(x0, y);
            if (same) {
                std::memcpy(o, img.at(x0 - r.x, y - r.y), size_t(x1 - x0) * 4 * sizeof(float));
                continue;
            }
            const double sy = std::clamp((y - r.y + 0.5) * ky - 0.5, 0.0, double(img.height - 1));
            const int iy = int(sy), jy = std::min(iy + 1, img.height - 1);
            const float fy = float(sy - iy);
            for (int x = x0; x < x1; ++x, o += 4) {
                const double sx = std::clamp((x - r.x + 0.5) * kx - 0.5, 0.0, double(img.width - 1));
                const int ix = int(sx), jx = std::min(ix + 1, img.width - 1);
                const float fx = float(sx - ix);
                const float *p00 = img.at(ix, iy), *p10 = img.at(jx, iy), *p01 = img.at(ix, jy), *p11 = img.at(jx, jy);
                for (int c = 0; c < 4; ++c)
                    o[c] = (p00[c] * (1 - fx) + p10[c] * fx) * (1 - fy) + (p01[c] * (1 - fx) + p11[c] * fx) * fy;
            }
        }
    });
    return out;
}

std::string ndiColorInfo(const Signal& s) {
    const char* transfer = s.eotf == Eotf::Pq ? "bt_2100_pq" : s.eotf == Eotf::Hlg ? "bt_2100_hlg" : s.bt2020 ? "bt_2020" : "bt_709";
    const char* gamut = s.bt2020 ? "bt_2020" : "bt_709";
    const char* matrix = s.matrix == video::YcbcrMatrix::Bt601 ? "bt_601" : gamut;
    return std::string("<ndi_color_info transfer=\"") + transfer + "\" matrix=\"" + matrix + "\" primaries=\"" + gamut + "\"/>";
}

void interleaveFields(const uint8_t* first, const uint8_t* second, PixelFormat format, int width, int height, bool lowerFirst,
                      uint8_t* out) {
    const size_t stride = rowBytes(format, width);
    const int planes = format == PixelFormat::P216 ? 2 : 1;  // (P216's chroma plane as tall as its luma's)
    for (int p = 0; p < planes; ++p)
        for (int y = 0; y < height; ++y) {
            const size_t at = (size_t(p) * size_t(height) + size_t(y)) * stride;
            const bool firstField = (y % 2 == 1) == lowerFirst;
            std::memcpy(out + at, (firstField ? first : second) + at, stride);
        }
}

// ---------------------------------------------------------------------------

Scheduler::Scheduler(std::shared_ptr<Backend> backend) : backend_(std::move(backend)) {}

Scheduler::~Scheduler() { stop(); }

bool Scheduler::start(const Device& device, const Mode& mode, const Sequence& s, const Config& config, std::string* error) {
    stop();
    auto has = [&](PixelFormat f) { return std::find(device.formats.begin(), device.formats.end(), f) != device.formats.end(); };
    PixelFormat format = PixelFormat::Uyvy8;
    if (config.sampling == Config::Sampling::Ycc444) format = PixelFormat::Ycc444;
    else if (config.sampling == Config::Sampling::Rgb) format = PixelFormat::Rgb48;
    else if (config.depth > 10 && has(PixelFormat::P216)) format = PixelFormat::P216;
    else if (config.depth > 8) format = has(PixelFormat::V210) ? PixelFormat::V210 : has(PixelFormat::P216) ? PixelFormat::P216 : PixelFormat::Uyvy8;
    if (!has(format)) {
        if (error)
            *error = config.sampling != Config::Sampling::Ycc422 ? "The device takes 4:2:2 only (ST 2110 carries 4:4:4 and RGB)"
                                                                 : "The device takes none of Montage's pixel formats";
        return false;
    }
    Signal signal;
    if (!signalFor(s, config, format, signal, error)) return false;
    // (the depth the wire carries: 8 for UYVY, 10 for v210, as asked for the 16-bit formats)
    signal.bits = format == PixelFormat::Uyvy8 ? 8 : format == PixelFormat::V210 ? 10 : std::clamp(config.depth, 8, 12);
    if (signal.eotf != Eotf::Sdr && !device.hdr && !config.rec709 && signal.hdrMetadata) signal.hdrMetadata = false;
    // SD (525 and 625 lines' pictures, 480, 486 or 576 lines: a smaller mode is no broadcast standard's and keeps
    // BT.709): BT.601's Y'CbCr (its BT.709 primaries kept, as SD masters made from HD have them).
    const bool sd = mode.height == 480 || mode.height == 486 || mode.height == 576;
    if (sd && !signal.bt2020) signal.matrix = video::YcbcrMatrix::Bt601;
    device_ = device;
    mode_ = mode;
    signal_ = signal;
    config_ = config;
    seqSpace_ = sequenceColorSpace(s).id;
    peakNits_ = s.hdrPeakNits;
    seqFps_ = s.fps.valid() ? s.fps : Rational{25, 1};
    fieldRendered_ = mode.interlaced && sameRate(seqFps_, Rational{mode.fps.num * 2, mode.fps.den});
    audioRate_ = s.sampleRate > 0 ? s.sampleRate : 48000;
    // Embedded audio: the channels asked for as the device takes them (the next count up), at a rate it takes.
    audioChannels_ = 0;
    const bool rateOk = device.audioRates.empty() ||
                        std::find(device.audioRates.begin(), device.audioRates.end(), audioRate_) != device.audioRates.end();
    if (config.audioChannels > 0 && rateOk && !device.audioChannels.empty()) {
        std::vector<int> counts = device.audioChannels;
        std::sort(counts.begin(), counts.end());
        audioChannels_ = counts.back();
        for (int n : counts)
            if (n >= config.audioChannels) {
                audioChannels_ = n;
                break;
            }
    }
    // Captions: the track shown, timed in the output's frames, as 608 and 708 caption data a frame.
    cc_.clear();
    const CaptionTrack* track = device.captions && config.captions ? captionTrackFor(s) : nullptr;
    if (track && !track->captions.empty() && mode.fps.valid()) {
        const double scale = mode.fps.toDouble() / seqFps_.toDouble();
        std::vector<Caption> captions = track->captions;
        for (Caption& c : captions) {
            c.start = FrameTime(std::llround(double(c.start) * scale));
            c.end = std::max(c.start + 1, FrameTime(std::llround(double(c.end) * scale)));
        }
        const auto data = captionCcData(captions, mode.fps, captions.back().end + 1, true, true, track->style);
        cc_.reserve(data.size());
        for (const auto& frame : data) {
            std::vector<uint8_t> bytes;
            for (const CcTriplet& t : frame) bytes.insert(bytes.end(), t.begin(), t.end());
            cc_.push_back(std::move(bytes));
        }
    }
    const Rect r = fitRect(s.width, s.height, mode.width, mode.height, config.scaling, mode.pixelAspect.toDouble());
    renderScale_ = s.width > 0 && s.height > 0 ? std::max(double(r.width) / s.width, double(r.height) / s.height) : 1;
    Image black(mode.width, mode.height, Image::Uninitialized{});
    black.fill(0, 0, 0, 1);
    {
        std::shared_ptr<const Packed> b = pack(black, calibration());  // (through the calibration: the monitor's black as it is corrected)
        std::lock_guard lock(m_);
        black_ = std::move(b);
    }
    if (!backend_->open(device, mode, signal_, audioChannels_, audioRate_, error)) return false;
    {
        std::lock_guard lock(m_);
        pending_.clear();
        packed_.clear();
        stats_ = Stats{};
    }
    running_ = true;
    packer_ = std::thread([this] { guarded(&Scheduler::packLoop); });
    sender_ = std::thread([this] { guarded(&Scheduler::sendLoop); });
    return true;
}

void Scheduler::stop() {
    if (!packer_.joinable() && !sender_.joinable()) return;
    {
        // (under the lock: else the packer could miss the wake between testing running_ and waiting)
        std::lock_guard lock(m_);
        running_ = false;
    }
    wake_.notify_all();
    backend_->wake();
    if (packer_.joinable()) packer_.join();
    if (sender_.joinable()) sender_.join();
    backend_->close();
}

void Scheduler::submit(FrameTime t, std::shared_ptr<const Image> img) {
    if (!running_ || !img || img->empty()) return;
    {
        std::lock_guard lock(m_);
        pending_[t] = std::move(img);
        // Only a few wait: those nearest the playhead.
        while (pending_.size() > 6) {
            auto first = pending_.begin(), last = std::prev(pending_.end());
            pending_.erase(std::llabs(first->first - position_) > std::llabs(last->first - position_) ? first : last);
        }
    }
    wake_.notify_all();
}

bool Scheduler::ready(FrameTime t) const {
    std::lock_guard lock(m_);
    return packed_.count(t) > 0;
}

bool Scheduler::wants(FrameTime t) const {
    std::lock_guard lock(m_);
    if (!running_ || packed_.count(t) || pending_.count(t)) return false;
    const int dir = speed_ > 0 ? 1 : speed_ < 0 ? -1 : 0;
    const FrameTime target = position_ + FrameTime(config_.videoOffset) * dir;
    // (as sendLoop lets frames go)
    return dir > 0 ? t >= target - 2 : dir < 0 ? t <= target + 2 : true;
}

void Scheduler::clearFrames() {
    std::lock_guard lock(m_);
    pending_.clear();
    packed_.clear();
}

void Scheduler::setCalibration(std::shared_ptr<const Lut3D> lut) {
    // Black (shown before the first frame and after patches) through it too, once the device is open.
    std::shared_ptr<const Packed> black;
    if (running_) {
        Image b(mode_.width, mode_.height, Image::Uninitialized{});
        b.fill(0, 0, 0, 1);
        black = pack(b, lut);
    }
    std::lock_guard lock(m_);
    calibration_ = std::move(lut);
    ++calibrationGeneration_;
    if (black) black_ = std::move(black);
    packed_.clear();  // (wanted again, so playback renders them again)
}

std::shared_ptr<const Lut3D> Scheduler::calibration() const {
    std::lock_guard lock(m_);
    return calibration_;
}

void Scheduler::setPatch(std::shared_ptr<const Image> patch) {
    std::shared_ptr<const Packed> p = patch ? packRaw(*patch) : nullptr;
    std::lock_guard lock(m_);
    patch_ = std::move(p);
}

void Scheduler::setPosition(FrameTime t, double speed) {
    std::lock_guard lock(m_);
    position_ = t;
    speed_ = speed;
    ++positionsGiven_;
    positionGivenAt_ = std::chrono::steady_clock::now();
}

void Scheduler::setAudioSource(AudioSource source) {
    std::lock_guard lock(m_);
    audio_ = std::move(source);
}

Scheduler::Stats Scheduler::stats() const {
    std::lock_guard lock(m_);
    Stats s = stats_;
    s.receivers = backend_->receivers();
    return s;
}

std::shared_ptr<const Scheduler::Packed> Scheduler::pack(const Image& img, const std::shared_ptr<const Lut3D>& lut) const {
    const Image* src = &img;
    Image converted;
    if (seqSpace_ != signal_.colorSpace) {
        const ColorSpace* from = findColorSpace(seqSpace_);
        const ColorSpace* to = findColorSpace(signal_.colorSpace);
        if (from && to) {
            converted = img;
            convertColor(converted, *from, *to, peakNits_);
            src = &converted;
        }
    }
    Image fitted;
    if (src->width != mode_.width || src->height != mode_.height) {
        fitted = fitInto(*src, mode_.width, mode_.height, config_.scaling, mode_.pixelAspect.toDouble());
        src = &fitted;
    }
    // The monitor's calibration, last.
    Image calibrated;
    if (lut) {
        if (src == &fitted) calibrated = std::move(fitted);
        else if (src == &converted) calibrated = std::move(converted);
        else calibrated = img;
        calibrateImage(calibrated, *lut);
        src = &calibrated;
    }
    return packRaw(*src);
}

std::shared_ptr<const Scheduler::Packed> Scheduler::packRaw(const Image& img) const {
    const Image* src = &img;
    Image fitted;
    if (src->width != mode_.width || src->height != mode_.height) {
        fitted = fitInto(*src, mode_.width, mode_.height, config_.scaling, mode_.pixelAspect.toDouble());
        src = &fitted;
    }
    auto out = std::make_shared<Packed>();
    out->data.resize(frameBytes(signal_.format, mode_.width, mode_.height));
    const size_t stride = rowBytes(signal_.format, mode_.width);
    if (signal_.format == PixelFormat::Ycc444) {
        video::packYcbcr444(*src, signal_.matrix, out->data.data(), stride);
        return out;
    }
    if (signal_.format == PixelFormat::Rgb48) {
        video::packRgb48(*src, out->data.data(), stride);
        return out;
    }
    const video::Ycbcr422 yc = video::toYcbcr422(*src, signal_.matrix);
    switch (signal_.format) {
        case PixelFormat::V210: video::packV210(yc, out->data.data(), stride); break;
        case PixelFormat::Uyvy8: video::packUyvy(yc, out->data.data(), stride); break;
        case PixelFormat::P216: video::packP216(yc, out->data.data(), stride); break;
        case PixelFormat::Ycc444:
        case PixelFormat::Rgb48: break;
    }
    return out;
}

// A thread's work, stopped with the output, which says why, when there is no memory for it: thrown out of the thread, that
// would end the program, and what was not saved with it.
void Scheduler::guarded(void (Scheduler::*loop)()) {
    try {
        (this->*loop)();
    } catch (const std::bad_alloc&) {
        std::lock_guard lock(m_);
        if (running_) stats_.error = "Out of memory";  // (short enough to need none)
        running_ = false;
        wake_.notify_all();
    }
}

void Scheduler::packLoop() {
    while (running_) {
        FrameTime t = 0;
        std::shared_ptr<const Image> img;
        {
            std::unique_lock lock(m_);
            wake_.wait(lock, [&] { return !running_ || !pending_.empty(); });
            if (!running_) return;
            // The one nearest the playhead first.
            auto best = pending_.begin();
            for (auto it = pending_.begin(); it != pending_.end(); ++it)
                if (std::llabs(it->first - position_) < std::llabs(best->first - position_)) best = it;
            t = best->first;
            img = std::move(best->second);
            pending_.erase(best);
        }
        std::shared_ptr<const Lut3D> lut;
        uint64_t generation = 0;
        {
            std::lock_guard lock(m_);
            lut = calibration_;
            generation = calibrationGeneration_;
        }
        std::shared_ptr<const Packed> p = pack(*img, lut);
        std::lock_guard lock(m_);
        if (generation != calibrationGeneration_) continue;  // (through a calibration since changed: wanted again)
        packed_[t] = std::move(p);
        // Kept: the frames nearest the playhead.
        while (packed_.size() > 40) {
            auto first = packed_.begin(), last = std::prev(packed_.end());
            packed_.erase(std::llabs(first->first - position_) > std::llabs(last->first - position_) ? first : last);
        }
    }
}

void Scheduler::sendLoop() {
    std::shared_ptr<const Packed> last;
    {
        std::lock_guard lock(m_);
        last = black_;
    }
    FrameTime lastFrame = -1, lastSecond = -1, tcFrame = -1;
    bool tcRunning = false;  // the timecode running on from the last tick's (playing then too)
    bool lastPatch = false;
    int64_t tick = 0, cursor = 0;
    bool audioOn = false;
    std::vector<float> audio;
    const double modeFps = mode_.fps.toDouble() > 0 ? mode_.fps.toDouble() : 25;
    const double seqFps = seqFps_.toDouble();
    const bool sameRate = std::fabs(modeFps - seqFps) < 1e-6;
    FrameTime running = -1;  // (playing at normal speed at the sequence's rate: the frame due last tick, and its way)
    int runningDir = 0;
    FrameTime sought = -1;  // (the frame a seek went to, the tick it did)
    uint64_t positionsSeen = 0;
    bool given = false;  // (the playhead given before, while running: its frame and when)
    FrameTime givenFrame = 0;
    std::chrono::steady_clock::time_point givenAt{}, behindFrom{};
    FrameTime leastBehind = std::numeric_limits<FrameTime>::max();  // (the least behind the playhead since behindFrom)
    while (running_) {
        FrameTime pos = 0, target = 0, second = -1;
        double speed = 0;
        AudioSource source;
        std::shared_ptr<const Packed> frame, fields[2];
        bool patch = false;
        {
            std::lock_guard lock(m_);
            pos = position_;
            speed = speed_;
            source = audio_;
            const int dir = speed > 0 ? 1 : speed < 0 ? -1 : 0;
            target = pos + FrameTime(config_.videoOffset) * dir;
            patch = patch_ != nullptr;
            // Playing at normal speed at the sequence's own rate: the frame after the last one due. The playhead is
            // given now and then (a playback tick; a thread that wakes late where timers are coarse), and ticks that
            // come late go out together, so the frame at the playhead each tick would send one frame two or three
            // times and skip the next ones. Where the playhead is now is taken as where it was given and played on
            // since; the frames never run past it (nor back before the last one due). Behind it, they are caught up
            // one frame a second, and only while the least they were behind it in that second was two frames or
            // more: ticks that come late are made up as the device sends the ones after them at once, and a frame
            // passed over for one of those would be lost. A seek (the playhead given more than three frames from
            // where the one given before had played on to) goes to the frame given (or, not rendered then, to it the
            // next tick once it is: the picture sought is seen), and a second or more behind to where the playhead is
            // now.
            const auto now = std::chrono::steady_clock::now();
            const bool fresh = positionsGiven_ != positionsSeen;
            positionsSeen = positionsGiven_;
            if (!patch && !fieldRendered_ && sameRate && (speed == 1 || speed == -1)) {
                const auto framesIn = [&](std::chrono::steady_clock::duration d) {
                    return FrameTime(std::floor(std::max(0.0, std::chrono::duration<double>(d).count()) * seqFps + 1e-6));
                };
                const bool going = running >= 0 && runningDir == dir;
                bool seek = !going;
                if (fresh) {
                    if (going && given) seek = std::llabs(target - (givenFrame + dir * framesIn(positionGivenAt_ - givenAt))) > 3;
                    given = true, givenFrame = target, givenAt = positionGivenAt_;
                }
                // (where the playhead is now; going to it, its frame where rendered, else the one given)
                const FrameTime reach = target + dir * framesIn(now - positionGivenAt_);
                const FrameTime playhead = packed_.count(reach) ? reach : target;
                if (!seek) {
                    FrameTime next = running + dir;
                    const FrameTime behind = (reach - next) * dir;
                    const bool far = behind > FrameTime(std::ceil(seqFps));
                    if (far) {
                        next = playhead;
                        ++stats_.jumped;
                    } else {
                        leastBehind = std::min(leastBehind, behind);
                        if (now - behindFrom >= std::chrono::seconds(1)) {
                            if (leastBehind >= 2) next += dir;
                            leastBehind = std::numeric_limits<FrameTime>::max();
                            behindFrom = now;
                        }
                        if ((next - reach) * dir > 0) next = (reach - running) * dir > 0 ? reach : running;
                    }
                    // (not rendered yet: the playhead's frame where that is rendered and ahead; else the last one
                    // again)
                    if (!packed_.count(next) && packed_.count(playhead) && (playhead - running) * dir > 0) next = playhead;
                    // (the frame sought last tick, not rendered then: that one, now it is, and on from it)
                    if (!far && sought == running && lastFrame != running && packed_.count(running)) next = running;
                    if (const FrameTime over = (next - running) * dir - 1; over > 0 && !far) stats_.passed += over;
                    target = next;
                    sought = -1;
                } else {
                    if (going) ++stats_.jumped;
                    sought = target;
                    leastBehind = std::numeric_limits<FrameTime>::max();
                    behindFrom = now;
                }
                running = target;
                runningDir = dir;
            } else {
                running = -1;
                given = false;
                sought = -1;
            }
            auto it = packed_.find(target);
            // Field-rendered while playing: frames 2k and 2k + 1 (the other way round backwards), each a field.
            if (!patch && fieldRendered_ && dir != 0) {
                const FrameTime even = target - (((target % 2) + 2) % 2);
                const FrameTime a = dir > 0 ? even : even + 1, b = dir > 0 ? even + 1 : even;
                auto fa = packed_.find(a), fb = packed_.find(b);
                if (fa != packed_.end() && fb != packed_.end()) {
                    fields[0] = fa->second, fields[1] = fb->second;
                    target = a, second = b;
                }
            }
            if (patch) frame = patch_;  // (measuring the monitor)
            else if (fields[0]) frame = fields[0];
            else if (it != packed_.end()) frame = it->second;
            // Frames passed are let go.
            if (dir > 0) packed_.erase(packed_.begin(), packed_.lower_bound(target - 2));
            else if (dir < 0) packed_.erase(packed_.upper_bound(target + 2), packed_.end());
        }
        const bool playing = speed != 0;
        if (fields[0]) {
            auto both = std::make_shared<Packed>();
            both->data.resize(fields[0]->data.size());
            interleaveFields(fields[0]->data.data(), fields[1]->data.data(), signal_.format, mode_.width, mode_.height, mode_.lowerFirst,
                             both->data.data());
            frame = std::move(both);
        }
        if (frame) {
            last = frame;
            lastFrame = target;
            lastSecond = second >= 0 ? second : target;
        } else if (lastPatch) {
            std::lock_guard lock(m_);
            last = black_;  // (not the patch, after measuring)
        }
        lastPatch = patch;
        const bool late = !frame && playing;
        // This output frame's samples: 48000 / 29.97 alternates 1601 and 1602 (8008 in five frames).
        const int n = int(std::llround((tick + 1) * audioRate_ / modeFps) - std::llround(tick * audioRate_ / modeFps));
        audio.assign(size_t(std::max(0, n)) * size_t(audioChannels_), 0.0f);
        if (audioChannels_ > 0 && speed == 1 && source) {
            // Sound runs on from where it was, unless it has drifted more than a frame from the picture due (not the
            // one repeated while frames are late, which would send it back over what it has played).
            const FrameTime shown = target;
            const int64_t want = std::llround(double(shown) * audioRate_ / seqFps) - int64_t(config_.audioOffsetMs) * audioRate_ / 1000;
            if (!audioOn || std::llabs(cursor - want) > n * 3 / 2) cursor = want;
            if (cursor + n > 0) source(cursor, n, audioChannels_, audio.data());
            cursor += n;
            audioOn = true;
        } else {
            audioOn = false;
        }
        VideoFrame vf;
        vf.width = mode_.width;
        vf.height = mode_.height;
        vf.stride = rowBytes(signal_.format, mode_.width);
        vf.format = signal_.format;
        vf.data = last->data.data();
        vf.frame = lastFrame >= 0 ? lastFrame : pos;
        vf.secondFrame = lastFrame >= 0 ? lastSecond : vf.frame;
        vf.interlaced = mode_.interlaced;
        vf.lowerFirst = mode_.lowerFirst;
        vf.pixelAspect = mode_.pixelAspect;
        // RP188 counts the output's frames: the program's time at the mode's rate (of the frame due, so a late one
        // repeated does not hold it back), running on a frame a tick in the direction played while playing at normal
        // speed and within a few frames of it (a 24p sequence on a 60p output would otherwise step 2 or 3 at once).
        if (std::fabs(modeFps - seqFps) < 1e-6) {
            tcFrame = vf.frame;
            tcRunning = false;
        } else {
            // (field-rendered: the pair's earlier frame, whichever way it plays)
            const FrameTime due = fieldRendered_ && playing ? std::min(target, second >= 0 ? second : target) : playing ? target : vf.frame;
            const FrameTime at = FrameTime(std::floor(double(due) * modeFps / std::max(1e-6, seqFps) + 1e-6));
            const int step = speed == 1 ? 1 : speed == -1 ? -1 : 0;
            tcFrame = step && tcRunning && std::llabs(tcFrame + step - at) <= 3 ? tcFrame + step : at;
            tcRunning = step != 0;
        }
        vf.timecode = timecodeOf(tcFrame, mode_.fps);
        vf.timecodeFrame = tcFrame;
        vf.fps = mode_.fps;
        // Captions only while playing at normal speed (608's pop-on captions load over the frames before).
        if (speed == 1 && tcFrame >= 0 && size_t(tcFrame) < cc_.size() && !cc_[size_t(tcFrame)].empty()) {
            vf.cc = cc_[size_t(tcFrame)].data();
            vf.ccCount = int(cc_[size_t(tcFrame)].size() / 3);
        }
        Audio a;
        a.samples = audio.empty() ? nullptr : audio.data();
        a.frames = audioChannels_ > 0 ? n : 0;
        a.channels = audioChannels_;
        a.rate = audioRate_;
        {
            std::lock_guard lock(m_);
            ++stats_.sent;
            if (late) ++stats_.late;
            stats_.last = vf.frame;
        }
        const bool ok = backend_->send(vf, a);
        ++tick;
        if (!ok) {
            std::lock_guard lock(m_);
            if (running_) stats_.error = "The output stopped";
            running_ = false;
            wake_.notify_all();
            return;
        }
    }
}

// ---------------------------------------------------------------------------

std::vector<Device> VirtualBackend::devices() {
    Device d;
    d.id = "virtual";
    d.name = "Virtual Output";
    d.modes = standardModes();
    d.formats = {PixelFormat::V210, PixelFormat::Uyvy8, PixelFormat::P216};
    d.hdr = true;
    d.audioChannels = {2, 8, 16};
    d.audioRates.clear();
    return {d};
}

bool VirtualBackend::open(const Device&, const Mode& mode, const Signal& signal, int audioChannels, int, std::string*) {
    std::lock_guard lock(m_);
    open_ = true;
    woken_ = false;
    permits_ = 0;
    mode_ = mode;
    signal_ = signal;
    channels_ = audioChannels;
    sent_.clear();
    audio_.clear();
    next_ = std::chrono::steady_clock::now();
    return true;
}

bool VirtualBackend::send(const VideoFrame& frame, const Audio& a) {
    std::unique_lock lock(m_);
    if (woken_ || !open_) return false;
    Sent s;
    s.frame = frame.frame;
    s.secondFrame = frame.secondFrame;
    s.interlaced = frame.interlaced;
    s.lowerFirst = frame.lowerFirst;
    s.timecode = frame.timecode;
    s.data.assign(frame.data, frame.data + frameBytes(frame.format, frame.width, frame.height));
    s.audioFrames = a.frames;
    // Paced (not manual), as a device that plays out what it is given on its own clock: a frame time each, from when it
    // was opened, a few frames given ahead of it at most (as a device's playout queue holds them), so a sending thread
    // woken late, as a busy machine's coarse timers wake it, is made up for without the picture's pace changing. Each
    // frame goes out at the first of its frame times not passed when it is given (those passed with nothing given are
    // gone, not made up by sending the next ones early), and `at` is that time.
    constexpr int kAhead = 4;
    const auto period = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(1.0 / frame.fps.toDouble()));
    s.at = std::chrono::steady_clock::now();
    if (!manual_ && period.count() > 0) {
        if (next_ < s.at) next_ += period * ((s.at - next_ + period - std::chrono::steady_clock::duration(1)) / period);
        s.at = next_;
        next_ += period;
    }
    sent_.push_back(std::move(s));
    if (sent_.size() > kept_) sent_[sent_.size() - kept_ - 1].data.clear();  // (only the last few frames' pictures kept)
    if (a.samples) audio_.insert(audio_.end(), a.samples, a.samples + size_t(a.frames) * size_t(a.channels));
    else audio_.insert(audio_.end(), size_t(a.frames) * size_t(a.channels), 0.0f);
    cv_.notify_all();
    if (onSent_) {
        const std::function<void()> onSent = onSent_;
        lock.unlock();
        onSent();
        lock.lock();
    }
    // Then the frame's time on the wire.
    if (manual_) {
        cv_.wait(lock, [&] { return permits_ > 0 || woken_ || !open_; });
        if (permits_ > 0) --permits_;
    } else {
        // (room for the next once fewer than kAhead frames wait to go out)
        cv_.wait_until(lock, next_ - kAhead * period, [&] { return woken_ || !open_; });
    }
    return !woken_ && open_;
}

void VirtualBackend::close() {
    std::lock_guard lock(m_);
    open_ = false;
    cv_.notify_all();
}

void VirtualBackend::wake() {
    std::lock_guard lock(m_);
    woken_ = true;
    cv_.notify_all();
}

void VirtualBackend::step(int frames) {
    std::lock_guard lock(m_);
    permits_ += frames;
    cv_.notify_all();
}

bool VirtualBackend::waitSent(size_t count, int ms) {
    std::unique_lock lock(m_);
    return cv_.wait_for(lock, std::chrono::milliseconds(ms), [&] { return sent_.size() >= count; });
}

std::vector<VirtualBackend::Sent> VirtualBackend::sent() const {
    std::lock_guard lock(m_);
    return sent_;
}

std::vector<float> VirtualBackend::audio() const {
    std::lock_guard lock(m_);
    return audio_;
}

Mode VirtualBackend::openMode() const {
    std::lock_guard lock(m_);
    return mode_;
}

Signal VirtualBackend::openSignal() const {
    std::lock_guard lock(m_);
    return signal_;
}

std::vector<std::shared_ptr<Backend>> backends() {
    static const std::shared_ptr<Backend> decklink = makeDeckLinkBackend(), ndi = makeNdiBackend(), omt = makeOmtBackend();
    static const std::shared_ptr<Backend> virt = std::make_shared<VirtualBackend>(), st2110 = makeSt2110Backend();
    static const std::shared_ptr<Backend> mxl = makeMxlBackend();
    std::vector<std::shared_ptr<Backend>> v{decklink, ndi};
    if (omt) v.push_back(omt);
    v.push_back(st2110);
    if (mxl) v.push_back(mxl);
    // (looked at each time, so a test can turn it on after start-up)
    const char* env = std::getenv("MONTAGE_VIRTUAL_OUTPUT");
    if (env && *env) v.push_back(virt);
    return v;
}

#ifndef MONTAGE_WITH_OMT
std::shared_ptr<Backend> makeOmtBackend() { return nullptr; }
#endif

std::shared_ptr<Backend> findBackend(const std::string& name) {
    for (const auto& b : backends())
        if (b->name() == name) return b;
    return nullptr;
}

}  // namespace montage::output
