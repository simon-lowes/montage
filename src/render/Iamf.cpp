#include "Iamf.h"

#include <QByteArray>
#include <QFile>
#include <QFileInfo>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <set>

#include "Compositor.h"
#include "core/Surround.h"
#include "media/Loudness.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/mem.h>
}

namespace montage {

namespace {

constexpr int kRate = 48000;
// Samples per frame (20 ms): a stereo FLAC frame of 24-bit noise stays under 8 KB, the most libiamf's decoder (Android's)
// reads of a frame.
constexpr int kFrame = 960;

// OBU types (IAMF 1.1, 3.2).
enum ObuType {
    kCodecConfig = 0,
    kAudioElement = 1,
    kMixPresentation = 2,
    kParameterBlock = 3,
    kTemporalDelimiter = 4,
    kAudioFrame = 5,
    kAudioFrameId0 = 6,  // to kAudioFrameId0 + 17: the substream's id in the type
    kSequenceHeader = 31,
};

// The demixing parameter's id (the mix presentation's gains are 100 and 101).
constexpr uint64_t kDemixParameterId = 102;

void put8(QByteArray& b, unsigned v) { b.append(char(v & 0xff)); }
void put16(QByteArray& b, unsigned v) { put8(b, v >> 8), put8(b, v); }
void put32(QByteArray& b, uint32_t v) { put16(b, v >> 16), put16(b, v & 0xffff); }
void put64(QByteArray& b, uint64_t v) { put32(b, uint32_t(v >> 32)), put32(b, uint32_t(v)); }
void putLeb(QByteArray& b, uint64_t v) {
    do {
        uint8_t byte = v & 0x7f;
        v >>= 7;
        if (v) byte |= 0x80;
        put8(b, byte);
    } while (v);
}
void putString(QByteArray& b, const std::string& s) {
    // At most 127 bytes, cut before a character, not inside one.
    size_t n = std::min<size_t>(s.size(), 127);
    if (n < s.size())
        while (n > 0 && (uint8_t(s[n]) & 0xc0) == 0x80) --n;
    b.append(s.substr(0, n).c_str());
    b.append('\0');
}
void set32(QByteArray& b, int at, uint32_t v) {
    for (int i = 0; i < 4; ++i) b[at + i] = char(v >> (24 - 8 * i));
}

// An OBU: its header (type, the trimming flag) and size, then its payload.
QByteArray obu(int type, const QByteArray& payload, uint32_t trimEnd = 0, uint32_t trimStart = 0) {
    QByteArray body;
    const bool trimming = trimEnd || trimStart;
    if (trimming) {
        putLeb(body, trimEnd);
        putLeb(body, trimStart);
    }
    body += payload;
    QByteArray b;
    put8(b, unsigned(type) << 3 | (trimming ? 1u << 1 : 0u));
    putLeb(b, uint64_t(body.size()));
    return b + body;
}

// dB as IAMF's Q7.8.
int16_t q78(double db) { return int16_t(std::clamp(std::lround(db * 256), -32768L, 32767L)); }

QByteArray box(const char* type, const QByteArray& payload) {
    QByteArray b;
    put32(b, uint32_t(8 + payload.size()));
    b.append(type, 4);
    return b + payload;
}
QByteArray fullBox(const char* type, int version, uint32_t flags, const QByteArray& payload) {
    QByteArray b;
    put32(b, uint32_t(version) << 24 | (flags & 0xffffff));
    return box(type, b + payload);
}
QByteArray matrix() {
    QByteArray b;
    for (uint32_t v : {0x00010000u, 0u, 0u, 0u, 0x00010000u, 0u, 0u, 0u, 0x40000000u}) put32(b, v);
    return b;
}

// A substream's encoder: FLAC, Opus or AAC-LC (libavcodec's) or 24-bit little-endian PCM, a frame of frameSize() samples
// in, its packets out. A codec may hold packets back, and put delay() samples of its own before the sound.
class SubstreamEncoder {
public:
    SubstreamEncoder(const std::string& codec, int channels, int bitrate) : codec_(codec), channels_(channels), bitrate_(bitrate) {}
    ~SubstreamEncoder() {
        av_frame_free(&frame_);
        av_packet_free(&pkt_);
        avcodec_free_context(&ctx_);
    }
    int frameSize() const { return codec_ == "aac" ? 1024 : 960; }
    int delay() const { return delay_; }
    bool open(std::string& error) {
        if (codec_ == "lpcm") return true;
        const AVCodec* codec = nullptr;
        bool experimental = false;
        if (codec_ == "flac") codec = avcodec_find_encoder(AV_CODEC_ID_FLAC);
        else if (codec_ == "aac") codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
        else if (codec_ == "opus") {
            // (libopus where FFmpeg has it; else FFmpeg's own, still marked experimental)
            codec = avcodec_find_encoder_by_name("libopus");
            if (!codec) experimental = (codec = avcodec_find_encoder(AV_CODEC_ID_OPUS)) != nullptr;
        }
        const std::string name = codec_ == "flac" ? "FLAC" : codec_ == "aac" ? "AAC" : "Opus";
        if (!codec || !(ctx_ = avcodec_alloc_context3(codec))) return (error = "This build of FFmpeg has no " + name + " encoder", false);
        ctx_->sample_rate = kRate;
        ctx_->time_base = {1, kRate};
        av_channel_layout_default(&ctx_->ch_layout, channels_);
        if (experimental) ctx_->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;
        AVDictionary* opts = nullptr;
        if (codec_ == "flac") {
            ctx_->sample_fmt = AV_SAMPLE_FMT_S32;
            ctx_->bits_per_raw_sample = 24;
            ctx_->frame_size = kFrame;
        } else {
            // Floats where the encoder takes them (planar or not), else 16-bit.
            ctx_->sample_fmt = AV_SAMPLE_FMT_NONE;
            const AVSampleFormat* fmts = nullptr;
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(61, 13, 100)
            const void* cfg = nullptr;
            if (avcodec_get_supported_config(ctx_, codec, AV_CODEC_CONFIG_SAMPLE_FORMAT, 0, &cfg, nullptr) >= 0)
                fmts = static_cast<const AVSampleFormat*>(cfg);
#else
            fmts = codec->sample_fmts;
#endif
            for (AVSampleFormat want : {AV_SAMPLE_FMT_FLTP, AV_SAMPLE_FMT_FLT, AV_SAMPLE_FMT_S16})
                for (const AVSampleFormat* f = fmts; f && *f != AV_SAMPLE_FMT_NONE && ctx_->sample_fmt == AV_SAMPLE_FMT_NONE; ++f)
                    if (*f == want) ctx_->sample_fmt = want;
            if (ctx_->sample_fmt == AV_SAMPLE_FMT_NONE) return (error = "The " + name + " encoder takes no samples Montage gives", false);
            ctx_->bit_rate = int64_t(bitrate_) * channels_;
            if (codec_ == "opus") av_dict_set(&opts, "frame_duration", "20", 0);
        }
        const int opened = avcodec_open2(ctx_, codec, &opts);
        av_dict_free(&opts);
        if (opened < 0) return (error = "The " + name + " encoder would not open", false);
        if (ctx_->frame_size != frameSize())
            return (error = "The " + name + " encoder codes " + std::to_string(ctx_->frame_size) + " samples a frame, not " + std::to_string(frameSize()), false);
        delay_ = codec_ == "flac" ? 0 : std::max(0, ctx_->initial_padding);
        frame_ = av_frame_alloc();
        pkt_ = av_packet_alloc();
        return frame_ && pkt_;
    }
    // One frame of frameSize() interleaved samples (full scale 1); its packets queued.
    bool encode(const float* samples, std::string& error) {
        const int n = frameSize();
        if (codec_ == "lpcm") {
            QByteArray b(n * channels_ * 3, Qt::Uninitialized);
            char* d = b.data();
            for (int i = 0; i < n * channels_; ++i) {
                const int32_t v = to24(samples[i]);
                *d++ = char(v & 0xff);
                *d++ = char((v >> 8) & 0xff);
                *d++ = char((v >> 16) & 0xff);
            }
            out_.push_back(std::move(b));
            return true;
        }
        av_frame_unref(frame_);
        frame_->format = ctx_->sample_fmt;
        frame_->sample_rate = kRate;
        frame_->nb_samples = n;
        av_channel_layout_copy(&frame_->ch_layout, &ctx_->ch_layout);
        if (av_frame_get_buffer(frame_, 0) < 0) return (error = "Out of memory", false);
        if (ctx_->sample_fmt == AV_SAMPLE_FMT_S32) {
            auto* d = reinterpret_cast<int32_t*>(frame_->data[0]);
            for (int i = 0; i < n * channels_; ++i) d[i] = int32_t(uint32_t(to24(samples[i])) << 8);
        } else if (ctx_->sample_fmt == AV_SAMPLE_FMT_FLTP) {
            for (int c = 0; c < channels_; ++c) {
                auto* d = reinterpret_cast<float*>(frame_->data[c]);
                for (int i = 0; i < n; ++i) d[i] = samples[i * channels_ + c];
            }
        } else if (ctx_->sample_fmt == AV_SAMPLE_FMT_FLT) {
            std::memcpy(frame_->data[0], samples, sizeof(float) * size_t(n * channels_));
        } else {
            auto* d = reinterpret_cast<int16_t*>(frame_->data[0]);
            for (int i = 0; i < n * channels_; ++i) d[i] = int16_t(std::lround(std::clamp(samples[i], -1.f, 32767.f / 32768.f) * 32768.f));
        }
        frame_->pts = pts_;
        pts_ += n;
        if (avcodec_send_frame(ctx_, frame_) < 0) return (error = "The encoder failed", false);
        return drain(error);
    }
    bool finish(std::string& error) {
        if (codec_ == "lpcm") return true;
        if (avcodec_send_frame(ctx_, nullptr) < 0) return (error = "The encoder failed", false);
        return drain(error);
    }
    bool ready() const { return !out_.empty(); }
    QByteArray take() {
        QByteArray b = std::move(out_.front());
        out_.pop_front();
        return b;
    }

private:
    static int32_t to24(float v) { return int32_t(std::lround(std::clamp(double(v), -1.0, 8388607.0 / 8388608.0) * 8388608.0)); }
    bool drain(std::string& error) {
        for (;;) {
            const int r = avcodec_receive_packet(ctx_, pkt_);
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) return true;
            if (r < 0) return (error = "The encoder failed", false);
            // (FLAC's last packet may carry only the final STREAMINFO, as side data)
            if (pkt_->size > 0) out_.emplace_back(reinterpret_cast<const char*>(pkt_->data), pkt_->size);
            av_packet_unref(pkt_);
        }
    }
    std::string codec_;
    int channels_, bitrate_;
    int delay_ = 0;
    AVCodecContext* ctx_ = nullptr;
    AVFrame* frame_ = nullptr;
    AVPacket* pkt_ = nullptr;
    int64_t pts_ = 0;
    std::deque<QByteArray> out_;
};

const char* layoutForSoundSystem(int ss) {
    switch (ss) {
        case 0: return "stereo";
        case 1: return "5.1";
        case 2: return "5.1.2";
        case 3: return "5.1.4";
        case 8: return "7.1";
        case 9: return "7.1.4";
        case 10: return "7.1.2";
        case 11: return "3.1.2";
        default: return "";
    }
}

}  // namespace

int iamfLoudspeakerLayout(const std::string& layout) {
    if (layout == "stereo") return 1;
    if (layout == "5.1") return 2;
    if (layout == "5.1.2") return 3;
    if (layout == "5.1.4") return 4;
    if (layout == "7.1") return 5;
    if (layout == "7.1.2") return 6;
    if (layout == "7.1.4") return 7;
    if (layout == "3.1.2") return 8;
    return -1;
}

int iamfSoundSystem(const std::string& layout) {
    for (int ss : {0, 1, 2, 3, 8, 9, 10, 11})
        if (layout == layoutForSoundSystem(ss)) return ss;
    return -1;
}

std::vector<std::vector<int>> iamfSubstreams(const std::string& layout) {
    // Montage's channels (Surround.h): L R C LFE, then 5.1's Ls Rs or 7.1's Lb Rb Ls Rs, then the overhead pairs.
    // IAMF's: the pairs (front, side, back, top front or top, top back), then the centre and the LFE.
    if (const int order = ambisonicOrder(layout)) {
        std::vector<std::vector<int>> out;
        for (int c = 0; c < ambisonicChannels(order); ++c) out.push_back({c});
        return out;
    }
    if (layout == "stereo") return {{0, 1}};
    if (layout == "5.1") return {{0, 1}, {4, 5}, {2}, {3}};
    if (layout == "5.1.2") return {{0, 1}, {4, 5}, {6, 7}, {2}, {3}};
    if (layout == "5.1.4") return {{0, 1}, {4, 5}, {6, 7}, {8, 9}, {2}, {3}};
    if (layout == "7.1") return {{0, 1}, {6, 7}, {4, 5}, {2}, {3}};
    if (layout == "7.1.2") return {{0, 1}, {6, 7}, {4, 5}, {8, 9}, {2}, {3}};
    if (layout == "7.1.4") return {{0, 1}, {6, 7}, {4, 5}, {8, 9}, {10, 11}, {2}, {3}};
    return {};
}

