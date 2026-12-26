#include "Vector.h"
#include "CameraRaw.h"
#include "Decoder.h"

#include "FieldRecorder.h"
#include "FrameTiming.h"
#include "Exr.h"
#include "Jxl.h"
#include "Av2.h"
#include "CodecSupport.h"
#include "JpegXs.h"
#include "render/DcpMxf.h"
#include "render/ImmersiveTrackFile.h"
#include "render/Jpeg2000.h"
#include "ImageSequence.h"
#include "Pulldown.h"
#include "Mlv.h"
#include "ProResRaw.h"
#include "YcbcrExact.h"
#include "Psd.h"
#include "audio/TimeStretch.h"
#include "core/Ambisonics.h"
#include "core/Cea708.h"
#include "core/FilmCount.h"
#include "media/DpxHeader.h"
#include "core/History.h"
#include "SpatialAudio.h"
#include "core/Expression.h"
#include "core/Interpretation.h"

#include <QColorSpace>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QString>
#include <QtCore/qfloat16.h>
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <limits>
#include <numeric>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/display.h>
#include <libavutil/imgutils.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libavutil/spherical.h>
#include <libavutil/stereo3d.h>
#include <libavutil/timecode.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include "HwAccel.h"
#include "HwVulkan.h"
#include "render/AdaptiveHdr.h"
#include "render/TimeLabels.h"
#include "render/ColorSpace.h"
#include "render/HdrStill.h"
#include "media/GainMap.h"
#include "render/Fdl.h"

namespace montage {

namespace {

// OpenEXR read with the OpenEXR library rather than FFmpeg whenever it is built in: its values are kept as they are
// (FFmpeg's scaler clips them to 0..1), any layer can be shown, and every compression is read.
bool exrByLibrary(const std::string& file, const Interpretation&, ImageSequence* seq) {
    if (!exrAvailable()) return false;
    ImageSequence s;
    const bool sequence = parseImageSequencePath(file, s);
    if (!isExrPath(sequence ? s.pattern : file)) return false;
    if (seq) *seq = s;
    ExrInfo info;
    return readExrInfo(sequence ? imageSequenceFrame(s, s.first) : file, info);
}

// JPEG XL read with libjxl rather than FFmpeg whenever it is built in: float and HDR values, alpha, the file's colour
// and orientation, and an animation's own frame durations, as they are.
bool jxlByLibrary(const std::string& file, ImageSequence* seq) {
    if (!jxlAvailable()) return false;
    ImageSequence s;
    const bool sequence = parseImageSequencePath(file, s);
    if (!isJxlPath(sequence ? s.pattern : file)) return false;
    if (seq) *seq = s;
    return true;
}

// An animation's rate: its ticks' rate over the frames' common duration, else (no common duration that is a rate) its
// frames over its length.
Rational jxlRate(const JxlInfo& i) {
    uint64_t g = 0;
    for (uint32_t d : i.durations) g = std::gcd(g, uint64_t(d));
    if (g > 0 && i.tpsNum > 0) {
        uint64_t num = i.tpsNum, den = uint64_t(i.tpsDen) * g;
        const uint64_t r = std::gcd(num, den);
        num /= r, den /= r;
        if (num <= 1000000 && den <= 1000000 && double(num) / double(den) <= 240) return Rational{int(num), int(den)};
    }
    const double fps = i.seconds() > 0 ? double(i.frames()) / i.seconds() : 25.0;
    const AVRational q = av_d2q(std::clamp(fps, 1.0, 240.0), 1001);
    return Rational{q.num, q.den};
}

std::shared_ptr<const dcp::ImfTrackReader> imfPicture(const std::string& file, int& w, int& h, bool* proresFullRange = nullptr);
bool immersiveSound(const std::string& file, ImmersiveTrackInfo* info = nullptr);

// Keep FFmpeg quiet unless something is actually wrong.
const bool kQuietLogs = [] {
    av_log_set_level(AV_LOG_ERROR);
    return true;
}();

std::string averr(int code) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {0};
    av_strerror(code, buf, sizeof buf);
    return buf;
}

std::string lowerExtension(const std::string& path) {
    std::string ext = path.substr(path.find_last_of('.') == std::string::npos ? path.size() : path.find_last_of('.'));
    for (char& c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
    return ext;
}

// A still that may hold a gain map (its metadata read to find out, so only JPEG and HEIF names): 1 JPEG, 2 HEIF (AVIF,
// HEIC), else 0.
int gainMapKind(const std::string& path) {
    const std::string ext = lowerExtension(path);
    return ext == ".jpg" || ext == ".jpeg" || ext == ".jpe"                       ? 1
           : ext == ".avif" || ext == ".heic" || ext == ".heif" || ext == ".hif" ? 2
                                                                                  : 0;
}

// A HEIF still that Montage reads itself (FFmpeg reads AVIF, but not HEIC or pictures in tiles): HEIC and HEIF by name,
// and AVIF whose picture is a grid.
bool heifByMontage(const std::string& file, HeifStillInfo& info) {
    const std::string ext = lowerExtension(file);
    if (ext != ".heic" && ext != ".heif" && ext != ".hif" && ext != ".avif") return false;
    return readHeifStill(file, info) && (ext != ".avif" || info.grid);
}

bool isStillFormat(const AVFormatContext* fmt) {
    if (!fmt || !fmt->iformat || !fmt->iformat->name) return false;
    std::string n = fmt->iformat->name;
    if (n == "image2" && fmt->url && av_filename_number_test(fmt->url)) return false;  // a numbered sequence plays
    if (n == "image2" || n == "image2pipe") return true;
    // AVIF (the MP4 demuxer's): an avif brand, major or compatible, and none for an image sequence (avis, msf1), which
    // plays.
    if (n.rfind("mov,", 0) == 0) {
        const AVDictionaryEntry* major = av_dict_get(fmt->metadata, "major_brand", nullptr, 0);
        const AVDictionaryEntry* compatible = av_dict_get(fmt->metadata, "compatible_brands", nullptr, 0);
        std::string brands = compatible ? compatible->value : "";
        if (major) brands += major->value;
        bool avif = false, sequence = false;
        for (size_t i = 0; i + 4 <= brands.size(); i += 4) {
            const std::string b = brands.substr(i, 4);
            avif = avif || b == "avif";
            sequence = sequence || b == "avis" || b == "msf1";
        }
        return avif && !sequence;
    }
    return n.size() > 5 && n.compare(n.size() - 5, 5, "_pipe") == 0;
}

int bestVideoStream(AVFormatContext* fmt) {
    int best = -1;
    int64_t bestArea = -1;
    bool bestDefault = false;
    // The largest picture; of equal ones, the default (an AVIF's primary item, not a gain map the same size).
    for (unsigned i = 0; i < fmt->nb_streams; ++i) {
        AVStream* st = fmt->streams[i];
        if (st->codecpar->codec_type != AVMEDIA_TYPE_VIDEO) continue;
        if (st->disposition & AV_DISPOSITION_ATTACHED_PIC) continue;
        int64_t area = int64_t(st->codecpar->width) * st->codecpar->height;
        const bool isDefault = st->disposition & AV_DISPOSITION_DEFAULT;
        if (area > bestArea || (area == bestArea && isDefault && !bestDefault)) {
            bestDefault = isDefault;
            bestArea = area;
            best = int(i);
        }
    }
    return best;
}

// 360° footage: the stream's spherical mapping (MP4 sv3d, Matroska Projection), "equirect" for the whole sphere.
std::string streamProjection(const AVStream* st) {
    const uint8_t* data = nullptr;
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(60, 29, 100)
    const AVPacketSideData* sd = av_packet_side_data_get(st->codecpar->coded_side_data,
                                                         st->codecpar->nb_coded_side_data, AV_PKT_DATA_SPHERICAL);
    if (sd) data = sd->data;
#else
    data = av_stream_get_side_data(st, AV_PKT_DATA_SPHERICAL, nullptr);
#endif
    if (!data) return {};
    const auto* map = reinterpret_cast<const AVSphericalMapping*>(data);
    if (map->projection == AV_SPHERICAL_EQUIRECTANGULAR) return "equirect";
    // VR180: a tile of the sphere a quarter of the way in from each side (0.32 fixed point), the whole height.
    if (map->projection == AV_SPHERICAL_EQUIRECTANGULAR_TILE && map->bound_top == 0 && map->bound_bottom == 0) {
        const double cut = (double(map->bound_left) + double(map->bound_right)) / 4294967296.0;
        if (std::fabs(cut - 0.5) < 0.01) return "vr180";
    }
    return {};
}

// MV-HEVC (Apple's spatial video, Vision Pro and iPhone): two views in one HEVC stream, decoded one at a time by FFmpeg
// 7.1 and later (its multilayer decoding; earlier versions see the first view alone, a flat picture).
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(61, 19, 100)
#define MONTAGE_MULTIVIEW 1
#endif

// An MV-HEVC stream's views: the view ids of its left and right eyes and of its base view (the one decoded unless
// another is asked for), and whether the stream itself says which eye each is.
struct EyeViews {
    int left = 0, right = 0, base = 0;
    bool placed = false;
};

// The views of an open HEVC decoder: each eye's by the stream's 3D reference displays message when it has one, else the
// base view on the left. False for a stream of one view.
bool hevcEyeViews(AVCodecContext* ctx, EyeViews& v) {
#ifdef MONTAGE_MULTIVIEW
    unsigned n = 0;
    if (av_opt_get_array_size(ctx, "view_ids_available", AV_OPT_SEARCH_CHILDREN, &n) < 0 || n < 2) return false;
    std::vector<unsigned> ids(n), pos(n, unsigned(AV_STEREO3D_VIEW_UNSPEC));
    if (av_opt_get_array(ctx, "view_ids_available", AV_OPT_SEARCH_CHILDREN, 0, n, AV_OPT_TYPE_UINT, ids.data()) < 0) return false;
    unsigned np = 0;
    if (av_opt_get_array_size(ctx, "view_pos_available", AV_OPT_SEARCH_CHILDREN, &np) >= 0 && np == n)
        av_opt_get_array(ctx, "view_pos_available", AV_OPT_SEARCH_CHILDREN, 0, n, AV_OPT_TYPE_UINT, pos.data());
    v = {int(ids[0]), int(ids[1]), int(ids[0]), false};
    bool left = false, right = false;
    for (unsigned i = 0; i < n; ++i)
        if (pos[i] == unsigned(AV_STEREO3D_VIEW_LEFT)) v.left = int(ids[i]), left = true;
        else if (pos[i] == unsigned(AV_STEREO3D_VIEW_RIGHT)) v.right = int(ids[i]), right = true;
    v.placed = left && right;
    return v.left != v.right;
#else
    (void)ctx, (void)v;
    return false;
#endif
}

// Whether an HEVC stream holds two views, and which (its parameter sets, read by opening a decoder of one thread, which
// exports them at once: nothing is decoded).
bool multiviewStream(const AVStream* st, EyeViews* views = nullptr) {
#ifdef MONTAGE_MULTIVIEW
    if (st->codecpar->codec_id != AV_CODEC_ID_HEVC) return false;
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_HEVC);
    if (!codec) return false;
    std::unique_ptr<AVCodecContext, void (*)(AVCodecContext*)> ctx(avcodec_alloc_context3(codec), [](AVCodecContext* c) { avcodec_free_context(&c); });
    if (!ctx || avcodec_parameters_to_context(ctx.get(), st->codecpar) < 0) return false;
    ctx->thread_count = 1;
    if (avcodec_open2(ctx.get(), codec, nullptr) < 0) return false;
    EyeViews v;
    if (!hevcEyeViews(ctx.get(), v)) return false;
    if (views) *views = v;
    return true;
#else
    (void)st, (void)views;
    return false;
#endif
}

// Stereoscopic 3D footage: how the stream's stereo metadata (MP4 st3d, Matroska StereoMode)
// packs the eyes, "sbs" or "tb", and whether the right eye comes first. A frame-compatible file (each eye squeezed to
// half the frame, as 3D TV and Blu-ray masters are) is told apart by its eyes' shape; 360° stereo is never squeezed.
std::string streamStereo(const AVStream* st, bool& inverted, bool spherical, EyeViews* views = nullptr) {
    inverted = false;
    const uint8_t* data = nullptr;
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(60, 29, 100)
    const AVPacketSideData* sd = av_packet_side_data_get(st->codecpar->coded_side_data,
                                                         st->codecpar->nb_coded_side_data, AV_PKT_DATA_STEREO3D);
    if (sd) data = sd->data;
#else
    data = av_stream_get_side_data(st, AV_PKT_DATA_STEREO3D, nullptr);
#endif
    if (!data) return {};
    const auto* s3d = reinterpret_cast<const AVStereo3D*>(data);
    inverted = (s3d->flags & AV_STEREO3D_FLAG_INVERT) != 0;
    // The shape as shown (a stored width with non-square pixels is widened by them).
    const AVRational sar = st->sample_aspect_ratio.num > 0 ? st->sample_aspect_ratio : st->codecpar->sample_aspect_ratio;
    const double w = st->codecpar->width * (sar.num > 0 && sar.den > 0 ? av_q2d(sar) : 1.0), h = std::max(1, st->codecpar->height);
    if (s3d->type == AV_STEREO3D_SIDEBYSIDE) return !spherical && w / 2 / h < 1.0 ? "sbs_half" : "sbs";
    if (s3d->type == AV_STEREO3D_TOPBOTTOM) return !spherical && w / (h / 2) > 2.4 ? "tb_half" : "tb";
#ifdef MONTAGE_MULTIVIEW
    // Apple's eyes box (vexu): both eyes, as views of an MV-HEVC stream.
    if (s3d->type == AV_STEREO3D_UNSPEC && s3d->view == AV_STEREO3D_VIEW_PACKED && multiviewStream(st, views)) return "mv";
#endif
    return {};
}

// The stream's stereo layout: its metadata's, else "mv" for an HEVC stream of two views (which may have no eyes box;
// without one, the second view's id 0 is an alpha layer's, not an eye's, unless the stream places the eyes).
std::string detectedStereo(const AVStream* st, bool& inverted, bool spherical, EyeViews* views = nullptr) {
    std::string layout = streamStereo(st, inverted, spherical, views);
    if (EyeViews v; layout.empty() && multiviewStream(st, &v) && (v.placed || v.right != 0)) {
        layout = "mv";
        if (views) *views = v;
    }
    return layout;
}

// The layout a stream is read with (its own, or Interpret Footage's), as the decoder reads it: "mv" said of a stream of
// one view (or by an FFmpeg before 7.1) is a flat picture. An MV-HEVC stream that places its eyes is not reversed again
// by its eyes box.
std::string readStereo(const AVStream* st, const Interpretation& in, bool& inverted, bool spherical, EyeViews* views = nullptr) {
    EyeViews v;
    const std::string detected = detectedStereo(st, inverted, spherical, &v);
    std::string layout = stereoLayout(detected, in);
    if (layout == "mv" && detected != "mv" && !multiviewStream(st, &v)) layout.clear();
    if (layout == "mv" && v.placed) inverted = false;
    if (views) *views = v;
    return layout;
}

// One eye's size as shown, from the frame's.
void stereoEyeSize(const std::string& layout, int& w, int& h) {
    if (layout == "sbs") w = std::max(1, w / 2);
    else if (layout == "tb") h = std::max(1, h / 2);
}

// How the file asks for its frames to be turned to stand upright (its display matrix): mirrored left to right first,
// then turned clockwise.
struct Turn {
    int degrees = 0;  // 0, 90, 180, 270
    bool mirrored = false;
};
Turn streamTurn(const AVStream* st, const Interpretation& in) {
    const uint8_t* data = nullptr;
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(60, 29, 100)
    const AVPacketSideData* sd = av_packet_side_data_get(st->codecpar->coded_side_data,
                                                         st->codecpar->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);
    if (sd) data = sd->data;
#else
    data = av_stream_get_side_data(st, AV_PKT_DATA_DISPLAYMATRIX, nullptr);
#endif
    Turn t;
    if (!data) return t;
    int32_t m[9];
    std::memcpy(m, data, sizeof m);
    // A step right in the file is a step of (m[0], m[1]) as shown, a step down one of (m[3], m[4]).
    t.mirrored = double(m[0]) * m[4] - double(m[1]) * m[3] < 0;
    if (t.mirrored && in.orientation == "turned") {
        // Turned alone, by the angle FFmpeg gives the matrix, mirrored as it is.
        const double angle = -av_display_rotation_get(m);
        return {std::isnan(angle) ? 0 : ((int(std::lround(angle / 90.0)) % 4) + 4) % 4 * 90, false};
    }
    const double x = t.mirrored ? -double(m[0]) : double(m[0]), y = t.mirrored ? -double(m[1]) : double(m[1]);
    if (x == 0 && y == 0) return {};
    t.degrees = ((int(std::lround(std::atan2(y, x) * 180 / M_PI / 90.0)) % 4) + 4) % 4 * 90;
    return t;
}

double fileOrigin(const AVFormatContext* fmt) {
    return fmt->start_time == AV_NOPTS_VALUE ? 0.0 : double(fmt->start_time) / AV_TIME_BASE;
}

AVPixelFormat dejpeg(AVPixelFormat f, bool& fullRange) {
    switch (f) {
        case AV_PIX_FMT_YUVJ420P: fullRange = true; return AV_PIX_FMT_YUV420P;
        case AV_PIX_FMT_YUVJ422P: fullRange = true; return AV_PIX_FMT_YUV422P;
        case AV_PIX_FMT_YUVJ444P: fullRange = true; return AV_PIX_FMT_YUV444P;
        case AV_PIX_FMT_YUVJ440P: fullRange = true; return AV_PIX_FMT_YUV440P;
        default: return f;
    }
}


// A Magic Lantern recording's frame rate (23976/1000, as the camera writes it, is 24000/1001 as the rest of the
// project names it, so frame k starts exactly where the sequence asks for it).
Rational mlvFrameRate(const MlvInfo& mi) {
    const double fps = double(mi.fpsNum) / mi.fpsDen;
    const double whole = std::round(fps * 1.001);
    return std::fabs(fps - whole / 1.001) < 0.002 && std::fabs(fps - whole) > 0.01 ? Rational{int(whole) * 1000, 1001} : Rational{mi.fpsNum, mi.fpsDen};
}

}  // namespace

// ---------------------------------------------------------------------------
// Probe

int openMediaInput(AVFormatContext** fmt, const std::string& decorated) {
    // An interpretation (core/Interpretation.h) changes how frames are read, not which file is opened.
    const std::string path = uninterpretedPath(decorated);
    ImageSequence seq;
    if (parseImageSequencePath(path, seq)) {
        // A numbered image sequence: FFmpeg's image2 reader from its first number at its frame rate.
        AVDictionary* o = nullptr;
        av_dict_set_int(&o, "start_number", seq.first, 0);
        av_dict_set(&o, "framerate", (std::to_string(seq.fps.num) + "/" + std::to_string(seq.fps.den)).c_str(), 0);
        av_dict_set(&o, "pattern_type", "sequence", 0);
        const int rc = avformat_open_input(fmt, seq.pattern.c_str(), av_find_input_format("image2"), &o);
        av_dict_free(&o);
        return rc;
    }
    const int rc = avformat_open_input(fmt, path.c_str(), nullptr, nullptr);
    // FFmpeg 9.1 claims a JPEG with a Multi-Picture Format or gain-map segment (a camera's preview, an HDR still) as
    // two pictures at 25 frames a second; Montage reads the gain map itself, so such a JPEG opens as the one still it
    // is, as earlier FFmpeg opened it.
    if (rc >= 0 && *fmt && (*fmt)->iformat && (*fmt)->iformat->name && std::strcmp((*fmt)->iformat->name, "jpeg_mpf") == 0) {
        if (const AVInputFormat* still = av_find_input_format("jpeg_pipe")) {
            avformat_close_input(fmt);
            return avformat_open_input(fmt, path.c_str(), still, nullptr);
        }
    }
    return rc;
}

namespace {

// The colour space an ICC profile names ("" for one of no space Montage reads differently: an sRGB profile reads as
// the Rec.709 default).
std::string iccProfileSpace(const uint8_t* data, size_t size) {
    const QColorSpace cs = QColorSpace::fromIccProfile(QByteArray(reinterpret_cast<const char*>(data), int(size)));
    if (cs.isValid() && cs.primaries() == QColorSpace::Primaries::AdobeRgb) return "adobergb";
    if (cs.isValid() && cs.primaries() == QColorSpace::Primaries::DciP3D65) return "p3d65";
    return {};
}

// The colour space the ICC profile a file states for a stream names: MOV and MP4's colr box of type prof, an AVIF's
// colour property, as FFmpeg's probe reads them ("" without one).
std::string streamIccColorSpace(const AVStream* st) {
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(60, 29, 100)
    if (const AVPacketSideData* sd = av_packet_side_data_get(st->codecpar->coded_side_data, st->codecpar->nb_coded_side_data, AV_PKT_DATA_ICC_PROFILE))
        return iccProfileSpace(sd->data, sd->size);
#else
    size_t size = 0;
    if (const uint8_t* d = av_stream_get_side_data(st, AV_PKT_DATA_ICC_PROFILE, &size)) return iccProfileSpace(d, size);
#endif
    return {};
}

// The colour space an ICC profile attached to a Matroska file names: an attachment of the ICC profile's media type,
// as Montage writes for Adobe RGB ("" without one).
std::string attachedIccColorSpace(const AVFormatContext* fmt) {
    for (unsigned i = 0; i < fmt->nb_streams; ++i) {
        const AVStream* st = fmt->streams[i];
        const AVDictionaryEntry* mime = av_dict_get(st->metadata, "mimetype", nullptr, 0);
        if (st->codecpar->codec_type == AVMEDIA_TYPE_ATTACHMENT && mime && std::strcmp(mime->value, "application/vnd.iccprofile") == 0 &&
            st->codecpar->extradata && st->codecpar->extradata_size > 0)
            return iccProfileSpace(st->codecpar->extradata, size_t(st->codecpar->extradata_size));
    }
    return {};
}

// The colour space a still image's embedded ICC profile names, for images whose tags name none ("" when it has no
// profile, or one of no space Montage reads differently: an sRGB profile reads as the Rec.709 default).
std::string iccColorSpace(const std::string& path) {
    AVFormatContext* fmt = nullptr;
    if (openMediaInput(&fmt, path) < 0) return {};
    std::string out;
    AVCodecContext* dec = nullptr;
    AVPacket* pkt = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    const AVCodec* codec = nullptr;
    const int v = avformat_find_stream_info(fmt, nullptr) >= 0 ? av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0) : -1;
    if (v >= 0 && codec && pkt && frame && (dec = avcodec_alloc_context3(codec)) &&
        avcodec_parameters_to_context(dec, fmt->streams[v]->codecpar) >= 0 && avcodec_open2(dec, codec, nullptr) >= 0) {
        bool got = false;
        for (int packets = 0; !got && packets < 16 && av_read_frame(fmt, pkt) >= 0; ++packets) {
            if (pkt->stream_index == v && avcodec_send_packet(dec, pkt) >= 0) got = avcodec_receive_frame(dec, frame) == 0;
            av_packet_unref(pkt);
        }
        if (!got && avcodec_send_packet(dec, nullptr) >= 0) got = avcodec_receive_frame(dec, frame) == 0;
        if (got)
            if (const AVFrameSideData* sd = av_frame_get_side_data(frame, AV_FRAME_DATA_ICC_PROFILE)) out = iccProfileSpace(sd->data, sd->size);
    }
    av_frame_free(&frame);
    av_packet_free(&pkt);
    avcodec_free_context(&dec);
    avformat_close_input(&fmt);
    return out;
}

}  // namespace

