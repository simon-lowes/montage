// Montage — when a video file's frames are shown (see FrameTiming.h).
#include "FrameTiming.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QHash>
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
    bool cutShort = false;     // only its first part was read
    size_t head = 0;           // its first bytes (a recorder writes them anew when it is done)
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

std::vector<double> betweenOf(const std::vector<int64_t>& times, double tick) {  // (in order)
    std::vector<double> out;
    for (size_t i = 1; i < times.size(); ++i)
        if (times[i] > times[i - 1]) out.push_back(double(times[i] - times[i - 1]) * tick);
    return out;
}

size_t headOf(const std::string& file) {
    QFile f(QString::fromStdString(file));
    return f.open(QIODevice::ReadOnly) ? qHash(f.read(64 * 1024)) : 0;
}

// The packets' times, read from a second look at the file: as much as says how its frames come. `cutShort` when that is
// not all of it.
bool sampleTimes(const std::string& path, int stream, std::vector<int64_t>& times, double& tick, bool& cutShort) {
    AVFormatContext* fmt = nullptr;
    if (openMediaInput(&fmt, path) < 0) return false;
    AVPacket* pkt = av_packet_alloc();
    const bool ok = pkt && (std::strstr(fmt->iformat->name, "matroska") || avformat_find_stream_info(fmt, nullptr) >= 0) && stream < int(fmt->nb_streams);
    if (ok) {
        constexpr int64_t kBytes = int64_t(64) << 20;
        constexpr size_t kFrames = 6000;
        tick = av_q2d(fmt->streams[stream]->time_base);
        while (av_read_frame(fmt, pkt) >= 0) {
            const int64_t at = pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts;
            if (pkt->stream_index == stream && at != AV_NOPTS_VALUE) times.push_back(at);
            av_packet_unref(pkt);
            if (times.size() >= kFrames || (fmt->pb && avio_tell(fmt->pb) > kBytes)) {
                cutShort = true;
                break;
            }
        }
    }
    av_packet_free(&pkt);
    avformat_close_input(&fmt);
    return ok;
}

// A Matroska file's head, up to its first cluster, and what follows a later one, read as one file: its clusters each say
// their own time, so one can be read without those before it.
struct HeadAndTail {
    QFile file;
    qint64 head = 0, tail = 0, at = 0;  // where the first cluster is, where reading goes on, and how much has been read
    static int read(void* opaque, uint8_t* to, int size) {
        auto& f = *static_cast<HeadAndTail*>(opaque);
        const qint64 from = f.at < f.head ? f.at : f.tail + (f.at - f.head);
        const qint64 most = f.at < f.head ? std::min<qint64>(size, f.head - f.at) : size;
        const qint64 got = f.file.seek(from) ? f.file.read(reinterpret_cast<char*>(to), most) : -1;
        if (got <= 0) return got == 0 ? AVERROR_EOF : AVERROR(EIO);
        f.at += got;
        return int(got);
    }
};

