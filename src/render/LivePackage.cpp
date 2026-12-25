#include "LivePackage.h"

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QLocale>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <future>
#include <map>
#include <mutex>
#include <set>
#include <string_view>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <io.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "core/Captions.h"
#include "core/Cea708.h"
#include "core/Surround.h"
#include "media/Loudness.h"
#include "media/ThreadScheduling.h"
#include "render/Ac3.h"
#include "render/ImageSubtitles.h"
#include "render/LiveShots.h"
#include "render/Scte35.h"
#include "render/TsSegments.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/audio_fifo.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

namespace montage {

namespace {

using Clock = std::chrono::steady_clock;

std::string averr(int code) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {0};
    av_strerror(code, buf, sizeof buf);
    return buf;
}

std::string fmt(const char* f, double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, f, v);
    return buf;
}

std::string quoted(const std::string& s) {
    std::string o = "\"";
    for (char c : s)
        if (c != '"' && c != '\n' && c != '\r') o += c;
    return o + "\"";
}

std::string xmlEscape(const std::string& s) {
    std::string o;
    for (char c : s) o += c == '&' ? "&amp;" : c == '<' ? "&lt;" : c == '>' ? "&gt;" : c == '"' ? "&quot;" : std::string(1, c);
    return o;
}

std::string isoDate(int64_t ms) { return QDateTime::fromMSecsSinceEpoch(ms).toUTC().toString("yyyy-MM-ddTHH:mm:ss.zzzZ").toStdString(); }

int64_t wallMs() { return QDateTime::currentMSecsSinceEpoch(); }

// Written whole under a temporary name, then renamed into place: a player never reads half of it.
bool writeAtomically(const std::string& path, const void* data, size_t n) {
    const std::string tmp = path + ".tmp";
    {
        QFile f(QString::fromStdString(tmp));
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
        if (f.write(static_cast<const char*>(data), qint64(n)) != qint64(n)) return false;
    }
#ifdef _WIN32
    // (replaced in one step; refused while another program has the old one open without sharing its deletion, as the
    // origin's own reads and a virus scanner's do for a moment, so tried again for up to two seconds)
    const std::wstring from = QString::fromStdString(tmp).toStdWString(), to = QString::fromStdString(path).toStdWString();
    for (int i = 0; i < 400; ++i) {
        if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
        Sleep(5);
    }
    return false;
#else
    return std::rename(tmp.c_str(), path.c_str()) == 0;
#endif
}
bool writeAtomically(const std::string& path, const std::string& text) { return writeAtomically(path, text.data(), text.size()); }

std::vector<uint8_t> boxPayload(const uint8_t* d, size_t n, const char* type) {
    for (size_t i = 4; i + 4 <= n; ++i) {
        if (std::memcmp(d + i, type, 4) != 0) continue;
        const uint32_t size = uint32_t(d[i - 4]) << 24 | uint32_t(d[i - 3]) << 16 | uint32_t(d[i - 2]) << 8 | d[i - 1];
        if (size < 8 || i - 4 + size > n) continue;
        return {d + i + 4, d + i - 4 + size};
    }
    return {};
}

std::string pathName(const std::string& s) {
    std::string o;
    for (char c : s) o += std::isalnum(static_cast<unsigned char>(c)) || c == '-' ? c : '_';
    return o.empty() ? "und" : o;
}

std::string segName(int64_t k, const char* ext) {
    char b[48];
    std::snprintf(b, sizeof b, "seg%05lld.%s", static_cast<long long>(k), ext);
    return b;
}
std::string partName(int64_t k, int j) {
    char b[48];
    std::snprintf(b, sizeof b, "seg%05lld.%d.m4s", static_cast<long long>(k), j + 1);
    return b;
}

// ISO BMFF boxes, written by hand where FFmpeg's muxer has no say: DASH events (emsg) and IMSC 1 in fragmented MP4.
void put32(std::vector<uint8_t>& b, uint32_t v) {
    for (int i = 3; i >= 0; --i) b.push_back(uint8_t(v >> (8 * i)));
}
void put64(std::vector<uint8_t>& b, uint64_t v) {
    put32(b, uint32_t(v >> 32));
    put32(b, uint32_t(v));
}
void put16(std::vector<uint8_t>& b, uint16_t v) {
    b.push_back(uint8_t(v >> 8));
    b.push_back(uint8_t(v));
}
void putText(std::vector<uint8_t>& b, const std::string& s) {
    b.insert(b.end(), s.begin(), s.end());
    b.push_back(0);
}
std::vector<uint8_t> box(const char* type, const std::vector<uint8_t>& payload, int version = -1, uint32_t flags = 0) {
    std::vector<uint8_t> b;
    put32(b, uint32_t(8 + (version >= 0 ? 4 : 0) + payload.size()));
    b.insert(b.end(), type, type + 4);
    if (version >= 0) put32(b, uint32_t(version) << 24 | (flags & 0xffffff));
    b.insert(b.end(), payload.begin(), payload.end());
    return b;
}
std::vector<uint8_t> join(std::initializer_list<std::vector<uint8_t>> parts) {
    std::vector<uint8_t> o;
    for (const auto& p : parts) o.insert(o.end(), p.begin(), p.end());
    return o;
}

// A DASH event message box (ISO/IEC 23009-1 5.10.3.3, version 1: its time on the track's timeline), as a CMAF
// chunk carries it before its moof.
std::vector<uint8_t> emsgBox(uint32_t timescale, uint64_t time, uint32_t duration, uint32_t id, const std::string& scheme, const std::string& value,
                             const std::vector<uint8_t>& message) {
    std::vector<uint8_t> p;
    put32(p, timescale);
    put64(p, time);
    put32(p, duration);
    put32(p, id);
    putText(p, scheme);
    putText(p, value);
    p.insert(p.end(), message.begin(), message.end());
    return box("emsg", p, 1);
}

const char* const kScte35Scheme = "urn:scte:scte35:2013:bin";

// IMSC 1 in fragmented MP4 (ISO/IEC 14496-30: an XMLSubtitleSampleEntry, stpp), one TTML document a segment, its
// times on the track's timeline (milliseconds from the presentation's 0), as DASH players take live captions.
std::vector<uint8_t> stppInit(const std::string& language) {
    std::vector<uint8_t> matrix;
    for (uint32_t v : {0x10000u, 0u, 0u, 0u, 0x10000u, 0u, 0u, 0u, 0x40000000u}) put32(matrix, v);
    std::vector<uint8_t> ftyp = {'i', 's', 'o', '6'};
    put32(ftyp, 0);
    for (const char* t : {"iso6", "cmfc", "dash"}) ftyp.insert(ftyp.end(), t, t + 4);
    std::vector<uint8_t> mvhd;
    put32(mvhd, 0), put32(mvhd, 0), put32(mvhd, 1000), put32(mvhd, 0), put32(mvhd, 0x10000), put16(mvhd, 0x100), put16(mvhd, 0);
    put32(mvhd, 0), put32(mvhd, 0);
    mvhd.insert(mvhd.end(), matrix.begin(), matrix.end());
    for (int i = 0; i < 6; ++i) put32(mvhd, 0);
    put32(mvhd, 2);
    std::vector<uint8_t> tkhd;
    put32(tkhd, 0), put32(tkhd, 0), put32(tkhd, 1), put32(tkhd, 0), put32(tkhd, 0), put32(tkhd, 0), put32(tkhd, 0);
    put16(tkhd, 0), put16(tkhd, 0), put16(tkhd, 0), put16(tkhd, 0);
    tkhd.insert(tkhd.end(), matrix.begin(), matrix.end());
    put32(tkhd, 0), put32(tkhd, 0);
    // (the language packed as ISO 639-2/T, three letters of five bits)
    std::string lang = "und";
    const std::string primary = language.substr(0, language.find('-'));
    if (const char* three = iso639_2(primary)) lang = three;
    if (lang.size() != 3 || !std::all_of(lang.begin(), lang.end(), [](char c) { return c >= 'a' && c <= 'z'; })) lang = "und";
    std::vector<uint8_t> mdhd;
    put32(mdhd, 0), put32(mdhd, 0), put32(mdhd, 1000), put32(mdhd, 0);
    put16(mdhd, uint16_t(((lang[0] - 0x60) & 31) << 10 | ((lang[1] - 0x60) & 31) << 5 | ((lang[2] - 0x60) & 31)));
    put16(mdhd, 0);
    std::vector<uint8_t> hdlr;
    put32(hdlr, 0);
    hdlr.insert(hdlr.end(), {'s', 'u', 'b', 't'});
    put32(hdlr, 0), put32(hdlr, 0), put32(hdlr, 0);
    putText(hdlr, "Captions");
    std::vector<uint8_t> dref;
    put32(dref, 1);
    const std::vector<uint8_t> url = box("url ", {}, 0, 1);
    dref.insert(dref.end(), url.begin(), url.end());
    std::vector<uint8_t> stpp(6, 0);
    put16(stpp, 1);
    putText(stpp, "http://www.w3.org/ns/ttml");
    putText(stpp, "");
    putText(stpp, "");
    std::vector<uint8_t> stsd;
    put32(stsd, 1);
    const std::vector<uint8_t> entry = box("stpp", stpp);
    stsd.insert(stsd.end(), entry.begin(), entry.end());
    std::vector<uint8_t> none, stsz;
    put32(none, 0);
    put32(stsz, 0), put32(stsz, 0);
    const std::vector<uint8_t> stbl = box("stbl", join({box("stsd", stsd, 0), box("stts", none, 0), box("stsc", none, 0), box("stsz", stsz, 0), box("stco", none, 0)}));
    const std::vector<uint8_t> minf = box("minf", join({box("sthd", {}, 0), box("dinf", box("dref", dref, 0)), stbl}));
    const std::vector<uint8_t> mdia = box("mdia", join({box("mdhd", mdhd, 0), box("hdlr", hdlr, 0), minf}));
    std::vector<uint8_t> trex;
    put32(trex, 1), put32(trex, 1), put32(trex, 0), put32(trex, 0), put32(trex, 0);
    const std::vector<uint8_t> moov = box("moov", join({box("mvhd", mvhd, 0), box("trak", join({box("tkhd", tkhd, 0, 3), mdia})), box("mvex", box("trex", trex, 0))}));
    return join({box("ftyp", ftyp), moov});
}
std::vector<uint8_t> stppSegment(uint32_t sequence, uint64_t startMs, uint32_t durationMs, const std::string& document) {
    std::vector<uint8_t> mfhd, tfhd, tfdt, trun;
    put32(mfhd, sequence);
    put32(tfhd, 1);
    put64(tfdt, startMs);
    put32(trun, 1);
    const size_t trunAt = trun.size();
    put32(trun, 0);  // (the data offset, set below)
    put32(trun, durationMs);
    put32(trun, uint32_t(document.size()));
    auto moofOf = [&] { return box("moof", join({box("mfhd", mfhd, 0), box("traf", join({box("tfhd", tfhd, 0, 0x020000), box("tfdt", tfdt, 1), box("trun", trun, 0, 0x000301)}))})); };
    const uint32_t offset = uint32_t(moofOf().size() + 8);
    for (int i = 0; i < 4; ++i) trun[trunAt + size_t(i)] = uint8_t(offset >> (8 * (3 - i)));
    std::vector<uint8_t> mdat(document.begin(), document.end());
    return join({moofOf(), box("mdat", mdat)});
}

// One rendition's CMAF: the initialisation segment, then chunks (moof + mdat), each appended to its segment's file
// as it is made (and, with parts, written as a part file too).
class LiveCmaf {
public:
    ~LiveCmaf() {
        if (oc_) {
            if (oc_->pb) {
                uint8_t* b = nullptr;
                avio_close_dyn_buf(oc_->pb, &b);
                av_free(b);
                oc_->pb = nullptr;
            }
            avformat_free_context(oc_);
        }
    }
    bool open(const std::string& dir, const AVCodecParameters* par, AVRational tb, std::string* why) {
        dir_ = dir;
        delayed_ = par->codec_id == AV_CODEC_ID_AC3 || par->codec_id == AV_CODEC_ID_EAC3;
        if (avformat_alloc_output_context2(&oc_, nullptr, "mp4", nullptr) < 0 || !oc_) return *why = "cannot make an MP4 muxer", false;
        oc_->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;
        st_ = avformat_new_stream(oc_, nullptr);
        if (!st_ || avcodec_parameters_copy(st_->codecpar, par) < 0) return *why = "cannot add the stream", false;
        st_->codecpar->codec_tag = par->codec_id == AV_CODEC_ID_HEVC ? MKTAG('h', 'v', 'c', '1') : 0;
        st_->time_base = tb;
        AVDictionary* opts = nullptr;
        av_dict_set(&opts, "movflags",
                    delayed_ ? "+frag_custom+empty_moov+delay_moov+default_base_moof+skip_trailer" : "+frag_custom+empty_moov+default_base_moof+skip_trailer", 0);
        if (int rc = avio_open_dyn_buf(&oc_->pb); rc < 0) return *why = averr(rc), false;
        const int rc = avformat_write_header(oc_, &opts);
        av_dict_free(&opts);
        if (rc < 0) return *why = "cannot start the MP4 fragments: " + averr(rc), false;
        uint8_t* b = nullptr;
        const int n = avio_close_dyn_buf(oc_->pb, &b);
        oc_->pb = nullptr;
        init.assign(b, b + std::max(0, n));
        av_free(b);
        timescale = st_->time_base;
        if (!delayed_ && !writeAtomically(dir_ + "/init.mp4", init.data(), init.size())) return *why = "cannot write " + dir_ + "/init.mp4", false;
        return true;
    }
    bool chunkOpen() const { return oc_ && oc_->pb; }
    // Its samples keep their own decode times (a track joining late), rather than starting from 0: called before the
    // first sample.
    void keepTimes() {
        if (!oc_) return;
        oc_->avoid_negative_ts = AVFMT_AVOID_NEG_TS_MAKE_NON_NEGATIVE;
        av_opt_set(oc_->priv_data, "movflags", "+frag_discont", 0);
    }
    // A packet (its times in `from`) into the chunk being made.
    bool write(AVPacket* pkt, AVRational from, std::string* why) {
        if (!oc_->pb) {
            if (int rc = avio_open_dyn_buf(&oc_->pb); rc < 0) return *why = averr(rc), false;
            chunkStart = INT64_MAX, chunkEnd = INT64_MIN;
        }
        av_packet_rescale_ts(pkt, from, st_->time_base);
        pkt->stream_index = 0;
        chunkStart = std::min(chunkStart, pkt->pts);
        chunkEnd = std::max(chunkEnd, pkt->pts + std::max<int64_t>(pkt->duration, 0));
        if (int rc = av_write_frame(oc_, pkt); rc < 0) return *why = "cannot write a sample: " + averr(rc), false;
        return true;
    }
    // The chunk made: appended to segment `k`'s file (`partFile`: written as that part's file too), after `prefix`
    // (event messages, before its moof).
    bool chunk(int64_t k, const std::string& partFile, std::string* why, const std::vector<uint8_t>& prefix = {}) {
        if (!chunkOpen()) return true;
        int64_t head = 0;
        if (delayed_ && init.empty()) {
            av_write_frame(oc_, nullptr);  // (the first flush writes the header alone)
            head = avio_tell(oc_->pb);
        }
        av_write_frame(oc_, nullptr);
        uint8_t* b = nullptr;
        const int n = avio_close_dyn_buf(oc_->pb, &b);
        oc_->pb = nullptr;
        const int64_t total = std::max(0, n);
        bool ok = true;
        if (head > 0) {
            init.assign(b, b + std::min(head, total));
            ok = writeAtomically(dir_ + "/init.mp4", init.data(), init.size());
            if (!ok) *why = "cannot write " + dir_ + "/init.mp4";
        }
        const uint8_t* c = b + std::min(head, total);
        size_t size = size_t(total - std::min(head, total));
        std::vector<uint8_t> withPrefix;
        if (!prefix.empty()) {
            withPrefix = prefix;
            withPrefix.insert(withPrefix.end(), c, c + size);
            c = withPrefix.data(), size = withPrefix.size();
        }
        if (ok && !partFile.empty() && !(ok = writeAtomically(dir_ + "/" + partFile, c, size))) *why = "cannot write " + dir_ + "/" + partFile;
        if (ok && fileFor_ != k) {
            file_ = std::make_unique<QFile>(QString::fromStdString(dir_ + "/" + segName(k, "m4s")));
            fileFor_ = k;
            if (!file_->open(QIODevice::WriteOnly | QIODevice::Truncate)) ok = false, *why = "cannot write " + dir_ + "/" + segName(k, "m4s");
        }
        if (ok && (file_->write(reinterpret_cast<const char*>(c), qint64(size)) != qint64(size) || !file_->flush()))
            ok = false, *why = "cannot write " + dir_ + "/" + segName(k, "m4s");
        av_free(b);
        return ok;
    }
    void endSegment() {
        file_.reset();
        fileFor_ = -1;
    }
    double seconds(int64_t t) const { return double(t) * timescale.num / timescale.den; }

    std::vector<uint8_t> init;
    AVRational timescale{1, 1};
    int64_t chunkStart = 0, chunkEnd = 0;

private:
    std::string dir_;
    bool delayed_ = false;
    AVFormatContext* oc_ = nullptr;
    AVStream* st_ = nullptr;
    std::unique_ptr<QFile> file_;
    int64_t fileFor_ = -1;
};

struct Part {
    double seconds = 0;
    bool independent = false;
};

struct Segment {
    int64_t number = 0;
    double start = 0, seconds = 0;  // presentation, from the first picture
    std::vector<Part> parts;
    bool complete = false;
};

