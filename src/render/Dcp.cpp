#include "Dcp.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QTimeZone>
#include <QFileInfo>
#include <QRegularExpression>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <algorithm>
#include <cstring>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
}

#include "ColorSpace.h"
#include "Compositor.h"
#include "DcpMxf.h"
#include "SegmentedExport.h"
#include "DcpSecurity.h"
#include "Iab.h"
#include "Jpeg2000.h"
#include "PackageFiles.h"
#include "core/Captions.h"
#include "core/Surround.h"
#include "core/Zip.h"
#include "media/Loudness.h"
#include "media/SuperScale.h"

namespace montage {

namespace {

constexpr int kSampleRate = 48000;

QString urn(const dcp::Uuid& u) { return QStringLiteral("urn:uuid:") + QString::fromStdString(dcp::uuidString(u)); }

QString isoNow() { return packageTimestamp(); }

QString fileHash(const QString& path, qint64* size = nullptr, const std::function<bool(qint64)>& read = {}) {
    return packageFileHash(path, size, read);
}

// ---- Picture: sequence colour to DCI X'Y'Z' -------------------------------------------------------------------------

// DCI: 48 cd/m^2 white scaled to 52.37 so equal-energy white fits, a 2.6 power, 12 bits. The power as a table: for each
// code the least value (of n, white scaled and clamped to 0..1) that rounds to it, found among the doubles by halving,
// so the table gives exactly the code the power and rounding give (both rise with n); a value's code is looked up from
// the codes at 1/65536 steps of n, then among the few between.
struct DciCodes {
    static uint16_t direct(double n) { return uint16_t(std::lround(4095.0 * std::pow(n, 1.0 / 2.6))); }
    static double fromBits(uint64_t b) {
        double d;
        std::memcpy(&d, &b, 8);
        return d;
    }
    double least[4097];       // least[c]: the smallest n whose code is c or more (least[4096] past 1)
    uint16_t step[65538];     // the code of n = i / 65536
    DciCodes() {
        least[0] = 0;
        for (int c = 1; c <= 4095; ++c) {
            uint64_t lo = 0, hi = 0x3ff0000000000000ull;  // (1.0: positive doubles order as their bits)
            while (lo < hi) {
                const uint64_t mid = lo + (hi - lo) / 2;
                if (direct(fromBits(mid)) >= c) hi = mid;
                else lo = mid + 1;
            }
            least[c] = fromBits(lo);
        }
        least[4096] = 2;
        for (int i = 0; i <= 65537; ++i) step[i] = i > 65536 ? 4095 : direct(i / 65536.0);
    }
    uint16_t operator()(double n) const {
        const size_t i = size_t(n * 65536.0);  // (n in 0..1: exact)
        int lo = step[i], hi = step[i + 1];
        while (lo < hi) {  // (the largest c with least[c] <= n)
            const int mid = (lo + hi + 1) / 2;
            if (least[mid] <= n) lo = mid;
            else hi = mid - 1;
        }
        return uint16_t(lo);
    }
};

const DciCodes& dciCodes() {
    static const DciCodes t;
    return t;
}

struct XyzConverter {
    std::vector<float> toLinear;  // code value (65536 steps over 0..1) to display light
    double m[9];                  // linear RGB to CIE XYZ (D65 white kept)
    const DciCodes& codes = dciCodes();
    explicit XyzConverter(const ColorSpace& cs) {
        toLinear.resize(65536);
        for (int i = 0; i < 65536; ++i) toLinear[size_t(i)] = float(std::clamp(montage::toLinear(cs.transfer, i / 65535.0), 0.0, 1.0));
        primariesToXyz(cs.primaries, m);
    }
    static double scaled(double v) { return std::clamp(v * (48.0 / 52.37), 0.0, 1.0); }
    // Rows y0..y1 (`direct`: each code from the power itself, as Montage first made them).
    void rows(const Image& img, uint16_t* outRows, int y0, int y1, bool direct) const {
        for (int y = y0; y < y1; ++y) {
            const float* s = img.row(y);
            uint16_t* d = outRows + size_t(y) * size_t(img.width) * 3;
            for (int x = 0; x < img.width; ++x, s += 4, d += 3) {
                auto lin = [&](float v) { return double(toLinear[size_t(std::clamp(int(std::lround(double(v) * 65535.0)), 0, 65535))]); };
                const double r = lin(s[0]), g = lin(s[1]), b = lin(s[2]);
                const double X = scaled(m[0] * r + m[1] * g + m[2] * b), Y = scaled(m[3] * r + m[4] * g + m[5] * b),
                             Z = scaled(m[6] * r + m[7] * g + m[8] * b);
                if (direct) d[0] = DciCodes::direct(X), d[1] = DciCodes::direct(Y), d[2] = DciCodes::direct(Z);
                else d[0] = codes(X), d[1] = codes(Y), d[2] = codes(Z);
            }
        }
    }
    // Rows across the cores (`threads` 0: the shared pool; 1: this thread; more: that many threads of its own).
    void convert(const Image& img, std::vector<uint16_t>& out, int threads = 0, bool direct = false) const {
        out.resize(size_t(img.width) * size_t(img.height) * 3);
        if (threads == 1) return rows(img, out.data(), 0, img.height, direct);
        if (threads <= 0) return parallelRows(img.height, [&](int y0, int y1) { rows(img, out.data(), y0, y1, direct); });
        std::vector<std::thread> pool;
        for (int t = 0; t < threads; ++t)
            pool.emplace_back([&, t] { rows(img, out.data(), int(int64_t(img.height) * t / threads), int(int64_t(img.height) * (t + 1) / threads), direct); });
        for (std::thread& t : pool) t.join();
    }
};

// ---- JPEG 2000 ----------------------------------------------------------------------------------------------------

struct J2kEncoder {
    AVCodecContext* ctx = nullptr;
    AVFrame* frame = nullptr;
    AVPacket* pkt = nullptr;
    bool openjpeg = false;
    // OpenJPEG itself when Montage is built with it (render/Jpeg2000.h), else FFmpeg's libopenjpeg wrapper or, failing
    // that, FFmpeg's own encoder (not in the DCI profile).
    bool direct = false;
    int w_ = 0, h_ = 0, fps_ = 24;
    bool stereo_ = false;  // two codestreams to a frame, sharing its 250 Mbit/s
    bool fourK() const { return w_ > 2048; }  // the 4K containers are wider than any 2K one
    ~J2kEncoder() {
        av_packet_free(&pkt);
        av_frame_free(&frame);
        avcodec_free_context(&ctx);
    }
    // The bytes a codestream may take: a frame's share of 250 Mbit/s (the 48 fps share above 24), half of it for each eye.
    size_t budget() const { return size_t((fps_ <= 24 ? 1302083 : 651041) / (stereo_ ? 2 : 1)); }
    bool open(int w, int h, int fps, bool stereo, std::string* error) {
        w_ = w, h_ = h, fps_ = fps, stereo_ = stereo;
        if (openJpegAvailable()) {
            direct = openjpeg = true;
            return true;
        }
        // (FFmpeg's encoder holds a 4K codestream only to the whole frame's share: both eyes would be twice the limit)
        if (stereo && fourK()) {
            if (error) *error = "4K stereoscopic pictures need OpenJPEG: FFmpeg's JPEG 2000 encoder cannot hold each eye to half the DCI rate";
            return false;
        }
        const AVCodec* codec = avcodec_find_encoder_by_name("libopenjpeg");
        openjpeg = codec != nullptr;
        if (!codec) codec = avcodec_find_encoder(AV_CODEC_ID_JPEG2000);
        if (!codec) {
            if (error) *error = "This FFmpeg has no JPEG 2000 encoder";
            return false;
        }
        ctx = avcodec_alloc_context3(codec);
        ctx->width = w;
        ctx->height = h;
        ctx->time_base = AVRational{1, fps};
        ctx->framerate = AVRational{fps, 1};
        ctx->thread_count = 1;  // frames are encoded side by side instead
        // X'Y'Z' as it is, when the encoder takes it; else as RGB (the numbers are the same).
        ctx->pix_fmt = AV_PIX_FMT_RGB48LE;
        const AVPixelFormat* formats = nullptr;
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(61, 13, 100)
        const void* cfg = nullptr;
        if (avcodec_get_supported_config(ctx, codec, AV_CODEC_CONFIG_PIX_FORMAT, 0, &cfg, nullptr) >= 0)
            formats = static_cast<const AVPixelFormat*>(cfg);
#else
        formats = codec->pix_fmts;
#endif
        if (formats)
            for (const AVPixelFormat* f = formats; *f != AV_PIX_FMT_NONE; ++f)
                if (*f == AV_PIX_FMT_XYZ12LE) ctx->pix_fmt = AV_PIX_FMT_XYZ12LE;
        av_opt_set(ctx->priv_data, "format", "j2k", 0);  // a bare codestream, not a JP2 file
        if (openjpeg) {
            // The DCI 2K or 4K profile; the cinema mode keeps each frame within the 250 Mbit/s limit (the 48 fps
            // one, half the size, for every rate above 24; 4K has only the one).
            if (fourK()) {
                if (av_opt_set(ctx->priv_data, "profile", "cinema4k", 0) < 0) ctx->profile = 4;  // FF_PROFILE_JPEG2000_DCINEMA_4K
                av_opt_set(ctx->priv_data, "cinema_mode", "4k_24", 0);
            } else {
                if (av_opt_set(ctx->priv_data, "profile", "cinema2k", 0) < 0) ctx->profile = 3;  // FF_PROFILE_JPEG2000_DCINEMA_2K
                av_opt_set(ctx->priv_data, "cinema_mode", fps <= 24 && !stereo ? "2k_24" : "2k_48", 0);
            }
            av_opt_set(ctx->priv_data, "prog_order", "cprl", 0);
        }
        if (avcodec_open2(ctx, codec, nullptr) < 0) {
            if (error) *error = "Cannot start the JPEG 2000 encoder";
            return false;
        }
        frame = av_frame_alloc();
        pkt = av_packet_alloc();
        frame->format = ctx->pix_fmt;
        frame->width = w;
        frame->height = h;
        if (av_frame_get_buffer(frame, 0) < 0) {
            if (error) *error = "Out of memory";
            return false;
        }
        return true;
    }
    bool encode(const std::vector<uint16_t>& xyz, int64_t index, std::vector<uint8_t>& out, std::string* error) {
        // The DCI 2K or 4K profile, each frame within 250 Mbit/s (the 48 fps limits for every rate above 24), a 3D
        // frame's two eyes within it together.
        if (direct) {
            if (!encodeJpeg2000(xyz.data(), w_, h_, 12, fourK() ? 0x0004 : 0x0003, budget(), out, error)) return false;
            // (4K 3D, outside DCI: each eye checked against its half of the DCI rate, not taken on trust)
            if (stereo_ && fourK() && out.size() > budget()) {
                if (error) *error = "An eye of frame " + std::to_string(index / 2) + " is " + std::to_string(out.size()) + " bytes, over its " +
                                    std::to_string(budget()) + " (half the DCI 250 Mbit/s)";
                return false;
            }
            return true;
        }
        if (av_frame_make_writable(frame) < 0) return false;
        for (int y = 0; y < ctx->height; ++y) {
            auto* d = reinterpret_cast<uint8_t*>(frame->data[0] + ptrdiff_t(y) * frame->linesize[0]);
            const uint16_t* s = xyz.data() + size_t(y) * size_t(ctx->width) * 3;
            for (int i = 0; i < ctx->width * 3; ++i) {
                const uint16_t v = uint16_t(s[i] << 4);  // 12 bits in the top of 16
                d[2 * i] = uint8_t(v);
                d[2 * i + 1] = uint8_t(v >> 8);
            }
        }
        frame->pts = index;
        out.clear();
        if (avcodec_send_frame(ctx, frame) < 0) {
            if (error) *error = "The JPEG 2000 encoder refused a frame";
            return false;
        }
        while (avcodec_receive_packet(ctx, pkt) == 0) {
            out.insert(out.end(), pkt->data, pkt->data + pkt->size);
            av_packet_unref(pkt);
        }
        if (out.empty()) {
            if (error) *error = "The JPEG 2000 encoder gave nothing back";
            return false;
        }
        return true;
    }
};

// Frames waiting to be encoded and codestreams waiting to be written, in order.
class EncoderPool {
public:
    EncoderPool(int w, int h, int fps, bool stereo, int threads) {
        for (int i = 0; i < threads; ++i)
            workers_.emplace_back([this, w, h, fps, stereo] {
                J2kEncoder enc;
                std::string err;
                const bool ok = enc.open(w, h, fps, stereo, &err);
                {
                    std::lock_guard<std::mutex> lock(m_);
                    if (!ok && error_.empty()) error_ = err;
                    if (ok && !enc.openjpeg) openjpeg_ = false;
                }
                for (;;) {
                    std::pair<int64_t, std::vector<uint16_t>> job;
                    {
                        std::unique_lock<std::mutex> lock(m_);
                        work_.wait(lock, [&] { return stop_ || !todo_.empty(); });
                        if (todo_.empty()) return;
                        job = std::move(todo_.front());
                        todo_.pop_front();
                        ++busy_;
                    }
                    std::vector<uint8_t> cs;
                    if (!ok || !enc.encode(job.second, job.first, cs, &err)) {
                        std::lock_guard<std::mutex> lock(m_);
                        if (error_.empty()) error_ = err.empty() ? "JPEG 2000 encoding failed" : err;
                        stop_ = true;
                        work_.notify_all();
                        done_.notify_all();
                        return;
                    }
                    std::lock_guard<std::mutex> lock(m_);
                    --busy_;
                    done_map_[job.first] = std::move(cs);
                    done_.notify_all();
                }
            });
    }
    ~EncoderPool() { finish(); }
    void finish() {
        {
            std::lock_guard<std::mutex> lock(m_);
            stop_ = true;
        }
        work_.notify_all();
        for (std::thread& t : workers_)
            if (t.joinable()) t.join();
    }
    // Frames are taken in the order they are pushed, so the earliest not yet taken back is always being worked on or
    // next in line: waiting for it always ends. The caller keeps the frames in hand (pending()) bounded by taking
    // that one before pushing more.
    void push(int64_t index, std::vector<uint16_t>&& xyz) {
        std::lock_guard<std::mutex> lock(m_);
        todo_.emplace_back(index, std::move(xyz));
        work_.notify_one();
    }
    size_t pending() {
        std::lock_guard<std::mutex> lock(m_);
        return todo_.size() + size_t(busy_) + done_map_.size();
    }
    // The codestream for `index` when it is ready (false after a failure).
    bool take(int64_t index, std::vector<uint8_t>& out, bool wait) {
        std::unique_lock<std::mutex> lock(m_);
        if (wait) done_.wait(lock, [&] { return !error_.empty() || done_map_.count(index); });
        auto it = done_map_.find(index);
        if (it == done_map_.end()) return false;
        out = std::move(it->second);
        done_map_.erase(it);
        done_.notify_all();
        return true;
    }
    bool ready(int64_t index) {
        std::lock_guard<std::mutex> lock(m_);
        return done_map_.count(index) > 0;
    }
    std::string error() {
        std::lock_guard<std::mutex> lock(m_);
        return error_;
    }
    bool openjpeg() {
        std::lock_guard<std::mutex> lock(m_);
        return openjpeg_;
    }

private:
    std::mutex m_;
    std::condition_variable work_, done_;
    std::deque<std::pair<int64_t, std::vector<uint16_t>>> todo_;
    std::map<int64_t, std::vector<uint8_t>> done_map_;
    std::vector<std::thread> workers_;
    std::string error_;
    int busy_ = 0;
    bool stop_ = false;
    bool openjpeg_ = true;
};

// ---- Packing ------------------------------------------------------------------------------------------------------

struct Asset {
    dcp::Uuid id;
    QString file;  // in the DCP folder
    QString type;  // "application/mxf", "text/xml"
    QString annotation;
};

void writeText(QXmlStreamWriter& x, const QString& name, const QString& value) { x.writeTextElement(name, value); }

QString titleForName(const std::string& title) {
    // CamelCase, letters and digits only, at most 14 characters.
    QString out;
    bool upper = true;
    for (QChar c : QString::fromStdString(title)) {
        if (c.isLetterOrNumber() && c.unicode() < 128) {
            out += upper ? c.toUpper() : c;
            upper = false;
        } else {
            upper = true;
        }
    }
    if (out.isEmpty()) out = QStringLiteral("Untitled");
    return out.left(14);
}

}  // namespace

bool dcpContainer(const std::string& container, int& width, int& height, bool fourK) {
    if (container == "flat") width = 1998, height = 1080;
    else if (container == "scope") width = 2048, height = 858;
    else if (container == "full") width = 2048, height = 1080;
    else return false;
    if (fourK) width *= 2, height *= 2;
    return true;
}

int64_t dcpPackageFrames(const Sequence& s, const DcpSettings& settings) {
    const int step = dcpFrameStep(s, dcpFrameRate(s, settings.fps));
    FrameTime first = 0, end = s.duration();
    if (settings.inOut && s.inPoint >= 0 && s.outPoint >= s.inPoint) first = s.inPoint, end = s.outPoint + 1;
    return end > first ? (end - first) / step : 0;
}

void dcpXyzCodes(const Image& img, const ColorSpace& space, std::vector<uint16_t>& out, int threads, bool direct) {
    XyzConverter(space).convert(img, out, threads, direct);
}

double dcpLeqmLimit(const std::string& kind) { return kind == "trailer" || kind == "teaser" ? 85.0 : kind == "advertisement" ? 82.0 : 0.0; }

std::string defaultDcpContainer(const Sequence& s) { return s.height > 0 && double(s.width) / s.height >= 2.0 ? "scope" : "flat"; }

int dcpFrameRate(const Sequence& s, int requested) {
    static const int rates[] = {24, 25, 30, 48};
    for (int r : rates)
        if (r == requested) return r;
    // 50, 59.94 and 60 play at half the rate, every other frame (so at their own speed), as 2K cinema runs at 24 to 48.
    double fps = s.fpsValue();
    if (fps > 49 && std::fabs(fps - 48) > 1) fps /= 2;
    int best = 24;
    for (int r : rates)
        if (std::fabs(r - fps) < std::fabs(best - fps)) best = r;
    return best;
}

int dcpFrameStep(const Sequence& s, int rate) { return rate > 0 ? std::max(1, int(std::lround(s.fpsValue() / rate))) : 1; }

std::string dcpName(const DcpSettings& settings, int channels, const std::string& date) {
    static const std::map<std::string, QString> kinds = {{"feature", "FTR"}, {"short", "SHR"},     {"trailer", "TLR"},      {"teaser", "TSR"},
                                                         {"advertisement", "ADV"}, {"test", "TST"}, {"transitional", "XSN"}, {"rating", "RTG"},
                                                         {"psa", "PSA"},   {"policy", "POL"}};
    const auto kind = kinds.find(settings.kind);
    const QString aspect = settings.container == "scope" ? "S" : settings.container == "full" ? "C" : "F";
    // (letters and digits only: every part goes into the folder's name)
    auto code = [](const std::string& c) {
        QString out;
        for (QChar ch : QString::fromStdString(c).toUpper())
            if (ch.isLetterOrNumber() && ch.unicode() < 128) out += ch;
        return out;
    };
    QString language = code(QString::fromStdString(settings.language).section('-', 0, 0).toStdString());
    if (language.isEmpty()) language = "XX";
    QString territory = code(settings.territory);
    if (territory.isEmpty()) territory = "XX";
    // Subtitles after the audio's language (in lower case when burned in), "-CCAP" for closed captions; "-3D" after
    // the content kind.
    QString subtitle = QStringLiteral("XX");
    if (settings.subtitles && !settings.closedCaptions) {
        subtitle = code(QString::fromStdString(settings.subtitleLanguage).section('-', 0, 0).toStdString());
        if (subtitle.isEmpty()) subtitle = QStringLiteral("XX");
        if (settings.burnIn) subtitle = subtitle.toLower();
    }
    if (settings.subtitles && settings.closedCaptions) subtitle += QStringLiteral("-CCAP");
    QString content = kind != kinds.end() ? kind->second : QStringLiteral("FTR");
    if (settings.stereo) content += QStringLiteral("-3D");
    QStringList parts = {titleForName(settings.title), content, aspect, language + "-" + subtitle,
                         territory, QString(channels == 8 ? "71" : "51") + (settings.immersive ? "-IAB" : ""),
                         settings.resolution == "4k" ? QStringLiteral("4K") : QStringLiteral("2K")};
    if (!code(settings.studio).isEmpty()) parts << code(settings.studio);
    parts << QString::fromStdString(date);
    if (!code(settings.facility).isEmpty()) parts << code(settings.facility);
    parts << (settings.standard == "interop" ? QStringLiteral("IOP") : QStringLiteral("SMPTE")) << QStringLiteral("OV");
    return parts.join('_').toStdString();
}

std::string dcpFolderName(const Sequence& s, const DcpSettings& requested) {
    DcpSettings settings = requested;
    if (settings.subtitles && settings.subtitleLanguage.empty()) {
        settings.subtitleLanguage = "en";
        for (const CaptionTrack& t : s.captionTracks)
            if (t.id == settings.subtitles && !t.language.empty()) settings.subtitleLanguage = t.language;
    }
    // Immersive mixes fold their heights down; an ambisonic field is heard through two virtual cardioids (stereo).
    const int seqChannels = ambisonicLayout(s.audioLayout) ? 2 : layoutChannels(earLevelLayout(s.audioLayout));
    return dcpName(settings, seqChannels == 8 ? 8 : 6, QDate::currentDate().toString(QStringLiteral("yyyyMMdd")).toStdString());
}

bool exportDcp(const Project& p, const Sequence& s, const DcpSettings& requested, const std::string& parent, DcpResult* result,
               const std::function<bool(double)>& progress, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    DcpSettings settings = requested;
    int cw = 0, ch = 0;
    if (settings.resolution != "2k" && settings.resolution != "4k") return fail("The resolution is 2k or 4k");
    const bool fourK = settings.resolution == "4k";
    if (!dcpContainer(settings.container, cw, ch, fourK)) return fail("The container is flat, scope or full");
    if (s.width <= 0 || s.height <= 0) return fail("The sequence has no picture size");
    const int fps = dcpFrameRate(s, settings.fps);
    if (fourK && fps > 30) return fail("4K DCPs play at 24, 25 or 30 frames a second");
    const bool stereo = settings.stereo;
    if (stereo && !s.stereo3d) return fail("The sequence is not stereoscopic (Sequence Settings: Stereoscopic 3D)");
    if (stereo && fourK && !settings.stereo4kOutsideDci)
        return fail("3D DCPs are 2K: DCI defines stereoscopic pictures at 2K, and cinema servers commonly refuse 4K 3D. To make one "
                    "anyway, ask for 4K stereoscopic, outside DCI");
    // Interop: the older packaging, at the rates its servers play, neither encrypted nor signed here.
    if (settings.standard.empty()) settings.standard = "smpte";
    if (settings.standard != "smpte" && settings.standard != "interop") return fail("The standard is smpte or interop");
    const bool interop = settings.standard == "interop";
    if (interop) {
        if (fps != 24 && fps != 25 && fps != 48) return fail("Interop DCPs play at 24, 25 or 48 frames a second");
        if (stereo && fps == 48) return fail("Interop 3D plays at 24 or 25 frames a second each eye: for 3D at 48, choose SMPTE");
        if (settings.encrypt) return fail("Interop DCPs are not encrypted here (their KDMs are not made): choose SMPTE");
        if (settings.immersive) return fail("Immersive sound goes in a SMPTE DCP");
        settings.sign = false;
    }
    if ((settings.encrypt || settings.sign) && !dcp::securityAvailable()) {
        if (settings.encrypt) return fail("This build cannot encrypt (it has no OpenSSL)");
        settings.sign = false;
    }
    if (settings.encrypt) settings.sign = true;  // an encrypted package is always signed
    const CaptionTrack* subtitles = nullptr;
    if (settings.subtitles) {
        for (const CaptionTrack& t : s.captionTracks)
            if (t.id == settings.subtitles) subtitles = &t;
        if (!subtitles) return fail("The sequence has no such caption track");
        if (settings.subtitleLanguage.empty()) settings.subtitleLanguage = subtitles->language.empty() ? "en" : subtitles->language;
    }
    const bool subtitleTrack = subtitles && !settings.burnIn;
    const int step = dcpFrameStep(s, fps);  // sequence frames to a DCP frame
    FrameTime first = 0, end = s.duration();
    if (settings.inOut && s.inPoint >= 0 && s.outPoint >= s.inPoint) first = s.inPoint, end = s.outPoint + 1;  // both included
    if (end <= first) return fail("The sequence is empty");
    const int64_t frames = (end - first) / step;
    if (frames < fps) return fail("A DCP must last at least a second (cinema servers refuse shorter reels)");
    // Immersive mixes fold their heights down; an ambisonic field is heard through two virtual cardioids (stereo).
    const int seqChannels = ambisonicLayout(s.audioLayout) ? 2 : layoutChannels(earLevelLayout(s.audioLayout));
    const int channels = seqChannels == 8 ? 8 : 6;
    // The captions in DCP frames from the reel's start, cut to it.
    std::vector<Caption> captions;
    if (subtitles)
        for (Caption c : subtitles->captions) {
            const int64_t a = std::max<int64_t>(0, (c.start - first + step - 1) / step), b = std::min<int64_t>(frames, (c.end - first + step - 1) / step);
            if (c.end <= first || b <= a) continue;
            c.start = a, c.end = b;
            captions.push_back(std::move(c));
        }

    // The picture, fitted inside the container on black.
    const double scale = std::min(double(cw) / s.width, double(ch) / s.height);
    const int fw = std::min(cw, int(std::lround(s.width * scale / 2)) * 2), fh = std::min(ch, int(std::lround(s.height * scale / 2)) * 2);
    const int ox = (cw - fw) / 2, oy = (ch - fh) / 2;
    const ColorSpace* space = &sequenceColorSpace(s);
    if (space->hdr()) space = findColorSpace("p3d65");  // tone mapped into the cinema's range, its gamut kept
    const XyzConverter xyz(*space);
    const int threads = settings.threads > 0 ? settings.threads : std::max(1, int(std::thread::hardware_concurrency()));
    // Burned in: the chosen track is the one drawn.
    Sequence burned;
    const Sequence* shown = &s;
    if (subtitles && settings.burnIn) {
        burned = s;
        for (CaptionTrack& t : burned.captionTracks) t.visible = t.id == subtitles->id;
        shown = &burned;
    }
    RenderOptions o;
    o.scale = scale;
    o.highQuality = true;
    o.captions = subtitles && settings.burnIn;
    const int eyes = stereo ? 2 : 1;
    const int64_t jobs = frames * eyes;
    // Job j: frame j / eyes (its right eye when j is odd in 3D), as the encoders take it.
    auto codesFor = [&](int64_t j) {
        RenderOptions view = o;
        if (stereo) view.stereoView = j % 2 ? StereoView::Right : StereoView::Left;
        Image frame = renderProgramFrame(p, *shown, first + (j / eyes) * step, view);
        if (frame.width != fw || frame.height != fh) frame = resizeImage(frame, fw, fh);
        if (space != &sequenceColorSpace(s)) convertColor(frame, sequenceColorSpace(s), *space, s.hdrPeakNits);
        Image boxed(cw, ch);  // black around it
        for (int y = 0; y < fh; ++y) std::copy(frame.row(y), frame.row(y) + size_t(fw) * 4, boxed.row(y + oy) + size_t(ox) * 4);
        std::vector<uint16_t> codes;
        xyz.convert(boxed, codes);
        return codes;
    };
    const bool coded = !settings.codestreams.empty();
    auto inProfile = [&](const std::vector<uint8_t>& cs) {
        dcp::J2kHeader h;
        return dcp::parseJ2kHeader(cs.data(), cs.size(), h) && h.rsiz == (fourK ? 4 : 3);
    };
    auto notInProfile = [&](const std::string& whose) {
        return "A render farm's DCP is coded in the DCI " + std::string(fourK ? "4K" : "2K") + " profile, and " + whose +
               (whose == "this node's" ? " JPEG 2000 encoder (FFmpeg's own, without OpenJPEG) does not code in it"
                                       : " is not in it (coded without OpenJPEG)");
    };
    // (an encrypted farm package's codestream: bound to its job, segment, frame and eye)
    auto sealContext = [&](int64_t k, bool right) {
        return dcp::codestreamSealContext(settings.codestreamJob, dcp::codestreamSegment(frames, settings.codestreamSegments, k),
                                          std::max(1, settings.codestreamSegments), k, right);
    };
    // A render farm's segment: DCP frames [codeFrom, codeTo) coded alone into the folder of codestreams, and nothing
    // else.
    if (settings.codeTo > settings.codeFrom) {
        if (!coded) return fail("A segment's codestreams need a folder");
        const int64_t from = std::max<int64_t>(0, settings.codeFrom), to = std::min<int64_t>(frames, settings.codeTo);
        if (to <= from) return fail("The segment holds none of the package's frames");
        if (!QDir().mkpath(QString::fromStdString(settings.codestreams))) return fail("Cannot write in " + settings.codestreams);
        // (an encrypted package's codestreams sealed before they are written: never in the clear in the farm's folder)
        dcp::Sealer sealer;
        if (settings.encrypt) {
            std::string why;
            if (settings.codestreamCertificate.empty()) return fail("An encrypted DCP's segment needs the certificate its codestreams are sealed for");
            if (settings.codestreamJob.empty() || settings.codestreamSegments < 1)
                return fail("An encrypted DCP's segment needs the farm job and segments its codestreams are sealed for");
            if (!dcp::makeSealer(settings.codestreamCertificate, sealer, &why)) return fail(why);
        }
        EncoderPool pool(cw, ch, fps, stereo, threads);
        int64_t taken = from * eyes;
        std::string err;
        std::vector<uint8_t> cs, sealed;
        auto writeReady = [&](bool wait) {
            while (taken < to * eyes && (wait || pool.ready(taken)) && pool.take(taken, cs, true)) {
                // (every codestream in the DCI profile: one node's, coded with FFmpeg's own encoder, would mix pictures
                // cinema servers refuse into the package)
                if (!inProfile(cs)) {
                    err = notInProfile(pool.openjpeg() ? "the codestream of frame " + std::to_string(taken / eyes) : std::string("this node's"));
                    return false;
                }
                if (settings.encrypt && !dcp::seal(sealer, cs.data(), cs.size(), sealed, sealContext(taken / eyes, taken % eyes == 1))) {
                    err = "Cannot seal a codestream";
                    return false;
                }
                const std::vector<uint8_t>& out = settings.encrypt ? sealed : cs;
                QSaveFile f(QString::fromStdString(codestreamFile(settings.codestreams, taken / eyes, taken % eyes == 1)));
                if (!f.open(QIODevice::WriteOnly) || f.write(reinterpret_cast<const char*>(out.data()), qint64(out.size())) != qint64(out.size()) ||
                    !f.commit()) {
                    err = "Cannot write the codestreams in " + settings.codestreams;
                    return false;
                }
                ++taken;
                wait = false;
            }
            return pool.error().empty();
        };
        const size_t inHand = size_t(threads) * 2;
        auto done = [&] { return double(taken - from * eyes) / double((to - from) * eyes); };
        for (int64_t j = from * eyes; j < to * eyes; ++j) {
            std::vector<uint16_t> codes = codesFor(j);
            while (pool.pending() >= inHand && taken < j)
                if (!writeReady(true)) return fail(err.empty() ? pool.error() : err);
            pool.push(j, std::move(codes));
            if (!writeReady(false)) return fail(err.empty() ? pool.error() : err);
            if (progress && !progress(done())) return fail("Stopped");
        }
        while (taken < to * eyes) {
            if (!writeReady(true)) return fail(err.empty() ? pool.error() : err);
            if (progress && !progress(done())) return fail("Stopped");
        }
        pool.finish();
        if (result) {
            *result = DcpResult{};
            result->frames = frames;
            result->fps = fps;
            result->width = cw, result->height = ch;
            result->stereo = stereo;
            result->cinemaProfile = !(stereo && fourK);  // (4K 3D: outside DCI)
        }
        return true;
    }

    // The folder.
    const std::string name = dcpFolderName(s, settings);
    const QString folder = QDir(QString::fromStdString(parent)).filePath(QString::fromStdString(name));
    if (QFileInfo::exists(folder)) return fail("There is already a folder called " + name + " there");
    if (!QDir().mkpath(folder)) return fail("Cannot make the folder " + folder.toStdString());
    bool finished = false;
    struct Cleanup {
        const QString& folder;
        bool& finished;
        ~Cleanup() {
            if (!finished) QDir(folder).removeRecursively();
        }
    } cleanup{folder, finished};

    // The signer, and a content key for each track file.
    dcp::CertificateChain chain;
    if (settings.sign) {
        std::string err;
        if (!dcp::signerCertificateChain(chain, &err, settings.certificates)) return fail("Cannot sign the package: " + err);
    }
    // (a farm's sealed codestreams: opened only with the key of the leaf they were sealed for, checked before any work)
    if (settings.encrypt && coded) {
        dcp::CertificateInfo mine, sealedFor;
        if (settings.codestreamJob.empty() || settings.codestreamSegments < 1)
            return fail("An encrypted DCP's codestreams need the farm job and segments they were sealed for");
        if (!dcp::readCertificate(settings.codestreamCertificate, sealedFor) || chain.empty() || !dcp::readCertificate(chain.certificates.back(), mine) ||
            mine.thumbprint != sealedFor.thumbprint)
            return fail("The codestreams were sealed for another certificate than this node's signing chain (in " +
                        (settings.certificates.empty() ? dcp::signerFolder() : settings.certificates) + ")");
    }
    dcp::ContentKey pictureKey, soundKey, subtitleKey, iabKey;
    if (settings.encrypt) {
        bool a = false, b = false, c = false, d = true;
        pictureKey = dcp::newContentKey("MDIK", &a), soundKey = dcp::newContentKey("MDAK", &b), subtitleKey = dcp::newContentKey("MDSK", &c);
        if (settings.immersive) iabKey = dcp::newContentKey("MDEK", &d);  // the key type immersive tracks have
        if (!a || !b || !c || !d) return fail("Cannot make the content keys (the system's random source failed)");
    }
    auto encryption = [](const dcp::ContentKey& k) {
        dcp::TrackEncryption e;
        e.key = k.key;
        e.keyId = k.id;
        return e;
    };

    const dcp::Uuid pictureId = dcp::newUuid(), soundId = dcp::newUuid(), subtitleId = dcp::newUuid(), iabId = dcp::newUuid();
    const QString pictureFile = QStringLiteral("j2c_%1.mxf").arg(QString::fromStdString(dcp::uuidString(pictureId)));
    const QString soundFile = QStringLiteral("pcm_%1.mxf").arg(QString::fromStdString(dcp::uuidString(soundId)));
    const QString iabFile = QStringLiteral("iab_%1.mxf").arg(QString::fromStdString(dcp::uuidString(iabId)));
    // (Interop: the subtitle XML and its font in a folder of their own, named by the subtitle asset)
    const QString subtitleName = QString::fromStdString(dcp::uuidString(subtitleId));
    const dcp::Uuid fontAssetId = dcp::newUuid();
    const QString subtitleFile = interop ? QStringLiteral("%1/sub_%1.xml").arg(subtitleName) : QStringLiteral("sub_%1.mxf").arg(subtitleName);
    const QString fontFile = QStringLiteral("%1/font_%2.ttf").arg(subtitleName, QString::fromStdString(dcp::uuidString(fontAssetId)));

    // Sound first (quick): the mix at 48 kHz, a picture frame's worth at a time. A 23.976 sequence plays at 24, so its
    // sound is mixed at the rate that makes each sequence frame 2000 samples, and plays 0.1 % faster (a 59.94 one, at
    // 30 from every other frame, 1600 samples to two frames).
    const int perFrame = kSampleRate / fps;
    const int mixRate = int(std::lround(perFrame * s.fpsValue() / step));
    const int64_t firstSample = int64_t(std::llround(double(first) * perFrame / step));
    const double soundShare = settings.immersive ? 0.02 : 0.05;  // of the progress
    {
        dcp::SoundMxfWriter sound;
        if (settings.encrypt) sound.encryptWith(encryption(soundKey));
        if (interop) sound.useInteropLabels();
        std::string err;
        const std::string soundPath = QDir(folder).filePath(soundFile).toStdString();
        if (!(settings.immersive ? sound.openWithSync(soundPath, soundId, fps, channels, settings.language, &err)
                                 : sound.open(soundPath, soundId, fps, channels, settings.language, &err)))
            return fail(err);
        Sequence mixSeq = s;
        mixSeq.audioLayout = earLevelLayout(s.audioLayout);
        mixSeq.sampleRate = mixRate;
        AudioMixer mixer;
        std::vector<float> mix(size_t(perFrame) * size_t(std::max(2, seqChannels))), out(size_t(perFrame) * size_t(channels));
        std::vector<float> wide(settings.immersive ? size_t(perFrame) * 16 : 0);
        // (its Leq(M), as the cinema hears it: the screen channels and LFE at 0 dB, the surrounds 3 dB down)
        std::vector<double> gains(size_t(channels), 1.0);
        for (int c = 4; c < channels; ++c) gains[size_t(c)] = std::pow(10.0, -3.0 / 20);
        LeqMMeter leqm(kSampleRate, channels, gains.data());
        // Where each of the sequence's channels goes: stereo to L and R; 5.1 as it is; 7.1 (L R C LFE Lb Rb Ls Rs, as
        // FFmpeg orders it) to 7.1 DS (L R C LFE Lss Rss Lrs Rrs).
        std::vector<int> route;
        if (seqChannels == 8) route = {0, 1, 2, 3, 6, 7, 4, 5};
        else if (seqChannels == 6) route = {0, 1, 2, 3, 4, 5};
        else route = {0, 1};
        for (int64_t k = 0; k < frames; ++k) {
            const int64_t start = firstSample + k * perFrame;
            if (seqChannels > 2) mixer.mixLayout(p, mixSeq, start, perFrame, mix.data());
            else mixer.mix(p, mixSeq, start, perFrame, mix.data());
            std::fill(out.begin(), out.end(), 0.0f);
            const int in = std::max(2, seqChannels);
            for (int i = 0; i < perFrame; ++i)
                for (size_t c = 0; c < route.size(); ++c) out[size_t(i) * size_t(channels) + size_t(route[c])] = mix[size_t(i) * size_t(in) + c];
            if (settings.immersive) {
                std::fill(wide.begin(), wide.end(), 0.0f);
                for (int i = 0; i < perFrame; ++i)
                    for (int c = 0; c < channels; ++c)
                        wide[size_t(i) * 16 + size_t(dcp::SoundMxfWriter::syncChannel(channels, c))] = out[size_t(i) * size_t(channels) + size_t(c)];
            }
            if (!sound.write(settings.immersive ? wide.data() : out.data(), &err)) return fail(err);
            leqm.add(out.data(), perFrame);
            if (progress && k % 48 == 0 && !progress(soundShare * double(k) / double(frames))) return fail("Stopped");
        }
        if (!sound.close(&err)) return fail(err);
        if (result) {
            result->leqm = leqm.leqm();
            result->leqmLimit = dcpLeqmLimit(settings.kind);
        }
    }

    // The immersive track: the same mix as beds and objects, an IAB frame (DLC coded) to each picture frame.
    int iabBed = 0, iabObjects = 0;
    if (settings.immersive) {
        iab::ProgramSettings ps;
        ps.rateNum = uint32_t(fps);
        ps.rateDen = 1;
        ps.mixRate = mixRate;
        ps.firstSample = firstSample;
        ps.frames = frames;
        ps.dlc = true;
        ps.cinema = true;
        iab::Program program;
        std::string err;
        if (!program.open(p, s, ps, &err)) return fail(err);
        iabBed = program.bedChannels();
        iabObjects = program.objects();
        dcp::IabMxfWriter writer;
        if (settings.encrypt) writer.encryptWith(encryption(iabKey));
        if (!writer.open(QDir(folder).filePath(iabFile).toStdString(), iabId, fps, iabBed, iabObjects, &err)) return fail(err);
        std::vector<uint8_t> frame;
        for (int64_t k = 0; k < frames; ++k) {
            if (!program.next(frame, &err) || !writer.write(frame.data(), frame.size(), &err)) return fail(err.empty() ? "Cannot write the immersive sound" : err);
            if (progress && k % 24 == 0 && !progress(0.02 + 0.03 * double(k) / double(frames))) return fail("Stopped");
        }
        if (!writer.close(&err)) return fail(err);
    }

    // The subtitles: ST 428-7 XML with the font it loads, in a timed text track file.
    const QString issued = isoNow();
    if (subtitleTrack && interop) {
        // Interop: DCSubtitle XML, the font beside it.
        QFile fontIn(QStringLiteral(":/montage/fonts/LiberationSans-Regular.ttf"));
        if (!fontIn.open(QIODevice::ReadOnly)) return fail("The subtitle font is missing from this build");
        const QByteArray font = fontIn.readAll();
        if (!QDir(folder).mkpath(subtitleName)) return fail("Cannot write the subtitles");
        DcstInfo info;
        info.id = dcp::uuidString(subtitleId);
        info.title = name;
        info.language = settings.subtitleLanguage;
        info.editRate = fps;
        const std::string xml = captionsToInteropSubtitle(captions, subtitles->style, info, QFileInfo(fontFile).fileName().toStdString());
        if (!dcp::writeWholeFile(QDir(folder).filePath(subtitleFile).toStdString(), xml) ||
            !dcp::writeWholeFile(QDir(folder).filePath(fontFile).toStdString(), font.toStdString()))
            return fail("Cannot write the subtitles");
    } else if (subtitleTrack) {
        QFile fontFile(QStringLiteral(":/montage/fonts/LiberationSans-Regular.ttf"));
        if (!fontFile.open(QIODevice::ReadOnly)) return fail("The subtitle font is missing from this build");
        const QByteArray font = fontFile.readAll();
        dcp::TimedTextResource resource;
        resource.id = dcp::newUuid();
        resource.mime = "application/x-font-opentype";
        resource.data.assign(font.begin(), font.end());
        const dcp::Uuid xmlId = dcp::newUuid();  // the document's own id, not the track file's (Bv2.1)
        DcstInfo info;
        info.id = dcp::uuidString(xmlId);
        info.title = name;
        info.issueDate = issued.toStdString();
        info.language = settings.subtitleLanguage;
        info.editRate = fps;
        info.fontUuid = dcp::uuidString(resource.id);
        const std::string xml = captionsToDcst(captions, subtitles->style, info);
        dcp::TimedTextMxfWriter track;
        if (settings.encrypt) track.encryptWith(encryption(subtitleKey));
        std::string err;
        if (!track.open(QDir(folder).filePath(subtitleFile).toStdString(), subtitleId, fps, &err) ||
            !track.write(xml, xmlId, frames, settings.subtitleLanguage, {resource}, &err) || !track.close(&err))
            return fail(err);
    }

    // The picture, several frames encoding at once (a 3D frame's two eyes one after the other), or read from the
    // codestreams a render farm's segments made.
    bool cinema = true;
    {
        dcp::PictureMxfWriter picture;
        if (settings.encrypt) picture.encryptWith(encryption(pictureKey));
        if (interop) picture.useInteropLabels();
        std::string err;
        if (!picture.open(QDir(folder).filePath(pictureFile).toStdString(), pictureId, fps, stereo, &err)) return fail(err);
        EncoderPool pool(cw, ch, fps, stereo, coded ? 0 : threads);
        int64_t written = 0;
        std::vector<uint8_t> cs, right, sealed;
        // (an encrypted package's codestreams come sealed for the signer's leaf, opened here with its key)
        dcp::Unsealer unsealer{chain.privateKey, {}};
        std::string unsealError;
        auto readCoded = [&](int64_t k, bool eye, std::vector<uint8_t>& out) {
            QFile f(QString::fromStdString(codestreamFile(settings.codestreams, k, eye)));
            if (!f.open(QIODevice::ReadOnly)) return false;
            const QByteArray b = f.readAll();
            if (!settings.encrypt) {
                out.assign(b.begin(), b.end());
                return !out.empty();
            }
            sealed.assign(b.begin(), b.end());
            if (!dcp::isSealed(sealed.data(), sealed.size())) {
                unsealError = "The codestream of frame " + std::to_string(k) + " in " + settings.codestreams + " was not sealed";
                return false;
            }
            if (!dcp::unseal(unsealer, sealed, out, &unsealError, sealContext(k, eye)) || out.empty()) {
                unsealError = "The codestream of frame " + std::to_string(k) + (eye ? " (right eye)" : "") + " in " + settings.codestreams + ": " + unsealError;
                return false;
            }
            return true;
        };
        auto writeReady = [&](bool wait) {
            while (written < frames) {
                const int64_t job = written * eyes;
                if (coded) {
                    if (!readCoded(written, false, cs) || (stereo && !readCoded(written, true, right))) {
                        err = !unsealError.empty() ? unsealError
                                                   : "The codestream of frame " + std::to_string(written) + " is missing from " + settings.codestreams;
                        return false;
                    }
                    if (progress && written % 16 == 0 && !progress(0.05 + 0.9 * double(written) / double(frames))) {
                        err = "Stopped";
                        return false;
                    }
                } else {
                    if (!wait && !(pool.ready(job) && (!stereo || pool.ready(job + 1)))) break;
                    if (!pool.take(job, cs, true) || (stereo && !pool.take(job + 1, right, true))) break;
                }
                // (Every codestream's profile: a farm's segments, each coded on its own node, are refused when one is
                // not in the DCI profile.)
                const bool profiled = inProfile(cs) && (!stereo || inProfile(right));
                if (coded && !profiled) {
                    err = notInProfile("the codestream of frame " + std::to_string(written) + " in " + settings.codestreams);
                    return false;
                }
                cinema = cinema && profiled && pool.openjpeg();
                if (stereo ? !picture.writeStereo(cs.data(), cs.size(), right.data(), right.size(), &err) : !picture.write(cs.data(), cs.size(), &err))
                    return false;
                ++written;
                wait = false;
            }
            return pool.error().empty();
        };
        const size_t inHand = size_t(threads) * 2;
        if (coded && !writeReady(false)) return fail(err);
        for (int64_t j = coded ? jobs : 0; j < jobs; ++j) {
            std::vector<uint16_t> codes = codesFor(j);
            // Room for it: the earliest frame written first when enough are in hand.
            while (pool.pending() >= inHand && written * eyes + eyes <= j)
                if (!writeReady(true)) return fail(err.empty() ? pool.error() : err);
            pool.push(j, std::move(codes));
            if (!writeReady(false)) return fail(err.empty() ? pool.error() : err);
            if (progress && !progress(0.05 + 0.9 * double(written) / double(frames))) return fail("Stopped");
        }
        while (written < frames) {
            if (!writeReady(true)) return fail(err.empty() ? pool.error() : err);
            if (progress && !progress(0.05 + 0.9 * double(written) / double(frames))) return fail("Stopped");
        }
        pool.finish();
        if (!picture.close(&err)) return fail(err);
    }

    // The composition, packing list, asset map and volume index.
    const QString title = QString::fromStdString(settings.title.empty() ? "Untitled" : settings.title);
    const QString issuer = QString::fromStdString(settings.issuer.empty() ? "Montage" : settings.issuer);
    const QString rate = QStringLiteral("%1 1").arg(fps);
    const dcp::Uuid cplId = dcp::newUuid(), pklId = dcp::newUuid(), amId = dcp::newUuid();
    const QString cplFile = QStringLiteral("CPL_%1.xml").arg(QString::fromStdString(dcp::uuidString(cplId)));
    const QString pklFile = QStringLiteral("PKL_%1.xml").arg(QString::fromStdString(dcp::uuidString(pklId)));
    struct Track {
        dcp::Uuid id;
        QString file, hash;
        qint64 size = 0;
    };
    std::vector<Track> tracks = {{pictureId, pictureFile}, {soundId, soundFile}};
    if (subtitleTrack) tracks.push_back({subtitleId, subtitleFile});
    if (settings.immersive) tracks.push_back({iabId, iabFile});
    if (subtitleTrack && interop) tracks.push_back({fontAssetId, fontFile});
    auto trackHash = [&](const QString& file) {
        for (const Track& t : tracks)
            if (t.file == file) return t.hash;
        return QString();
    };
    qint64 toHash = 1;
    for (const Track& t : tracks) toHash += QFileInfo(QDir(folder).filePath(t.file)).size();
    qint64 hashed = 0;
    bool stopped = false;
    auto hashing = [&](qint64 n) {
        hashed += n;
        stopped = progress && !progress(0.95 + 0.05 * double(hashed) / double(toHash));
        return !stopped;
    };
    for (Track& t : tracks) {
        t.hash = fileHash(QDir(folder).filePath(t.file), &t.size, hashing);
        if (t.hash.isEmpty()) return fail(stopped ? "Stopped" : "Cannot read the track files back");
    }
    auto writeXml = [&](const QString& file, const std::function<void(QXmlStreamWriter&)>& body) {
        QFile f(QDir(folder).filePath(file));
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
        QXmlStreamWriter x(&f);
        x.setAutoFormatting(true);
        x.setAutoFormattingIndent(2);
        x.writeStartDocument();
        body(x);
        x.writeEndDocument();
        return f.error() == QFile::NoError;
    };
    // Signed in place: the signer and an enveloped signature at the end of the root.
    auto sign = [&](const QString& file) {
        if (!settings.sign) return true;
        QFile f(QDir(folder).filePath(file));
        if (!f.open(QIODevice::ReadOnly)) return false;
        std::string xmlText = f.readAll().toStdString();
        f.close();
        std::string err;
        return dcp::signXml(xmlText, chain, &err) && dcp::writeWholeFile(f.fileName().toStdString(), xmlText);
    };
    auto keyId = [&](QXmlStreamWriter& x, const dcp::ContentKey& k) {
        if (settings.encrypt) writeText(x, "KeyId", urn(k.id));
    };
    const char* kMeta = "http://www.smpte-ra.org/schemas/429-16/2014/CPL-Metadata";
    const char* kStereoNs = interop ? "http://www.digicine.com/schemas/437-Y/2007/Main-Stereo-Picture-CPL"
                                    : "http://www.smpte-ra.org/schemas/429-10/2008/Main-Stereo-Picture-CPL";
    const char* kCaptionNs = interop ? "http://www.digicine.com/PROTO-ASDCP-CC-CPL-20070926#" : "http://www.smpte-ra.org/schemas/429-12/2008/TT";
    const bool cplOk = writeXml(cplFile, [&](QXmlStreamWriter& x) {
        x.writeDefaultNamespace(interop ? QStringLiteral("http://www.digicine.com/PROTO-ASDCP-CPL-20040511#")
                                        : QStringLiteral("http://www.smpte-ra.org/schemas/429-7/2006/CPL"));
        x.writeStartElement(QStringLiteral("CompositionPlaylist"));
        writeText(x, "Id", urn(cplId));
        writeText(x, "AnnotationText", QString::fromStdString(name));  // as servers list it: the same as the title text
        writeText(x, "IssueDate", issued);
        writeText(x, "Issuer", issuer);
        writeText(x, "Creator", QStringLiteral("Montage"));
        writeText(x, "ContentTitleText", QString::fromStdString(name));
        writeText(x, "ContentKind", QString::fromStdString(settings.kind.empty() ? "feature" : settings.kind));
        x.writeStartElement("ContentVersion");
        const dcp::Uuid version = dcp::newUuid();
        writeText(x, "Id", urn(version));
        writeText(x, "LabelText", QString::fromStdString(dcp::uuidString(version)) + "_" + issued);
        x.writeEndElement();
        x.writeEmptyElement("RatingList");
        x.writeStartElement("ReelList");
        x.writeStartElement("Reel");
        writeText(x, "Id", urn(dcp::newUuid()));
        x.writeStartElement("AssetList");
        // A 2D picture leads the reel; a 3D one is an extension element, so after the standard ones (as ST 429-7's schema
        // orders them).
        auto writePicture = [&] {
            if (stereo) {
                x.writeNamespace(QString::fromLatin1(kStereoNs), QStringLiteral("msp-cpl"));
                x.writeStartElement(QString::fromLatin1(kStereoNs), QStringLiteral("MainStereoscopicPicture"));
            } else {
                x.writeStartElement("MainPicture");
            }
            writeText(x, "Id", urn(pictureId));
            writeText(x, "AnnotationText", pictureFile);
            writeText(x, "EditRate", rate);
            writeText(x, "IntrinsicDuration", QString::number(frames));
            writeText(x, "EntryPoint", "0");
            writeText(x, "Duration", QString::number(frames));
            keyId(x, pictureKey);
            writeText(x, "Hash", tracks[0].hash);
            writeText(x, "FrameRate", QStringLiteral("%1 1").arg(stereo ? 2 * fps : fps));  // a 3D one's codestreams
            // (Interop's: the ratio as a decimal, 1.85, 2.39 or 1.90)
            writeText(x, "ScreenAspectRatio", interop ? QString::number(double(cw) / ch, 'f', 2) : QStringLiteral("%1 %2").arg(cw).arg(ch));
            x.writeEndElement();
        };
        if (!stereo) writePicture();
        x.writeStartElement("MainSound");
        writeText(x, "Id", urn(soundId));
        writeText(x, "AnnotationText", soundFile);
        writeText(x, "EditRate", rate);
        writeText(x, "IntrinsicDuration", QString::number(frames));
        writeText(x, "EntryPoint", "0");
        writeText(x, "Duration", QString::number(frames));
        keyId(x, soundKey);
        writeText(x, "Hash", tracks[1].hash);
        x.writeEndElement();
        if (subtitleTrack) {
            if (settings.closedCaptions) {
                x.writeNamespace(QString::fromLatin1(kCaptionNs), interop ? QStringLiteral("cc-cpl") : QStringLiteral("tt"));
                x.writeStartElement(QString::fromLatin1(kCaptionNs), interop ? QStringLiteral("MainClosedCaption") : QStringLiteral("ClosedCaption"));
            } else {
                x.writeStartElement("MainSubtitle");
            }
            writeText(x, "Id", urn(subtitleId));
            writeText(x, "AnnotationText", subtitleFile);
            writeText(x, "EditRate", rate);
            writeText(x, "IntrinsicDuration", QString::number(frames));
            writeText(x, "EntryPoint", "0");
            writeText(x, "Duration", QString::number(frames));
            keyId(x, subtitleKey);
            writeText(x, "Hash", tracks[2].hash);
            // (Interop's subtitle assets carry no language: the subtitle XML does)
            if (interop) {
            } else if (settings.closedCaptions) {
                x.writeTextElement(QString::fromLatin1(kCaptionNs), QStringLiteral("Language"), QString::fromStdString(settings.subtitleLanguage));
            } else {
                writeText(x, "Language", QString::fromStdString(settings.subtitleLanguage));
            }
            x.writeEndElement();
        }
        if (stereo) writePicture();
        if (settings.immersive) {
            // (the auxiliary data element cinemas take immersive tracks from, naming the IAB coding)
            const QString axd = QStringLiteral("http://www.dolby.com/schemas/2012/AD");
            x.writeNamespace(axd, QStringLiteral("axd"));
            x.writeStartElement(axd, QStringLiteral("AuxData"));
            writeText(x, "Id", urn(iabId));
            writeText(x, "AnnotationText", iabFile);
            writeText(x, "EditRate", rate);
            writeText(x, "IntrinsicDuration", QString::number(frames));
            writeText(x, "EntryPoint", "0");
            writeText(x, "Duration", QString::number(frames));
            keyId(x, iabKey);
            writeText(x, "Hash", trackHash(iabFile));
            x.writeTextElement(axd, QStringLiteral("DataType"), QStringLiteral("urn:smpte:ul:060e2b34.04010105.0e090604.00000000"));
            x.writeEndElement();
        }
        if (interop) {  // (no composition metadata in Interop)
            x.writeEndElement();  // AssetList
            x.writeEndElement();  // Reel
            x.writeEndElement();  // ReelList
            x.writeEndElement();  // CompositionPlaylist
            return;
        }
        // ST 429-16 composition metadata (asked for by the SMPTE Bv2.1 profile).
        x.writeNamespace(QString::fromLatin1(kMeta), QStringLiteral("meta"));
        x.writeStartElement(QString::fromLatin1(kMeta), QStringLiteral("CompositionMetadataAsset"));
        writeText(x, "Id", urn(dcp::newUuid()));
        writeText(x, "EditRate", rate);
        writeText(x, "IntrinsicDuration", QString::number(frames));
        x.writeTextElement(QString::fromLatin1(kMeta), QStringLiteral("FullContentTitleText"), title);
        x.writeTextElement(QString::fromLatin1(kMeta), QStringLiteral("ReleaseTerritory"),
                           QString::fromStdString(settings.territory.empty() ? "XX" : settings.territory).toUpper());
        x.writeStartElement(QString::fromLatin1(kMeta), QStringLiteral("VersionNumber"));
        x.writeAttribute(QStringLiteral("status"), QStringLiteral("final"));
        x.writeCharacters(QStringLiteral("1"));
        x.writeEndElement();
        x.writeStartElement(QString::fromLatin1(kMeta), QStringLiteral("Luminance"));
        x.writeAttribute(QStringLiteral("units"), QStringLiteral("foot-lambert"));
        x.writeCharacters(QStringLiteral("14"));
        x.writeEndElement();
        // (the 16 channels with an immersive track: unused ones as "-", the sync signal in 14)
        const QString soundConfig = settings.immersive
                                        ? (channels == 8 ? QStringLiteral("71/L,R,C,LFE,Lss,Rss,-,-,-,-,Lrs,Rrs,-,FSKSync,-,-")
                                                         : QStringLiteral("51/L,R,C,LFE,Ls,Rs,-,-,-,-,-,-,-,FSKSync,-,-"))
                                        : (channels == 8 ? QStringLiteral("71/L,R,C,LFE,Lss,Rss,Lrs,Rrs") : QStringLiteral("51/L,R,C,LFE,Ls,Rs"));
        x.writeTextElement(QString::fromLatin1(kMeta), QStringLiteral("MainSoundConfiguration"), soundConfig);
        x.writeTextElement(QString::fromLatin1(kMeta), QStringLiteral("MainSoundSampleRate"), QStringLiteral("48000 1"));
        for (const char* area : {"MainPictureStoredArea", "MainPictureActiveArea"}) {
            x.writeStartElement(QString::fromLatin1(kMeta), QString::fromLatin1(area));
            const bool active = std::string(area) == "MainPictureActiveArea";
            x.writeTextElement(QString::fromLatin1(kMeta), QStringLiteral("Width"), QString::number(active ? fw : cw));
            x.writeTextElement(QString::fromLatin1(kMeta), QStringLiteral("Height"), QString::number(active ? fh : ch));
            x.writeEndElement();
        }
        if (subtitleTrack && !settings.closedCaptions)
            x.writeTextElement(QString::fromLatin1(kMeta), QStringLiteral("MainSubtitleLanguageList"), QString::fromStdString(settings.subtitleLanguage));
        x.writeStartElement(QString::fromLatin1(kMeta), QStringLiteral("ExtensionMetadataList"));
        x.writeStartElement(QString::fromLatin1(kMeta), QStringLiteral("ExtensionMetadata"));
        x.writeAttribute(QStringLiteral("scope"), QStringLiteral("http://isdcf.com/ns/cplmd/app"));
        x.writeTextElement(QString::fromLatin1(kMeta), QStringLiteral("Name"), QStringLiteral("Application"));
        x.writeStartElement(QString::fromLatin1(kMeta), QStringLiteral("PropertyList"));
        x.writeStartElement(QString::fromLatin1(kMeta), QStringLiteral("Property"));
        x.writeTextElement(QString::fromLatin1(kMeta), QStringLiteral("Name"), QStringLiteral("DCP Constraints Profile"));
        x.writeTextElement(QString::fromLatin1(kMeta), QStringLiteral("Value"), QStringLiteral("SMPTE-RDD-52:2020-Bv2.1"));
        x.writeEndElement();  // Property
        if (settings.immersive) {  // (ISDCF Doc 15: the immersive track keeps to Application Profile 1)
            x.writeStartElement(QString::fromLatin1(kMeta), QStringLiteral("Property"));
            x.writeTextElement(QString::fromLatin1(kMeta), QStringLiteral("Name"), QStringLiteral("IAB Profile"));
            x.writeTextElement(QString::fromLatin1(kMeta), QStringLiteral("Value"), QStringLiteral("SMPTE-ST-2098-2:2019-P1"));
            x.writeEndElement();
        }
        x.writeEndElement();  // PropertyList
        x.writeEndElement();  // ExtensionMetadata
        x.writeEndElement();  // ExtensionMetadataList
        x.writeEndElement();  // CompositionMetadataAsset
        x.writeEndElement();  // AssetList
        x.writeEndElement();  // Reel
        x.writeEndElement();  // ReelList
        x.writeEndElement();  // CompositionPlaylist
    });
    if (!cplOk || !sign(cplFile)) return fail("Cannot write the composition playlist");
    qint64 cplSize = 0;
    const QString cplHash = fileHash(QDir(folder).filePath(cplFile), &cplSize);
    // (Interop's packing list types say what kind of asset each is)
    const QString mxfType = QStringLiteral("application/mxf");
    std::vector<Asset> assets = {{cplId, cplFile, interop ? QStringLiteral("text/xml;asdcpKind=CPL") : QStringLiteral("text/xml"), title},
                                 {pictureId, pictureFile, interop ? QStringLiteral("application/x-smpte-mxf;asdcpKind=Picture") : mxfType, pictureFile},
                                 {soundId, soundFile, interop ? QStringLiteral("application/x-smpte-mxf;asdcpKind=Sound") : mxfType, soundFile}};
    if (subtitleTrack)
        assets.push_back({subtitleId, subtitleFile, interop ? QStringLiteral("text/xml;asdcpKind=Subtitle") : mxfType, QFileInfo(subtitleFile).fileName()});
    if (subtitleTrack && interop) assets.push_back({fontAssetId, fontFile, QStringLiteral("application/ttf"), QFileInfo(fontFile).fileName()});
    if (settings.immersive) assets.push_back({iabId, iabFile, mxfType, iabFile});
    const QString amNs = interop ? QStringLiteral("http://www.digicine.com/PROTO-ASDCP-AM-20040311#") : QStringLiteral("http://www.smpte-ra.org/schemas/429-9/2007/AM");
    const bool pklOk = writeXml(pklFile, [&](QXmlStreamWriter& x) {
        x.writeDefaultNamespace(interop ? QStringLiteral("http://www.digicine.com/PROTO-ASDCP-PKL-20040311#")
                                        : QStringLiteral("http://www.smpte-ra.org/schemas/429-8/2007/PKL"));
        x.writeStartElement("PackingList");
        writeText(x, "Id", urn(pklId));
        writeText(x, "AnnotationText", QString::fromStdString(name));
        writeText(x, "IssueDate", issued);
        writeText(x, "Issuer", issuer);
        writeText(x, "Creator", QStringLiteral("Montage"));
        x.writeStartElement("AssetList");
        for (const Asset& a : assets) {
            QString hash = cplHash;
            qint64 size = cplSize;
            for (const Track& t : tracks)
                if (t.file == a.file) hash = t.hash, size = t.size;
            x.writeStartElement("Asset");
            writeText(x, "Id", urn(a.id));
            writeText(x, "AnnotationText", a.annotation);
            writeText(x, "Hash", hash);
            writeText(x, "Size", QString::number(size));
            writeText(x, "Type", a.type);
            writeText(x, "OriginalFileName", QFileInfo(a.file).fileName());
            x.writeEndElement();
        }
        x.writeEndElement();
        x.writeEndElement();
    });
    if (!pklOk || !sign(pklFile)) return fail("Cannot write the packing list");
    std::vector<Asset> mapped = assets;
    mapped.insert(mapped.begin(), Asset{pklId, pklFile, "text/xml", {}});
    // (Interop: ASSETMAP and VOLINDEX with no extension, and the asset map's items in its own order)
    const bool amOk = writeXml(interop ? QStringLiteral("ASSETMAP") : QStringLiteral("ASSETMAP.xml"), [&](QXmlStreamWriter& x) {
        x.writeDefaultNamespace(amNs);
        x.writeStartElement("AssetMap");
        writeText(x, "Id", urn(amId));
        writeText(x, "AnnotationText", QString::fromStdString(name));
        if (interop) {
            writeText(x, "VolumeCount", "1");
            writeText(x, "IssueDate", issued);
            writeText(x, "Issuer", issuer);
            writeText(x, "Creator", QStringLiteral("Montage"));
        } else {
            writeText(x, "Creator", QStringLiteral("Montage"));
            writeText(x, "VolumeCount", "1");
            writeText(x, "IssueDate", issued);
            writeText(x, "Issuer", issuer);
        }
        x.writeStartElement("AssetList");
        for (const Asset& a : mapped) {
            x.writeStartElement("Asset");
            writeText(x, "Id", urn(a.id));
            if (a.file == pklFile) writeText(x, "PackingList", "true");
            x.writeStartElement("ChunkList");
            x.writeStartElement("Chunk");
            writeText(x, "Path", a.file);
            writeText(x, "VolumeIndex", "1");
            writeText(x, "Offset", "0");
            writeText(x, "Length", QString::number(QFileInfo(QDir(folder).filePath(a.file)).size()));
            x.writeEndElement();
            x.writeEndElement();
            x.writeEndElement();
        }
        x.writeEndElement();
        x.writeEndElement();
    });
    const bool volOk = writeXml(interop ? QStringLiteral("VOLINDEX") : QStringLiteral("VOLINDEX.xml"), [&](QXmlStreamWriter& x) {
        x.writeDefaultNamespace(amNs);
        x.writeStartElement("VolumeIndex");
        writeText(x, "Index", "1");
        x.writeEndElement();
    });
    if (!amOk || !volOk) return fail("Cannot write the asset map");

    // The keys, kept only in a DKDM to Montage's own certificate: KDMs for cinemas are made from it (makeKdms).
    std::string dkdmPath;
    if (settings.encrypt) {
        dcp::CertificateInfo leaf;
        dcp::readCertificate(chain.certificates.back(), leaf);
        const QDateTime until = QDateTime::fromString(QString::fromStdString(leaf.notAfter), Qt::ISODate);
        // KDMs can only be made inside the DKDM's window, which ends with the signing certificate.
        if (!until.isValid() || until.toSecsSinceEpoch() < QDateTime::currentSecsSinceEpoch() + 30 * 86400LL)
            return fail("The signing certificate ends within 30 days (" + leaf.notAfter + "): the package's keys could not be given out after that");
        dcp::KdmSettings k;
        k.cplId = dcp::uuidString(cplId);
        k.contentTitle = name;
        k.annotation = "DKDM for " + name;
        const int64_t now = QDateTime::currentSecsSinceEpoch();
        k.notValidBefore = dcp::kdmTime(now - 60);
        k.notValidAfter = dcp::kdmTime(until.toSecsSinceEpoch() - 86400);
        k.keys = {pictureKey, soundKey};
        if (subtitleTrack) k.keys.push_back(subtitleKey);
        if (settings.immersive) k.keys.push_back(iabKey);
        k.recipient = chain.certificates.back();
        std::string xmlText, err;
        if (!dcp::makeKdm(k, chain, xmlText, &err)) return fail("Cannot keep the keys: " + err);
        const QDir keep(QString::fromStdString(settings.dkdms.empty() ? dcp::dkdmFolder() : settings.dkdms));
        if (!QDir().mkpath(keep.path())) return fail("Cannot make " + keep.path().toStdString());
        dkdmPath = keep.filePath(QStringLiteral("DKDM_%1_%2.xml").arg(QString::fromStdString(name), QString::fromStdString(dcp::uuidString(cplId)))).toStdString();
        if (!dcp::writeWholeFile(dkdmPath, xmlText))
            return fail("Cannot write the DKDM to " + dkdmPath + ": without it the package can never be opened");
    }
    if (progress) progress(1.0);
    finished = true;
    if (result) {
        result->folder = folder.toStdString();
        result->name = name;
        result->cpl = QDir(folder).filePath(cplFile).toStdString();
        result->frames = frames;
        result->fps = fps;
        result->width = cw;
        result->height = ch;
        result->channels = channels;
        result->immersive = settings.immersive;
        result->iabBedChannels = iabBed;
        result->iabObjects = iabObjects;
        result->cinemaProfile = cinema && !(stereo && fourK);  // (4K 3D: outside DCI, asked for as such)
        result->stereo = stereo;
        result->interop = interop;
        result->encrypted = settings.encrypt;
        result->signedPackage = settings.sign;
        result->subtitleCount = int(captions.size());
        result->cplId = dcp::uuidString(cplId);
        result->dkdm = dkdmPath;
    }
    return true;
}

bool makeKdms(const KdmRequest& r, std::vector<std::string>* files, std::string* error, std::vector<std::string>* zips) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    dcp::CertificateChain chain;
    std::string err;
    if (!dcp::signerCertificateChain(chain, &err, r.certificates)) return fail(err);
    QFile f(QString::fromStdString(r.dkdm));
    if (!f.open(QIODevice::ReadOnly)) return fail("Cannot read the DKDM " + r.dkdm);
    dcp::KdmContents dkdm;
    if (!dcp::readKdm(f.readAll().toStdString(), chain.privateKey, dkdm, &err)) return fail("The DKDM cannot be opened with this signer's key: " + err);
    // Montage's own: signed by its leaf too (anyone can encrypt to that leaf, whose certificate every signed CPL carries).
    dcp::CertificateInfo own;
    if (!dcp::readCertificate(chain.certificates.back(), own) || dkdm.signerThumbprint != own.thumbprint)
        return fail("The DKDM was not made by this signer");
    if (r.notAfter <= r.notBefore) return fail("The KDM's window ends before it starts");
    if (r.recipients.empty() && r.screens.empty()) return fail("No cinema server certificates");
    // The window must sit inside the DKDM's (the keys are not to be given out for longer than they were kept for).
    const QDateTime from = QDateTime::fromString(QString::fromStdString(dkdm.notValidBefore), Qt::ISODate);
    const QDateTime to = QDateTime::fromString(QString::fromStdString(dkdm.notValidAfter), Qt::ISODate);
    if (to.isValid() && r.notAfter > to.toSecsSinceEpoch()) return fail("The window ends after the DKDM's (" + dkdm.notValidAfter + ")");
    if (from.isValid() && r.notBefore < from.toSecsSinceEpoch() - 86400) return fail("The window starts before the DKDM's (" + dkdm.notValidBefore + ")");
    // What to make: one KDM for each server, every certificate read first, so a bad one makes no KDMs at all.
    struct Target {
        std::string leafPem;
        dcp::CertificateInfo leaf;
        const KdmScreen* screen = nullptr;
    };
    std::vector<Target> targets;
    auto add = [&](const std::string& given, const KdmScreen* screen) {
        std::string pem = given;
        if (pem.find("-----BEGIN") == std::string::npos) {
            QFile c(QString::fromStdString(given));
            if (!c.open(QIODevice::ReadOnly)) return fail("Cannot read the certificate " + given);
            pem = c.readAll().toStdString();
        }
        // A server's chain file: its leaf is the one that is not a certificate authority.
        Target t;
        t.screen = screen;
        std::vector<dcp::CertificateInfo> all;
        for (const std::string& c : dcp::splitCertificates(pem)) {
            dcp::CertificateInfo info;
            if (!dcp::readCertificate(c, info)) continue;
            if (!info.ca) t.leafPem = c, t.leaf = info;
            all.push_back(std::move(info));
        }
        const std::string what = screen ? "screen " + screen->screen + " of " + screen->cinema : t.leaf.commonName;
        if (t.leafPem.empty())
            return fail("No server certificate " + (screen ? "for " + what : "in " + (given.size() < 200 ? given : std::string("the text given"))));
        if (t.leaf.bits != 2048) return fail("The key of " + what + " is not RSA 2048 (as cinema servers' are)");
        if (!t.leaf.encipherment) return fail("The certificate of " + what + " does not allow key encipherment, so it cannot receive keys");
        // Each certificate of the chain (the issuers' too) valid for the whole window.
        for (const dcp::CertificateInfo& c : all) {
            const std::string which = c.ca ? "the certificate " + c.commonName + " above " + what : "the certificate of " + what;
            const QDateTime certStart = QDateTime::fromString(QString::fromStdString(c.notBefore), Qt::ISODate);
            const QDateTime certEnd = QDateTime::fromString(QString::fromStdString(c.notAfter), Qt::ISODate);
            if (!certStart.isValid() || !certEnd.isValid()) return fail("The certificate of " + what + " has no validity dates");
            if (r.notAfter > certEnd.toSecsSinceEpoch()) return fail("The window ends after " + which + " does (" + c.notAfter + ")");
            if (r.notBefore < certStart.toSecsSinceEpoch()) return fail("The window starts before " + which + " does (" + c.notBefore + ")");
        }
        if (screen && !screen->timeZone.empty() && !QTimeZone(QByteArray::fromStdString(screen->timeZone)).isValid())
            return fail("The time zone of " + screen->cinema + " (" + screen->timeZone + ") is not one this system knows");
        targets.push_back(std::move(t));
        return true;
    };
    for (const std::string& given : r.recipients)
        if (!add(given, nullptr)) return false;
    for (const KdmScreen& screen : r.screens)
        if (!add(screen.certificate, &screen)) return false;
    const QDir root(QString::fromStdString(r.folder));
    if (!QDir().mkpath(root.path())) return fail("Cannot make " + r.folder);
    auto safe = [](const std::string& text) {
        QString n = QString::fromStdString(text);
        n.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9._-]+")), QStringLiteral("_"));
        n.replace(QRegularExpression(QStringLiteral("^[._]+")), QString());  // (no "..", no hidden files)
        return n.left(60).isEmpty() ? QStringLiteral("KDM") : n.left(60);
    };
    const QString day = QDateTime::fromSecsSinceEpoch(r.notBefore).toUTC().toString("yyyyMMdd");
    std::vector<std::string> made;
    struct Cinema {
        std::string name;
        QString folder;
        std::vector<std::pair<QString, std::string>> kdms;  // file name, text
    };
    std::vector<Cinema> cinemas;
    for (const Target& t : targets) {
        dcp::KdmSettings k;
        k.cplId = dkdm.cplId;
        k.contentTitle = dkdm.contentTitle;
        k.annotation = r.annotation.empty() ? dkdm.contentTitle : r.annotation;
        int offset = r.offsetMinutes;
        if (t.screen && !t.screen->timeZone.empty())
            offset = QTimeZone(QByteArray::fromStdString(t.screen->timeZone)).offsetFromUtc(QDateTime::fromSecsSinceEpoch(r.notBefore)) / 60;
        k.notValidBefore = dcp::kdmTime(r.notBefore, offset);
        k.notValidAfter = dcp::kdmTime(r.notAfter, offset);
        k.keys = dkdm.keys;
        k.recipient = t.leafPem;
        if (t.screen) {
            k.trustedDevices = t.screen->trustedDevices;
            k.deviceListDescription = t.screen->cinema + ", screen " + t.screen->screen;
        }
        std::string xml;
        if (!dcp::makeKdm(k, chain, xml, &err)) return fail(err);
        // Named by the title, the server (or cinema and screen) and the day; two of one name told apart by their
        // certificates.
        QDir in = root;
        Cinema* cinema = nullptr;
        if (t.screen) {
            auto it = std::find_if(cinemas.begin(), cinemas.end(), [&](const Cinema& c) { return c.name == t.screen->cinema; });
            if (it == cinemas.end()) {
                QString folder = root.filePath(safe(t.screen->cinema));
                // (two cinemas whose names come out the same: the second numbered)
                for (int n = 2; std::any_of(cinemas.begin(), cinemas.end(), [&](const Cinema& c) { return c.folder == folder; }); ++n)
                    folder = root.filePath(safe(t.screen->cinema) + "_" + QString::number(n));
                cinemas.push_back({t.screen->cinema, folder, {}});
                it = cinemas.end() - 1;
            }
            cinema = &*it;
            if (!QDir().mkpath(cinema->folder)) return fail("Cannot make " + cinema->folder.toStdString());
            in = QDir(cinema->folder);
        }
        const QString stem = t.screen ? QStringLiteral("KDM_%1_%2_%3_%4").arg(safe(dkdm.contentTitle), safe(t.screen->cinema), safe(t.screen->screen), day)
                                      : QStringLiteral("KDM_%1_%2_%3").arg(safe(dkdm.contentTitle), safe(t.leaf.commonName), day);
        QString file = in.filePath(stem + ".xml");
        if (std::find(made.begin(), made.end(), file.toStdString()) != made.end()) file = in.filePath(stem + "_" + safe(t.leaf.serial) + ".xml");
        if (!dcp::writeWholeFile(file.toStdString(), xml)) return fail("Cannot write " + file.toStdString());
        made.push_back(file.toStdString());
        if (cinema) cinema->kdms.emplace_back(QFileInfo(file).fileName(), std::move(xml));
    }
    std::vector<std::string> archives;
    for (const Cinema& c : cinemas) {
        ZipWriter zip;
        for (const auto& [name, text] : c.kdms) zip.add(name.toStdString(), text);
        const QString named = root.filePath(QStringLiteral("KDM_%1_%2_%3.zip").arg(safe(dkdm.contentTitle), QFileInfo(c.folder).fileName(), day));
        if (!dcp::writeWholeFile(named.toStdString(), zip.finish())) return fail("Cannot write " + named.toStdString());
        archives.push_back(named.toStdString());
    }
    if (files) *files = made;
    if (zips) *zips = archives;
    return true;
}

