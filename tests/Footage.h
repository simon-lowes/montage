// Montage — footage as people bring it, made by the tests with FFmpeg's libraries: every frame carries its own number
// as a grid of black and white cells, some frames flash, and the sound clicks at the time each flash is shown, so a test
// can tell which frame of the file a picture is, which way up it is, and how far the sound is from it.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/display.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
}

#include "media/Decoder.h"
#include "media/Image.h"

namespace footage {

constexpr int kTicks = 90000;  // frame times are counted in 1/90000 s

// The grid: five cells across, four down. Cells 0 to 13 are the frame number's bits, 14 the flash, 15 its opposite, and
// the last row holds a white and a black cell to read the others by, then the number's parity and two marks (white,
// black) that are only right with the picture the right way round.
constexpr int kColumns = 5, kRows = 4, kBits = 14;
inline bool cellLit(int cell, int number, bool flash) {
    if (cell < kBits) return (number >> cell) & 1;
    if (cell == 14) return flash;
    if (cell == 15) return !flash;
    if (cell == 16) return true;
    if (cell == 17) return false;
    if (cell == 18) return __builtin_popcount(unsigned(number)) & 1;
    return cell == 19;
}

struct Spec {
    std::string path;
    std::string encoder = "libx264";
    AVPixelFormat format = AV_PIX_FMT_YUV420P;
    int width = 320, height = 180;
    std::vector<int64_t> times;  // when each frame is shown, in ticks
    int64_t last = 3000;         // how long the last one is
    AVRational rate{30, 1};      // the rate the encoder is told
    int gop = 30, bFrames = 2;
    std::set<int> flashes;       // frames that flash (a click sounds as each comes up)
    std::string sound = "aac";   // "" for none
    int soundRate = 48000, soundChannels = 2;
    double soundFrom = 0, soundTo = -1;  // when the sound runs from and to (-1: to the picture's end)
    std::vector<std::pair<double, double>> soundGaps;  // stretches with no sound packets at all
    AVColorPrimaries primaries = AVCOL_PRI_BT709;
    AVColorTransferCharacteristic transfer = AVCOL_TRC_BT709;
    AVColorSpace matrix = AVCOL_SPC_BT709;
    bool turned = false;
    int32_t display[9] = {};     // how the picture is turned to be shown (it is drawn so that it is then upright)
    int firstNumber = 0;         // the first frame's number (a later chapter of a recording)
    enum Picture {
        Grid,
        Lines,                   // black and white lines one pixel high
        Greys,                   // one grey all over, a little lighter each frame
        Noise,                   // (large files)
    } picture = Grid;
    std::set<int> black;         // frames that came out black
    double soundClock = 1;       // the sound's times over the picture's clock: a recorder whose clock is off
    int dataTracks = 0;          // telemetry beside the picture and sound...
    double dataTo = 0;           // ... going on for as long as this, when it outlasts the picture
    std::map<std::string, std::string> muxer;
    std::map<std::string, std::string> coder;
};

// Frame times at a steady rate.
inline std::vector<int64_t> steady(int frames, AVRational rate, int64_t from = 0) {
    std::vector<int64_t> t;
    for (int i = 0; i < frames; ++i) t.push_back(from + av_rescale(i, int64_t(kTicks) * rate.den, rate.num));
    return t;
}

inline double seconds(int64_t ticks) { return double(ticks) / kTicks; }

namespace detail {
struct Writer {
    AVFormatContext* oc = nullptr;
    AVCodecContext* video = nullptr;
    AVCodecContext* sound = nullptr;
    AVFrame* frame = nullptr;
    AVFrame* tone = nullptr;
    AVPacket* packet = nullptr;
    ~Writer() {
        av_packet_free(&packet);
        av_frame_free(&frame);
        av_frame_free(&tone);
        avcodec_free_context(&video);
        avcodec_free_context(&sound);
        if (oc && oc->pb) avio_closep(&oc->pb);
        avformat_free_context(oc);
    }
};
inline std::string said(const char* what, int rc) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(rc, buf, sizeof buf);
    return std::string(what) + ": " + buf;
}
inline int noise(uint32_t h) {
    h ^= h >> 15, h *= 739982445u, h ^= h >> 12, h *= 695872825u, h ^= h >> 15;
    return int(h & 0xff);
}
// Frame `number` as the file stores it: where the display matrix puts each stored pixel says which cell it is of.
inline void draw(AVFrame* f, const Spec& s, int number, bool flash) {
    const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(AVPixelFormat(f->format));
    const bool rgb = d->flags & AV_PIX_FMT_FLAG_RGB;
    const int depth = d->comp[0].depth, shift = d->comp[0].shift;
    const double a = s.turned ? s.display[0] / 65536.0 : 1, b = s.turned ? s.display[1] / 65536.0 : 0;
    const double c = s.turned ? s.display[3] / 65536.0 : 0, e = s.turned ? s.display[4] / 65536.0 : 1;
    for (int p = 0; p < av_pix_fmt_count_planes(AVPixelFormat(f->format)); ++p) {
        const bool chroma = !rgb && p > 0;
        const int w = chroma ? AV_CEIL_RSHIFT(f->width, d->log2_chroma_w) : f->width;
        const int h = chroma ? AV_CEIL_RSHIFT(f->height, d->log2_chroma_h) : f->height;
        const int step = std::max(1, d->comp[p].step / (depth > 8 ? 2 : 1));  // (packed RGB: three to a pixel)
        const double wide = std::fabs(a) * w + std::fabs(c) * h, high = std::fabs(b) * w + std::fabs(e) * h;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                int v = 128;
                if (chroma) v = 128;
                else if (s.black.count(number)) v = rgb ? 0 : 16;
                else if (s.picture == Spec::Lines) v = y & 1 ? 255 : 0;
                else if (s.picture == Spec::Greys) v = std::min(235, 40 + number);
                else if (s.picture == Spec::Noise) v = noise(uint32_t(x) * 2654435761u ^ uint32_t(y) * 2246822519u ^ uint32_t(number) * 3266489917u);
                else {
                    const double px = x + 0.5 - w / 2.0, py = y + 0.5 - h / 2.0;
                    const double across = (a * px + c * py) / wide + 0.5, down = (b * px + e * py) / high + 0.5;
                    v = cellLit(int(down * kRows) * kColumns + int(across * kColumns), number, flash) ? 150 : 40;
                }
                v = (v << (depth - 8)) << shift;
                for (int k = 0; k < (rgb ? step : 1); ++k)
                    if (depth > 8) reinterpret_cast<uint16_t*>(f->data[p] + y * f->linesize[p])[x * step + k] = uint16_t(v);
                    else f->data[p][y * f->linesize[p] + x * step + k] = uint8_t(v);
            }
    }
}
}  // namespace detail