struct Rendition {
    std::string name, codecs;
    bool video = true;
    bool text = false;              // captions (WebVTT segments for HLS, IMSC 1 in fragmented MP4 for DASH)
    int track = 0;                  // sound: the feed's stream
    std::string language, label;    // sound and captions
    std::vector<uint8_t> emsg;      // event messages for its next chunk (pictures)
    uint32_t textSequence = 0;      // captions: the IMSC fragments' numbers
    std::string ccId;               // captions: the feed's caption service or channel it carries ("" not chosen yet)
    bool due = false;               // its playlist to be written in the next pass
    int64_t joinSample = -1;        // sound joining late: its first sample (a segment's start)
    bool ended = false;             // its playlist ended (kept so when the others' are written after)
    // Pictures.
    StreamingRung rung;
    int64_t rate = 0;               // the bit rate it is coded at now (set per shot: the shot's; else the rung's)
    // The decoder's buffer as the stream has filled it (bits, at the rung's peak rate, after the last picture taken
    // out; -1 before the first): an encoder started again for a new rate starts from it, so the stream stays within
    // the buffer across the change.
    double vbvFill = -1;
    int width = 0, height = 0;
    AVCodecContext* enc = nullptr;
    SwsContext* sws = nullptr;
    int swsKey[3] = {0, 0, -1};
    AVFrame* frame = nullptr;
    // Sound.
    std::unique_ptr<Eac3Extended> extended;
    SwrContext* swr = nullptr;
    AVAudioFifo* fifo = nullptr;
    int frameSize = 1024, channels = 2, sampleRate = 48000;
    int64_t nextPts = 0;
    AVChannelLayout layout{};
    std::unique_ptr<LoudnessMeter> loudness;  // (AC-3 and E-AC-3: the dialogue level, measured as it goes)
    std::vector<double> weights;
    int dialnorm = -24;
    // Out.
    AVPacket* pkt = nullptr;
    std::unique_ptr<LiveCmaf> cmaf;
    std::unique_ptr<TsSegmenter> ts;
    std::deque<Segment> segments;  // the newest last (the one being made, while not complete)
    int64_t current = 0;           // the segment being made (from 1), 0 before the first
    int part = -1;                 // its part being made
    double chunkSeconds = 0;       // the samples' in the chunk being made
    bool chunkHasData = false;
    double segmentSoFar = 0;       // the chunks' finished in the segment being made
    double soundStart = -1;        // the first packet's time (sound)
    bool firstChunkOfSegment = true;
    std::string error;
    ~Rendition() {
        avcodec_free_context(&enc);
        sws_freeContext(sws);
        av_frame_free(&frame);
        swr_free(&swr);
        if (fifo) av_audio_fifo_free(fifo);
        av_packet_free(&pkt);
        av_channel_layout_uninit(&layout);
    }
};

struct Item {
    AVFrame* frame = nullptr;
    bool video = true;
    int track = 0;
    int fpsNum = 25, fpsDen = 1;
    bool end = false;
};

}  // namespace

struct LivePackager::State {
    LiveSettings set;
    std::string folder;
    std::thread thread;
    mutable std::mutex m;
    std::condition_variable cv;
    std::deque<Item> queue;
    LiveStatus st;
    std::set<std::string> growingFiles;
    bool stopping = false;

    // On the packager's thread.
    std::vector<std::unique_ptr<Rendition>> video, audio;
    bool opened = false, failed = false, mastered = false;
    AVRational fps{25, 1};
    int64_t ast = 0;                  // the wall clock at the presentation's 0, ms (fixed once a playlist or the MPD states it)
    // The earliest the pictures came against their times: each picture's arrival less its time in the presentation,
    // the least of those until the timeline is first stated (so a recorder's first pictures, handed over together
    // as it catches up with the feed, do not put the presentation's 0 later than the pictures could be had). Nothing
    // is stated before the first segment is made, by when the feed has settled.
    int64_t epoch = INT64_MAX, firstPushed = AV_NOPTS_VALUE;
    bool published = false, firstSegment = false;
    int64_t encodedSegment = -1;  // the segment (from 0) of the last picture encoded
    int64_t firstPicture = 0;         // its number in the recording
    int64_t segFrames = 50, partFrames = 50;
    double segSeconds = 2, partSeconds = 2, partTarget = 2, soundPartTarget = 2;
    bool parts = false, ts = false, cmaf = true;
    std::vector<float> interleaved;
    std::unique_ptr<LiveShotMeter> shotMeter;  // (rungs set per shot)
    std::vector<LiveSoundTrack> tracks;  // (soundTracks: the feed's; empty, one; under m)
    bool tracksStated = false;
    std::vector<LiveSoundTrack> trackList;  // (the packager thread's copy, taken as it opens)

    // Captions: the feed's cc_data entries and when each came (seconds of the presentation), the last half minute
    // and more, decoded again at each segment's end; the caption renditions once listed, one for each caption service
    // and channel of the feed.
    std::deque<std::pair<double, CcTriplet>> cc;
    bool ccSeen = false;
    std::vector<std::unique_ptr<Rendition>> captions;
    // Each AdaptationSet's id in the MPD, given the first time its rendition is listed and kept: players match sets
    // by id from one update of the manifest to the next, so a sound stream that turns up late must not move them.
    std::map<std::string, int> dashSetIds;
    int setIdFor(const std::string& rendition) {
        auto [it, added] = dashSetIds.try_emplace(rendition, int(dashSetIds.size()) + 1);
        return it->second;
    }
    std::set<std::string> ccIds;  // (the services and channels seen, by CcCaptionStream::id)
    bool announceDue = false;     // a rendition joined: the multivariant playlist and the MPD again once it has a part

    // Cues: asked for (any thread, under m; a cue for the next picture gets its picture as it is pushed), and placed.
    struct Asked {
        LiveCue cue;
        int64_t picture = -1;  // (the recording's picture it is for, once known)
        bool fromFeed = false;
    };
    std::vector<Asked> asked;
    struct Placed {
        int id = 0;
        LiveCue cue;
        int64_t frame = 0, back = -1;  // the splice's picture and the return's (-1 not known), from the presentation's first
        std::vector<uint8_t> out, in;  // the SCTE 35 messages (the return's once known)
        bool fromFeed = false, late = false, keyframe = false, returned = false, signalled = false, inSignalled = false;
        bool returnSeen = false;  // the feed's return message came (its repeats passed over)
        int64_t placedAt = -1;    // the picture it was placed at
        // Cancelled by the feed after its event message was sent: the cancel sent to DASH players as an event of the
        // return's id from the cancel to where the splice was to be, which ends the break for them; nothing else of it
        // is listed.
        bool cancelled = false, cancelSignalled = false;
        int64_t cancelFrame = -1;
        std::vector<uint8_t> cancelMessage;
    };
    std::vector<Placed> placed;
    int nextCue = 1;
    int64_t encodedIndex = -1;  // the last picture encoded

    // Chapters: asked for (under m) and placed (seconds of the presentation).
    struct ChapterAsked {
        std::string title;
        double at = -1;
        int64_t picture = -1;
        std::string key;
        bool remove = false;  // (the one with this key taken off)
    };
    std::vector<ChapterAsked> chaptersAsked;
    struct Chapter {
        double at = 0;
        std::string title, key;
    };
    std::vector<Chapter> chapterList;
    double encodedEnd = 0;  // (the pictures encoded so far, seconds)

    ~State() {
        for (Item& i : queue) av_frame_free(&i.frame);
    }

    void setGrowing(const std::string& rel, bool on) {
        std::lock_guard lock(m);
        if (on) growingFiles.insert(rel);
        else growingFiles.erase(rel);
    }
    bool fail(const std::string& why) {
        std::lock_guard lock(m);
        if (st.error.empty()) st.error = why;
        failed = true;
        return false;
    }

    // ---- Opening ----

    bool openVideoEncoder(Rendition& r) {
        const AVCodec* codec = avcodec_find_encoder_by_name(r.rung.codec.c_str());
        avcodec_free_context(&r.enc);
        r.enc = codec ? avcodec_alloc_context3(codec) : nullptr;
        if (!r.enc) return fail("This build has no " + r.rung.codec + " encoder");
        AVCodecContext* e = r.enc;
        e->width = r.width, e->height = r.height;
        e->time_base = {fps.den, fps.num};
        e->framerate = fps;
        e->sample_aspect_ratio = {1, 1};
        e->pix_fmt = AV_PIX_FMT_YUV420P;
        e->color_primaries = AVCOL_PRI_BT709, e->color_trc = AVCOL_TRC_BT709, e->colorspace = AVCOL_SPC_BT709;
        e->color_range = AVCOL_RANGE_MPEG;
        e->chroma_sample_location = AVCHROMA_LOC_LEFT;
        e->bit_rate = r.rate > 0 ? r.rate : r.rung.bitrate;
        if (r.rung.codec != "libsvtav1") e->rc_max_rate = r.rung.bitrate * 3 / 2;
        e->rc_buffer_size = int(std::min<int64_t>(INT32_MAX, r.rung.bitrate));
        e->gop_size = int(segFrames * 2 + 1);  // (keyframes where forced: each segment's first picture)
        e->keyint_min = 1;
        e->max_b_frames = 0;
        e->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        AVDictionary* opts = nullptr;
        const std::string preset = set.preset.empty() ? "veryfast" : set.preset;
        if (r.rung.codec == "libsvtav1") {
            static const std::map<std::string, int> svt = {{"ultrafast", 12}, {"superfast", 11}, {"veryfast", 10}, {"faster", 9}, {"fast", 8},
                                                           {"medium", 6}, {"slow", 5}, {"slower", 4}, {"veryslow", 3}};
            const auto it = svt.find(preset);
            av_dict_set(&opts, "preset", it != svt.end() ? std::to_string(it->second).c_str() : preset.c_str(), 0);
            // (low delay: each picture coded as it comes, referring only back; a new encoder each segment starts it
            // on a keyframe, as SVT-AV1 takes no keyframe on request. At a constant rate (rc=2), set after FFmpeg's own
            // choice, as the browser review does: FFmpeg asks for VBR whenever the peak rate is not the rate, and later
            // SVT-AV1 releases (4.x) refuse VBR in low delay, where 1.x let it pass.)
            av_dict_set(&opts, "svtav1-params", "pred-struct=1:scd=0:rc=2", 0);
            e->flags |= AV_CODEC_FLAG_CLOSED_GOP;
        } else {
            av_dict_set(&opts, "preset", preset.c_str(), 0);
            av_dict_set(&opts, "tune", "zerolatency", 0);
            av_dict_set(&opts, "forced-idr", "1", 0);
            std::string params = r.rung.codec == "libx264" ? "scenecut=0:open-gop=0" : "log-level=error:scenecut=0:open-gop=0";
            if (r.vbvFill >= 0 && set.perShot) {
                // (started again: the buffer as full as the stream left it, a picture's worth of the peak rate on)
                const double peak = double(e->rc_max_rate), size = double(e->rc_buffer_size);
                const double full = std::clamp((r.vbvFill + peak * fps.den / std::max(1, fps.num)) / std::max(1.0, size), 0.05, 1.0);
                if (r.rung.codec == "libx264") {
                    e->rc_initial_buffer_occupancy = int(full * size);
                } else {
                    char init[32];
                    std::snprintf(init, sizeof init, ":vbv-init=%.4f", full);
                    params += init;
                }
            }
            av_dict_set(&opts, r.rung.codec == "libx264" ? "x264-params" : "x265-params", params.c_str(), 0);
        }
        KeepThreadScheduling keep;  // (SVT-AV1 would leave this thread real-time)
        const int rc = avcodec_open2(e, codec, &opts);
        keep.restore();
        av_dict_free(&opts);
        if (rc < 0) return fail("Cannot open the " + r.rung.codec + " encoder: " + averr(rc));
        return true;
    }