// ---- Checking -----------------------------------------------------------------------------------------------------

namespace {

struct XmlAsset {
    QString id, path, hash, type;
    qint64 size = -1, length = -1;
    bool packingList = false;
};

std::vector<std::pair<QString, QString>> xmlItems(const QString& file, QString* root = nullptr) { return packageXmlItems(file, root); }

QString bareId(QString id) { return packageBareId(std::move(id)); }

// An XML file's root element's namespace (an Interop composition's is digicine.com's).
QString rootNamespace(const QString& file) {
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QXmlStreamReader x(&f);
    while (!x.atEnd())
        if (x.readNext() == QXmlStreamReader::StartElement) return x.namespaceUri().toString();
    return {};
}

struct TrackInfo {
    bool ok = false;
    std::string codec, pixfmt;
    int width = 0, height = 0, sampleRate = 0, channels = 0, bits = 0;
    int64_t packets = 0, largest = 0;
};

TrackInfo probeTrack(const std::string& path, const std::function<bool(qint64)>& read = {}) {
    TrackInfo t;
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) return t;
    if (avformat_find_stream_info(fmt, nullptr) >= 0 && fmt->nb_streams > 0) {
        const AVCodecParameters* cp = fmt->streams[0]->codecpar;
        t.codec = avcodec_get_name(cp->codec_id);
        if (const char* n = av_get_pix_fmt_name(AVPixelFormat(cp->format)); n && cp->codec_type == AVMEDIA_TYPE_VIDEO) t.pixfmt = n;
        t.width = cp->width, t.height = cp->height;
        t.sampleRate = cp->sample_rate;
        t.channels = cp->ch_layout.nb_channels;
        t.bits = cp->bits_per_raw_sample ? cp->bits_per_raw_sample : cp->bits_per_coded_sample;
        AVPacket* pkt = av_packet_alloc();
        qint64 since = 0;
        bool going = true;
        while (going && av_read_frame(fmt, pkt) >= 0) {
            if (pkt->stream_index == 0) {
                ++t.packets;
                t.largest = std::max<int64_t>(t.largest, pkt->size);
            }
            since += pkt->size;
            if (read && since >= (1 << 20)) going = read(since), since = 0;
            av_packet_unref(pkt);
        }
        if (read && going && since) read(since);
        av_packet_free(&pkt);
        t.ok = true;
    }
    avformat_close_input(&fmt);
    return t;
}

}  // namespace