// Where the first cluster in `bytes` starts, -1 for none. Its mark can turn up in other data (and the file's index names
// it): it is followed by the cluster's size and, among its first few items, its time.
qint64 clusterIn(const QByteArray& bytes) {
    const auto* d = reinterpret_cast<const uint8_t*>(bytes.constData());
    const qint64 n = bytes.size();
    // A size as Matroska writes it: as many leading zero bits as bytes follow the first. (-1: cut off, -2: not said)
    auto sizeAt = [&](qint64& i) -> int64_t {
        if (i >= n || !d[i]) return -1;
        int length = 1;
        while (!(d[i] & (0x80 >> (length - 1)))) ++length;
        if (i + length > n) return -1;
        uint64_t v = d[i] & ((0x80u >> (length - 1)) - 1);
        bool unknown = v == (0x80u >> (length - 1)) - 1;
        for (int k = 1; k < length; ++k) v = v << 8 | d[i + k], unknown = unknown && d[i + k] == 0xff;
        i += length;
        return unknown ? -2 : int64_t(v);
    };
    for (qint64 from = 0; (from = bytes.indexOf(QByteArrayLiteral("\x1f\x43\xb6\x75"), from)) >= 0; ++from) {
        qint64 i = from + 4;
        if (sizeAt(i) == -1) continue;
        for (int item = 0; item < 4 && i < n; ++item) {
            const uint8_t id = d[i++];
            const int64_t size = sizeAt(i);
            if (id == 0xe7 && size >= 1 && size <= 8) return from;
            if ((id != 0xbf && id != 0xa7 && id != 0xab && id != 0xec) || size < 0) break;  // (a checksum, its place, the last one's size, room left)
            i += size;
        }
    }
    return -1;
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
    // 29.97 or 30: a thousandth apart, less than frames wander.
    const Rational whole{int(family), 1}, drop{int(family) * 1000, 1001};
    t.rate = whole;
    if (std::fmod(family, 25.0) == 0) return t;
    const Steady s = steadyAt(between, family, tick);
    if (s.frames == 0) return t;
    double mean = s.length / double(s.frames);
    // Where nearly all of them keep to it, or lose one of its beats now and then, as the whole run says: one long gap and
    // the short one after it make up for each other (leaving out those furthest off would lean to one side).
    double beats = 0, length = 0, squares = 0;
    size_t kept = 0;
    for (double d : between) {
        const double n = std::max(1.0, std::round(d * family)), off = d - n / family;
        if (std::fabs(off) * family < 0.2) ++kept, beats += n, length += d, squares += off * off;
    }
    if (double(kept) >= 0.9 * double(between.size())) {
        mean = length / beats;
        // The header, where it says one of the two and the run cannot tell them apart.
        const double noise = 2 * std::sqrt(squares) / double(kept);
        const bool either = std::fabs(mean - 1 / family) <= noise && std::fabs(mean - 1.001 / family) <= noise;
        if (either && (stated == whole || stated == drop)) {
            t.rate = stated;
            return t;
        }
    }
    if (std::fabs(mean - 1.001 / family) < std::fabs(mean - 1 / family)) t.rate = drop;
    return t;
}

FrameTiming readFrameTiming(AVFormatContext* fmt, int stream, const std::string& path) {
    if (!fmt || stream < 0 || stream >= int(fmt->nb_streams) || (!holdsTable(fmt) && !holdsTimes(fmt))) return {};
    const std::string file = uninterpretedPath(path);
    const QFileInfo info(QString::fromStdString(file));
    const qint64 size = info.size(), changed = info.lastModified().toMSecsSinceEpoch();
    Kept kept;
    {
        std::lock_guard lock(gMutex);
        if (const auto it = gKept.find(file); it != gKept.end()) kept = it->second;
    }
    if (kept.stream == stream && kept.size == size && kept.changed == changed) return kept.timing;
    AVStream* st = fmt->streams[stream];
    const AVRational guess = av_guess_frame_rate(fmt, st, nullptr);
    const Rational stated = guess.num > 0 && guess.den > 0 ? Rational{guess.num, guess.den} : Rational{0, 1};
    double tick = av_q2d(st->time_base);
    std::vector<int64_t> times;
    if (holdsTable(fmt)) {
        const int n = avformat_index_get_entries_count(st);
        times.reserve(size_t(std::max(0, n)));
        for (int i = 0; i < n; ++i)
            if (const AVIndexEntry* e = avformat_index_get_entry(st, i); e && !(e->flags & AVINDEX_DISCARD_FRAME)) times.push_back(e->timestamp);
        // (a file in fragments: the table grows as it is read)
        if (st->duration > 0 && !times.empty() && double(times.back() - times.front()) < 0.5 * double(st->duration)) times.clear();
    }
    bool cutShort = false;
    size_t head = 0;
    if (times.size() < 3) {
        head = headOf(file);
        // (a recording that has grown since: the part read of it is as it was)
        if (kept.stream == stream && kept.cutShort && size > kept.size && head == kept.head) {
            std::lock_guard lock(gMutex);
            kept.size = size, kept.changed = changed;
            gKept[file] = kept;
            return kept.timing;
        }
        std::vector<int64_t> read;
        double clock = tick;
        if (sampleTimes(file, stream, read, clock, cutShort)) times = std::move(read), tick = clock;
    }
    std::sort(times.begin(), times.end());
    if (cutShort) {
        // Frames are stored in the order they are decoded: the last ones read have others missing between them, up to the
        // 16 a frame can be held back by. Too few left say nothing.
        times.resize(times.size() > 16 ? times.size() - 16 : 0);
        if (times.size() < 25) times.clear();
    }
    const FrameTiming t = frameTimingFrom(betweenOf(times, tick), stated, tick);
    std::lock_guard lock(gMutex);
    if (gKept.size() > 4096) gKept.clear();
    gKept[file] = {size, changed, stream, cutShort, head, t};
    return t;
}

