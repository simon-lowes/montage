// Montage — when a video file's frames are shown (see FrameTiming.h).
#include "FrameTiming.h"

#include <QDateTime>
#include <QFileInfo>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <numeric>

#include "core/Interpretation.h"
#include "media/Decoder.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
}

namespace montage {

namespace {

// A rate within `within` (a share) of a standard one: that one, else none. The nearest: 29.97 and 30 are a thousandth apart.
Rational standardRate(double fps, double within) {
    static const Rational kRates[] = {{24000, 1001}, {24, 1}, {25, 1}, {30000, 1001}, {30, 1}, {48000, 1001}, {48, 1}, {50, 1}, {60000, 1001}, {60, 1},
                                      {90, 1}, {100, 1}, {120000, 1001}, {120, 1}, {200, 1}, {240000, 1001}, {240, 1}, {10, 1}, {12, 1}, {25, 2}, {15000, 1001}, {15, 1}, {20, 1}};
    Rational best{0, 1};
    double off = within;
    for (const Rational& r : kRates)
        if (const double d = std::fabs(fps / r.toDouble() - 1); d <= off) best = r, off = d;
    return best;
}

Rational rationalOf(double fps) {
    if (const Rational r = standardRate(fps, 0.0004); r.valid()) return r;
    const AVRational q = av_d2q(fps, 100000);
    return q.num > 0 && q.den > 0 ? Rational{q.num, q.den} : Rational{0, 1};
}

// How far a frame's length may be from 1/fps and still be one of a steady rate's: a tenth of it, or the clock's tick.
double slack(double fps, double tick) { return std::max(0.1 / fps, tick * 1.01); }

// The frames of `fps`'s length: how many, and how long together.
struct Steady {
    size_t frames = 0;
    double length = 0;
};
Steady steadyAt(const std::vector<double>& between, double fps, double tick) {
    Steady s;
    for (double d : between)
        if (std::fabs(d - 1 / fps) <= slack(fps, tick)) ++s.frames, s.length += d;
    return s;
}

bool mostlySteady(const std::vector<double>& between, double total, double fps, double tick) {
    const Steady s = steadyAt(between, fps, tick);
    // (a frame or two lost in a hundred is a steady clip with frames lost)
    return double(s.frames) >= 0.99 * double(between.size()) && s.length >= 0.97 * total;
}

// Whether frames keep to the beat of `fps` all through, lost ones allowed for: a clip whose frames are each a little long or
// a little short drifts off any beat, and is shown as one that varies.
bool onBeat(const std::vector<double>& between, double fps, double tick) {
    const double off = std::max(0.25, tick * fps * 1.01);
    double at = 0;
    for (double d : between) {
        at += d * fps;
        if (std::fabs(at - std::round(at)) > off) return false;
    }
    return true;
}

struct Kept {
    qint64 size = -1;
    qint64 changed = 0;
    int stream = -1;
    bool whole = false;
    FrameTiming timing;
};
std::mutex gMutex;
std::map<std::string, Kept> gKept;

bool holdsTable(const AVFormatContext* fmt) { return fmt->iformat && fmt->iformat->name && std::strstr(fmt->iformat->name, "mov"); }

// Files whose packets say when they are shown and that have no table of them (a broadcast stream's fields can be packets
// of their own, and its rate is stated: not read here).
bool holdsTimes(const AVFormatContext* fmt) {
    return fmt->iformat && fmt->iformat->name && (std::strstr(fmt->iformat->name, "matroska") || std::strcmp(fmt->iformat->name, "flv") == 0);
}

std::vector<double> betweenOf(std::vector<int64_t> times, double tick) {
    std::sort(times.begin(), times.end());
    std::vector<double> out;
    for (size_t i = 1; i < times.size(); ++i)
        if (times[i] > times[i - 1]) out.push_back(double(times[i] - times[i - 1]) * tick);
    return out;
}

// The packets' times, read from a second look at the file: `whole`, or as much as says how its frames come.
bool sampleTimes(const std::string& path, int stream, bool whole, std::vector<int64_t>& times, double& tick, double& end) {
    AVFormatContext* fmt = nullptr;
    if (openMediaInput(&fmt, path) < 0) return false;
    AVPacket* pkt = av_packet_alloc();
    bool ok = pkt && (std::strstr(fmt->iformat->name, "matroska") || avformat_find_stream_info(fmt, nullptr) >= 0) && stream < int(fmt->nb_streams);
    if (ok) {
        constexpr int64_t kBytes = int64_t(64) << 20;
        constexpr size_t kFrames = 6000;
        tick = av_q2d(fmt->streams[stream]->time_base);
        int64_t first = INT64_MAX;  // (the file's start as FFmpeg has it: the earliest of its picture's and its sound's)
        while (av_read_frame(fmt, pkt) >= 0) {
            const AVStream* st = fmt->streams[pkt->stream_index];
            const int64_t at = pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts;
            const AVMediaType kind = st->codecpar->codec_type;
            if (at != AV_NOPTS_VALUE && (kind == AVMEDIA_TYPE_VIDEO || kind == AVMEDIA_TYPE_AUDIO)) {
                if (pkt->stream_index == stream) times.push_back(at);
                const int64_t us = av_rescale_q(at, st->time_base, AV_TIME_BASE_Q);
                first = std::min(first, us);
                end = std::max(end, double(us + av_rescale_q(std::max<int64_t>(0, pkt->duration), st->time_base, AV_TIME_BASE_Q)) / AV_TIME_BASE);
            }
            av_packet_unref(pkt);
            if (!whole && (times.size() >= kFrames || (fmt->pb && avio_tell(fmt->pb) > kBytes))) break;
        }
        const int64_t start = fmt->start_time != AV_NOPTS_VALUE ? fmt->start_time : first == INT64_MAX ? 0 : first;
        end = whole ? std::max(0.0, end - double(start) / AV_TIME_BASE) : 0;
    }
    av_packet_free(&pkt);
    avformat_close_input(&fmt);
    return ok;
}

}  // namespace

FrameTiming frameTimingFrom(const std::vector<double>& between, Rational stated, double tick) {
    FrameTiming t;
    if (between.size() < 2) return t;
    const double total = std::accumulate(between.begin(), between.end(), 0.0);
    // Steady, at the rate the header states or at the one most frames keep to.
    std::vector<double> sorted = between;
    std::sort(sorted.begin(), sorted.end());
    const double middle = sorted[sorted.size() / 2];
    const double header = stated.valid() ? stated.toDouble() : 0;
    for (double fps : {header, middle > 0 ? 1 / middle : 0}) {
        if (fps <= 0 || !mostlySteady(between, total, fps, tick)) continue;
        const Steady s = steadyAt(between, fps, tick);
        // (the header is right when its rate gives the frames their length to the clock's tick. A clock of 1/90000 s
        // cannot say 119.88, and FFmpeg then guesses 120, half a frame out in four seconds; a phone's header has the
        // average, 29.89, of frames that wander about 30)
        if (fps == header && std::fabs(double(s.frames) / header - s.length) <= 2 * tick && onBeat(between, header, tick)) return t;
        const double mean = double(s.frames) / s.length;
        Rational rate = standardRate(mean, 0.0004);
        if (!rate.valid()) rate = fps == header && std::fabs(mean - header) * s.length < 0.5 ? stated : rationalOf(mean);
        if (!rate.valid() || !onBeat(between, rate.toDouble(), tick)) continue;
        t.rate = rate;
        return t;
    }
    // It varies: how fast its frames come at their fastest, over four frames at a time (one short gap after a long one is
    // not a rate).
    const size_t run = std::min<size_t>(4, between.size());
    std::vector<double> runs;
    double sum = std::accumulate(between.begin(), between.begin() + int64_t(run), 0.0);
    runs.push_back(sum / double(run));
    for (size_t i = run; i < between.size(); ++i) {
        sum += between[i] - between[i - run];
        runs.push_back(sum / double(run));
    }
    std::sort(runs.begin(), runs.end());
    if (runs.front() <= 0) return t;
    t.variable = true;
    t.fastest = 1 / runs.front();
    t.slowest = 1 / runs.back();
    // The rate a tenth of it or more keeps to, or the next that loses no frame of it.
    const double fast = 1 / runs[runs.size() / 10];
    double family = 0;
    for (double f : {24.0, 25.0, 30.0, 50.0, 60.0, 100.0, 120.0, 200.0, 240.0})
        if (std::fabs(fast / f - 1) < 0.04 && (family == 0 || std::fabs(fast / f - 1) < std::fabs(fast / family - 1))) family = f;
    for (double f : {30.0, 60.0, 120.0, 240.0})
        if (family == 0 && (fast <= f * 1.12 || f == 240.0)) family = f;
    // 29.97 or 30: as those of its frames that keep to it say.
    t.rate = Rational{int(family), 1};
    if (std::fmod(family, 25.0) != 0)
        if (const Steady s = steadyAt(between, family, tick); s.frames > 0) {
            const double mean = s.length / double(s.frames);
            if (std::fabs(mean - 1.001 / family) < std::fabs(mean - 1 / family)) t.rate = Rational{int(family) * 1000, 1001};
        }
    return t;
}

FrameTiming readFrameTiming(AVFormatContext* fmt, int stream, const std::string& path, bool whole) {
    if (!fmt || stream < 0 || stream >= int(fmt->nb_streams) || (!holdsTable(fmt) && !holdsTimes(fmt))) return {};
    const std::string file = uninterpretedPath(path);
    const QFileInfo info(QString::fromStdString(file));
    const qint64 size = info.size(), changed = info.lastModified().toMSecsSinceEpoch();
    {
        std::lock_guard lock(gMutex);
        const auto it = gKept.find(file);
        if (it != gKept.end() && it->second.size == size && it->second.changed == changed && it->second.stream == stream && (it->second.whole || !whole))
            return it->second.timing;
    }
    AVStream* st = fmt->streams[stream];
    const AVRational guess = av_guess_frame_rate(fmt, st, nullptr);
    const Rational stated = guess.num > 0 && guess.den > 0 ? Rational{guess.num, guess.den} : Rational{0, 1};
    double tick = av_q2d(st->time_base), end = 0;
    std::vector<int64_t> times;
    if (holdsTable(fmt)) {
        const int n = avformat_index_get_entries_count(st);
        times.reserve(size_t(std::max(0, n)));
        for (int i = 0; i < n; ++i)
            if (const AVIndexEntry* e = avformat_index_get_entry(st, i); e && !(e->flags & AVINDEX_DISCARD_FRAME)) times.push_back(e->timestamp);
        // (a file in fragments: the table grows as it is read)
        if (st->duration > 0 && !times.empty() && double(times.back() - times.front()) < 0.5 * double(st->duration)) times.clear();
    }
    bool sampled = false;
    if (times.size() < 3 || whole) {
        std::vector<int64_t> read;
        double clock = tick;
        if (sampleTimes(file, stream, whole, read, clock, end)) times = std::move(read), tick = clock, sampled = true;
    }
    FrameTiming t = frameTimingFrom(betweenOf(std::move(times), tick), stated, tick);
    if (sampled && whole) t.length = end;
    std::lock_guard lock(gMutex);
    if (gKept.size() > 4096) gKept.clear();
    gKept[file] = {size, changed, stream, whole, t};
    return t;
}

Rational decodingRate(AVFormatContext* fmt, int stream, const std::string& path) {
    const AVRational guess = av_guess_frame_rate(fmt, fmt->streams[stream], nullptr);
    const double fps = guess.num > 0 && guess.den > 0 ? av_q2d(guess) : 0;
    // (Matroska without a frame duration gives its clock, 1000; a recording that is mostly still, a frame every few
    // seconds: a quarter of which would show each frame long before its time)
    if (fps < 5 || fps > 250)
        if (const FrameTiming t = readFrameTiming(fmt, stream, path, false); t.rate.valid()) return t.rate;
    return fps > 0 ? Rational{guess.num, guess.den} : Rational{0, 1};
}

double frameLeadFor(Rational rate, Rational decoded, bool variable, double offset) {
    if (!rate.valid()) return 0;
    // A steady clip's pictures all come the same way off the beat: only between a quarter and half a frame after it are
    // they shown a frame late, and they are then let in with room to spare for the clock's rounding.
    const double phase = offset - std::floor(offset);
    if (!variable && (phase < 0.2 || phase >= 0.5)) return 0;
    return (variable ? 0.5 : 0.6) / rate.toDouble() - 0.25 / std::max(1.0, decoded.valid() ? decoded.toDouble() : 25.0);
}

double pictureMoment(const MediaItem& m, const std::string& path, double seconds) {
    if (m.frameLead == 0 || m.kind != MediaKind::Video || (!m.proxyPath.empty() && path == m.proxyPath)) return seconds;
    return std::max(0.0, seconds + m.frameLead);
}

bool variableRateText(const MediaItem& m, std::string& slowest, std::string& fastest) {
    if (m.fastestFps <= 0) return false;
    auto text = [](double fps) {
        char buf[32];
        if (fps >= 9.95 || std::fabs(fps - std::round(fps)) < 0.05) std::snprintf(buf, sizeof buf, "%d", int(std::lround(fps)));
        else std::snprintf(buf, sizeof buf, "%.*f", fps < 0.095 ? 2 : 1, fps);
        return std::string(buf);
    };
    slowest = text(m.slowestFps), fastest = text(m.fastestFps);
    return true;
}

}  // namespace montage