std::vector<std::string> verifyDcp(const std::string& folderPath, const std::function<bool(double)>& progress, std::vector<std::string>* advice) {
    std::vector<std::string> issues;
    auto issue = [&](const QString& s) { issues.push_back(s.toStdString()); };
    const QDir dir(QString::fromStdString(folderPath));
    const QString map = dir.exists("ASSETMAP.xml") ? dir.filePath("ASSETMAP.xml") : dir.filePath("ASSETMAP");
    if (!QFileInfo::exists(map)) {
        issue("No ASSETMAP.xml");
        return issues;
    }
    if (!dir.exists("VOLINDEX.xml") && !dir.exists("VOLINDEX")) issue("No VOLINDEX.xml");
    QString root;
    const auto am = xmlItems(map, &root);
    if (root != "AssetMap") {
        issue("ASSETMAP.xml is not an asset map");
        return issues;
    }
    std::map<QString, XmlAsset> assets;
    XmlAsset* cur = nullptr;
    for (const auto& [path, text] : am) {
        if (path == "AssetMap/AssetList/Asset") cur = nullptr;
        if (path == "AssetMap/AssetList/Asset/Id") cur = &assets[bareId(text)], cur->id = bareId(text);
        if (!cur) continue;
        if (path.endsWith("/PackingList")) cur->packingList = text == "true";
        if (path.endsWith("/Chunk/Path")) cur->path = text;
        if (path.endsWith("/Chunk/Length")) cur->length = text.toLongLong();
    }
    for (auto& [id, a] : assets) {
        const QFileInfo fi(dir.filePath(a.path));
        if (a.path.isEmpty() || !fi.exists()) issue(QStringLiteral("Missing file for asset %1: %2").arg(id, a.path));
        else if (a.length >= 0 && fi.size() != a.length) issue(QStringLiteral("%1 is %2 bytes; the asset map says %3").arg(a.path).arg(fi.size()).arg(a.length));
    }
    // Packing lists: sizes and hashes.
    std::vector<QString> cpls;
    int packingLists = 0;
    for (auto& [id, a] : assets) {
        if (!a.packingList) continue;
        ++packingLists;
        const auto pkl = xmlItems(dir.filePath(a.path), &root);
        if (root != "PackingList") {
            issue(a.path + " is not a packing list");
            continue;
        }
        QString assetId;
        for (const auto& [path, text] : pkl) {
            if (path == "PackingList/AssetList/Asset/Id") assetId = bareId(text);
            if (assetId.isEmpty() || !assets.count(assetId)) {
                if (path == "PackingList/AssetList/Asset/Id") issue(QStringLiteral("Asset %1 is in the packing list but not the asset map").arg(assetId));
                continue;
            }
            XmlAsset& x = assets[assetId];
            if (path.endsWith("Asset/Hash")) x.hash = text;
            if (path.endsWith("Asset/Size")) x.size = text.toLongLong();
            if (path.endsWith("Asset/Type")) {
                x.type = text;
                if (text.contains("xml")) cpls.push_back(assetId);
            }
        }
    }
    if (packingLists == 0) issue("The asset map names no packing list");
    // Every file is read twice (hashed, then its frames counted): progress by bytes.
    qint64 total = 1, read = 0;
    for (auto& [id, a] : assets)
        if (!a.packingList && !a.hash.isEmpty()) total += 2 * QFileInfo(dir.filePath(a.path)).size();
    bool stopped = false;
    auto reading = [&](qint64 n) {
        read += n;
        if (progress && !progress(std::min(1.0, double(read) / double(total)))) stopped = true;
        return !stopped;
    };
    for (auto& [id, a] : assets) {
        if (a.packingList || a.hash.isEmpty()) continue;
        qint64 size = 0;
        const QString hash = fileHash(dir.filePath(a.path), &size, reading);
        if (stopped) {
            issue("Stopped");
            return issues;
        }
        if (hash != a.hash) issue(QStringLiteral("%1 does not match its hash in the packing list (damaged or changed)").arg(a.path));
        if (a.size >= 0 && size != a.size) issue(QStringLiteral("%1 is %2 bytes; the packing list says %3").arg(a.path).arg(size).arg(a.size));
    }
    // Compositions: their assets, durations and track files.
    int compositions = 0;
    auto signature = [&](const QString& path) {
        QFile f(dir.filePath(path));
        if (!f.open(QIODevice::ReadOnly)) return;
        const std::string text = f.readAll().toStdString();
        if (text.find("xmldsig#") == std::string::npos || text.find("Signature") == std::string::npos) return;
        std::string err;
        dcp::SignatureCheck check;
        if (!dcp::securityAvailable()) return;
        if (!dcp::verifyXmlSignature(text, &err, &check)) issue(QStringLiteral("%1's signature does not hold: %2").arg(path, QString::fromStdString(err)));
        else if (std::find(check.references.begin(), check.references.end(), std::string()) == check.references.end())
            issue(path + "'s signature does not cover the whole document");
    };
    for (auto& [id, a] : assets)
        if (a.packingList) signature(a.path);
    for (const QString& cplId : cpls) {
        const XmlAsset& c = assets[cplId];
        const auto cpl = xmlItems(dir.filePath(c.path), &root);
        if (root != "CompositionPlaylist") continue;
        ++compositions;
        signature(c.path);
        // Interop or SMPTE: every track file must carry the same label set as its composition.
        const bool interopCpl = rootNamespace(dir.filePath(c.path)) == QStringLiteral("http://www.digicine.com/PROTO-ASDCP-CPL-20040511#");
        struct Ref {
            QString kind, id, keyId, language, dataType;
            int64_t intrinsic = -1, entry = 0, duration = -1;
            int rate = 0;
        };
        std::vector<Ref> refs;
        QString subtitleLanguages;
        bool encryptedAssets = false, signedCpl = false;
        for (const auto& [path, text] : cpl) {
            const QStringList parts = path.split('/');
            if (parts.size() == 2 && parts[1] == "Signature") signedCpl = true;
            if (path.endsWith("CompositionMetadataAsset/MainSubtitleLanguageList")) subtitleLanguages = text;
            if (parts.size() != 6 || parts[1] != "ReelList" || parts[4] == "CompositionMetadataAsset") continue;
            const QString kind = parts[4], field = parts[5];
            if (field == "Id") refs.push_back({kind, bareId(text)});
            if (refs.empty()) continue;
            if (field == "IntrinsicDuration") refs.back().intrinsic = text.toLongLong();
            if (field == "EntryPoint") refs.back().entry = text.toLongLong();
            if (field == "Duration") refs.back().duration = text.toLongLong();
            if (field == "EditRate") refs.back().rate = text.section(' ', 0, 0).toInt();
            if (field == "KeyId") refs.back().keyId = bareId(text), encryptedAssets = true;
            if (field == "Language") refs.back().language = text;
            if (field == "DataType") refs.back().dataType = text;
        }
        if (encryptedAssets && !signedCpl) issue(c.path + " has encrypted assets but is not signed (servers refuse it)");
        bool picture = false;
        // An immersive (IAB) track needs ST 429-19's main sound beside it: 16 channels, the FSK sync signal in 14.
        bool immersive = false;
        QString soundPath;
        bool soundSealed = false;
        int soundRate = 0;
        dcp::Uuid soundAsset{};
        for (const Ref& r : refs) {
            if (!assets.count(r.id) || assets[r.id].hash.isEmpty()) {
                issue(QStringLiteral("%1 %2 in %3 is not in the package").arg(r.kind, r.id, c.path));
                continue;
            }
            const int64_t duration = r.duration >= 0 ? r.duration : r.intrinsic - r.entry;
            if (r.intrinsic >= 0 && r.entry + duration > r.intrinsic) issue(QStringLiteral("%1 %2 plays past its end").arg(r.kind, r.id));
            const QString& path = assets[r.id].path;
            const std::string file = dir.filePath(path).toStdString();
            // Bv2.1's limits on lines (3 at most; 52 characters advised, 79 at most; 32 for closed captions),
            // timing (from 4 seconds in, 15 frames or more each, 2 frames apart) are advice except where a server refuses.
            auto checkCaptions = [&](const std::vector<Caption>& subs, bool closed) {
                const int rate = r.rate > 0 ? r.rate : 24;
                FrameTime previous = -1000;
                for (const Caption& sub : subs) {
                    const QStringList lines = QString::fromStdString(sub.text).split('\n');
                    int longest = 0;
                    for (const QString& l : lines) longest = std::max(longest, int(l.size()));
                    if (closed && (lines.size() > 3 || longest > 32))
                        issue(QStringLiteral("%1: a closed caption at %2 s has more than 3 lines or 32 characters to a line").arg(path).arg(double(sub.start) / rate));
                    else if (!closed && longest > 79)
                        issue(QStringLiteral("%1: a subtitle at %2 s has a line over 79 characters").arg(path).arg(double(sub.start) / rate));
                    if (advice) {
                        auto advise = [&](const QString& s) { advice->push_back(s.toStdString()); };
                        if (!closed && (lines.size() > 3 || longest > 52))
                            advise(QStringLiteral("%1: the subtitle at %2 s is over 3 lines or 52 characters to a line").arg(path).arg(double(sub.start) / rate));
                        if (sub.end - sub.start < 15) advise(QStringLiteral("%1: the subtitle at %2 s is on screen for under 15 frames").arg(path).arg(double(sub.start) / rate));
                        if (sub.start - previous < 2 && previous >= 0)
                            advise(QStringLiteral("%1: the subtitle at %2 s follows the one before within 2 frames").arg(path).arg(double(sub.start) / rate));
                    }
                    previous = sub.end;
                }
                if (advice && !subs.empty() && subs.front().start < 4 * rate)
                    advice->push_back(QStringLiteral("%1: the first subtitle is in the reel's first 4 seconds").arg(path).toStdString());
            };
            if (interopCpl && (r.kind == "MainSubtitle" || r.kind == "MainClosedCaption")) {
                // Interop subtitles: DCSubtitle XML naming the asset's own id, the fonts it loads beside it.
                QFile f(QString::fromStdString(file));
                reading(f.size());
                std::vector<Caption> subs;
                DcstInfo info;
                std::string err;
                std::string text;
                if (f.open(QIODevice::ReadOnly)) text = f.readAll().toStdString();
                if (!parseDcst(text, Rational{r.rate > 0 ? r.rate : 24, 1}, subs, &err, &info) || text.find("<DCSubtitle") == std::string::npos) {
                    issue(QStringLiteral("%1 is not Interop subtitles: %2").arg(path, QString::fromStdString(err.empty() ? "no DCSubtitle" : err)));
                    continue;
                }
                if (bareId(QString::fromStdString(info.id)) != r.id) issue(path + "'s SubtitleID is not the asset's id in the composition");
                QXmlStreamReader x(QByteArray::fromStdString(text));
                while (!x.atEnd())
                    if (x.readNext() == QXmlStreamReader::StartElement && x.name() == QStringLiteral("LoadFont")) {
                        const QString uri = x.attributes().value(QStringLiteral("URI")).toString();
                        const QString font = QFileInfo(dir.filePath(path)).dir().filePath(uri);
                        bool listed = false;
                        for (const auto& [aid, a] : assets) listed = listed || QFileInfo(dir.filePath(a.path)) == QFileInfo(font);
                        if (uri.isEmpty() || !QFileInfo::exists(font)) issue(QStringLiteral("%1 loads a font that is not there (%2)").arg(path, uri));
                        else if (!listed) issue(QStringLiteral("%1's font %2 is not in the asset map").arg(path, uri));
                        else if (QFileInfo(font).size() > 655360)
                            issue(QStringLiteral("%1's font %2 is %3 bytes (Bv2.1 allows 640 KiB)").arg(path, uri).arg(QFileInfo(font).size()));
                    }
                checkCaptions(subs, r.kind != "MainSubtitle");
                continue;
            }
            dcp::TrackFileReader track;
            std::string err;
            if (!track.open(file, &err)) {
                issue(QStringLiteral("%1 cannot be read: %2").arg(path, QString::fromStdString(err)));
                continue;
            }
            if (track.interop() != interopCpl)
                issue(interopCpl ? path + " carries SMPTE labels in an Interop composition" : path + " carries Interop labels in a SMPTE composition");
            if (track.encrypted() != !r.keyId.isEmpty())
                issue(track.encrypted() ? path + " is encrypted but the composition names no key for it" : path + " is not encrypted but the composition names a key for it");
            else if (track.encrypted() && QString::fromStdString(dcp::uuidString(track.keyId())) != r.keyId)
                issue(QStringLiteral("%1 is encrypted with key %2; the composition says %3").arg(path, QString::fromStdString(dcp::uuidString(track.keyId())), r.keyId));
            if (r.intrinsic >= 0 && track.containerDuration() != r.intrinsic && !track.timedText())
                issue(QStringLiteral("%1 has %2 frames; the composition says %3").arg(path).arg(track.containerDuration()).arg(r.intrinsic));
            if (r.kind == "MainPicture" || r.kind == "MainStereoscopicPicture") {
                picture = true;
                const bool stereo = r.kind == "MainStereoscopicPicture";
                if (track.stereo() != stereo) issue(stereo ? path + " is not stereoscopic" : path + " is stereoscopic; the composition calls it flat");
                if (stereo && interopCpl && r.rate == 48) issue(path + " is Interop 3D at 48 frames a second each eye (Interop's 3D is 24 or 25; 48 is SMPTE's)");
                if (track.editUnits() != track.containerDuration())
                    issue(QStringLiteral("%1 indexes %2 frames of %3").arg(path).arg(track.editUnits()).arg(track.containerDuration()));
                if (r.rate > 0 && double(track.largestEditUnit()) * 8 * r.rate > 250e6)
                    issue(QStringLiteral("%1 goes over 250 Mbit/s (a frame of %2 bytes%3)").arg(path).arg(track.largestEditUnit()).arg(stereo ? ", both eyes" : ""));
                if (track.encrypted()) {
                    reading(QFileInfo(dir.filePath(path)).size());  // its codestreams cannot be read without the key
                    continue;
                }
                // Every codestream: a DCI size in X'Y'Z' 12-bit, and the Bv2.1 rules (each told once).
                std::set<std::string> told;
                std::vector<uint8_t> cs;
                for (int64_t k = 0; k < track.editUnits() && !stopped; ++k)
                    for (int eye = 0; eye < (stereo && track.stereo() ? 2 : 1); ++eye) {
                        if (!track.read(k, eye, cs, nullptr, &err)) {
                            issue(QStringLiteral("%1: %2").arg(path, QString::fromStdString(err)));
                            k = track.editUnits();
                            break;
                        }
                        reading(qint64(cs.size()));
                        dcp::J2kHeader h;
                        if (!dcp::parseJ2kHeader(cs.data(), cs.size(), h)) {
                            if (told.insert("j2k").second) issue(QStringLiteral("%1 is not JPEG 2000 pictures").arg(path));
                            continue;
                        }
                        const int w = int(h.xsiz - h.xosiz), ht = int(h.ysiz - h.yosiz);
                        const bool dci = (w == 1998 && ht == 1080) || (w == 2048 && ht == 858) || (w == 2048 && ht == 1080) || (w == 3996 && ht == 2160) ||
                                         (w == 4096 && ht == 1716) || (w == 4096 && ht == 2160);
                        if (!dci && told.insert("size").second) issue(QStringLiteral("%1 is %2 x %3, not a DCI size").arg(path).arg(w).arg(ht));
                        bool xyz12 = h.csiz == 3;
                        for (const auto& comp : h.components) xyz12 = xyz12 && comp[0] == 11 && comp[1] == 1 && comp[2] == 1;
                        if (!xyz12 && told.insert("xyz").second) issue(QStringLiteral("%1 is not X'Y'Z' 12-bit").arg(path));
                        for (const std::string& rule : checkDciCodestream(cs.data(), cs.size()))
                            if (told.insert(rule).second) issue(QStringLiteral("%1 (frame %2): %3").arg(path).arg(k).arg(QString::fromStdString(rule)));
                    }
                if (stopped) {
                    issue("Stopped");
                    return issues;
                }
            } else if (r.kind == "AuxData") {
                if (r.dataType.compare(QStringLiteral("urn:smpte:ul:060e2b34.04010105.0e090604.00000000"), Qt::CaseInsensitive) != 0) {
                    reading(QFileInfo(dir.filePath(path)).size());  // auxiliary data of a kind Montage does not check
                    continue;
                }
                immersive = true;
                if (!track.iab()) {
                    issue(path + " is not an immersive sound (IAB) track file");
                    continue;
                }
                if (track.editUnits() != track.containerDuration())
                    issue(QStringLiteral("%1 indexes %2 frames of %3").arg(path).arg(track.editUnits()).arg(track.containerDuration()));
                if (track.encrypted()) {
                    reading(QFileInfo(dir.filePath(path)).size());
                    continue;
                }
                // Every frame: within ST 429-18's size, DLC coded, at the composition's rate, inside Application Profile 1.
                std::set<std::string> told;
                auto once = [&](const std::string& key, const QString& what) {
                    if (told.insert(key).second) issue(path + ": " + what);
                };
                const int code = iab::rateCode(uint32_t(r.rate), 1);
                std::vector<uint8_t> frame;
                for (int64_t k = 0; k < track.editUnits() && !stopped; ++k) {
                    if (!track.read(k, 0, frame, nullptr, &err)) {
                        issue(QStringLiteral("%1: %2").arg(path, QString::fromStdString(err)));
                        break;
                    }
                    reading(qint64(frame.size()));
                    if (r.rate > 0 && frame.size() > dcp::IabMxfWriter::maxFrameBytes(r.rate))
                        once("size", QStringLiteral("frame %1 is %2 bytes (ST 429-18 allows %3)").arg(k).arg(frame.size()).arg(dcp::IabMxfWriter::maxFrameBytes(r.rate)));
                    iab::Frame f;
                    std::vector<uint32_t> skipped;
                    if (!iab::readFrame(frame.data(), frame.size(), f, &err, nullptr, &skipped)) {
                        once("read", QStringLiteral("frame %1 cannot be read: %2").arg(k).arg(QString::fromStdString(err)));
                        continue;
                    }
                    if (f.pcm) once("pcm", QStringLiteral("carries PCM sound (a DCP's is DLC coded)"));
                    if (f.rate != code) once("rate", QStringLiteral("its frames are not at the composition's %1 frames a second").arg(r.rate));
                    if (!skipped.empty()) once("elements", QStringLiteral("holds elements Application Profile 1 leaves out (zones, remaps, user data)"));
                    if (f.objects.size() > 118) once("objects", QStringLiteral("has more than 118 objects"));
                    static const std::set<int> profileBed = {0x0, 0x2, 0x4, 0x5, 0x7, 0x8, 0x9, 0xB, 0xC, 0xD};
                    for (const iab::BedChannel& c : f.bed)
                        if (!profileBed.count(c.id)) once("bed", QStringLiteral("its bed has a channel Application Profile 1 does not (ID %1)").arg(c.id));
                }
                if (stopped) {
                    issue("Stopped");
                    return issues;
                }
            } else if (r.kind == "MainSound") {
                soundPath = path;
                soundSealed = track.encrypted();
                soundRate = r.rate;
                soundAsset = track.asset();
                if (track.encrypted()) {
                    reading(QFileInfo(dir.filePath(path)).size());
                    continue;
                }
                const TrackInfo t = probeTrack(file, reading);
                if (stopped) {
                    issue("Stopped");
                    return issues;
                }
                if (!t.ok || t.codec.rfind("pcm_s24", 0) != 0 || (t.sampleRate != 48000 && t.sampleRate != 96000))
                    issue(QStringLiteral("%1 is not 24-bit 48 or 96 kHz sound").arg(path));
            } else if (r.kind == "MainSubtitle" || r.kind == "ClosedCaption" || r.kind == "MainClosedCaption") {
                const bool closed = r.kind != "MainSubtitle";
                reading(QFileInfo(dir.filePath(path)).size());
                if (!track.timedText()) {
                    issue(path + " is not a timed text track file");
                    continue;
                }
                if (r.language.isEmpty()) issue(QStringLiteral("%1 has no language in the composition").arg(path));
                if (!closed && !subtitleLanguages.split(' ', Qt::SkipEmptyParts).contains(r.language))
                    issue(QStringLiteral("%1's language is not in the composition's subtitle languages").arg(path));
                if (track.encrypted()) continue;
                std::vector<uint8_t> xml;
                if (!track.read(0, 0, xml, nullptr, &err)) {
                    issue(QStringLiteral("%1: %2").arg(path, QString::fromStdString(err)));
                    continue;
                }
                std::vector<Caption> subs;
                DcstInfo info;
                if (!parseDcst(std::string(xml.begin(), xml.end()), Rational{r.rate > 0 ? r.rate : 24, 1}, subs, &err, &info)) {
                    issue(QStringLiteral("%1's subtitles cannot be read: %2").arg(path, QString::fromStdString(err)));
                    continue;
                }
                if (bareId(QString::fromStdString(info.id)) == r.id) issue(path + "'s subtitle document has the track file's own id (Bv2.1 asks for its own)");
                // The fonts it loads are in the file, each within 640 KiB.
                const std::string text(xml.begin(), xml.end());
                for (const auto& [resource, stream] : track.resources()) {
                    std::vector<uint8_t> data;
                    if (!track.readStream(stream, data, nullptr, &err)) issue(QStringLiteral("%1: %2").arg(path, QString::fromStdString(err)));
                    else if (data.size() > 655360) issue(QStringLiteral("%1's font is %2 bytes (Bv2.1 allows 640 KiB)").arg(path).arg(data.size()));
                }
                if (text.find("<LoadFont") != std::string::npos && track.resources().empty()) issue(path + " loads a font it does not carry");
                checkCaptions(subs, closed);
            }
        }
        if (!picture) issue(c.path + " has no picture");
        if (immersive && soundPath.isEmpty()) issue(c.path + " has an immersive track but no main sound (it carries the sync signal)");
        if (immersive && !soundPath.isEmpty() && !soundSealed && soundRate > 0) {
            // The sync signal in channel 14 of the first edit units: packets whose CRC holds, naming the sound's own
            // track file and edit unit.
            dcp::TrackFileReader sound;
            std::vector<uint8_t> unit;
            std::string err;
            const size_t perFrame = size_t(48000 / soundRate);
            if (!sound.open(dir.filePath(soundPath).toStdString(), &err) || !sound.read(0, 0, unit, nullptr, &err)) {
                issue(soundPath + " cannot be read for its sync signal");
            } else if (unit.size() != perFrame * 3 * 16) {
                issue(soundPath + " is not the 16 channels an immersive reel's main sound has (ST 429-19)");
            } else {
                bool good = true;
                for (int64_t k = 0; k < std::min<int64_t>(4, sound.editUnits()) && good; ++k) {
                    if (k > 0 && !sound.read(k, 0, unit, nullptr, &err)) {
                        good = false;
                        break;
                    }
                    std::vector<int32_t> sync(perFrame);
                    for (size_t i = 0; i < perFrame; ++i) {
                        const uint8_t* b = &unit[(i * 16 + size_t(dcp::SoundMxfWriter::kSyncChannel)) * 3];
                        sync[i] = int32_t(uint32_t(b[0]) << 8 | uint32_t(b[1]) << 16 | uint32_t(b[2]) << 24) >> 8;
                    }
                    const auto packets = dcp::readFskSync(sync.data(), sync.size());
                    good = !packets.empty();
                    for (const dcp::FskPacket& pk : packets)
                        good = good && pk.crcOk && pk.editUnit == uint32_t(k) &&
                               std::equal(pk.uuid.begin(), pk.uuid.end(), soundAsset.begin() + 4 * pk.subIndex);
                }
                if (!good) issue(soundPath + " has no good sync signal in channel 14 for the immersive track (ST 429-19)");
            }
        }
    }
    if (compositions == 0) issue("The package holds no composition playlist");
    return issues;
}