    std::string renditionDir(const std::string& name, std::string* why) {
        QDir d(QString::fromStdString(folder + "/" + name));
        // (what an earlier package left there goes; a folder of that name holding anything else is left alone)
        if (d.exists() && !d.isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System)) {
            if (!streamingRenditionFolder(d.absolutePath().toStdString())) {
                *why = folder + "/" + name + " holds other files: choose another folder for the package";
                return {};
            }
            d.removeRecursively();
        }
        if (!QDir().mkpath(d.absolutePath())) {
            *why = "Cannot make " + folder + "/" + name;
            return {};
        }
        return d.absolutePath().toStdString();
    }

    bool openOutputs(Rendition& r, const AVCodecParameters* par, AVRational tb) {
        std::string why;
        const std::string dir = renditionDir(r.name, &why);
        if (dir.empty()) return fail(why);
        if (cmaf) {
            r.cmaf = std::make_unique<LiveCmaf>();
            if (!r.cmaf->open(dir, par, tb, &why)) return fail(why);
        }
        if (ts) {
            r.ts = std::make_unique<TsSegmenter>();
            if (!r.ts->open(par, &why)) return fail(why);
        }
        r.pkt = av_packet_alloc();
        return true;
    }

    bool openVideo(const AVFrame* f) {
        std::vector<StreamingRung> rungs = set.rungs;
        if (rungs.empty()) {
            rungs = defaultLadder(f->width, f->height, set.codec);
            if (rungs.size() > 2) rungs.resize(2);
            if (f->height <= 480 && rungs.size() > 1) rungs.resize(1);
        }
        for (const StreamingRung& rung : rungs) {
            if (rung.codec != "libx264" && rung.codec != "libx265" && rung.codec != "libsvtav1")
                return fail("A rung's codec must be libx264, libx265 or libsvtav1");
            if (ts && rung.codec != "libx264")
                return fail(std::string("MPEG-TS segments carry H.264, not ") + (rung.codec == "libx265" ? "HEVC" : "AV1") + ": choose CMAF segments");
            auto r = std::make_unique<Rendition>();
            r->rung = rung;
            r->rate = rung.bitrate;
            r->width = std::min(rung.width > 0 ? rung.width : f->width, f->width) & ~1;
            r->height = rung.height > 0 ? std::min(rung.height, f->height) & ~1 : int(std::lround(double(r->width) * f->height / f->width / 2)) * 2;
            r->name = "v" + std::to_string(video.size() + 1) + "_" + std::to_string(r->height) + "p_" +
                      (rung.codec == "libx265" ? "hevc" : rung.codec == "libsvtav1" ? "av1" : "h264");
            if (!openVideoEncoder(*r)) return false;
            r->frame = av_frame_alloc();
            r->frame->format = AV_PIX_FMT_YUV420P, r->frame->width = r->width, r->frame->height = r->height;
            if (av_frame_get_buffer(r->frame, 0) < 0) return fail("Out of memory");
            std::unique_ptr<AVCodecParameters, void (*)(AVCodecParameters*)> par(avcodec_parameters_alloc(), [](AVCodecParameters* q) { avcodec_parameters_free(&q); });
            avcodec_parameters_from_context(par.get(), r->enc);
            if (!openOutputs(*r, par.get(), r->enc->time_base)) return false;
            const char* name = avcodec_get_name(par->codec_id);
            const char* box = par->codec_id == AV_CODEC_ID_H264 ? "avcC" : par->codec_id == AV_CODEC_ID_HEVC ? "hvcC" : "av1C";
            if (r->cmaf) {
                r->codecs = streamingCodecName(name, boxPayload(r->cmaf->init.data(), r->cmaf->init.size(), box), par->profile);
            } else {
                // (no CMAF made: the configuration from an MP4 header written aside)
                LiveCmaf probe;
                std::string why;
                const std::string tmp = folder + "/" + r->name;
                if (probe.open(tmp, par.get(), r->enc->time_base, &why))
                    r->codecs = streamingCodecName(name, boxPayload(probe.init.data(), probe.init.size(), box), par->profile);
                QFile::remove(QString::fromStdString(tmp + "/init.mp4"));
            }
            video.push_back(std::move(r));
        }
        return !video.empty() || fail("The ladder is empty");
    }

    // A sound track's language: the one asked for, else (the main) the settings', else the feed's, else und.
    std::string trackLanguage(int track) const {
        if (track >= 0 && size_t(track) < set.languages.size() && !set.languages[size_t(track)].empty()) return set.languages[size_t(track)];
        if (track == 0 && !set.audioLanguage.empty() && set.audioLanguage != "und") return set.audioLanguage;
        if (track >= 0 && size_t(track) < trackList.size() && !trackList[size_t(track)].language.empty()) {
            const std::string two = languageFromTag(trackList[size_t(track)].language);
            return two.empty() ? trackList[size_t(track)].language : two;
        }
        return "und";
    }
    // Its name in the players' menus (unique: HLS's NAME is): the main sound's, the feed's title, else its language.
    std::string trackLabel(int track, const std::string& language) const {
        std::string label = track == 0 && !set.audioName.empty() && trackList.size() <= 1 ? set.audioName
                            : size_t(track) < trackList.size() && !trackList[size_t(track)].title.empty() ? trackList[size_t(track)].title
                            : language != "und" ? language
                                                : "Sound " + std::to_string(track + 1);
        const std::string base = label;
        for (int n = 2; std::any_of(audio.begin(), audio.end(), [&](const std::unique_ptr<Rendition>& a) { return a->label == label; }); ++n)
            label = base + " " + std::to_string(n);
        return label;
    }
    int expectedTracks() const { return trackList.empty() ? 1 : int(trackList.size()); }
    Rendition* audioTrack(int track) {
        for (auto& a : audio)
            if (a->track == track) return a.get();
        return nullptr;
    }

    bool openAudio(const AVFrame* f, int track) {
        const std::string codecName = set.audioCodec;
        const AVCodec* codec = avcodec_find_encoder_by_name(codecName == "eac3" ? "eac3" : codecName.c_str());
        if (!codec) return fail("This build has no " + codecName + " encoder");
        if (ts && codecName == "libopus") return fail("MPEG-TS segments carry AAC, AC-3 or E-AC-3 sound, not Opus");
        auto r = std::make_unique<Rendition>();
        r->video = false;
        r->track = track;
        r->language = trackLanguage(track);
        r->label = trackLabel(track, r->language);
        r->name = "a" + std::to_string(track + 1) + "_" + pathName(r->language);
        const int in = f->ch_layout.nb_channels;
        // The layout: the feed's stereo, 5.1 or 7.1 where the codec carries it (AC-3 up to 5.1), else stereo.
        const int maxChannels = codecName == "ac3" ? 6 : 8;
        const int out = in == 8 && maxChannels >= 8 ? 8 : in >= 6 ? 6 : in == 1 ? 1 : 2;
        av_channel_layout_default(&r->layout, out);
        if (out == 6) av_channel_layout_from_mask(&r->layout, AV_CH_LAYOUT_5POINT1);
        if (out == 8) av_channel_layout_from_mask(&r->layout, AV_CH_LAYOUT_7POINT1);
        r->channels = out;
        AVCodecParameters* par = avcodec_parameters_alloc();
        std::unique_ptr<AVCodecParameters, void (*)(AVCodecParameters*)> hold(par, [](AVCodecParameters* q) { avcodec_parameters_free(&q); });
        AVSampleFormat format = AV_SAMPLE_FMT_FLTP;
        AVRational tb{1, 48000};
        Ac3Metadata meta;
        if (codecName == "eac3" && out == 8) {
            r->extended = std::make_unique<Eac3Extended>();
            std::string why;
            if (!r->extended->open(48000, std::clamp<int64_t>(set.audioBitrate * 4, 256000, 2048000), meta, &why)) return fail(why);
            AVCodecContext* d = r->extended->describe();
            avcodec_parameters_from_context(par, d);
            avcodec_free_context(&d);
            r->frameSize = 1536;
        } else {
            r->enc = avcodec_alloc_context3(codec);
            AVCodecContext* e = r->enc;
            av_channel_layout_copy(&e->ch_layout, &r->layout);
            e->sample_rate = 48000;
            e->sample_fmt = codecName == "libopus" ? AV_SAMPLE_FMT_FLT : AV_SAMPLE_FMT_FLTP;
            e->bit_rate = codecName == "ac3" || codecName == "eac3" ? std::clamp<int64_t>(set.audioBitrate * std::max(2, out) / 2, 96000, codecName == "ac3" ? 640000 : 1024000)
                                                                    : set.audioBitrate * std::max(1, out / 2);
            e->time_base = tb;
            e->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
            AVDictionary* opts = nullptr;
            if (codecName == "ac3" || codecName == "eac3")
                ac3EncoderOptions(meta, codecName == "eac3", out >= 3 && out != 4, out >= 4, &opts);
            const int rc = avcodec_open2(e, codec, &opts);
            av_dict_free(&opts);
            if (rc < 0) return fail("Cannot open the " + codecName + " encoder: " + averr(rc));
            avcodec_parameters_from_context(par, e);
            format = e->sample_fmt;
            r->frameSize = e->frame_size > 0 ? e->frame_size : 1024;
        }
        if (codecName == "ac3" || codecName == "eac3") {
            r->loudness = std::make_unique<LoudnessMeter>(48000);
            const std::string name = out == 8 ? "7.1" : out == 6 ? "5.1" : "stereo";
            for (const Speaker& sp : layoutSpeakers(name)) r->weights.push_back(sp.loudnessWeight);
            r->weights.resize(size_t(out), 1.0);
        }
        r->fifo = av_audio_fifo_alloc(format, out, r->frameSize * 4);
        r->frame = av_frame_alloc();
        if (!r->fifo || !r->frame) return fail("Out of memory");
        if (!openOutputs(*r, par, tb)) return false;
        const char* name = avcodec_get_name(par->codec_id);
        r->codecs = streamingCodecName(name ? name : "", {}, par->profile);
        audio.push_back(std::move(r));
        return true;
    }

    bool open(const Item& first) {
        fps = AVRational{first.fpsNum > 0 ? first.fpsNum : 25, first.fpsDen > 0 ? first.fpsDen : 1};
        const double rate = av_q2d(fps);
        ts = set.segmentFormat == "ts" && set.hls;
        cmaf = !ts || set.dash;
        parts = set.lowLatency && !ts;
        const LivePartPlan plan = livePartPlan(set.partSeconds, set.segmentSeconds, rate, parts ? set.audioCodec : "none");
        partFrames = plan.partFrames;
        segFrames = std::max<int64_t>(1, std::llround(std::clamp(set.segmentSeconds, 1.0, 6.0) * rate));
        if (parts) segFrames = plan.segmentFrames;
        else partFrames = segFrames;
        segSeconds = double(segFrames) / rate;
        partSeconds = double(partFrames) / rate;
        // (pictures' parts are all as long; a part of sound runs on to the end of the packet across its end)
        partTarget = parts ? plan.partTarget : std::ceil(partSeconds * 1000) / 1000;
        soundPartTarget = parts ? plan.soundPartTarget : partTarget;
        ast = wallMs();
        {
            std::lock_guard lock(m);
            if (epoch != INT64_MAX) ast = epoch;
        }
        firstPicture = first.frame->pts == AV_NOPTS_VALUE ? 0 : first.frame->pts;
        {
            std::lock_guard lock(m);
            trackList = tracks;
        }
        if (!openVideo(first.frame)) return false;
        opened = true;
        return writeChapters();  // (none yet: named in the multivariant playlist from the start)
    }

    // ---- Playlists and the MPD ----

    double seconds(int64_t frame) const { return double(frame) * fps.den / std::max(1, fps.num); }
    int64_t ticks(int64_t frame) const { return frame * 90000 * fps.den / std::max(1, fps.num); }
    std::string dateOf(double t) const { return isoDate(ast + int64_t(std::llround(t * 1000))); }

    // The last part a rendition has made: its segment's number and its index there (an LL-HLS rendition report's
    // LAST-MSN and LAST-PART). False before its first.
    static bool lastPart(const Rendition& r, int64_t& msn, int& part) {
        for (auto it = r.segments.rbegin(); it != r.segments.rend(); ++it)
            if (!it->parts.empty()) {
                msn = it->number, part = int(it->parts.size()) - 1;
                return true;
            }
        return false;
    }

    // The cues' date range tags (each at its time), those still inside the window from `from` (seconds) on.
    std::vector<std::pair<double, std::string>> dateRanges(double from) const {
        std::vector<std::pair<double, std::string>> tags;
        for (const Placed& p : placed) {
            const double at = seconds(p.frame), end = p.back >= 0 ? seconds(p.back) : at;
            if (p.cancelled || std::max(at, end) < from) continue;
            const std::string id = "#EXT-X-DATERANGE:ID=\"cue-" + std::to_string(p.id) + "\",START-DATE=\"" + dateOf(at) + "\"";
            if (p.cue.other) {
                tags.push_back({at, id + ",SCTE35-CMD=" + scte35::toHex(p.out)});
            } else if (p.cue.returning) {  // (a return whose out was not seen)
                tags.push_back({at, id + ",SCTE35-IN=" + scte35::toHex(p.out)});
            } else {
                tags.push_back({at, id + (p.cue.duration > 0 ? ",PLANNED-DURATION=" + fmt("%.3f", p.cue.duration) : std::string()) + ",SCTE35-OUT=" +
                                        scte35::toHex(p.out)});
                if (p.returned && p.back >= 0)
                    tags.push_back({end, id + ",DURATION=" + fmt("%.3f", end - at) + (p.in.empty() ? std::string() : ",SCTE35-IN=" + scte35::toHex(p.in))});
            }
        }
        std::stable_sort(tags.begin(), tags.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        return tags;
    }

    std::string mediaPlaylist(const Rendition& r, bool ended) {
        const bool tsList = ts && !r.text;
        const bool withParts = parts && !r.text;
        const char* ext = r.text ? "vtt" : tsList ? "ts" : "m4s";
        // The finished segments, and a gap for each number none was made for (all its pictures dropped): HLS numbers
        // the segments by their place in the list, so a missing one is listed as EXT-X-GAP, never left out.
        std::vector<const Segment*> done;
        for (const Segment& s : r.segments)
            if (s.complete) done.push_back(&s);
        std::deque<Segment> gaps;  // (a deque: what is listed points into it)
        const Segment* making = !r.segments.empty() && !r.segments.back().complete ? &r.segments.back() : nullptr;
        {
            std::vector<const Segment*> listed;
            auto fill = [&](int64_t upTo) {  // (the gaps before segment `upTo`)
                if (listed.empty()) return;
                for (int64_t k = std::max(listed.back()->number + 1, upTo - set.window); k < upTo; ++k) {
                    Segment g;
                    g.number = k;
                    // (after the one listed before it, whatever lengths the segments so far had)
                    g.start = listed.back()->start + listed.back()->seconds;
                    g.seconds = segSeconds;
                    gaps.push_back(g);
                    listed.push_back(&gaps.back());
                }
            };
            for (const Segment* s : done) {
                fill(s->number);
                listed.push_back(s);
            }
            if (making && !ended) fill(making->number);  // (and before the one being made, whose parts come next)
            done = std::move(listed);
        }
        const bool gap = !gaps.empty();
        while (int(done.size()) > set.window) done.erase(done.begin());
        double longest = segSeconds;
        for (const Segment* s : done) longest = std::max(longest, s->seconds);
        const long long target = std::max<long long>(1, std::llround(longest));
        std::string m = "#EXTM3U\n#EXT-X-VERSION:" + std::string(parts ? "9" : gap ? "8" : tsList ? "3" : "7") + "\n#EXT-X-TARGETDURATION:" +
                        std::to_string(target) + "\n";
        // (each playlist's own part target: the pictures' parts are exactly as long, sound's a coded frame more or less)
        const double ownTarget = r.video || r.text ? partTarget : soundPartTarget;
        if (parts) {
            // (blocking reloads, and delta updates skipping what is more than six target durations old: the origin
            // makes both)
            m += "#EXT-X-SERVER-CONTROL:CAN-BLOCK-RELOAD=YES,CAN-SKIP-UNTIL=" + fmt("%.1f", double(target) * 6) +
                 (withParts ? ",PART-HOLD-BACK=" + fmt("%.3f", ownTarget * 3) : std::string()) + "\n";
            if (withParts) m += "#EXT-X-PART-INF:PART-TARGET=" + fmt("%.3f", ownTarget) + "\n";
        }
        const int64_t first = !done.empty() ? done.front()->number : making ? making->number : 1;
        m += "#EXT-X-MEDIA-SEQUENCE:" + std::to_string(first) + "\n";
        if (!tsList && !r.text) m += "#EXT-X-MAP:URI=\"init.mp4\"\n";
        // (the cues in the window, each before the segment its time falls in, those ahead after the last)
        std::vector<std::pair<double, std::string>> tags;
        if (!r.text) tags = dateRanges(!done.empty() ? done.front()->start : making ? making->start : 0);
        size_t tag = 0;
        auto tagsBefore = [&](double end) {
            for (; tag < tags.size() && tags[tag].first < end; ++tag) m += tags[tag].second + "\n";
        };
        auto listParts = [&](const Segment& s) {
            for (size_t j = 0; j < s.parts.size(); ++j)
                m += "#EXT-X-PART:DURATION=" + fmt("%.5f", s.parts[j].seconds) + ",URI=\"" + partName(s.number, int(j)) + "\"" +
                     (s.parts[j].independent ? ",INDEPENDENT=YES" : "") + "\n";
        };
        for (size_t i = 0; i < done.size(); ++i) {
            const bool missing = !done[i]->complete;
            tagsBefore(done[i]->start + done[i]->seconds);
            // (each segment dated: date ranges are placed by it, and a delta update keeps the dates of what it lists)
            if (!missing) m += "#EXT-X-PROGRAM-DATE-TIME:" + dateOf(done[i]->start) + "\n";
            // (parts for the newest segments only, as the live edge needs them)
            if (withParts && !ended && !missing && i + 2 >= done.size()) listParts(*done[i]);
            m += std::string(missing ? "#EXT-X-GAP\n" : "") + "#EXTINF:" + fmt("%.5f", done[i]->seconds) + ",\n" + segName(done[i]->number, ext) + "\n";
        }
        tagsBefore(1e300);
        if (withParts && !ended) {
            if (making) {
                m += "#EXT-X-PROGRAM-DATE-TIME:" + dateOf(making->start) + "\n";
                listParts(*making);
            }
            const int64_t k = making ? making->number : (done.empty() ? 1 : done.back()->number + 1);
            const int j = making ? int(making->parts.size()) : 0;
            m += "#EXT-X-PRELOAD-HINT:TYPE=PART,URI=\"" + livePreloadHint(k, j, int(segFrames / std::max<int64_t>(1, partFrames))) + "\"\n";
            // Where the other renditions have got to: a player switching to one asks for its next part at once.
            auto report = [&](const Rendition& o) {
                int64_t msn = 0;
                int part = 0;
                if (&o == &r || !lastPart(o, msn, part)) return;
                m += "#EXT-X-RENDITION-REPORT:URI=\"../" + o.name + "/playlist.m3u8\",LAST-MSN=" + std::to_string(msn) + ",LAST-PART=" + std::to_string(part) + "\n";
            };
            for (const auto& v : video) report(*v);
            for (const auto& a : audio) report(*a);
        }
        if (ended) m += "#EXT-X-ENDLIST\n";
        return m;
    }

    bool writeMaster() {
        if (!set.hls) return true;
        std::string m = "#EXTM3U\n#EXT-X-VERSION:" + std::string(ts ? "3" : parts ? "9" : "7") + "\n#EXT-X-INDEPENDENT-SEGMENTS\n";
        m += "#EXT-X-SESSION-DATA:DATA-ID=\"org.montage.chapters\",URI=\"chapters.vtt\",FORMAT=RAW\n";
        int64_t audioRate = 0;
        for (const auto& a : audio) {
            audioRate = std::max<int64_t>(audioRate, a->extended ? set.audioBitrate * 4 : a->enc ? a->enc->bit_rate : set.audioBitrate);
            m += "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"audio\",NAME=" + montage::quoted(a->label) + ",LANGUAGE=" + montage::quoted(a->language) + ",DEFAULT=" +
                 (a->track == 0 ? "YES" : "NO") + ",AUTOSELECT=YES,CHANNELS=\"" + std::to_string(a->channels) + "\",URI=\"" + a->name + "/playlist.m3u8\"\n";
        }
        for (const auto& c : captions)
            m += "#EXT-X-MEDIA:TYPE=SUBTITLES,GROUP-ID=\"subs\",NAME=" + montage::quoted(c->label) + ",LANGUAGE=" + montage::quoted(c->language) +
                 ",DEFAULT=NO,AUTOSELECT=YES,FORCED=NO,URI=\"" + c->name + "/playlist.m3u8\"\n";
        const std::string audioCodecs = audio.empty() ? "" : "," + audio.front()->codecs;
        for (const auto& v : video)
            m += "#EXT-X-STREAM-INF:BANDWIDTH=" + std::to_string(v->rung.bitrate * 3 / 2 + audioRate) + ",AVERAGE-BANDWIDTH=" +
                 std::to_string(v->rung.bitrate + audioRate) + ",CODECS=\"" + v->codecs + audioCodecs + "\",RESOLUTION=" + std::to_string(v->width) + "x" +
                 std::to_string(v->height) + ",FRAME-RATE=" + fmt("%.3f", av_q2d(fps)) + ",VIDEO-RANGE=SDR" + (audio.empty() ? "" : ",AUDIO=\"audio\"") +
                 (captions.empty() ? "" : ",SUBTITLES=\"subs\"") + ",CLOSED-CAPTIONS=NONE\n" + v->name + "/playlist.m3u8\n";
        return writeAtomically(folder + "/master.m3u8", m) || fail("Cannot write " + folder + "/master.m3u8");
    }

    // The presentation's 0 on the wall clock, fixed as it is first stated.
    void fixEpoch() {
        if (published) return;
        std::lock_guard lock(m);
        if (epoch != INT64_MAX) ast = epoch;
        published = true;
    }

    bool writeMpd(bool ended, double duration) {
        if (!set.dash || (!firstSegment && !ended)) return true;
        fixEpoch();
        const double depth = segSeconds * set.window;
        std::string x = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" "
                        "profiles=\"urn:mpeg:dash:profile:isoff-live:2011\" type=\"dynamic\" availabilityStartTime=\"" + isoDate(ast) +
                        "\" publishTime=\"" + isoDate(wallMs()) + "\"";
        if (ended) x += " mediaPresentationDuration=\"PT" + fmt("%.3f", duration) + "S\"";
        else x += " minimumUpdatePeriod=\"PT" + fmt("%.3f", segSeconds) + "S\"";
        x += " timeShiftBufferDepth=\"PT" + fmt("%.3f", depth) + "S\" maxSegmentDuration=\"PT" + fmt("%.3f", segSeconds) + "S\" minBufferTime=\"PT" +
             fmt("%.3f", parts ? partSeconds : segSeconds) + "S\" suggestedPresentationDelay=\"PT" + fmt("%.3f", parts ? soundPartTarget * 3 : segSeconds * 3) +
             "S\">\n";
        if (parts) {
            const int target = int(std::lround(soundPartTarget * 3 * 1000));
            x += "<ServiceDescription id=\"0\"><Latency referenceId=\"0\" target=\"" + std::to_string(target) + "\" min=\"" + std::to_string(target / 2) +
                 "\" max=\"" + std::to_string(target * 2) + "\"/><PlaybackRate min=\"0.96\" max=\"1.04\"/></ServiceDescription>\n";
        }
        x += "<Period id=\"0\" start=\"PT0S\">\n";
        auto templ = [&](const Rendition& r) {
            const int64_t scale = r.cmaf ? r.cmaf->timescale.den / std::max(1, r.cmaf->timescale.num) : 90000;
            std::string t = "<SegmentTemplate timescale=\"" + std::to_string(scale) + "\" duration=\"" + std::to_string(std::llround(segSeconds * double(scale))) +
                            "\" startNumber=\"1\" initialization=\"" + r.name + "/init.mp4\" media=\"" + r.name + "/seg$Number%05d$.m4s\"";
            if (parts) t += " availabilityTimeOffset=\"" + fmt("%.3f", segSeconds - partSeconds) + "\" availabilityTimeComplete=\"false\"";
            return t + "/>\n";
        };
        if (!video.empty()) {
            x += "<AdaptationSet id=\"" + std::to_string(setIdFor("(the pictures)")) + "\" contentType=\"video\" mimeType=\"video/mp4\" segmentAlignment=\"true\" startWithSAP=\"1\" "
                 "frameRate=\"" + std::to_string(fps.num) + "/" + std::to_string(fps.den) + "\">\n";
            // (ad cues: SCTE 35 messages in emsg boxes, before the chunk they come in)
            x += std::string("<InbandEventStream schemeIdUri=\"") + kScte35Scheme + "\" value=\"1\"/>\n";
            for (const auto& v : video)
                x += "<Representation id=\"" + v->name + "\" bandwidth=\"" + std::to_string(v->rung.bitrate * 3 / 2) + "\" codecs=\"" + v->codecs +
                     "\" width=\"" + std::to_string(v->width) + "\" height=\"" + std::to_string(v->height) + "\" sar=\"1:1\">\n" + templ(*v) + "</Representation>\n";
            x += "</AdaptationSet>\n";
        }
        for (const auto& a : audio) {
            x += "<AdaptationSet id=\"" + std::to_string(setIdFor(a->name)) + "\" contentType=\"audio\" mimeType=\"audio/mp4\" lang=\"" + xmlEscape(a->language) +
                 "\" segmentAlignment=\"true\">\n<Role schemeIdUri=\"urn:mpeg:dash:role:2011\" value=\"" + (a->track == 0 ? "main" : "alternate") +
                 "\"/>\n<Label>" + xmlEscape(a->label) + "</Label>\n";
            x += "<Representation id=\"" + a->name + "\" bandwidth=\"" + std::to_string(a->enc ? a->enc->bit_rate : set.audioBitrate * 4) + "\" codecs=\"" + a->codecs +
                 "\" audioSamplingRate=\"48000\">\n" +
                 (set.audioCodec == "ac3" || set.audioCodec == "eac3"
                      ? ac3DashChannelConfiguration(a->channels)
                      : "<AudioChannelConfiguration schemeIdUri=\"urn:mpeg:mpegB:cicp:ChannelConfiguration\" value=\"" +
                            std::to_string(a->channels == 8 ? 12 : a->channels) + "\"/>") +
                 "\n" + templ(*a) + "</Representation>\n</AdaptationSet>\n";
        }
        for (const auto& c : captions) {
            // (IMSC 1 text in fragmented MP4, a TTML document a segment, made at each segment's end)
            x += "<AdaptationSet id=\"" + std::to_string(setIdFor(c->name)) + "\" contentType=\"text\" mimeType=\"application/mp4\" lang=\"" + xmlEscape(c->language) +
                 "\" segmentAlignment=\"true\">\n<Role schemeIdUri=\"urn:mpeg:dash:role:2011\" value=\"caption\"/>\n<Label>" + xmlEscape(c->label) +
                 "</Label>\n<Representation id=\"" + c->name + "\" bandwidth=\"2000\" codecs=\"stpp.ttml.im1t\">\n<SegmentTemplate timescale=\"1000\" duration=\"" +
                 std::to_string(std::llround(segSeconds * 1000)) + "\" startNumber=\"1\" initialization=\"" + c->name + "/init.mp4\" media=\"" +
                 c->name + "/seg$Number%05d$.m4s\"/>\n</Representation>\n</AdaptationSet>\n";
        }
        x += "</Period>\n<UTCTiming schemeIdUri=\"urn:mpeg:dash:utc:direct:2014\" value=\"" + isoDate(wallMs()) + "\"/>\n</MPD>\n";
        return writeAtomically(folder + "/manifest.mpd", x) || fail("Cannot write " + folder + "/manifest.mpd");
    }

    // ---- Segments ----

    bool writePlaylist(Rendition& r, bool ended = false) {
        r.ended = r.ended || ended;
        r.due = false;
        if (!set.hls || (!firstSegment && !r.ended)) return true;
        fixEpoch();
        if (!r.text) {
            std::lock_guard lock(m);
            ++st.playlistWrites;
        }
        return writeAtomically(folder + "/" + r.name + "/playlist.m3u8", mediaPlaylist(r, r.ended)) || fail("Cannot write " + r.name + "'s playlist");
    }
    // The playlists that changed, written in one pass (after each picture or stretch of sound is taken, so renditions
    // whose parts end together are written once each, stating where the others have got to); the multivariant
    // playlist and the MPD again once a rendition that joined late has its first part or segment.
    bool flushPlaylists() {
        for (auto& o : video)
            if (o->due && !writePlaylist(*o)) return false;
        for (auto& o : audio)
            if (o->due && !writePlaylist(*o)) return false;
        if (announceDue) {
            bool ready = true;
            for (const auto& a : audio)
                if (a->joinSample >= 0 && (a->segments.empty() || (a->segments.front().parts.empty() && !a->segments.front().complete))) ready = false;
            if (ready) {
                announceDue = false;
                return announce();
            }
        }
        return true;
    }

    // The chunk being made is done (a part, or with no parts the segment's one).
    bool endChunk(Rendition& r) {
        if (r.current <= 0 || r.segments.empty() || !r.chunkHasData) return true;
        r.chunkHasData = false;
        Segment& s = r.segments.back();
        std::string why;
        double seconds = 0;
        if (r.cmaf && r.cmaf->chunkOpen()) {
            seconds = r.cmaf->seconds(r.cmaf->chunkEnd - r.cmaf->chunkStart);
            const std::string part = parts ? partName(r.current, r.part) : std::string();
            const std::string rel = r.name + "/" + segName(r.current, "m4s");
            setGrowing(rel, true);
            // (the cues' event messages, before the chunk's moof)
            if (!r.cmaf->chunk(r.current, part, &why, r.emsg)) return fail(why);
            r.emsg.clear();
        } else {
            seconds = r.chunkSeconds;
        }
        r.chunkSeconds = 0;
        r.segmentSoFar += seconds;
        if (parts) {
            s.parts.push_back({seconds, r.video ? r.firstChunkOfSegment : true});
            r.firstChunkOfSegment = false;
            r.due = true;
            std::lock_guard lock(m);
            ++st.parts;
        }
        return true;
    }

    // ---- Captions ----

    // A caption rendition: for the feed's service or channel `id` ("" the first the feed turns out to have).
    bool openCaptions(const std::string& id) {
        auto r = std::make_unique<Rendition>();
        r->video = false, r->text = true;
        r->ccId = id;
        const auto named = set.captionLanguages.find(id);
        const bool main = captions.empty();
        r->language = named != set.captionLanguages.end() && !named->second.empty() ? named->second
                      : main || id == "SERVICE1" || id == "CC1"                      ? (set.captionLanguage.empty() ? "und" : set.captionLanguage)
                                                                                     : "und";
        // (its name in the players' menus, unique: the first's as set, the others' with the service or channel)
        const std::string base = !set.captionName.empty() ? set.captionName : "Captions";
        const std::string what = id.rfind("SERVICE", 0) == 0 ? "Service " + id.substr(7) : id;
        r->label = main ? base : base + " (" + what + ")";
        for (int n = 2; std::any_of(captions.begin(), captions.end(), [&](const std::unique_ptr<Rendition>& c) { return c->label == r->label; }); ++n)
            r->label = base + " (" + what + ") " + std::to_string(n);
        r->name = "s" + std::to_string(captions.size() + 1) + "_" + pathName(r->language);
        std::string why;
        const std::string dir = renditionDir(r->name, &why);
        if (dir.empty()) return fail(why);
        if (set.dash) {
            const std::vector<uint8_t> init = stppInit(r->language);
            if (!writeAtomically(dir + "/init.mp4", init.data(), init.size())) return fail("Cannot write " + dir + "/init.mp4");
        }
        captions.push_back(std::move(r));
        std::lock_guard lock(m);
        st.captioned = true;
        st.captionStreams.push_back(id);
        return true;
    }

    // The feed's caption services and channels as they stand (the last half minute and more of its caption data),
    // each built as it is shown (roll-up and paint-on a line at a time).
    std::vector<CcCaptionStream> captionStreams() const {
        if (cc.empty()) return {};
        const std::vector<std::pair<double, CcTriplet>> list(cc.begin(), cc.end());
        return captionStreamsFromCc(list, Rational{fps.num, fps.den}, true);
    }

    // Renditions for services and channels that have turned up, the first one listed with no service yet taking the
    // first of them. True when one was opened.
    bool captionsFor(const std::vector<CcCaptionStream>& streams, bool* opened) {
        *opened = false;
        for (const CcCaptionStream& c : streams) {
            if (ccIds.count(c.id)) continue;
            ccIds.insert(c.id);
            Rendition* waiting = nullptr;
            for (auto& r : captions)
                if (r->ccId.empty()) waiting = r.get();
            if (waiting) {
                waiting->ccId = c.id;
                std::lock_guard lock(m);
                for (std::string& n : st.captionStreams)
                    if (n.empty()) n = c.id;
                continue;
            }
            if (captions.size() >= 16) break;
            if (!openCaptions(c.id)) return false;
            *opened = true;
        }
        return true;
    }

    // The captions of a segment of the pictures (its number, first frame and length): what each of the feed's caption
    // services and channels shows over it, decoded again with what came since (a caption still up runs to the
    // segment's end and goes on in the next), as a WebVTT segment for HLS and an IMSC 1 fragment for DASH; only
    // `only` when given (a rendition just opened catching up).
    bool writeCaptions(const Segment& vs, bool last, const std::vector<CcCaptionStream>* decoded = nullptr, Rendition* only = nullptr) {
        if (captions.empty()) return true;
        const Rational rate{fps.num, fps.den};
        const int64_t from = (vs.number - 1) * segFrames, to = from + std::max<int64_t>(1, std::llround(vs.seconds * av_q2d(fps)));
        std::vector<CcCaptionStream> own;
        if (!decoded) own = captionStreams(), decoded = &own;
        int64_t cues = 0;
        for (auto& rp : captions) {
            Rendition& r = *rp;
            if (only && only != &r) continue;
            std::vector<Caption> part;
            for (const CcCaptionStream& c : *decoded) {
                if (c.id != r.ccId) continue;
                for (Caption k : c.captions) {
                    if (k.end <= from || k.start >= to) continue;
                    k.start = std::max<FrameTime>(k.start, from), k.end = std::min<FrameTime>(k.end, to);
                    part.push_back(std::move(k));
                }
            }
            const std::string dir = folder + "/" + r.name + "/";
            if (set.hls) {
                // (cue times are the presentation's, as the pictures' are: from 0 in CMAF, from kTsOffset in MPEG-TS)
                std::string vtt = captionsToVtt(part, rate);
                const size_t nl = vtt.find('\n');
                vtt.insert(nl == std::string::npos ? vtt.size() : nl + 1, "X-TIMESTAMP-MAP=MPEGTS:" + std::to_string(ts ? kTsOffset : 0) + ",LOCAL:00:00:00.000\n");
                if (!writeAtomically(dir + segName(vs.number, "vtt"), vtt)) return fail("Cannot write " + dir + segName(vs.number, "vtt"));
            }
            if (set.dash) {
                const int64_t startMs = std::llround(seconds(from) * 1000), endMs = std::llround(seconds(to) * 1000);
                const std::vector<uint8_t> frag = stppSegment(++r.textSequence, uint64_t(startMs), uint32_t(std::max<int64_t>(1, endMs - startMs)),
                                                              captionsToTtml(part, rate, r.language));
                if (!writeAtomically(dir + segName(vs.number, "m4s"), frag.data(), frag.size())) return fail("Cannot write " + dir + segName(vs.number, "m4s"));
            }
            Segment s;
            s.number = vs.number, s.start = vs.start, s.seconds = vs.seconds, s.complete = true;
            r.segments.push_back(s);
            while (int(r.segments.size()) > 2 * set.window + 2) {
                QFile::remove(QString::fromStdString(dir + segName(r.segments.front().number, "vtt")));
                QFile::remove(QString::fromStdString(dir + segName(r.segments.front().number, "m4s")));
                r.segments.pop_front();
            }
            cues += int64_t(part.size());
            if (!writePlaylist(r, last)) return false;
        }
        if (only) return true;
        // (what came before the next segment's last half minute is no longer needed)
        const double keep = seconds(to) - 30;
        while (!cc.empty() && cc.front().first < keep) cc.pop_front();
        std::lock_guard lock(m);
        ++st.captionSegments;
        st.captionCues += cues;
        return true;
    }

    // At a segment's end: renditions for caption services and channels that turned up in it (the segments made so far
    // written for each, the renditions announced again), then every rendition's captions of it.
    bool segmentCaptions(const Segment& vs, bool last) {
        if (!mastered || set.captions == "none" || (captions.empty() && !ccSeen)) return writeCaptions(vs, last);
        const std::vector<CcCaptionStream> decoded = captionStreams();
        const size_t before = captions.size();
        bool opened = false;
        if (!captionsFor(decoded, &opened)) return false;
        if (opened && !video.empty())
            for (size_t k = before; k < captions.size(); ++k)
                for (const Segment& g : video.front()->segments)
                    if (g.complete && g.number < vs.number && !writeCaptions(g, false, &decoded, captions[k].get())) return false;
        if (!writeCaptions(vs, last, &decoded)) return false;
        return !opened || announce();
    }

    // ---- Chapters ----

    bool writeChapters() {
        std::vector<Caption> cues;
        const int64_t edge = std::llround(encodedEnd * av_q2d(fps));
        for (size_t i = 0; i < chapterList.size(); ++i) {
            Caption c;
            c.start = std::llround(chapterList[i].at * av_q2d(fps));
            c.end = i + 1 < chapterList.size() ? std::llround(chapterList[i + 1].at * av_q2d(fps)) : std::max(edge, c.start + 1);
            c.text = chapterList[i].title;
            if (c.end > c.start) cues.push_back(std::move(c));
        }
        return writeAtomically(folder + "/chapters.vtt", captionsToVtt(cues, Rational{fps.num, fps.den})) || fail("Cannot write " + folder + "/chapters.vtt");
    }

    bool endSegment(Rendition& r, bool last = false) {
        if (r.current <= 0 || r.segments.empty()) return true;
        if (!endChunk(r)) return false;
        Segment& s = r.segments.back();
        std::string why;
        double seconds = r.segmentSoFar;
        if (r.ts && r.ts->started()) {
            std::vector<uint8_t> bytes;
            if (!r.ts->end(bytes, &why)) return fail(why);
            seconds = double(r.ts->finish - r.ts->start) / 90000;
            if (r.video && !r.ts->keyFirst) return fail(r.name + "'s segment " + std::to_string(r.current) + " does not start on a keyframe");
            if (!writeAtomically(folder + "/" + r.name + "/" + segName(r.current, "ts"), bytes.data(), bytes.size()))
                return fail("Cannot write " + r.name + "/" + segName(r.current, "ts"));
        }
        if (r.cmaf) r.cmaf->endSegment();
        setGrowing(r.name + "/" + segName(r.current, "m4s"), false);
        s.seconds = seconds > 0 ? seconds : segSeconds;
        s.complete = true;
        const bool front = r.video && &r == video.front().get();
        if (!firstSegment && front) {
            // (the timeline stated from now: every rendition's playlist so far)
            firstSegment = true;
            for (auto& o : video) o->due = true;
            for (auto& o : audio) o->due = true;
        }
        // The window: the playlists list `window` segments; a segment's files stay for its own length and the
        // playlist's after it leaves (RFC 8216 6.2.2: a player paused, behind a CDN or at the window's start may still
        // fetch it), so `window` + 1 segments more are kept, then the oldest go.
        while (int(r.segments.size()) > 2 * set.window + 2) {
            const Segment& old = r.segments.front();
            const QString dir = QString::fromStdString(folder + "/" + r.name + "/");
            QFile::remove(dir + QString::fromStdString(segName(old.number, "m4s")));
            QFile::remove(dir + QString::fromStdString(segName(old.number, "ts")));
            for (size_t j = 0; j < old.parts.size(); ++j) QFile::remove(dir + QString::fromStdString(partName(old.number, int(j))));
            r.segments.pop_front();
        }
        if (front) {
            if (!segmentCaptions(s, last)) return false;
            if (!chapterList.empty() && !writeChapters()) return false;
            std::lock_guard lock(m);
            st.segments = r.current;
            int64_t complete = 0;
            for (const Segment& g : r.segments) complete += g.complete;
            st.firstListed = r.current - std::min<int64_t>(complete, set.window) + 1;
            for (const auto& a : audio)
                if (a->track == 0) st.dialnorm = a->dialnorm;
        }
        if (!last && front) {
            // (the dialogue level as measured so far, from the next segment: each sound track's own)
            for (auto& a : audio) {
                if (!a->loudness) continue;
                const LoudnessResult lr = a->loudness->result();
                if (lr.valid) a->dialnorm = ac3Dialnorm(lr.integrated);
                if (a->extended) a->extended->setDialnorm(a->dialnorm);
                else if (a->enc) ac3SetDialnorm(a->enc, a->dialnorm);
            }
            if (mastered && !writeMpd(false, 0)) return false;
        }
        r.ended = r.ended || last;
        r.due = true;
        return true;
    }

    // Where a packet of a rendition goes: segment `k` (from 1), part `j`.
    bool place(Rendition& r, int64_t k, int j) {
        if (k != r.current) {
            if (!endSegment(r)) return false;
            r.current = k;
            r.part = j;
            r.firstChunkOfSegment = true;
            r.segmentSoFar = 0;
            Segment s;
            s.number = k;
            s.start = double(k - 1) * segSeconds;
            r.segments.push_back(s);
            if (r.ts) {
                std::string why;
                if (!r.ts->begin(&why)) return fail(why);
            }
        } else if (j != r.part) {
            if (!endChunk(r)) return false;
            r.part = j;
        }
        return true;
    }

    bool writePacket(Rendition& r, AVPacket* pkt, AVRational tb) {
        std::string why;
        if (r.ts) {
            AVPacket* copy = av_packet_clone(pkt);
            const bool ok = copy && r.ts->write(copy, tb.num, tb.den, &why);
            av_packet_free(&copy);
            if (!ok) return fail(why.empty() ? "Out of memory" : why);
        }
        r.chunkSeconds += double(pkt->duration) * tb.num / tb.den;
        r.chunkHasData = true;
        if (r.cmaf && !r.cmaf->write(pkt, tb, &why)) return fail(why);
        return true;
    }

    // ---- Cues and chapters ----

    // A cue made here: splice_insert (or time_signal with a placement opportunity's segmentation) at the
    // presentation's 90 kHz time of `frame`, the break's out point or (`in`) its return.
    std::vector<uint8_t> makeCue(int id, int64_t frame, double duration, bool in) const {
        scte35::Cue c;
        c.sapType = 0;  // (a keyframe there, closed)
        c.ptsTime = ticks(frame);
        const int64_t dur = std::llround(duration * 90000);
        if (set.cueCommand == "time_signal") {
            c.command = scte35::Cue::TimeSignal;
            scte35::Segmentation g;
            g.eventId = uint32_t(id);
            g.typeId = in ? 0x35 : 0x34;  // provider placement opportunity start and end
            g.segmentNum = g.segmentsExpected = 1;
            g.duration = !in && duration > 0 ? dur : -1;
            c.segmentations = {g};
        } else {
            c.eventId = uint32_t(id);
            c.outOfNetwork = !in;
            c.breakDuration = !in && duration > 0 ? dur : -1;
            c.uniqueProgramId = 1;
        }
        return scte35::encode(c);
    }

    // A cue's event messages (its out point, and its return once known), in each rung's next chunk: those not sent
    // yet, or (`again`) those still ahead of picture `index` (each segment's start repeats them for players that
    // join between the message and its splice; the same id, so a player raises each once).
    void signal(Placed& p, bool again = false, int64_t index = 0) {
        if (p.cancelled) {
            if (again ? !(p.cancelSignalled && p.frame > index) : p.cancelSignalled) return;
            for (auto& v : video) {
                if (!v->cmaf) continue;
                const uint32_t scale = uint32_t(v->cmaf->timescale.den / std::max(1, v->cmaf->timescale.num));
                const auto at = [&](int64_t frame) { return uint64_t(std::llround(seconds(frame) * scale)); };
                const std::vector<uint8_t> e = emsgBox(scale, at(p.cancelFrame), uint32_t(at(p.frame) - at(p.cancelFrame)), uint32_t(p.id * 2 + 1),
                                                       kScte35Scheme, "1", p.cancelMessage);
                v->emsg.insert(v->emsg.end(), e.begin(), e.end());
            }
            p.cancelSignalled = true;
            return;
        }
        const bool out = again ? p.signalled && p.frame > index : !p.signalled;
        const bool in = p.back >= 0 && !p.in.empty() && (again ? p.inSignalled && p.back > index : !p.inSignalled);
        if (!out && !in) return;
        for (auto& v : video) {
            if (!v->cmaf) continue;
            const uint32_t scale = uint32_t(v->cmaf->timescale.den / std::max(1, v->cmaf->timescale.num));
            const auto at = [&](int64_t frame) { return uint64_t(std::llround(seconds(frame) * scale)); };
            if (out) {
                const uint32_t dur = p.back >= 0 ? uint32_t(std::llround(seconds(p.back - p.frame) * scale)) : 0xffffffffu;
                const std::vector<uint8_t> e = emsgBox(scale, at(p.frame), dur, uint32_t(p.id * 2), kScte35Scheme, "1", p.out);
                v->emsg.insert(v->emsg.end(), e.begin(), e.end());
            }
            if (in) {
                const std::vector<uint8_t> e = emsgBox(scale, at(p.back), 0, uint32_t(p.id * 2 + 1), kScte35Scheme, "1", p.in);
                v->emsg.insert(v->emsg.end(), e.begin(), e.end());
            }
        }
        p.signalled = true;
        if (p.back >= 0 && !p.in.empty()) p.inSignalled = true;
    }

    void publishCues() {
        std::vector<LiveCueStatus> list;
        for (const Placed& p : placed) {
            if (p.cancelled) continue;
            LiveCueStatus c;
            c.id = p.id, c.frame = p.frame, c.seconds = seconds(p.frame);
            c.duration = p.back >= 0 ? seconds(p.back - p.frame) : p.cue.duration;
            c.fromFeed = p.fromFeed, c.late = p.late, c.keyframe = p.keyframe, c.returned = p.returned;
            list.push_back(c);
        }
        std::lock_guard lock(m);
        st.cues = std::move(list);
    }

    // The cues and chapters asked for, placed from picture `index` on (one for a picture already encoded on this one).
    void takeAsked(int64_t index) {
        std::vector<Asked> got;
        std::vector<ChapterAsked> chapters;
        {
            std::lock_guard lock(m);
            for (auto it = asked.begin(); it != asked.end();)
                if (it->cue.at >= 0 || it->picture >= 0) got.push_back(*it), it = asked.erase(it);
                else ++it;
            for (auto it = chaptersAsked.begin(); it != chaptersAsked.end();)
                if (it->at >= 0 || it->picture >= 0) chapters.push_back(*it), it = chaptersAsked.erase(it);
                else ++it;
        }
        const double rate = av_q2d(fps);
        auto frameOf = [&](double at, int64_t picture, bool* late) {
            int64_t f = at >= 0 ? std::llround(at * rate) - firstPicture : picture - firstPicture;
            *late = f < index;
            return std::max(f, index);
        };
        bool changed = false;
        std::vector<Asked> later;
        for (Asked& a : got) {
            bool late = false;
            const int64_t frame = frameOf(a.cue.at, a.picture, &late);
            if (frame > index + int64_t(3600 * rate)) {
                // (the feed's an hour ahead: not a time it means; one placed here waits for its time to come near)
                if (!a.fromFeed) later.push_back(a);
                continue;
            }
            if (a.fromFeed && a.cue.cancel) {
                // A cancel: the feed's break of that event not yet begun taken off; one whose event message went out
                // is ended for DASH players by the cancel (as an event of its own, signal).
                for (auto it = placed.begin(); it != placed.end();) {
                    Placed& p = *it;
                    if (!p.fromFeed || p.cancelled || p.cue.eventId != a.cue.eventId || p.frame <= index || p.keyframe) {
                        ++it;
                        continue;
                    }
                    changed = true;
                    if (!p.signalled) {
                        it = placed.erase(it);
                        continue;
                    }
                    p.cancelled = true;
                    // (from when it came on the feed's clock, when the pictures here are behind it)
                    p.cancelFrame = std::min(std::max(index, frame), p.frame - 1);
                    p.cancelMessage = a.cue.scte35;
                    p.back = -1;
                    p.in.clear();
                    signal(p);
                    ++it;
                }
                continue;
            }
            // (a message the feed repeats ahead of its splice: the cue placed already)
            if (a.fromFeed && !a.cue.other &&
                std::any_of(placed.begin(), placed.end(), [&](const Placed& p) {
                    return p.fromFeed && !p.cancelled && !p.cue.other && !p.cue.returning && p.cue.eventId == a.cue.eventId &&
                           (a.cue.returning ? p.returnSeen : !p.returned);
                }))
                continue;
            if (a.cue.returning) {
                // The return of a break: the feed's by its event id, one placed here the latest still out.
                Placed* out = nullptr;
                for (auto it = placed.rbegin(); it != placed.rend() && !out; ++it)
                    if (!it->cancelled && !it->cue.other && !it->cue.returning && !it->returned && it->fromFeed == a.fromFeed &&
                        (a.fromFeed ? it->cue.eventId == a.cue.eventId : it->back < 0))
                        out = &*it;
                if (out) {
                    out->back = std::max(frame, out->frame + 1);
                    out->in = a.fromFeed && !a.cue.scte35.empty() ? a.cue.scte35 : makeCue(out->id, out->back, 0, true);
                    out->inSignalled = false;
                    out->returnSeen = a.fromFeed;
                    signal(*out);
                    changed = true;
                    continue;
                }
            }
            Placed p;
            p.id = nextCue++;
            p.cue = a.cue;
            p.fromFeed = a.fromFeed;
            p.frame = frame;
            p.placedAt = index;
            p.late = late;
            if (!a.cue.other && !a.cue.returning && a.cue.duration > 0 && a.cue.autoReturn)
                p.back = frame + std::max<int64_t>(1, std::llround(a.cue.duration * rate));
            p.out = a.fromFeed && !a.cue.scte35.empty() ? a.cue.scte35 : makeCue(p.id, frame, a.cue.duration, a.cue.returning);
            // (a break of the feed's that returns by itself: its end listed with its length, no message of its own)
            if (p.back >= 0 && !a.fromFeed) p.in = makeCue(p.id, p.back, 0, true);
            placed.push_back(std::move(p));
            signal(placed.back());
            changed = true;
        }
        if (!later.empty()) {
            std::lock_guard lock(m);
            asked.insert(asked.end(), later.begin(), later.end());
        }
        // (what has left the window and its files is forgotten)
        const double gone = seconds(index) - segSeconds * (2 * set.window + 4);
        const size_t before = placed.size();
        placed.erase(std::remove_if(placed.begin(), placed.end(), [&](const Placed& p) { return seconds(std::max(p.frame, p.back)) < gone; }), placed.end());
        if (changed || placed.size() != before) publishCues();
        if (!chapters.empty()) {
            for (const ChapterAsked& c : chapters) {
                if (c.remove) {
                    chapterList.erase(std::remove_if(chapterList.begin(), chapterList.end(), [&](const Chapter& k) { return k.key == c.key; }),
                                      chapterList.end());
                    continue;
                }
                bool late = false;
                // (one at a time already packaged, as a marker placed on the recording behind it, keeps its time:
                // the list is written whole each time)
                const int64_t frame = c.at >= 0 ? std::max<int64_t>(0, std::llround(c.at * rate) - firstPicture) : frameOf(c.at, c.picture, &late);
                // (one given before by its key: moved and titled anew)
                auto was = c.key.empty() ? chapterList.end()
                                         : std::find_if(chapterList.begin(), chapterList.end(), [&](const Chapter& k) { return k.key == c.key; });
                if (was != chapterList.end()) was->at = seconds(frame), was->title = c.title;
                else chapterList.push_back({seconds(frame), c.title, c.key});
            }
            std::stable_sort(chapterList.begin(), chapterList.end(), [](const Chapter& a, const Chapter& b) { return a.at < b.at; });
            if (chapterList.size() > 1000) chapterList.erase(chapterList.begin(), chapterList.begin() + ptrdiff_t(chapterList.size() - 1000));
            writeChapters();
            std::lock_guard lock(m);
            st.chapters = int(chapterList.size());
        }
    }

    bool takeVideo(Rendition& r) {
        for (;;) {
            const int rc = avcodec_receive_packet(r.enc, r.pkt);
            if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) return true;
            if (rc < 0) return fail("Encoding failed: " + averr(rc));
            if (r.pkt->duration <= 0) r.pkt->duration = 1;
            if (r.enc->rc_max_rate > 0 && r.enc->rc_buffer_size > 0) {
                const double size = double(r.enc->rc_buffer_size);
                r.vbvFill = r.vbvFill < 0 ? 0.9 * size : std::min(size, r.vbvFill + double(r.enc->rc_max_rate) * double(r.pkt->duration) * fps.den / std::max(1, fps.num));
                r.vbvFill -= double(r.pkt->size) * 8;
            }
            const int64_t i = r.pkt->pts;
            const int64_t k = i / segFrames + 1;
            const int j = int((i % segFrames) / partFrames);
            if (k != r.current && !(r.pkt->flags & AV_PKT_FLAG_KEY))
                return fail("The " + r.rung.codec + " encoder did not start segment " + std::to_string(k) + " on a keyframe");
            if (&r == video.front().get()) {
                bool marked = false;
                for (Placed& p : placed)
                    if (!p.cancelled && p.frame == i && !p.keyframe && (r.pkt->flags & AV_PKT_FLAG_KEY)) p.keyframe = marked = true;
                if (marked) publishCues();
            }
            if (!place(r, k, j)) return false;
            if (!writePacket(r, r.pkt, r.enc->time_base)) return false;
            av_packet_unref(r.pkt);
            // (a part ends with its last picture: sent then, not when the next comes)
            if ((i + 1) % partFrames == 0 && parts && !endChunk(r)) return false;
            if ((i + 1) % partFrames == 0 && parts) r.part = int(((i + 1) % segFrames) / partFrames);
        }
    }

    bool takeAudio(Rendition& r) {
        for (;;) {
            const int rc = r.extended ? r.extended->receive(r.pkt) : avcodec_receive_packet(r.enc, r.pkt);
            if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) return true;
            if (rc < 0) return fail("Encoding the sound failed: " + (r.extended && !r.extended->error.empty() ? r.extended->error : averr(rc)));
            // (the encoder's priming, before 0, is left out: the presentation starts with the pictures)
            if (r.pkt->pts == AV_NOPTS_VALUE || r.pkt->pts < 0 || r.pkt->pts < r.joinSample) {
                av_packet_unref(r.pkt);
                continue;
            }
            if (r.pkt->duration <= 0) r.pkt->duration = r.frameSize;
            const double t = double(r.pkt->pts) / 48000;
            const int64_t k = int64_t(std::floor(t / segSeconds + 1e-9)) + 1;
            const int j = parts ? int(std::floor((t - double(k - 1) * segSeconds) / partSeconds + 1e-9)) : 0;
            if (!place(r, k, std::max(0, j))) return false;
            if (!writePacket(r, r.pkt, {1, 48000})) return false;
            av_packet_unref(r.pkt);
        }
    }

    // An encoder's headers less what may change with its rate and is not in its stream's configuration: HEVC's SEI
    // (x265 states its settings there), so a new encoder for a new rate is known to code on with the same parameter
    // sets.
    static std::vector<uint8_t> parameterSets(const Rendition& r) {
        const uint8_t* p = r.enc->extradata;
        const size_t n = size_t(std::max(0, r.enc->extradata_size));
        if (r.rung.codec != "libx265") return std::vector<uint8_t>(p, p + n);
        std::vector<uint8_t> out;
        size_t i = 0;
        auto startCode = [&](size_t at) { return at + 3 <= n && p[at] == 0 && p[at + 1] == 0 && p[at + 2] == 1; };
        while (i < n && !startCode(i)) ++i;
        while (i < n) {
            size_t j = i + 3;
            while (j < n && !startCode(j)) ++j;
            size_t end = j;
            while (end > i + 3 && j < n && p[end - 1] == 0) --end;  // (a four-byte start code's leading zero)
            const int type = i + 3 < n ? (p[i + 3] >> 1) & 63 : -1;
            if (type != 39 && type != 40) out.insert(out.end(), p + i, p + end);
            i = j;
        }
        return out;
    }

    bool encodePicture(const AVFrame* f) {
        const int64_t index = (f->pts == AV_NOPTS_VALUE ? 0 : f->pts) - firstPicture;
        if (index < 0) return true;
        takeAsked(index);
        // (its caption data, kept to be decoded at the segment's end)
        if (set.captions != "none")
            if (const AVFrameSideData* sd = av_frame_get_side_data(f, AV_FRAME_DATA_A53_CC)) {
                for (size_t i = 0; i + 3 <= sd->size; i += 3) {
                    const CcTriplet t{sd->data[i], sd->data[i + 1], sd->data[i + 2]};
                    cc.push_back({seconds(index), t});
                    if ((t[0] & 0x04) && ((t[1] & 0x7f) || (t[2] & 0x7f))) ccSeen = true;
                }
                while (cc.size() > 200000) cc.pop_front();
            }
        // (the first picture of a segment, or the first that came of it when the segment's first was dropped, and
        // a cue's splice or return: a keyframe)
        const int64_t segment = index / segFrames, before = encodedSegment;
        // (a cue on a picture that was dropped goes on the first after it)
        bool moved = false;
        for (Placed& p : placed) {
            if (p.cancelled) continue;
            if (p.frame > encodedIndex && p.frame < index) p.frame = index, moved = true;
            if (p.back > encodedIndex && p.back < index) p.back = std::max(index, p.frame + 1), moved = true;
        }
        if (moved) publishCues();
        encodedIndex = index;
        // (each segment's start: the event messages of cues still ahead, again)
        if (segment != before)
            for (Placed& p : placed)
                if (p.placedAt != index) signal(p, true, index);
        const bool cueHere =
            std::any_of(placed.begin(), placed.end(), [&](const Placed& p) { return !p.cancelled && (p.frame == index || p.back == index); });
        // (rungs set per shot: a shot's start a keyframe too, and the rate for the shot as measured so far)
        bool shotStart = false;
        double scale = 1;
        if (set.perShot) {
            std::string why;
            if (!shotMeter) {
                shotMeter = std::make_unique<LiveShotMeter>();
                if (!shotMeter->open(fps.num, fps.den, {}, &why)) return fail(why);
            }
            shotStart = shotMeter->add(f, &why);
            if (!why.empty()) return fail(why);
            scale = shotMeter->multiplier();
            std::lock_guard lock(m);
            st.shots = shotMeter->shots();
            if (shotStart) {
                st.shotList.push_back({index, seconds(index), 0, 1});
                if (st.shotList.size() > 100) st.shotList.erase(st.shotList.begin());
            }
            if (!st.shotList.empty()) st.shotList.back().difficulty = shotMeter->shotDifficulty(), st.shotList.back().scale = scale;
        }
        const bool start = segment != before || cueHere || shotStart;
        encodedSegment = segment;
        encodedEnd = seconds(index + 1);
        bool returned = false;
        for (Placed& p : placed)
            if (p.back >= 0 && p.back <= index && !p.returned) p.returned = returned = true;
        if (returned) publishCues();
        bool ratesMoved = false;
        for (auto& v : video) {
            Rendition& r = *v;
            // (set per shot: H.264 and HEVC rungs; AV1's, SVT-AV1 in low delay holding no peak rate, keep theirs)
            const bool shotRate = set.perShot && r.rung.codec != "libsvtav1";
            const int64_t want = shotRate ? std::max<int64_t>(1000, std::llround(double(r.rung.bitrate) * scale)) : r.rung.bitrate;
            const bool moved = want != r.rate && (shotStart || std::abs(want - r.rate) * 20 > r.rung.bitrate);
            // (a new encoder: SVT-AV1's at every keyframe; set per shot, at each shot's start, so the shot's rate
            // control starts afresh rather than paying back what the last shot took, and HEVC's for a new rate at a
            // segment's start, as its encoder takes none while it runs)
            const bool restart = start && before >= 0 &&
                                 (r.rung.codec == "libsvtav1" || (shotRate && shotStart) || (r.rung.codec == "libx265" && moved));
            if (restart) {
                // (the pictures before all out, then a new encoder whose first picture is a keyframe)
                avcodec_send_frame(r.enc, nullptr);
                if (!takeVideo(r)) return false;
                const std::vector<uint8_t> was = parameterSets(r);
                if (moved) r.rate = want, ratesMoved = true;
                if (!openVideoEncoder(r)) return false;
                if (shotRate && parameterSets(r) != was) return fail("The " + r.rung.codec + " encoder's parameter sets changed with its rate");
            } else if (moved && r.rung.codec == "libx264") {
                // (x264 takes a new rate as it runs: FFmpeg reconfigures it at the next picture)
                r.rate = r.enc->bit_rate = want;
                ratesMoved = true;
            }
            const int key[3] = {f->width, f->height, f->format};
            if (!r.sws || std::memcmp(key, r.swsKey, sizeof key) != 0) {
                sws_freeContext(r.sws);
                r.sws = sws_getContext(f->width, f->height, AVPixelFormat(f->format), r.width, r.height, AV_PIX_FMT_YUV420P, SWS_BICUBIC, nullptr,
                                       nullptr, nullptr);
                if (!r.sws) return fail("Cannot scale the pictures");
                std::memcpy(r.swsKey, key, sizeof key);
            }
            if (av_frame_make_writable(r.frame) < 0) return fail("Out of memory");
            sws_scale(r.sws, f->data, f->linesize, 0, f->height, r.frame->data, r.frame->linesize);
            r.frame->pts = index;
            r.frame->pict_type = start ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
            if (int rc = avcodec_send_frame(r.enc, r.frame); rc < 0) return fail("Encoding failed: " + averr(rc));
            if (!takeVideo(r)) return false;
        }
        if (ratesMoved || (set.perShot && st.rungRates.empty())) {
            std::lock_guard lock(m);
            st.rungRates.clear();
            for (auto& v : video) st.rungRates.push_back(v->rate > 0 ? v->rate : v->rung.bitrate);
        }
        return true;
    }

    bool encodeSoundFifo(Rendition& r, bool final) {
        while (av_audio_fifo_size(r.fifo) >= r.frameSize || (final && av_audio_fifo_size(r.fifo) > 0)) {
            const int n = std::min(r.frameSize, av_audio_fifo_size(r.fifo));
            av_frame_unref(r.frame);
            r.frame->nb_samples = n;
            r.frame->format = r.extended ? AV_SAMPLE_FMT_FLTP : r.enc->sample_fmt;
            r.frame->sample_rate = 48000;
            av_channel_layout_copy(&r.frame->ch_layout, &r.layout);
            if (av_frame_get_buffer(r.frame, 0) < 0) return fail("Out of memory");
            av_audio_fifo_read(r.fifo, reinterpret_cast<void**>(r.frame->data), n);
            r.frame->pts = r.nextPts;
            r.nextPts += n;
            if (r.loudness && r.frame->format == AV_SAMPLE_FMT_FLTP) {
                interleaved.resize(size_t(n) * size_t(r.channels));
                for (int c = 0; c < r.channels; ++c) {
                    const float* p = reinterpret_cast<const float*>(r.frame->data[c]);
                    for (int i = 0; i < n; ++i) interleaved[size_t(i) * size_t(r.channels) + size_t(c)] = p[i];
                }
                r.loudness->addChannels(interleaved.data(), n, r.channels, r.weights.data());
            }
            const int rc = r.extended ? r.extended->send(r.frame) : avcodec_send_frame(r.enc, r.frame);
            if (rc < 0) return fail("Encoding the sound failed: " + averr(rc));
            if (!takeAudio(r)) return false;
        }
        return true;
    }

    bool encodeSound(const AVFrame* f, int track) {
        Rendition* found = audioTrack(track);
        if (!found) {
            if (set.audioCodec.empty() || set.audioCodec == "none" || !opened) return true;
            // (a track the feed did not name is left out)
            if (track < 0 || track >= expectedTracks() || audio.size() >= 16) return true;
            if (!openAudio(f, track)) return false;
            found = audio.back().get();
            found->nextPts = (f->pts == AV_NOPTS_VALUE ? 0 : f->pts) * 48000 / std::max(1, f->sample_rate) -
                             firstPicture * 48000 * fps.den / std::max(1, fps.num);
            if (found->nextPts < 0) found->nextPts = 0;
            if (mastered) {
                // Sound starting after the renditions were announced: it joins at the next segment's start (what came
                // before is left out), and is announced once it has a part or segment there.
                const double at = double(found->nextPts) / 48000;
                found->joinSample = std::llround(std::ceil(at / segSeconds - 1e-9) * segSeconds * 48000);
                if (found->cmaf) found->cmaf->keepTimes();
                announceDue = true;
                std::stable_sort(audio.begin(), audio.end(), [](const auto& a, const auto& b) { return a->track < b->track; });
                std::lock_guard lock(m);
                st.lateRenditions.push_back(found->name);
            }
        }
        Rendition& r = *found;
        if (!r.swr) {
            if (swr_alloc_set_opts2(&r.swr, &r.layout, r.extended ? AV_SAMPLE_FMT_FLTP : r.enc->sample_fmt, 48000, &f->ch_layout, AVSampleFormat(f->format),
                                    f->sample_rate, 0, nullptr) < 0 ||
                swr_init(r.swr) < 0)
                return fail("Cannot convert the sound");
        }
        const int most = swr_get_out_samples(r.swr, f->nb_samples);
        AVFrame* out = av_frame_alloc();
        out->nb_samples = most;
        out->format = r.extended ? AV_SAMPLE_FMT_FLTP : r.enc->sample_fmt;
        av_channel_layout_copy(&out->ch_layout, &r.layout);
        out->sample_rate = 48000;
        if (av_frame_get_buffer(out, 0) < 0) {
            av_frame_free(&out);
            return fail("Out of memory");
        }
        const int got = swr_convert(r.swr, out->data, most, const_cast<const uint8_t**>(f->extended_data), f->nb_samples);
        if (got > 0) av_audio_fifo_write(r.fifo, reinterpret_cast<void**>(out->data), got);
        av_frame_free(&out);
        if (r.joinSample > r.nextPts) {  // (joining late: nothing before its first segment's start)
            const int drop = int(std::min<int64_t>(av_audio_fifo_size(r.fifo), r.joinSample - r.nextPts));
            av_audio_fifo_drain(r.fifo, drop);
            r.nextPts += drop;
        }
        return encodeSoundFifo(r, false);
    }

    // The renditions stated: the multivariant playlist and the MPD written, the status naming them.
    bool announce() {
        std::vector<std::string> names;
        for (auto& v : video) names.push_back(v->name);
        for (auto& a : audio) names.push_back(a->name);
        for (auto& c : captions) names.push_back(c->name);
        const bool ok = writeMaster() && writeMpd(false, 0);
        std::lock_guard lock(m);
        st.renditions = names;
        st.soundRenditions = int(audio.size());
        if (set.hls) st.hls = folder + "/master.m3u8";
        if (set.dash) st.dash = folder + "/manifest.mpd";
        return ok;
    }

    bool finishAll() {
        if (!opened) return true;
        for (auto& v : video) {
            if (!v->enc) continue;
            avcodec_send_frame(v->enc, nullptr);
            if (!takeVideo(*v) || !endSegment(*v, true)) return false;
        }
        for (auto& a : audio) {
            if (!encodeSoundFifo(*a, true)) return false;
            if (a->extended) a->extended->send(nullptr);
            else avcodec_send_frame(a->enc, nullptr);
            if (!takeAudio(*a) || !endSegment(*a, true)) return false;
        }
        if (!chapterList.empty() && !writeChapters()) return false;
        if (!flushPlaylists()) return false;
        double duration = 0;
        for (auto& v : video)
            if (!v->segments.empty()) duration = std::max(duration, v->segments.back().start + v->segments.back().seconds);
        return writeMpd(true, duration);
    }

    // After an error: the playlists end and the MPD turns static at what was finished, and the segment being made is
    // no longer streamed as it grows (players stop waiting for more, not only when the recording stops).
    bool closedAfterError = false;
    void closeAfterError() {
        closedAfterError = true;
        {
            std::lock_guard lock(m);
            growingFiles.clear();
        }
        if (!opened) return;
        double duration = 0;
        for (auto& v : video) {
            for (const Segment& s : v->segments)
                if (s.complete) duration = std::max(duration, s.start + s.seconds);
            writePlaylist(*v, true);
        }
        for (auto& a : audio) writePlaylist(*a, true);
        for (auto& c : captions) writePlaylist(*c, true);
        if (mastered) writeMpd(true, duration);
    }

    void run() {
        for (;;) {
            Item it;
            {
                std::unique_lock lock(m);
                cv.wait(lock, [&] { return !queue.empty(); });
                it = queue.front();
                queue.pop_front();
            }
            if (it.end) break;
            bool ok = !failed;
            if (ok && it.video && !opened) ok = open(it);
            if (ok && it.video) ok = encodePicture(it.frame);
            else if (ok && !it.video) ok = encodeSound(it.frame, it.track);
            // The multivariant playlist and the MPD once each sound track has had a segment to start in; again when
            // captions first turn up in the feed (at the end of the segment they came in).
            const bool noSound = set.audioCodec == "none" || set.audioCodec.empty();
            if (ok && opened && !mastered && (int(audio.size()) >= expectedTracks() || noSound || (!video.empty() && video.front()->current >= 2))) {
                mastered = true;
                std::stable_sort(audio.begin(), audio.end(), [](const auto& a, const auto& b) { return a->track < b->track; });
                // ("always": one listed from the start, for the first service or channel the feed turns out to have)
                if (set.captions == "always") ok = openCaptions("");
                if (ok && set.captions != "none" && ccSeen) {
                    bool opened = false;
                    const std::vector<CcCaptionStream> decoded = captionStreams();
                    ok = captionsFor(decoded, &opened);
                    // (the segments made so far: their captions now)
                    if (ok && opened && !video.empty())
                        for (const Segment& g : video.front()->segments)
                            if (ok && g.complete) ok = writeCaptions(g, false, &decoded);
                }
                ok = ok && announce();
            }
            if (ok && opened) ok = flushPlaylists();
            av_frame_free(&it.frame);
            if (failed && !closedAfterError) closeAfterError();
        }
        if (!failed) finishAll();
        std::lock_guard lock(m);
        for (Item& i : queue) av_frame_free(&i.frame);
        queue.clear();
        st.running = false;
        st.finished = true;
        growingFiles.clear();
    }

    void push(const AVFrame* f, bool video, int num, int den, int track = 0) {
        if (!f) return;
        {
            std::lock_guard lock(m);
            if (!st.running || stopping) return;
            if (video) {
                ++st.frames;
                // (cues and chapters for the next picture recorded: this one)
                if (f->pts != AV_NOPTS_VALUE) {
                    for (Asked& a : asked)
                        if (a.cue.at < 0 && a.picture < 0) a.picture = f->pts;
                    for (ChapterAsked& c : chaptersAsked)
                        if (c.at < 0 && c.picture < 0) c.picture = f->pts;
                }
                if (!published && num > 0 && den > 0 && f->pts != AV_NOPTS_VALUE) {
                    if (firstPushed == AV_NOPTS_VALUE) firstPushed = f->pts;
                    epoch = std::min(epoch, wallMs() - (f->pts - firstPushed) * 1000 * den / num);
                }
                // (the encoders more than two seconds behind: this picture is left out)
                int64_t waiting = 0;
                for (const Item& i : queue) waiting += i.video;
                st.behind = num > 0 ? double(waiting) * den / num : 0;
                if (num > 0 && waiting > 2 * num / std::max(1, den)) {
                    ++st.dropped;
                    return;
                }
            }
        }
        AVFrame* copy = av_frame_alloc();
        copy->format = f->format;
        copy->width = f->width, copy->height = f->height;
        copy->nb_samples = f->nb_samples;
        copy->sample_rate = f->sample_rate;
        av_channel_layout_copy(&copy->ch_layout, &f->ch_layout);
        if (av_frame_get_buffer(copy, 0) < 0 || av_frame_copy(copy, f) < 0 || av_frame_copy_props(copy, f) < 0) {
            av_frame_free(&copy);
            return;
        }
        copy->pts = f->pts;
        {
            std::lock_guard lock(m);
            queue.push_back({copy, video, track, num, den, false});
        }
        cv.notify_one();
    }
};