inline bool haveEncoder(const std::string& name) { return avcodec_find_encoder_by_name(name.c_str()) != nullptr; }

// The pixel or sample formats an encoder takes (AV_CODEC_CONFIG_*), empty when it does not say.
inline std::vector<int> formatsOf(const AVCodec* codec, bool sound) {
    std::vector<int> out;
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(61, 13, 100)
    const void* all = nullptr;
    int n = 0;
    if (avcodec_get_supported_config(nullptr, codec, sound ? AV_CODEC_CONFIG_SAMPLE_FORMAT : AV_CODEC_CONFIG_PIX_FORMAT, 0, &all, &n) >= 0 && all)
        for (int i = 0; i < n; ++i) out.push_back(sound ? int(static_cast<const AVSampleFormat*>(all)[i]) : int(static_cast<const AVPixelFormat*>(all)[i]));
#else
    if (sound)
        for (const AVSampleFormat* f = codec->sample_fmts; f && *f != AV_SAMPLE_FMT_NONE; ++f) out.push_back(int(*f));
    else
        for (const AVPixelFormat* f = codec->pix_fmts; f && *f != AV_PIX_FMT_NONE; ++f) out.push_back(int(*f));
#endif
    return out;
}

// Writes the file. The sound is silence with a 4 ms burst as each flashing frame comes up.
inline bool make(const Spec& s, std::string* error) {
    using detail::said;
    detail::Writer w;
    auto fail = [&](const std::string& why) {
        if (error) *error = s.path + ": " + why;
        return false;
    };
    int rc = avformat_alloc_output_context2(&w.oc, nullptr, nullptr, s.path.c_str());
    if (rc < 0) return fail(said("no such container", rc));
    const AVCodec* vc = avcodec_find_encoder_by_name(s.encoder.c_str());
    if (!vc) return fail("no encoder " + s.encoder);
    w.video = avcodec_alloc_context3(vc);
    AVCodecContext* v = w.video;
    v->width = s.width, v->height = s.height, v->pix_fmt = s.format;
    v->time_base = {1, kTicks};
    v->framerate = s.rate;
    v->gop_size = s.gop, v->max_b_frames = s.bFrames;
    v->color_primaries = s.primaries, v->color_trc = s.transfer, v->colorspace = s.matrix;
    v->color_range = av_pix_fmt_desc_get(s.format)->flags & AV_PIX_FMT_FLAG_RGB ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
    v->thread_count = 2;
    if (s.encoder.rfind("libx26", 0) == 0) av_opt_set(v->priv_data, "preset", "ultrafast", 0), av_opt_set(v->priv_data, "crf", "20", 0);
    if (s.encoder == "libx265") av_opt_set(v->priv_data, "x265-params", "log-level=error:pools=none:frame-threads=1", 0);
    if (s.encoder.rfind("libvpx", 0) == 0) v->bit_rate = 600000, av_opt_set(v->priv_data, "deadline", "realtime", 0), av_opt_set(v->priv_data, "cpu-used", "8", 0);
    if (w.oc->oformat->flags & AVFMT_GLOBALHEADER) v->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    for (const auto& [k, value] : s.coder) av_opt_set(v, k.c_str(), value.c_str(), AV_OPT_SEARCH_CHILDREN);
    if ((rc = avcodec_open2(v, vc, nullptr)) < 0) return fail(said("video encoder", rc));
    AVStream* vs = avformat_new_stream(w.oc, nullptr);
    avcodec_parameters_from_context(vs->codecpar, v);
    vs->time_base = v->time_base;
    if (s.encoder == "libx265") vs->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');
    if (s.encoder == "libx265" && std::string(w.oc->oformat->name).find("mp4") == std::string::npos && std::string(w.oc->oformat->name).find("mov") == std::string::npos)
        vs->codecpar->codec_tag = 0;
    if (s.turned) {
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(60, 29, 100)
        AVPacketSideData* sd = av_packet_side_data_new(&vs->codecpar->coded_side_data, &vs->codecpar->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX,
                                                       sizeof s.display, 0);
        if (!sd) return fail("no room for the display matrix");
        std::memcpy(sd->data, s.display, sizeof s.display);
#else
        uint8_t* sd = av_stream_new_side_data(vs, AV_PKT_DATA_DISPLAYMATRIX, sizeof s.display);
        if (!sd) return fail("no room for the display matrix");
        std::memcpy(sd, s.display, sizeof s.display);
#endif
    }
    AVStream* as = nullptr;
    if (!s.sound.empty()) {
        const AVCodec* ac = avcodec_find_encoder_by_name(s.sound.c_str());
        if (!ac) return fail("no encoder " + s.sound);
        w.sound = avcodec_alloc_context3(ac);
        w.sound->sample_rate = s.soundRate;
        const std::vector<int> formats = formatsOf(ac, true);
        w.sound->sample_fmt = formats.empty() ? AV_SAMPLE_FMT_FLTP : AVSampleFormat(formats.front());
        av_channel_layout_default(&w.sound->ch_layout, s.soundChannels);
        w.sound->bit_rate = 128000;
        w.sound->time_base = {1, s.soundRate};
        if (w.oc->oformat->flags & AVFMT_GLOBALHEADER) w.sound->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        if ((rc = avcodec_open2(w.sound, ac, nullptr)) < 0) return fail(said("sound encoder", rc));
        as = avformat_new_stream(w.oc, nullptr);
        avcodec_parameters_from_context(as->codecpar, w.sound);
        as->time_base = w.sound->time_base;
    }
    std::vector<AVStream*> data;
    for (int i = 0; i < s.dataTracks; ++i) {
        AVStream* ds = avformat_new_stream(w.oc, nullptr);
        ds->codecpar->codec_type = AVMEDIA_TYPE_DATA;
        ds->codecpar->codec_id = AV_CODEC_ID_BIN_DATA;
        ds->codecpar->codec_tag = MKTAG('g', 'p', 'm', 'd');
        ds->time_base = {1, 1000};
        data.push_back(ds);
    }
    if ((rc = avio_open(&w.oc->pb, s.path.c_str(), AVIO_FLAG_WRITE)) < 0) return fail(said("open", rc));
    AVDictionary* options = nullptr;
    for (const auto& [k, value] : s.muxer) av_dict_set(&options, k.c_str(), value.c_str(), 0);
    rc = avformat_write_header(w.oc, &options);
    av_dict_free(&options);
    if (rc < 0) return fail(said("header", rc));
    w.packet = av_packet_alloc();
    auto drain = [&](AVCodecContext* c, AVStream* st) {
        for (;;) {
            const int r = avcodec_receive_packet(c, w.packet);
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) return true;
            if (r < 0) return false;
            // (each frame as long as it is shown: the muxers otherwise take the encoder's steady rate for the last)
            if (c == w.video) {
                const auto at = std::lower_bound(s.times.begin(), s.times.end(), w.packet->pts);
                w.packet->duration = at == s.times.end() || at + 1 == s.times.end() ? s.last : *(at + 1) - *at;
            } else if (std::any_of(s.soundGaps.begin(), s.soundGaps.end(), [&](const std::pair<double, double>& g) {
                           const double t = double(w.packet->pts) / s.soundRate;
                           return t >= g.first && t < g.second;
                       })) {
                av_packet_unref(w.packet);
                continue;
            }
            if (c == w.sound && s.soundClock != 1) {
                w.packet->pts = std::llround(double(w.packet->pts) * s.soundClock);
                w.packet->dts = std::llround(double(w.packet->dts) * s.soundClock);
            }
            av_packet_rescale_ts(w.packet, c->time_base, st->time_base);
            w.packet->stream_index = st->index;
            if (av_interleaved_write_frame(w.oc, w.packet) < 0) return false;
        }
    };
    w.frame = av_frame_alloc();
    w.frame->format = s.format, w.frame->width = s.width, w.frame->height = s.height;
    w.frame->color_primaries = s.primaries, w.frame->color_trc = s.transfer, w.frame->colorspace = s.matrix, w.frame->color_range = v->color_range;
    if ((rc = av_frame_get_buffer(w.frame, 0)) < 0) return fail(said("frame", rc));
    // The sound as it goes: silence but for the bursts.
    const double end = s.times.empty() ? 0 : seconds(s.times.back() + s.last);
    const int64_t soundStart = std::llround(s.soundFrom * s.soundRate), soundEnd = std::llround((s.soundTo < 0 ? end : s.soundTo) * s.soundRate / s.soundClock);
    int64_t soundAt = soundStart;
    std::vector<int64_t> bursts;
    for (int f : s.flashes)
        if (f >= 0 && f < int(s.times.size())) bursts.push_back(std::llround(seconds(s.times[size_t(f)]) * s.soundRate / s.soundClock));
    auto soundUpTo = [&](int64_t to) {
        if (!w.sound) return true;
        const int size = w.sound->frame_size > 0 ? w.sound->frame_size : 1024;
        while (soundAt < to) {
            av_frame_free(&w.tone);
            w.tone = av_frame_alloc();
            w.tone->format = w.sound->sample_fmt;
            w.tone->nb_samples = int(std::min<int64_t>(size, soundEnd - soundAt));
            if (w.tone->nb_samples <= 0) return true;
            av_channel_layout_copy(&w.tone->ch_layout, &w.sound->ch_layout);
            w.tone->sample_rate = s.soundRate;
            if (av_frame_get_buffer(w.tone, 0) < 0) return false;
            const bool planar = av_sample_fmt_is_planar(w.sound->sample_fmt);
            const int bytes = av_get_bytes_per_sample(w.sound->sample_fmt);
            for (int i = 0; i < w.tone->nb_samples; ++i) {
                float x = 0;
                for (int64_t b : bursts)
                    if (soundAt + i >= b && soundAt + i < b + s.soundRate / 250) x = float(0.8 * std::cos(2 * M_PI * 2000 * double(soundAt + i - b) / s.soundRate));
                for (int c = 0; c < s.soundChannels; ++c) {
                    uint8_t* to8 = planar ? w.tone->extended_data[c] + i * bytes : w.tone->data[0] + (i * s.soundChannels + c) * bytes;
                    switch (av_get_packed_sample_fmt(w.sound->sample_fmt)) {
                        case AV_SAMPLE_FMT_FLT: std::memcpy(to8, &x, 4); break;
                        case AV_SAMPLE_FMT_S16: {
                            const int16_t q = int16_t(std::lround(x * 32767));
                            std::memcpy(to8, &q, 2);
                            break;
                        }
                        case AV_SAMPLE_FMT_S32: {
                            const int32_t q = int32_t(std::llround(double(x) * 2147483647.0));
                            std::memcpy(to8, &q, 4);
                            break;
                        }
                        default: return false;
                    }
                }
            }
            w.tone->pts = soundAt;
            if (avcodec_send_frame(w.sound, w.tone) < 0 || !drain(w.sound, as)) return false;
            soundAt += w.tone->nb_samples;
        }
        return true;
    };
    int64_t told = 0;
    auto tellUpTo = [&](double now) {
        for (; !data.empty() && double(told) / 1000 <= now; told += 200)
            for (AVStream* ds : data) {
                uint8_t bytes[32] = {'D', 'E', 'V', 'C'};
                if (av_new_packet(w.packet, sizeof bytes) < 0) return false;
                std::memcpy(w.packet->data, bytes, sizeof bytes);
                w.packet->pts = w.packet->dts = told, w.packet->duration = 200, w.packet->flags = AV_PKT_FLAG_KEY;
                av_packet_rescale_ts(w.packet, {1, 1000}, ds->time_base);
                w.packet->stream_index = ds->index;
                if (av_interleaved_write_frame(w.oc, w.packet) < 0) return false;
            }
        return true;
    };
    for (size_t i = 0; i < s.times.size(); ++i) {
        const double now = seconds(s.times[i]);
        if (!soundUpTo(std::min<int64_t>(soundEnd, std::llround(now * s.soundRate / s.soundClock)))) return fail("sound");
        if (!tellUpTo(now)) return fail("telemetry");
        if (av_frame_make_writable(w.frame) < 0) return fail("frame");
        detail::draw(w.frame, s, int(i) + s.firstNumber, s.flashes.count(int(i)) > 0);
        w.frame->pts = s.times[i];
        if ((rc = avcodec_send_frame(v, w.frame)) < 0 || !drain(v, vs)) return fail(said("video", rc));
    }
    if (!soundUpTo(soundEnd)) return fail("sound");
    if (!tellUpTo(s.dataTo - 0.2)) return fail("telemetry");
    if (avcodec_send_frame(v, nullptr) < 0 || !drain(v, vs)) return fail("video's end");
    if (w.sound && (avcodec_send_frame(w.sound, nullptr) < 0 || !drain(w.sound, as))) return fail("sound's end");
    if ((rc = av_write_trailer(w.oc)) < 0) return fail(said("trailer", rc));
    return true;
}