namespace {

// The reference renderer's ambisonic (ACN, SN3D) decoders to stereo, first to third order: a row for L, then one for R.
// From libiamf's h2m_rdr.c (foa_bs020, soa_bs020, toa_bs020): Copyright (c) 2022, Alliance for Open Media,
// BSD-3-Clause-Clear (LICENSES/BSD-3-Clause-Clear-libiamf.txt).
const float kFoaStereo[2][4] = {{6.23752675e-01f, 5.72103593e-01f, -8.58322813e-07f, 7.40141262e-02f},
                                {6.23763190e-01f, -5.72095695e-01f, 4.66862857e-07f, 7.40415612e-02f}};
const float kSoaStereo[2][9] = {{6.11858651e-01f, 5.61194439e-01f, -8.41955890e-07f, 7.26027883e-02f, 2.46501808e-01f,
                                 2.35064399e-06f, 9.24039966e-02f, -1.44147615e-07f, 1.58528890e-01f},
                                {6.11868965e-01f, -5.61186692e-01f, 4.57960486e-07f, 7.26297001e-02f, -2.46493617e-01f,
                                 1.40872103e-05f, 9.23974685e-02f, 1.73248243e-06f, 1.58547959e-01f}};
const float kToaStereo[2][16] = {{6.10506790e-01f, 5.59954517e-01f, -8.40095644e-07f, 7.24423772e-02f, 2.45957178e-01f,
                                  2.34545040e-06f, 9.21998360e-02f, -1.43829130e-07f, 1.58178631e-01f, 1.05906734e-01f,
                                  -9.21200162e-06f, 1.44451230e-02f, 6.21297703e-06f, 3.96432134e-02f, -1.75258363e-05f,
                                  4.95199472e-02f},
                                 {6.10517081e-01f, -5.59946787e-01f, 4.56948652e-07f, 7.24692296e-02f, -2.45949005e-01f,
                                  1.40560856e-05f, 9.21933224e-02f, 1.72865462e-06f, 1.58197658e-01f, -1.05896072e-01f,
                                  9.84777929e-06f, -1.44662789e-02f, -2.26479586e-05f, 3.96647344e-02f, -1.30420167e-05f,
                                  4.95243016e-02f}};

}  // namespace

void iamfDownmixToStereo(const std::string& layout, const float* in, int frames, float* out) {
    const std::vector<Speaker>& sp = layoutSpeakers(layout);
    if (const int order = ambisonicOrder(layout)) {
        const int k = ambisonicChannels(order);
        const float* l = order == 1 ? kFoaStereo[0] : order == 2 ? kSoaStereo[0] : kToaStereo[0];
        const float* r = order == 1 ? kFoaStereo[1] : order == 2 ? kSoaStereo[1] : kToaStereo[1];
        const int used = std::min(k, 16);  // (higher orders than the third: their first three)
        for (int i = 0; i < frames; ++i) {
            float a = 0, b = 0;
            for (int c = 0; c < used; ++c) {
                const float v = in[size_t(i) * size_t(k) + size_t(c)];
                a += v * l[c];
                b += v * r[c];
            }
            out[size_t(i) * 2] = a;
            out[size_t(i) * 2 + 1] = b;
        }
        return;
    }
    if (sp.size() <= 2) return downmixToStereo(layout, in, frames, out);
    // IAMF's matrices to stereo (as libiamf renders): L and R whole, the centre and every other ear-level speaker at -3 dB
    // (to both sides, or its own), the LFE left out; overhead speakers whole, but the rear pair of four at -3 dB.
    const size_t n = sp.size();
    std::vector<std::pair<float, float>> w(n);
    for (size_t c = 0; c < n; ++c) {
        const std::string& name = sp[c].name;
        const bool left = name[0] == 'L';
        const float g = sp[c].elevation > 0 ? (name == "Ltr" || name == "Rtr" ? 0.70710678f : 1.f)
                        : name == "L" || name == "R" ? 1.f
                                                     : 0.70710678f;
        if (sp[c].lfe) w[c] = {0, 0};
        else if (name == "C") w[c] = {g, g};
        else w[c] = left ? std::pair{g, 0.f} : std::pair{0.f, g};
    }
    for (int i = 0; i < frames; ++i) {
        float l = 0, r = 0;
        for (size_t c = 0; c < n; ++c) {
            const float v = in[size_t(i) * n + c];
            l += v * w[c].first;
            r += v * w[c].second;
        }
        out[size_t(i) * 2] = l;
        out[size_t(i) * 2 + 1] = r;
    }
}

namespace {

// IAMF's channels, as its layers carry them and a demixer recovers them (5.1's front pair is 7.1's: L5 = L7).
enum Ch { L7, R7, Cc, LFE, SL7, SR7, BL7, BR7, HFL, HFR, HBL, HBR, L2, R2, TL, TR, L3, R3, SL5, SR5, HL, HR, kChs };

// A layer's layout: its surround and overhead speakers (stereo 2, 3.1.2 3; 0, 2 or 4 above), its channels in IAMF's
// order (a decoder's), and in Montage's (core/Surround.h) for the same layout.
struct LayerDef {
    int code;
    const char* name;
    int s, t;
    std::vector<int> render, montage;
};
const std::vector<LayerDef>& layerDefs() {
    static const std::vector<LayerDef> d = {
        {1, "stereo", 2, 0, {L2, R2}, {L2, R2}},
        {2, "5.1", 5, 0, {L7, R7, Cc, LFE, SL5, SR5}, {L7, R7, Cc, LFE, SL5, SR5}},
        {3, "5.1.2", 5, 2, {L7, R7, Cc, LFE, SL5, SR5, HL, HR}, {L7, R7, Cc, LFE, SL5, SR5, HL, HR}},
        {4, "5.1.4", 5, 4, {L7, R7, Cc, LFE, SL5, SR5, HFL, HFR, HBL, HBR}, {L7, R7, Cc, LFE, SL5, SR5, HFL, HFR, HBL, HBR}},
        {5, "7.1", 7, 0, {L7, R7, Cc, LFE, SL7, SR7, BL7, BR7}, {L7, R7, Cc, LFE, BL7, BR7, SL7, SR7}},
        {6, "7.1.2", 7, 2, {L7, R7, Cc, LFE, SL7, SR7, BL7, BR7, HL, HR}, {L7, R7, Cc, LFE, BL7, BR7, SL7, SR7, HL, HR}},
        {7, "7.1.4", 7, 4, {L7, R7, Cc, LFE, SL7, SR7, BL7, BR7, HFL, HFR, HBL, HBR}, {L7, R7, Cc, LFE, BL7, BR7, SL7, SR7, HFL, HFR, HBL, HBR}},
        {8, "3.1.2", 3, 2, {L3, R3, Cc, LFE, TL, TR}, {L3, R3, Cc, LFE, TL, TR}},
    };
    return d;
}
const LayerDef* layerDef(int code) {
    for (const LayerDef& d : layerDefs())
        if (d.code == code) return &d;
    return nullptr;
}
const LayerDef* layerDef(const std::string& name) {
    for (const LayerDef& d : layerDefs())
        if (name == d.name) return &d;
    return nullptr;
}

// A layer of a scalable bed as written: its substreams (each one channel, or a coupled pair) and the output gain on
// the downmixed channels it carries (flags as IAMF's output_gain_flag: L, R, Ls, Rs, Ltf, Rtf from the top of six).
struct LayerPlan {
    const LayerDef* def = nullptr;
    std::vector<std::vector<int>> subs;
    int coupled = 0;
    int gainFlags = 0;
    double gainDb = 0;
};

// The substreams a layer adds to the one below (the first: all its channels), in IAMF's order: coupled pairs first
// (the front, side, back pairs, then the overhead ones), then the centre and the LFE.
std::vector<std::vector<int>> newSubstreams(const LayerDef* below, const LayerDef& d) {
    std::vector<std::vector<int>> out;
    if (!below) {
        out.push_back({d.render[0], d.render[1]});
        for (size_t i = 4; i + 1 < d.render.size(); i += 2) out.push_back({d.render[i], d.render[i + 1]});
        if (d.render.size() > 2) out.push_back({Cc}), out.push_back({LFE});
        return out;
    }
    const int s1 = below->s, s2 = d.s, t1 = below->t, t2 = d.t;
    if (s1 < 5 && s2 >= 5) out.push_back({L7, R7});
    if (s1 < 7 && s2 >= 7) out.push_back({SL7, SR7});
    if (t2 != t1 && t2 == 4) out.push_back({HFL, HFR});
    if (t2 - t1 == 4) out.push_back({HBL, HBR});
    else if (!t1 && t2 - t1 == 2) out.push_back(s2 < 5 ? std::vector<int>{TL, TR} : std::vector<int>{HL, HR});
    if (s1 < 3 && s2 >= 3) out.push_back({Cc}), out.push_back({LFE});
    return out;
}

bool planLayers(const std::vector<std::string>& lower, const std::string& top, std::vector<LayerPlan>& plan, std::string* why) {
    auto fail = [&](const std::string& w) {
        if (why) *why = w;
        return false;
    };
    plan.clear();
    std::vector<std::string> names = lower;
    names.push_back(top);
    const LayerDef* below = nullptr;
    for (size_t i = 0; i < names.size(); ++i) {
        const LayerDef* d = layerDef(names[i]);
        if (!d || (i + 1 == names.size() && d->code == 8)) return fail("IAMF has no layer for " + names[i]);
        if (below && (d->s < below->s || d->t < below->t || (d->s == below->s && d->t == below->t)))
            return fail(names[i] + " cannot sit above " + below->name + ": each layer needs at least the speakers of the one below");
        if (d->code == 8 && (!below || below->code != 1)) return fail("A 3.1.2 layer goes directly above a stereo one");
        LayerPlan l;
        l.def = d;
        l.subs = newSubstreams(below, *d);
        for (const auto& sub : l.subs) l.coupled += sub.size() == 2;
        plan.push_back(l);
        below = d;
    }
    return true;
}

// Each lower layout's channels from the top layout's, as IAMF downmixes them: 7.1's sides and backs into 5.1's
// surrounds, those into 3.1.2's front pair, that and the centre into stereo; four overhead speakers into two, and the
// surrounds weighted by w into 3.1.2's overhead pair.
void deriveChannels(float* v, int s, int t, const IamfDemixFactors& f, float w) {
    const float a = float(f.alpha), b = float(f.beta), g = float(f.gamma), d = float(f.delta);
    if (s == 7) v[SL5] = a * v[SL7] + b * v[BL7], v[SR5] = a * v[SR7] + b * v[BR7];
    if (s >= 5) v[L3] = v[L7] + d * v[SL5], v[R3] = v[R7] + d * v[SR5];
    if (s >= 3) v[L2] = v[L3] + 0.707f * v[Cc], v[R2] = v[R3] + 0.707f * v[Cc];
    if (t == 4) v[HL] = v[HFL] + g * v[HBL], v[HR] = v[HFR] + g * v[HBR];
    if (t >= 2 && s >= 5) v[TL] = v[HL] + w * d * v[SL5], v[TR] = v[HR] + w * d * v[SR5];
}

// The other way, as a decoder recovers the channels a layer does not carry from those it and the layers below do.
void demixChannels(float* v, std::array<bool, kChs>& has, const IamfDemixFactors& f, float w) {
    const float a = float(f.alpha), b = float(f.beta), g = float(f.gamma), d = float(f.delta);
    if (!has[L3] && has[L2] && has[Cc]) v[L3] = v[L2] - 0.707f * v[Cc], v[R3] = v[R2] - 0.707f * v[Cc], has[L3] = has[R3] = true;
    if (!has[SL5] && has[L3] && has[L7]) v[SL5] = (v[L3] - v[L7]) / d, v[SR5] = (v[R3] - v[R7]) / d, has[SL5] = has[SR5] = true;
    if (!has[BL7] && has[SL5] && has[SL7]) v[BL7] = (v[SL5] - a * v[SL7]) / b, v[BR7] = (v[SR5] - a * v[SR7]) / b, has[BL7] = has[BR7] = true;
    if (!has[HL] && has[TL] && has[SL5]) v[HL] = v[TL] - d * w * v[SL5], v[HR] = v[TR] - d * w * v[SR5], has[HL] = has[HR] = true;
    if (!has[HBL] && has[HL] && has[HFL]) v[HBL] = (v[HL] - v[HFL]) / g, v[HBR] = (v[HR] - v[HFR]) / g, has[HBL] = has[HBR] = true;
}

// The overhead weight w by its index (IAMF's table), the index moving a step a frame by the mode, from 0 to 10.
float weightOf(int index) {
    static const float table[11] = {0.0f, 0.0179f, 0.0391f, 0.0658f, 0.1038f, 0.25f, 0.3962f, 0.4342f, 0.4609f, 0.4821f, 0.5f};
    return table[std::clamp(index, 0, 10)];
}

// Which of a layer's channels its output gain flags name (L, R, Ls, Rs, Ltf, Rtf from the top bit of six).
int outputGainChannel(const LayerDef& d, int bit) {
    switch (bit) {
        case 5: return d.code == 1 ? L2 : d.code == 8 ? L3 : -1;
        case 4: return d.code == 1 ? R2 : d.code == 8 ? R3 : -1;
        case 3: return d.s == 5 ? SL5 : -1;
        case 2: return d.s == 5 ? SR5 : -1;
        case 1: return d.s < 5 ? TL : HL;
        case 0: return d.s < 5 ? TR : HR;
        default: return -1;
    }
}

}  // namespace

