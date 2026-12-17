// Montage — shots in a live feed and how hard each is to code (render/LiveShots.h).
#include "LiveShots.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <numeric>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

namespace montage {

namespace {

constexpr int kProbeWidth = 256;
constexpr int kW = 64, kH = 36, kBins = 16;

struct Signature {
    std::vector<float> hist;  // kBins each for Y, Cb and Cr, each summing to 1
    std::vector<float> luma;  // kW by kH, 0..1
};

// The picture's signature, from its 8-bit 4:2:0 planes.
Signature signatureOf(const AVFrame* f) {
    Signature s;
    s.hist.assign(kBins * 3, 0.0f);
    s.luma.assign(size_t(kW) * kH, 0.0f);
    std::vector<int> count(size_t(kW) * kH, 0);
    for (int y = 0; y < f->height; ++y) {
        const uint8_t* row = f->data[0] + ptrdiff_t(y) * f->linesize[0];
        const int gy = std::min(kH - 1, y * kH / f->height);
        for (int x = 0; x < f->width; ++x) {
            const size_t g = size_t(gy) * kW + size_t(std::min(kW - 1, x * kW / f->width));
            s.luma[g] += row[x] / 255.0f;
            ++count[g];
            s.hist[size_t(row[x] * kBins / 256)] += 1;
        }
    }
    for (size_t i = 0; i < s.luma.size(); ++i) s.luma[i] = count[i] ? s.luma[i] / float(count[i]) : 0.0f;
    const int cw = (f->width + 1) / 2, ch = (f->height + 1) / 2;
    for (int p = 1; p < 3; ++p)
        for (int y = 0; y < ch; ++y) {
            const uint8_t* row = f->data[p] + ptrdiff_t(y) * f->linesize[p];
            for (int x = 0; x < cw; ++x) s.hist[size_t(p * kBins + row[x] * kBins / 256)] += 1;
        }
    const float nl = float(f->width) * float(f->height), nc = float(cw) * float(ch);
    for (int i = 0; i < kBins * 3; ++i) s.hist[size_t(i)] /= i < kBins ? nl : nc;
    return s;
}

// 0 (the same) to 1 (nothing alike), as detectSceneCuts weighs it: the histograms' L1 distance and the luma's mean
// difference.
double difference(const Signature& a, const Signature& b) {
    double h = 0;
    for (size_t i = 0; i < a.hist.size(); ++i) h += std::fabs(a.hist[i] - b.hist[i]);
    h /= 6.0;
    double p = 0;
    for (size_t i = 0; i < a.luma.size(); ++i) p += std::fabs(a.luma[i] - b.luma[i]);
    p /= double(a.luma.size());
    return std::clamp(0.6 * h + 0.4 * std::min(1.0, p * 3.0), 0.0, 1.0);
}

}  // namespace

struct LiveShotMeter::Impl {
    LiveShotSettings s;
    int fpsNum = 25, fpsDen = 1;
    AVCodecContext* enc = nullptr;
    AVFrame* small = nullptr;
    AVPacket* pkt = nullptr;
    SwsContext* sws = nullptr;
    int swsKey[3] = {0, 0, -1};
    int64_t count = 0, shots = 0, shotStart = 0;
    // Shot changes.
    Signature last;
    std::deque<double> recent;
    // Difficulty: the shot's keyframe and the pictures after it; the recording's ratio of a picture between keyframes
    // to its shot's keyframe; the feed's mean (sums decayed by time).
    double keyBits = 0, betweenBits = 0;
    int64_t between = 0;
    double ratio = 0.25;
    bool ratioKnown = false;
    double feedSum = 0, feedWeight = 0;

    ~Impl() {
        avcodec_free_context(&enc);
        av_frame_free(&small);
        av_packet_free(&pkt);
        sws_freeContext(sws);
    }

    double seconds() const { return double(fpsDen) / std::max(1, fpsNum); }

    double shotDifficulty() const {
        return (keyBits * ratio + betweenBits) / double(1 + between);
    }

    // (the shot's ratio, once it has enough pictures between keyframes to say, joins the recording's)
    void endShot() {
        if (between >= 4 && keyBits > 0) {
            const double r = std::clamp(betweenBits / double(between) / keyBits, 0.01, 1.0);
            ratio = ratioKnown ? 0.7 * ratio + 0.3 * r : r;
            ratioKnown = true;
        }
    }