LivePackager::LivePackager() : s_(std::make_unique<State>()) {}

LivePackager::~LivePackager() { finish(); }

bool LivePackager::start(const LiveSettings& set, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    if (s_->thread.joinable()) return fail("The live package is already being made");
    if (set.folder.empty()) return fail("Choose a folder for the package");
    if (!set.hls && !set.dash) return fail("Choose HLS, DASH or both");
    if (set.segmentFormat != "cmaf" && set.segmentFormat != "ts") return fail("Segments are cmaf or ts");
    if (set.segmentFormat == "ts" && set.lowLatency) return fail("Low latency needs CMAF segments (its parts are CMAF chunks)");
    if (set.window < 3 || set.window > 100) return fail("The window is 3 to 100 segments");
    if (set.segmentSeconds < 1 || set.segmentSeconds > 6) return fail("Segments are 1 to 6 seconds long");
    static const std::set<std::string> sounds = {"aac", "libopus", "ac3", "eac3", "none", ""};
    if (!sounds.count(set.audioCodec)) return fail("The sound is aac, libopus, ac3, eac3 or none");
    if (set.captions != "auto" && set.captions != "always" && set.captions != "none") return fail("Captions are auto, always or none");
    if (set.cueCommand != "splice_insert" && set.cueCommand != "time_signal") return fail("Cues are splice_insert or time_signal");
    QDir root(QString::fromStdString(set.folder));
    if (!root.mkpath(".")) return fail("Cannot make the folder " + set.folder);
    // What an earlier live package left at the top (its renditions' folders are replaced as each opens).
    for (const char* f : {"master.m3u8", "manifest.mpd", "chapters.vtt"}) root.remove(QString::fromLatin1(f));
    State& s = *s_;
    s.set = set;
    s.folder = root.absolutePath().toStdString();
    s.st = LiveStatus{};
    s.st.running = true;
    s.stopping = false;
    s.thread = std::thread([this] { s_->run(); });
    return true;
}