bool readEmbeddedCaptions(const std::string& path, Rational fps, std::vector<Caption>& out, const std::function<void(double)>& progress,
                          const std::atomic<bool>* cancel, std::string* error, CaptionStandard standard) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    AVFormatContext* fmt = nullptr;
    int rc = openMediaInput(&fmt, path);
    if (rc < 0) return fail("Cannot open " + path + ": " + averr(rc));
    std::unique_ptr<AVFormatContext, void (*)(AVFormatContext*)> fmtGuard(fmt, [](AVFormatContext* f) { avformat_close_input(&f); });
    if ((rc = avformat_find_stream_info(fmt, nullptr)) < 0) return fail(averr(rc));
    const int stream = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (stream < 0) return fail("No video stream");
    AVStream* st = fmt->streams[stream];
    const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) return fail("No decoder for the video");
    std::unique_ptr<AVCodecContext, void (*)(AVCodecContext*)> ctx(avcodec_alloc_context3(codec), [](AVCodecContext* c) { avcodec_free_context(&c); });
    avcodec_parameters_to_context(ctx.get(), st->codecpar);
    ctx->thread_count = std::clamp(int(std::thread::hardware_concurrency()), 1, 8);
    if ((rc = avcodec_open2(ctx.get(), codec, nullptr)) < 0) return fail("Cannot open the video decoder: " + averr(rc));
    std::unique_ptr<AVPacket, void (*)(AVPacket*)> pkt(av_packet_alloc(), [](AVPacket* p) { av_packet_free(&p); });
    std::unique_ptr<AVFrame, void (*)(AVFrame*)> frame(av_frame_alloc(), [](AVFrame* f) { av_frame_free(&f); });
    const double tb = av_q2d(st->time_base);
    const int64_t start = st->start_time != AV_NOPTS_VALUE ? st->start_time : 0;
    const double duration = fmt->duration > 0 ? double(fmt->duration) / AV_TIME_BASE : 0;
    std::vector<std::pair<double, uint16_t>> pairs;
    std::vector<std::pair<double, CcTriplet>> dtvcc;  // CTA-708's entries
    auto take = [&] {
        while (avcodec_receive_frame(ctx.get(), frame.get()) >= 0) {
            const int64_t pts = frame->best_effort_timestamp != AV_NOPTS_VALUE ? frame->best_effort_timestamp : frame->pts;
            const double t = pts == AV_NOPTS_VALUE ? 0 : double(pts - start) * tb;
            if (const AVFrameSideData* sd = av_frame_get_side_data(frame.get(), AV_FRAME_DATA_A53_CC)) {
                int k = 0;  // field-1 pairs in this frame, a 29.97th of a second apart
                for (size_t i = 0; i + 2 < size_t(sd->size); i += 3) {
                    const uint8_t head = sd->data[i];
                    if ((head & 0x03) >= 2) dtvcc.push_back({t, {head, sd->data[i + 1], sd->data[i + 2]}});
                    if (!(head & 0x04) || (head & 0x03) != 0) continue;  // not valid, or not field 1 (CC1/CC2)
                    pairs.push_back({t + double(k++) * 1001.0 / 30000.0, uint16_t((sd->data[i + 1] << 8) | sd->data[i + 2])});
                }
            }
            av_frame_unref(frame.get());
        }
    };
    int64_t packets = 0;
    while (av_read_frame(fmt, pkt.get()) >= 0) {
        if (pkt->stream_index == stream) {
            if ((++packets & 31) == 0) {
                if (cancel && cancel->load()) return fail("Cancelled");
                if (progress && duration > 0 && pkt->pts != AV_NOPTS_VALUE) progress(std::clamp(double(pkt->pts - start) * tb / duration, 0.0, 1.0));
            }
            if (avcodec_send_packet(ctx.get(), pkt.get()) >= 0) take();
        }
        av_packet_unref(pkt.get());
    }
    avcodec_send_packet(ctx.get(), nullptr);
    take();
    std::stable_sort(pairs.begin(), pairs.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::stable_sort(dtvcc.begin(), dtvcc.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    // A conformed video's captions keep to its frames.
    if (Interpretation in; parseInterpretation(path, in) && in.conformed()) {
        for (auto& pair : pairs) pair.first /= in.timeScale();
        for (auto& entry : dtvcc) entry.first /= in.timeScale();
    }
    std::string err;
    const bool any = std::any_of(pairs.begin(), pairs.end(), [](const auto& p) { return (p.second & 0x7f7f) != 0; });
    if (standard != CaptionStandard::Cea608 && !dtvcc.empty()) {
        // Auto: 708's pop-on captions, but roll-up and paint-on from the 608, which reads them better.
        std::vector<Caption> from708;
        bool painted = false;
        if (captionsFrom708(dtvcc, fps, from708, &err, &painted) && (standard == CaptionStandard::Cea708 || !painted || !any)) {
            out = std::move(from708);
            return true;
        }
    }
    if (standard == CaptionStandard::Cea708) return fail("The video carries no CTA-708 captions");
    if (!any) return fail("The video carries no CEA-608 captions");
    if (!captionsFrom608(pairs, fps, out, &err)) return fail("The video's CEA-608 data holds no captions");
    return true;
}

void copyProbedFacts(MediaItem& to, const MediaItem& from, bool length) {
    to.width = from.width, to.height = from.height, to.fps = from.fps;
    to.hasVideo = from.hasVideo, to.hasAudio = from.hasAudio;
    to.sampleRate = from.sampleRate, to.channels = from.channels, to.audioStreams = from.audioStreams;
    to.videoCodec = from.videoCodec, to.audioCodec = from.audioCodec;
    to.stereo = from.stereo;
    to.slowestFps = from.slowestFps, to.fastestFps = from.fastestFps, to.frameLead = from.frameLead;
    if (length) to.duration = from.duration;
}

bool sameProbedFacts(const MediaItem& a, const MediaItem& b, bool length) {
    MediaItem x = a;
    copyProbedFacts(x, b, length);
    return x == a;
}

bool multiviewDecoding() {
#ifdef MONTAGE_MULTIVIEW
    return true;
#else
    return false;
#endif
}

void keepReading(MediaItem& now, const MediaItem& was, const HeaderFacts& header) {
    constexpr double kSame = 0.001;
    if (header.duration > 0 && std::fabs(was.duration - header.duration) < kSame) now.duration = was.duration;
    if (now.videoCodec != was.videoCodec || now.width != was.width || now.height != was.height || !was.fps.valid() || !now.fps.valid()) return;
    const bool headers = was.frameLead == 0 && was.fastestFps <= 0;  // (read without a look at its frames' times, or no different)
    if (headers && header.fps.valid() && (was.fps == header.fps || now.fastestFps > 0)) {
        now.fps = was.fps;
        now.slowestFps = now.fastestFps = now.frameLead = 0;
    } else if (std::fabs(now.fps.toDouble() / was.fps.toDouble() - 1) < 0.002) {
        now.fps = was.fps;  // (29.97 or 30, of frames that wander: a longer look may say the other)
    }
}

bool probeMedia(const std::string& path, MediaItem& out, std::string* error, HeaderFacts* header) {
    if (header) *header = {};
    Interpretation in;
    parseInterpretation(path, in);
    const std::string file = uninterpretedPath(path);
    if (isVectorPath(file)) {
        VectorInfo vi;
        if (!openVector(file, vi, error)) return false;
        MediaItem m = out;
        m.path = path;
        if (m.name.empty()) m.name = file.substr(file.find_last_of("/\\") + 1);
        m.hasVideo = true;
        m.hasAudio = false;
        m.width = vi.width;
        m.height = vi.height;
        m.videoCodec = vi.animated ? "lottie" : "svg";
        if (vi.animated) {
            m.kind = MediaKind::Video;
            m.duration = vi.duration;
            const double f = vi.fps;
            m.fps = std::fabs(f - std::round(f)) < 1e-3 ? Rational{int(std::lround(f)), 1} : Rational{int(std::lround(f * 1001)), 1001};
        } else {
            m.kind = MediaKind::Image;
            m.duration = 0;
        }
        out = m;
        return true;
    }
    {
        std::string file = uninterpretedPath(path);
        int layer = -1;  // (the merged picture)
        if (parsePsdLayerPath(path, file, layer) || isLargeDocument(file)) {
            PsdInfo info;
            if (!readPsdInfo(file, info, error)) return false;
            if (layer >= int(info.layers.size())) {
                if (error) *error = "The Photoshop file has no layer " + std::to_string(layer);
                return false;
            }
            MediaItem m = out;
            m.path = path;
            if (m.name.empty()) m.name = layer < 0 ? file.substr(file.find_last_of("/\\") + 1) : info.layers[size_t(layer)].name;
            m.kind = MediaKind::Image;
            m.hasVideo = true;
            m.hasAudio = false;
            m.width = info.width;
            m.height = info.height;
            m.duration = 0;
            m.videoCodec = "psd";
            out = m;
            return true;
        }
    }
    // (its merged picture is FFmpeg's to read, which says nothing useful of one too large for it)
    if (isPsdFile(file) && !psdSizeReadable(file, error)) return false;
    // Magic Lantern Video: its RAW frames developed here (ACEScct, as ProRes RAW), and its PCM sound.
    if (isMlvPath(file)) {
        MlvInfo mi;
        if (!readMlvInfo(file, mi, error)) return false;
        MediaItem m = out;
        m.path = path;
        if (m.name.empty()) m.name = file.substr(file.find_last_of("/\\") + 1);
        m.kind = MediaKind::Video;
        m.hasVideo = true;
        mlvPictureSize(mi, false, m.width, m.height);
        const double par = in.par > 0 ? in.par : mi.pixelAspect;  // (anamorphic modes stretched as recorded)
        if (par != 1) m.width = int(std::lround(double(m.width) * par));
        m.fps = mlvFrameRate(mi);
        const double fileFps = m.fps.toDouble();
        if (in.conformed()) m.fps = in.fps;
        m.duration = mi.frames / fileFps / in.timeScale();
        m.videoCodec = "mlv";
        m.colorSpace = "acescct";
        m.hasAudio = mi.hasAudio;
        if (mi.hasAudio) {
            m.audioCodec = mi.bitsPerSample == 24 ? "pcm_s24le" : "pcm_s16le";
            m.sampleRate = mi.sampleRate;
            m.channels = mi.channels;
        }
        if (m.created.empty()) m.created = mi.created;
        if (!mi.camera.empty() && !m.metadata.count("camera")) m.metadata["camera"] = mi.camera;
        if (!mi.lens.empty() && !m.metadata.count("lens")) m.metadata["lens"] = mi.lens;
        if (mi.iso > 0 && !m.metadata.count("iso")) m.metadata["iso"] = std::to_string(mi.iso);
        // (what was done to the frames: dual ISO merged, compression undone, focus pixels filled from which map)
        if (mi.dualIso) m.metadata["dual_iso"] = mi.secondIso > 0 ? std::to_string(mi.iso) + "/" + std::to_string(mi.secondIso) : "yes";
        if (mi.lzma || mi.delta) m.metadata["compression"] = mi.lzma && mi.delta ? "LZMA, delta" : mi.lzma ? "LZMA" : "delta";
        if (!mi.focusPixelMap.empty()) m.metadata["focus_pixel_map"] = mi.focusPixelMap.substr(mi.focusPixelMap.find_last_of("/\\") + 1);
        out = m;
        return true;
    }
    // OpenEXR in a compression FFmpeg doesn't read (HTJ2K, zstd), or one layer of it: read with OpenEXR.
    if (ImageSequence seq; exrByLibrary(file, in, &seq)) {
        const bool sequence = isImageSequencePath(file);
        ExrInfo info;
        if (!readExrInfo(sequence ? imageSequenceFrame(seq, seq.first) : file, info, error)) return false;
        MediaItem m = out;
        m.path = path;
        if (m.name.empty()) m.name = sequence ? imageSequenceName(seq) : file.substr(file.find_last_of("/\\") + 1);
        m.kind = sequence ? MediaKind::Video : MediaKind::Image;
        m.hasVideo = true;
        m.hasAudio = false;
        const double par = in.par > 0 ? in.par : info.pixelAspect;
        m.width = std::max(1, int(std::lround(info.width * (par > 0 ? par : 1.0))));
        m.height = info.height;
        m.fps = sequence ? seq.fps : m.fps;
        m.duration = sequence ? seq.frames() / seq.fps.toDouble() : 0;
        m.videoCodec = "exr";
        if (const ColorSpace* cs = colorSpaceForInteropId(readExrColorInteropId(sequence ? imageSequenceFrame(seq, seq.first) : file))) m.colorSpace = cs->id;
        out = m;
        return true;
    }
    // JPEG XL read with libjxl: a still, a numbered run or an animation, in its own colour.
    if (ImageSequence seq; jxlByLibrary(file, &seq)) {
        const bool sequence = isImageSequencePath(file);
        JxlInfo info;
        if (!readJxlInfo(sequence ? imageSequenceFrame(seq, seq.first) : file, info, error)) return false;
        MediaItem m = out;
        m.path = path;
        if (m.name.empty()) m.name = sequence ? imageSequenceName(seq) : file.substr(file.find_last_of("/\\") + 1);
        const bool moving = sequence || info.animated;
        m.kind = moving ? MediaKind::Video : MediaKind::Image;
        m.hasVideo = true;
        m.hasAudio = false;
        m.width = std::max(1, int(std::lround(info.width * (in.par > 0 ? in.par : 1.0))));
        m.height = info.height;
        if (sequence) {
            m.fps = seq.fps;
            m.duration = seq.frames() / seq.fps.toDouble();
        } else if (info.animated) {
            m.fps = jxlRate(info);
            m.duration = info.seconds() / in.timeScale();
        } else {
            m.duration = 0;
        }
        m.videoCodec = "jxl";
        m.colorSpace = info.colorSpace;
        // An HDR picture's intensity target is the most light it holds (libjxl's default for PQ, 10,000 nits, says nothing).
        if (const ColorSpace* cs = findColorSpace(info.colorSpace); cs && cs->hdr() && info.intensityTarget > 0 && info.intensityTarget < 10000)
            m.maxCll = info.intensityTarget;
        out = m;
        return true;
    }
    // IMF immersive sound (IAB, MGA with S-ADM, ADM): each channel a speaker of its bed or one of its objects.
    if (ImmersiveTrackInfo ii; immersiveSound(file, &ii)) {
        MediaItem m = out;
        m.path = path;
        if (m.name.empty()) m.name = file.substr(file.find_last_of("/\\") + 1);
        m.kind = MediaKind::Audio;
        m.hasVideo = false;
        m.hasAudio = true;
        m.audioCodec = "pcm_s24le";
        m.sampleRate = ii.sampleRate;
        m.channels = ii.channels;
        m.duration = double(ii.samples) / ii.sampleRate;
        out = m;
        return true;
    }
    // AV2 (media/Av2.h), its pictures read with dav2d: an IVF or bare OBU stream, or an MP4 whose sound and tags are read
    // as any other's (FFmpeg has no AV2, so its picture's facts come from the stream).
    static thread_local bool av2Probing = false;
    if (const Av2Container ac = av2Available() && !av2Probing ? av2Container(file) : Av2Container::None; ac != Av2Container::None) {
        Av2Info ai;
        if (!readAv2Info(file, ai, error)) return false;
        MediaItem m = out;
        if (ac == Av2Container::Mp4) {
            av2Probing = true;
            MediaItem viaContainer = out;
            if (probeMedia(path, viaContainer, nullptr)) m = viaContainer;
            av2Probing = false;
        }
        m.path = path;
        if (m.name.empty()) m.name = file.substr(file.find_last_of("/\\") + 1);
        m.kind = MediaKind::Video;
        m.hasVideo = true;
        if (ac != Av2Container::Mp4) m.hasAudio = false;
        m.width = std::max(1, int(std::lround(ai.width * (in.par > 0 ? in.par : 1.0))));  // (as the decoder hands it out)
        m.height = ai.height;
        m.fps = Rational{ai.fpsNum, ai.fpsDen};
        m.duration = ai.seconds() / in.timeScale();
        m.videoCodec = "av2";
        m.colorSpace = ai.colorSpace;
        m.maxCll = ai.maxCll;
        m.maxFall = ai.maxFall;
        out = m;
        return true;
    }
    // JPEG XS (media/JpegXs.h), its pictures read with SVT-JPEG-XS: raw codestreams, or an MXF (ST 2124) whose sound is
    // read as any other MXF's (FFmpeg has no JPEG XS, so its picture's facts come from the codestream and descriptor).
    static thread_local bool jxsProbing = false;
    if (const JxsContainer jc = jpegXsAvailable() && !jxsProbing ? jxsContainer(file) : JxsContainer::None; jc != JxsContainer::None) {
        JxsFileInfo ji;
        if (!readJxsFileInfo(file, ji, error)) return false;
        MediaItem m = out;
        if (jc == JxsContainer::Mxf) {
            jxsProbing = true;
            MediaItem viaContainer = out;
            if (probeMedia(path, viaContainer, nullptr)) m = viaContainer;
            jxsProbing = false;
        }
        m.path = path;
        if (m.name.empty()) m.name = file.substr(file.find_last_of("/\\") + 1);
        // (one codestream alone is a still, as the decoder plays it)
        const bool still = jc == JxsContainer::Codestream && ji.frames == 1;
        m.kind = still ? MediaKind::Image : MediaKind::Video;
        m.hasVideo = true;
        if (jc != JxsContainer::Mxf || ji.soundTracks == 0) m.hasAudio = false;
        m.width = std::max(1, int(std::lround(ji.header.width * (in.par > 0 ? in.par : 1.0))));
        m.height = ji.header.height;
        if (!still) m.fps = Rational{ji.fpsNum, ji.fpsDen};
        m.duration = still ? 0 : ji.seconds() / in.timeScale();
        m.videoCodec = "jpegxs";
        m.colorSpace = ji.colorSpace;
        out = m;
        return true;
    }
    // An IMF archival master's pictures (Application #5: ACES image containers, which FFmpeg does not read), in ACES 2065-1.
    if (file.size() >= 4 && exrAvailable() && QString::fromStdString(file.substr(file.size() - 4)).compare(".mxf", Qt::CaseInsensitive) == 0) {
        int w = 0, h = 0;
        if (const auto reader = imfPicture(file, w, h); reader && reader->imfAces()) {
            MediaItem m = out;
            m.path = path;
            if (m.name.empty()) m.name = file.substr(file.find_last_of("/\\") + 1);
            m.kind = MediaKind::Video;
            m.hasVideo = true;
            m.hasAudio = false;
            m.width = w;
            m.height = h;
            const dcp::EditRate r = reader->rate();
            m.fps = Rational{int(r.num), int(r.den)};
            m.duration = double(reader->frames()) / r.value();
            m.videoCodec = "exr";
            m.colorSpace = "aces2065-1";
            out = m;
            return true;
        }
    }
    // A CinemaDNG run: numbered camera RAW frames, played as a video at the run's rate.
    if (ImageSequence seq; rawAvailable() && parseImageSequencePath(file, seq) && isRawPath(seq.pattern)) {
        RawInfo ri;
        if (!probeRaw(imageSequenceFrame(seq, seq.first), ri, error)) return false;
        MediaItem m = out;
        m.path = path;
        if (m.name.empty()) m.name = imageSequenceName(seq);
        m.kind = MediaKind::Video;
        m.hasVideo = true;
        m.hasAudio = false;
        m.width = ri.width;
        m.height = ri.height;
        m.fps = seq.fps;
        m.duration = seq.frames() / seq.fps.toDouble();
        m.videoCodec = "dng";
        if (!ri.camera.empty() && !m.metadata.count("camera")) m.metadata["camera"] = ri.camera;
        out = m;
        return true;
    }
    if (rawAvailable() && isRawPath(file)) {
        RawInfo ri;
        if (!probeRaw(file, ri, error)) return false;
        MediaItem m = out;
        m.path = path;
        if (m.name.empty()) m.name = file.substr(file.find_last_of("/\\") + 1);
        m.kind = MediaKind::Image;
        m.hasVideo = true;
        m.hasAudio = false;
        m.width = ri.width;
        m.height = ri.height;
        m.duration = 0;
        m.videoCodec = "raw";
        if (!ri.camera.empty() && !m.metadata.count("camera")) m.metadata["camera"] = ri.camera;
        out = m;
        return true;
    }
    // A HEIF still FFmpeg does not read: its size, colour and light levels from its meta box, and its gain map as for
    // AVIF.
    if (HeifStillInfo hi; heifByMontage(file, hi)) {
        MediaItem m = out;
        m.path = path;
        if (m.name.empty()) m.name = file.substr(file.find_last_of("/\\") + 1);
        m.kind = MediaKind::Image;
        m.hasVideo = true;
        m.hasAudio = false;
        m.width = hi.width;
        m.height = hi.height;
        m.duration = 0;
        m.videoCodec = hi.codec;
        const char* pri = av_color_primaries_name(AVColorPrimaries(hi.primaries));
        const char* trc = av_color_transfer_name(AVColorTransferCharacteristic(hi.transfer));
        m.colorSpace = colorSpaceFromTags(pri ? pri : "", trc ? trc : "");
        if (m.colorSpace == "rec709") m.colorSpace.clear();
        if (hi.adobeRgb) m.colorSpace = "adobergb";  // (its profile says: no code point names Adobe RGB)
        m.maxCll = hi.maxCll;
        m.maxFall = hi.maxFall;
        if (hi.gainMap) {
            m.gainMap = true;
            if (in.empty()) m.path = gainMapPath(path, true), in.gainMap = true;
            if (in.gainMap) m.colorSpace = "rec2100pq", m.maxCll = hi.hdrMaxCll, m.maxFall = hi.hdrMaxFall, m.width = hi.hdrWidth, m.height = hi.hdrHeight;
        }
        out = m;
        return true;
    }
    AVFormatContext* fmt = nullptr;
    int rc = openMediaInput(&fmt, path);
    if (rc < 0) {
        if (error) *error = "Cannot open " + mediaFileOnDisk(path) + ": " + averr(rc);
        return false;
    }
    rc = avformat_find_stream_info(fmt, nullptr);
    if (rc < 0) {
        if (error) *error = "Cannot read stream info: " + averr(rc);
        avformat_close_input(&fmt);
        return false;
    }
    MediaItem m = out;
    m.path = path;
    // Not std::filesystem: on Windows it would read the UTF-8 path in the ANSI code page.
    if (m.name.empty()) m.name = file.substr(file.find_last_of("/\\") + 1);
    int v = bestVideoStream(fmt);
    int a = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    m.hasVideo = v >= 0;
    m.hasAudio = a >= 0;
    if (!m.hasVideo && !m.hasAudio) {
        if (error) *error = "No audio or video streams in " + path;
        avformat_close_input(&fmt);
        return false;
    }
    double dur = fmt->duration > 0 ? double(fmt->duration) / AV_TIME_BASE : 0.0;
    HeaderFacts says;
    says.duration = dur;
    for (const int s : {v, a})
        if (s >= 0 && says.duration <= 0 && fmt->streams[s]->duration > 0) says.duration = double(fmt->streams[s]->duration) * av_q2d(fmt->streams[s]->time_base);
    says.duration /= in.timeScale();
    // When and on what it was recorded, from the container's tags (or a stream's).
    auto tag = [&](const char* key) -> std::string {
        if (const AVDictionaryEntry* e = av_dict_get(fmt->metadata, key, nullptr, 0)) return e->value;
        for (unsigned i = 0; i < fmt->nb_streams; ++i)
            if (const AVDictionaryEntry* e = av_dict_get(fmt->streams[i]->metadata, key, nullptr, 0)) return e->value;
        return {};
    };
    if (m.created.empty()) {
        m.created = tag("com.apple.quicktime.creationdate");
        if (m.created.empty()) m.created = tag("creation_time");
        if (m.created.empty()) m.created = tag("date");
    }
    if (!m.metadata.count("device")) {
        std::string make = tag("com.apple.quicktime.make"), model = tag("com.apple.quicktime.model");
        if (make.empty()) make = tag("make");
        if (model.empty()) model = tag("model");
        std::string device = model.rfind(make, 0) == 0 ? model : make + (make.empty() || model.empty() ? "" : " ") + model;
        if (!device.empty()) m.metadata["device"] = device;
    }
    if (m.hasVideo) {
        AVStream* st = fmt->streams[v];
        const AVCodecDescriptor* d = avcodec_descriptor_get(st->codecpar->codec_id);
        m.videoCodec = d ? d->name : "unknown";
        const char* pri = av_color_primaries_name(st->codecpar->color_primaries);
        const char* trc = av_color_transfer_name(st->codecpar->color_trc);
        m.colorSpace = colorSpaceFromTags(pri ? pri : "", trc ? trc : "");
        if (const std::string proj = streamProjection(st); !proj.empty()) m.projection = proj;
        // Primaries that are not tagged: the ICC profile the file states for the stream may say (Adobe RGB has no tag
        // of its own; video in MOV and MP4 carries the profile in the stream's colr box).
        if (st->codecpar->color_primaries == AVCOL_PRI_UNSPECIFIED)
            if (const std::string icc = streamIccColorSpace(st); !icc.empty()) m.colorSpace = icc;
        // (Matroska's, attached to the file)
        if (st->codecpar->color_primaries == AVCOL_PRI_UNSPECIFIED)
            if (const std::string icc = attachedIccColorSpace(fmt); !icc.empty()) m.colorSpace = icc;
        // (an AVIF's, where this FFmpeg's probe does not hand on the picture's colour property: read from its meta box)
        if (HeifStillInfo hi; st->codecpar->color_primaries == AVCOL_PRI_UNSPECIFIED && lowerExtension(file) == ".avif" && readHeifStill(file, hi) &&
                              hi.adobeRgb)
            m.colorSpace = "adobergb";
        // A still whose primaries are not tagged: an embedded ICC profile may say.
        if (st->codecpar->color_primaries == AVCOL_PRI_UNSPECIFIED &&
            (st->codecpar->codec_id == AV_CODEC_ID_PNG || st->codecpar->codec_id == AV_CODEC_ID_MJPEG || st->codecpar->codec_id == AV_CODEC_ID_TIFF ||
             st->codecpar->codec_id == AV_CODEC_ID_WEBP) &&
            (fmt->nb_streams == 1 && (st->nb_frames <= 1 || std::strcmp(fmt->iformat->name, "image2") == 0 || std::strstr(fmt->iformat->name, "_pipe"))))
            if (const std::string icc = iccColorSpace(path); !icc.empty()) m.colorSpace = icc;
        if (m.colorSpace == "rec709") m.colorSpace.clear();
        // OpenEXR naming its colour space (the colorInteropID attribute).
        if (st->codecpar->codec_id == AV_CODEC_ID_EXR && exrAvailable()) {
            ImageSequence exrSeq;
            const std::string frame = parseImageSequencePath(file, exrSeq) ? imageSequenceFrame(exrSeq, exrSeq.first) : file;
            if (const ColorSpace* cs = colorSpaceForInteropId(readExrColorInteropId(frame))) m.colorSpace = cs->id;
        }
        // A JPEG or AVIF with a gain map: imported as its HDR rendition (said on the path, so a project saved before this
        // reads keep the SDR picture they were made with).
        GainMapJpeg jpeg;
        GainMapMetadata avif;
        if ((st->codecpar->codec_id == AV_CODEC_ID_MJPEG && gainMapKind(file) == 1 && readGainMapJpeg(file, jpeg) && !jpeg.metadata.baseIsHdr) ||
            (st->codecpar->codec_id == AV_CODEC_ID_AV1 && gainMapKind(file) == 2 && readGainMapHeif(file, &avif) && !avif.baseIsHdr)) {
            m.gainMap = true;
            if (in.empty()) m.path = gainMapPath(path, true), in.gainMap = true;
            if (in.gainMap) m.colorSpace = "rec2100pq";
        }
        // HDR light levels: MP4 and Matroska carry them as stream side data, PNG in its cLLI chunk, an AVIF still as a
        // property of its picture (or, imported as its gain map's HDR rendition, of its tone-mapped item).
        if (const AVPacketSideData* sd = av_packet_side_data_get(st->codecpar->coded_side_data, st->codecpar->nb_coded_side_data,
                                                                 AV_PKT_DATA_CONTENT_LIGHT_LEVEL);
            sd && sd->size >= sizeof(AVContentLightMetadata)) {
            const auto* cl = reinterpret_cast<const AVContentLightMetadata*>(sd->data);
            m.maxCll = cl->MaxCLL;
            m.maxFall = cl->MaxFALL;
        }
        if (StillHdrInfo still; st->codecpar->codec_id == AV_CODEC_ID_PNG && readStillHdrInfo(file, still) && still.maxCll > 0) {
            m.maxCll = still.maxCll;
            m.maxFall = still.maxFall;
        } else if (HeifStillInfo hi; st->codecpar->codec_id == AV_CODEC_ID_AV1 && lowerExtension(file) == ".avif" && readHeifStill(file, hi)) {
            const double cll = in.gainMap ? hi.hdrMaxCll : hi.maxCll, fall = in.gainMap ? hi.hdrMaxFall : hi.maxFall;
            if (cll > 0) m.maxCll = cll, m.maxFall = fall;
        }
        int w = st->codecpar->width, h = st->codecpar->height;
#ifdef MONTAGE_PRORES_RAW
        // ProRes RAW is developed to ACEScct (the scene's whole range), at its size less the recommended crop.
        if (st->codecpar->codec_id == AV_CODEC_ID_PRORES_RAW) {
            m.colorSpace = "acescct";
            if (ProResRawInfo info; probeProResRaw(file, info)) w = info.width, h = info.height;
        }
#endif
        bool inverted = false;
        m.stereo = readStereo(st, in, inverted, !m.projection.empty());
        stereoEyeSize(m.stereo, w, h);
        AVRational sar = st->sample_aspect_ratio.num ? st->sample_aspect_ratio : st->codecpar->sample_aspect_ratio;
        if (in.par > 0) w = int(std::lround(double(w) * in.par));  // Interpret Footage's pixel aspect
        else if (sar.num > 0 && sar.den > 0 && sar.num != sar.den) w = int(std::lround(double(w) * sar.num / sar.den));
        if (streamTurn(st, in).degrees % 180 != 0) std::swap(w, h);
        m.width = std::max(1, w);
        m.height = h;
        // (A gain map's HDR rendition is shown at its tone-mapped item's size: readHeifStill.)
        if (HeifStillInfo hi; in.gainMap && m.gainMap && st->codecpar->codec_id == AV_CODEC_ID_AV1 && readHeifStill(file, hi) && hi.hdrWidth > 0)
            m.width = hi.hdrWidth, m.height = hi.hdrHeight;
        AVRational fr = av_guess_frame_rate(fmt, st, nullptr);
        if (fr.num > 0 && fr.den > 0) m.fps = says.fps = Rational{fr.num, fr.den};
        if (in.conformed()) says.fps = in.fps;
        else if (says.fps.valid() && !in.pulldown.empty()) says.fps = pulldownRate(says.fps, pulldownCadenceOf(in.pulldown));
        // When its frames are shown, as the file has them (media/FrameTiming.h): the rate they keep to where the header's is
        // an average of a varying one, or a guess; and a length for a file whose header has none.
        m.slowestFps = m.fastestFps = m.frameLead = 0;
        if (!isStillFormat(fmt) && in.pulldown.empty()) {
            const FrameTiming timing = readFrameTiming(fmt, v, file);
            const Rational stated = fr.num > 0 && fr.den > 0 ? Rational{fr.num, fr.den} : Rational{0, 1};
            if (timing.rate.valid()) m.fps = timing.rate, fr = AVRational{m.fps.num, m.fps.den};
            if (timing.variable && !in.conformed()) m.slowestFps = timing.slowest, m.fastestFps = timing.fastest;
            if (dur <= 0) dur = lengthFromItsEnd(fmt, file);
            const double first = st->start_time != AV_NOPTS_VALUE ? double(st->start_time) * av_q2d(st->time_base) - fileOrigin(fmt) : 0;
            if (std::strstr(fmt->iformat->name, "mov") && !in.conformed()) {
                // As long as its pictures and its sound: a telemetry track can run on after both (or the clip would hold
                // its last picture until it ends). And sound comes in packets of about 21 ms, so a camera's runs on past
                // its last picture by part of one: the clip is then as long as its pictures (or that last one would be
                // held a frame longer, seen at every join of a recording split at 4 GB).
                double heard = 0;
                bool told = false;  // (a track of another kind, and every sound's length known)
                for (unsigned i = 0; i < fmt->nb_streams; ++i)
                    if (const AVStream* o = fmt->streams[i]; o->codecpar->codec_type == AVMEDIA_TYPE_DATA) told = true;
                for (unsigned i = 0; i < fmt->nb_streams; ++i)
                    if (const AVStream* o = fmt->streams[i]; int(i) != v && o->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
                        if (o->duration <= 0) told = false;
                        else heard = std::max(heard, double(o->duration + (o->start_time != AV_NOPTS_VALUE ? o->start_time : 0)) * av_q2d(o->time_base) - fileOrigin(fmt));
                    }
                const double seen = st->duration > 0 ? first + double(st->duration) * av_q2d(st->time_base) : 0;
                if (told && seen > 0 && std::max(seen, heard) < dur - 0.001) dur = std::max(seen, heard);
                if (!timing.variable && dur > seen && dur - seen < 0.025 && seen > 0) dur = seen;
            }
            m.frameLead = frameLeadFor(m.fps, stated, timing.variable, first * m.fps.toDouble()) / in.timeScale();
        }
        // Conformed: each frame shown for 1 / the new rate, and the start timecode still names the same frame.
        if (in.conformed()) {
            m.fps = in.fps;
            fr = AVRational{in.fps.num, in.fps.den};
        }
        // Pulldown removed: four frames for each five of the file's (Euro pulldown: 24 for 25), over the same time (its
        // timecode read at the file's rate).
        if (!in.pulldown.empty() && !in.conformed()) m.fps = pulldownRate(m.fps, pulldownCadenceOf(in.pulldown));
        // Adaptive HDR metadata (ST 2094-50) in HEVC SEI or AV1 metadata OBUs, scene by scene in the file's frames (so not
        // once pulldown is removed, which takes frames apart).
        if ((st->codecpar->codec_id == AV_CODEC_ID_HEVC || st->codecpar->codec_id == AV_CODEC_ID_AV1) && (in.pulldown.empty() || in.conformed())) {
            std::vector<AdaptiveHdrScene> scenes;
            if (readAdaptiveHdr(file, scenes)) m.adaptiveHdr = std::make_shared<const std::vector<AdaptiveHdrScene>>(std::move(scenes));
        }
        // Start timecode (camera files carry it in the stream, the container or a tmcd track).
        const AVDictionaryEntry* tc = av_dict_get(st->metadata, "timecode", nullptr, 0);
        if (!tc) tc = av_dict_get(fmt->metadata, "timecode", nullptr, 0);
        for (unsigned i = 0; !tc && i < fmt->nb_streams; ++i) tc = av_dict_get(fmt->streams[i]->metadata, "timecode", nullptr, 0);
        AVTimecode parsed;
        if (tc && fr.num > 0 && fr.den > 0 && av_timecode_init_from_string(&parsed, fr, tc->value, nullptr) == 0) {
            m.timecode = double(parsed.start) * fr.den / fr.num;
            if (std::strchr(tc->value, ';')) m.metadata["timecode_drop"] = "1";  // (so logs written of it say drop-frame too)
        }
        // Time labels beside the file (ST 2120-1 JSON) or in its MXF header (ST 2134): what each of its frames came
        // from, kept with it (and passed on when it is delivered again). Without its own timecode the file takes its
        // first frame's source timecode (only where the source ran at the file's own rate: a timecode counted at
        // another rate, and its drop-frame flag, are not the file's), and without a tape name its first frame's source.
        if (std::vector<TimeLabel> labels; readTimeLabels(file, labels)) {
            m.metadata["time_labels"] = QJsonDocument::fromJson(timeLabelsJson(labels)).toJson(QJsonDocument::Compact).toStdString();
            TimeLabel first;
            if (timeLabelAt(labels, 0, first)) {
                const bool fileRate = fr.num > 0 && fr.den > 0 && first.rate.num > 0 && first.rate.den > 0 &&
                                      int64_t(first.rate.num) * fr.den == int64_t(fr.num) * first.rate.den;
                if (m.timecode < 0 && first.hasTimecode() && fileRate) {
                    m.timecode = double(first.timecode) * first.rate.den / first.rate.num;
                    if (first.dropFrame) m.metadata["timecode_drop"] = "1";
                }
                if (!first.sourceName.empty() && !m.metadata.count("tape")) m.metadata["tape"] = first.sourceName;
            }
        }
        if (dur <= 0 && st->duration > 0) dur = double(st->duration) * av_q2d(st->time_base);
    }
    if (m.hasAudio) {
        AVStream* st = fmt->streams[a];
        const AVCodecDescriptor* d = avcodec_descriptor_get(st->codecpar->codec_id);
        m.audioCodec = d ? d->name : "unknown";
        m.sampleRate = st->codecpar->sample_rate;
        m.channels = st->codecpar->ch_layout.nb_channels;
        // Ambisonic sound: the file's spatial audio metadata (MP4 SA3D) gives its layout as ambisonic components.
        // (Reading AAC to find its layout replaces that with the decoder's speakers: the box itself is read then. A box
        // Montage cannot play, in another normalisation or channel order, is not taken for a field, whatever FFmpeg
        // makes of it; one in N3D is taken, read as AmbiX.)
        const bool mov = m.channels >= kFoaChannels && std::strstr(fmt->iformat->name, "mov");
        bool boxed = false, n3d = false;
        const int boxOrder = mov ? readSpatialAudioBox(uninterpretedPath(path), nullptr, &boxed, &n3d) : 0;
        if (st->codecpar->ch_layout.order == AV_CHANNEL_ORDER_AMBISONIC && m.channels >= kFoaChannels && !(boxed && boxOrder <= 0))
            m.ambisonic = ambisonicOrderForChannels(m.channels);
        if (!m.ambisonic && boxOrder > 0) m.ambisonic = std::min(boxOrder, ambisonicOrderForChannels(m.channels));
        if (m.ambisonic && boxOrder > 0 && n3d) m.ambisonicNorm = "n3d";
        if (dur <= 0 && st->duration > 0) dur = double(st->duration) * av_q2d(st->time_base);
        m.audioStreams.clear();
        for (unsigned i = 0; i < fmt->nb_streams; ++i)
            if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
                m.audioStreams.push_back(std::max(1, fmt->streams[i]->codecpar->ch_layout.nb_channels));
        if (m.audioStreams.size() < 2) m.audioStreams.clear();
    }
    // A raw stream with no length in it (an .apv from OpenAPV's encoder, a raw DNxHD or AV1 stream): its pictures are
    // counted at the rate FFmpeg gives it (an .apv's is not in the stream: 30 a second unless Interpret Footage says).
    // An .apv's access units are stepped over by their sizes; others are read, the first 64 MB of them, and the rest
    // reckoned from the file's size. (Not where FFmpeg gives its pictures no times, as in an elementary H.264 or HEVC
    // stream, which could not be sought in.)
    if (m.hasVideo && dur <= 0 && !isStillFormat(fmt) && (fmt->iformat->flags & AVFMT_NOTIMESTAMPS) && QFileInfo(QString::fromStdString(file)).isFile()) {
        const AVRational rate = av_guess_frame_rate(fmt, fmt->streams[v], nullptr);
        double pictures = 0;
        bool timed = true;
        if (std::strcmp(fmt->iformat->name, "apv") == 0) {
            // Each access unit: its size (32 bits, big-endian) then that many bytes.
            QFile f(QString::fromStdString(file));
            const qint64 size = f.size();
            uchar be[4];
            if (f.open(QIODevice::ReadOnly))
                for (qint64 at = 0; at + 4 <= size && f.seek(at) && f.read(reinterpret_cast<char*>(be), 4) == 4;) {
                    const qint64 au = qint64(be[0]) << 24 | qint64(be[1]) << 16 | qint64(be[2]) << 8 | be[3];
                    if (au < 24 || at + 4 + au > size) break;
                    ++pictures;
                    at += 4 + au;
                }
        } else {
            constexpr int64_t kRead = int64_t(64) << 20;
            const int64_t size = avio_size(fmt->pb);
            AVPacket* pkt = av_packet_alloc();
            bool whole = true;
            while (pkt && timed && av_read_frame(fmt, pkt) >= 0) {
                if (pkt->stream_index == v) timed = pkt->dts != AV_NOPTS_VALUE, ++pictures;
                av_packet_unref(pkt);
                if (avio_tell(fmt->pb) > kRead) {
                    whole = false;
                    break;
                }
            }
            av_packet_free(&pkt);
            const int64_t read = avio_tell(fmt->pb);
            if (!whole && size > read && read > 0) pictures = std::round(pictures * double(size) / double(read));
        }
        if (timed && rate.num > 0 && rate.den > 0) dur = pictures * rate.den / rate.num;
    }
    if (m.hasVideo && isStillFormat(fmt)) {
        m.kind = MediaKind::Image;
        m.duration = 0;
        m.hasAudio = false;
    } else if (m.hasVideo) {
        m.kind = MediaKind::Video;
        m.duration = dur / in.timeScale();
    } else {
        m.kind = MediaKind::Audio;
        m.duration = dur;
    }
    // A numbered image sequence: its frames at the rate it was given.
    if (ImageSequence seq; parseImageSequencePath(path, seq) && m.hasVideo) {
        m.kind = MediaKind::Video;
        m.fps = seq.fps;
        m.duration = seq.frames() / seq.fps.toDouble();
        if (out.name.empty()) m.name = imageSequenceName(seq);
    }
    // A film scan's DPX or Cineon header: the first frame's key number, and what the scanner says of the film.
    if (ImageSequence seq; m.hasVideo) {
        const bool sequence = parseImageSequencePath(path, seq);
        const std::string first = sequence ? imageSequenceFrame(seq, seq.first) : uninterpretedPath(path);
        const QString ext = QString::fromStdString(first).section('.', -1).toLower();
        if (FilmScanHeader h; (ext == "dpx" || ext == "cin") && readFilmScanHeader(first, h)) {
            // The gauge from how far the second frame's key number is past the first's (else what the header suggests).
            FilmScanHeader next;
            const bool hasNext = sequence && seq.last > seq.first && readFilmScanHeader(imageSequenceFrame(seq, seq.first + 1), next);
            const FilmGauge& g = filmScanGauge(h, hasNext ? &next : nullptr);
            if (h.hasKeyKode && !m.metadata.count("key_number")) {
                m.metadata["key_number"] = filmScanKeyNumber(h, g);
                m.metadata["film_gauge"] = g.id;
            }
            if (!h.format.empty() && !m.metadata.count("film_format")) m.metadata["film_format"] = h.format;
            if (!h.slate.empty() && !m.metadata.count("slate")) m.metadata["slate"] = h.slate;
        }
        // A DPX's own header: its television timecode (counted at the sequence's rate), what wrote it and for which
        // project, and its colour space where the writer named one Montage knows (Montage's DPX export does).
        if (DpxHeader d; ext == "dpx" && readDpxHeader(first, d)) {
            FrameTime t = 0;
            if (m.timecode < 0 && !d.timecode.empty() && m.fps.valid() && parseTimecode(d.timecode, m.fps, t))
                m.timecode = double(t) * m.fps.den / m.fps.num;
            auto keep = [&](const char* key, const std::string& v) {
                if (!v.empty() && !m.metadata.count(key)) m.metadata[key] = v;
            };
            keep("device", d.inputDevice.empty() ? d.creator : d.inputDevice);
            keep("software", d.creator);
            keep("project", d.project);
            keep("copyright", d.copyright);
            if (findColorSpace(d.description)) m.colorSpace = d.description;
        }
    }
    // A framing decision list the camera file carries (in its metadata or its sidecar XML), attached as an FDL file
    // chosen for it would be.
    if (ImageSequence seq; m.kind == MediaKind::Video && m.fdl.empty() && !parseImageSequencePath(path, seq))
        if (const std::string fdl = embeddedFdl(uninterpretedPath(path)); !fdl.empty()) attachEmbeddedFdl(m, fdl);
    // A field recorder's WAV: its timecode stamp, scene, take, notes and channel names.
    if (fmt->iformat && std::strstr(fmt->iformat->name, "wav")) {
        FieldRecording rec;
        if (readFieldRecording(path, rec)) applyFieldRecording(rec, m);
    }
    // Otherwise the container's comment (a WAV's INFO comment: what generated speech says about itself).
    if (!m.metadata.count("comment"))
        if (const std::string c = tag("comment"); !c.empty()) m.metadata["comment"] = c;
    avformat_close_input(&fmt);
    out = m;
    if (header) *header = says;
    return true;
}

// ---------------------------------------------------------------------------
// VideoDecoder

VideoDecoder::VideoDecoder() = default;
VideoDecoder::~VideoDecoder() { close(); }

void VideoDecoder::freeCodec() {
    avcodec_free_context(&ctx_);
    if (hwSlot_) releaseHwDecoderSlot();
    hwSlot_ = false;
    hwPixFmt_ = -1;
    hwKeep_ = false;
    hwName_.clear();
}

void VideoDecoder::close() {
    if (sws_) sws_freeContext(sws_);
    sws_ = nullptr;
    if (resize_) sws_freeContext(resize_);
    resize_ = nullptr;
    av_frame_free(&cur_);
    av_frame_free(&next_);
    av_frame_free(&hwTransfer_);
    av_buffer_unref(&hwUploadFrames_);
    av_packet_free(&pkt_);
    freeCodec();
    hwBroken_ = false;
    if (fmt_) avformat_close_input(&fmt_);
    haveCur_ = haveNext_ = false;
    stillFrame_.reset();
    vector_.reset();
    if (raw_) av_frame_free(&raw_);
    rawSequence_.reset();
    mlv_.reset();
    exr_.reset();
    jxl_.reset();
    jxlAnimation_.reset();
    jxlFile_.clear();
    imf_.reset();
    av2_.reset();
    jxs_.reset();
    pulldown_.reset();
    av_frame_free(&woven_);
    wovenIndex_ = -1;
    exrFile_.clear();
    exrRgba_.clear();
    rawFrame_ = -1;
    proResRaw_ = false;
    imfFullRange_ = false;
    viewId_ = -1;
}

namespace {

// An IMF immersive sound track file (IAB, MGA with S-ADM, ADM: render/ImmersiveTrackFile.h), whose sound Montage reads
// itself, looked at once per file; false for any other file.
bool immersiveSound(const std::string& file, ImmersiveTrackInfo* info) {
    if (file.size() < 4 || QString::fromStdString(file.substr(file.size() - 4)).compare(".mxf", Qt::CaseInsensitive) != 0) return false;
    static std::mutex lock;
    static std::map<std::string, std::pair<bool, ImmersiveTrackInfo>> known;
    std::error_code ec;
    const std::filesystem::path at = std::filesystem::u8path(file);
    const auto size = std::filesystem::file_size(at, ec);
    if (ec) return false;
    const auto when = std::filesystem::last_write_time(at, ec);
    if (ec) return false;
    const std::string key = file + '|' + std::to_string(static_cast<unsigned long long>(size)) + '|' +
                            std::to_string(static_cast<long long>(when.time_since_epoch().count()));
    {
        std::lock_guard<std::mutex> g(lock);
        if (auto it = known.find(key); it != known.end()) {
            if (info) *info = it->second.second;
            return it->second.first;
        }
    }
    ImmersiveTrackInfo i;
    const bool is = immersiveTrackInfo(file, i);
    std::lock_guard<std::mutex> g(lock);
    if (known.size() > 256) known.clear();
    known[key] = {is, i};
    if (info) *info = i;
    return is;
}

// An IMF picture track file, read once per file (decoders open it again and again: the media pool, thumbnails), with
// its picture size; nullptr for any other MXF. (ProRes track files, which FFmpeg decodes, give nullptr too, and whether
// their descriptor says full range (QE.2), which their frames cannot say.)
std::shared_ptr<const dcp::ImfTrackReader> imfPicture(const std::string& file, int& w, int& h, bool* proresFullRange) {
    struct Known {
        std::shared_ptr<const dcp::ImfTrackReader> reader;
        int w = 0, h = 0;
        bool proresFull = false;
    };
    if (proresFullRange) *proresFullRange = false;
    static std::mutex lock;
    static std::map<std::string, Known> known;
    std::error_code ec;
    const std::filesystem::path at = std::filesystem::u8path(file);
    const auto size = std::filesystem::file_size(at, ec);
    if (ec) return nullptr;
    const auto when = std::filesystem::last_write_time(at, ec);
    if (ec) return nullptr;
    const std::string key = file + '|' + std::to_string(static_cast<unsigned long long>(size)) + '|' +
                            std::to_string(static_cast<long long>(when.time_since_epoch().count()));
    {
        std::lock_guard<std::mutex> g(lock);
        if (auto it = known.find(key); it != known.end()) {
            w = it->second.w, h = it->second.h;
            if (proresFullRange) *proresFullRange = it->second.proresFull;
            return it->second.reader;
        }
    }
    Known k;
    auto reader = std::make_shared<dcp::ImfTrackReader>();
    const bool opened = reader->open(file, nullptr, true);
    if (!opened) {
        // (the header alone: FFmpeg reads the frames)
        dcp::ImfTrackReader head;
        k.proresFull = head.openHeader(file) && head.imfProRes() && head.fullRange();
    }
    if (opened && (reader->imfRgbJpeg2000() ? openJpegAvailable() : reader->imfAces() && exrAvailable())) {
        k.w = reader->width(), k.h = reader->height();
        std::vector<uint8_t> cs;
        std::vector<uint16_t> rgb;
        int components = 0, bits = 0;
        // (the size from the first picture when the descriptor does not give it)
        if ((k.w > 0 && k.h > 0) ||
            (reader->imfRgbJpeg2000() && reader->frame(0, cs) && decodeJpeg2000(cs.data(), cs.size(), rgb, k.w, k.h, components, bits) &&
             components == 3))
            k.reader = std::move(reader);
    }
    std::lock_guard<std::mutex> g(lock);
    if (known.size() > 256) known.clear();
    known[key] = k;
    w = k.w, h = k.h;
    if (proresFullRange) *proresFullRange = k.proresFull;
    return k.reader;
}

}  // namespace

bool VideoDecoder::open(const std::string& path, std::string* error) {
    close();
    path_ = path;
    Interpretation in;
    parseInterpretation(path, in);
    timeScale_ = in.timeScale();
    par_ = in.par;
    alpha_ = in.alpha;
    fields_ = in.fields;
    interp_ = in;
    if (isVectorPath(uninterpretedPath(path))) {
        VectorInfo vi;
        vector_ = openVector(uninterpretedPath(path), vi, error, in.layer);  // (a Lottie clip's own words)
        if (!vector_) return false;
        dispW_ = vi.width;
        dispH_ = vi.height;
        fps_ = vi.animated ? vi.fps : 25.0;
        duration_ = vi.duration;
        still_ = !vi.animated;
        rotation_ = 0;
        origin_ = 0;
        curPts_ = nextPts_ = -1;
        return true;
    }
    {
        std::string file = uninterpretedPath(path);
        int layer = -1;
        if (parsePsdLayerPath(path, file, layer) || isLargeDocument(file)) {
            // One layer of a Photoshop file: a still the size of the canvas, transparent round the layer. Or a large
            // document's merged picture.
            PsdInfo info;
            std::vector<uint16_t> rgba;
            if (!readPsdPixels(file, layer, info, rgba, error)) return false;
            raw_ = av_frame_alloc();
            if (!raw_) return false;
            raw_->format = AV_PIX_FMT_RGBA64;  // host byte order
            raw_->width = info.width;
            raw_->height = info.height;
            raw_->color_range = AVCOL_RANGE_JPEG;
            if (av_frame_get_buffer(raw_, 0) < 0) {
                if (error) *error = "Out of memory reading " + path;
                close();
                return false;
            }
            for (int y = 0; y < info.height; ++y)
                std::memcpy(raw_->data[0] + size_t(y) * size_t(raw_->linesize[0]), rgba.data() + size_t(y) * size_t(info.width) * 4,
                            size_t(info.width) * 4 * sizeof(uint16_t));
            dispW_ = info.width;
            dispH_ = info.height;
            fps_ = 25.0;
            duration_ = 0;
            still_ = true;
            rotation_ = 0;
            origin_ = 0;
            curPts_ = nextPts_ = -1;
            return true;
        }
    }
    // A JPEG or HEIF with a gain map read as its HDR rendition (PQ), made from the base and the map; a HEIF still FFmpeg
    // does not read, as its code values.
    HeifStillInfo heif;
    if (const std::string file = uninterpretedPath(path); (in.gainMap && gainMapKind(file)) || heifByMontage(file, heif)) {
        std::string why;
        const std::shared_ptr<const GainMapPicture> pic = !(in.gainMap && gainMapKind(file)) ? decodeHeifStill(file, &why)
                                                          : gainMapKind(file) == 1           ? decodeGainMapJpeg(file, &why)
                                                                                             : decodeGainMapHeif(file, &why);
        if (!pic) {
            if (error) *error = why;
            close();
            return false;
        }
        raw_ = av_frame_alloc();
        if (!raw_) return false;
        raw_->format = AV_PIX_FMT_RGBA64;  // host byte order
        raw_->width = pic->width;
        raw_->height = pic->height;
        raw_->color_range = AVCOL_RANGE_JPEG;
        if (av_frame_get_buffer(raw_, 0) < 0) {
            if (error) *error = "Out of memory reading " + path;
            close();
            return false;
        }
        for (int y = 0; y < pic->height; ++y)
            std::memcpy(raw_->data[0] + size_t(y) * size_t(raw_->linesize[0]), pic->rgba.data() + size_t(y) * size_t(pic->width) * 4,
                        size_t(pic->width) * 4 * sizeof(uint16_t));
        dispW_ = pic->width;
        dispH_ = pic->height;
        fps_ = 25.0;
        duration_ = 0;
        still_ = true;
        rotation_ = 0;
        origin_ = 0;
        curPts_ = nextPts_ = -1;
        return true;
    }
    // OpenEXR read with the OpenEXR library: a layer of a multi-layer file, or a compression FFmpeg doesn't read.
    if (ImageSequence seq; exrByLibrary(uninterpretedPath(path), in, &seq)) {
        const bool sequence = isImageSequencePath(uninterpretedPath(path));
        ExrInfo info;
        if (!readExrInfo(sequence ? imageSequenceFrame(seq, seq.first) : uninterpretedPath(path), info, error)) return false;
        if (!in.layer.empty() && !info.hasLayer(in.layer)) {
            if (error) *error = uninterpretedPath(path) + " has no layer \"" + in.layer + "\"";
            return false;
        }
        exr_ = std::make_unique<ImageSequence>(seq);
        if (!sequence) exrFile_ = uninterpretedPath(path), exr_->first = exr_->last = 0;
        exrLayer_ = in.layer.empty() && !info.hasLayer("") && !info.layers.empty() ? info.layers[0].name : in.layer;
        rawFrame_ = -1;
        const double par = par_ > 0 ? par_ : info.pixelAspect;  // (Interpret Footage's, else the file's)
        dispW_ = std::max(1, int(std::lround(info.width * (par > 0 ? par : 1.0))));
        dispH_ = info.height;
        fps_ = sequence ? seq.fps.toDouble() : 25.0;
        duration_ = sequence ? seq.frames() / fps_ : 0;
        still_ = !sequence;
        rotation_ = 0;
        origin_ = 0;
        curPts_ = nextPts_ = -1;
        return true;
    }
    // JPEG XL read with libjxl: a numbered run's frames, an animation's (read on in order), or a still.
    if (ImageSequence seq; jxlByLibrary(uninterpretedPath(path), &seq)) {
        const std::string file = uninterpretedPath(path);
        const bool sequence = isImageSequencePath(file);
        JxlInfo info;
        if (sequence) {
            if (!readJxlInfo(imageSequenceFrame(seq, seq.first), info, error)) return false;
            jxl_ = std::make_unique<ImageSequence>(seq);
        } else if (!readJxlInfo(file, info, error)) {
            return false;
        } else if (info.animated) {
            auto reader = std::make_unique<JxlAnimationReader>();
            if (!reader->open(file, error)) return false;
            jxlAnimation_ = std::move(reader);
        } else {
            jxlFile_ = file;
        }
        rawFrame_ = -1;
        exrRgba_.clear();
        dispW_ = std::max(1, int(std::lround(info.width * (par_ > 0 ? par_ : 1.0))));
        dispH_ = info.height;
        fps_ = sequence ? seq.fps.toDouble() : info.animated ? jxlRate(info).toDouble() : 25.0;
        duration_ = sequence ? seq.frames() / fps_ : info.animated ? info.seconds() : 0;
        still_ = !sequence && !info.animated;
        rotation_ = 0;
        origin_ = 0;
        curPts_ = nextPts_ = -1;
        return true;
    }
    // An IMF picture track file (JPEG 2000 or HTJ2K, full-range RGB): decoded with OpenJPEG, so the codes come through
    // as they were coded (HTJ2K too, which FFmpeg 6 does not read); or ACES image containers (Application #5), read
    // with OpenEXR.
    const std::string file = uninterpretedPath(path);
    std::string ext = file.size() >= 4 ? file.substr(file.size() - 4) : std::string();
    for (char& ch : ext) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    // AV2 (media/Av2.h): decoded with dav2d, each frame converted as FFmpeg's would be.
    if (av2Available() && av2Container(file) != Av2Container::None) {
        auto reader = std::make_unique<Av2Reader>();
        if (!reader->open(file, error)) return false;
        const Av2Info& ai = reader->info();
        av2_ = std::move(reader);
        rawFrame_ = -1;
        dispW_ = std::max(1, int(std::lround(ai.width * (par_ > 0 ? par_ : 1.0))));
        dispH_ = ai.height;
        fps_ = double(ai.fpsNum) / ai.fpsDen;
        duration_ = ai.seconds();
        still_ = false;
        rotation_ = 0;
        origin_ = 0;
        curPts_ = nextPts_ = -1;
        return true;
    }
    // JPEG XS (media/JpegXs.h): decoded with SVT-JPEG-XS, each frame planar Y′CbCr or GBR as FFmpeg's would be.
    if (jpegXsAvailable() && jxsContainer(file) != JxsContainer::None) {
        auto reader = std::make_unique<JxsReader>();
        if (!reader->open(file, error)) return false;
        const JxsFileInfo& ji = reader->info();
        jxs_ = std::move(reader);
        rawFrame_ = -1;
        dispW_ = std::max(1, int(std::lround(ji.header.width * (par_ > 0 ? par_ : 1.0))));
        dispH_ = ji.header.height;
        fps_ = ji.fpsNum > 0 && ji.fpsDen > 0 ? double(ji.fpsNum) / ji.fpsDen : 25.0;
        duration_ = ji.seconds();
        still_ = ji.frames == 1 && ji.container == JxsContainer::Codestream;
        rotation_ = 0;
        origin_ = 0;
        curPts_ = nextPts_ = -1;
        return true;
    }
    if (ext == ".mxf") {
        int w = 0, h = 0;
        if (std::shared_ptr<const dcp::ImfTrackReader> reader = imfPicture(file, w, h, &imfFullRange_)) {
            imf_ = std::move(reader);
            rawFrame_ = -1;
            dispW_ = std::max(1, int(std::lround(w * (par_ > 0 ? par_ : 1.0))));
            dispH_ = h;
            fps_ = imf_->rate().value() > 0 ? imf_->rate().value() : 24.0;
            duration_ = double(imf_->frames()) / fps_;
            still_ = false;
            rotation_ = 0;
            origin_ = 0;
            curPts_ = nextPts_ = -1;
            return true;
        }
    }
    rawSettings_ = RawSettings{in.rawExposure, in.rawTemperature, in.rawTint,
                               in.rawHighlights == "blend" ? 1 : in.rawHighlights == "rebuild" ? 2 : 0, in.rawHalf, !in.rawNoOpcodes};
    // Magic Lantern Video: each frame's mosaic developed when it is shown.
    if (isMlvPath(uninterpretedPath(path))) {
        auto reader = std::make_unique<MlvReader>();
        if (!reader->open(uninterpretedPath(path), error)) return false;
        const MlvInfo& mi = reader->info();
        int w = 0, h = 0;
        mlvPictureSize(mi, false, w, h);
        const double par = par_ > 0 ? par_ : mi.pixelAspect;
        if (par != 1) w = int(std::lround(double(w) * par));
        dispW_ = std::max(1, w);
        dispH_ = std::max(1, h);
        fps_ = mlvFrameRate(mi).toDouble();
        duration_ = mi.frames / fps_;
        still_ = false;
        rotation_ = 0;
        origin_ = 0;
        curPts_ = nextPts_ = -1;
        rawFrame_ = -1;
        mlv_ = std::move(reader);
        return true;
    }
    // A CinemaDNG run (numbered camera RAW frames): each frame developed when it is shown.
    if (ImageSequence seq; rawAvailable() && parseImageSequencePath(uninterpretedPath(path), seq) && isRawPath(seq.pattern)) {
        RawInfo info;
        if (!probeRaw(imageSequenceFrame(seq, seq.first), info, error)) return false;
        rawSequence_ = std::make_unique<ImageSequence>(seq);
        rawFrame_ = -1;
        dispW_ = info.width;
        dispH_ = info.height;
        fps_ = seq.fps.toDouble();
        duration_ = seq.frames() / fps_;
        still_ = false;
        rotation_ = 0;
        origin_ = 0;
        curPts_ = nextPts_ = -1;
        return true;
    }
    if (rawAvailable() && isRawPath(uninterpretedPath(path))) {
        RawImage img;
        if (!developRaw(uninterpretedPath(path), img, error, rawSettings_) || !loadRaw(img, error)) {
            close();
            return false;
        }
        // A half-size decode is shown at the full size.
        dispW_ = rawSettings_.half ? img.width * 2 : img.width;
        dispH_ = rawSettings_.half ? img.height * 2 : img.height;
        fps_ = 25.0;
        duration_ = 0;
        still_ = true;
        rotation_ = 0;
        origin_ = 0;
        curPts_ = nextPts_ = -1;
        return true;
    }
    int rc = openMediaInput(&fmt_, path);
    if (rc < 0) {
        if (error) *error = "Cannot open " + path + ": " + averr(rc);
        return false;
    }
    if ((rc = avformat_find_stream_info(fmt_, nullptr)) < 0) {
        if (error) *error = averr(rc);
        close();
        return false;
    }
    stream_ = bestVideoStream(fmt_);
    if (stream_ < 0) {
        if (error) *error = "No video stream";
        close();
        return false;
    }
    AVStream* st = fmt_->streams[stream_];
    still_ = isStillFormat(fmt_);
#ifdef MONTAGE_PRORES_RAW
    // ProRes RAW: a Bayer mosaic and its colour, developed here (media/ProResRaw.h), in software.
    proResRaw_ = st->codecpar->codec_id == AV_CODEC_ID_PRORES_RAW;
#endif
    // Stereoscopic footage: one eye is read, the one asked for (the file's right-first packing and Interpret Footage's
    // swap each turn them round).
    bool inverted = false;
    EyeViews views;
    stereo_ = readStereo(st, interp_, inverted, !streamProjection(st).empty(), &views);
    eye_ = (interp_.eye != 0) != (inverted != interp_.swapEyes) ? 1 : 0;
    // MV-HEVC: the eye's view decoded (the decoder outputs the base view unless asked for another), in software when it
    // is not the base view (hardware decoders take the base view alone).
    if (const int view = eye_ ? views.right : views.left; stereo_ == "mv" && view != views.base) viewId_ = view;
    if (!openCodec(hwDecodeMode() == HwDecodeMode::Auto && !still_ && !proResRaw_ && viewId_ < 0, error)) {
        close();
        return false;
    }
    // Discard non-video streams at the demuxer level.
    for (unsigned i = 0; i < fmt_->nb_streams; ++i)
        if (int(i) != stream_) fmt_->streams[i]->discard = AVDISCARD_ALL;
    pkt_ = av_packet_alloc();
    cur_ = av_frame_alloc();
    next_ = av_frame_alloc();
    timeBase_ = av_q2d(st->time_base);
    origin_ = fileOrigin(fmt_);
    // (as the header has it, an average or a number of no use as it may be: MediaItem::frameLead makes up for that)
    const AVRational fr = av_guess_frame_rate(fmt_, st, nullptr);
    fps_ = fr.num > 0 && fr.den > 0 ? av_q2d(fr) : 25.0;
    duration_ = fmt_->duration > 0 ? double(fmt_->duration) / AV_TIME_BASE : 0;
    if (std::vector<PulldownStretch> stretches; !in.pulldown.empty() && parsePulldown(in.pulldown, stretches)) {
        // Pulldown removed: four frames for each five of the file's, as its cadence gives them; the video's own length
        // (its frame count or duration; the file's when it says neither, or an hour).
        int64_t frames = st->nb_frames > 0 ? int64_t(st->nb_frames) : 0;
        if (frames <= 0 && st->duration > 0 && st->duration != AV_NOPTS_VALUE) frames = std::llround(double(st->duration) * timeBase_ * fps_);
        if (frames <= 0) frames = duration_ > 0 ? std::llround(duration_ * fps_) : std::llround(3600 * fps_);
        pulldown_ = std::make_shared<const PulldownMap>(pulldownMap(stretches, std::max<int64_t>(1, frames)));
        pulldownFps_ = fps_ * pulldown_->ratio;
    }
    const Turn turn = streamTurn(st, interp_);
    rotation_ = turn.degrees;
    mirrored_ = turn.mirrored;
    int w = st->codecpar->width, h = st->codecpar->height;
    // (less its recommended crop, which the first frame says)
    if (ProResRawInfo info; proResRaw_ && probeProResRaw(uninterpretedPath(path), info)) w = info.width, h = info.height;
    stereoEyeSize(stereo_, w, h);
    AVRational sar = st->sample_aspect_ratio.num ? st->sample_aspect_ratio : st->codecpar->sample_aspect_ratio;
    if (par_ > 0) w = int(std::lround(double(w) * par_));
    else if (sar.num > 0 && sar.den > 0 && sar.num != sar.den) w = int(std::lround(double(w) * sar.num / sar.den));
    if (rotation_ % 180 != 0) std::swap(w, h);
    dispW_ = std::max(1, w);
    dispH_ = std::max(1, h);
    eof_ = ended_ = readFailed_ = cutOff_ = false;
    curPts_ = nextPts_ = -1;
    return true;
}

bool VideoDecoder::openCodec(bool tryHardware, std::string* error) {
    AVStream* st = fmt_->streams[stream_];
    const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) {
        if (error) *error = missingDecoderReason(st->codecpar).empty() ? "Unsupported video codec" : missingDecoderReason(st->codecpar);
        return false;
    }
    ctx_ = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(ctx_, st->codecpar);
    ctx_->pkt_timebase = st->time_base;
    // The mosaic whole: its crop is cut after it is developed, on whole 2x2 cells (FFmpeg's would shift the pattern).
    if (proResRaw_) ctx_->apply_cropping = 0;
    // Hardware: the first device of this platform's list that the codec supports.
    for (const std::string& name : tryHardware ? hwDeviceCandidates() : std::vector<std::string>{}) {
        const AVHWDeviceType type = av_hwdevice_find_type_by_name(name.c_str());
        if (type == AV_HWDEVICE_TYPE_NONE) continue;
        const AVCodecHWConfig* config = nullptr;
        for (int i = 0; (config = avcodec_get_hw_config(codec, i)); ++i)
            if ((config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) && config->device_type == type) break;
        if (!config) continue;
        // (Vulkan for the codecs Vulkan Video decodes, not FFmpeg's compute decoders of others.)
        const AVCodecID id = st->codecpar->codec_id;
        if (type == AV_HWDEVICE_TYPE_VULKAN && id != AV_CODEC_ID_H264 && id != AV_CODEC_ID_HEVC && id != AV_CODEC_ID_AV1 && id != AV_CODEC_ID_VP9)
            continue;
        AVBufferRef* device = hwDevice(type);
        if (!device || !hwDeviceDecodes(type, device) || !acquireHwDecoderSlot()) continue;
        hwSlot_ = true;
        ctx_->hw_device_ctx = av_buffer_ref(device);
        hwPixFmt_ = config->pix_fmt;
        hwName_ = name;
        // Frames kept for the GPU stay out of the decoder's pool while the frame cache holds them: fixed pools get
        // that many more surfaces.
        hwKeep_ = hwFramesMapped(type);
        if (hwKeep_) ctx_->extra_hw_frames = kMaxKeptHwFrames + 2;
        break;
    }
    // (Tests: decoded in software, then uploaded to a device's frames as a hardware decoder would hand them over.)
    hwUpload_ = hwPixFmt_ < 0 && tryHardware && !proResRaw_ ? hwUploadForTesting() : std::string();
    if (hwPixFmt_ >= 0) {
        ctx_->opaque = this;
        ctx_->get_format = reinterpret_cast<AVPixelFormat (*)(AVCodecContext*, const AVPixelFormat*)>(&VideoDecoder::pickFormat);
        ctx_->thread_count = 1;
    } else {
        // Many decoders can be open at once; bound each one's thread pool.
        ctx_->thread_count = int(std::clamp(std::thread::hardware_concurrency(), 1u, 8u));
        ctx_->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
        // ProRes RAW (every frame a key frame) decodes its tiles in parallel; FFmpeg 9.0's frame threading would run
        // them one after another, and hold each seek's first frame back until eight were decoded.
        if (proResRaw_) ctx_->thread_type = FF_THREAD_SLICE;
    }
#ifdef MONTAGE_MULTIVIEW
    // (MV-HEVC: the one view wanted)
    if (viewId_ >= 0) {
        const int ids[1] = {viewId_};
        if (const int rv = av_opt_set_array(ctx_, "view_ids", AV_OPT_SEARCH_CHILDREN, 0, 1, AV_OPT_TYPE_INT, ids); rv < 0) {
            if (error) *error = "Cannot read view " + std::to_string(viewId_) + " of " + path_ + ": " + averr(rv);
            freeCodec();
            return false;
        }
    }
#endif
    int rc = avcodec_open2(ctx_, codec, nullptr);
    if (rc < 0 && hwPixFmt_ >= 0) {
        freeCodec();
        return openCodec(false, error);
    }
    if (rc < 0) {
        if (error) *error = "Cannot open decoder: " + averr(rc);
        freeCodec();
        return false;
    }
    return true;
}