    bool openProbe(int w, int h, std::string* error) {
        const AVCodec* codec = avcodec_find_encoder_by_name("libx264");
        if (!codec) {
            if (error) *error = "Rungs set per shot need the libx264 encoder, to measure each shot's difficulty";
            return false;
        }
        enc = avcodec_alloc_context3(codec);
        small = av_frame_alloc();
        pkt = av_packet_alloc();
        if (!enc || !small || !pkt) {
            if (error) *error = "Out of memory";
            return false;
        }
        enc->width = w, enc->height = h;
        enc->time_base = {fpsDen, fpsNum};
        enc->framerate = {fpsNum, fpsDen};
        enc->pix_fmt = AV_PIX_FMT_YUV420P;
        enc->gop_size = 100000;
        enc->max_b_frames = 0;
        enc->thread_count = 1;
        AVDictionary* opts = nullptr;
        av_dict_set(&opts, "preset", "superfast", 0);
        av_dict_set(&opts, "tune", "zerolatency", 0);
        av_dict_set(&opts, "crf", std::to_string(s.probeCrf).c_str(), 0);
        av_dict_set(&opts, "forced-idr", "1", 0);
        av_dict_set(&opts, "x264-params", "scenecut=0:open-gop=0", 0);
        const int rc = avcodec_open2(enc, codec, &opts);
        av_dict_free(&opts);
        if (rc < 0) {
            if (error) *error = "Cannot open the encoder that measures each shot";
            return false;
        }
        small->format = AV_PIX_FMT_YUV420P, small->width = w, small->height = h;
        if (av_frame_get_buffer(small, 0) < 0) {
            if (error) *error = "Out of memory";
            return false;
        }
        return true;
    }
};

LiveShotMeter::LiveShotMeter() : d(std::make_unique<Impl>()) {}
LiveShotMeter::~LiveShotMeter() = default;

bool LiveShotMeter::open(int fpsNum, int fpsDen, const LiveShotSettings& s, std::string* error) {
    d = std::make_unique<Impl>();
    d->s = s;
    d->fpsNum = std::max(1, fpsNum), d->fpsDen = std::max(1, fpsDen);
    if (!avcodec_find_encoder_by_name("libx264")) {
        if (error) *error = "Rungs set per shot need the libx264 encoder, to measure each shot's difficulty";
        return false;
    }
    return true;
}

bool LiveShotMeter::add(const AVFrame* f, std::string* error) {
    Impl& m = *d;
    if (!m.enc) {
        const int w = std::min(kProbeWidth, f->width) & ~1;
        const int h = std::max(2, int(std::lround(double(w) * f->height / std::max(1, f->width) / 2)) * 2);
        if (!m.openProbe(w, h, error)) return false;
    }
    const int key[3] = {f->width, f->height, f->format};
    if (!m.sws || std::memcmp(key, m.swsKey, sizeof key) != 0) {
        sws_freeContext(m.sws);
        m.sws = sws_getContext(f->width, f->height, AVPixelFormat(f->format), m.small->width, m.small->height, AV_PIX_FMT_YUV420P, SWS_AREA,
                               nullptr, nullptr, nullptr);
        if (!m.sws) {
            if (error) *error = "Cannot scale the pictures to measure them";
            return false;
        }
        std::memcpy(m.swsKey, key, sizeof key);
    }
    if (av_frame_make_writable(m.small) < 0) {
        if (error) *error = "Out of memory";
        return false;
    }
    sws_scale(m.sws, f->data, f->linesize, 0, f->height, m.small->data, m.small->linesize);

    // A shot change: a difference well above the recent level, above the floor, and not too soon after the last.
    Signature sig = signatureOf(m.small);
    bool starts = m.count == 0;
    if (m.count > 0) {
        const double diff = difference(m.last, sig);
        const double avg = m.recent.empty() ? 0.0 : std::accumulate(m.recent.begin(), m.recent.end(), 0.0) / double(m.recent.size());
        const double floor = 0.45 - 0.33 * std::clamp(m.s.sensitivity, 0.0, 1.0);
        const double since = double(m.count - m.shotStart) * m.seconds();
        if (diff > floor && diff > avg * 3.0 + 0.05 && since >= m.s.minShotSeconds - 1e-9) starts = true;
        m.recent.push_back(diff);
        if (m.recent.size() > 12) m.recent.pop_front();
    }
    m.last = std::move(sig);
    if (starts) {
        if (m.count > 0) m.endShot();
        m.shotStart = m.count;
        ++m.shots;
        m.keyBits = 0, m.betweenBits = 0, m.between = 0;
    }

    // What the probe spends on it, at one quality.
    m.small->pts = m.count;
    m.small->pict_type = starts ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
    if (avcodec_send_frame(m.enc, m.small) < 0) {
        if (error) *error = "Measuring the shot failed";
        return false;
    }
    for (;;) {
        const int rc = avcodec_receive_packet(m.enc, m.pkt);
        if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) break;
        if (rc < 0) {
            if (error) *error = "Measuring the shot failed";
            return false;
        }
        const double bits = double(m.pkt->size) * 8;
        double asBetween;
        if (m.pkt->flags & AV_PKT_FLAG_KEY) {
            m.keyBits = bits;
            asBetween = bits * m.ratio;
        } else {
            m.betweenBits += bits;
            ++m.between;
            asBetween = bits;
        }
        av_packet_unref(m.pkt);
        const double decay = std::exp(-m.seconds() / std::max(1.0, m.s.memorySeconds));
        m.feedSum = m.feedSum * decay + asBetween;
        m.feedWeight = m.feedWeight * decay + 1;
    }
    ++m.count;
    return starts;
}

double LiveShotMeter::shotDifficulty() const { return d->shotDifficulty(); }
double LiveShotMeter::feedDifficulty() const { return d->feedWeight > 0 ? d->feedSum / d->feedWeight : 0; }
double LiveShotMeter::multiplier() const {
    const double feed = feedDifficulty(), shot = shotDifficulty();
    if (feed <= 0 || shot <= 0) return 1;
    return std::clamp(shot / feed, d->s.lowest, d->s.highest);
}
int64_t LiveShotMeter::pictures() const { return d->count; }
int64_t LiveShotMeter::shots() const { return d->shots; }
int64_t LiveShotMeter::shotStart() const { return d->shotStart; }

}  // namespace montage