struct Read {
    int number = -1;     // the frame's number, -1 when the picture is not a frame of ours the right way up
    bool flash = false;
};

// Which frame a picture is, `lumaAt(x, y)` its brightness at a place in it (0..1 across and down).
template <typename F>
Read readCells(F&& lumaAt) {
    auto cell = [&](int c) { return lumaAt((c % kColumns + 0.5) / kColumns, (c / kColumns + 0.5) / kRows); };
    const double white = cell(16), black = cell(17), middle = (white + black) / 2;
    Read r;
    if (white - black < 0.05) return r;
    auto lit = [&](int c) { return cell(c) > middle; };
    int n = 0;
    for (int b = 0; b < kBits; ++b) n |= lit(b) ? 1 << b : 0;
    if (lit(18) != bool(__builtin_popcount(unsigned(n)) & 1) || !lit(19) || lit(14) == lit(15)) return r;
    r.number = n;
    r.flash = lit(14);
    return r;
}

inline Read read(const montage::Image& img) {
    if (img.empty()) return {};
    return readCells([&](double x, double y) {
        const auto* p = img.at(std::clamp(int(x * img.width), 0, img.width - 1), std::clamp(int(y * img.height), 0, img.height - 1));
        return double(0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2]);
    });
}

// Where the clicks start in a sound, in seconds: the first sample over a quarter of full scale after 50 ms without one.
inline std::vector<double> clicks(const montage::AudioBuffer& b) {
    std::vector<double> out;
    int64_t last = -(int64_t(1) << 40);
    for (int64_t i = 0; i < b.frames(); ++i) {
        if (std::fabs(b.samples[size_t(i) * size_t(b.channels)]) < 0.25f) continue;
        if (i - last > b.sampleRate / 20) out.push_back(double(i) / b.sampleRate);
        last = i;
    }
    return out;
}