int VideoDecoder::pickFormat(AVCodecContext* ctx, const int* formats) {
    auto* self = static_cast<VideoDecoder*>(ctx->opaque);
    for (const int* f = formats; *f != AV_PIX_FMT_NONE; ++f)
        if (*f == self->hwPixFmt_) return *f;
    // The device cannot decode this stream (profile, size...): software it is.
    self->hwName_.clear();
    for (const int* f = formats; *f != AV_PIX_FMT_NONE; ++f) {
        const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(AVPixelFormat(*f));
        if (d && !(d->flags & AV_PIX_FMT_FLAG_HWACCEL)) return *f;
    }
    return formats[0];
}

namespace {
std::atomic<int> gReadsBeforeFailing{0}, gReadsToFail{0};
std::mutex gFailingM;
std::string gFailingPath;
std::atomic<bool> gFailingSound{false};
bool readFailsForTesting(const std::string& path, bool sound = false) {
    if (gReadsToFail <= 0 || sound != gFailingSound) return false;
    if (std::lock_guard lock(gFailingM); !gFailingPath.empty() && uninterpretedPath(path) != gFailingPath) return false;
    return gReadsBeforeFailing-- <= 0 && gReadsToFail-- > 0;
}
}  // namespace

void failReadsForTesting(int after, int count, const std::string& path, bool sound) {
    gReadsToFail = 0;
    {
        std::lock_guard lock(gFailingM);
        gFailingPath = path;
    }
    gFailingSound = sound;
    gReadsBeforeFailing = after;
    gReadsToFail = count;
}