void LivePackager::picture(const AVFrame* f, int fpsNum, int fpsDen) { s_->push(f, true, fpsNum, fpsDen); }

void LivePackager::soundTracks(const std::vector<LiveSoundTrack>& tracks) {
    std::lock_guard lock(s_->m);
    // (named before the sound: the packager's thread reads them from its first sound on)
    if (s_->tracksStated) return;
    s_->tracks = tracks;
    if (s_->tracks.size() > 16) s_->tracks.resize(16);
    s_->tracksStated = true;
}

void LivePackager::sound(const AVFrame* f, int track) { s_->push(f, false, 0, 0, track); }

void LivePackager::cue(const LiveCue& cue) {
    std::lock_guard lock(s_->m);
    if (!s_->st.running || s_->stopping || s_->asked.size() >= 256) return;
    s_->asked.push_back({cue, -1, false});
}

void LivePackager::cueFromFeed(const std::vector<uint8_t>& section, double feedZero, double at) {
    scte35::Cue c;
    if (!scte35::decode(section, c)) return;
    LiveCue lc;
    lc.scte35 = section;
    // (the feed's 90 kHz clock, 33 bits, from the recording's first picture)
    auto when = [&](int64_t pts) {
        if (pts < 0) return std::isnan(at) ? -1.0 : std::max(0.0, at);
        const int64_t wrap = int64_t(1) << 33;
        int64_t d = ((pts + c.ptsAdjustment) % wrap - int64_t(std::llround(feedZero * 90000)) % wrap) % wrap;
        if (d < 0) d += wrap;
        if (d >= wrap / 2) d -= wrap;
        return std::max(0.0, double(d) / 90000);
    };
    if (c.command == scte35::Cue::Insert) {
        lc.eventId = c.eventId;
        lc.cancel = c.eventCancel;
        lc.at = when(c.immediate || c.eventCancel ? -1 : c.ptsTime);
        lc.returning = !c.outOfNetwork;
        lc.autoReturn = c.autoReturn;
        lc.duration = !lc.returning && c.breakDuration > 0 ? double(c.breakDuration) / 90000 : 0;
    } else if (c.command == scte35::Cue::TimeSignal) {
        lc.at = when(c.ptsTime);
        lc.other = true;
        for (const scte35::Segmentation& g : c.segmentations)
            if (g.cancel) {
                lc.other = false, lc.cancel = true, lc.eventId = g.eventId, lc.at = when(-1);
                break;
            } else if (g.typeId >= 0x30 && g.typeId <= 0x3f) {
                // (an advertisement's or placement opportunity's start, even; its end, odd)
                lc.other = false;
                lc.eventId = g.eventId;
                lc.returning = (g.typeId & 1) != 0;
                lc.duration = !lc.returning && g.duration > 0 ? double(g.duration) / 90000 : 0;
                break;
            }
    } else {
        return;  // (splice_null: a heartbeat)
    }
    std::lock_guard lock(s_->m);
    if (!s_->st.running || s_->stopping || s_->asked.size() >= 256) return;
    s_->asked.push_back({lc, -1, true});
}