std::vector<std::string> checkDciCodestream(const uint8_t* d, size_t n) {
    std::vector<std::string> out;
    size_t i = 0;
    auto u8 = [&]() -> int { return i < n ? d[i++] : -1; };
    auto u16 = [&]() -> int {
        if (i + 2 > n) return -1;
        i += 2;
        return d[i - 2] << 8 | d[i - 1];
    };
    auto u32 = [&]() -> int64_t {
        if (i + 4 > n) return -1;
        i += 4;
        return int64_t(d[i - 4]) << 24 | d[i - 3] << 16 | d[i - 2] << 8 | d[i - 1];
    };
    if (u16() != 0xff4f || u16() != 0xff51 || u16() != 47) return {"not a DCI codestream (its first marker is not a 3-component SIZ)"};
    const int rsiz = u16();
    const int64_t width = u32(), height = u32();
    const bool fourK = width > 2048;
    if (rsiz != (fourK ? 4 : 3)) out.push_back(fourK ? "not in the DCI 4K profile" : "not in the DCI 2K profile");
    const int64_t x0 = u32(), y0 = u32(), tw = u32(), th = u32(), tx = u32(), ty = u32();
    if (x0 || y0 || tx || ty || tw != width || th != height) out.push_back("not one tile the size of the picture");
    if (u16() != 3) out.push_back("not three components");
    i += 9;
    int cod = 0, qcd = 0, pocMain = 0, pocAfter = 0;
    bool tlm = false, inMain = true, partsTold = false;
    while (i + 2 <= n) {
        if (d[i] != 0xff) {
            out.push_back("a marker is missing its start");
            break;
        }
        const int marker = d[i + 1];
        i += 2;
        if (marker == 0xd9) break;  // EOC
        if (marker == 0x90) {       // SOT
            if (u16() != 10) {
                out.push_back("a damaged tile part");
                break;
            }
            u16();
            const int64_t length = u32();
            u8();
            const int parts = u8();
            if (parts != (fourK ? 6 : 3) && !partsTold) out.push_back(fourK ? "not 6 tile parts" : "not 3 tile parts"), partsTold = true;
            inMain = false;
            // Straight on to the next tile part.
            if (length < 14) break;
            i = i - 12 + size_t(length);
            continue;
        }
        const int length = u16();
        if (length < 2) {
            out.push_back("a damaged marker");
            break;
        }
        const size_t next = i + size_t(length) - 2;
        if (marker == 0x52) {  // COD
            ++cod;
            const int style = u8(), order = u8(), layers = u16(), mct = u8(), levels = u8(), cbw = u8(), cbh = u8(), modes = u8(), wavelet = u8();
            if (style != 1 || order != 4 || layers != 1 || mct != 1) out.push_back("not CPRL with one layer, precincts and the component transform");
            if (levels != (fourK ? 6 : 5)) out.push_back(fourK ? "not 6 decomposition levels" : "not 5 decomposition levels");
            if (cbw != 3 || cbh != 3) out.push_back("code-blocks not 32 x 32");
            if (modes != 0 || wavelet != 0) out.push_back("not the 9-7 wavelet without coding modes");
            bool precincts = u8() == 0x77;
            for (int k = 0; k < levels; ++k) precincts = precincts && u8() == 0x88;
            if (!precincts) out.push_back("not the DCI precincts");
        } else if (marker == 0x5c) {  // QCD
            ++qcd;
            const int guard = (u8() >> 5) & 7;
            if (guard != (fourK ? 2 : 1)) out.push_back(fourK ? "guard bits not 2 (Bv2.1)" : "guard bits not 1 (Bv2.1)");
        } else if (marker == 0x55) {  // TLM
            tlm = true;
        } else if (marker == 0x5f) {  // POC
            (inMain ? pocMain : pocAfter)++;
        }
        i = next;
    }
    if (cod != 1 || qcd != 1) out.push_back("not one COD and one QCD marker");
    if (pocMain != (fourK ? 1 : 0) || pocAfter) out.push_back(fourK ? "not one progression order change in the main header" : "a progression order change at 2K");
    if (!tlm) out.push_back("no TLM marker (Bv2.1)");
    return out;
}