bool iamfDemixFactors(int mode, IamfDemixFactors& out) {
    static const IamfDemixFactors modes[7] = {{1, 1, 0.707, 0.707, -1}, {0.707, 0.707, 0.707, 0.707, -1}, {1, 0.866, 0.866, 0.866, -1}, {},
                                              {1, 1, 0.707, 0.707, 1},  {0.707, 0.707, 0.707, 0.707, 1},  {1, 0.866, 0.866, 0.866, 1}};
    if (mode < 0 || mode > 6 || mode == 3) return false;
    out = modes[mode];
    return true;
}

bool iamfLayersValid(const std::vector<std::string>& layers, const std::string& top, std::string* why) {
    std::vector<LayerPlan> plan;
    return planLayers(layers, top, plan, why);
}

std::string iamfLayoutName(int loudspeakerLayout) {
    const LayerDef* d = layerDef(loudspeakerLayout);
    return d ? d->name : std::string();
}

namespace {

// Big-endian and LEB128 reading over a byte range; reading past the end gives zeros and marks it bad.
struct Reader {
    const uint8_t* p;
    const uint8_t* end;
    bool bad = false;
    bool more() const { return p < end; }
    uint32_t u8() {
        if (p >= end) return bad = true, 0;
        return *p++;
    }
    uint32_t u16() {
        const uint32_t hi = u8();
        return hi << 8 | u8();
    }
    uint32_t u32() {
        const uint32_t hi = u16();
        return hi << 16 | u16();
    }
    uint64_t u64() {
        const uint64_t hi = u32();
        return hi << 32 | u32();
    }
    uint64_t leb() {
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) {
            const uint32_t b = u8();
            v |= uint64_t(b & 0x7f) << (7 * i);
            if (!(b & 0x80)) break;
        }
        return v;
    }
    std::string str() {
        std::string s;
        while (more() && *p) s += char(*p++);
        u8();
        return s;
    }
    void skip(uint64_t n) { p = n > uint64_t(end - p) ? (bad = true, end) : p + n; }
    static Reader of(const QByteArray& b) {
        return {reinterpret_cast<const uint8_t*>(b.constData()), reinterpret_cast<const uint8_t*>(b.constData()) + b.size()};
    }
    static Reader of(QByteArray&&) = delete;  // (it would read a temporary that is gone)
};

// An MP4's track as its boxes say: what it is, its first sample entry, its timing and edit, and where each sample is.
struct Mp4Track {
    uint32_t id = 0;
    int width = 0, height = 0;  // the track header's (0 for sound)
    QByteArray handler;
    QByteArray trak;   // the whole box (when asked for)
    QByteArray entry;  // the first sample entry, its header included
    uint32_t timescale = 0;
    uint64_t mediaDuration = 0;
    bool edited = false;
    int64_t editMediaTime = 0;
    uint64_t editDuration = 0;  // in the movie's timescale: the edits that play the media
    std::vector<uint64_t> offsets;
    std::vector<uint32_t> sizes;
    std::vector<int64_t> dts;  // in the media's timescale
};
struct Mp4File {
    uint32_t timescale = 0;
    uint64_t duration = 0;
    std::vector<Mp4Track> tracks;
};

bool readMp4(QFile& f, Mp4File& out, bool keepTraks, std::string& error) {
    out = Mp4File();
    auto fail = [&](const std::string& why) { return (error = why, false); };
    const qint64 fileSize = f.size();
    // The tables of the track being read, turned into samples at its end.
    std::vector<std::pair<uint32_t, uint32_t>> stts;
    std::vector<std::array<uint32_t, 2>> stsc;
    std::vector<uint64_t> chunks;
    std::vector<uint32_t> sizes;
    Mp4Track cur;
    // (a box's payload read whole, as long as it is no larger than a sample table needs)
    auto payload = [&](qint64 at, qint64 n, QByteArray& b) {
        if (n < 0 || n > (qint64(256) << 20) || !f.seek(at)) return false;
        b = f.read(n);
        return b.size() == n;
    };
    std::function<bool(qint64, qint64, int)> walk = [&](qint64 from, qint64 to, int depth) -> bool {
        if (depth > 10) return fail("An MP4 nested too deep");
        for (qint64 at = from; at + 8 <= to;) {
            if (!f.seek(at)) return fail("A damaged MP4");
            const QByteArray h = f.read(16);
            if (h.size() < 8) return fail("A damaged MP4");
            Reader r = Reader::of(h);
            uint64_t size = r.u32();
            const QByteArray type = h.mid(4, 4);
            qint64 body = at + 8;
            if (size == 1) {
                r.skip(4);
                size = r.u64();
                body += 8;
            } else if (size == 0) {
                size = uint64_t(to - at);
            }
            if (size < uint64_t(body - at) || size > uint64_t(to - at)) return fail("A damaged MP4 (a box past its end)");
            const qint64 next = at + qint64(size);
            const qint64 n = next - body;
            QByteArray b;
            if (type == "moov" || type == "mdia" || type == "minf" || type == "stbl" || type == "edts" || type == "dinf") {
                if (!walk(body, next, depth + 1)) return false;
            } else if (type == "trak") {
                cur = Mp4Track();
                stts.clear(), stsc.clear(), chunks.clear(), sizes.clear();
                if (keepTraks && !payload(at, qint64(size), cur.trak)) return fail("A damaged MP4 (a track box)");
                if (!walk(body, next, depth + 1)) return false;
                // Each sample's place: the chunks' offsets, each chunk's count from the sample-to-chunk runs.
                const size_t count = sizes.size();
                cur.offsets.reserve(count);
                // (the runs in order of their first chunks, as the format has them, followed along the chunks once: not
                // every run looked through for every chunk, a trillion steps from a crafted file)
                for (size_t j = 1; j < stsc.size(); ++j)
                    if (stsc[j][0] <= stsc[j - 1][0]) return fail("A damaged MP4 (stsc out of order)");
                size_t k = 0, run = 0;
                for (size_t c = 0; c < chunks.size() && k < count; ++c) {
                    while (run < stsc.size() && stsc[run][0] <= c + 1) ++run;
                    const uint32_t per = run ? stsc[run - 1][1] : 0;
                    uint64_t at2 = chunks[c];
                    for (uint32_t i = 0; i < per && k < count; ++i, ++k) {
                        cur.offsets.push_back(at2);
                        at2 += sizes[k];
                    }
                }
                if (cur.offsets.size() != count) return fail("A damaged MP4 (its sample tables disagree)");
                for (size_t i = 0; i < count; ++i)
                    if (cur.offsets[i] + sizes[i] > uint64_t(fileSize)) return fail("A damaged MP4 (a sample past the end)");
                cur.sizes = sizes;
                cur.dts.reserve(count);
                int64_t t = 0;
                for (const auto& [c, d] : stts)
                    for (uint32_t i = 0; i < c && cur.dts.size() < count; ++i) cur.dts.push_back(t), t += d;
                while (cur.dts.size() < count) cur.dts.push_back(t);
                if (out.tracks.size() >= 64) return fail("An MP4 with too many tracks");
                out.tracks.push_back(std::move(cur));
            } else if (type == "mvhd" || type == "tkhd" || type == "mdhd") {
                if (!payload(body, std::min<qint64>(n, 120), b)) return fail("A damaged MP4");
                Reader q = Reader::of(b);
                const int v = int(q.u8());
                q.skip(3);
                q.skip(v ? 16 : 8);
                if (type == "tkhd") {
                    cur.id = q.u32();
                    q.skip(4 + (v ? 8 : 4) + 8 + 4 + 4 + 36);
                    cur.width = int(q.u32() >> 16), cur.height = int(q.u32() >> 16);
                } else {
                    const uint32_t scale = q.u32();
                    const uint64_t dur = v ? q.u64() : q.u32();
                    if (type == "mvhd") out.timescale = scale, out.duration = dur;
                    else cur.timescale = scale, cur.mediaDuration = dur;
                }
            } else if (type == "hdlr") {
                if (!payload(body, std::min<qint64>(n, 12), b)) return fail("A damaged MP4");
                cur.handler = b.mid(8, 4);
            } else if (type == "elst") {
                if (!payload(body, n, b)) return fail("A damaged MP4");
                Reader q = Reader::of(b);
                const int v = int(q.u8());
                q.skip(3);
                const uint32_t entries = q.u32();
                for (uint32_t i = 0; i < entries && !q.bad; ++i) {
                    const uint64_t dur = v ? q.u64() : q.u32();
                    const int64_t mt = v ? int64_t(q.u64()) : int64_t(int32_t(q.u32()));
                    q.u32();
                    if (mt >= 0) {
                        if (!cur.edited) cur.editMediaTime = mt;
                        cur.edited = true;
                        cur.editDuration += dur;
                    }
                }
            } else if (type == "stsd") {
                if (!payload(body, std::min<qint64>(n, 1 << 20), b)) return fail("A damaged MP4");
                Reader q = Reader::of(b);
                q.skip(8);
                const uint32_t len = q.u32();
                if (len >= 8 && 8 + qint64(len) <= b.size()) cur.entry = b.mid(8, int(len));
            } else if (type == "stts") {
                if (!payload(body, n, b)) return fail("A damaged MP4");
                Reader q = Reader::of(b);
                q.skip(4);
                const uint32_t entries = q.u32();
                if (uint64_t(entries) * 8 > uint64_t(b.size())) return fail("A damaged MP4 (stts)");
                for (uint32_t i = 0; i < entries; ++i) {
                    const uint32_t c = q.u32();
                    stts.push_back({c, q.u32()});
                }
            } else if (type == "stsc") {
                if (!payload(body, n, b)) return fail("A damaged MP4");
                Reader q = Reader::of(b);
                q.skip(4);
                const uint32_t entries = q.u32();
                if (uint64_t(entries) * 12 > uint64_t(b.size())) return fail("A damaged MP4 (stsc)");
                for (uint32_t i = 0; i < entries; ++i) {
                    const uint32_t first = q.u32(), per = q.u32();
                    q.u32();
                    stsc.push_back({first, per});
                }
            } else if (type == "stsz") {
                if (!payload(body, n, b)) return fail("A damaged MP4");
                Reader q = Reader::of(b);
                q.skip(4);
                const uint32_t fixed = q.u32(), count = q.u32();
                if (count > (1u << 26) || (!fixed && uint64_t(count) * 4 + 12 > uint64_t(b.size()))) return fail("A damaged MP4 (stsz)");
                sizes.reserve(count);
                for (uint32_t i = 0; i < count; ++i) sizes.push_back(fixed ? fixed : q.u32());
            } else if (type == "stco" || type == "co64") {
                if (!payload(body, n, b)) return fail("A damaged MP4");
                Reader q = Reader::of(b);
                q.skip(4);
                const uint32_t count = q.u32();
                if (uint64_t(count) * (type == "co64" ? 8 : 4) + 8 > uint64_t(b.size())) return fail("A damaged MP4 (chunk offsets)");
                for (uint32_t i = 0; i < count; ++i) chunks.push_back(type == "co64" ? q.u64() : q.u32());
            }
            at = next;
        }
        return true;
    };
    if (!walk(0, fileSize, 0)) return false;
    return true;
}

// A box rebuilt with its sample table's chunk boxes (stsc, stco or co64) replaced by `chunkBoxes`.
QByteArray withChunks(const QByteArray& b, const QByteArray& chunkBoxes) {
    Reader r = Reader::of(b);
    const QByteArray type = b.mid(4, 4);
    const int head = r.u32() == 1 ? 16 : 8;
    if (type != "trak" && type != "mdia" && type != "minf" && type != "stbl") return b;
    QByteArray body;
    for (int at = head; at + 8 <= b.size();) {
        Reader c{reinterpret_cast<const uint8_t*>(b.constData()) + at, reinterpret_cast<const uint8_t*>(b.constData()) + b.size()};
        uint64_t n = c.u32();
        if (n == 1) n = (c.skip(4), c.u64());
        if (n < 8 || n > uint64_t(b.size() - at)) break;
        const QByteArray child = b.mid(at, int(n));
        const QByteArray t = child.mid(4, 4);
        if (!(type == "stbl" && (t == "stsc" || t == "stco" || t == "co64"))) body += withChunks(child, chunkBoxes);
        at += int(n);
    }
    if (type == "stbl") body += chunkBoxes;
    return box(type.constData(), body);
}