void LivePackager::chapter(const std::string& title, double at, const std::string& key) {
    std::lock_guard lock(s_->m);
    if (!s_->st.running || s_->stopping || s_->chaptersAsked.size() >= 256) return;
    s_->chaptersAsked.push_back({title, at, -1, key});
}

void LivePackager::removeChapter(const std::string& key) {
    std::lock_guard lock(s_->m);
    if (key.empty() || !s_->st.running || s_->stopping || s_->chaptersAsked.size() >= 256) return;
    s_->chaptersAsked.push_back({{}, -1, -1, key, true});
}

void LivePackager::finish() {
    State& s = *s_;
    if (!s.thread.joinable()) return;
    {
        std::lock_guard lock(s.m);
        s.stopping = true;
        s.queue.push_back({nullptr, true, 0, 0, 0, true});
    }
    s.cv.notify_one();
    s.thread.join();
}

LiveStatus LivePackager::status() const {
    std::lock_guard lock(s_->m);
    return s_->st;
}

bool LivePackager::growing(const std::string& rel) const {
    std::lock_guard lock(s_->m);
    return s_->growingFiles.count(rel) > 0;
}

LivePartPlan livePartPlan(double partSeconds, double segmentSeconds, double fps, const std::string& audioCodec) {
    LivePartPlan plan;
    if (!(fps > 0)) fps = 25;
    if (!(partSeconds == partSeconds)) partSeconds = 0.5;
    if (!(segmentSeconds == segmentSeconds)) segmentSeconds = 2;
    // (a coded frame of the sound, at the 48 kHz it is encoded at)
    const double coded = audioCodec.empty() || audioCodec == "none" ? 0
                         : audioCodec == "libopus" ? 960.0 / 48000
                         : audioCodec == "ac3" || audioCodec == "eac3" ? 1536.0 / 48000
                         : 1024.0 / 48000;
    plan.partFrames = std::max<int64_t>(1, std::llround(std::clamp(partSeconds, 0.1, 1.0) * fps));
    // (a part of sound is its length less a coded frame at the shortest and its target is a coded frame more: 13
    // frames keep the shortest at 85% of the target, the target's rounding to a millisecond counted)
    if (coded > 0) plan.partFrames = std::max(plan.partFrames, int64_t(std::ceil(coded * 13 * fps - 1e-9)));
    const int64_t segment = std::max<int64_t>(1, std::llround(std::clamp(segmentSeconds, 1.0, 6.0) * fps));
    plan.segmentFrames = std::max<int64_t>(1, std::llround(double(segment) / double(plan.partFrames))) * plan.partFrames;
    const double part = double(plan.partFrames) / fps;
    plan.partTarget = std::ceil(part * 1000 - 1e-6) / 1000;
    plan.soundPartTarget = std::ceil((part + coded) * 1000 - 1e-6) / 1000;
    return plan;
}

std::string livePreloadHint(int64_t segment, int partsMade, int partsPerSegment) {
    return partsPerSegment > 0 && partsMade >= partsPerSegment ? partName(segment + 1, 0) : partName(segment, std::max(0, partsMade));
}