bool VideoDecoder::decodeNext(AVFrame* into) {
    for (;;) {
        int rc = avcodec_receive_frame(ctx_, into);
        if (rc == 0 && !hwUpload_.empty() && !uploadForTesting(into)) hwUpload_.clear();  // (as the device could not)
        if (rc == 0 && into->hw_frames_ctx) {
            // Kept in the device's memory where the GPU compositor takes this device's frames as they are (convert
            // copies it back when it needs it in memory after all); else copied to memory for the CPU pipeline.
            const auto* fc = reinterpret_cast<const AVHWFramesContext*>(into->hw_frames_ctx->data);
            // (A decoder's own frames only if it was opened so, its pool then made larger; uploads' pools grow.)
            if (!hwFramesMapped(fc->device_ctx->type) || (hwPixFmt_ >= 0 && !hwKeep_)) {
                if (!hwTransfer_) hwTransfer_ = av_frame_alloc();
                av_frame_unref(hwTransfer_);
                if (av_hwframe_transfer_data(hwTransfer_, into, 0) < 0 || av_frame_copy_props(hwTransfer_, into) < 0) {
                    hwBroken_ = true;  // frameAt reopens the stream in software
                    av_frame_unref(into);
                    return false;
                }
                countHwFrameCopy();
                av_frame_unref(into);
                av_frame_move_ref(into, hwTransfer_);
            }
        }
        // (IMF ProRes in full range, QE.2: its descriptor says so, the frames cannot)
        if (rc == 0 && imfFullRange_) into->color_range = AVCOL_RANGE_JPEG;
        // A picture that does not say how its colour is coded takes what the file says of its stream (a hardware
        // decoder's pictures can come without): below 720 lines it would otherwise be read by BT.601's matrix
        // whatever the file states.
        if (rc == 0) {
            const AVCodecParameters* par = fmt_->streams[stream_]->codecpar;
            if (into->colorspace == AVCOL_SPC_UNSPECIFIED && par->color_space != AVCOL_SPC_RGB) into->colorspace = par->color_space;
            if (into->color_primaries == AVCOL_PRI_UNSPECIFIED) into->color_primaries = par->color_primaries;
            if (into->color_trc == AVCOL_TRC_UNSPECIFIED) into->color_trc = par->color_trc;
            // (Interpret Colour's chroma siting: where the colour samples sit, whatever the file says)
            if (interp_.chroma == "left") into->chroma_location = AVCHROMA_LOC_LEFT;
            else if (interp_.chroma == "center") into->chroma_location = AVCHROMA_LOC_CENTER;
            else if (interp_.chroma == "topleft") into->chroma_location = AVCHROMA_LOC_TOPLEFT;
        }
        if (rc == 0) return true;
        if (rc == AVERROR_EOF) return false;
        if (rc != AVERROR(EAGAIN)) return false;
        if (eof_) return false;
        rc = av_read_frame(fmt_, pkt_);
        if (rc >= 0 && readFailsForTesting(path_)) {
            av_packet_unref(pkt_);
            rc = AVERROR(EIO);
            if (fmt_->pb) fmt_->pb->error = rc;
        }
        if (rc < 0) {
            eof_ = true;
            // (a demuxer can report a failed read as the file's end: FFmpeg's reader remembers it)
            readFailed_ = rc != AVERROR_EOF || (fmt_->pb && fmt_->pb->error < 0);
            avcodec_send_packet(ctx_, nullptr);  // drain
            continue;
        }
        if (pkt_->stream_index == stream_) avcodec_send_packet(ctx_, pkt_);
        av_packet_unref(pkt_);
    }
}

bool VideoDecoder::seek(double t) {
    // (FFmpeg's reader remembers an error for good: every later end of the file would be taken for another)
    if (fmt_->pb) fmt_->pb->error = 0, fmt_->pb->eof_reached = 0;
    int64_t ts = int64_t(std::floor((t + origin_) / timeBase_));
    int rc = av_seek_frame(fmt_, stream_, ts, AVSEEK_FLAG_BACKWARD);
    if (rc < 0) rc = av_seek_frame(fmt_, -1, int64_t((t + origin_) * AV_TIME_BASE), AVSEEK_FLAG_BACKWARD);
    avcodec_flush_buffers(ctx_);
    eof_ = false;
    haveCur_ = haveNext_ = ended_ = readFailed_ = cutOff_ = false;
    curPts_ = nextPts_ = -1;
    return rc >= 0;
}

void setFieldDominance(AVFrame* f, int dominance) {
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(58, 7, 100)
    f->flags &= ~(AV_FRAME_FLAG_INTERLACED | AV_FRAME_FLAG_TOP_FIELD_FIRST);
    if (dominance) f->flags |= AV_FRAME_FLAG_INTERLACED | (dominance == 1 ? AV_FRAME_FLAG_TOP_FIELD_FIRST : 0);
#else
    f->interlaced_frame = dominance != 0;
    f->top_field_first = dominance == 1;
#endif
}

void interpretAlpha(Frame16& f, const std::string& mode) {
    const bool ignore = mode == "ignore", invert = mode == "invert", premultiplied = mode == "premultiplied";
    if (!ignore && !invert && !premultiplied) return;
    if (f.half) {  // (half floats: one is 0x3c00)
        parallelRows(f.height, [&](int y0, int y1) {
            std::vector<float> row(size_t(f.width) * 4);
            for (int y = y0; y < y1; ++y) {
                auto* p = reinterpret_cast<qfloat16*>(f.px.data() + size_t(y) * size_t(f.width) * 4);
                qFloatFromFloat16(row.data(), p, qsizetype(row.size()));
                for (float* q = row.data(); q < row.data() + row.size(); q += 4) {
                    const float a = std::clamp(q[3] == q[3] ? q[3] : 0.0f, 0.0f, 1.0f);
                    if (ignore) q[3] = 1;
                    else if (invert) q[3] = 1 - a;
                    else if (a == 0) q[0] = q[1] = q[2] = 0;
                    else if (a < 1)
                        for (int c = 0; c < 3; ++c) q[c] = std::clamp(q[c] / a, -65504.0f, 65504.0f);  // (half's range)
                }
                qFloatToFloat16(p, row.data(), qsizetype(row.size()));
            }
        });
        return;
    }
    parallelRows(f.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            uint16_t* p = f.px.data() + size_t(y) * size_t(f.width) * 4;
            for (int x = 0; x < f.width; ++x, p += 4) {
                if (ignore) p[3] = 65535;
                else if (invert) p[3] = uint16_t(65535 - p[3]);
                else if (p[3] == 0) p[0] = p[1] = p[2] = 0;
                else if (p[3] < 65535)  // colour that was multiplied by alpha, back to straight
                    for (int c = 0; c < 3; ++c) p[c] = uint16_t(std::min<uint32_t>(65535, (uint32_t(p[c]) * 65535 + p[3] / 2) / p[3]));
            }
        }
    });
}

int fieldDominance(const AVFrame* f) {
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(58, 7, 100)
    if (!(f->flags & AV_FRAME_FLAG_INTERLACED)) return 0;
    return (f->flags & AV_FRAME_FLAG_TOP_FIELD_FIRST) ? 1 : 2;
#else
    if (!f->interlaced_frame) return 0;
    return f->top_field_first ? 1 : 2;
#endif
}

namespace {

template <typename T>
bool deinterlacePlane(uint8_t* data, int linesize, int width, int height, bool keepTop, int threshold) {
    bool changed = false;
    for (int y = keepTop ? 1 : 0; y < height; y += 2) {
        T* c = reinterpret_cast<T*>(data + size_t(y) * size_t(linesize));
        const T* a = reinterpret_cast<const T*>(data + size_t(y > 0 ? y - 1 : y + 1) * size_t(linesize));
        const T* b = reinterpret_cast<const T*>(data + size_t(y + 1 < height ? y + 1 : y - 1) * size_t(linesize));
        for (int x = 0; x < width; ++x) {
            const int lo = std::min<int>(a[x], b[x]) - threshold, hi = std::max<int>(a[x], b[x]) + threshold;
            if (c[x] < lo || c[x] > hi) {
                c[x] = T((int(a[x]) + int(b[x]) + 1) / 2);
                changed = true;
            }
        }
    }
    return changed;
}

// Whether this swscale's bilinear conversion to 16-bit RGBA keeps its colours: FFmpeg 8.0's (fixed in 8.0.1) turns a
// colour whose chroma is below the middle (blue, say) green when chroma rows are blended and luma rows are not (4:2:0
// at its own height). Tried once, on a blue picture; where it fails, bicubic is used instead (another code path).
bool bilinearRgba64Sound() {
    static const bool sound = [] {
        constexpr int w = 16, h = 16;
        uint8_t y[w * h], u[w * h / 4], v[w * h / 4];
        std::fill(std::begin(y), std::end(y), uint8_t(43));
        std::fill(std::begin(u), std::end(u), uint8_t(234));
        std::fill(std::begin(v), std::end(v), uint8_t(110));
        SwsContext* sws = sws_getContext(w, h, AV_PIX_FMT_YUV420P, w, h, AV_PIX_FMT_RGBA64LE, SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (!sws) return true;
        std::vector<uint16_t> out(size_t(w) * h * 4);
        const uint8_t* src[4] = {y, u, v, nullptr};
        const int srcStride[4] = {w, w / 2, w / 2, 0};
        uint8_t* dst[4] = {reinterpret_cast<uint8_t*>(out.data()), nullptr, nullptr, nullptr};
        const int dstStride[4] = {w * 8, 0, 0, 0};
        const bool ok = sws_scale(sws, src, srcStride, 0, h, dst, dstStride) == h;
        sws_freeContext(sws);
        const uint16_t* px = out.data() + (size_t(h / 2) * w + w / 2) * 4;
        return !ok || (px[1] < 8000 && px[2] > 50000);  // (green near nothing, blue near full)
    }();
    return sound;
}

// A floating-point picture (FFmpeg's OpenEXR, PFM or float TIFF reader) as straight float RGBA, its values as they are:
// FFmpeg's scaler would clip them to 0..1. False for any other format.
bool floatRgba(const AVFrame* f, std::vector<float>& rgba) {
    const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(AVPixelFormat(f->format));
    if (!d || !(d->flags & AV_PIX_FMT_FLAG_FLOAT) || (d->flags & AV_PIX_FMT_FLAG_HWACCEL) || f->width <= 0 || f->height <= 0) return false;
    const bool rgb = d->flags & AV_PIX_FMT_FLAG_RGB;
    const int n = d->nb_components;
    if (rgb ? n < 3 : n > 2) return false;  // (no float YUV)
    for (int c = 0; c < n; ++c)
        if (d->comp[c].depth != 16 && d->comp[c].depth != 32) return false;
    const int w = f->width;
    rgba.assign(size_t(w) * size_t(f->height) * 4, 1.0f);
    parallelRows(f->height, [&](int y0, int y1) {
        std::vector<uint32_t> line(static_cast<size_t>(w));
        for (int y = y0; y < y1; ++y) {
            float* o = &rgba[size_t(y) * size_t(w) * 4];
            for (int c = 0; c < n; ++c) {
                av_read_image_line2(line.data(), const_cast<const uint8_t**>(f->data), f->linesize, d, 0, y, c, w, 0, 4);
                // Grey fills red, green and blue; its second component is alpha.
                const int to = rgb ? c : c == 0 ? 0 : 3;
                for (int x = 0; x < w; ++x) {
                    float v;
                    if (d->comp[c].depth == 32) std::memcpy(&v, &line[size_t(x)], 4);
                    else v = halfToFloat(uint16_t(line[size_t(x)]));
                    o[size_t(x) * 4 + size_t(to)] = v;
                    if (!rgb && c == 0) o[size_t(x) * 4 + 1] = o[size_t(x) * 4 + 2] = v;
                }
            }
        }
    });
    return true;
}

// The matrix FFmpeg's scaler is given for `f` (VideoDecoder::convertFixed): the frame's, else BT.709 from 720 lines up
// and BT.601 below.
void ycbcrMatrix(const AVFrame* f, float& kr, float& kb) {
    switch (f->colorspace) {
        case AVCOL_SPC_BT709: kr = 0.2126f, kb = 0.0722f; return;
        case AVCOL_SPC_BT470BG:
        case AVCOL_SPC_SMPTE170M: kr = 0.299f, kb = 0.114f; return;
        case AVCOL_SPC_SMPTE240M: kr = 0.212f, kb = 0.087f; return;
        case AVCOL_SPC_BT2020_NCL:
        case AVCOL_SPC_BT2020_CL: kr = 0.2627f, kb = 0.0593f; return;
        default:
            if (f->height >= 720) kr = 0.2126f, kb = 0.0722f;
            else kr = 0.299f, kb = 0.114f;
            return;
    }
}

// Where `f`'s first chroma sample sits, in luma pixels from the first luma sample, for chroma subsampled 2^log2W x
// 2^log2H: as the frame says; when it does not, co-sited for 4:2:2 (as Rec. 601 and 709 site it, and Montage's own
// exports make it), else centred (as FFmpeg's scaler takes it then).
void chromaSiting(const AVFrame* f, int log2W, int log2H, float& x, float& y) {
    const float sx = float(1 << log2W), sy = float(1 << log2H);
    AVChromaLocation l = f->chroma_location;
    if (l == AVCHROMA_LOC_UNSPECIFIED && log2W == 1 && log2H == 0) l = AVCHROMA_LOC_LEFT;
    x = l == AVCHROMA_LOC_LEFT || l == AVCHROMA_LOC_TOPLEFT || l == AVCHROMA_LOC_BOTTOMLEFT ? 0.0f : (sx - 1) / 2;
    y = l == AVCHROMA_LOC_TOPLEFT || l == AVCHROMA_LOC_TOP ? 0.0f
        : l == AVCHROMA_LOC_BOTTOMLEFT || l == AVCHROMA_LOC_BOTTOM ? sy - 1
                                                                   : (sy - 1) / 2;
}

}  // namespace

namespace {

// The planes' layout `f` has in `format` (its own, or a hardware frame's in memory), with its matrix, range and chroma
// siting, into `p`; false when it is not one the GPU converts.
bool ycbcrLayout(const AVFrame* f, AVPixelFormat format, YcbcrPlanes& p) {
    bool fullRange = f->color_range == AVCOL_RANGE_JPEG;
    const AVPixelFormat fmt = dejpeg(format, fullRange);
    const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(fmt);
    if (!d || d->nb_components != 3 || f->width <= 0 || f->height <= 0 ||
        (d->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_BE | AV_PIX_FMT_FLAG_BITSTREAM |
                     AV_PIX_FMT_FLAG_FLOAT | AV_PIX_FMT_FLAG_ALPHA)) ||
        d->log2_chroma_w > 1 || d->log2_chroma_h > 1 || (d->log2_chroma_h && !d->log2_chroma_w))
        return false;
    const AVComponentDescriptor &Y = d->comp[0], &U = d->comp[1], &V = d->comp[2];
    const int bits = Y.depth;
    if (bits < 8 || bits > 16 || U.depth != bits || V.depth != bits || Y.plane != 0 || Y.offset != 0) return false;
    p.wide = Y.step == 2;
    if (Y.step != (p.wide ? 2 : 1) || (!p.wide && bits != 8) || Y.shift != U.shift || Y.shift != V.shift) return false;
    if (U.plane == 1 && V.plane == 2 && U.step == Y.step && V.step == Y.step && U.offset == 0 && V.offset == 0) {
        p.interleaved = false;
    } else if (U.plane == 1 && V.plane == 1 && U.step == Y.step * 2 && V.step == Y.step * 2 && U.offset == 0 && V.offset == Y.step) {
        p.interleaved = true;  // (NV12, P010; NV21's Cr first is left to the scaler)
    } else {
        return false;
    }
    p.width = f->width, p.height = f->height, p.bits = bits, p.shift = Y.shift;
    p.log2ChromaW = d->log2_chroma_w, p.log2ChromaH = d->log2_chroma_h;
    p.fullRange = fullRange;
    ycbcrMatrix(f, p.kr, p.kb);
    chromaSiting(f, p.log2ChromaW, p.log2ChromaH, p.chromaX, p.chromaY);
    return true;
}

}  // namespace