double lengthFromItsEnd(const AVFormatContext* fmt, const std::string& path) {
    if (!fmt || !fmt->iformat || !fmt->iformat->name || !std::strstr(fmt->iformat->name, "matroska")) return 0;
    HeadAndTail f;
    f.file.setFileName(QString::fromStdString(uninterpretedPath(path)));
    if (!f.file.open(QIODevice::ReadOnly)) return 0;
    const qint64 size = f.file.size();
    f.head = clusterIn(f.file.read(16 << 20));
    if (f.head < 0) return 0;
    const double origin = fmt->start_time == AV_NOPTS_VALUE ? 0 : double(fmt->start_time) / AV_TIME_BASE;
    for (const qint64 window : {qint64(4) << 20, qint64(16) << 20, qint64(64) << 20}) {
        f.tail = std::max(f.head, size - window);
        if (f.tail > f.head) {
            if (!f.file.seek(f.tail)) return 0;
            const qint64 in = clusterIn(f.file.read(window));
            if (in < 0) continue;  // (one cluster longer than this)
            f.tail += in;
        }
        f.at = 0;
        constexpr int kBuffer = 1 << 16;
        AVIOContext* io = avio_alloc_context(static_cast<uint8_t*>(av_malloc(kBuffer)), kBuffer, 0, &f, &HeadAndTail::read, nullptr, nullptr);
        AVFormatContext* in = avformat_alloc_context();
        AVPacket* pkt = av_packet_alloc();
        double end = -1;
        if (io && in && pkt) {
            in->pb = io;
            in->flags |= AVFMT_FLAG_CUSTOM_IO;
            if (avformat_open_input(&in, nullptr, av_find_input_format("matroska"), nullptr) >= 0)  // (freed by it when it fails)
                while (av_read_frame(in, pkt) >= 0) {
                    const AVStream* st = in->streams[pkt->stream_index];
                    const int64_t at = pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts;
                    const AVMediaType kind = st->codecpar->codec_type;
                    if (at != AV_NOPTS_VALUE && (kind == AVMEDIA_TYPE_VIDEO || kind == AVMEDIA_TYPE_AUDIO))
                        end = std::max(end, double(at + std::max<int64_t>(0, pkt->duration)) * av_q2d(st->time_base));
                    av_packet_unref(pkt);
                }
        }
        av_packet_free(&pkt);
        avformat_close_input(&in);
        if (io) av_freep(&io->buffer);
        avio_context_free(&io);
        if (end > origin) return end - origin;
        if (f.tail == f.head) break;
    }
    return 0;
}

double frameLeadFor(Rational rate, Rational stated, bool variable, double offset) {
    if (!rate.valid()) return 0;
    const double frame = 1 / rate.toDouble(), quarter = 0.25 / std::max(1.0, stated.valid() ? stated.toDouble() : 25.0);
    if (variable) return 0.5 * frame - quarter;
    // A steady clip's pictures all come the same way off the beat: only between a quarter and half a frame after it are
    // they shown a frame late, and they are then let in with room to spare for the clock's rounding.
    const double phase = offset - std::floor(offset);
    if (phase >= 0.2 && phase < 0.5) return 0.6 * frame - quarter;
    // On the beat: a quarter of a frame, of its own rate's.
    const double lead = 0.25 * frame - quarter;
    return std::fabs(lead) < 0.02 * frame ? 0 : lead;
}

namespace {
bool leads(const MediaItem& m, const std::string& path) {
    return m.frameLead != 0 && m.kind == MediaKind::Video && (m.proxyPath.empty() || path != m.proxyPath);
}
}  // namespace

double pictureMoment(const MediaItem& m, const std::string& path, double seconds) { return leads(m, path) ? seconds + m.frameLead : seconds; }

double frameMoment(const MediaItem& m, const std::string& path, double frame) {
    const double fps = m.fps.valid() ? m.fps.toDouble() : 25.0;
    return leads(m, path) ? frame / fps + m.frameLead : (frame + 0.25) / fps;
}

FramesOf::FramesOf(const MediaItem& m, std::string file) : path(std::move(file)) {
    if (m.kind != MediaKind::Video) return;
    if (m.fps.valid()) fps = m.fps.toDouble();
    if (leads(m, path)) lead = m.frameLead;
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
