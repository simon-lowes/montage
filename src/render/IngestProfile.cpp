// Montage — broadcasters' ingest profiles for long-GOP deliveries (render/IngestProfile.h).
#include "IngestProfile.h"

#include <QDir>
#include <QFile>
#include <algorithm>
#include <cmath>
#include <map>

#include "render/NalBits.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/pixdesc.h>
}

namespace montage {

int IngestProfile::gopFor(Rational fps) const {
    const double f = fps.toDouble();
    // (25 and 50 frames a second, against 24, 30 and 60 and their 1000/1001 rates)
    const bool pal = std::abs(f - 25) < 0.5 || std::abs(f - 50) < 0.5;
    return pal ? gop25 : gop30;
}

const std::vector<IngestProfile>& ingestProfiles() {
    static const std::vector<IngestProfile> profiles = [] {
        std::vector<IngestProfile> v;
        IngestProfile m;
        m.id = "mpeg2-422-hd";
        m.name = "MPEG-2 4:2:2P@HL long GOP, HD, 50 Mb/s (RDD 9, MXF)";
        m.codec = "mpeg2video", m.container = "mxf", m.pixFmt = "yuv422p", m.codecProfile = "4:2:2";
        m.gop25 = 12, m.gop30 = 15, m.bFrames = 2;
        m.bitRate = 50000000, m.bufferBits = 17825792;
        v.push_back(m);
        IngestProfile h;
        h.id = "h264-hd-cbr";
        h.name = "H.264 High long GOP, HD, 20 Mb/s CBR (MPEG-TS)";
        h.codec = "libx264", h.container = "ts", h.pixFmt = "yuv420p", h.codecProfile = "High";
        h.gop25 = 24, h.gop30 = 30, h.bFrames = 2;
        h.bitRate = 20000000, h.bufferBits = 20000000;
        v.push_back(h);
        IngestProfile e;
        e.id = "hevc-uhd-cbr";
        e.name = "HEVC Main 10 long GOP, UHD, 40 Mb/s CBR (MPEG-TS)";
        e.codec = "libx265", e.container = "ts", e.pixFmt = "yuv420p10le", e.codecProfile = "Main 10";
        e.width = 3840, e.height = 2160;
        e.gop25 = 24, e.gop30 = 32, e.bFrames = 3;
        e.bitRate = 40000000, e.bufferBits = 40000000;
        v.push_back(e);
        return v;
    }();
    return profiles;
}

const IngestProfile* ingestProfile(const std::string& id) {
    for (const IngestProfile& p : ingestProfiles())
        if (p.id == id) return &p;
    return nullptr;
}

ExportSettings ingestExportSettings(const IngestProfile& p, ExportSettings s, Rational fps) {
    s.videoCodec = p.codec;
    s.width = p.width, s.height = p.height;
    s.pixFmt = p.pixFmt;
    s.gop = p.gopFor(fps);
    s.bFrames = p.bFrames;
    s.closedGop = p.everyGopClosed;
    s.hrd = "cbr";
    s.videoBitrate = s.vbvMaxrate = p.bitRate;
    s.vbvBuffer = p.bufferBits;
    s.vbvInit = p.startFullness;
    s.twoPass = false, s.pass = 0;
    s.smartRender = false;
    s.hrdCheck = false;  // (checkIngest checks it)
    if (p.codec == "mpeg2video" && s.audioCodec != "none") s.audioCodec = "pcm_s24le";
    if (p.container == "ts" && s.audioCodec == "pcm_s24le") s.audioCodec = "aac";
    return s;
}

namespace {

constexpr int kMpeg2 = AV_CODEC_ID_MPEG2VIDEO, kH264 = AV_CODEC_ID_H264, kHevc = AV_CODEC_ID_HEVC;

struct Packet {
    std::vector<uint8_t> data;
    int64_t pts = AV_NOPTS_VALUE;
};

// The units of an Annex B stream (start codes taken off), or of a length-prefixed one.
std::vector<std::pair<const uint8_t*, size_t>> units(const std::vector<uint8_t>& d, int lengthSize) {
    std::vector<std::pair<const uint8_t*, size_t>> out;
    const size_t n = d.size();
    if (lengthSize > 0) {
        size_t i = 0;
        while (i + size_t(lengthSize) <= n) {
            size_t len = 0;
            for (int k = 0; k < lengthSize; ++k) len = len << 8 | d[i + size_t(k)];
            i += size_t(lengthSize);
            if (len > n - i) break;
            out.push_back({d.data() + i, len});
            i += len;
        }
        return out;
    }
    auto startCode = [&](size_t at) { return at + 3 <= n && d[at] == 0 && d[at + 1] == 0 && d[at + 2] == 1; };
    size_t i = 0;
    while (i < n && !startCode(i)) ++i;
    while (i < n) {
        const size_t from = i + 3;
        size_t j = from;
        while (j < n && !startCode(j)) ++j;
        size_t end = j;
        while (end > from && j < n && d[end - 1] == 0) --end;
        if (end > from) out.push_back({d.data() + from, end - from});
        i = j;
    }
    return out;
}

// One coded picture's type and whether it starts a (closed) GOP, from its packet.
struct Coded {
    char type = '?';
    bool gopStart = false, closed = false;
    bool leadingSkipped = false;  // HEVC: a RASL picture (refers before its CRA)
    int temporalReference = -1;   // MPEG-2: its place in display order within its GOP
};

Coded mpeg2Picture(const std::vector<uint8_t>& d) {
    Coded c;
    const size_t n = d.size();
    for (size_t i = 0; i + 8 <= n; ++i) {
        if (d[i] != 0 || d[i + 1] != 0 || d[i + 2] != 1) continue;
        const uint8_t code = d[i + 3];
        if (code == 0xB8) {
            // group_of_pictures_header: time_code (25 bits), closed_gop, broken_link
            nal::Reader r(d.data() + i + 4, n - i - 4);
            r.skip(25);
            c.gopStart = true;
            c.closed = r.flag();
            if (r.flag()) c.closed = false;  // (broken_link: what it referred to is gone)
        } else if (code == 0x00) {
            nal::Reader r(d.data() + i + 4, n - i - 4);
            c.temporalReference = int(r.u(10));
            const int t = int(r.u(3));
            c.type = t == 1 ? 'I' : t == 2 ? 'P' : t == 3 ? 'B' : '?';
            break;
        }
    }
    return c;
}

Coded avcPicture(int codec, const std::vector<uint8_t>& d, int lengthSize, const std::map<int, int>& extraBits) {
    Coded c;
    for (const auto& [p, n] : units(d, lengthSize)) {
        if (n < 3) continue;
        if (codec == kH264) {
            const int t = p[0] & 31;
            if (t != 1 && t != 5) continue;
            const std::vector<uint8_t> rbsp = nal::unescape(p, std::min<size_t>(n, 64), 1);
            nal::Reader r(rbsp);
            r.ue();  // first_mb_in_slice
            const int st = int(r.ue() % 5);
            c.type = st == 2 || st == 4 ? 'I' : st == 1 ? 'B' : 'P';
            if (t == 5) c.gopStart = c.closed = true;
            else if (c.type == 'I') c.gopStart = true;  // (an I-picture that is not IDR: an open GOP's start)
            return c;
        }
        const int t = (p[0] >> 1) & 63;
        if (t > 21) continue;  // (not a slice)
        const std::vector<uint8_t> rbsp = nal::unescape(p, std::min<size_t>(n, 64), 2);
        nal::Reader r(rbsp);
        const bool first = r.flag();
        if (!first) continue;
        if (t >= 16) r.flag();  // no_output_of_prior_pics_flag
        const int pps = int(r.ue());
        const auto it = extraBits.find(pps);
        r.skip(size_t(it != extraBits.end() ? it->second : 0));
        const int st = int(r.ue());
        c.type = st == 2 ? 'I' : st == 0 ? 'B' : 'P';
        if (t >= 16 && t <= 21) {
            // (IDR closed; a CRA closed unless RASL pictures follow it, found later; a broken link not)
            c.gopStart = true;
            c.closed = t >= 19;
        }
        c.leadingSkipped = t == 8 || t == 9;
        return c;
    }
    return c;
}

std::string formatDelay(double s) {
    char b[64];
    std::snprintf(b, sizeof b, "%.4f s", s);
    return b;
}

}  // namespace

IngestCheck checkIngest(const std::string& path, const IngestProfile& prof) {
    IngestCheck c;
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) {
        c.error = "Cannot open " + path;
        return c;
    }
    avformat_find_stream_info(fmt, nullptr);
    const int v = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (v < 0) {
        avformat_close_input(&fmt);
        c.error = path + " has no picture";
        return c;
    }
    const AVStream* st = fmt->streams[v];
    const AVCodecParameters* par = st->codecpar;
    const int codec = par->codec_id;
    c.codec = avcodec_get_name(par->codec_id);
    if (const char* pn = avcodec_profile_name(par->codec_id, par->profile)) c.codecProfile = pn;
    if (const char* f = av_get_pix_fmt_name(AVPixelFormat(par->format))) c.pixFmt = f;
    c.width = par->width, c.height = par->height;
    const AVRational fr = st->avg_frame_rate.num > 0 ? st->avg_frame_rate : st->r_frame_rate;
    c.rate = Rational{fr.num, std::max(1, fr.den)};
    int lengthSize = 0;
    std::map<int, int> extraBits;  // HEVC: each PPS's num_extra_slice_header_bits
    auto readSets = [&](const uint8_t* d, size_t n) {
        if (codec != kHevc) return;
        for (const auto& [p, len] : units(std::vector<uint8_t>(d, d + n), 0)) {
            if (len < 3 || ((p[0] >> 1) & 63) != 34) continue;
            const std::vector<uint8_t> rbsp = nal::unescape(p, len, 2);
            nal::Reader r(rbsp);
            const int id = int(r.ue());
            r.ue();      // sps id
            r.flag();    // dependent_slice_segments_enabled_flag
            r.flag();    // output_flag_present_flag
            extraBits[id] = int(r.u(3));
        }
    };
    if (par->extradata_size > 0 && par->extradata[0] == 1 && (codec == kH264 || codec == kHevc)) {
        // (length-prefixed: avcC or hvcC; HEVC's parameter sets read from its arrays)
        lengthSize = codec == kH264 ? (par->extradata[4] & 3) + 1 : par->extradata_size > 21 ? (par->extradata[21] & 3) + 1 : 4;
        if (codec == kHevc && par->extradata_size > 23) {
            size_t i = 23;
            const size_t n = size_t(par->extradata_size);
            const int arrays = par->extradata[22];
            for (int a = 0; a < arrays && i + 3 <= n; ++a) {
                const int count = par->extradata[i + 1] << 8 | par->extradata[i + 2];
                i += 3;
                for (int k = 0; k < count && i + 2 <= n; ++k) {
                    const size_t len = size_t(par->extradata[i] << 8 | par->extradata[i + 1]);
                    i += 2;
                    if (i + len > n) break;
                    std::vector<uint8_t> annexB = {0, 0, 1};
                    annexB.insert(annexB.end(), par->extradata + i, par->extradata + i + len);
                    readSets(annexB.data(), annexB.size());
                    i += len;
                }
            }
        }
    } else if (par->extradata_size > 0) {
        readSets(par->extradata, size_t(par->extradata_size));
    }
    if (codec != kMpeg2 && codec != kH264 && codec != kHevc) {
        avformat_close_input(&fmt);
        c.error = path + " is not MPEG-2 video, H.264 or HEVC";
        return c;
    }
    // Each picture read as its packet comes (a parameter set before the pictures that use it, as the stream has them),
    // and only what is learnt of it kept: not every packet's bytes, gigabytes for an hour of UHD.
    std::vector<Packet> packets;
    std::vector<Coded> coded;
    AVPacket* pkt = av_packet_alloc();
    while (av_read_frame(fmt, pkt) >= 0) {
        if (pkt->stream_index == v) {
            if (codec == kHevc && lengthSize == 0) readSets(pkt->data, size_t(pkt->size));
            const std::vector<uint8_t> data(pkt->data, pkt->data + pkt->size);
            coded.push_back(codec == kMpeg2 ? mpeg2Picture(data) : avcPicture(codec, data, lengthSize, extraBits));
            c.bits += int64_t(pkt->size) * 8;
            packets.push_back({{}, pkt->pts});
        }
        av_packet_unref(pkt);
    }
    av_packet_free(&pkt);
    avformat_close_input(&fmt);
    if (packets.empty()) {
        c.error = path + " has no coded pictures";
        return c;
    }
    c.read = true;