int liveBlockingReload(const std::string& playlist, int64_t msn, int part) {
    int64_t sequence = 0, complete = 0;
    int partsAfter = 0, partsBefore = 0;  // (the parts listed after the last segment, and those of the last segment)
    double partTarget = 0;
    size_t at = 0;
    while (at <= playlist.size()) {
        size_t end = playlist.find('\n', at);
        if (end == std::string::npos) end = playlist.size();
        std::string_view line(playlist.data() + at, end - at);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.remove_suffix(1);
        at = end + 1;
        if (line.rfind("#EXT-X-MEDIA-SEQUENCE:", 0) == 0) sequence = std::atoll(std::string(line.substr(22)).c_str());
        else if (line == "#EXT-X-ENDLIST") return 200;
        else if (line.rfind("#EXT-X-PART-INF:", 0) == 0) {
            const size_t t = line.find("PART-TARGET=");
            if (t != std::string_view::npos) partTarget = std::atof(std::string(line.substr(t + 12)).c_str());
        } else if (line.rfind("#EXT-X-PART:", 0) == 0) ++partsAfter;
        else if (!line.empty() && line[0] != '#') ++complete, partsBefore = partsAfter, partsAfter = 0;
    }
    if (msn < 0) return 400;
    const int64_t last = sequence + complete - 1;
    if (msn <= last) return 200;
    if (msn > last + 2) return 400;
    if (part >= 0) {
        // (the advance part limit: three, or with parts of under a second three seconds of them)
        const int limit = partTarget > 0 && partTarget < 1 ? int(std::ceil(3 / partTarget)) : 3;
        if (msn == last + 1 && partsAfter > part) return 200;
        // (of the segment after the one being made, counted from the last part listed: the parts of the one being made
        // still to come, as many as the last segment had, then its own from its first)
        const int toCome = std::max(0, partsBefore - partsAfter);
        if (part > (msn == last + 1 ? partsAfter - 1 : -1 - toCome) + limit) return 400;
    }
    return 0;
}

// ---- The origin ----

std::string playlistDeltaUpdate(const std::string& playlist, int* skipped) {
    if (skipped) *skipped = 0;
    const QString text = QString::fromStdString(playlist);
    static const QRegularExpression canSkip("CAN-SKIP-UNTIL=([0-9.]+)"), partDuration("DURATION=([0-9.]+)");
    const QRegularExpressionMatch until = canSkip.match(text);
    if (!until.hasMatch() || text.contains("#EXT-X-ENDLIST")) return playlist;
    const double boundary = until.captured(1).toDouble();
    QStringList lines = text.split('\n');
    // The header (up to the first segment's tags), then each segment's lines up to its URI, then the rest (the
    // parts being made, the preload hint, the reports).
    auto segmentTag = [](const QString& l) {
        return l.startsWith("#EXTINF:") || l.startsWith("#EXT-X-PROGRAM-DATE-TIME:") || l.startsWith("#EXT-X-GAP") || l.startsWith("#EXT-X-PART:") ||
               l.startsWith("#EXT-X-DATERANGE:") || l.startsWith("#EXT-X-DISCONTINUITY") || l.startsWith("#EXT-X-BITRATE:");
    };
    int at = 0;
    while (at < lines.size() && !segmentTag(lines[at])) ++at;
    struct Seg {
        int from = 0, to = 0;  // its lines [from, to]
        double end = 0;        // its end, from the first's start
    };
    std::vector<Seg> segs;
    double t = 0, trailing = 0;
    int from = at;
    for (int i = at; i < lines.size(); ++i) {
        const QString& l = lines[i];
        if (l.startsWith("#EXTINF:")) t += l.mid(8).section(',', 0, 0).toDouble();
        if (!l.isEmpty() && !l.startsWith('#')) {
            segs.push_back({from, i, t});
            from = i + 1;
            trailing = 0;
        } else if (l.startsWith("#EXT-X-PART:")) {
            const QRegularExpressionMatch d = partDuration.match(l);
            if (d.hasMatch()) trailing += d.captured(1).toDouble();
        }
    }
    // (the parts after the last whole segment are part of the playlist's length: they are what was made last)
    const double end = t + trailing;
    size_t n = 0;
    while (n < segs.size() && end - segs[n].end >= boundary) ++n;
    if (n == 0) return playlist;
    QStringList out = lines.mid(0, at);
    out << QStringLiteral("#EXT-X-SKIP:SKIPPED-SEGMENTS=%1").arg(qulonglong(n));
    // (the skipped segments' date ranges stay: they belong to the playlist, not to a segment)
    for (int i = segs.front().from; i <= segs[n - 1].to; ++i)
        if (lines[i].startsWith("#EXT-X-DATERANGE:")) out << lines[i];
    out << lines.mid(segs[n - 1].to + 1);
    if (skipped) *skipped = int(n);
    return out.join('\n').toStdString();
}