std::shared_ptr<const YcbcrPlanes> ycbcrPlanesOf(const AVFrame* f) {
    auto p = std::make_shared<YcbcrPlanes>();
    if (!f->buf[0] || !ycbcrLayout(f, AVPixelFormat(f->format), *p)) return nullptr;
    std::shared_ptr<AVFrame> held(av_frame_clone(f), [](AVFrame* fr) { av_frame_free(&fr); });
    if (!held) return nullptr;
    for (int i = 0; i < (p->interleaved ? 2 : 3); ++i) {
        if (!held->data[i] || held->linesize[i] <= 0) return nullptr;
        p->data[i] = held->data[i];
        p->stride[i] = held->linesize[i];
    }
    p->owner = held;
    // (what the frame's buffers hold, padding and the decoder's pool rounding included, for the frame cache's count)
    for (int i = 0; i < AV_NUM_DATA_POINTERS && held->buf[i]; ++i) p->heldBytes += held->buf[i]->size;
    for (int i = 0; i < held->nb_extended_buf; ++i)
        if (held->extended_buf[i]) p->heldBytes += held->extended_buf[i]->size;
    return p;
}

std::shared_ptr<const YcbcrPlanes> hwPlanesOf(const AVFrame* f, std::shared_ptr<std::atomic<int>> kept) {
    if (!f->hw_frames_ctx) return nullptr;
    const auto* fc = reinterpret_cast<const AVHWFramesContext*>(f->hw_frames_ctx->data);
    auto p = std::make_shared<YcbcrPlanes>();
    if (!ycbcrLayout(f, fc->sw_format, *p)) return nullptr;
    AVFrame* clone = av_frame_clone(f);
    if (!clone) return nullptr;
    if (kept) ++*kept;
    p->hw = std::shared_ptr<const AVFrame>(clone, [kept](const AVFrame* fr) {
        AVFrame* g = const_cast<AVFrame*>(fr);
        av_frame_free(&g);
        if (kept) --*kept;
    });
    p->hwType = av_hwdevice_get_type_name(fc->device_ctx->type);
    if (!p->hwType) p->hwType = "";
    p->copied = std::make_shared<YcbcrPlanes::Copied>();
    p->gpuKept = std::make_shared<YcbcrPlanes::GpuKept>();
    return p;
}

const YcbcrPlanes* planesInMemory(const YcbcrPlanes& p) {
    if (!p.hw) return &p;
    if (!p.copied) return nullptr;
    std::lock_guard lock(p.copied->mutex);
    if (!p.copied->tried) {
        p.copied->tried = true;
        const auto* fc = reinterpret_cast<const AVHWFramesContext*>(p.hw->hw_frames_ctx->data);
        std::shared_ptr<AVFrame> sw(av_frame_alloc(), [](AVFrame* fr) { av_frame_free(&fr); });
        if (sw) sw->format = fc->sw_format;
        if (sw && av_hwframe_transfer_data(sw.get(), p.hw.get(), 0) >= 0 && av_frame_copy_props(sw.get(), p.hw.get()) >= 0) {
            countHwFrameCopy();
            p.copied->planes = ycbcrPlanesOf(sw.get());
        }
    }
    return p.copied->planes.get();
}

const AVFrame* VideoDecoder::inMemory(const AVFrame* f) {
    if (!f->hw_frames_ctx) return f;
    if (!hwTransfer_) hwTransfer_ = av_frame_alloc();
    if (!hwTransfer_) return nullptr;
    av_frame_unref(hwTransfer_);
    if (av_hwframe_transfer_data(hwTransfer_, f, 0) < 0 || av_frame_copy_props(hwTransfer_, f) < 0) {
        hwBroken_ = true;  // frameAt reopens the stream in software
        return nullptr;
    }
    countHwFrameCopy();
    return hwTransfer_;
}

bool VideoDecoder::uploadForTesting(AVFrame* f) {
    if (f->hw_frames_ctx) return true;
    const bool multiplane = hwUpload_ == "vulkan-multiplane";
    if (hwUpload_ != "vulkan" && !multiplane) return false;
    AVBufferRef* device = hwDevice(AV_HWDEVICE_TYPE_VULKAN);
    if (!device) return false;
    if (hwUploadFrames_) {  // (one set of frames for the stream's size and format)
        const auto* fc = reinterpret_cast<const AVHWFramesContext*>(hwUploadFrames_->data);
        if (fc->width != f->width || fc->height != f->height || fc->sw_format != f->format) av_buffer_unref(&hwUploadFrames_);
    }
    if (!hwUploadFrames_) {
        AVBufferRef* ref = av_hwframe_ctx_alloc(device);
        if (!ref) return false;
        auto* fc = reinterpret_cast<AVHWFramesContext*>(ref->data);
        fc->format = AV_PIX_FMT_VULKAN;
        fc->sw_format = AVPixelFormat(f->format);
        fc->width = f->width, fc->height = f->height;
#ifdef MONTAGE_HW_VULKAN
        if (!multiplane) static_cast<AVVulkanFramesContext*>(fc->hwctx)->flags = AV_VK_FRAME_FLAG_DISABLE_MULTIPLANE;
#endif
        if (av_hwframe_ctx_init(ref) < 0) {
            av_buffer_unref(&ref);
            return false;
        }
        hwUploadFrames_ = ref;
    }
    AVFrame* hw = av_frame_alloc();
    if (!hw || av_hwframe_get_buffer(hwUploadFrames_, hw, 0) < 0 || av_hwframe_transfer_data(hw, f, 0) < 0 || av_frame_copy_props(hw, f) < 0) {
        av_frame_free(&hw);
        return false;
    }
#ifdef MONTAGE_HW_VULKAN
    // (FFmpeg's upload may still be reading the decoded frame, which the decoder reuses: done before it goes.)
    if (!vulkanFrameWait(hw, uint64_t(5) * 1000000000)) {
        av_frame_free(&hw);
        return false;
    }
#endif
    av_frame_unref(f);
    av_frame_move_ref(f, hw);
    av_frame_free(&hw);
    return true;
}

bool deinterlaceFrame(AVFrame* f) {
    const int dominance = fieldDominance(f);
    if (!dominance || f->height < 3) return false;
    const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(AVPixelFormat(f->format));
    if (!d || (d->flags & (AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_BITSTREAM | AV_PIX_FMT_FLAG_BE | AV_PIX_FMT_FLAG_RGB)) ||
        d->comp[0].depth > 16 || av_frame_make_writable(f) < 0)
        return false;
    const bool wide = d->comp[0].depth > 8;
    const int threshold = 8 << std::max(0, d->comp[0].depth - 8);
    bool changed = false;
    for (int p = 0; p < 4 && f->data[p]; ++p) {
        const int bytes = av_image_get_linesize(AVPixelFormat(f->format), f->width, p);
        if (bytes <= 0) continue;
        const int rows = (p == 1 || p == 2) ? AV_CEIL_RSHIFT(f->height, d->log2_chroma_h) : f->height;
        changed |= wide ? deinterlacePlane<uint16_t>(f->data[p], f->linesize[p], bytes / 2, rows, dominance == 1, threshold)
                        : deinterlacePlane<uint8_t>(f->data[p], f->linesize[p], bytes, rows, dominance == 1, threshold);
    }
    return changed;
}

Frame16Ptr VideoDecoder::convert(const AVFrame* in, double pts, int w, int h, bool hq, bool planes) {
    // ProRes RAW is developed first (RGB48, ACEScct), at half size when it is shown that small.
    std::unique_ptr<AVFrame, void (*)(AVFrame*)> developed(nullptr, [](AVFrame* fr) { av_frame_free(&fr); });
    if (proResRaw_ && in->hw_frames_ctx && !(in = inMemory(in))) return nullptr;
    if (proResRaw_) {
        const int tw = w > 0 ? w : dispW_, th = h > 0 ? h : dispH_;
        developed.reset(developProResRawFrame(in, rawSettings_, rotation_ % 180 ? th : tw, rotation_ % 180 ? tw : th));
        if (developed) in = developed.get();
    }
    // Interlaced pictures are deinterlaced on a copy first, in their own format.
    std::unique_ptr<AVFrame, void (*)(AVFrame*)> deint(nullptr, [](AVFrame* fr) { av_frame_free(&fr); });
    const AVFrame* f = in;
    // Interpret Footage can say the frames are progressive, or which field comes first, whatever their flags say.
    // (Woven with its pulldown removed, it is whole.)
    const int dominance = pulldown_ || fields_ == "progressive" ? 0 : fields_ == "upper" ? 1 : fields_ == "lower" ? 2 : fieldDominance(in);
    // A hardware frame stays in the device's memory only as the GPU takes it, its planes as they are (below); one
    // with work to do on it here is copied back first.
    if (in->hw_frames_ctx && (dominance || (!stereo_.empty() && stereo_ != "mv")) && !(in = inMemory(in))) return nullptr;
    if (dominance) {
        deint.reset(av_frame_clone(in));
        if (deint) setFieldDominance(deint.get(), dominance);
        if (deint && deinterlaceFrame(deint.get())) f = deint.get();
    }
    // Stereoscopic footage: the eye's half of the frame (squeezed halves are stretched back by the scaling below).
    std::unique_ptr<AVFrame, void (*)(AVFrame*)> eyeFrame(nullptr, [](AVFrame* fr) { av_frame_free(&fr); });
    if (!stereo_.empty() && stereo_ != "mv" && f->width > 1 && f->height > 1) {  // (an MV-HEVC view is the eye whole)
        eyeFrame.reset(av_frame_clone(f));
        if (AVFrame* e = eyeFrame.get()) {
            // Where the eyes meet, on a whole chroma sample (an odd offset would split packed 4:2:2 pairs).
            const AVPixFmtDescriptor* pd = av_pix_fmt_desc_get(AVPixelFormat(e->format));
            if (stereo_.rfind("sbs", 0) == 0) {
                int half = e->width / 2;
                if (pd && pd->log2_chroma_w > 0) half &= ~1;
                if (eye_) e->crop_left += size_t(half);
                else e->crop_right += size_t(e->width - half);
            } else {
                int half = e->height / 2;
                if (pd && pd->log2_chroma_h > 0) half &= ~1;
                if (eye_) e->crop_top += size_t(half);
                else e->crop_bottom += size_t(e->height - half);
            }
            if (av_frame_apply_cropping(e, AV_FRAME_CROP_UNALIGNED) == 0) f = e;
        }
    }
    if (w <= 0) w = dispW_;
    if (h <= 0) h = dispH_;
    int sw = (rotation_ % 180) ? h : w;
    int sh = (rotation_ % 180) ? w : h;
    std::shared_ptr<Frame16> out;
    // (Not when a high-quality frame is resized: both sides then take the scaler's picture, from the frame converted at
    // its own size down to half, straight from Y′CbCr below that.)
    // (A hardware frame's kept in the device's memory while this decoder holds fewer than kMaxKeptHwFrames of them, the
    // frame cache's; past that, copied back and its planes taken from memory.)
    const bool asPlanes = planes && !rotation_ && !mirrored_ && alpha_.empty() && !(hq && (sw != f->width || sh != f->height));
    auto takePlanes = [&](std::shared_ptr<const YcbcrPlanes> yc) {
        if (!yc) return;
        out = std::make_shared<Frame16>();
        out->width = sw, out->height = sh;
        out->planes = std::move(yc);
    };
    if (asPlanes && f->hw_frames_ctx && hwKept_->load() < kMaxKeptHwFrames) takePlanes(hwPlanesOf(f, hwKept_));
    if (!out && f->hw_frames_ctx && !(f = inMemory(f))) return nullptr;
    if (!out && asPlanes) takePlanes(ycbcrPlanesOf(f));
    std::vector<float> rgba;
    if (!out) out = floatRgba(f, rgba) ? halfFrame(rgba.data(), f->width, f->height, sw, sh, pts) : convertFixed(f, pts, sw, sh, hq);
    if (!out) return nullptr;
    if (!alpha_.empty()) interpretAlpha(*out, alpha_);
    out->pts = pts / timeScale_;
#ifdef AV_FRAME_FLAG_CORRUPT
    out->damaged = in->decode_error_flags != 0 || (in->flags & AV_FRAME_FLAG_CORRUPT);
#else
    out->damaged = in->decode_error_flags != 0;
#endif
    if (mirrored_) mirrorFrame(*out);
    if (rotation_) {
        auto rotated = std::make_shared<Frame16>(rotateFrame(*out, rotation_));
        rotated->pts = out->pts;
        return rotated;
    }
    return out;
}

// A 16-bit RGBA frame resized to `w` x `h` by the scaler's bicubic (null if the scaler cannot).
std::shared_ptr<Frame16> VideoDecoder::resizeRgba64(const Frame16& in, int w, int h) {
    const int key[4] = {in.width, in.height, w, h};
    if (!resize_ || !std::equal(key, key + 4, resizeKey_)) {
        if (resize_) sws_freeContext(resize_);
        resize_ = sws_alloc_context();
        if (!resize_) return nullptr;
        av_opt_set_int(resize_, "srcw", in.width, 0);
        av_opt_set_int(resize_, "srch", in.height, 0);
        av_opt_set_int(resize_, "src_format", AV_PIX_FMT_RGBA64LE, 0);
        av_opt_set_int(resize_, "dstw", w, 0);
        av_opt_set_int(resize_, "dsth", h, 0);
        av_opt_set_int(resize_, "dst_format", AV_PIX_FMT_RGBA64LE, 0);
        av_opt_set_int(resize_, "sws_flags", SWS_BICUBIC | SWS_ACCURATE_RND, 0);
        av_opt_set_int(resize_, "threads", std::clamp(int(std::thread::hardware_concurrency()), 1, 8), 0);
        if (sws_init_context(resize_, nullptr, nullptr) < 0) {
            sws_freeContext(resize_);
            resize_ = nullptr;
            return nullptr;
        }
        std::copy(key, key + 4, resizeKey_);
    }
    auto out = std::make_shared<Frame16>();
    out->width = w, out->height = h, out->pts = in.pts;
    out->px.resize(size_t(w) * size_t(h) * 4);
    const uint8_t* src[4] = {reinterpret_cast<const uint8_t*>(in.px.data()), nullptr, nullptr, nullptr};
    const int srcStride[4] = {in.width * 8, 0, 0, 0};
    uint8_t* dst[4] = {reinterpret_cast<uint8_t*>(out->px.data()), nullptr, nullptr, nullptr};
    const int dstStride[4] = {w * 8, 0, 0, 0};
    if (sws_scale(resize_, src, srcStride, 0, in.height, dst, dstStride) != h) return nullptr;
    return out;
}

// The picture `f` scaled to `sw` x `sh` 16-bit RGBA by FFmpeg's scaler.
std::shared_ptr<Frame16> VideoDecoder::convertFixed(const AVFrame* f, double pts, int sw, int sh, bool hq) {
    // High quality at the picture's own size: Y′CbCr the GPU takes is converted as the GPU converts it (exactly; the
    // scaler takes 8-bit samples a little short of their range), so either renders the same frame.
    // At other sizes down to half, converted so at its own and then resized (the scaler's bicubic): one chroma filter
    // at every size, so a frame at 99 % differs from the one at 100 % only by the resize. (Smaller, where the chroma is
    // averaged away, the scaler takes the Y′CbCr straight to that size: a 6K or 8K frame is not converted whole.)
    // With exact Y′CbCr asked for (media/YcbcrExact.h), so at every size and quality, the matrix in double precision.
    const bool exact = exactYcbcr();
    if ((hq && sw * 2 >= f->width && sh * 2 >= f->height) || exact)
        if (std::shared_ptr<const YcbcrPlanes> yc = ycbcrPlanesOf(f)) {
            auto out = std::make_shared<Frame16>();
            out->width = f->width, out->height = f->height, out->pts = pts;
            out->px.resize(size_t(f->width) * size_t(f->height) * 4);
            ycbcrToRgba16(*yc, out->px.data(), exact);
            if (sw == f->width && sh == f->height) return out;
            if (auto resized = resizeRgba64(*out, sw, sh)) return resized;
        }
    bool fullRange = f->color_range == AVCOL_RANGE_JPEG;
    AVPixelFormat srcFmt = dejpeg(AVPixelFormat(f->format), fullRange);
    const int flags = hq ? (SWS_BICUBIC | SWS_ACCURATE_RND | SWS_FULL_CHR_H_INT) : bilinearRgba64Sound() ? SWS_BILINEAR : SWS_BICUBIC;
    // Chroma sited where the frame says (in 1/256 luma pixels), so the GPU's conversion of the planes matches.
    float chromaX = 0, chromaY = 0;
    if (const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(srcFmt)) chromaSiting(f, d->log2_chroma_w, d->log2_chroma_h, chromaX, chromaY);
    const int key[8] = {f->width, f->height, int(srcFmt), sw, sh, flags, int(std::lround(chromaX * 256)), int(std::lround(chromaY * 256))};
    if (!sws_ || !std::equal(key, key + 8, swsKey_)) {
        // A slice-threaded context: converting a 4K frame to 16-bit RGBA is
        // otherwise a large share of a frame's time on one core.
        if (sws_) sws_freeContext(sws_);
        sws_ = sws_alloc_context();
        if (!sws_) return nullptr;
        av_opt_set_int(sws_, "srcw", f->width, 0);
        av_opt_set_int(sws_, "srch", f->height, 0);
        av_opt_set_int(sws_, "src_format", srcFmt, 0);
        av_opt_set_int(sws_, "dstw", sw, 0);
        av_opt_set_int(sws_, "dsth", sh, 0);
        av_opt_set_int(sws_, "dst_format", AV_PIX_FMT_RGBA64LE, 0);
        av_opt_set_int(sws_, "sws_flags", flags, 0);
        av_opt_set_int(sws_, "src_h_chr_pos", key[6], 0);
        av_opt_set_int(sws_, "src_v_chr_pos", key[7], 0);
        av_opt_set_int(sws_, "threads", std::clamp(int(std::thread::hardware_concurrency()), 1, 8), 0);
        if (sws_init_context(sws_, nullptr, nullptr) < 0) {
            sws_freeContext(sws_);
            sws_ = nullptr;
            return nullptr;
        }
        std::copy(key, key + 8, swsKey_);
    }
    int cs = SWS_CS_DEFAULT;
    switch (f->colorspace) {
        case AVCOL_SPC_BT709: cs = SWS_CS_ITU709; break;
        case AVCOL_SPC_BT470BG:
        case AVCOL_SPC_SMPTE170M: cs = SWS_CS_ITU601; break;
        case AVCOL_SPC_SMPTE240M: cs = SWS_CS_SMPTE240M; break;
        case AVCOL_SPC_BT2020_NCL:
        case AVCOL_SPC_BT2020_CL: cs = SWS_CS_BT2020; break;
        default: cs = f->height >= 720 ? SWS_CS_ITU709 : SWS_CS_ITU601; break;
    }
    const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(srcFmt);
    bool isRgb = desc && (desc->flags & AV_PIX_FMT_FLAG_RGB);
    if (!isRgb)
        sws_setColorspaceDetails(sws_, sws_getCoefficients(cs), fullRange ? 1 : 0, sws_getCoefficients(SWS_CS_DEFAULT),
                                 1, 0, 1 << 16, 1 << 16);
    auto out = std::make_shared<Frame16>();
    out->width = sw;
    out->height = sh;
    out->pts = pts;
    out->px.resize(size_t(sw) * size_t(sh) * 4);
    uint8_t* dst[4] = {reinterpret_cast<uint8_t*>(out->px.data()), nullptr, nullptr, nullptr};
    int dstStride[4] = {sw * 8, 0, 0, 0};
    // The threaded path needs reference-counted frames (decoders give those);
    // the source is relabelled with the format the context was made for.
    bool converted = false;
    if (f->buf[0]) {
        AVFrame* src = av_frame_clone(f);
        AVFrame* dstFrame = av_frame_alloc();
        if (src && dstFrame) {
            src->format = srcFmt;
            dstFrame->format = AV_PIX_FMT_RGBA64LE;
            dstFrame->width = sw;
            dstFrame->height = sh;
            // Our buffer, wrapped without ownership (a frame without buf[0] would be
            // given a buffer of the scaler's own).
            dstFrame->buf[0] = av_buffer_create(dst[0], size_t(dstStride[0]) * size_t(sh), [](void*, uint8_t*) {}, nullptr, 0);
            dstFrame->data[0] = dst[0];
            dstFrame->linesize[0] = dstStride[0];
            converted = dstFrame->buf[0] && sws_scale_frame(sws_, dstFrame, src) >= 0 && dstFrame->data[0] == dst[0];
        }
        av_frame_free(&src);
        av_frame_free(&dstFrame);
    }
    if (!converted) sws_scale(sws_, f->data, f->linesize, 0, f->height, dst, dstStride);
    return out;
}

bool VideoDecoder::rawFrame(int width, int height, std::string* error, int format) {
    if (format < 0) format = AV_PIX_FMT_RGB48;
    if (!raw_ || raw_->width != width || raw_->height != height || raw_->format != format) {
        if (raw_) av_frame_free(&raw_);
        raw_ = av_frame_alloc();
        if (!raw_) return false;
        raw_->format = format;  // host byte order (RGB48 as LibRaw writes it)
        raw_->width = width;
        raw_->height = height;
        raw_->color_range = AVCOL_RANGE_JPEG;
        if (av_frame_get_buffer(raw_, 0) < 0) {
            if (error) *error = "Out of memory developing " + path_;
            av_frame_free(&raw_);
            return false;
        }
    }
    return true;
}

bool VideoDecoder::loadRaw(const RawImage& img, std::string* error) {
    if (!rawFrame(img.width, img.height, error)) return false;
    for (int y = 0; y < img.height; ++y)
        std::memcpy(raw_->data[0] + size_t(y) * size_t(raw_->linesize[0]), img.rgb.data() + size_t(y) * size_t(img.width) * 3,
                    size_t(img.width) * 3 * sizeof(uint16_t));
    return true;
}