    // The pictures, in decoding order, and their places in display order (by their times).
    // (MPEG-2: by each GOP's temporal references, as the stream orders them; the others by their times)
    std::vector<int64_t> key(packets.size());
    int64_t gopBase = 0, gopSize = 0;
    for (size_t i = 0; i < packets.size(); ++i) {
        if (codec == kMpeg2) {
            if (coded[i].gopStart) gopBase += gopSize, gopSize = 0;
            ++gopSize;
            key[i] = gopBase + std::max(0, coded[i].temporalReference);
        } else {
            key[i] = packets[i].pts == AV_NOPTS_VALUE ? int64_t(i) : packets[i].pts;
        }
    }
    std::vector<size_t> order(packets.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return key[a] < key[b]; });
    std::vector<int64_t> shown(packets.size());
    for (size_t k = 0; k < order.size(); ++k) shown[order[k]] = int64_t(k);
    // (HEVC: a CRA followed by RASL pictures is an open GOP)
    for (size_t i = 0; i < coded.size(); ++i)
        if (coded[i].leadingSkipped)
            for (size_t j = i; j-- > 0;)
                if (coded[j].gopStart) {
                    coded[j].closed = false;
                    break;
                }
    for (size_t i = 0; i < coded.size(); ++i) c.pictures.push_back({coded[i].type, coded[i].gopStart, coded[i].closed, shown[i]});

    // GOPs: from each GOP start to the next, in decoding order.
    c.everyGopClosed = true;
    int length = 0;
    bool started = false;
    for (const IngestPicture& p : c.pictures) {
        if (p.gopStart) {
            if (started) c.gopLengths.push_back(length);
            started = true;
            length = 0;
            if (!p.closed) c.everyGopClosed = false;
        }
        ++length;
    }
    if (started) c.gopLengths.push_back(length);
    c.firstClosed = !c.pictures.empty() && c.pictures.front().gopStart && c.pictures.front().closed;
    // M: anchors (I and P) in display order, and the most pictures from one to the next.
    std::vector<char> display(c.pictures.size());
    for (const IngestPicture& p : c.pictures) display[size_t(p.shown)] = p.type;
    int last = -1;
    for (size_t k = 0; k < display.size(); ++k) {
        if (display[k] == 'I' && last < 0 && k > 0) c.leadingBefore = true;
        if (display[k] == 'I' || display[k] == 'P') {
            if (last >= 0) c.anchorSpacing = std::max(c.anchorSpacing, int(k) - last);
            last = int(k);
        }
    }

    // The buffer model, and where the file leaves it for the next.
    c.hrd = checkHrd(path);
    const double frame = c.rate.num > 0 ? double(c.rate.den) / c.rate.num : 0.04;
    c.startDelay = c.hrd.initialDelay;
    if (c.hrd.bitRate > 0)
        c.joinDelay = c.startDelay + double(c.pictures.size()) * frame - double(c.bits) / c.hrd.bitRate;

    // Against the profile.
    auto problem = [&](const std::string& s) { c.problems.push_back(s); };
    const std::map<std::string, std::string> names = {{"mpeg2video", "mpeg2video"}, {"libx264", "h264"}, {"libx265", "hevc"}};
    const auto want = names.find(prof.codec);
    if (want != names.end() && c.codec != want->second) problem("The picture is " + c.codec + ", not " + want->second);
    if (!prof.codecProfile.empty() && c.codecProfile != prof.codecProfile)
        problem("The stream's profile is " + (c.codecProfile.empty() ? std::string("not stated") : c.codecProfile) + ", not " + prof.codecProfile);
    if (!prof.pixFmt.empty() && c.pixFmt != prof.pixFmt) problem("The pictures are " + c.pixFmt + ", not " + prof.pixFmt);
    if (prof.width > 0 && (c.width != prof.width || c.height != prof.height))
        problem("The picture is " + std::to_string(c.width) + "x" + std::to_string(c.height) + ", not " + std::to_string(prof.width) + "x" +
                std::to_string(prof.height));
    const int n = prof.gopFor(c.rate);
    if (c.pictures.empty() || !c.pictures.front().gopStart || c.pictures.front().type != 'I') problem("The file does not start on an I-picture");
    if (!c.firstClosed) problem("The file's first GOP is open: its first pictures refer to ones before the file");
    if (c.leadingBefore) problem("Pictures are shown before the file's first I-picture");
    if (prof.everyGopClosed && !c.everyGopClosed) problem("A GOP is open");
    for (size_t g = 0; g < c.gopLengths.size(); ++g) {
        const bool lastGop = g + 1 == c.gopLengths.size();
        if (lastGop ? c.gopLengths[g] > n : c.gopLengths[g] != n) {
            problem("GOP " + std::to_string(g + 1) + " has " + std::to_string(c.gopLengths[g]) + " pictures, not " + std::to_string(n));
            break;
        }
    }
    if (c.anchorSpacing > prof.bFrames + 1)
        problem("Anchors are up to " + std::to_string(c.anchorSpacing) + " pictures apart, not " + std::to_string(prof.bFrames + 1));
    else if (prof.bFrames > 0 && c.pictures.size() > size_t(2 * (prof.bFrames + 1)) && c.anchorSpacing < prof.bFrames + 1)
        problem("Anchors are " + std::to_string(c.anchorSpacing) + " pictures apart, not " + std::to_string(prof.bFrames + 1));
    if (!c.hrd.checked) {
        problem("No buffer model could be checked: " + (c.hrd.note.empty() ? c.hrd.error : c.hrd.note));
    } else {
        if (!c.hrd.signalled) problem("The stream states no buffer model");
        if (!c.hrd.cbr) problem("The stream's rate is not constant");
        if (std::abs(c.hrd.bitRate - double(prof.bitRate)) > double(prof.bitRate) * 0.001)
            problem("The stated rate is " + std::to_string(int64_t(c.hrd.bitRate)) + " bits/s, not " + std::to_string(prof.bitRate));
        if (c.hrd.bufferBits > double(prof.bufferBits) * 1.0001)
            problem("The stated buffer is " + std::to_string(int64_t(c.hrd.bufferBits)) + " bits, more than " + std::to_string(prof.bufferBits));
        if (!c.hrd.conforms()) problem("The stream does not keep its buffer model: " + c.hrd.summary());
        if (c.joinDelay <= 0) problem("The file leaves the buffer with no time for the next file's first picture (" + formatDelay(c.joinDelay) + ")");
    }
    return c;
}