// The sample-to-chunk and chunk offset boxes for chunks of these sizes at these offsets (64-bit ones past 4 GB).
QByteArray chunkTables(const std::vector<std::pair<uint64_t, uint32_t>>& chunks, bool wide) {
    QByteArray stsc, offsets;
    uint32_t runs = 0;
    put32(stsc, 0);
    for (size_t i = 0; i < chunks.size(); ++i)
        if (i == 0 || chunks[i].second != chunks[i - 1].second) {
            put32(stsc, uint32_t(i + 1)), put32(stsc, chunks[i].second), put32(stsc, 1);
            ++runs;
        }
    set32(stsc, 0, runs);
    put32(offsets, uint32_t(chunks.size()));
    for (const auto& c : chunks) wide ? put64(offsets, c.first) : put32(offsets, uint32_t(c.first));
    return fullBox("stsc", 0, 0, stsc) + fullBox(wide ? "co64" : "stco", 0, 0, offsets);
}

}  // namespace

bool exportIamf(const Project& p, const Sequence& s, const IamfSettings& settings, const std::string& path,
                IamfResult* result, const std::function<bool(double)>& progress, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    std::string layout = std::find(audioLayouts().begin(), audioLayouts().end(), s.audioLayout) != audioLayouts().end()
                             ? s.audioLayout
                             : std::string("stereo");
    // A field of fourth or fifth order goes out as its first three orders: IAMF's reference renderer (whose stereo
    // decoders the loudness here is measured through) goes to third order.
    if (ambisonicOrder(layout) > 3) layout = "ambix3";
    const bool scene = ambisonicOrder(layout) > 0;
    const std::string& codec = settings.codec;
    if (codec != "flac" && codec != "lpcm" && codec != "opus" && codec != "aac")
        return fail("IAMF here is FLAC, PCM, Opus or AAC (\"flac\", \"lpcm\", \"opus\", \"aac\")");
    const bool lossy = codec == "opus" || codec == "aac";
    int bitrate = settings.bitrate > 0 ? settings.bitrate : codec == "opus" ? 64000 : 96000;
    bitrate = codec == "opus" ? std::clamp(bitrate, 6000, 256000) : std::clamp(bitrate, 16000, 320000);
    IamfDemixFactors factors;
    if (!iamfDemixFactors(settings.demixMode, factors)) return fail("A demixing mode is 0, 1, 2, 4, 5 or 6");
    // The overhead weight's index starts at 0 before the first temporal unit and moves a step each unit (a parameter
    // block in every one) the way the mode says, to 10 for modes 4 to 6 (IAMF 7.2.2): the downmix here follows it unit
    // by unit, as a decoder will demix. (The default written is that start, so a decoder starting from it agrees.)
    const int defaultW = 0;
    auto weightAt = [&](int64_t unit) { return weightOf(int(std::clamp<int64_t>((unit + 1) * factors.wStep, 0, 10))); };
    const float w = weightOf(factors.wStep < 0 ? 0 : 10);  // (the most the weight comes to: what the output gain allows for)

    // The substreams: a scene's components; a bed's layers, each adding its channels.
    std::vector<LayerPlan> plan;
    std::vector<std::vector<int>> subs;  // scene: components; bed: IAMF channels (Ch)
    std::vector<size_t> subLayer;        // the layer each substream belongs to
    if (scene) {
        if (!settings.layers.empty()) return fail("An ambisonic scene has no layers");
        for (int c = 0; c < ambisonicChannels(ambisonicOrder(layout)); ++c) subs.push_back({c}), subLayer.push_back(0);
    } else {
        std::string why;
        if (!planLayers(settings.layers, layout, plan, &why)) return fail(why);
        for (size_t l = 0; l < plan.size(); ++l)
            for (const auto& sub : plan[l].subs) subs.push_back(sub), subLayer.push_back(l);
    }
    if (subs.empty()) return fail("IAMF has no layout for " + layout);
    const bool scalable = plan.size() > 1;
    const LayerDef* top = scene ? nullptr : plan.back().def;
    const int channels = layoutChannels(layout);
    int coupled = 0;
    for (const auto& sub : subs) coupled += sub.size() == 2;

    // A downmixed channel a layer carries is turned down so it cannot clip, and the layer's output gain turns it back
    // up: by as much as the channels mixed into it could add to (as Q7.8 dB, as a decoder reads it).
    std::array<float, kChs> gainOf;
    gainOf.fill(1.f);
    if (scalable) {
        std::array<double, kChs> norm{};
        for (size_t i = 0; i < top->render.size(); ++i) {
            float v[kChs] = {};
            v[top->render[i]] = 1;
            deriveChannels(v, top->s, top->t, factors, w);
            for (int c = 0; c < kChs; ++c) norm[size_t(c)] += std::fabs(double(v[c]));
        }
        for (size_t l = 0; l + 1 < plan.size(); ++l) {
            double most = 1;
            for (int bit = 5; bit >= 0; --bit) {
                const int ch = outputGainChannel(*plan[l].def, bit);
                bool carried = false;
                for (const auto& sub : plan[l].subs) carried = carried || std::find(sub.begin(), sub.end(), ch) != sub.end();
                if (ch < 0 || !carried || norm[size_t(ch)] <= 1 + 1e-6) continue;
                plan[l].gainFlags |= 1 << bit;
                most = std::max(most, norm[size_t(ch)]);
            }
            if (!plan[l].gainFlags) continue;
            plan[l].gainDb = std::ceil(20 * std::log10(most) * 256) / 256;
            const float g = float(std::pow(10.0, -plan[l].gainDb / 20));
            for (int bit = 5; bit >= 0; --bit)
                if (plan[l].gainFlags & (1 << bit)) gainOf[size_t(outputGainChannel(*plan[l].def, bit))] = g;
        }
    }

    std::vector<std::unique_ptr<SubstreamEncoder>> enc;
    for (const auto& sub : subs) {
        enc.push_back(std::make_unique<SubstreamEncoder>(codec, int(sub.size()), bitrate));
        std::string why;
        if (!enc.back()->open(why)) return fail(why);
    }
    const int frameSize = enc.front()->frameSize();
    const int delay = enc.front()->delay();

    FrameTime first = 0, end = s.duration();
    if (settings.inOut && s.inPoint >= 0 && s.outPoint >= s.inPoint) first = s.inPoint, end = s.outPoint + 1;
    if (end <= first) return fail("The sequence is empty");
    const double fps = s.fpsValue();
    const int64_t firstSample = int64_t(std::llround(double(first) * kRate / fps));
    const int64_t total = int64_t(std::llround(double(end - first) * kRate / fps));
    const int inputFrames = int((total + frameSize - 1) / frameSize);
    // The codec's delay before the sound and the padding after it are trimmed by the temporal units they fall in.
    const int frames = int((total + delay + frameSize - 1) / frameSize);
    auto trimStartOf = [&](int k) { return uint32_t(std::clamp<int64_t>(int64_t(delay) - int64_t(k) * frameSize, 0, frameSize)); };
    const uint32_t trimEnd = uint32_t(int64_t(frames) * frameSize - total - delay);

    const QString qpath = QString::fromStdString(path);
    const bool bare = QFileInfo(qpath).suffix().compare(QStringLiteral("iamf"), Qt::CaseInsensitive) == 0;
    if (bare && settings.picture) return fail("A picture goes beside IAMF in an MP4, not in the bare stream");
    const double soundShare = settings.picture ? 0.15 : 1.0;

    // The picture first, alone, into a file beside the output; its samples are copied in among the sound's.
    struct Picture {
        QString path;
        QFile file;
        Mp4File mp4;
        const Mp4Track* track = nullptr;
        size_t next = 0;  // the next sample to copy
        ~Picture() {
            if (file.isOpen()) file.close();
            if (!path.isEmpty()) QFile::remove(path);
        }
    } pic;
    if (settings.picture) {
        static const std::set<std::string> mp4Codecs = {"libx264", "libx265", "hw_h264", "hw_hevc", "libsvtav1", "libaom-av1", "libvpx-vp9"};
        if (!mp4Codecs.count(settings.video.videoCodec))
            return fail("The picture beside IAMF is H.264, H.265, AV1 or VP9, not " + settings.video.videoCodec);
        ExportSettings v = settings.video;
        pic.path = qpath + QStringLiteral(".picture.mp4");
        v.path = pic.path.toStdString();
        v.audioCodec = "none";
        v.in = first;
        v.out = end;
        std::atomic<bool> cancel{false};
        std::string why;
        const bool done = exportSequence(p, s, v, [&](double f, FrameTime) {
            if (progress && !progress(f * (1 - soundShare))) cancel = true;
        }, &cancel, &why);
        if (cancel) return fail("Stopped");
        if (!done) return fail("The picture was not written: " + why);
        pic.file.setFileName(pic.path);
        if (!pic.file.open(QIODevice::ReadOnly) || !readMp4(pic.file, pic.mp4, true, why)) return fail("The picture cannot be read back: " + why);
        for (const Mp4Track& t : pic.mp4.tracks)
            if (!pic.track && t.handler == "vide" && !t.sizes.empty()) pic.track = &t;
        if (!pic.track || !pic.mp4.timescale) return fail("The picture's file has no pictures");
    }

    QFile f(qpath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return fail("Cannot write " + path);
    bool finished = false;
    struct Cleanup {
        QFile& f;
        bool& finished;
        ~Cleanup() {
            if (!finished) {
                f.close();
                f.remove();
            }
        }
    } cleanup{f, finished};
    // An MP4: the frames into its mdat (its size set at the end), its moov after. The bare stream: the
    // frames after the descriptors, which need the loudness, so they are written at the end and the frames moved up.
    qint64 mdatAt = 0;
    if (!bare) {
        QByteArray ftyp;
        ftyp.append("mp42", 4);
        put32(ftyp, 0);
        ftyp.append("iamfiso6mp42mp41", 16);
        QByteArray head = box("ftyp", ftyp);
        // (A free box then the mdat's 32-bit header: the 16 bytes become a 64-bit mdat header past 4 GB.)
        mdatAt = head.size();
        put32(head, 8);
        head.append("free", 4);
        put32(head, 0);
        head.append("mdat", 4);
        if (f.write(head) != head.size()) return fail("Cannot write " + path);
    }
    // The sound's samples (temporal units) and both tracks' chunks, a second of each in turn.
    std::vector<uint32_t> sampleSizes;
    sampleSizes.reserve(size_t(frames));
    std::vector<std::pair<uint64_t, uint32_t>> soundChunks, pictureChunks;
    QByteArray pending;
    uint32_t pendingUnits = 0;
    const uint32_t unitsPerChunk = uint32_t(std::max(1, kRate / frameSize));
    std::string why;
    auto flushChunk = [&](bool last) -> bool {
        if (bare) return f.write(pending) == pending.size() && (pending.clear(), pendingUnits = 0, true);
        // The pictures up to the end of this second of sound, then the sound.
        if (pic.track) {
            const double until = last ? 1e300 : double(int64_t(sampleSizes.size()) * frameSize - delay) / kRate;
            const qint64 at = f.pos();
            uint32_t count = 0;
            while (pic.next < pic.track->sizes.size() && double(pic.track->dts[pic.next]) / pic.track->timescale < until) {
                if (!pic.file.seek(qint64(pic.track->offsets[pic.next]))) return false;
                const QByteArray sample = pic.file.read(pic.track->sizes[pic.next]);
                if (sample.size() != qint64(pic.track->sizes[pic.next]) || f.write(sample) != sample.size()) return false;
                ++pic.next, ++count;
            }
            if (count) pictureChunks.push_back({uint64_t(at), count});
        }
        if (pendingUnits) {
            soundChunks.push_back({uint64_t(f.pos()), pendingUnits});
            if (f.write(pending) != pending.size()) return false;
        }
        pending.clear();
        pendingUnits = 0;
        return true;
    };
    int written = 0;
    auto writeUnits = [&](bool last) -> bool {
        // A temporal unit once every substream has its frame: the demixing parameter block, then the frames.
        while (written < frames && std::all_of(enc.begin(), enc.end(), [](const auto& e) { return e->ready(); })) {
            QByteArray unit;
            if (scalable) {
                QByteArray pb;
                putLeb(pb, kDemixParameterId);
                put8(pb, unsigned(settings.demixMode) << 5);
                unit += obu(kParameterBlock, pb);
            }
            const uint32_t te = written == frames - 1 ? trimEnd : 0, ts = trimStartOf(written);
            for (size_t k = 0; k < enc.size(); ++k) unit += obu(kAudioFrameId0 + int(k), enc[k]->take(), te, ts);
            pending += unit;
            ++pendingUnits;
            sampleSizes.push_back(uint32_t(unit.size()));
            ++written;
            if (pendingUnits >= unitsPerChunk && !flushChunk(false)) return false;
        }
        if (!last) return true;
        return written == frames && flushChunk(true);
    };

    Sequence mixSeq = s;
    mixSeq.sampleRate = kRate;
    mixSeq.audioLayout = layout;
    AudioMixer mixer;
    // Loudness as each layer plays (a single layout: as heard in it), and in stereo as IAMF renders it when no layer is
    // stereo (a field: in stereo alone).
    struct Meter {
        std::string layout;
        std::vector<int> chans;  // Ch, in Montage's order for the layout (3.1.2: L R C LFE Ltf Rtf)
        std::vector<double> weights;
        std::unique_ptr<LoudnessMeter> meter;
        double peak = 0;
        std::vector<float> buf;
    };
    std::vector<Meter> meters;  // the top layer first, down to the lowest
    if (!scene)
        for (size_t l = plan.size(); l-- > 0;) {
            const LayerDef& d = *plan[l].def;
            if (d.code == 1 && plan.size() == 1) break;  // (a stereo sequence: its stereo is measured below)
            Meter m;
            m.layout = d.name;
            m.chans = d.montage;
            if (d.code == 8) m.weights = {1, 1, 1, 0, 1, 1};
            else
                for (const Speaker& sp : layoutSpeakers(m.layout)) m.weights.push_back(sp.loudnessWeight);
            m.meter = std::make_unique<LoudnessMeter>(kRate);
            m.buf.resize(size_t(frameSize) * m.chans.size());
            meters.push_back(std::move(m));
        }
    const bool stereoLayer = std::any_of(meters.begin(), meters.end(), [](const Meter& m) { return m.layout == "stereo"; });
    LoudnessMeter stereoMeter(kRate);
    double stereoPeak = 0;
    std::vector<float> mix(size_t(frameSize) * size_t(channels)), stereo(size_t(frameSize) * 2);
    std::vector<std::vector<float>> subPcm(subs.size());
    for (size_t k = 0; k < subs.size(); ++k) subPcm[k].resize(size_t(frameSize) * subs[k].size());
    for (int fr = 0; fr < inputFrames; ++fr) {
        const int64_t done = int64_t(fr) * frameSize;
        const int n = int(std::min<int64_t>(frameSize, total - done));
        std::fill(mix.begin(), mix.end(), 0.f);
        if (channels > 2) mixer.mixLayout(p, mixSeq, firstSample + done, n, mix.data());
        else mixer.mix(p, mixSeq, firstSample + done, n, mix.data());
        if (!stereoLayer) {
            iamfDownmixToStereo(layout, mix.data(), n, stereo.data());
            stereoMeter.add(stereo.data(), n);
            for (int i = 0; i < n * 2; ++i) stereoPeak = std::max(stereoPeak, double(std::fabs(stereo[size_t(i)])));
        }
        if (scene) {
            for (size_t k = 0; k < subs.size(); ++k)
                for (int i = 0; i < frameSize; ++i) subPcm[k][size_t(i)] = mix[size_t(i) * size_t(channels) + size_t(subs[k][0])];
        } else {
            float v[kChs] = {};
            for (int i = 0; i < frameSize; ++i) {
                for (size_t c = 0; c < top->montage.size(); ++c) v[top->montage[c]] = mix[size_t(i) * size_t(channels) + c];
                // (each sample with the weight of the temporal unit the codec's delay puts it in)
                deriveChannels(v, top->s, top->t, factors, weightAt((done + i + delay) / frameSize));
                for (size_t k = 0; k < subs.size(); ++k)
                    for (size_t c = 0; c < subs[k].size(); ++c) subPcm[k][size_t(i) * subs[k].size() + c] = v[subs[k][c]] * gainOf[size_t(subs[k][c])];
                if (i < n)
                    for (Meter& m : meters)
                        for (size_t c = 0; c < m.chans.size(); ++c) {
                            const float x = v[m.chans[c]];
                            m.buf[size_t(i) * m.chans.size() + c] = x;
                            m.peak = std::max(m.peak, double(std::fabs(x)));
                        }
            }
            for (Meter& m : meters) m.meter->addChannels(m.buf.data(), n, int(m.chans.size()), m.weights.data());
        }
        for (size_t k = 0; k < subs.size(); ++k)
            if (!enc[k]->encode(subPcm[k].data(), why)) return fail(why);
        if (!writeUnits(false)) return fail("Cannot write " + path + " (is the disk full?)");
        if (progress && fr % 10 == 0 && !progress(1 - soundShare + soundShare * double(fr) / double(inputFrames))) return fail("Stopped");
    }
    for (auto& e : enc)
        if (!e->finish(why)) return fail(why);
    if (!writeUnits(true)) return fail(written < frames ? "The encoder lost frames" : "Cannot write " + path + " (is the disk full?)");

    // The descriptors: the sequence header, the codec config, the audio element, the mix presentation.
    std::vector<IamfLoudness> loudness;
    auto measured = [](const std::string& name, const LoudnessResult& r, double peak) {
        IamfLoudness l;
        l.layout = name;
        l.integrated = r.valid ? r.integrated : -128;
        l.truePeak = r.valid ? r.truePeakDb : 20 * std::log10(std::max(peak, 1e-7));
        l.digitalPeak = 20 * std::log10(std::max(peak, 1e-7));
        return l;
    };
    for (const Meter& m : meters) loudness.push_back(measured(m.layout, m.meter->result(), m.peak));
    if (!stereoLayer) loudness.push_back(measured("stereo", stereoMeter.result(), stereoPeak));

    QByteArray config;
    {
        QByteArray sh;
        sh.append("iamf", 4);
        put8(sh, 0);  // simple profile
        put8(sh, 0);
        config += obu(kSequenceHeader, sh);
    }
    {
        QByteArray cc;
        putLeb(cc, 0);  // codec_config_id
        cc.append(codec == "flac" ? "fLaC" : codec == "lpcm" ? "ipcm" : codec == "opus" ? "Opus" : "mp4a", 4);
        putLeb(cc, uint64_t(frameSize));
        // audio_roll_distance: the frames before one a decoder must have decoded (Opus: 80 ms, AAC: one)
        put16(cc, uint16_t(int16_t(codec == "opus" ? -4 : codec == "aac" ? -1 : 0)));
        if (codec == "flac") {
            // A METADATA_BLOCK_HEADER (the last) and STREAMINFO: block sizes, 48 kHz, 24 bits; sizes, length and MD5
            // unknown (zero), as FLAC allows; each substream's frames say their own channels.
            put8(cc, 0x80);
            put8(cc, 0), put16(cc, 34);
            put16(cc, unsigned(frameSize)), put16(cc, unsigned(frameSize));
            put8(cc, 0), put16(cc, 0), put8(cc, 0), put16(cc, 0);
            const uint64_t bits = uint64_t(kRate) << 44 | uint64_t(coupled ? 1 : 0) << 41 | uint64_t(23) << 36;
            put64(cc, bits);
            cc.append(QByteArray(16, '\0'));
        } else if (codec == "lpcm") {
            put8(cc, 1);  // little-endian
            put8(cc, 24);
            put32(cc, kRate);
        } else if (codec == "opus") {
            // Opus's identification header without its magic, big-endian: version 1, two channels, the pre-skip, the
            // input rate, no output gain, mapping family 0 (each substream one or two channels).
            put8(cc, 1), put8(cc, 2), put16(cc, unsigned(delay)), put32(cc, kRate), put16(cc, 0), put8(cc, 0);
        } else {
            // A DecoderConfigDescriptor (MPEG-4 audio, an audio stream) holding AAC-LC's AudioSpecificConfig: 48 kHz,
            // channel configuration 2, 1024-sample frames.
            QByteArray dcd;
            put8(dcd, 0x40), put8(dcd, 5u << 2 | 1u);
            put8(dcd, 0), put16(dcd, 0);  // bufferSizeDB
            put32(dcd, uint32_t(bitrate) * 2), put32(dcd, uint32_t(bitrate) * 2);
            put8(dcd, 0x05), put8(dcd, 2), put8(dcd, 0x11), put8(dcd, 0x90);
            put8(cc, 0x04), put8(cc, unsigned(dcd.size()));
            cc += dcd;
        }
        config += obu(kCodecConfig, cc);
    }
    {
        QByteArray ae;
        putLeb(ae, 1);  // audio_element_id
        put8(ae, (scene ? 1u : 0u) << 5);
        putLeb(ae, 0);  // codec_config_id
        putLeb(ae, subs.size());
        for (size_t k = 0; k < subs.size(); ++k) putLeb(ae, k);
        if (scalable) {
            // The demixing parameter: a block each frame, its mode, and the defaults.
            putLeb(ae, 1);
            putLeb(ae, 1);  // param_definition_type: demixing
            putLeb(ae, kDemixParameterId);
            putLeb(ae, kRate);
            put8(ae, 0);  // param_definition_mode 0: the duration here
            putLeb(ae, uint64_t(frameSize));
            putLeb(ae, uint64_t(frameSize));
            put8(ae, unsigned(settings.demixMode) << 5);
            put8(ae, unsigned(defaultW) << 4);
        } else {
            putLeb(ae, 0);  // num_parameters
        }
        if (scene) {
            putLeb(ae, 0);  // ambisonics_mode: mono, a substream per component
            put8(ae, unsigned(channels));
            put8(ae, unsigned(subs.size()));
            for (int c = 0; c < channels; ++c) put8(ae, unsigned(c));
        } else {
            put8(ae, unsigned(plan.size()) << 5);
            for (const LayerPlan& l : plan) {
                put8(ae, unsigned(l.def->code) << 4 | (l.gainFlags ? 1u << 3 : 0u));
                put8(ae, unsigned(l.subs.size()));
                put8(ae, unsigned(l.coupled));
                if (l.gainFlags) {
                    put8(ae, unsigned(l.gainFlags) << 2);
                    put16(ae, uint16_t(q78(l.gainDb)));
                }
            }
        }
        config += obu(kAudioElement, ae);
    }
    {
        const std::string title = settings.title.empty() ? s.name : settings.title;
        QByteArray mp;
        putLeb(mp, 2);  // mix_presentation_id
        putLeb(mp, 1);  // count_label
        putString(mp, "en-us");
        putString(mp, title);
        putLeb(mp, 1);  // num_sub_mixes
        putLeb(mp, 1);  // num_audio_elements
        putLeb(mp, 1);  // audio_element_id
        putString(mp, title);
        put8(mp, (settings.binaural ? 1u : 0u) << 6);  // headphones_rendering_mode
        putLeb(mp, 0);                                 // rendering_config_extension_size
        // The element's mix gain and the output's: 0 dB, no parameter blocks.
        for (int id : {100, 101}) {
            putLeb(mp, uint64_t(id));
            putLeb(mp, kRate);
            put8(mp, 0x80);  // param_definition_mode 1
            put16(mp, 0);
        }
        putLeb(mp, loudness.size());
        for (const IamfLoudness& l : loudness) {
            put8(mp, 2u << 6 | unsigned(iamfSoundSystem(l.layout)) << 2);  // loudspeakers, by sound system
            put8(mp, 1);  // info_type: with the true peak
            put16(mp, uint16_t(q78(l.integrated)));
            put16(mp, uint16_t(q78(l.digitalPeak)));
            put16(mp, uint16_t(q78(l.truePeak)));
        }
        config += obu(kMixPresentation, mp);
    }

    if (bare) {
        // The frames written so far move up behind the descriptors.
        f.flush();
        const qint64 frameBytes = f.size();
        f.close();
        if (!f.open(QIODevice::ReadWrite)) return fail("Cannot write " + path);
        if (!f.resize(frameBytes + config.size())) return fail("Cannot write " + path + " (is the disk full?)");
        const qint64 step = 1 << 20;
        for (qint64 at = frameBytes; at > 0;) {
            const qint64 from = std::max<qint64>(0, at - step);
            if (!f.seek(from)) return fail("Cannot write " + path);
            const QByteArray chunk = f.read(at - from);
            if (chunk.size() != at - from || !f.seek(from + config.size()) || f.write(chunk) != chunk.size())
                return fail("Cannot write " + path + " (is the disk full?)");
            at = from;
        }
        if (!f.seek(0) || f.write(config) != config.size()) return fail("Cannot write " + path);
    } else {
        const qint64 mdatEnd = f.pos();
        QByteArray header;
        if (mdatEnd - (mdatAt + 8) <= 0xffffffffLL) {
            put32(header, 8);
            header.append("free", 4);
            put32(header, uint32_t(mdatEnd - (mdatAt + 8)));
            header.append("mdat", 4);
        } else {
            put32(header, 1);
            header.append("mdat", 4);
            put64(header, uint64_t(mdatEnd - mdatAt));
        }
        if (!f.seek(mdatAt) || f.write(header) != header.size() || !f.seek(mdatEnd)) return fail("Cannot write " + path);
        const bool wide = uint64_t(mdatEnd) > 0xffffffffu;
        // The movie's clock: the picture's (its track header and edits are in it), else the sound's.
        const uint32_t movieScale = pic.track ? pic.mp4.timescale : uint32_t(kRate);
        const uint64_t media = uint64_t(frames) * uint64_t(frameSize);
        const uint64_t soundLength = uint64_t(std::llround(double(total) * movieScale / kRate));
        uint64_t movieLength = soundLength;
        if (pic.track) {
            const uint64_t pictureLength = pic.track->edited ? pic.track->editDuration
                                                             : uint64_t(std::llround(double(pic.track->mediaDuration) * movieScale / std::max(1u, pic.track->timescale)));
            movieLength = std::max(movieLength, pictureLength);
        }
        const uint32_t soundId = pic.track ? pic.track->id + 1 : 1;
        // (Version 0 boxes, 32-bit times, as every reader takes, unless a day of sound needs more.)
        const int v = media > 0xffffffffu || movieLength > 0xffffffffu ? 1 : 0;
        auto putTime = [&](QByteArray& b, uint64_t t) { v ? put64(b, t) : put32(b, uint32_t(t)); };
        QByteArray mvhd;
        putTime(mvhd, 0), putTime(mvhd, 0);
        put32(mvhd, movieScale);
        putTime(mvhd, movieLength);
        put32(mvhd, 0x00010000), put16(mvhd, 0x0100), put16(mvhd, 0), put32(mvhd, 0), put32(mvhd, 0);
        mvhd += matrix();
        for (int i = 0; i < 6; ++i) put32(mvhd, 0);
        put32(mvhd, soundId + 1);
        QByteArray tkhd;
        putTime(tkhd, 0), putTime(tkhd, 0);
        put32(tkhd, soundId), put32(tkhd, 0);
        putTime(tkhd, soundLength);
        put32(tkhd, 0), put32(tkhd, 0);
        put16(tkhd, 0), put16(tkhd, 1), put16(tkhd, 0x0100), put16(tkhd, 0);
        tkhd += matrix();
        put32(tkhd, 0), put32(tkhd, 0);
        // (The codec's delay skipped and the padding at the end cut by an edit, as the frames' trimming says.)
        QByteArray elst;
        put32(elst, 1);
        putTime(elst, soundLength), putTime(elst, uint64_t(delay));
        put16(elst, 1), put16(elst, 0);
        QByteArray mdhd;
        putTime(mdhd, 0), putTime(mdhd, 0);
        put32(mdhd, kRate);
        putTime(mdhd, media);
        put16(mdhd, 0x55c4), put16(mdhd, 0);  // "und"
        QByteArray hdlr;
        put32(hdlr, 0);
        hdlr.append("soun", 4);
        put32(hdlr, 0), put32(hdlr, 0), put32(hdlr, 0);
        hdlr.append("SoundHandler\0", 13);
        QByteArray smhd;
        put32(smhd, 0);
        QByteArray dref;
        put32(dref, 1);
        dref += fullBox("url ", 0, 1, {});
        // The sample entry: an audio one with no channel count or rate of its own (the descriptors give them).
        QByteArray entry;
        entry.append(QByteArray(6, '\0'));
        put16(entry, 1);  // data_reference_index
        put32(entry, 0), put32(entry, 0);
        put16(entry, 0), put16(entry, 16);  // channelcount, samplesize
        put16(entry, 0), put16(entry, 0);
        put32(entry, 0);  // samplerate
        QByteArray iacb;
        put8(iacb, 1);  // configurationVersion
        putLeb(iacb, uint64_t(config.size()));
        iacb += config;
        entry += box("iacb", iacb);
        QByteArray stsd;
        put32(stsd, 1);
        stsd += box("iamf", entry);
        QByteArray stts;
        put32(stts, 1), put32(stts, uint32_t(frames)), put32(stts, uint32_t(frameSize));
        QByteArray stsz;
        put32(stsz, 0), put32(stsz, uint32_t(frames));
        for (uint32_t sz : sampleSizes) put32(stsz, sz);
        QByteArray stbl = fullBox("stsd", 0, 0, stsd) + fullBox("stts", 0, 0, stts) + fullBox("stsz", 0, 0, stsz) + chunkTables(soundChunks, wide);
        if (lossy) {
            // Every frame rolls back as the codec config says (a decoder starting at one decodes those before it).
            QByteArray sgpd, sbgp;
            sgpd.append("roll", 4);
            put32(sgpd, 2), put32(sgpd, 1);
            put16(sgpd, uint16_t(int16_t(codec == "opus" ? -4 : -1)));
            sbgp.append("roll", 4);
            put32(sbgp, 1), put32(sbgp, uint32_t(frames)), put32(sbgp, 1);
            stbl += fullBox("sgpd", 1, 0, sgpd) + fullBox("sbgp", 0, 0, sbgp);
        }
        const QByteArray minf = fullBox("smhd", 0, 0, smhd) + box("dinf", fullBox("dref", 0, 0, dref)) + box("stbl", stbl);
        const QByteArray mdia = fullBox("mdhd", v, 0, mdhd) + fullBox("hdlr", 0, 0, hdlr) + box("minf", minf);
        const QByteArray trak = fullBox("tkhd", v, 3, tkhd) + box("edts", fullBox("elst", v, 0, elst)) + box("mdia", mdia);
        QByteArray moovBody = fullBox("mvhd", v, 0, mvhd);
        // The picture's track as its own file had it, its samples where they now are.
        if (pic.track) moovBody += withChunks(pic.track->trak, chunkTables(pictureChunks, wide));
        moovBody += box("trak", trak);
        const QByteArray moov = box("moov", moovBody);
        if (f.write(moov) != moov.size()) return fail("Cannot write " + path + " (is the disk full?)");
    }
    if (!f.flush()) return fail("Cannot write " + path + " (is the disk full?)");
    f.close();
    finished = true;
    if (progress) progress(1);
    if (result) {
        result->path = path;
        result->layout = layout;
        result->codec = codec;
        result->channels = channels;
        result->substreams = int(subs.size());
        result->coupled = coupled;
        result->samples = total;
        result->frames = frames;
        result->codecDelay = delay;
        result->loudness = loudness;
        result->layers.clear();
        result->outputGainDb.clear();
        if (scene) result->layers = {layout}, result->outputGainDb = {0};
        for (const LayerPlan& l : plan) result->layers.push_back(l.def->name), result->outputGainDb.push_back(l.gainDb);
        result->videoCodec = pic.track ? settings.video.videoCodec : std::string();
        result->videoFrames = pic.track ? int64_t(pic.track->sizes.size()) : 0;
    }
    return true;
}

namespace {

double fromQ78(uint32_t v) { return double(int16_t(uint16_t(v))) / 256; }

// One OBU: its type, its trimming, and its payload (after the trimming and any extension), which in a sample read only
// in part (`partial`) may be cut short.
struct Obu {
    int type = 0;
    uint64_t trimEnd = 0, trimStart = 0;
    Reader body{nullptr, nullptr};
    bool cut = false;
};

// Each OBU in `data`, in turn, to `fn` (which returns false to stop); false with `error` for a damaged one.
template <typename Fn>
bool walkObus(const uint8_t* data, size_t size, bool partial, std::string& error, Fn&& fn) {
    Reader r{data, data + size};
    while (r.more()) {
        Obu o;
        const uint32_t h = r.u8();
        o.type = int(h >> 3);
        const bool trimming = h & 2, extension = h & 1;
        const uint64_t len = r.leb();
        if (r.bad) return partial || (error = "A truncated OBU", false);
        o.cut = len > uint64_t(r.end - r.p);
        if (o.cut && !partial) return (error = "A truncated OBU", false);
        o.body = Reader{r.p, o.cut ? r.end : r.p + len};
        r.skip(o.cut ? uint64_t(r.end - r.p) : len);
        if (trimming) {
            o.trimEnd = o.body.leb();
            o.trimStart = o.body.leb();
        }
        if (extension) o.body.skip(o.body.leb());
        if (!fn(o)) return true;
        if (o.cut) return true;
    }
    return true;
}

// What a decoder needs beyond IamfInfo: the codec config's own bytes, the substreams' ids, the scene's channel mapping.
struct Descriptors {
    QByteArray decoderConfig;  // after the audio_roll_distance
    std::vector<uint64_t> substreamIds;
    std::vector<int> channelMapping;  // a scene's, per output channel: its substream (255 none)
    int demixParamMode = 0;  // the demixing definition's param_definition_mode (0: its duration given there)
    int demixSubblocks = 1;
};

// A parameter definition (IAMF 3.6.1): id, rate, mode and (in mode 0) its duration and subblocks.
void readParamDefinition(Reader& b, uint64_t& id, uint64_t& rate, int& mode, uint64_t& duration, uint64_t& subblocks) {
    id = b.leb();
    rate = b.leb();
    mode = int(b.u8() >> 7);
    duration = 0, subblocks = 1;
    if (mode == 0) {
        duration = b.leb();
        const uint64_t constant = b.leb();
        if (constant == 0) {
            subblocks = b.leb();
            for (uint64_t i = 0; i < subblocks && !b.bad && i < (1u << 20); ++i) b.leb();
        } else {
            subblocks = (duration + constant - 1) / constant;
        }
    }
}

// The descriptor OBUs (sequence header, codec config, audio element, mix presentation) into `out`.
bool readDescriptor(Obu& o, IamfInfo& out, Descriptors& d, std::string& error) {
    Reader& b = o.body;
    if (o.type == kSequenceHeader) {
        if (b.u32() != 0x69616d66) return (error = "Not IAMF (no 'iamf' in its sequence header)", false);
        out.primaryProfile = int(b.u8());
        out.additionalProfile = int(b.u8());
    } else if (o.type == kCodecConfig) {
        b.leb();
        const uint32_t id = b.u32();
        out.codec = std::string{char(id >> 24), char(id >> 16), char(id >> 8), char(id)};
        out.samplesPerFrame = int(b.leb());
        out.rollDistance = int(int16_t(uint16_t(b.u16())));
        d.decoderConfig = QByteArray(reinterpret_cast<const char*>(b.p), int(b.end - b.p));
        if (out.codec == "fLaC") {
            b.u32();
            b.skip(10);
            const uint32_t v = b.u32();
            out.sampleRate = int(v >> 12);
            out.bitDepth = int((v >> 4 & 0x1f) + 1);
        } else if (out.codec == "ipcm") {
            b.u8();
            out.bitDepth = int(b.u8());
            out.sampleRate = int(b.u32());
        } else if (out.codec == "Opus") {
            b.u8(), b.u8();
            out.preSkip = int(b.u16());
            b.u32();
            out.sampleRate = kRate;  // (Opus decodes at 48 kHz, whatever its input was)
        } else if (out.codec == "mp4a") {
            // A DecoderConfigDescriptor, its DecoderSpecificInfo an AudioSpecificConfig.
            auto descriptor = [&](uint32_t tag) {
                if (b.u8() != tag) return -1;
                uint32_t n = 0;
                for (int i = 0; i < 4; ++i) {
                    const uint32_t c = b.u8();
                    n = n << 7 | (c & 0x7f);
                    if (!(c & 0x80)) break;
                }
                return int(n);
            };
            if (descriptor(0x04) >= 0) {
                b.u8(), b.u8();
                b.skip(3 + 8);
                if (descriptor(0x05) >= 2) {
                    const uint32_t a = b.u8(), c = b.u8();
                    out.aacObjectType = int(a >> 3);
                    const int index = int((a & 7) << 1 | c >> 7);
                    static const int rates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
                    out.sampleRate = index < 13 ? rates[index] : 0;
                    if (index < 13) out.aacChannelConfiguration = int(c >> 3 & 0xf);
                }
            }
            b.bad = false;  // (a short descriptor leaves these unknown)
        } else {
            out.sampleRate = kRate;
        }
    } else if (o.type == kAudioElement) {
        b.leb();
        out.sceneBased = (b.u8() >> 5) == 1;
        b.leb();
        const uint64_t n = b.leb();
        if (n > 255) return (error = "An audio element with too many substreams", false);
        d.substreamIds.clear();
        for (uint64_t i = 0; i < n && !b.bad; ++i) d.substreamIds.push_back(b.leb());
        const uint64_t params = b.leb();
        if (params > 255) return (error = "An audio element with too many parameters", false);
        for (uint64_t i = 0; i < params && !b.bad; ++i) {
            const uint64_t type = b.leb();
            if (type == 1 || type == 2) {
                uint64_t id, rate, duration, subblocks;
                int mode;
                readParamDefinition(b, id, rate, mode, duration, subblocks);
                if (type == 1) {
                    out.demixParameterId = int(id);
                    out.demixRate = int(rate);
                    out.demixDuration = int(duration);
                    d.demixParamMode = mode;
                    d.demixSubblocks = int(std::min<uint64_t>(subblocks, 1u << 20));
                    out.defaultDemixMode = int(b.u8() >> 5);
                    out.defaultW = int(b.u8() >> 4);
                }
            } else {
                b.skip(b.leb());
            }
        }
        if (out.sceneBased) {
            const uint64_t mode = b.leb();
            if (mode != 0) return (error = "Only mono-coded ambisonics are read here", false);
            out.ambisonicChannels = int(b.u8());
            out.substreams = int(b.u8());
            d.channelMapping.clear();
            for (int c = 0; c < out.ambisonicChannels && !b.bad; ++c) d.channelMapping.push_back(int(b.u8()));
        } else {
            const int layers = int(b.u8() >> 5);
            out.layers.clear();
            out.substreams = out.coupled = 0;
            for (int l = 0; l < layers && !b.bad; ++l) {
                IamfInfo::Layer layer;
                const uint32_t h = b.u8();
                layer.loudspeakerLayout = int(h >> 4);
                layer.reconGain = h & 4;
                layer.substreams = int(b.u8());
                layer.coupled = int(b.u8());
                if (h & 8) {
                    layer.outputGainFlags = int(b.u8() >> 2);
                    layer.outputGainDb = fromQ78(b.u16());
                }
                if (layer.loudspeakerLayout == 15) b.u8();  // (an expanded layout)
                out.substreams += layer.substreams;
                out.coupled += layer.coupled;
                out.layers.push_back(layer);
            }
            if (!out.layers.empty()) out.loudspeakerLayout = out.layers.back().loudspeakerLayout;
        }
    } else if (o.type == kMixPresentation) {
        b.leb();
        const uint64_t labels = b.leb();
        if (labels > 255) return (error = "A mix presentation with too many labels", false);
        for (uint64_t i = 0; i < labels && !b.bad; ++i) b.str();
        for (uint64_t i = 0; i < labels && !b.bad; ++i) {
            const std::string t = b.str();
            if (i == 0) out.title = t;
        }
        const uint64_t subMixes = b.leb();
        for (uint64_t sm = 0; sm < subMixes && !b.bad; ++sm) {
            const uint64_t elements = b.leb();
            auto paramDefinition = [&] {
                uint64_t id, rate, duration, subblocks;
                int mode;
                readParamDefinition(b, id, rate, mode, duration, subblocks);
                b.u16();
            };
            for (uint64_t e = 0; e < elements && !b.bad; ++e) {
                b.leb();
                for (uint64_t i = 0; i < labels && !b.bad; ++i) b.str();
                out.headphonesMode = int(b.u8() >> 6);
                b.skip(b.leb());
                paramDefinition();
            }
            paramDefinition();
            const uint64_t layouts = b.leb();
            for (uint64_t i = 0; i < layouts && !b.bad; ++i) {
                const uint32_t lay = b.u8();
                const int ss = (lay >> 6) == 2 ? int(lay >> 2 & 0xf) : (lay >> 6) == 3 ? -2 : -1;
                const uint32_t info = b.u8();
                IamfLoudness l;
                l.layout = ss == -2 ? "binaural" : layoutForSoundSystem(ss);
                l.integrated = fromQ78(b.u16());
                l.digitalPeak = fromQ78(b.u16());
                l.truePeak = info & 1 ? fromQ78(b.u16()) : l.digitalPeak;
                if (info & 2)
                    for (uint32_t n = b.u8(), k = 0; k < n; ++k) b.u8(), b.u16();
                if (info & ~3u) b.skip(b.leb());
                out.loudnessSoundSystems.push_back(ss);
                out.loudness.push_back(l);
            }
        }
    } else {
        return true;
    }
    if (b.bad) return (error = "A truncated descriptor", false);
    return true;
}

bool isDescriptor(int type) { return type == kSequenceHeader || type == kCodecConfig || type == kAudioElement || type == kMixPresentation; }

// A demixing parameter block's mode (its first subblock's), or -1 when the block is another parameter's.
int demixModeOf(Obu& o, const IamfInfo& info, const Descriptors& d) {
    Reader& b = o.body;
    if (int64_t(b.leb()) != info.demixParameterId || info.demixParameterId < 0) return -1;
    if (d.demixParamMode == 1) {
        b.leb();  // duration
        // (subblock durations, when not constant, come each before its own subblock's data: only the first's here)
        if (b.leb() == 0) {
            if (b.leb() == 0) return -1;  // no subblocks
            b.leb();
        }
    }
    const int mode = int(b.u8() >> 5);
    return b.bad ? -1 : mode;
}

// A temporal unit's OBUs as they tell the info: the demixing mode, and the first substream's trimming.
struct UnitScan {
    IamfInfo& info;
    const Descriptors& d;
    bool operator()(Obu& o) {
        if (o.type == kParameterBlock) {
            const int mode = demixModeOf(o, info, d);
            if (mode >= 0) info.demixModes.push_back(mode);
        } else if (o.type == kAudioFrameId0 || (o.type == kAudioFrame && o.body.leb() == 0)) {
            ++info.frames;
            info.trimmedAtStart += int64_t(o.trimStart);
            info.trimmedAtEnd = int64_t(o.trimEnd);
        }
        return true;
    }
};

// The IAMF track of an MP4 (and its picture), or false.
bool findIamfTrack(const Mp4File& mp4, const Mp4Track*& sound, const Mp4Track*& picture) {
    sound = picture = nullptr;
    for (const Mp4Track& t : mp4.tracks) {
        if (!sound && t.entry.mid(4, 4) == "iamf") sound = &t;
        if (!picture && t.handler == "vide" && !t.sizes.empty()) picture = &t;
    }
    return sound;
}

// The descriptors of an MP4's IAMF track, from its sample entry's iacb box.
bool readIacb(const Mp4Track& t, IamfInfo& out, Descriptors& d, std::string& error) {
    // The audio sample entry: its 8-byte header and 28 bytes, then its boxes.
    const QByteArray& e = t.entry;
    QByteArray iacb;
    for (int at = 36; at + 8 <= e.size();) {
        const QByteArray head = e.mid(at, 8);
        Reader r = Reader::of(head);
        const uint32_t len = r.u32();
        if (len < 8 || at + qint64(len) > e.size()) break;
        if (e.mid(at + 4, 4) == "iacb") iacb = e.mid(at + 8, int(len) - 8);
        at += int(len);
    }
    if (iacb.isEmpty()) return (error = "The IAMF track has no iacb box", false);
    Reader r = Reader::of(iacb);
    if (r.u8() != 1) return (error = "An iacb box of an unknown version", false);
    const uint64_t n = r.leb();
    if (n > uint64_t(r.end - r.p)) return (error = "A truncated iacb box", false);
    std::string why;
    bool ok = true;
    walkObus(r.p, size_t(n), false, why, [&](Obu& o) { return (ok = readDescriptor(o, out, d, why)); });
    if (!ok || !why.empty()) return (error = why, false);
    return true;
}

}  // namespace

bool readIamfInfo(const std::string& path, IamfInfo& out, std::string* error) {
    out = IamfInfo();
    std::string why;
    auto fail = [&](const std::string& w) {
        if (error) *error = w;
        return false;
    };
    QFile f(QString::fromStdString(path));
    if (!f.open(QIODevice::ReadOnly)) return fail("Cannot read " + path);
    Descriptors d;
    const QByteArray head = f.peek(8);
    if (head.size() >= 8 && head.mid(4, 4) == "ftyp") {
        Mp4File mp4;
        if (!readMp4(f, mp4, false, why)) return fail(why);
        const Mp4Track *sound = nullptr, *picture = nullptr;
        if (!findIamfTrack(mp4, sound, picture)) return fail("No IAMF track in " + path);
        if (!readIacb(*sound, out, d, why)) return fail(why);
        // Each sample's start: its parameter block and the first substream's frame header, for the modes and trimming.
        UnitScan scan{out, d};
        for (size_t i = 0; i < sound->sizes.size(); ++i) {
            if (!f.seek(qint64(sound->offsets[i]))) return fail("A damaged MP4");
            const QByteArray b = f.read(std::min<qint64>(sound->sizes[i], 96));
            walkObus(reinterpret_cast<const uint8_t*>(b.constData()), size_t(b.size()), true, why, scan);
        }
        out.frames = int(sound->sizes.size());
        out.editMediaTime = sound->edited ? sound->editMediaTime : 0;
        out.audioSeconds = sound->edited && mp4.timescale ? double(sound->editDuration) / mp4.timescale
                           : sound->timescale ? double(sound->mediaDuration) / sound->timescale
                                              : 0;
        if (picture) {
            out.videoCodec = picture->entry.mid(4, 4).toStdString();
            out.videoWidth = picture->width, out.videoHeight = picture->height;
            out.videoFrames = int64_t(picture->sizes.size());
            out.videoSeconds = picture->edited && mp4.timescale ? double(picture->editDuration) / mp4.timescale
                               : picture->timescale ? double(picture->mediaDuration) / picture->timescale
                                                    : 0;
        }
        return true;
    }
    // The bare stream, mapped rather than read (an hour of 7.1.4 PCM is gigabytes).
    const qint64 size = f.size();
    if (size <= 0) return fail(path + " is not IAMF");
    const uchar* mapped = f.map(0, size);
    QByteArray all;
    if (!mapped) {
        all = f.readAll();
        mapped = reinterpret_cast<const uchar*>(all.constData());
    }
    bool ok = true;
    UnitScan scan{out, d};
    walkObus(mapped, size_t(all.isEmpty() ? size : all.size()), false, why, [&](Obu& o) {
        if (isDescriptor(o.type)) return (ok = readDescriptor(o, out, d, why));
        return scan(o);
    });
    if (!ok || !why.empty()) return fail(why);
    if (out.primaryProfile < 0) return fail(path + " is not IAMF");
    return true;
}

namespace {

// A substream's decoder: FLAC, Opus or AAC through libavcodec, or PCM; a frame's bytes in, its samples out (interleaved,
// full scale 1).
class SubstreamDecoder {
public:
    SubstreamDecoder(const IamfInfo& info, const Descriptors& d, int channels) : info_(info), d_(d), channels_(channels) {}
    ~SubstreamDecoder() {
        av_frame_free(&frame_);
        av_packet_free(&pkt_);
        avcodec_free_context(&ctx_);
    }
    bool open(std::string& error) {
        const std::string& c = info_.codec;
        if (c == "ipcm") {
            if (d_.decoderConfig.size() < 2 || (info_.bitDepth != 16 && info_.bitDepth != 24 && info_.bitDepth != 32))
                return (error = "PCM of " + std::to_string(info_.bitDepth) + " bits is not read here", false);
            little_ = d_.decoderConfig[0] & 1;
            return true;
        }
        QByteArray extra;
        AVCodecID id = AV_CODEC_ID_NONE;
        if (c == "fLaC") {
            // The STREAMINFO, saying this substream's channels.
            if (d_.decoderConfig.size() < 4 + 34) return (error = "A FLAC codec config without its STREAMINFO", false);
            extra = d_.decoderConfig.mid(4, 34);
            extra[12] = char((uint8_t(extra[12]) & 0xf1) | (channels_ - 1) << 1);
            id = AV_CODEC_ID_FLAC;
        } else if (c == "Opus") {
            // Opus's identification header (little-endian, unlike IAMF's), for this substream's channels; the codec's
            // delay is the frames' trimming, not skipped here.
            extra = QByteArray("OpusHead", 8);
            extra += char(1), extra += char(channels_);
            extra += QByteArray(2, '\0');
            for (int i = 0; i < 4; ++i) extra += char((kRate >> (8 * i)) & 0xff);
            extra += QByteArray(3, '\0');
            id = AV_CODEC_ID_OPUS;
        } else if (c == "mp4a") {
            // The AudioSpecificConfig with this substream's channels.
            static const int rates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
            const int index = int(std::find(rates, rates + 13, info_.sampleRate) - rates);
            if (index >= 13 || info_.aacObjectType <= 0 || info_.aacObjectType > 30) return (error = "An AAC codec config not read here", false);
            extra += char(info_.aacObjectType << 3 | index >> 1);
            extra += char((index & 1) << 7 | channels_ << 3);
            id = AV_CODEC_ID_AAC;
        } else {
            return (error = "The codec " + c + " is not read here", false);
        }
        const AVCodec* codec = avcodec_find_decoder(id);
        if (!codec || !(ctx_ = avcodec_alloc_context3(codec))) return (error = "This build of FFmpeg cannot decode " + c, false);
        ctx_->extradata = static_cast<uint8_t*>(av_mallocz(size_t(extra.size()) + AV_INPUT_BUFFER_PADDING_SIZE));
        if (!ctx_->extradata) return (error = "Out of memory", false);
        std::memcpy(ctx_->extradata, extra.constData(), size_t(extra.size()));
        ctx_->extradata_size = int(extra.size());
        ctx_->sample_rate = info_.sampleRate;
        av_channel_layout_default(&ctx_->ch_layout, channels_);
        if (avcodec_open2(ctx_, codec, nullptr) < 0) return (error = "The " + c + " decoder would not open", false);
        frame_ = av_frame_alloc();
        pkt_ = av_packet_alloc();
        return frame_ && pkt_;
    }
    // A frame's samples (`n` of them, zeros where the codec gave fewer) into `out`.
    bool decode(const uint8_t* data, size_t size, int n, std::vector<float>& out, std::string& error) {
        out.assign(size_t(n) * size_t(channels_), 0.f);
        if (!ctx_) {
            const int bytes = info_.bitDepth / 8;
            const size_t count = std::min(size / size_t(bytes), out.size());
            for (size_t i = 0; i < count; ++i) {
                const uint8_t* s = data + i * size_t(bytes);
                uint32_t v = 0;
                for (int k = 0; k < bytes; ++k) v |= uint32_t(s[little_ ? k : bytes - 1 - k]) << (8 * k);
                v <<= 32 - 8 * bytes;
                out[i] = float(double(int32_t(v)) / 2147483648.0);
            }
            return true;
        }
        if (!size) return true;  // (a substream missing from the unit: silence)
        av_packet_unref(pkt_);
        if (av_new_packet(pkt_, int(size)) < 0) return (error = "Out of memory", false);
        std::memcpy(pkt_->data, data, size);
        if (avcodec_send_packet(ctx_, pkt_) < 0) return (error = "A " + info_.codec + " frame would not decode", false);
        for (;;) {
            const int r = avcodec_receive_frame(ctx_, frame_);
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) break;
            if (r < 0) return (error = "A " + info_.codec + " frame would not decode", false);
            append(*frame_);
            av_frame_unref(frame_);
        }
        const size_t have = std::min(pending_.size(), out.size());
        std::copy(pending_.begin(), pending_.begin() + std::ptrdiff_t(have), out.begin());
        pending_.erase(pending_.begin(), pending_.begin() + std::ptrdiff_t(have));
        return true;
    }

private:
    void append(const AVFrame& f) {
        const int ch = std::min(f.ch_layout.nb_channels, channels_);
        const auto fmt = AVSampleFormat(f.format);
        const bool planar = av_sample_fmt_is_planar(fmt);
        const size_t at = pending_.size();
        pending_.resize(at + size_t(f.nb_samples) * size_t(channels_), 0.f);
        for (int i = 0; i < f.nb_samples; ++i)
            for (int c = 0; c < ch; ++c) {
                const int plane = planar ? c : 0;
                const size_t k = planar ? size_t(i) : size_t(i) * size_t(f.ch_layout.nb_channels) + size_t(c);
                float v = 0;
                switch (av_get_packed_sample_fmt(fmt)) {
                    case AV_SAMPLE_FMT_FLT: v = reinterpret_cast<const float*>(f.extended_data[plane])[k]; break;
                    case AV_SAMPLE_FMT_S16: v = float(reinterpret_cast<const int16_t*>(f.extended_data[plane])[k]) / 32768.f; break;
                    case AV_SAMPLE_FMT_S32:
                        v = float(double(reinterpret_cast<const int32_t*>(f.extended_data[plane])[k]) / 2147483648.0);
                        break;
                    default: break;
                }
                pending_[at + size_t(i) * size_t(channels_) + size_t(c)] = v;
            }
    }
    const IamfInfo& info_;
    const Descriptors& d_;
    int channels_;
    bool little_ = true;
    AVCodecContext* ctx_ = nullptr;
    AVFrame* frame_ = nullptr;
    AVPacket* pkt_ = nullptr;
    std::vector<float> pending_;
};

}  // namespace