Frame16Ptr VideoDecoder::frameAt(double t, int targetW, int targetH, bool highQuality, bool planes) {
    if (mlv_) {
        // The frame shown at `t` (media time), developed once and kept while it is asked for again; at half size when
        // the sensor's samples (not the stretched picture's) are shown at half or less, or Interpret Footage asks for half.
        const int n = std::clamp(int(std::floor(std::max(0.0, t) * timeScale_ * fps_ + 1e-6)), 0, std::max(0, mlv_->info().frames - 1));
        if (targetW <= 0) targetW = dispW_;
        if (targetH <= 0) targetH = dispH_;
        int fullW = 0, fullH = 0;
        mlvPictureSize(mlv_->info(), false, fullW, fullH);
        const bool half = rawSettings_.half || (targetW * 2 <= fullW && targetH * 2 <= fullH);
        if (n != rawFrame_ || half != rawHalf_ || !raw_) {
            RawSettings s = rawSettings_;
            s.half = half;
            int w = 0, h = 0;
            mlvPictureSize(mlv_->info(), half, w, h);
            std::string err;
            rawFrame_ = -1;
            // (developed straight into the frame converted from)
            if (!rawFrame(w, h, &err) ||
                !mlv_->develop(n, s, reinterpret_cast<uint16_t*>(raw_->data[0]), raw_->linesize[0] / ptrdiff_t(sizeof(uint16_t)), &err))
                return nullptr;
            rawFrame_ = n;
            rawHalf_ = half;
            stillFrame_.reset();
        }
        if (!stillFrame_ || stillFrame_->width != targetW || stillFrame_->height != targetH || (highQuality && !stillHq_)) {
            stillFrame_ = convert(raw_, double(n) / fps_, targetW, targetH, highQuality);
            stillHq_ = highQuality;
        }
        curPts_ = double(n) / fps_;
        return stillFrame_;
    }
    if (jxs_) {
        // The frame shown at `t`, decoded once and kept while it is asked for again.
        const int64_t n = std::clamp(int64_t(std::floor(std::min(std::max(0.0, t) * timeScale_ * fps_ + 1e-6, 1e15))), int64_t(0),
                                     std::max<int64_t>(0, jxs_->info().frames - 1));
        if (targetW <= 0) targetW = dispW_;
        if (targetH <= 0) targetH = dispH_;
        if (n != rawFrame_ || !raw_) {
            if (!raw_ && !(raw_ = av_frame_alloc())) return nullptr;
            rawFrame_ = -1;
            if (!jxs_->frame(n, raw_)) return nullptr;
            rawFrame_ = n;
            stillFrame_.reset();
        }
        if (!stillFrame_ || stillFrame_->width != targetW || stillFrame_->height != targetH || (highQuality && !stillHq_) ||
            (stillFrame_->planes && !planes)) {
            stillFrame_ = convert(raw_, double(n) / fps_, targetW, targetH, highQuality, planes);
            stillHq_ = highQuality;
        }
        curPts_ = double(n) / fps_;
        return stillFrame_;
    }
    if (av2_) {
        // The frame shown at `t`, decoded once and kept while it is asked for again.
        const int64_t n = std::clamp(int64_t(std::floor(std::min(std::max(0.0, t) * timeScale_ * fps_ + 1e-6, 1e15))), int64_t(0),
                                     std::max<int64_t>(0, av2_->info().frames - 1));
        if (targetW <= 0) targetW = dispW_;
        if (targetH <= 0) targetH = dispH_;
        if (n != rawFrame_ || !raw_) {
            if (!raw_ && !(raw_ = av_frame_alloc())) return nullptr;
            rawFrame_ = -1;
            if (!av2_->frame(n, raw_)) return nullptr;
            rawFrame_ = n;
            stillFrame_.reset();
        }
        if (!stillFrame_ || stillFrame_->width != targetW || stillFrame_->height != targetH || (highQuality && !stillHq_) ||
            (stillFrame_->planes && !planes)) {
            stillFrame_ = convert(raw_, double(n) / fps_, targetW, targetH, highQuality, planes);
            stillHq_ = highQuality;
        }
        curPts_ = double(n) / fps_;
        return stillFrame_;
    }
    if (imf_) {
        // The frame shown at `t`, decoded once and kept while it is asked for again, its codes scaled to 16 bits (ACES:
        // its half floats kept as they are).
        const int64_t n = std::clamp(int64_t(std::floor(std::min(std::max(0.0, t) * timeScale_ * fps_ + 1e-6, 1e15))), int64_t(0),
                                     std::max<int64_t>(0, imf_->frames() - 1));
        if (targetW <= 0) targetW = dispW_;
        if (targetH <= 0) targetH = dispH_;
        if (imf_->imfAces()) {
            if (n != rawFrame_ || exrRgba_.empty()) {
                std::vector<uint8_t> bytes;
                AcesContainerInfo info;
                exrRgba_.clear();
                if (!imf_->frame(n, bytes) || !readAcesContainer(bytes.data(), bytes.size(), info, &exrRgba_)) {
                    exrRgba_.clear();
                    return nullptr;
                }
                exrW_ = info.width, exrH_ = info.height;
                rawFrame_ = n;
                stillFrame_.reset();
            }
            if (!stillFrame_ || stillFrame_->width != targetW || stillFrame_->height != targetH)
                stillFrame_ = halfFrame(exrRgba_.data(), exrW_, exrH_, targetW, targetH, double(n) / fps_);
            curPts_ = double(n) / fps_;
            return stillFrame_;
        }
        if (n != rawFrame_ || !raw_) {
            std::vector<uint8_t> cs;
            std::vector<uint16_t> rgb;
            int w = 0, h = 0, components = 0, bits = 0;
            std::string err;
            if (!imf_->frame(n, cs, &err) || !decodeJpeg2000(cs.data(), cs.size(), rgb, w, h, components, bits, &err) || components != 3 ||
                bits < 1 || bits > 16 || !rawFrame(w, h, &err, AV_PIX_FMT_RGBA64))
                return nullptr;
            const uint32_t top = (1u << bits) - 1;
            parallelRows(h, [&](int y0, int y1) {
                for (int y = y0; y < y1; ++y) {
                    auto* o = reinterpret_cast<uint16_t*>(raw_->data[0] + size_t(y) * size_t(raw_->linesize[0]));
                    const uint16_t* q = &rgb[size_t(y) * size_t(w) * 3];
                    for (int x = 0; x < w; ++x) {
                        for (int c = 0; c < 3; ++c) o[4 * x + c] = uint16_t((std::min<uint32_t>(q[3 * x + c], top) * 65535u + top / 2) / top);
                        o[4 * x + 3] = 65535;
                    }
                }
            });
            rawFrame_ = n;
            stillFrame_.reset();
        }
        if (!stillFrame_ || stillFrame_->width != targetW || stillFrame_->height != targetH || (highQuality && !stillHq_)) {
            stillFrame_ = convert(raw_, double(n) / fps_, targetW, targetH, highQuality);
            stillHq_ = highQuality;
        }
        curPts_ = double(n) / fps_;
        return stillFrame_;
    }
    if (exr_) {
        // The frame shown at `t`, read once and kept while it is asked for again. Its values are kept as they are, past
        // 0..1 too, as half floats (straight alpha: OpenEXR keeps colour premultiplied).
        const ImageSequence& seq = *exr_;
        const int n = seq.first + std::clamp(int(std::floor(std::max(0.0, t) * fps_ + 1e-6)), 0, seq.frames() - 1);
        if (targetW <= 0) targetW = dispW_;
        if (targetH <= 0) targetH = dispH_;
        if (n != rawFrame_ || exrRgba_.empty()) {
            std::string err;
            exrRgba_.clear();
            if (!readExrLayer(exrFile_.empty() ? imageSequenceFrame(seq, n) : exrFile_, exrLayer_, exrW_, exrH_, exrRgba_, &err) ||
                exrRgba_.size() != size_t(exrW_) * size_t(exrH_) * 4) {
                exrRgba_.clear();
                return nullptr;
            }
            // (Unless Interpret Footage says its colour is straight already, or its alpha is to be ignored.)
            if (alpha_.empty() || alpha_ == "premultiplied")
                parallelRows(exrH_, [&](int y0, int y1) {
                    for (int y = y0; y < y1; ++y) {
                        float* q = &exrRgba_[size_t(y) * size_t(exrW_) * 4];
                        for (int x = 0; x < exrW_; ++x, q += 4)
                            if (q[3] > 0 && q[3] != 1) q[0] /= q[3], q[1] /= q[3], q[2] /= q[3];
                    }
                });
            rawFrame_ = n;
            stillFrame_.reset();
        }
        if (!stillFrame_ || stillFrame_->width != targetW || stillFrame_->height != targetH) {
            auto made = halfFrame(exrRgba_.data(), exrW_, exrH_, targetW, targetH, double(n - seq.first) / fps_ / timeScale_);
            if (alpha_ == "ignore" || alpha_ == "invert") interpretAlpha(*made, alpha_);
            stillFrame_ = made;
        }
        curPts_ = double(n - seq.first) / fps_;
        return stillFrame_;
    }
    if (jxl_ || jxlAnimation_ || !jxlFile_.empty()) {
        // The frame shown at `t` (a run's, an animation's by its frames' durations, or the still), read once and kept
        // while it is asked for again, its values as they are (straight alpha).
        // (`t` and the frame's time in the clip's time; curPts_ in the file's, as position() expects)
        int n = 0;
        double pts = 0;
        if (jxl_) {
            n = jxl_->first + std::clamp(int(std::floor(std::max(0.0, t) * timeScale_ * fps_ + 1e-6)), 0, jxl_->frames() - 1);
            pts = double(n - jxl_->first) / fps_;
        } else if (jxlAnimation_) {
            n = jxlAnimation_->info().frameAt(std::max(0.0, t) * timeScale_);
            pts = jxlAnimation_->info().frameStart(n);
        }
        if (targetW <= 0) targetW = dispW_;
        if (targetH <= 0) targetH = dispH_;
        if (n != rawFrame_ || exrRgba_.empty()) {
            std::string err;
            bool premultiplied = false;
            std::vector<float>().swap(exrRgba_);  // (freed, not kept beside the frame being decoded)
            bool ok = false;
            if (jxlAnimation_) {
                premultiplied = jxlAnimation_->info().alphaPremultiplied;
                ok = jxlAnimation_->frame(n, exrW_, exrH_, exrRgba_, &err);
            } else {
                ok = readJxlFrame(jxl_ ? imageSequenceFrame(*jxl_, n) : jxlFile_, 0, exrW_, exrH_, exrRgba_, &premultiplied, &err);
            }
            if (!ok || exrRgba_.size() != size_t(exrW_) * size_t(exrH_) * 4) {
                exrRgba_.clear();
                return nullptr;
            }
            // Straight colour: a premultiplied file's (as it says, or as Interpret Footage says) divided by its alpha.
            if ((alpha_.empty() && premultiplied) || alpha_ == "premultiplied")
                parallelRows(exrH_, [&](int y0, int y1) {
                    for (int y = y0; y < y1; ++y) {
                        float* q = &exrRgba_[size_t(y) * size_t(exrW_) * 4];
                        for (int x = 0; x < exrW_; ++x, q += 4)
                            if (q[3] > 0 && q[3] != 1) q[0] /= q[3], q[1] /= q[3], q[2] /= q[3];
                    }
                });
            rawFrame_ = n;
            stillFrame_.reset();
        }
        if (!stillFrame_ || stillFrame_->width != targetW || stillFrame_->height != targetH) {
            auto made = halfFrame(exrRgba_.data(), exrW_, exrH_, targetW, targetH, pts / timeScale_);
            if (alpha_ == "ignore" || alpha_ == "invert") interpretAlpha(*made, alpha_);
            stillFrame_ = made;
        }
        curPts_ = pts;
        return stillFrame_;
    }
    if (rawSequence_) {
        // The frame of the run shown at `t`, developed once and kept while it is asked for again.
        const ImageSequence& seq = *rawSequence_;
        const int n = seq.first + std::clamp(int(std::floor(std::max(0.0, t) * fps_ + 1e-6)), 0, seq.frames() - 1);
        if (targetW <= 0) targetW = dispW_;
        if (targetH <= 0) targetH = dispH_;
        if (n != rawFrame_) {
            RawImage img;
            std::string err;
            // (a render's cancel heard while a frame develops)
            if (!developRaw(imageSequenceFrame(seq, n), img, &err, rawSettings_, currentExpressionContext().cancel) || !loadRaw(img, &err)) return nullptr;
            rawFrame_ = n;
            stillFrame_.reset();
        }
        if (!stillFrame_ || stillFrame_->width != targetW || stillFrame_->height != targetH)
            stillFrame_ = convert(raw_, double(n - seq.first) / fps_, targetW, targetH, true);
        curPts_ = double(n - seq.first) / fps_;
        return stillFrame_;
    }
    if (vector_) {
        Frame16Ptr f = renderVector(*vector_, t, targetW, targetH);
        if (f) curPts_ = f->pts;
        return f;
    }
    if (raw_) {
        if (targetW <= 0) targetW = dispW_;
        if (targetH <= 0) targetH = dispH_;
        if (!stillFrame_ || stillFrame_->width != targetW || stillFrame_->height != targetH) stillFrame_ = convert(raw_, 0, targetW, targetH, true);
        curPts_ = 0;
        return stillFrame_;
    }
    t *= timeScale_;  // a conformed file's own time
    if (hwBroken_) {
        // A hardware frame could not be read back: continue in software.
        hwBroken_ = false;
        freeCodec();
        if (!openCodec(false, nullptr)) return nullptr;
        seek(std::max(0.0, t));
    }
    if (!ctx_) return nullptr;
    if (targetW <= 0) targetW = dispW_;
    if (targetH <= 0) targetH = dispH_;

    if (still_) {
        if (!stillFrame_ || stillFrame_->width != targetW || stillFrame_->height != targetH) {
            if (!haveCur_) {
                // The picture as opened; else sought back to; else from a fresh open
                // (FFmpeg's image demuxer reads a JPEG as finished after a seek).
                haveCur_ = decodeNext(cur_);
                if (!haveCur_) {
                    seek(0);
                    haveCur_ = decodeNext(cur_);
                }
                if (!haveCur_ && open(std::string(path_), nullptr)) haveCur_ = decodeNext(cur_);
                if (haveCur_) curPts_ = 0;
            }
            if (!haveCur_) return nullptr;
            stillFrame_ = convert(cur_, 0, targetW, targetH, true);
        }
        return stillFrame_;
    }

    if (pulldown_) {
        // Pulldown removed (media/Pulldown.h): the frame woven from the fields its cadence gives, kept while it is asked
        // for again.
        const std::vector<PulldownFrame>& map = pulldown_->frames;
        const int64_t n = pulldown_->frameAt(std::max(0.0, t) * fps_);
        if (n < 0) return nullptr;
        if (n != wovenIndex_ || !woven_) {
            const PulldownFrame& pf = map[size_t(n)];
            av_frame_free(&woven_);
            wovenIndex_ = -1;
            // (decoded in file order, so the decoder runs forward)
            AVFrame* fields[2] = {nullptr, nullptr};
            const int64_t which[2] = {pf.first, pf.second};
            const int order = pf.first >= 0 && pf.second >= 0 && pf.second < pf.first ? 1 : 0;
            for (int k = 0; k < 2; ++k) {
                const int at = order ? 1 - k : k;
                if (which[at] < 0) continue;
                if (k == 1 && which[at] == which[1 - at] && fields[1 - at]) {
                    fields[at] = av_frame_clone(fields[1 - at]);
                    continue;
                }
                if (const AVFrame* d = decodedAt((double(which[at]) + 0.25) / std::max(1.0, fps_), nullptr))
                    if ((d = inMemory(d))) fields[at] = av_frame_clone(d);
            }
            if (fields[0] || fields[1]) woven_ = weaveFields(fields[0], fields[1], pf.topFirst);
            av_frame_free(&fields[0]);
            av_frame_free(&fields[1]);
            if (!woven_) return nullptr;
            wovenIndex_ = n;
        }
        return convert(woven_, pulldown_->startOf(n) / std::max(1.0, fps_), targetW, targetH, highQuality, planes);
    }
    double pts = 0;
    const AVFrame* f = decodedAt(t, &pts);
    return f ? convert(f, pts, targetW, targetH, highQuality, planes) : nullptr;
}

double VideoDecoder::ahead(double t) const {
    if (!ctx_ || pulldown_) return position() >= 0 && position() <= t + 0.05 && t - position() < 2.0 ? std::max(0.0, t - position()) : -1;
    const double at = t * timeScale_, eps = 0.25 / std::max(1.0, fps_);
    if (!haveCur_ || curPts_ > at + eps) return -1;
    if (haveNext_ ? nextPts_ > at + eps : ended_) return 0;
    const double from = haveNext_ ? nextPts_ : curPts_;
    return at - from < 2.0 ? std::max(0.0, at - from) / timeScale_ : -1;
}

const AVFrame* VideoDecoder::decodedAt(double t, double* pts) {
    using Clock = std::chrono::steady_clock;
    // (a drive that went away may be back)
    if (stoodIn() && Clock::now() >= retryAt_) ended_ = false;
    double at = 0;
    const AVFrame* f = readTo(t, &at);
    // Where a read failed, the file goes on: it is sought again at once, then after a moment, and after a while when it
    // still cannot be read. Only where it says it has more than there is of it, and stops at the same frame each time, has
    // it been cut off there.
    AVFrame* held = nullptr;
    double heldAt = 0;
    for (int tries = 0; readFailed_ && !haveNext_ && !ended_; ++tries) {
        const bool device = fmt_->pb && fmt_->pb->error < 0;
        const double stopped = haveCur_ ? curPts_ : -1;
        if (haveCur_ && (!held || curPts_ >= heldAt)) {
            av_frame_free(&held);
            held = av_frame_clone(cur_), heldAt = curPts_;
        }
        if (device && tries > 0) {
            if (tries == 3) {
                ended_ = true;
                retryAt_ = Clock::now() + std::chrono::seconds(1);
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(tries == 1 ? 100 : 400));
        }
        haveCur_ = haveNext_ = false;  // (so that it seeks)
        f = readTo(t, &at);
        if (device || !readFailed_ || haveNext_ || (haveCur_ && curPts_ > stopped)) continue;
        if (!fmt_->pb) break;  // (a run of stills with some missing: those after them can be there)
        ended_ = cutOff_ = true;
    }
    if (held && !haveCur_ && !haveNext_) {
        // Nothing could be read again: the last frame there was.
        av_frame_unref(cur_);
        av_frame_move_ref(cur_, held);
        haveCur_ = true, curPts_ = at = heldAt;
        f = cur_;
    }
    av_frame_free(&held);
    if (pts) *pts = at;
    return f;
}

const AVFrame* VideoDecoder::readTo(double t, double* pts) {
    const double fd = 1.0 / std::max(1.0, fps_);
    const double eps = fd * 0.25;
    auto ptsOf = [&](const AVFrame* f, double prev) {
        int64_t ts = f->best_effort_timestamp;
        if (ts == AV_NOPTS_VALUE) ts = f->pts;
        if (ts == AV_NOPTS_VALUE) return prev < 0 ? 0.0 : prev + fd;
        return double(ts) * timeBase_ - origin_;
    };

    // Same frame as last time? (However long it is held: a screen recording's last for seconds, the file's last for good.)
    if (haveCur_ && curPts_ <= t + eps && (haveNext_ ? nextPts_ > t + eps : ended_)) {
        if (pts) *pts = curPts_;
        return cur_;
    }

    bool sequential = haveCur_ && t + eps >= curPts_ && t - (haveNext_ ? nextPts_ : curPts_) < 2.0;
    if (!sequential) {
        auto isKey = [](const AVFrame* f) {
#ifdef AV_FRAME_FLAG_KEY
            return (f->flags & AV_FRAME_FLAG_KEY) != 0;
#else
            return f->key_frame != 0;
#endif
        };
        static const double backoff[] = {0.0, 1.0, 3.0, 10.0, 1e9};
        for (double b : backoff) {
            double from = std::max(0.0, t - b);
            seek(from);
            // Some containers (e.g. MPEG-TS) seek to packets that are not
            // keyframes, or past the last decodable frame. Skip to the first
            // keyframe; if none arrives before the target, retry from earlier.
            bool gotKey = false;
            while (decodeNext(next_)) {
                double pts = ptsOf(next_, -1);
                if (isKey(next_) || from <= 0) {
                    gotKey = true;
                    nextPts_ = pts;
                    break;
                }
                av_frame_unref(next_);
                if (pts > t + eps) break;
            }
            if (!gotKey) continue;
            haveNext_ = true;
            if (nextPts_ <= t + eps || from <= 0) break;  // landed before the target (or at the start)
        }
    }

    for (;;) {
        if (!haveNext_) {
            if (!decodeNext(next_)) {
                ended_ = eof_ && !readFailed_;
                break;
            }
            haveNext_ = true;
            nextPts_ = ptsOf(next_, haveCur_ ? curPts_ : -1);
        }
        if (nextPts_ <= t + eps) {
            std::swap(cur_, next_);
            haveCur_ = true;
            curPts_ = nextPts_;
            haveNext_ = false;
            av_frame_unref(next_);
        } else {
            break;
        }
    }
    if (haveCur_) {
        if (pts) *pts = curPts_;
        return cur_;
    }
    if (haveNext_) {
        if (pts) *pts = nextPts_;
        return next_;
    }
    return nullptr;
}

bool shownTurned(const AVStream* st) {
    const Turn t = streamTurn(st, {});
    return t.degrees != 0 || t.mirrored;
}

void mirrorFrame(Frame16& f) {
    parallelRows(f.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            uint16_t* row = &f.px[size_t(y) * size_t(f.width) * 4];
            for (int a = 0, b = f.width - 1; a < b; ++a, --b) std::swap_ranges(row + a * 4, row + a * 4 + 4, row + b * 4);
        }
    });
}

Frame16 rotateFrame(const Frame16& f, int degrees) {
    Frame16 out;
    degrees = ((degrees % 360) + 360) % 360;
    if (degrees == 0) return f;
    bool swap = degrees % 180 != 0;
    out.width = swap ? f.height : f.width;
    out.height = swap ? f.width : f.height;
    out.pts = f.pts;
    out.half = f.half;
    out.damaged = f.damaged;
    out.px.resize(f.px.size());
    for (int y = 0; y < f.height; ++y)
        for (int x = 0; x < f.width; ++x) {
            int nx, ny;
            if (degrees == 90) {
                nx = f.height - 1 - y;
                ny = x;
            } else if (degrees == 180) {
                nx = f.width - 1 - x;
                ny = f.height - 1 - y;
            } else {
                nx = y;
                ny = f.width - 1 - x;
            }
            std::memcpy(&out.px[(size_t(ny) * size_t(out.width) + size_t(nx)) * 4],
                        &f.px[(size_t(y) * size_t(f.width) + size_t(x)) * 4], 8);
        }
    return out;
}

// ---------------------------------------------------------------------------
// Audio

namespace {

// A Magic Lantern recording's sound (its PCM blocks, read here: FFmpeg's reader goes through every picture to reach
// them), as decodeAudioStream hands it on.
// An IMF immersive sound track file's channels (ordinal 0), or all of them folded to stereo (-1, each channel in both at
// 1/sqrt(n): a listen in the media pool, not a mix), at `sampleRate`.
bool decodeImmersiveSound(const std::string& file, const ImmersiveTrackInfo& ii, int sampleRate, int ordinal, std::vector<float>& samples,
                          int& channels, std::string* error, const std::atomic<bool>* cancel, AVChannelLayout* layoutOut,
                          const std::function<bool(std::vector<float>& samples, bool last)>* drain, double seekTo) {
    if (ordinal > 0) {
        if (error) *error = "No audio stream";
        return false;
    }
    const int n = ii.channels;
    channels = ordinal < 0 ? 2 : n;
    // (resampled in groups of up to 64 channels, as many as FFmpeg's resampler takes; an ADM file can have 128)
    const size_t nch = size_t(channels);
    const size_t groupN = (nch + 63) / 64;
    struct Cleanup {
        AVChannelLayout layout{};
        std::vector<SwrContext*> swr;
        ~Cleanup() {
            for (SwrContext*& s : swr) swr_free(&s);
            av_channel_layout_uninit(&layout);
        }
    } c;
    av_channel_layout_default(&c.layout, channels);
    if (layoutOut) av_channel_layout_copy(layoutOut, &c.layout);
    if (sampleRate != ii.sampleRate)
        for (size_t g = 0; g < groupN; ++g) {
            AVChannelLayout group{};
            av_channel_layout_default(&group, int(std::min<size_t>(64, nch - g * 64)));
            SwrContext* swr = nullptr;
            const int rc = swr_alloc_set_opts2(&swr, &group, AV_SAMPLE_FMT_FLT, sampleRate, &group, AV_SAMPLE_FMT_FLT, ii.sampleRate, 0, nullptr);
            av_channel_layout_uninit(&group);
            c.swr.push_back(swr);
            if (rc < 0 || swr_init(swr) < 0) {
                if (error) *error = "Cannot initialise resampler";
                return false;
            }
        }
    const int64_t from = std::max<int64_t>(0, std::llround(seekTo * ii.sampleRate));
    samples.clear();
    if (!drain && ii.sampleRate > 0 && sampleRate > 0) {
        const double est = double(std::max<int64_t>(0, ii.samples - from)) / ii.sampleRate * sampleRate * double(nch);
        if (std::isfinite(est) && est > 0.0) samples.reserve(size_t(std::min(est, 1e8)) + 4096);
    }
    std::vector<float> in, groupIn, tmp, out;
    const float fold = float(1 / std::sqrt(double(n)));
    auto append = [&](const float* data, int frames) {
        if (c.swr.empty()) {
            if (data) samples.insert(samples.end(), data, data + size_t(frames) * nch);
            return;
        }
        int got = -1;
        for (size_t g = 0; g < groupN; ++g) {
            const size_t first = g * 64, gn = std::min<size_t>(64, nch - first);
            const float* src = data;
            if (data && groupN > 1) {
                groupIn.resize(size_t(frames) * gn);
                for (int i = 0; i < frames; ++i)
                    std::copy_n(data + size_t(i) * nch + first, gn, groupIn.begin() + int64_t(i) * int64_t(gn));
                src = groupIn.data();
            }
            const int maxOut = swr_get_out_samples(c.swr[g], frames);
            if (maxOut <= 0) return;
            tmp.resize(size_t(maxOut) * gn);
            uint8_t* outPtr[1] = {reinterpret_cast<uint8_t*>(tmp.data())};
            const uint8_t* inPtr[1] = {reinterpret_cast<const uint8_t*>(src)};
            const int n2 = swr_convert(c.swr[g], outPtr, maxOut, data ? inPtr : nullptr, frames);
            if (n2 <= 0) return;
            if (got < 0) got = n2, out.assign(size_t(got) * nch, 0.0f);
            for (int i = 0; i < std::min(got, n2); ++i) std::copy_n(tmp.begin() + int64_t(i) * int64_t(gn), gn, out.begin() + int64_t(i) * int64_t(nch) + int64_t(first));
        }
        if (got > 0) samples.insert(samples.end(), out.begin(), out.begin() + int64_t(got) * int64_t(nch));
    };
    bool cancelled = false, stopped = false;
    const bool ok = readImmersiveTrack(
        file, from,
        [&](const int32_t* pcm, size_t frames) {
            if (cancel && cancel->load()) return !(cancelled = true);
            in.assign(frames * nch, 0.0f);
            for (size_t i = 0; i < frames; ++i) {
                const int32_t* f = pcm + i * size_t(n);
                if (ordinal < 0) {
                    float sum = 0;
                    for (int k = 0; k < n; ++k) sum += float(f[k]) / 8388608.0f;
                    in[i * 2] = in[i * 2 + 1] = sum * fold;
                } else {
                    for (int k = 0; k < n; ++k) in[i * nch + size_t(k)] = float(f[k]) / 8388608.0f;
                }
            }
            append(in.data(), int(frames));
            if (drain && !(*drain)(samples, false)) return !(stopped = true);
            return true;
        },
        error);
    if (!ok || cancelled) return false;
    if (stopped) return true;
    append(nullptr, 0);  // flush the resampler
    if (drain) (*drain)(samples, true);
    samples.shrink_to_fit();
    return true;
}

bool decodeMlvSound(const std::string& file, int sampleRate, int ordinal, std::vector<float>& samples, int& channels,
                    std::string* error, const std::atomic<bool>* cancel, AVChannelLayout* layoutOut,
                    const std::function<bool(std::vector<float>& samples, bool last)>* drain, double seekTo) {
    MlvReader reader;
    if (!reader.open(file, error)) return false;
    const MlvInfo& mi = reader.info();
    if (!mi.hasAudio || ordinal > 0) {
        if (error) *error = "No audio stream";
        return false;
    }
    struct Cleanup {
        AVChannelLayout in{};
        SwrContext* swr = nullptr;
        ~Cleanup() {
            swr_free(&swr);
            av_channel_layout_uninit(&in);
        }
    } c;
    av_channel_layout_default(&c.in, mi.channels);
    if (layoutOut) av_channel_layout_copy(layoutOut, &c.in);
    AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    const AVChannelLayout* outLayout = ordinal < 0 ? &stereo : &c.in;
    channels = outLayout->nb_channels;
    const int rc = swr_alloc_set_opts2(&c.swr, outLayout, AV_SAMPLE_FMT_FLT, sampleRate, &c.in, AV_SAMPLE_FMT_S32, mi.sampleRate, 0, nullptr);
    if (rc < 0 || swr_init(c.swr) < 0) {
        if (error) *error = "Cannot initialise resampler";
        return false;
    }
    const size_t nch = size_t(channels);
    const int64_t from = std::max<int64_t>(0, std::llround(seekTo * mi.sampleRate));  // (sample 0 is then seekTo)
    samples.clear();
    if (!drain && mi.sampleRate > 0 && sampleRate > 0) {
        const double est = double(std::max<int64_t>(0, mi.soundFrames - from)) / mi.sampleRate * sampleRate * double(nch);
        if (std::isfinite(est) && est > 0.0) samples.reserve(size_t(std::min(est, 1e8)) + 4096);
    }
    std::vector<float> tmp;
    auto append = [&](const uint8_t** in, int nb) {
        const int maxOut = swr_get_out_samples(c.swr, nb);
        if (maxOut <= 0) return;
        tmp.resize(size_t(maxOut) * nch);
        uint8_t* outPtr[1] = {reinterpret_cast<uint8_t*>(tmp.data())};
        const int got = swr_convert(c.swr, outPtr, maxOut, in, nb);
        if (got > 0) samples.insert(samples.end(), tmp.begin(), tmp.begin() + int64_t(got) * int64_t(nch));
    };
    bool cancelled = false, stopped = false;
    const bool ok = reader.readSound(
        from,
        [&](const int32_t* pcm, size_t frames) {
            if (cancel && cancel->load()) return !(cancelled = true);
            const uint8_t* in[1] = {reinterpret_cast<const uint8_t*>(pcm)};
            append(in, int(frames));
            if (drain && !(*drain)(samples, false)) return !(stopped = true);
            return true;
        },
        error);
    if (!ok || cancelled) return false;
    if (stopped) return true;
    append(nullptr, 0);  // flush the resampler
    if (drain) (*drain)(samples, true);
    samples.shrink_to_fit();
    return true;
}

// Where a file's sound belongs, frame by frame, as its timestamps say: the frames are not always one after another. A
// recording that lost sound, a stream joined or paused, and the first frames of a file written in fragments leave a gap
// or an overlap (and laid end to end, everything after it is early or late against the picture); a recorder whose sound
// card and clock run apart drifts from them. A frame is judged with those that follow it, so one whose time is off by
// itself, or times that wander about the true one (browsers', in whole milliseconds), change nothing.
class SoundTimes {
public:
    struct Verdict {
        double silence = 0;  // seconds of it to put before the frame
        double drop = 0;     // seconds to leave out from its start on
        double drift = 0;    // seconds to make up, a little at a time
    };
    static constexpr double kApart = 0.020;    // (as far as a frame of sound: below it lips and sound are together)
    static constexpr size_t kFollowing = 8;    // the frames looked at, with the one judged