bool joinIngestFiles(const std::vector<std::string>& files, const std::string& out, std::string* error) {
    QFile all(QString::fromStdString(out));
    if (!all.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) *error = "Cannot write " + out;
        return false;
    }
    HrdSplicer splicer;
    bool splicerTried = false;
    int64_t shownBefore = 0;
    int depth = 0;
    // (the first file's picture: every other one must be the same stream, or the join is judged by a model not its own)
    AVCodecID firstCodec = AV_CODEC_ID_NONE;
    int firstWidth = 0, firstHeight = 0;
    AVRational firstRate{0, 1};
    for (const std::string& f : files) {
        AVFormatContext* fmt = nullptr;
        if (avformat_open_input(&fmt, f.c_str(), nullptr, nullptr) < 0) {
            if (error) *error = "Cannot open " + f;
            return false;
        }
        avformat_find_stream_info(fmt, nullptr);
        const int v = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        if (v >= 0) depth = std::max(depth, fmt->streams[v]->codecpar->video_delay);
        const AVCodecParameters* par = v >= 0 ? fmt->streams[v]->codecpar : nullptr;
        if (!par || (par->extradata_size > 0 && par->extradata[0] == 1 && par->codec_id != AV_CODEC_ID_MPEG2VIDEO)) {
            avformat_close_input(&fmt);
            if (error) *error = f + ": the picture is not carried as a byte stream (MPEG-TS or MXF)";
            return false;
        }
        const AVStream* st = fmt->streams[v];
        AVRational rate = st->avg_frame_rate.num > 0 ? st->avg_frame_rate : st->r_frame_rate;
        if (rate.num <= 0 || rate.den <= 0) rate = AVRational{25, 1};
        if (firstCodec == AV_CODEC_ID_NONE) {
            firstCodec = par->codec_id, firstWidth = par->width, firstHeight = par->height, firstRate = rate;
        } else if (par->codec_id != firstCodec || par->width != firstWidth || par->height != firstHeight ||
                   std::fabs(av_q2d(rate) / av_q2d(firstRate) - 1) > 0.002) {  // (a rate as the file states it, to within its rounding)
            auto what = [](AVCodecID id, int w, int h, AVRational r) {
                const AVCodecDescriptor* d = avcodec_descriptor_get(id);
                return std::string(d ? d->long_name : "unknown video") + " " + std::to_string(w) + " x " + std::to_string(h) + " at " +
                       std::to_string(av_q2d(r)).substr(0, 6) + " fps";
            };
            const std::string why = f + " is " + what(par->codec_id, par->width, par->height, rate) + ", the first file " +
                                    what(firstCodec, firstWidth, firstHeight, firstRate) + ": files joined must be one stream";
            avformat_close_input(&fmt);
            if (error) *error = why;
            return false;
        }
        const bool avc = par->codec_id == AV_CODEC_ID_H264 || par->codec_id == AV_CODEC_ID_HEVC;
        const int64_t start = st->start_time != AV_NOPTS_VALUE ? st->start_time : 0;
        // (MPEG-TS times wrap at 2^33, 26 hours at 90 kHz: each picture's time is taken from the file's start modulo
        // that, so a file that crosses the wrap keeps its order and the files after it their places)
        const int wrapBits = st->pts_wrap_bits > 0 && st->pts_wrap_bits < 63 ? st->pts_wrap_bits : 0;
        AVPacket* pkt = av_packet_alloc();
        int64_t last = shownBefore;
        while (av_read_frame(fmt, pkt) >= 0) {
            if (pkt->stream_index != v) {
                av_packet_unref(pkt);
                continue;
            }
            if (!avc) {
                all.write(reinterpret_cast<const char*>(pkt->data), pkt->size);
                av_packet_unref(pkt);
                continue;
            }
            // H.264 and HEVC: the joined stream's access units go through one buffer model, as a server playing the
            // files back to back carries its timing on: picture timing counted on from the join, and each file's
            // buffering period kept where it meets where the buffer stands (nothing padded, so a file that asks for
            // more than the one before leaves shows up as a buffer fault).
            if (!splicer.active() && !splicerTried) {
                splicerTried = true;
                int lengthSize = 0;
                auto sets = hrd::parameterSets(par->codec_id, par->extradata, size_t(std::max(0, par->extradata_size)), lengthSize);
                // (sets carried in band only: the first access unit's own)
                const auto inBand = hrd::parameterSets(par->codec_id, pkt->data, size_t(pkt->size), lengthSize);
                sets.insert(sets.end(), inBand.begin(), inBand.end());
                splicer.start(par->codec_id, sets, 0, av_q2d(rate), std::max(depth, par->video_delay));
            }
            const int64_t pts = pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts;
            int64_t since = pts - start;
            if (wrapBits) {
                // (within the last eighth of the range: a picture shown before the start, as a B-picture can be)
                const int64_t range = int64_t(1) << wrapBits;
                since &= range - 1;
                if (since >= range - range / 8) since -= range;
            }
            const int64_t display = shownBefore + av_rescale_q(since, st->time_base, av_inv_q(rate));
            last = std::max(last, display + 1);
            if (!splicer.active()) {
                all.write(reinterpret_cast<const char*>(pkt->data), pkt->size);
            } else {
                int64_t shown = 0;
                const std::vector<uint8_t> before =
                        splicer.push(std::vector<uint8_t>(pkt->data, pkt->data + pkt->size), display, false, false, &shown);
                all.write(reinterpret_cast<const char*>(before.data()), qint64(before.size()));
            }
            av_packet_unref(pkt);
        }
        shownBefore = last;
        av_packet_free(&pkt);
        avformat_close_input(&fmt);
    }
    if (splicer.active() && splicer.holding()) {
        int64_t shown = 0;
        const std::vector<uint8_t> tail = splicer.finish(&shown);
        all.write(reinterpret_cast<const char*>(tail.data()), qint64(tail.size()));
    }
    return true;
}