bool readDcpFrame(const std::string& mxf, int index, std::vector<uint16_t>& xyz, int& width, int& height, std::string* error, const uint8_t* key,
                  int eye) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    dcp::TrackFileReader track;
    std::vector<uint8_t> cs;
    std::string err;
    if (!track.open(mxf, &err) || !track.read(index, eye, cs, key, &err)) return fail(err);
    // OpenJPEG when Montage has it, else FFmpeg's decoder.
    if (openJpegAvailable()) {
        int components = 0, bits = 0;
        if (!decodeJpeg2000(cs.data(), cs.size(), xyz, width, height, components, bits, &err)) return fail(err);
        if (components != 3 || bits != 12) return fail("Frame " + std::to_string(index) + " is not X'Y'Z' 12-bit");
        return true;
    }
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_JPEG2000);
    if (!codec) return fail("No JPEG 2000 decoder");
    AVCodecContext* ctx = avcodec_alloc_context3(codec);
    struct Free {
        AVCodecContext*& c;
        ~Free() { avcodec_free_context(&c); }
    } freer{ctx};
    if (avcodec_open2(ctx, codec, nullptr) < 0) return fail("Cannot decode " + mxf);
    AVPacket* pkt = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    av_new_packet(pkt, int(cs.size()));
    std::memcpy(pkt->data, cs.data(), cs.size());
    const bool got = avcodec_send_packet(ctx, pkt) >= 0 && avcodec_receive_frame(ctx, frame) == 0;
    av_packet_free(&pkt);
    const bool xyzFormat = frame->format == AV_PIX_FMT_XYZ12LE || frame->format == AV_PIX_FMT_XYZ12BE;
    const bool rgbFormat = frame->format == AV_PIX_FMT_RGB48LE || frame->format == AV_PIX_FMT_RGB48BE;
    if (!got || (!xyzFormat && !rgbFormat)) {
        av_frame_free(&frame);
        return fail("Frame " + std::to_string(index) + " is not X'Y'Z' 12-bit");
    }
    width = frame->width, height = frame->height;
    xyz.resize(size_t(width) * size_t(height) * 3);
    const bool le = frame->format == AV_PIX_FMT_XYZ12LE || frame->format == AV_PIX_FMT_RGB48LE;
    for (int y = 0; y < height; ++y) {
        const uint8_t* s = frame->data[0] + ptrdiff_t(y) * frame->linesize[0];
        for (int i = 0; i < width * 3; ++i) {
            const uint16_t v = le ? uint16_t(s[2 * i] | s[2 * i + 1] << 8) : uint16_t(s[2 * i] << 8 | s[2 * i + 1]);
            xyz[size_t(y) * size_t(width) * 3 + size_t(i)] = uint16_t(v >> 4);
        }
    }
    av_frame_free(&frame);
    return true;
}

}  // namespace montage