// Frame `t`'s number in a file, every frame decoded in order: (time in seconds from the file's start, what it is).
inline std::vector<std::pair<double, Read>> readAll(const std::string& path) {
    std::vector<std::pair<double, Read>> out;
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) return out;
    AVCodecContext* c = nullptr;
    AVPacket* pkt = av_packet_alloc();
    AVFrame* f = av_frame_alloc();
    int v = -1;
    if (avformat_find_stream_info(fmt, nullptr) >= 0 && (v = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0)) >= 0) {
        const AVStream* st = fmt->streams[v];
        c = avcodec_alloc_context3(avcodec_find_decoder(st->codecpar->codec_id));
        avcodec_parameters_to_context(c, st->codecpar);
        c->pkt_timebase = st->time_base;
        const double origin = fmt->start_time == AV_NOPTS_VALUE ? 0 : double(fmt->start_time) / AV_TIME_BASE;
        auto take = [&] {
            while (avcodec_receive_frame(c, f) == 0) {
                const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(AVPixelFormat(f->format));
                const Read r = readCells([&](double x, double y) {
                    const int px = std::min(int(x * f->width), f->width - 1), py = std::min(int(y * f->height), f->height - 1);
                    const uint8_t* row = f->data[0] + py * f->linesize[0];
                    const int code = d->comp[0].depth > 8 ? reinterpret_cast<const uint16_t*>(row)[px] >> d->comp[0].shift : row[px * d->comp[0].step];
                    return double(code) / ((1 << d->comp[0].depth) - 1);
                });
                out.push_back({double(f->best_effort_timestamp) * av_q2d(st->time_base) - origin, r});
            }
        };
        if (avcodec_open2(c, nullptr, nullptr) >= 0) {
            while (av_read_frame(fmt, pkt) >= 0) {
                if (pkt->stream_index == v && avcodec_send_packet(c, pkt) >= 0) take();
                av_packet_unref(pkt);
            }
            avcodec_send_packet(c, nullptr);
            take();
        }
    }
    av_frame_free(&f);
    av_packet_free(&pkt);
    avcodec_free_context(&c);
    avformat_close_input(&fmt);
    return out;
}

}  // namespace footage