namespace {

class OriginServer : public QTcpServer {
public:
    std::function<void(qintptr)> incoming;

protected:
    void incomingConnection(qintptr fd) override { incoming(fd); }
};

double targetDuration(const QByteArray& text) {
    const int at = text.indexOf("#EXT-X-TARGETDURATION:");
    return at < 0 ? 6 : std::max(1.0, text.mid(at + 22, 8).trimmed().split('\n').front().toDouble());
}

QByteArray contentType(const QString& rel) {
    if (rel.endsWith(".m3u8", Qt::CaseInsensitive)) return "application/vnd.apple.mpegurl";
    if (rel.endsWith(".mpd", Qt::CaseInsensitive)) return "application/dash+xml";
    if (rel.endsWith(".m4s", Qt::CaseInsensitive) || rel.endsWith(".mp4", Qt::CaseInsensitive)) return "video/mp4";
    if (rel.endsWith(".ts", Qt::CaseInsensitive)) return "video/mp2t";
    if (rel.endsWith(".vtt", Qt::CaseInsensitive)) return "text/vtt";
    if (rel.endsWith(".html", Qt::CaseInsensitive)) return "text/html; charset=utf-8";
    if (rel.endsWith(".js", Qt::CaseInsensitive)) return "text/javascript";
    return "application/octet-stream";
}

bool isAllowedLiveExtension(const QString& rel, bool loopback) {
    if (rel.endsWith(QLatin1String(".m3u8"), Qt::CaseInsensitive) || rel.endsWith(QLatin1String(".mpd"), Qt::CaseInsensitive) ||
        rel.endsWith(QLatin1String(".m4s"), Qt::CaseInsensitive) || rel.endsWith(QLatin1String(".mp4"), Qt::CaseInsensitive) ||
        rel.endsWith(QLatin1String(".ts"), Qt::CaseInsensitive) || rel.endsWith(QLatin1String(".vtt"), Qt::CaseInsensitive))
        return true;
    // Loopback-only player harness assets (never exposed on non-loopback binds).
    if (loopback && (rel.endsWith(QLatin1String(".html"), Qt::CaseInsensitive) || rel.endsWith(QLatin1String(".js"), Qt::CaseInsensitive)))
        return true;
    return false;
}

// Resolves `rel` strictly inside the canonical `rootDir`, rejecting any symlink segment,
// non-regular file (directories/FIFOs/devices), or canonical escape outside `rootDir`.
bool resolveInOriginRoot(const QString& rootDir, const QString& rel, QString* fullPath, bool* exists) {
    const QFileInfo rootFi(rootDir);
    const QString canonRoot = rootFi.canonicalFilePath();
    if (canonRoot.isEmpty() || !rootFi.isDir()) return false;
    const QString rootPrefix = canonRoot.endsWith(QLatin1Char('/')) ? canonRoot : canonRoot + QLatin1Char('/');
    const QStringList parts = rel.split(QLatin1Char('/'));
    if (parts.isEmpty()) return false;
    QString cur = canonRoot;
    for (qsizetype i = 0; i < parts.size(); ++i) {
        const QString& part = parts[i];
        if (part.isEmpty() || part == QLatin1String(".") || part == QLatin1String("..") || part.startsWith(QLatin1Char('.')))
            return false;
        cur += QLatin1Char('/') + part;
        const QFileInfo segFi(cur);
        if (segFi.isSymLink()) return false;
        const bool isLast = i + 1 == parts.size();
        if (!isLast && segFi.exists()) {
            if (!segFi.isDir()) return false;
            const QString canonSeg = segFi.canonicalFilePath();
            if (canonSeg.isEmpty() || !canonSeg.startsWith(rootPrefix)) return false;
        }
    }
    const QFileInfo leafFi(cur);
    if (leafFi.isSymLink()) return false;
    if (leafFi.exists()) {
        if (!leafFi.isFile()) return false;
        const QString canonLeaf = leafFi.canonicalFilePath();
        if (canonLeaf.isEmpty() || !canonLeaf.startsWith(rootPrefix)) return false;
        *fullPath = canonLeaf;
        *exists = true;
        return true;
    }
    *fullPath = cur;
    *exists = false;
    return true;
}

#ifdef _WIN32
// Where an open file or folder really is, the links on the way to it followed ("" where its drive cannot say it in the
// form `kind`: some RAM disks and network drives have no drive letter to give).
std::wstring finalPath(HANDLE h, DWORD kind) {
    std::wstring path(size_t(MAX_PATH) + 1, L'\0');
    DWORD n = GetFinalPathNameByHandleW(h, path.data(), DWORD(path.size()), kind);
    if (n >= path.size()) {
        path.resize(size_t(n) + 1);
        n = GetFinalPathNameByHandleW(h, path.data(), DWORD(path.size()), kind);
    }
    if (n == 0 || n >= path.size()) return {};
    path.resize(n);
    return path;
}

// Whether the open `file` is inside the folder `rootDir`, wherever the names it was opened by led.
bool isInFolder(HANDLE file, const QString& rootDir) {
    const HANDLE folder = CreateFileW(QDir::toNativeSeparators(rootDir).toStdWString().c_str(), FILE_READ_ATTRIBUTES,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (folder == INVALID_HANDLE_VALUE) return false;
    bool inside = true;  // (a drive that says neither where the file is nor where the folder is: served as it always was)
    for (const DWORD kind : {DWORD(VOLUME_NAME_DOS), DWORD(VOLUME_NAME_NT)}) {
        std::wstring at = finalPath(folder, kind);
        const std::wstring is = finalPath(file, kind);
        if (at.empty() || is.empty()) continue;
        if (at.back() != L'\\') at += L'\\';
        inside = is.size() > at.size() && CompareStringOrdinal(is.c_str(), int(at.size()), at.c_str(), int(at.size()), TRUE) == CSTR_EQUAL;
        break;
    }
    CloseHandle(folder);
    return inside;
}
#endif

// Opens `rel` inside `rootDir` to read, going down from the folder a name at a time and following no link: what was a
// file when it was looked at (resolveInOriginRoot) may be a link to somewhere else by now, put there by anything that
// can write in the folder, and what a link leads to is not the package's to serve. `f` is named by its path already.
bool openInOrigin(QFile& f, const QString& rootDir, const QString& rel) {
#ifdef _WIN32
    // (A file is opened there by its whole path, and any user may put a link to a folder, a junction, in one of its
    // folders' places: where what was opened really is gets asked before any of it is read.)
    (void)rel;
    if (!f.open(QIODevice::ReadOnly)) return false;
    const intptr_t file = _get_osfhandle(f.handle());
    if (file != -1 && isInFolder(reinterpret_cast<HANDLE>(file), rootDir)) return true;
    f.close();
    return false;
#else
    int at = ::open(QFile::encodeName(rootDir).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    const QStringList parts = rel.split(QLatin1Char('/'));
    for (qsizetype i = 0; i < parts.size() && at >= 0; ++i) {
        // (a pipe or a device put there is opened without waiting for its other end, and refused below)
        const int kind = i + 1 < parts.size() ? O_DIRECTORY : O_NONBLOCK;
        const int next = ::openat(at, QFile::encodeName(parts[i]).constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | kind);
        ::close(at);
        at = next;
    }
    if (at < 0) return false;
    struct stat is {};
    if (::fstat(at, &is) != 0 || !S_ISREG(is.st_mode) || !f.open(at, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        ::close(at);
        return false;
    }
    return true;
#endif
}

}  // namespace

struct LiveOrigin::State {
    std::string folder, address;
    bool loopback = true;
    std::function<bool(const std::string&)> growing;
    double waitSeconds = 10;
    std::thread thread;
    std::mutex m;
    QEventLoop* loop = nullptr;
    int port = 0;
    std::atomic<int64_t> heldBytes{0};  // (bytes handed to connections that their clients have not taken yet)
    std::atomic<int> keptNow{0};
    std::atomic<int> waitingNow{0};     // (whole requests held for what is not there yet)
    std::atomic<int64_t> letGo{0};      // (connections let go by the 512 kept)
    std::atomic<int64_t> failed{0};     // (connections ended by an error of their own; the last one's text, under m)
    std::string lastError;
    int sendBuffer = 0;

    // A connection's one request (each answered, then closed). Kept until its socket is gone.
    struct Request {
        QTcpSocket* socket = nullptr;
        QByteArray in;
        // (gone: let go, its socket deleted once control is back in the loop)
        // (sending: a whole file going out a piece at a time, as its client takes it; `length` bytes in all)
        bool parsed = false, head = false, streaming = false, sending = false, done = false, skip = false, gone = false;
        qint64 length = 0;
        QString rel;
        int64_t msn = -1;
        int part = -1;
        Clock::time_point came;
        Clock::time_point accepted = Clock::now();  // (a request not whole 10 s after this is let go)
        // (when the client last took some of what it was sent: an answer it has not taken any of for 20 s is let go)
        Clock::time_point moved = accepted;
        qint64 sent = 0;
        // (a held playlist request: the file as last read, so it is read again only when it has changed, or every
        // tenth of a second at least)
        qint64 seenSize = -1, seenModified = -1;
        Clock::time_point seenAt;
        double holdFor = 0;
    };
    std::vector<std::unique_ptr<Request>> requests;

    static QByteArray headers(int code, const QByteArray& type, qint64 length, bool chunked) {
        const char* reason = code == 200 ? "OK" : code == 204 ? "No Content" : code == 400 ? "Bad Request" : code == 404 ? "Not Found"
                             : code == 405 ? "Method Not Allowed" : "Service Unavailable";
        QByteArray h = "HTTP/1.1 " + QByteArray::number(code) + " " + reason + "\r\n";
        h += "Access-Control-Allow-Origin: *\r\nAccess-Control-Allow-Methods: GET, HEAD, OPTIONS\r\nAccess-Control-Allow-Headers: *\r\n"
             "Access-Control-Expose-Headers: Date\r\nCache-Control: no-cache\r\nConnection: close\r\n";
        h += "Date: " + QLocale::c().toString(QDateTime::currentDateTimeUtc(), "ddd, dd MMM yyyy HH:mm:ss 'GMT'").toLatin1() + "\r\n";
        if (!type.isEmpty()) h += "Content-Type: " + type + "\r\n";
        if (chunked) h += "Transfer-Encoding: chunked\r\n";
        else if (length >= 0) h += "Content-Length: " + QByteArray::number(length) + "\r\n";
        return h + "\r\n";
    }
    // (what is sent counts as taken when nothing was waiting before it: the 20 s are from then)
    void send(Request& r, const QByteArray& bytes) {
        if (r.socket->bytesToWrite() == 0) r.moved = Clock::now();
        // (in pieces, each handed to the system on its own: Windows takes one send whole, however far past the
        // connection's buffer, so a client that reads nothing would be sent all of a big file and never seen to stall)
        constexpr qsizetype kPiece = 64 << 10;
        if (bytes.size() <= kPiece) r.socket->write(bytes);
        else
            for (qsizetype at = 0; at < bytes.size(); at += kPiece) r.socket->write(bytes.mid(at, kPiece));
    }
    void close(Request& r) {
        r.done = true;
        r.socket->disconnectFromHost();
    }
    // Lets a connection go at once, unanswered or not wholly sent.
    void drop(Request& r) {
        r.done = r.gone = true;
        r.socket->abort();
        r.socket->deleteLater();
    }
    // Whether a request is an answer, a file or a growing segment that its client has not taken any of for 20 s.
    static bool stalled(const Request& r, Clock::time_point now) {
        return !r.gone && (r.done || r.streaming || r.sending) && r.socket->bytesToWrite() > 0 && now - r.moved > std::chrono::seconds(20);
    }
    // A file's bytes are read as its client takes them: no more than this waits in a connection at once, so clients
    // that read nothing hold a quarter of a megabyte each and not the files they asked for.
    static constexpr qint64 kHeld = 256 << 10;
    // How much more of a file a connection can be handed now.
    static qint64 room(const Request& r) { return std::max<qint64>(0, kHeld - r.socket->bytesToWrite()); }
    void answer(Request& r, int code, const QByteArray& type, const QByteArray& body) {
        send(r, headers(code, type, body.size(), false));
        if (!r.head) send(r, body);
        close(r);
    }
    bool after(const Request& r, double seconds) const { return Clock::now() > r.came + std::chrono::milliseconds(int64_t(seconds * 1000)); }

    // A playlist or manifest as it is now, read once each time it changes and its text shared by every request (one
    // kept from a long event's start is a megabyte or more, and each player asks for it each part); false when it
    // cannot be read.
    struct Text {
        qint64 size = -1, modified = -1, readAt = -1;
        QByteArray text;
    };
    std::map<QString, Text> texts;
    bool open(QFile& f, const Request& r) const { return openInOrigin(f, QString::fromStdString(folder), r.rel); }
    bool textOf(const Request& r, const QFile& f, QByteArray& text) {
        const QFileInfo fi(f);
        const qint64 size = fi.size(), modified = fi.lastModified().toMSecsSinceEpoch();
        Text& t = texts[fi.absoluteFilePath()];
        // (read again too when it had changed just before it was read: a second change in the same tick of the
        // file's clock would keep its size and time)
        if (t.size != size || t.modified != modified || t.readAt - t.modified < 50) {
            // (through a QFile of its own: one opened by its handle no longer knows its name, and `f` is asked for it again)
            QFile now(f.fileName());
            if (!open(now, r)) return false;
            t.readAt = QDateTime::currentMSecsSinceEpoch();
            t.text = now.readAll();
            // (what was seen before the reading: a change while it is read is read again next time)
            t.size = size, t.modified = modified;
        }
        text = t.text;
        return true;
    }

    // A blocking reload (_HLS_msn, _HLS_part): whether the playlist has what was asked for (else held, answered 503
    // after three target durations; 400 at once when it is further ahead than a player may ask).
    bool playlistCanAnswer(Request& r, QFile& f) {
        const QFileInfo fi(f);
        const qint64 size = fi.size(), modified = fi.lastModified().toMSecsSinceEpoch();
        if (size == r.seenSize && modified == r.seenModified && Clock::now() - r.seenAt < std::chrono::milliseconds(100)) {
            if (after(r, r.holdFor)) answer(r, 503, "text/plain", "Not yet");
            return false;
        }
        QByteArray text;
        if (!textOf(r, f, text)) return false;
        r.seenSize = size, r.seenModified = modified, r.seenAt = Clock::now();
        // (held for three target durations at most)
        r.holdFor = targetDuration(text) * 3;
        const int can = liveBlockingReload(text.toStdString(), r.msn, r.part);
        if (can == 400) {
            answer(r, 400, "text/plain", "Too far ahead");
            return false;
        }
        if (can != 200) {
            if (after(r, r.holdFor)) answer(r, 503, "text/plain", "Not yet");
            return false;
        }
        return true;
    }

    // The newest segment in a folder of the package (the largest number among its seg files, parts too; 0 none),
    // looked up again a tenth of a second after it last was.
    struct Newest {
        int64_t number = 0;
        Clock::time_point at;
    };
    std::map<QString, Newest> newest;
    static bool segmentNumber(const QString& name, int64_t* number) {
        if (!name.startsWith("seg")) return false;
        int digits = 0;
        while (3 + digits < name.size() && name[3 + digits].isDigit()) ++digits;
        if (digits < 1 || digits > 15 || 3 + digits >= name.size() || name[3 + digits] != '.') return false;
        *number = name.mid(3, digits).toLongLong();
        return true;
    }
    int64_t newestSegment(const QDir& dir) {
        Newest& n = newest[dir.absolutePath()];
        const auto now = Clock::now();
        if (n.at != Clock::time_point() && now - n.at < std::chrono::milliseconds(100)) return n.number;
        n.at = now;
        n.number = 0;
        for (const QString& name : dir.entryList({"seg*"}, QDir::Files)) {
            int64_t k = 0;
            if (!name.endsWith(".tmp") && segmentNumber(name, &k)) n.number = std::max(n.number, k);
        }
        return n.number;
    }
    // Whether a file not there is one the packager is about to write: a playlist, an MPD or an init segment in a
    // folder there, or a segment or part numbered from the folder's newest to two past it (one before that is gone
    // or was never made, as a gap's; one further on is not asked for by a player of this package).
    bool coming(const QString& rel, const QFile& f) {
        const QFileInfo fi(f);
        if (!fi.dir().exists()) return false;
        int64_t k = 0;
        if (segmentNumber(fi.fileName(), &k)) {
            if (!rel.endsWith(".m4s") && !rel.endsWith(".ts")) return false;
            const int64_t n = newestSegment(fi.dir());
            return k >= n && k <= n + 2;
        }
        return rel.endsWith(".m3u8") || rel.endsWith(".mp4") || rel.endsWith(".mpd");
    }

    // Answers what can be answered now, else leaves it waiting (the timer asks again).
    void attempt(Request& r) {
        if (r.done || !r.socket) return;
        if (!r.parsed) {
            const int end = r.in.indexOf("\r\n\r\n");
            if (end < 0) {
                if (r.in.size() > 16384) answer(r, 400, "text/plain", "Too long");
                return;
            }
            const QList<QByteArray> first = r.in.left(r.in.indexOf("\r\n")).split(' ');
            r.parsed = true;
            r.came = Clock::now();
            if (first.size() < 2) return answer(r, 400, "text/plain", "Bad request");
            const QByteArray method = first[0];
            if (method == "OPTIONS") return answer(r, 204, {}, {});
            if (method != "GET" && method != "HEAD") return answer(r, 405, "text/plain", "GET or HEAD");
            r.head = method == "HEAD";
            const QUrl url(QStringLiteral("http://origin") + QString::fromLatin1(first[1]));
            const QString p = QDir::cleanPath(url.path(QUrl::FullyDecoded));
            if (p == "/time") return answer(r, 200, "text/plain", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toLatin1());
            r.rel = p.startsWith('/') ? p.mid(1) : p;
            // (inside the folder only, and nothing hidden: no staging or temporary files)
            if (r.rel.isEmpty() || r.rel.contains("..") || r.rel.contains('\\') || r.rel.contains(':') || r.rel.contains(QChar(0)) ||
                r.rel.endsWith(".tmp", Qt::CaseInsensitive) || !isAllowedLiveExtension(r.rel, loopback))
                return answer(r, 404, "text/plain", "Not found");
            for (const QString& part : r.rel.split('/'))
                if (part.isEmpty() || part.startsWith('.')) return answer(r, 404, "text/plain", "Not found");
            const QUrlQuery q(url);
            if (q.hasQueryItem("_HLS_msn") || q.hasQueryItem("_HLS_part")) {
                // (a part is asked for with its segment, and both are numbers: else a bad request)
                bool msnOk = false, partOk = true;
                r.msn = q.queryItemValue("_HLS_msn").toLongLong(&msnOk);
                r.part = q.hasQueryItem("_HLS_part") ? q.queryItemValue("_HLS_part").toInt(&partOk) : -1;
                if (r.rel.endsWith(".m3u8") && (!msnOk || !partOk || r.msn < 0 || (q.hasQueryItem("_HLS_part") && r.part < 0)))
                    return answer(r, 400, "text/plain", "_HLS_msn and _HLS_part are a segment's number and a part of it");
                if (!msnOk || !partOk) r.msn = -1, r.part = -1;
            }
            r.skip = q.queryItemValue("_HLS_skip") == "YES" || q.queryItemValue("_HLS_skip") == "v2";
        }
        QString resolvedPath;
        bool resolvedExists = false;
        if (!resolveInOriginRoot(QString::fromStdString(folder), r.rel, &resolvedPath, &resolvedExists)) {
            if (r.streaming || r.sending) return drop(r);
            return answer(r, 404, "text/plain", "Not found");
        }
        QFile f(resolvedPath);
        const bool grows = growing && growing(r.rel.toStdString());
        if (r.streaming) {
            // A segment as it grows: what is new (as much as its client has room for), then (once finished) the end.
            if (grows && (!resolvedExists || QFileInfo(f).size() <= r.sent)) return;  // (nothing new yet)
            const qint64 most = room(r);
            if (most <= 0) return;  // (its client has yet to take what it was sent)
            if (resolvedExists && open(f, r) && f.size() > r.sent && f.seek(r.sent)) {
                const QByteArray more = f.read(std::min(f.size() - r.sent, most));
                if (!more.isEmpty()) {
                    send(r, QByteArray::number(qlonglong(more.size()), 16) + "\r\n" + more + "\r\n");
                    r.sent += more.size();
                }
            }
            if (!grows && (!f.isOpen() || f.size() <= r.sent)) {
                send(r, "0\r\n\r\n");
                close(r);
            }
            return;
        }
        if (r.sending) {
            // A whole file: the next piece, read when its client has taken the last. (Opened for each: a file held
            // open could not be renamed or deleted under Windows.) A file that went, or was cut short, cannot be
            // finished at the length promised: the connection is let go.
            const qint64 most = std::min(room(r), r.length - r.sent);
            if (most <= 0) return;
            const QByteArray more = resolvedExists && open(f, r) && f.seek(r.sent) ? f.read(most) : QByteArray();
            if (more.isEmpty()) return drop(r);
            send(r, more);
            r.sent += more.size();
            if (r.sent >= r.length) close(r);
            return;
        }
        if (!resolvedExists) {
            // (waited for only when it is a name the packager is about to write, in a folder it writes)
            if (!coming(r.rel, f) || after(r, waitSeconds)) answer(r, 404, "text/plain", "Not found");
            return;
        }
        if (r.skip && r.rel.endsWith(".m3u8")) {
            // (a delta update: the playlist as it is when it can be answered, its old segments skipped)
            if (r.msn >= 0 && !playlistCanAnswer(r, f)) return;
            QByteArray text;
            if (!textOf(r, f, text)) {
                if (after(r, waitSeconds)) answer(r, 404, "text/plain", "Not found");
                return;
            }
            return answer(r, 200, contentType(r.rel), QByteArray::fromStdString(playlistDeltaUpdate(text.toStdString())));
        }
        if (r.msn >= 0 && r.rel.endsWith(".m3u8") && !playlistCanAnswer(r, f)) return;
        if (grows) {
            send(r, headers(200, contentType(r.rel), -1, true));
            if (r.head) return close(r);  // (the headers alone)
            r.streaming = true;
            return attempt(r);
        }
        const bool listing = r.rel.endsWith(".mpd") || r.rel.endsWith(".m3u8");
        QByteArray body;
        if (listing ? !textOf(r, f, body) : !open(f, r)) {
            if (after(r, waitSeconds)) answer(r, 404, "text/plain", "Not found");
            return;
        }
        if (!listing && f.size() > kHeld) {
            // (a file larger than a connection may hold: its headers now, its bytes as the client takes them)
            r.length = f.size();
            send(r, headers(200, contentType(r.rel), r.length, false));
            if (r.head) return close(r);
            r.sending = true;
            f.close();
            return attempt(r);
        }
        if (!listing) body = f.readAll();
        if (r.rel.endsWith(".mpd")) {
            // (the clock as it is when sent)
            const QByteArray scheme = "urn:mpeg:dash:utc:direct:2014\" value=\"";
            const int at = body.indexOf(scheme);
            if (at >= 0) {
                const int from = at + int(scheme.size()), to = body.indexOf('"', from);
                if (to > from) body.replace(from, to - from, QDateTime::currentDateTimeUtc().toString("yyyy-MM-ddTHH:mm:ss.zzzZ").toLatin1());
            }
        }
        answer(r, 200, contentType(r.rel), body);
    }

    void run(std::promise<std::string>& started) {
        QEventLoop l;
        OriginServer server;
        server.setMaxPendingConnections(64);
        server.incoming = [&](qintptr fd) {
            auto* socket = new QTcpSocket(&server);
            // (full: the oldest still sending its request makes room, so connections that never finish one cannot
            // keep players out)
            auto open = std::count_if(requests.begin(), requests.end(), [](const std::unique_ptr<Request>& q) { return !q->done; });
            if (open >= 256) {
                Request* oldest = nullptr;
                for (auto& q : requests)
                    if (!q->parsed && !q->done && (!oldest || q->accepted < oldest->accepted)) oldest = q.get();
                if (oldest) {
                    drop(*oldest);  // (its request goes with the socket, once control is back in the loop)
                    --open;
                } else {
                    // (all whole requests: the one held longest for something not yet made is told to come back, so
                    // requests for what is not there cannot keep players out either; longest by when its connection
                    // was taken, as its client counts the wait, rather than when its request was read, an order
                    // Windows's notices of sockets to read need not keep)
                    for (auto& q : requests)
                        if (q->parsed && !q->done && !q->streaming && !q->sending && (!oldest || q->accepted < oldest->accepted)) oldest = q.get();
                    if (oldest) {
                        answer(*oldest, 503, "text/plain", "Busy");
                        --open;
                    } else {
                        // (all being sent a file or a growing segment: the one whose client has taken nothing for
                        // longest is let go, so clients that ask for a segment and read none of it cannot keep
                        // players out while it is made)
                        for (auto& q : requests)
                            if (!q->done && (q->streaming || q->sending) && (!oldest || q->moved < oldest->moved)) oldest = q.get();
                        if (oldest) {
                            drop(*oldest);
                            --open;
                        }
                    }
                }
            }
            // (and with 512 kept, answered ones among them still being sent, the one whose client has taken
            // nothing for longest makes room: clients that never read what they asked for cannot keep players out)
            auto kept = std::count_if(requests.begin(), requests.end(), [](const std::unique_ptr<Request>& q) { return !q->gone; });
            if (kept >= 512) {
                Request* stuck = nullptr;
                for (auto& q : requests)
                    if (q->done && !q->gone && (!stuck || q->moved < stuck->moved)) stuck = q.get();
                if (stuck) {
                    drop(*stuck);
                    --kept;
                    ++letGo;
                }
            }
            if (!socket->setSocketDescriptor(fd) || open >= 256 || kept >= 512) {
                socket->abort();
                socket->deleteLater();
                return;
            }
            socket->setReadBufferSize(32768);
            if (sendBuffer > 0) socket->setSocketOption(QAbstractSocket::SendBufferSizeSocketOption, sendBuffer);
#ifdef Q_OS_WIN
            // (Windows otherwise takes many megabytes into a connection's send buffer whether or not its client reads
            // them, so a client that reads nothing still seemed to take what it was sent)
            else socket->setSocketOption(QAbstractSocket::SendBufferSizeSocketOption, 1 << 20);
#endif
            auto r = std::make_unique<Request>();
            r->socket = socket;
            Request* raw = r.get();
            requests.push_back(std::move(r));
            QObject::connect(socket, &QTcpSocket::readyRead, &server, [this, raw] {
                if (raw->done) return;
                raw->in += raw->socket->readAll();
                attempt(*raw);
            });
            QObject::connect(socket, &QTcpSocket::bytesWritten, &server, [this, raw] {
                raw->moved = Clock::now();
                // (a file or a growing segment: its next piece as soon as there is room for it)
                if (!raw->done && (raw->sending || raw->streaming)) attempt(*raw);
            });
            QObject::connect(socket, &QAbstractSocket::errorOccurred, &server, [this, raw](QAbstractSocket::SocketError e) {
                if (raw->gone) return;
                // (a client closing its end with nothing left to send it, its answer taken or between requests, is
                // how a connection ends, not a failure: nightly 2 Dec)
                if (e == QAbstractSocket::RemoteHostClosedError && raw->socket->bytesToWrite() == 0 && !raw->sending && !raw->streaming) return;
                ++failed;
                const std::string text = raw->socket->errorString().toStdString() + " (" + std::to_string(int(e)) + "), " +
                                         std::to_string(raw->socket->bytesToWrite()) + " bytes still to send" + (raw->done ? ", answered" : "");
                std::lock_guard lock(m);
                lastError = text;
            });
            QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            // (the request goes with its socket)
            QObject::connect(socket, &QObject::destroyed, &server, [this, raw] {
                requests.erase(std::remove_if(requests.begin(), requests.end(), [raw](const std::unique_ptr<Request>& q) { return q.get() == raw; }),
                               requests.end());
            });
        };
        const QHostAddress host(QString::fromStdString(address));
        if (!server.listen(host, quint16(port))) {
            started.set_value("Cannot listen on " + address + ":" + std::to_string(port) + ": " + server.errorString().toStdString());
            return;
        }
        port = server.serverPort();
        QTimer tick;
        QObject::connect(&tick, &QTimer::timeout, &server, [this] {
            // (a copy: answering can close a socket, but it goes only once control is back in the loop)
            std::vector<Request*> waiting, slow;
            const auto now = Clock::now();
            for (auto& r : requests)
                if (stalled(*r, now)) slow.push_back(r.get());
                else if (!r->done && r->parsed) waiting.push_back(r.get());
                else if (!r->done && now - r->accepted > std::chrono::seconds(10)) slow.push_back(r.get());
            for (Request* r : waiting) attempt(*r);
            for (Request* r : slow) drop(*r);
            int64_t held = 0;
            int keptCount = 0;
            for (auto& r : requests)
                if (!r->gone && r->socket) held += r->socket->bytesToWrite(), ++keptCount;
            heldBytes.store(held);
            keptNow.store(keptCount);
            waitingNow.store(int(std::count_if(requests.begin(), requests.end(), [](const std::unique_ptr<Request>& q) {
                return q->parsed && !q->done && !q->streaming && !q->sending;
            })));
        });
        tick.start(10);
        {
            std::lock_guard lock(m);
            loop = &l;
        }
        started.set_value({});
        l.exec();
        {
            std::lock_guard lock(m);
            loop = nullptr;
        }
        tick.stop();
        QObject::disconnect(&server, nullptr, nullptr, nullptr);
        for (QTcpSocket* socket : server.findChildren<QTcpSocket*>()) {
            QObject::disconnect(socket, nullptr, nullptr, nullptr);
            socket->abort();
        }
        requests.clear();
    }
};

LiveOrigin::LiveOrigin() : s_(std::make_unique<State>()) {}

LiveOrigin::~LiveOrigin() { stop(); }

bool LiveOrigin::start(const std::string& folder, int port, std::function<bool(const std::string&)> growing, std::string* error,
                       const std::string& address, double waitSeconds) {
    if (s_->thread.joinable()) {
        if (error) *error = "The origin is already serving";
        return false;
    }
    s_->folder = QDir(QString::fromStdString(folder)).absolutePath().toStdString();
    s_->growing = std::move(growing);
    s_->address = address.empty() ? "127.0.0.1" : address;
    const QHostAddress parsedAddress(QString::fromStdString(s_->address));
    if (parsedAddress.isNull()) {
        if (error) *error = "Invalid listen address: " + s_->address;
        return false;
    }
    s_->loopback = parsedAddress.isLoopback();
    s_->port = std::max(0, port);
    s_->waitSeconds = std::clamp(waitSeconds, 0.5, 60.0);
    std::promise<std::string> started;
    std::future<std::string> ready = started.get_future();
    s_->thread = std::thread([this, &started] { s_->run(started); });
    const std::string why = ready.get();
    if (!why.empty()) {
        s_->thread.join();
        if (error) *error = why;
        return false;
    }
    return true;
}

int LiveOrigin::port() const { return s_->port; }

int64_t LiveOrigin::bytesWaiting() const { return s_->heldBytes.load(); }

int LiveOrigin::connectionsKept() const { return s_->keptNow.load(); }

int64_t LiveOrigin::connectionsLetGo() const { return s_->letGo.load(); }
int LiveOrigin::requestsWaiting() const { return s_->waitingNow.load(); }

int64_t LiveOrigin::connectionsFailed() const { return s_->failed.load(); }

std::string LiveOrigin::lastConnectionError() const {
    std::lock_guard lock(s_->m);
    return s_->lastError;
}

void LiveOrigin::setSendBuffer(int bytes) { s_->sendBuffer = std::max(0, bytes); }

void LiveOrigin::stop() {
    if (!s_->thread.joinable()) return;
    for (;;) {
        {
            std::lock_guard lock(s_->m);
            if (s_->loop) {
                QMetaObject::invokeMethod(s_->loop, "quit", Qt::QueuedConnection);
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    s_->thread.join();
}

}  // namespace montage