    // `end`: when the file's sound is over at the latest (0 = unknown); a time past it is not believed.
    explicit SoundTimes(double end) : end_(end) {}
    // The frame that begins at `ts` seconds (NaN: it does not say), `seconds` long, with those after it, in order.
    Verdict judge(const std::deque<std::pair<double, double>>& frames, bool last) {
        const double ts = frames.front().first, length = frames.front().second;
        Verdict v;
        if (!started_) {
            if (std::isnan(ts)) return v;
            started_ = true;
            at_ = ts;
        } else if (!std::isnan(ts)) {
            // Each frame's time against where it would be played.
            std::vector<double> off;
            double at = at_ + shift_;
            for (const auto& [t, d] : frames) {
                if (!std::isnan(t)) off.push_back(t - at);
                at += d;
            }
            const auto [lo, hi] = std::minmax_element(off.begin(), off.end());
            // (a clock seen to run apart is followed closer, so what is still being made up stays within that too)
            const double far = drifts_ && std::fabs(off.front() - was_) < kApart / 2 ? kApart / 2 : kApart;
            const bool apart = *lo >= far || *hi <= -far;
            if (apart && (off.size() >= 3 || last)) {
                std::vector<double> sorted = off;
                std::nth_element(sorted.begin(), sorted.begin() + int64_t(sorted.size() / 2), sorted.end());
                const double by = sorted[sorted.size() / 2];
                if (by < -1.0 || (end_ > 0 && ts > end_ + 1.0)) shift_ += by;  // its clock was set anew: carried on from here
                else if (std::fabs(off.front() - was_) < kApart / 2 && std::fabs(by) < 2 * kApart) v.drift = by, at_ += by, drifts_ = true;
                else if (by > 0) v.silence = by, at_ += by;
                else v.drop = -by, at_ += by;
                was_ = 0;
            } else {
                was_ = off.front();
            }
        }
        at_ += length;
        return v;
    }

private:
    double end_ = 0;
    bool started_ = false;
    double at_ = 0;     // where the next frame is played, in the file's seconds
    double shift_ = 0;  // the file's clock against that, since it was set anew
    double was_ = 0;    // how far off the frame before was
    bool drifts_ = false;
};

// The file read as `path` says but for its speed: with its sound placed as it says.
std::string soundAsPlaced(const std::string& path) {
    Interpretation in, sound;
    parseInterpretation(path, in);
    sound.sound = in.sound;
    return interpretedPath(path, sound);
}

// Files whose timestamps place their sound (others count it: a WAV's, an MXF's).
bool timesItsSound(const AVFormatContext* fmt) {
    const char* name = fmt->iformat ? fmt->iformat->name : nullptr;
    return name && (std::strstr(name, "mov") || std::strstr(name, "matroska") || !std::strcmp(name, "flv") || !std::strcmp(name, "mpegts"));
}

// One audio stream decoded whole to float at `sampleRate`, aligned so sample 0 is media time 0: the best stream
// mixed to stereo (ordinal -1), or the ordinal-th audio stream with its own channels. `channels` says how many.
// With `drain`, it is handed `samples` after each decoded frame (it may take some off the front; false stops the decode)
// and once more at the end with `last` set, instead of all of them being kept.
// Where a read fails the file goes on: it is read again from there. If it still cannot be, false with why, or with
// `cutShort` true, that set, and the sound up to there.
bool decodeAudioStream(const std::string& path, int sampleRate, int ordinal, std::vector<float>& samples, int& channels,
                       std::string* error, const std::atomic<bool>* cancel, AVChannelLayout* layoutOut = nullptr,
                       const std::function<bool(std::vector<float>& samples, bool last)>* drain = nullptr, double seekTo = 0,
                       bool* cutShort = nullptr) {
    if (isMlvPath(uninterpretedPath(path)))
        return decodeMlvSound(uninterpretedPath(path), sampleRate, ordinal, samples, channels, error, cancel, layoutOut, drain, seekTo);
    if (ImmersiveTrackInfo ii; immersiveSound(uninterpretedPath(path), &ii))
        return decodeImmersiveSound(uninterpretedPath(path), ii, sampleRate, ordinal, samples, channels, error, cancel, layoutOut, drain, seekTo);
    AVFormatContext* fmt = nullptr;
    int rc = openMediaInput(&fmt, path);
    if (rc < 0) {
        if (error) *error = averr(rc);
        return false;
    }
    struct Cleanup {
        AVFormatContext** fmt;
        AVCodecContext* ctx = nullptr;
        SwrContext* swr = nullptr;
        AVPacket* pkt = nullptr;
        AVFrame* frame = nullptr;
        ~Cleanup() {
            av_frame_free(&frame);
            av_packet_free(&pkt);
            swr_free(&swr);
            avcodec_free_context(&ctx);
            avformat_close_input(fmt);
        }
    } c{&fmt};
    if ((rc = avformat_find_stream_info(fmt, nullptr)) < 0) {
        if (error) *error = averr(rc);
        return false;
    }
    const AVCodec* codec = nullptr;
    int stream = -1;
    if (ordinal < 0) {
        stream = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
    } else {
        for (unsigned i = 0, n = 0; i < fmt->nb_streams && stream < 0; ++i)
            if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && int(n++) == ordinal) stream = int(i);
        if (stream >= 0) codec = avcodec_find_decoder(fmt->streams[stream]->codecpar->codec_id);
    }
    if (stream < 0 || !codec) {
        if (error) *error = "No audio stream";
        return false;
    }
    for (unsigned i = 0; i < fmt->nb_streams; ++i)
        if (int(i) != stream) fmt->streams[i]->discard = AVDISCARD_ALL;
    AVStream* st = fmt->streams[stream];
    c.ctx = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(c.ctx, st->codecpar);
    c.ctx->pkt_timebase = st->time_base;
    if ((rc = avcodec_open2(c.ctx, codec, nullptr)) < 0) {
        // (xHE-AAC to an AAC decoder that predates it: said so)
        if (error) *error = missingDecoderReason(st->codecpar).empty() ? averr(rc) : missingDecoderReason(st->codecpar);
        return false;
    }
    if (c.ctx->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC)
        av_channel_layout_default(&c.ctx->ch_layout, std::max(1, c.ctx->ch_layout.nb_channels));
    if (layoutOut) av_channel_layout_copy(layoutOut, &c.ctx->ch_layout);
    AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    const AVChannelLayout* outLayout = ordinal < 0 ? &stereo : &c.ctx->ch_layout;
    channels = outLayout->nb_channels;
    rc = swr_alloc_set_opts2(&c.swr, outLayout, AV_SAMPLE_FMT_FLT, sampleRate, &c.ctx->ch_layout, c.ctx->sample_fmt,
                             c.ctx->sample_rate, 0, nullptr);
    if (rc < 0 || swr_init(c.swr) < 0) {
        if (error) *error = "Cannot initialise resampler";
        return false;
    }
    c.pkt = av_packet_alloc();
    c.frame = av_frame_alloc();
    const size_t nch = size_t(channels);
    samples.clear();
    if (st->duration > 0 && !drain && sampleRate > 0) {
        const double est = double(st->duration) * av_q2d(st->time_base) * sampleRate * double(nch);
        if (std::isfinite(est) && est > 0.0) samples.reserve(size_t(std::min(est, 1e8)) + 4096);
    }
    const double origin = fileOrigin(fmt);
    const double tb = av_q2d(st->time_base);
    // Starting later in the file: read from a second before (where a decoder has settled by the time it matters; what
    // comes before the start is dropped below, as the first frame's time says).
    if (seekTo > 0 && av_seek_frame(fmt, stream, int64_t((std::max(0.0, seekTo - 1.0) + origin) / tb), AVSEEK_FLAG_BACKWARD) >= 0)
        avcodec_flush_buffers(c.ctx);
    bool first = true;
    int64_t dropLeading = 0;
    int64_t dropNext = 0;  // samples of the stream still to leave out, from the next on (SoundTimes)
    std::vector<float> tmp;

    // A drift being made up: `owed` samples, spread over `over` of those played, `since` of them so far.
    struct {
        double owed = 0, over = 1, since = 0;
        double left() const { return owed * std::max(0.0, 1 - since / over); }
    } drift;
    double played = 0, driftSeen = 0;  // samples played, and as many when a drift was last seen
    auto append = [&](const uint8_t** in, int nb) {
        int maxOut = swr_get_out_samples(c.swr, nb);
        if (maxOut <= 0) return;
        tmp.resize(size_t(maxOut) * nch);
        uint8_t* outPtr[1] = {reinterpret_cast<uint8_t*>(tmp.data())};
        int got = swr_convert(c.swr, outPtr, maxOut, in, nb);
        if (got <= 0) return;
        drift.since += got, played += got;
        int64_t start = 0;
        if (dropLeading > 0) {
            start = std::min<int64_t>(dropLeading, got);
            dropLeading -= start;
        }
        samples.insert(samples.end(), tmp.begin() + start * int64_t(nch), tmp.begin() + int64_t(got) * int64_t(nch));
    };
    auto timeOf = [](const AVFrame* f) { return f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp : f->pts; };
    // Silence through the resampler, so what it holds of the sound before stays before it.
    double silenceLeft = drain ? 24.0 * 3600.0 : double((size_t(1) << 28) / std::max<size_t>(1, nch)) / std::max(1, sampleRate);
    auto silence = [&](double seconds) {
        seconds = std::min(seconds, silenceLeft);
        silenceLeft -= seconds;
        constexpr int kPiece = 8192;
        uint8_t* zero[AV_NUM_DATA_POINTERS] = {};
        const bool planar = av_sample_fmt_is_planar(c.ctx->sample_fmt);
        const int planes = planar ? c.ctx->ch_layout.nb_channels : 1;
        std::vector<uint8_t> quiet(size_t(kPiece) * size_t(av_get_bytes_per_sample(c.ctx->sample_fmt)) * size_t(planar ? 1 : c.ctx->ch_layout.nb_channels));
        zero[0] = quiet.data();
        av_samples_set_silence(zero, 0, kPiece, planar ? 1 : c.ctx->ch_layout.nb_channels, planar ? av_get_packed_sample_fmt(c.ctx->sample_fmt) : c.ctx->sample_fmt);
        const std::vector<const uint8_t*> in(size_t(planes), quiet.data());
        for (int64_t left = std::llround(seconds * c.ctx->sample_rate); left > 0; left -= kPiece) {
            if (cancel && cancel->load()) return true;  // (the caller sees it)
            append(const_cast<const uint8_t**>(in.data()), int(std::min<int64_t>(left, kPiece)));
            if (drain && !(*drain)(samples, false)) return false;
        }
        return true;
    };
    auto handleFrame = [&](const AVFrame* frame, const SoundTimes::Verdict& verdict) {  // (false: `drain` has all it wants)
        if (first) {
            first = false;
            const int64_t ts = timeOf(frame);
            const double startSec = ts == AV_NOPTS_VALUE ? 0.0 : double(ts) * tb - origin;
            if (std::isfinite(startSec) && std::isfinite(seekTo) && sampleRate > 0 && nch > 0) {
                const double deltaFrames = (startSec - seekTo) * double(sampleRate);
                if (std::isfinite(deltaFrames)) {
                    // Sound that starts after the file does: silence until then, a piece at a time where it is handed on
                    // as it comes. Kept whole, no more than 1 GiB of it (46 minutes in stereo), whatever a file says.
                    const double maxFrames = drain ? 24.0 * 3600.0 * sampleRate : double((size_t(1) << 28) / nch);
                    if (deltaFrames > 0.0) {
                        for (int64_t pad = std::llround(std::min(deltaFrames, maxFrames)); pad > 0;) {
                            if (cancel && cancel->load()) return true;  // (the caller sees it)
                            const int64_t piece = drain ? std::min<int64_t>(pad, 1 << 16) : pad;
                            samples.insert(samples.end(), size_t(piece) * nch, 0.0f);
                            pad -= piece;
                            if (drain && !(*drain)(samples, false)) return false;
                        }
                    } else if (deltaFrames < 0.0) {
                        const double drop = std::min(-deltaFrames, double(std::numeric_limits<int64_t>::max() / 2));
                        dropLeading = int64_t(std::llround(drop));
                    }
                }
            }
        }
        double quiet = verdict.silence, drop = verdict.drop;
        if (verdict.drift != 0) {
            // With what is left of the one before, over a little less time than it took to come about: the sound is played
            // at the speed its clock ran at. No more than a hundredth faster or slower (a sixth of a semitone); a clock
            // further out than that is put right at once every so often.
            const double by = drift.left() + verdict.drift * sampleRate;
            const double over = std::clamp(0.9 * (played - driftSeen), 2.0 * sampleRate, 10.0 * sampleRate);
            driftSeen = played;
            if (std::fabs(by) <= 0.01 * over) {
                drift = {by, over, 0};
                swr_set_compensation(c.swr, int(std::lround(by)), int(std::lround(over)));
            } else {
                drift = {};
                swr_set_compensation(c.swr, 0, 0);
                (by > 0 ? quiet : drop) += std::fabs(by) / sampleRate;
            }
        }
        if (quiet > 0 && !silence(quiet)) return false;
        const int rate = std::max(1, frame->sample_rate > 0 ? frame->sample_rate : c.ctx->sample_rate);
        dropNext += int64_t(std::llround(drop * rate));
        const int skip = int(std::min<int64_t>(dropNext, frame->nb_samples));
        dropNext -= skip;
        if (!skip) {
            append(const_cast<const uint8_t**>(frame->extended_data), frame->nb_samples);
        } else if (skip < frame->nb_samples) {
            const AVSampleFormat format = AVSampleFormat(frame->format);
            const bool planar = av_sample_fmt_is_planar(format);
            const int count = frame->ch_layout.nb_channels;
            std::vector<const uint8_t*> in(size_t(planar ? count : 1));
            const size_t step = size_t(av_get_bytes_per_sample(format)) * size_t(planar ? 1 : count);
            for (size_t i = 0; i < in.size(); ++i) in[i] = frame->extended_data[i] + size_t(skip) * step;
            append(in.data(), frame->nb_samples - skip);
        }
        return true;
    };
    // The frames decoded and not yet played: each is placed with those after it in view (SoundTimes).
    struct Waiting {
        std::deque<AVFrame*> frames;
        ~Waiting() {
            for (AVFrame*& f : frames) av_frame_free(&f);
        }
    } waiting;
    Interpretation reading;
    parseInterpretation(path, reading);
    const bool timed = timesItsSound(fmt) && reading.sound != "joined";
    double end = st->duration != AV_NOPTS_VALUE && st->duration > 0 ? double(st->duration) * tb - origin + (st->start_time != AV_NOPTS_VALUE ? double(st->start_time) * tb : 0) : 0;
    if (fmt->duration > 0) end = std::max(end, double(fmt->duration) / AV_TIME_BASE);
    SoundTimes times(end);
    std::deque<std::pair<double, double>> whens;
    // Plays the first waiting frame (false: enough).
    auto play = [&](bool last) {
        AVFrame* f = waiting.frames.front();
        const SoundTimes::Verdict verdict = times.judge(whens, last);
        waiting.frames.pop_front();
        whens.pop_front();
        const bool more = handleFrame(f, verdict) && !(drain && !(*drain)(samples, false));
        av_frame_free(&f);
        return more;
    };

    // Which packets have gone to the decoder, so that the file can be read again from the one after them: the decoder is
    // not told of it, and goes on as if nothing had happened.
    struct {
        int64_t dts = AV_NOPTS_VALUE, half = 0;  // of the last one, and half its length
        int64_t alike = 0;                       // how many had that time
        int64_t count = 0;
        bool timed = true;                       // (else only counted)
    } sent;
    int64_t toSkip = 0;    // of those, how many come again
    bool skipping = false;
    auto stamp = [](const AVPacket* p) { return p->dts != AV_NOPTS_VALUE ? p->dts : p->pts; };
    auto readAgain = [&] {
        if (fmt->pb) fmt->pb->error = 0, fmt->pb->eof_reached = 0;
        // To the last packet sent, or a second before, or from the start: wherever that is still ahead.
        const int64_t second = tb > 0 ? int64_t(1 / tb) : 0;
        for (const int64_t back : {int64_t(0), second})
            if (sent.timed && sent.count && av_seek_frame(fmt, stream, sent.dts - back, AVSEEK_FLAG_BACKWARD) >= 0) {
                toSkip = sent.alike, skipping = true;
                int got = 0;
                bool there = false;
                while ((got = av_read_frame(fmt, c.pkt)) >= 0) {
                    const bool ours = c.pkt->stream_index == stream;
                    there = ours && stamp(c.pkt) <= sent.dts + sent.half;
                    av_packet_unref(c.pkt);
                    if (ours) break;
                }
                if (got < 0 && fmt->pb && fmt->pb->error < 0) return;  // (again already: the next read says so)
                if (there && av_seek_frame(fmt, stream, sent.dts - back, AVSEEK_FLAG_BACKWARD) >= 0) return;
            }
        toSkip = sent.count;
        const int64_t start = seekTo > 0 ? int64_t((std::max(0.0, seekTo - 1.0) + origin) / tb) : st->start_time != AV_NOPTS_VALUE ? st->start_time : 0;
        // (a stream that cannot be sought, as a pipe's, goes on from where it is)
        skipping = av_seek_frame(fmt, stream, start, AVSEEK_FLAG_BACKWARD) >= 0 && sent.count > 0;
        if (skipping) sent.timed = false;
    };
    // Whether the packet read is one the decoder has had.
    auto hadAlready = [&](const AVPacket* p) {
        if (!skipping) return false;
        if (sent.timed) {
            const int64_t at = stamp(p);
            if (at == AV_NOPTS_VALUE || at < sent.dts - sent.half) return true;
            if (at <= sent.dts + sent.half && toSkip-- > 0) return true;
        } else if (toSkip-- > 0) {
            return true;
        }
        return skipping = false;
    };
    int tries = 0, deviceError = 0;
    int64_t triedAt = -1;

    bool eof = false;
    while (true) {
        if (cancel && cancel->load()) return false;
        rc = avcodec_receive_frame(c.ctx, c.frame);
        if (rc == 0) {
            if (!timed) {
                if (!handleFrame(c.frame, {})) return true;
                if (drain && !(*drain)(samples, false)) return true;
                continue;
            }
            AVFrame* kept = av_frame_alloc();
            if (!kept) break;
            av_frame_move_ref(kept, c.frame);
            waiting.frames.push_back(kept);
            const int64_t ts = timeOf(kept);
            const int rate = std::max(1, kept->sample_rate > 0 ? kept->sample_rate : c.ctx->sample_rate);
            whens.emplace_back(ts == AV_NOPTS_VALUE ? std::numeric_limits<double>::quiet_NaN() : double(ts) * tb - origin, double(kept->nb_samples) / rate);
            if (waiting.frames.size() >= SoundTimes::kFollowing && !play(false)) return true;
            continue;
        }
        if (rc == AVERROR_EOF) break;
        if (rc != AVERROR(EAGAIN)) break;
        if (eof) break;
        rc = av_read_frame(fmt, c.pkt);
        if (rc >= 0 && readFailsForTesting(path, true)) {
            rc = AVERROR(EIO);
            if (fmt->pb) fmt->pb->error = rc;
        }
        // (a packet a read failed in the middle of can be given as if it were whole, and a failed read reported as the
        // file's end: FFmpeg's reader remembers it)
        const bool device = fmt->pb && fmt->pb->error < 0;
        if (rc < 0 || device) {
            av_packet_unref(c.pkt);
            if (triedAt != sent.count) triedAt = sent.count, tries = 0;
            // At once, after a moment and after another one. Where it stops at the same place for another reason, the file
            // was cut off there.
            if (device ? tries < 3 : rc != AVERROR_EOF && tries < 1) {
                if (device) deviceError = fmt->pb->error;
                for (int ms = tries == 0 ? 0 : tries == 1 ? 100 : 400; ms > 0 && !(cancel && cancel->load()); ms -= 20)
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                ++tries;
                readAgain();
                continue;
            }
            deviceError = device ? fmt->pb->error : 0;
            eof = true;
            avcodec_send_packet(c.ctx, nullptr);
            continue;
        }
        if (c.pkt->stream_index == stream && !hadAlready(c.pkt)) {
            const int64_t at = stamp(c.pkt), half = std::max<int64_t>(0, c.pkt->duration) / 2;
            if (at == AV_NOPTS_VALUE || (sent.count && at < sent.dts)) sent.timed = false;
            sent.alike = sent.count && at <= sent.dts + sent.half ? sent.alike + 1 : 1;
            sent.dts = at, sent.half = half, ++sent.count;
            deviceError = 0;
            avcodec_send_packet(c.ctx, c.pkt);
        }
        av_packet_unref(c.pkt);
    }
    while (!waiting.frames.empty()) {
        if (cancel && cancel->load()) return false;
        if (!play(waiting.frames.size() < 3)) return true;
    }
    append(nullptr, 0);  // flush the resampler
    if (drain) (*drain)(samples, true);
    samples.shrink_to_fit();
    if (!deviceError) return true;
    if (cutShort) return *cutShort = true;
    if (error) *error = averr(deviceError);
    return false;
}

// The channels in each audio stream, in file order.
bool audioStreamChannels(const std::string& path, std::vector<int>& streams, std::string* error) {
    streams.clear();
    if (MlvInfo mi; isMlvPath(uninterpretedPath(path))) {
        if (!readMlvInfo(uninterpretedPath(path), mi, error)) return false;
        if (mi.hasAudio) streams.push_back(mi.channels);
        return true;
    }
    if (ImmersiveTrackInfo ii; immersiveSound(uninterpretedPath(path), &ii)) {
        streams.push_back(ii.channels);
        return true;
    }
    AVFormatContext* fmt = nullptr;
    if (int rc = openMediaInput(&fmt, path); rc < 0) {
        if (error) *error = averr(rc);
        return false;
    }
    if (avformat_find_stream_info(fmt, nullptr) >= 0)
        for (unsigned i = 0; i < fmt->nb_streams; ++i)
            if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
                streams.push_back(std::max(1, fmt->streams[i]->codecpar->ch_layout.nb_channels));
    avformat_close_input(&fmt);
    return true;
}

}  // namespace

bool decodeSourceChannels(const std::string& path, int sampleRate, double seconds,
                          const std::function<void(int channel, int count, const float* samples, size_t frames)>& sink,
                          int* channels, std::string* error, const std::atomic<bool>* cancel, bool* unread) {
    if (unread) *unread = false;
    auto gone = [&] { return !QFileInfo::exists(QString::fromStdString(mediaFileOnDisk(path))); };
    std::vector<int> streams;
    if (!audioStreamChannels(path, streams, error)) {
        if (unread) *unread = gone();
        return false;
    }
    if (channels) *channels = std::accumulate(streams.begin(), streams.end(), 0);
    const size_t want = size_t(std::max(0.0, seconds) * sampleRate);
    int first = 0;
    for (int s = 0; s < int(streams.size()); first += streams[size_t(s)], ++s) {
        std::vector<float> samples;
        int count = 0;
        size_t given = 0;
        const std::function<bool(std::vector<float>&, bool)> drain = [&](std::vector<float>& got, bool) {
            const size_t frames = std::min(want - given, got.size() / size_t(std::max(1, count)));
            if (frames) sink(first, count, got.data(), frames);
            given += frames;
            got.clear();
            return given < want;
        };
        bool cutShort = false;
        const bool decoded = decodeAudioStream(path, sampleRate, s, samples, count, nullptr, cancel, nullptr, &drain, 0, &cutShort);
        if (!decoded && cancel && cancel->load()) {
            if (error) *error = "Cancelled";
            return false;
        }
        if (cutShort || (!decoded && gone())) {
            if (error) *error = averr(AVERROR(EIO));
            if (unread) *unread = true;
            return false;
        }
    }
    return true;
}

bool decodeAudioBlocks(const std::string& path, int sampleRate, size_t block, const std::function<bool(const std::vector<float>& mono)>& sink,
                       std::string* error, const std::atomic<bool>* cancel) {
    std::vector<float> mono;
    return decodeAudioStereoBlocks(
        path, sampleRate, block,
        [&](const std::vector<float>& stereo) {
            mono.resize(stereo.size() / 2);
            for (size_t i = 0; i < mono.size(); ++i) mono[i] = 0.5f * (stereo[i * 2] + stereo[i * 2 + 1]);
            return sink(mono);
        },
        error, cancel);
}

bool decodeAudioStereoBlocks(const std::string& path, int sampleRate, size_t block,
                             const std::function<bool(const std::vector<float>& stereo)>& sink, std::string* error,
                             const std::atomic<bool>* cancel, const std::vector<int>& channels, double from) {
    from = std::max(0.0, from);
    block = std::max<size_t>(1, block);
    std::vector<float> out;
    out.reserve(block * 2);
    bool stopped = false;
    auto give = [&](const float* stereo, size_t frames) {
        for (size_t i = 0; i < frames && !stopped;) {
            const size_t n = std::min(frames - i, block - out.size() / 2);
            out.insert(out.end(), stereo + i * 2, stereo + (i + n) * 2);
            i += n;
            if (out.size() == block * 2) {
                stopped = !sink(out);
                out.clear();
            }
        }
    };
    // A conformed video's sound (Interpret Footage) and chosen channels, as decodeAudio makes them, also a block at a
    // time (nightly 7 Dec: they were made whole first, in two copies).
    if (Interpretation in; parseInterpretation(path, in) && in.conformed()) {
        const double k = in.timeScale();  // seconds of the file per second of media time
        const std::string file = soundAsPlaced(path);
        if (!in.keepPitch) {
            // Read as if recorded at sampleRate / k, as decodeAudio reads it: the same samples.
            const int rate = int(std::clamp(std::llround(sampleRate / k), 1000LL, 1LL << 30));
            return decodeAudioStereoBlocks(file, rate, block, sink, error, cancel, channels, from * sampleRate / rate);
        }
        // Stretched to its new length with its pitch kept, as it is read: the grains decodeAudio's stretch takes, made
        // from the start (each follows on from the one before) and handed out from `from`.
        int64_t skip = std::max<int64_t>(0, std::llround(from * sampleRate));
        SteadyStretch stretch(2, stretchHop(sampleRate), k, [&](const float* stereo, size_t frames) {
            const size_t drop = size_t(std::min<int64_t>(skip, int64_t(frames)));
            skip -= int64_t(drop);
            give(stereo + drop * 2, frames - drop);
            return !stopped;
        });
        if (!decodeAudioStereoBlocks(file, sampleRate, std::max<size_t>(block, 4096),
                                     [&](const std::vector<float>& s) { return stretch.push(s.data(), s.size() / 2); }, error, cancel, channels))
            return false;
        if (cancel && cancel->load()) return false;
        if (!stopped) stretch.finish();
        if (!stopped && !out.empty()) sink(out);
        return !(cancel && cancel->load());
    }
    if (!channels.empty()) {
        // Chosen channels: each audio stream they come from, decoded with its own channels, then routed to stereo, as
        // decodeAudio routes them.
        std::vector<int> streams;  // channels per audio stream
        if (!audioStreamChannels(path, streams, error)) return false;
        struct Pick {
            int lane = 0, local = 0;
        };
        std::vector<Pick> picks;
        std::vector<int> lanes;  // the streams to decode (ordinals)
        for (int ch : channels) {
            int stream = 0, local = ch;
            while (stream < int(streams.size()) && local >= streams[size_t(stream)]) local -= streams[size_t(stream++)];
            if (ch < 0 || stream >= int(streams.size())) {
                if (error) *error = "The file has no audio channel " + std::to_string(ch + 1);
                return false;
            }
            const auto at = std::find(lanes.begin(), lanes.end(), stream);
            picks.push_back({int(at - lanes.begin()), local});
            if (at == lanes.end()) lanes.push_back(stream);
        }
        const bool centre = channels.size() == 1;
        std::vector<float> routed;
        // `frames` frames routed from each lane's samples (`have` frames there, `count` channels each).
        auto route = [&](const std::vector<const float*>& rows, const std::vector<int64_t>& have, const std::vector<int>& count, int64_t frames) {
            routed.assign(size_t(frames) * 2, 0.0f);
            for (int64_t i = 0; i < frames; ++i)
                for (size_t k = 0; k < picks.size(); ++k) {
                    const Pick& p = picks[k];
                    if (i >= have[size_t(p.lane)]) continue;
                    const float v = rows[size_t(p.lane)][size_t(i * count[size_t(p.lane)] + p.local)];
                    if (centre || k % 2 == 0) routed[size_t(i) * 2] += v;
                    if (centre || k % 2 == 1) routed[size_t(i) * 2 + 1] += v;
                }
            give(routed.data(), size_t(frames));
        };
        if (lanes.size() == 1) {
            std::vector<float> samples;
            int count = 1;
            const std::function<bool(std::vector<float>&, bool)> drain = [&](std::vector<float>& s, bool last) {
                const int64_t frames = int64_t(s.size()) / std::max(1, count);
                route({s.data()}, {frames}, {std::max(1, count)}, frames);
                s.erase(s.begin(), s.begin() + std::ptrdiff_t(frames * std::max(1, count)));
                if (last && !stopped && !out.empty()) sink(out);
                return !stopped;
            };
            if (!decodeAudioStream(path, sampleRate, lanes[0], samples, count, error, cancel, nullptr, &drain, from)) return false;
            return !(cancel && cancel->load());
        }
        // From several streams: each decoded on a thread of its own a little ahead, routed as all have come that far
        // (a shorter one silent past its end, as decodeAudio has it).
        struct Lane {
            std::vector<float> samples;
            int count = 1;
            bool ended = false, ok = true;
            std::string error;
        };
        std::vector<Lane> lane(lanes.size());
        std::mutex m;
        std::condition_variable cv;
        bool quit = false;
        const int64_t step = 8192, ahead = step * 4;
        std::vector<std::thread> threads;
        // (every lane told to stop and waited for however this is left: nightly 8 Dec, a throw from starting a lane, from
        // routing or from the sink left them joinable, which ends the program)
        struct Joined {
            std::vector<std::thread>& threads;
            std::mutex& m;
            std::condition_variable& cv;
            bool& quit;
            ~Joined() {
                {
                    std::lock_guard hold(m);
                    quit = true;
                }
                cv.notify_all();
                for (std::thread& t : threads)
                    if (t.joinable()) t.join();
            }
        } joined{threads, m, cv, quit};
        for (size_t l = 0; l < lanes.size(); ++l)
            threads.emplace_back([&, l] {
                std::vector<float> got;
                int count = 1;
                const std::function<bool(std::vector<float>&, bool)> drain = [&](std::vector<float>& s, bool) {
                    std::unique_lock hold(m);
                    lane[l].count = std::max(1, count);
                    lane[l].samples.insert(lane[l].samples.end(), s.begin(), s.end());
                    s.clear();
                    cv.notify_all();
                    cv.wait(hold, [&] { return quit || int64_t(lane[l].samples.size()) / lane[l].count < ahead; });
                    return !quit;
                };
                std::string err;
                const bool ok = decodeAudioStream(path, sampleRate, lanes[l], got, count, &err, cancel, nullptr, &drain, from);
                std::lock_guard hold(m);
                lane[l].ended = true;
                lane[l].ok = ok;
                lane[l].error = err;
                cv.notify_all();
            });
        bool ok = true;
        {
            std::vector<std::vector<float>> taken(lane.size());
            std::vector<const float*> rows(lane.size());
            std::vector<int64_t> have(lane.size());
            std::vector<int> count(lane.size());
            std::unique_lock hold(m);
            for (;;) {
                // As far as every lane has come, or what is left once all have ended.
                int64_t n = std::numeric_limits<int64_t>::max(), most = 0;
                bool all = true, failed = false;
                for (const Lane& x : lane) {
                    const int64_t have = int64_t(x.samples.size()) / x.count;
                    most = std::max(most, have);
                    failed = failed || (x.ended && !x.ok);
                    if (!x.ended) n = std::min(n, have), all = false;
                }
                if (failed) {
                    for (const Lane& x : lane)
                        if (x.ended && !x.ok && error) *error = x.error;
                    ok = false;
                    break;
                }
                if (all) n = most;
                if (n < (all ? 1 : step)) {
                    if (all) break;
                    cv.wait(hold);
                    continue;
                }
                // (taken out, so that the threads go on while it is routed and handed out)
                for (size_t l = 0; l < lane.size(); ++l) {
                    Lane& x = lane[l];
                    have[l] = std::min<int64_t>(n, int64_t(x.samples.size()) / x.count);
                    count[l] = x.count;
                    const auto end = x.samples.begin() + std::ptrdiff_t(have[l] * x.count);
                    taken[l].assign(x.samples.begin(), end);
                    x.samples.erase(x.samples.begin(), end);
                    rows[l] = taken[l].data();
                }
                cv.notify_all();
                hold.unlock();
                route(rows, have, count, n);
                hold.lock();
                if (stopped) break;
            }
            quit = true;
            cv.notify_all();
        }
        for (std::thread& t : threads) t.join();
        if (!ok) return false;
        if (!stopped && !out.empty()) sink(out);
        return !(cancel && cancel->load());
    }
    int count = 2;
    std::vector<float> stereo;
    const std::function<bool(std::vector<float>&, bool)> drain = [&](std::vector<float>& s, bool last) {
        const size_t frames = s.size() / 2;
        give(s.data(), frames);
        s.erase(s.begin(), s.begin() + std::ptrdiff_t(frames * 2));
        if (last && !stopped && !out.empty()) sink(out);
        return !stopped;
    };
    if (!decodeAudioStream(path, sampleRate, -1, stereo, count, error, cancel, nullptr, &drain, from)) return false;
    return !(cancel && cancel->load());
}