std::string ingestJoinProblem(const IngestCheck& before, const IngestCheck& after) {
    if (!before.read || !after.read || !before.hrd.checked || !after.hrd.checked) return {};
    const double frame = after.rate.num > 0 ? double(after.rate.den) / double(after.rate.num) : 0.04;
    // (a file that waits longer for its first picture than the one before leaves takes bits the join has not delivered)
    if (after.startDelay > before.joinDelay + frame / 4)
        return "Its first picture waits " + formatDelay(after.startDelay) + ", longer than the file before leaves (" + formatDelay(before.joinDelay) +
               "): played on from it, the buffer runs dry at the join";
    return {};
}

bool IngestDelivery::passes() const {
    if (checks.empty() || checks.size() != files.size()) return false;
    for (const IngestCheck& c : checks)
        if (!c.passes()) return false;
    return true;
}

bool deliverIngest(const Project& p, const Sequence& seq, const IngestProfile& profile, const ExportSettings& base,
                   const std::vector<FrameTime>& edits, const std::string& folder, const std::string& name, IngestDelivery& out,
                   std::string* error, const std::function<void(double)>& progress) {
    out = {};
    const FrameTime in = base.in >= 0 ? base.in : 0, end = base.out >= 0 ? base.out : seq.duration();
    if (end <= in) {
        if (error) *error = "The range is empty";
        return false;
    }
    std::vector<FrameTime> cuts = {in};
    std::vector<FrameTime> sorted = edits;
    std::sort(sorted.begin(), sorted.end());
    for (const FrameTime e : sorted)
        if (e > cuts.back() && e < end) cuts.push_back(e);
    cuts.push_back(end);
    if (!QDir().mkpath(QString::fromStdString(folder))) {
        if (error) *error = "Cannot make " + folder;
        return false;
    }
    const double total = double(end - in);
    double joinDelay = 0;
    for (size_t k = 0; k + 1 < cuts.size(); ++k) {
        ExportSettings s = ingestExportSettings(profile, base, seq.fps);
        s.in = cuts[k], s.out = cuts[k + 1];
        char number[16];
        std::snprintf(number, sizeof number, "_%02d.", int(k + 1));
        s.path = folder + "/" + name + number + profile.container;
        // (each later file's buffer as full as the one before left it, so its first picture waits as long as the
        // join gives it)
        if (k > 0) s.vbvInit = std::clamp(joinDelay * double(profile.bitRate) / double(profile.bufferBits), 0.05, 1.0);
        const double done = double(cuts[k] - in), part = double(cuts[k + 1] - cuts[k]);
        ExportProgress prog;
        if (progress) prog = [&](double f, FrameTime) { progress((done + f * part) / total); };
        std::string why;
        if (!exportSequence(p, seq, s, prog, nullptr, &why)) {
            if (error) *error = "Part " + std::to_string(k + 1) + ": " + why;
            return false;
        }
        IngestCheck c = checkIngest(s.path, profile);
        // (the join itself: this file's start against where the one before left the buffer)
        if (k > 0)
            if (const std::string join = ingestJoinProblem(out.checks.back(), c); !join.empty()) c.problems.push_back(join);
        joinDelay = c.joinDelay;
        out.files.push_back(s.path);
        out.starts.push_back(cuts[k]);
        out.checks.push_back(std::move(c));
    }
    if (progress) progress(1);
    return true;
}

}  // namespace montage