bool decodeIamf(const std::string& path, IamfDecoded& out, const std::string& layer, std::string* error) {
    out = IamfDecoded();
    std::string why;
    auto fail = [&](const std::string& w) {
        if (error) *error = w;
        return false;
    };
    QFile f(QString::fromStdString(path));
    if (!f.open(QIODevice::ReadOnly)) return fail("Cannot read " + path);
    IamfInfo info;
    Descriptors d;
    Mp4File mp4;
    const Mp4Track *sound = nullptr, *picture = nullptr;
    const uchar* mapped = nullptr;
    QByteArray all;
    size_t mappedSize = 0;
    const QByteArray head = f.peek(8);
    const bool isMp4 = head.size() >= 8 && head.mid(4, 4) == "ftyp";
    if (isMp4) {
        if (!readMp4(f, mp4, false, why)) return fail(why);
        if (!findIamfTrack(mp4, sound, picture)) return fail("No IAMF track in " + path);
        if (!readIacb(*sound, info, d, why)) return fail(why);
    } else {
        const qint64 size = f.size();
        if (size <= 0) return fail(path + " is not IAMF");
        mapped = f.map(0, size);
        if (!mapped) {
            all = f.readAll();
            mapped = reinterpret_cast<const uchar*>(all.constData());
        }
        mappedSize = all.isEmpty() ? size_t(size) : size_t(all.size());
        // The descriptors, up to the first temporal unit.
        bool ok = true;
        walkObus(mapped, mappedSize, false, why, [&](Obu& o) {
            if (!isDescriptor(o.type)) return false;
            return (ok = readDescriptor(o, info, d, why));
        });
        if (!ok || !why.empty()) return fail(why);
    }
    if (info.primaryProfile < 0 || d.substreamIds.empty() || info.samplesPerFrame <= 0 || info.samplesPerFrame > 1 << 16)
        return fail(path + " has no audio element read here");
    if (info.sampleRate != kRate) return fail("IAMF at " + std::to_string(info.sampleRate) + " Hz is not read here");
    const int n = info.samplesPerFrame;
    const size_t subCount = d.substreamIds.size();

    // What each substream carries: a scene's component, or a layer's channels (IAMF's Ch).
    std::vector<std::vector<int>> carries(subCount);
    std::vector<size_t> layerOf(subCount, 0);
    const LayerDef* outDef = nullptr;
    size_t outLayer = 0;
    std::vector<const LayerDef*> defs;
    if (info.sceneBased) {
        if (!layer.empty()) return fail("An ambisonic scene has no layers");
        if (info.ambisonicChannels <= 0 || info.ambisonicChannels > 25) return fail("A scene of an unread size");
        // (a whole order's components, (order + 1)² of them, from the first: any other count is no order's)
        const int order = int(std::lround(std::sqrt(double(info.ambisonicChannels)))) - 1;
        if (order < 1 || ambisonicChannels(order) != info.ambisonicChannels)
            return fail("A scene of " + std::to_string(info.ambisonicChannels) + " channels is not a whole ambisonic order of the first or higher");
        for (size_t k = 0; k < subCount; ++k) carries[k] = {int(k)};
        out.layout = ambisonicLayoutFor(order);
        out.channels = info.ambisonicChannels;
    } else {
        size_t k = 0;
        const LayerDef* below = nullptr;
        for (size_t l = 0; l < info.layers.size(); ++l) {
            const LayerDef* def = layerDef(info.layers[l].loudspeakerLayout);
            if (!def) return fail("A layer of loudspeaker layout " + std::to_string(info.layers[l].loudspeakerLayout) + " is not read here");
            const std::vector<std::vector<int>> subs = newSubstreams(below, *def);
            if (int(subs.size()) != info.layers[l].substreams || k + subs.size() > subCount)
                return fail("The " + std::string(def->name) + " layer's substreams are not the ones read here");
            for (const auto& sub : subs) carries[k] = sub, layerOf[k] = l, ++k;
            defs.push_back(def);
            below = def;
        }
        if (defs.empty() || k != subCount) return fail("The audio element's layers do not account for its substreams");
        outLayer = defs.size() - 1;
        if (!layer.empty()) {
            outLayer = defs.size();
            for (size_t l = 0; l < defs.size(); ++l)
                if (layer == defs[l]->name) outLayer = l;
            if (outLayer == defs.size()) return fail("The file has no " + layer + " layer");
        }
        outDef = defs[outLayer];
        out.layout = outDef->name;
        out.channels = int(outDef->montage.size());
    }
    std::vector<std::unique_ptr<SubstreamDecoder>> dec;
    for (size_t k = 0; k < subCount; ++k) {
        dec.push_back(std::make_unique<SubstreamDecoder>(info, d, int(carries[k].size())));
        if (!dec.back()->open(why)) return fail(why);
    }
    // Output gain on the carried channels of the layers played.
    std::array<float, kChs> gain;
    gain.fill(1.f);
    for (size_t l = 0; !info.sceneBased && l <= outLayer; ++l)
        for (int bit = 5; bit >= 0; --bit)
            if (info.layers[l].outputGainFlags & (1 << bit))
                if (const int ch = outputGainChannel(*defs[l], bit); ch >= 0) gain[size_t(ch)] = float(std::pow(10.0, info.layers[l].outputGainDb / 20));

    int mode = info.defaultDemixMode >= 0 ? info.defaultDemixMode : 0;
    int wIdx = 0;  // (IAMF 7.2.2: the weight's index starts at 0, whatever default the stream gives)
    // A temporal unit: its demixing mode (when it has a block) and each substream's frame.
    struct Frame {
        const uint8_t* data = nullptr;
        size_t size = 0;
        uint64_t trimStart = 0, trimEnd = 0;
    };
    std::vector<Frame> frames(subCount);
    std::vector<bool> got(subCount, false);
    int unitMode = -1;
    bool unitHas = false;
    std::vector<std::vector<float>> pcm(subCount);
    auto finishUnit = [&]() -> bool {
        if (!unitHas) return true;
        if (unitMode >= 0) {
            IamfDemixFactors step;
            if (iamfDemixFactors(unitMode, step)) mode = unitMode, wIdx = std::clamp(wIdx + step.wStep, 0, 10);
        }
        IamfDemixFactors factors;
        iamfDemixFactors(mode, factors);
        const float w = weightOf(wIdx);
        for (size_t k = 0; k < subCount; ++k)
            if (!dec[k]->decode(frames[k].data, got[k] ? frames[k].size : 0, n, pcm[k], why)) return false;
        const int from = int(std::min<uint64_t>(frames[0].trimStart, uint64_t(n)));
        const int to = std::max(from, n - int(std::min<uint64_t>(frames[0].trimEnd, uint64_t(n))));
        const size_t at = out.samples.size();
        out.samples.resize(at + size_t(to - from) * size_t(out.channels), 0.f);
        float* o = out.samples.data() + at;
        for (int i = from; i < to; ++i, o += out.channels) {
            if (info.sceneBased) {
                for (int c = 0; c < out.channels; ++c) {
                    const int k = c < int(d.channelMapping.size()) ? d.channelMapping[size_t(c)] : 255;
                    o[c] = k < int(subCount) ? pcm[size_t(k)][size_t(i)] : 0.f;
                }
                continue;
            }
            float v[kChs] = {};
            std::array<bool, kChs> has{};
            for (size_t k = 0; k < subCount; ++k) {
                if (layerOf[k] > outLayer) continue;
                for (size_t c = 0; c < carries[k].size(); ++c) {
                    const int ch = carries[k][c];
                    v[ch] = pcm[k][size_t(i) * carries[k].size() + c] * gain[size_t(ch)];
                    has[size_t(ch)] = true;
                }
            }
            demixChannels(v, has, factors, w);
            for (size_t c = 0; c < outDef->montage.size(); ++c) o[c] = v[outDef->montage[c]];
        }
        std::fill(got.begin(), got.end(), false);
        frames.assign(subCount, Frame());
        unitMode = -1;
        unitHas = false;
        return true;
    };
    // One OBU of a temporal unit (a new one begins at a parameter block after frames, or a substream's second frame).
    bool ok = true;
    auto take = [&](Obu& o) -> bool {
        if (o.type == kTemporalDelimiter) return (ok = finishUnit());
        if (o.type == kParameterBlock) {
            if (unitHas && !(ok = finishUnit())) return false;
            const int m = demixModeOf(o, info, d);
            if (m >= 0) unitMode = m;
            return true;
        }
        if (o.type != kAudioFrame && (o.type < kAudioFrameId0 || o.type >= kAudioFrameId0 + 18)) return true;
        const uint64_t id = o.type == kAudioFrame ? o.body.leb() : uint64_t(o.type - kAudioFrameId0);
        const size_t k = size_t(std::find(d.substreamIds.begin(), d.substreamIds.end(), id) - d.substreamIds.begin());
        if (k >= subCount) return true;
        if (got[k] && !(ok = finishUnit())) return false;
        frames[k] = Frame{o.body.p, size_t(o.body.end - o.body.p), o.trimStart, o.trimEnd};
        got[k] = true;
        unitHas = true;
        return true;
    };
    if (isMp4) {
        QByteArray sample;
        for (size_t i = 0; i < sound->sizes.size(); ++i) {
            if (!f.seek(qint64(sound->offsets[i]))) return fail("A damaged MP4");
            sample = f.read(sound->sizes[i]);
            if (sample.size() != qint64(sound->sizes[i])) return fail("A damaged MP4 (a sample cut short)");
            walkObus(reinterpret_cast<const uint8_t*>(sample.constData()), size_t(sample.size()), false, why, take);
            if (!ok || !why.empty() || !finishUnit()) return fail(why.empty() ? "A damaged temporal unit" : why);
        }
    } else {
        walkObus(mapped, mappedSize, false, why, [&](Obu& o) { return isDescriptor(o.type) || take(o); });
        if (!ok || !why.empty() || !finishUnit()) return fail(why.empty() ? "A damaged temporal unit" : why);
    }
    return true;
}

}  // namespace montage