bool askedMirrored(const std::string& path, bool* opened) {
    AVFormatContext* fmt = nullptr;
    const bool there = openMediaInput(&fmt, path) >= 0;
    if (opened) *opened = there;
    if (!there) return false;
    bool mirrored = false;
    if (const int v = bestVideoStream(fmt); v >= 0) mirrored = streamTurn(fmt->streams[v], {}).mirrored;
    avformat_close_input(&fmt);
    return mirrored;
}

SoundPlacing soundPlacing(const std::string& path, bool quick, const std::atomic<bool>* cancel) {
    const std::string file = uninterpretedPath(path);
    if (isImageSequencePath(file) || isMlvPath(file) || immersiveSound(file)) return SoundPlacing::Same;
    AVFormatContext* fmt = nullptr;
    if (openMediaInput(&fmt, file) < 0) return SoundPlacing::Unknown;
    SoundPlacing found = SoundPlacing::Same;
    if (timesItsSound(fmt) && avformat_find_stream_info(fmt, nullptr) >= 0) {
        // Each audio stream's packets, as they would be placed (what a frame of them holds is as long as the packet says).
        struct Lane {
            SoundTimes times;
            std::deque<std::pair<double, double>> whens;
            bool judge(bool last) {
                const SoundTimes::Verdict v = times.judge(whens, last);
                whens.pop_front();
                return v.silence != 0 || v.drop != 0 || v.drift != 0;
            }
        };
        const double origin = fileOrigin(fmt);
        std::map<int, Lane> lanes;
        for (unsigned i = 0; i < fmt->nb_streams; ++i) {
            const AVStream* st = fmt->streams[i];
            if (st->codecpar->codec_type != AVMEDIA_TYPE_AUDIO || st->codecpar->sample_rate <= 0) {
                fmt->streams[i]->discard = AVDISCARD_ALL;
                continue;
            }
            const double tb = av_q2d(st->time_base);
            double end = st->duration > 0 ? double(st->duration + (st->start_time != AV_NOPTS_VALUE ? st->start_time : 0)) * tb - origin : 0;
            if (fmt->duration > 0) end = std::max(end, double(fmt->duration) / AV_TIME_BASE);
            lanes.emplace(int(i), Lane{SoundTimes(end), {}});
        }
        auto add = [&](Lane& lane, const AVStream* st, int64_t ts, int bytes, int64_t ticks) {
            const double tb = av_q2d(st->time_base);
            const int samples = av_get_audio_frame_duration2(st->codecpar, bytes);
            const double length = samples > 0 ? double(samples) / st->codecpar->sample_rate : double(std::max<int64_t>(0, ticks)) * tb;
            lane.whens.emplace_back(ts == AV_NOPTS_VALUE ? std::numeric_limits<double>::quiet_NaN() : double(ts) * tb - origin, length);
            return lane.whens.size() >= SoundTimes::kFollowing && lane.judge(false);
        };
        // From the file's index, where it lists every packet.
        bool listed = std::strstr(fmt->iformat->name, "mov") != nullptr;
        for (const auto& [i, lane] : lanes) {
            AVStream* st = fmt->streams[i];
            const int n = avformat_index_get_entries_count(st);
            const AVIndexEntry* last = n > 0 ? avformat_index_get_entry(st, n - 1) : nullptr;
            const AVIndexEntry* first = n > 0 ? avformat_index_get_entry(st, 0) : nullptr;
            // (a file in fragments: only what has been read of it is listed)
            listed = listed && st->duration > 0 && last && (double(st->duration) - double(last->timestamp - first->timestamp)) * av_q2d(st->time_base) < 0.5 &&
                     av_get_audio_frame_duration2(st->codecpar, last->size) > 0;
        }
        if (listed) {
            for (auto& [i, lane] : lanes) {
                AVStream* st = fmt->streams[i];
                for (int k = 0, n = avformat_index_get_entries_count(st); k < n && found == SoundPlacing::Same; ++k)
                    if (const AVIndexEntry* e = avformat_index_get_entry(st, k); add(lane, st, e->timestamp, e->size, 0)) found = SoundPlacing::Differs;
            }
        } else if (quick && !lanes.empty()) {
            found = SoundPlacing::Unknown;
        } else if (AVPacket* pkt = lanes.empty() ? nullptr : av_packet_alloc()) {
            while (found == SoundPlacing::Same && av_read_frame(fmt, pkt) >= 0) {
                if (const auto lane = lanes.find(pkt->stream_index); lane != lanes.end())
                    if (add(lane->second, fmt->streams[pkt->stream_index], pkt->pts, pkt->size, pkt->duration)) found = SoundPlacing::Differs;
                av_packet_unref(pkt);
                if (cancel && cancel->load()) found = SoundPlacing::Unknown;
            }
            // (a read that failed says nothing of the rest)
            if (found == SoundPlacing::Same && fmt->pb && fmt->pb->error < 0) found = SoundPlacing::Unknown;
            av_packet_free(&pkt);
        }
        for (auto& [i, lane] : lanes)
            while (found == SoundPlacing::Same && !lane.whens.empty())
                if (lane.judge(lane.whens.size() < 3)) found = SoundPlacing::Differs;
    }
    avformat_close_input(&fmt);
    return found;
}

namespace {
// Whether a file of this name may say how it is to be mirrored, or when its sound is heard: asked of one that cannot be
// opened. Any but those known not to: cameras name the same few containers in many ways.
bool maySay(const std::string& path, bool sound) {
    static const QStringList neither{"mxf", "avi", "wmv", "asf", "wma", "mpg", "mpeg", "m2v", "vob", "dv", "mlv"},
        sounds{"wav", "bwf", "w64", "rf64", "aif", "aiff", "aifc", "caf", "mp3", "mp2", "flac", "ogg", "oga", "opus", "aac", "ac3", "eac3", "amr", "au"},
        pictures{"png", "apng", "gif", "webp", "bmp", "tga", "tif", "tiff", "exr", "dpx", "cin", "jxl", "psd", "psb", "svg", "svgz", "json", "lottie", "pdf"};
    // (nor a camera's raw stills and drawings, which FFmpeg does not read here)
    if (const std::string file = mediaFileOnDisk(path); !sound && (isRawPath(file) || isVectorPath(file))) return false;
    const QString ext = QFileInfo(QString::fromStdString(mediaFileOnDisk(path))).suffix().toLower();
    return !neither.contains(ext) && !(sound ? sounds : pictures).contains(ext);
}
}  // namespace

std::vector<std::string> footageReadAsBefore(const Project& p) {
    std::vector<std::string> names;
    for (const MediaItem& m : p.media) {
        const Interpretation in = interpretationOf(m);
        if (p.footageToLookAt.count(m.id) && (!in.orientation.empty() || !in.sound.empty()) && std::find(names.begin(), names.end(), m.name) == names.end())
            names.push_back(m.name);
    }
    return names;
}

void checkStereoMedia(Project& p) {
    // ProRes RAW media read by another build: developed to ACEScct where this FFmpeg gives its colour, left to FFmpeg
    // (and not ACEScct) where it does not; their size and colour space come from probing again.
    for (MediaItem& m : p.media) {
        if (m.videoCodec != "prores_raw" || m.path.empty() || m.subclipOf || (m.colorSpace == "acescct") == proResRawAvailable()) continue;
        MediaItem fresh = m;
        fresh.colorSpace.clear();
        if (!probeMedia(m.path, fresh)) continue;
        m.colorSpace = fresh.colorSpace;
        m.width = fresh.width;
        m.height = fresh.height;
        for (MediaItem& sub : p.media)
            if (sub.subclipOf == m.id) sub.colorSpace = m.colorSpace, sub.width = m.width, sub.height = m.height;
    }
    // A project saved while untagged 4:2:2 was read as centred: its footage of that kind keeps being read so, as an
    // interpretation the bin's Interpret Colour menu shows and can take back, so the project renders as it did.
    if (!p.chromaChecked) {
        p.chromaChecked = true;
        for (MediaItem& m : p.media) {
            if (m.kind != MediaKind::Video || m.path.empty() || m.subclipOf) continue;
            Interpretation in = interpretationOf(m);
            if (!in.chroma.empty()) continue;
            AVFormatContext* fmt = nullptr;
            if (openMediaInput(&fmt, m.path) < 0) continue;
            bool untagged422 = false;
            if (avformat_find_stream_info(fmt, nullptr) >= 0)
                if (const int v = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0); v >= 0) {
                    const AVCodecParameters* par = fmt->streams[v]->codecpar;
                    const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(AVPixelFormat(par->format));
                    untagged422 = d && !(d->flags & AV_PIX_FMT_FLAG_RGB) && d->nb_components >= 3 && d->log2_chroma_w == 1 && d->log2_chroma_h == 0 &&
                                  par->chroma_location == AVCHROMA_LOC_UNSPECIFIED;
                }
            avformat_close_input(&fmt);
            if (!untagged422) continue;
            in.chroma = "center";
            m.path = interpretedPath(m.path, in);
            for (MediaItem& sub : p.media)
                if (sub.subclipOf == m.id && !sub.path.empty()) {
                    Interpretation si = interpretationOf(sub);
                    si.chroma = "center";
                    sub.path = interpretedPath(sub.path, si);
                }
        }
    }
    // A project saved while clips filmed mirrored were only turned, and sound was laid end to end whatever its times said:
    // its media that would now look or sound otherwise are read as they were (its editor may have put them right by hand).
    if (!p.footageChecked) {
        p.footageChecked = true;
        for (MediaItem& m : p.media) {
            if (m.kind == MediaKind::Sequence || m.path.empty() || m.subclipOf || isImageSequencePath(uninterpretedPath(m.path))) continue;
            const bool there = QFileInfo::exists(QString::fromStdString(mediaFileOnDisk(m.path)));
            bool turned = false;
            if (m.kind != MediaKind::Audio) {
                bool opened = false;
                turned = (there && askedMirrored(m.path, &opened)) || (!opened && maySay(m.path, false));
            }
            const bool joined = m.hasAudio && (there ? soundPlacing(m.path, true) != SoundPlacing::Same : maySay(m.path, true));
            if (!turned && !joined) continue;
            p.footageToLookAt.insert(m.id);
            for (MediaItem& x : p.media) {
                if ((x.id != m.id && x.subclipOf != m.id) || x.path.empty()) continue;
                Interpretation in = interpretationOf(x);
                if (turned) in.orientation = "turned";
                if (joined) in.sound = "joined";
                x.path = interpretedPath(x.path, in);
            }
        }
    }
    if (p.stereoChecked) return;
    p.stereoChecked = true;
    for (MediaItem& m : p.media) {
        if (m.kind != MediaKind::Video || m.path.empty() || m.subclipOf || !m.stereo.empty()) continue;
        // The header alone says (no stream analysis), so a project of many files opens quickly.
        AVFormatContext* fmt = nullptr;
        if (openMediaInput(&fmt, m.path) < 0) continue;
        std::string layout;
        for (unsigned i = 0; i < fmt->nb_streams && layout.empty(); ++i) {
            const AVStream* st = fmt->streams[i];
            if (st->codecpar->codec_type != AVMEDIA_TYPE_VIDEO || (st->disposition & AV_DISPOSITION_ATTACHED_PIC)) continue;
            bool inverted = false;
            Interpretation in;
            parseInterpretation(m.path, in);
            layout = readStereo(st, in, inverted, !streamProjection(st).empty());
        }
        avformat_close_input(&fmt);
        MediaItem fresh;
        if (layout.empty() || !probeMedia(m.path, fresh)) continue;
        m.stereo = fresh.stereo;
        m.width = fresh.width;
        m.height = fresh.height;
        for (MediaItem& sub : p.media)
            if (sub.subclipOf == m.id) sub.stereo = m.stereo, sub.width = m.width, sub.height = m.height;
    }
}

AudioBufferPtr decodeAmbisonic(const std::string& path, int sampleRate, std::string* error, const std::atomic<bool>* cancel, int maxOrder,
                               const std::string& normalisation, bool takeShort) {
    // A conformed file plays at its new speed, or stretched to its new length with its pitch kept, as decodeAudio does.
    if (Interpretation in; parseInterpretation(path, in) && in.conformed()) {
        const double k = in.timeScale();
        if (!in.keepPitch) {
            const int rate = int(std::clamp(std::llround(sampleRate / k), 1000LL, 1LL << 30));
            AudioBufferPtr played = decodeAmbisonic(soundAsPlaced(path), rate, error, cancel, maxOrder, normalisation, takeShort);
            if (!played) return nullptr;
            auto out = std::make_shared<AudioBuffer>(*played);
            out->sampleRate = sampleRate;
            return out;
        }
        AudioBufferPtr src = decodeAmbisonic(soundAsPlaced(path), sampleRate, error, cancel, maxOrder, normalisation, takeShort);
        if (!src) return nullptr;
        const int hop = stretchHop(sampleRate);
        const int64_t outFrames = int64_t(std::llround(double(src->frames()) / k));
        std::vector<double> positions(size_t(outFrames / hop + 2));
        for (size_t j = 0; j < positions.size(); ++j) positions[j] = double(j) * hop * k;
        auto out = std::make_shared<AudioBuffer>();
        wsolaStretch(*src, positions, hop, outFrames, *out);
        out->sampleRate = sampleRate;
        return out;
    }
    // The stream the stereo mix comes from, with its own channels.
    int ordinal = -1;
    if (MlvInfo mi; isMlvPath(uninterpretedPath(path))) {
        if (!readMlvInfo(uninterpretedPath(path), mi, error)) return nullptr;
        if (mi.hasAudio) ordinal = 0;  // (its one sound stream)
    } else if (immersiveSound(uninterpretedPath(path))) {
        ordinal = 0;
    } else {
        AVFormatContext* fmt = nullptr;
        if (int rc = openMediaInput(&fmt, path); rc < 0) {
            if (error) *error = averr(rc);
            return nullptr;
        }
        if (avformat_find_stream_info(fmt, nullptr) >= 0) {
            const int best = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
            for (unsigned i = 0, k = 0; best >= 0 && i < fmt->nb_streams; ++i) {
                if (fmt->streams[i]->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) continue;
                if (int(i) == best) {
                    ordinal = int(k);
                    break;
                }
                ++k;
            }
        }
        avformat_close_input(&fmt);
    }
    if (ordinal < 0) {
        if (error) *error = "No audio stream";
        return nullptr;
    }
    std::vector<float> raw;
    int n = 0;
    AVChannelLayout layout{};
    bool cutShort = false;
    if (!decodeAudioStream(path, sampleRate, ordinal, raw, n, error, cancel, &layout, nullptr, 0, takeShort ? &cutShort : nullptr)) {
        av_channel_layout_uninit(&layout);
        return nullptr;
    }
    if (n < kFoaChannels) {
        av_channel_layout_uninit(&layout);
        if (error) *error = "Ambisonic sound needs at least four channels";
        return nullptr;
    }
    // ACN order as decoded, to the highest order the channels hold (fifth at most): a decoder that names four
    // channels as speakers (AAC's 4.0) gives them in its own channel order, which is the order FFmpeg's encoders took
    // them in (and Montage's exports write). An MP4 or MOV file's Spatial Audio box may say its channels are in
    // another order (each ACN component's channel), which FFmpeg does not follow: they are put in order here.
    av_channel_layout_uninit(&layout);
    const bool fuma = normalisation == "fuma", n3d = normalisation == "n3d";
    const int nch = ambisonicChannels(std::clamp(std::min(maxOrder, ambisonicOrderForChannels(n)), 1, fuma ? 3 : kMaxAmbisonicOrder));
    std::vector<int> map, locked;
    // (a box with head-locked stereo maps only the field's channels: the pair after them is not part of it, and is
    // given after the field's channels)
    // (a box naming a channel past the stream's own, as a crafted or mislabelled file's can, is not followed: its map
    // checks its values against the box's channel count, which need not be the stream's)
    if (fuma || readSpatialAudioBox(uninterpretedPath(path), &map, nullptr, nullptr, &locked) <= 0 || int(map.size()) > n ||
        int(map.size()) < nch || std::any_of(map.begin(), map.end(), [n](int c) { return c < 0 || c >= n; }))
        map.clear(), locked.clear();
    if (locked.size() != 2 || locked[0] < 0 || locked[0] >= n || locked[1] < 0 || locked[1] >= n) locked.clear();
    // Each ACN component's channel and gain: Furse-Malham's channels (W X Y Z R S T U V K L M N O P Q, each harmonic
    // scaled to a peak of one, W 3 dB below that) put in ACN order and scaled to SN3D (W by √2, each other harmonic by
    // its SN3D peak); N3D's scaled by 1 / √(2l + 1) for order l.
    static const int fumaChannel[16] = {0, 2, 3, 1, 8, 6, 4, 5, 7, 15, 13, 11, 9, 10, 12, 14};
    static const double fumaGain[16] = {std::sqrt(2.0),          1, 1, 1, std::sqrt(3.0) / 2, std::sqrt(3.0) / 2, 1, std::sqrt(3.0) / 2,
                                        std::sqrt(3.0) / 2,      std::sqrt(5.0 / 8), std::sqrt(5.0) / 3, std::sqrt(32.0 / 45), 1,
                                        std::sqrt(32.0 / 45),    std::sqrt(5.0) / 3, std::sqrt(5.0 / 8)};
    std::vector<int> channel(static_cast<size_t>(nch), 0);
    std::vector<float> gain(static_cast<size_t>(nch), 1.0f);
    for (int k = 0; k < nch; ++k) {
        channel[size_t(k)] = fuma ? fumaChannel[k] : map.empty() ? k : map[size_t(k)];
        if (fuma) gain[size_t(k)] = float(fumaGain[k]);
        if (n3d) gain[size_t(k)] = float(1 / std::sqrt(2 * std::floor(std::sqrt(double(k)) + 1e-9) + 1));
    }
    // (the head-locked pair as it is, after the field)
    for (int ch : locked) channel.push_back(ch), gain.push_back(1.0f);
    const int out = int(channel.size());
    auto buf = std::make_shared<AudioBuffer>();
    buf->sampleRate = sampleRate;
    buf->cutShort = cutShort;
    buf->channels = out;
    const size_t frames = raw.size() / size_t(n);
    buf->samples.resize(frames * size_t(out));
    for (size_t i = 0; i < frames; ++i)
        for (int k = 0; k < out; ++k) buf->samples[i * size_t(out) + size_t(k)] = raw[i * size_t(n) + size_t(channel[size_t(k)])] * gain[size_t(k)];
    return buf;
}

AudioBufferPtr decodeAudio(const std::string& path, int sampleRate, std::string* error, const std::atomic<bool>* cancel,
                           const std::vector<int>& channels, bool takeShort) {
    // A conformed video's sound plays with its frames: at the new speed, or stretched to the new length with its pitch
    // kept (core/Interpretation.h).
    if (Interpretation in; parseInterpretation(path, in) && in.conformed()) {
        const double k = in.timeScale();  // seconds of the file per second of media time
        const std::string file = soundAsPlaced(path);
        if (!in.keepPitch) {
            // Read as if recorded at sampleRate / k: each second of the file becomes 1 / k seconds here.
            const int rate = int(std::clamp(std::llround(sampleRate / k), 1000LL, 1LL << 30));
            AudioBufferPtr played = decodeAudio(file, rate, error, cancel, channels, takeShort);
            if (!played) return nullptr;
            auto out = std::make_shared<AudioBuffer>(*played);
            out->sampleRate = sampleRate;
            return out;
        }
        AudioBufferPtr src = decodeAudio(file, sampleRate, error, cancel, channels, takeShort);
        if (!src) return nullptr;
        const int hop = stretchHop(sampleRate);
        const int64_t outFrames = int64_t(std::llround(double(src->frames()) / k));
        std::vector<double> positions(size_t(outFrames / hop + 2));
        for (size_t j = 0; j < positions.size(); ++j) positions[j] = double(j) * hop * k;
        auto out = std::make_shared<AudioBuffer>();
        wsolaStretch(*src, positions, hop, outFrames, *out);
        out->sampleRate = sampleRate;
        return out;
    }
    auto buf = std::make_shared<AudioBuffer>();
    buf->sampleRate = sampleRate;
    bool* const cutShort = takeShort ? &buf->cutShort : nullptr;
    int n = 0;
    if (channels.empty()) {
        if (!decodeAudioStream(path, sampleRate, -1, buf->samples, n, error, cancel, nullptr, nullptr, 0, cutShort)) return nullptr;
        return buf;
    }
    // Chosen channels: each audio stream they come from, decoded with its own channels, then routed to stereo.
    std::vector<int> streams;  // channels per audio stream
    if (!audioStreamChannels(path, streams, error)) return nullptr;
    std::map<int, std::pair<std::vector<float>, int>> decoded;  // stream ordinal -> samples, channels
    auto locate = [&](int ch, int& stream, int& local) {
        for (stream = 0; stream < int(streams.size()); ++stream) {
            if (ch < streams[size_t(stream)]) return (local = ch, true);
            ch -= streams[size_t(stream)];
        }
        return false;
    };
    for (int ch : channels) {
        int stream = 0, local = 0;
        if (ch < 0 || !locate(ch, stream, local)) {
            if (error) *error = "The file has no audio channel " + std::to_string(ch + 1);
            return nullptr;
        }
        if (decoded.count(stream)) continue;
        auto& [samples, count] = decoded[stream];
        if (!decodeAudioStream(path, sampleRate, stream, samples, count, error, cancel, nullptr, nullptr, 0, cutShort)) return nullptr;
    }
    int64_t frames = 0;
    for (const auto& [stream, d] : decoded) frames = std::max<int64_t>(frames, int64_t(d.first.size()) / std::max(1, d.second));
    buf->samples.assign(size_t(frames) * 2, 0.0f);
    for (size_t k = 0; k < channels.size(); ++k) {
        int stream = 0, local = 0;
        locate(channels[k], stream, local);
        const auto& [samples, count] = decoded.at(stream);
        const int64_t have = int64_t(samples.size()) / std::max(1, count);
        const bool centre = channels.size() == 1;
        for (int64_t i = 0; i < have; ++i) {
            const float v = samples[size_t(i * count + local)];
            if (centre || k % 2 == 0) buf->samples[size_t(i) * 2] += v;
            if (centre || k % 2 == 1) buf->samples[size_t(i) * 2 + 1] += v;
        }
    }
    return buf;
}

PeaksPtr computePeaks(const AudioBuffer& buf, int samplesPerBucket) {
    auto p = std::make_shared<Peaks>();
    p->samplesPerBucket = std::max(1, samplesPerBucket);
    p->sampleRate = buf.sampleRate;
    int64_t frames = buf.frames();
    int64_t buckets = (frames + p->samplesPerBucket - 1) / p->samplesPerBucket;
    p->minmax.resize(size_t(buckets) * 2);
    for (int64_t b = 0; b < buckets; ++b) {
        float lo = 0, hi = 0;
        int64_t s0 = b * p->samplesPerBucket, s1 = std::min(frames, s0 + p->samplesPerBucket);
        const size_t nch = size_t(std::max(1, buf.channels));
        for (int64_t s = s0; s < s1; ++s) {
            // Stereo: the two sides' mean; an ambisonic field: its omnidirectional W.
            float v = nch == 2 ? 0.5f * (buf.samples[size_t(s) * 2] + buf.samples[size_t(s) * 2 + 1]) : buf.samples[size_t(s) * nch];
            lo = std::min(lo, v);
            hi = std::max(hi, v);
        }
        p->minmax[size_t(b) * 2] = lo;
        p->minmax[size_t(b) * 2 + 1] = hi;
    }
    return p;
}

}  // namespace montage
