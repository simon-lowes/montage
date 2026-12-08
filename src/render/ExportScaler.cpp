#include "ExportScaler.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "media/Image.h"
#include "media/YcbcrExact.h"

extern "C" {
#include <libavutil/common.h>
#include <libavutil/frame.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

namespace montage {

SwsContext* exportPictureScaler(SwsContext* sws, int srcW, int srcH, int dstW, int dstH, AVPixelFormat dst, AVChromaLocation loc,
                                AVColorSpace cs, AVColorRange range) {
    const AVPixelFormat srcFmt = AV_PIX_FMT_RGBA64LE;
    const int flags = SWS_BICUBIC | SWS_ACCURATE_RND | SWS_FULL_CHR_H_INP;
    if (!sws && (loc == AVCHROMA_LOC_TOPLEFT || loc == AVCHROMA_LOC_LEFT)) {
        // Chroma made where the encoder's format sites it (otherwise FFmpeg's scaler centres it, as the decoder reads
        // untagged 4:2:0 pictures). The cached context below keeps this one, as it matches.
        sws = sws_alloc_context();
        if (sws) {
            av_opt_set_int(sws, "srcw", srcW, 0);
            av_opt_set_int(sws, "srch", srcH, 0);
            av_opt_set_int(sws, "src_format", srcFmt, 0);
            av_opt_set_int(sws, "dstw", dstW, 0);
            av_opt_set_int(sws, "dsth", dstH, 0);
            av_opt_set_int(sws, "dst_format", dst, 0);
            av_opt_set_int(sws, "sws_flags", flags, 0);
            av_opt_set_int(sws, "dst_h_chr_pos", 0, 0);
            // (in 1/256 luma pixels: left, and top or centred between the lines it spans, as the decoder takes it)
            const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(dst);
            const int spans = d ? 1 << d->log2_chroma_h : 1;
            av_opt_set_int(sws, "dst_v_chr_pos", loc == AVCHROMA_LOC_TOPLEFT ? 0 : (spans - 1) * 128, 0);
            if (sws_init_context(sws, nullptr, nullptr) < 0) {
                sws_freeContext(sws);
                sws = nullptr;
            }
        }
    }
    sws = sws_getCachedContext(sws, srcW, srcH, srcFmt, dstW, dstH, dst, flags, nullptr, nullptr, nullptr);
    if (!sws) return nullptr;
    const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(dst);
    if (desc && !(desc->flags & AV_PIX_FMT_FLAG_RGB))
        sws_setColorspaceDetails(sws, sws_getCoefficients(SWS_CS_DEFAULT), 1,
                                 sws_getCoefficients(cs == AVCOL_SPC_BT2020_NCL ? SWS_CS_BT2020 : SWS_CS_ITU709),
                                 range == AVCOL_RANGE_JPEG ? 1 : 0, 0, 1 << 16, 1 << 16);
    return sws;
}

}  // namespace montage

namespace montage {

namespace {

const YcbcrMatrixInfo& matrixOf(AVColorSpace cs) {
    const char* id = "bt709";
    switch (cs) {
        case AVCOL_SPC_BT470BG:
        case AVCOL_SPC_SMPTE170M: id = "bt601"; break;
        case AVCOL_SPC_BT2020_NCL: id = "bt2020"; break;
        case AVCOL_SPC_SMPTE240M: id = "smpte240m"; break;
        case AVCOL_SPC_FCC: id = "fcc"; break;
        default: break;
    }
    return *findYcbcrMatrix(id);
}

// One component's place in a frame, as its format's descriptor gives it.
struct Component {
    uint8_t* data = nullptr;
    int linesize = 0, step = 0, offset = 0, shift = 0;
    bool wide = false;  // two bytes, little-endian
    void put(int x, int y, int code) const {
        uint8_t* at = data + ptrdiff_t(y) * linesize + ptrdiff_t(x) * step + offset;
        const unsigned v = unsigned(code) << shift;  // (a 16-bit word's bits below a shifted sample are padding: zero)
        at[0] = uint8_t(v);
        if (wide) at[1] = uint8_t(v >> 8);
    }
};

}  // namespace

bool exportPictureExact(const uint16_t* rgba, AVFrame* dst, AVChromaLocation loc, AVColorSpace cs, AVColorRange range) {
    const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(AVPixelFormat(dst->format));
    if (!d || !rgba || d->nb_components < 3 || (d->flags & (AV_PIX_FMT_FLAG_BE | AV_PIX_FMT_FLAG_BITSTREAM | AV_PIX_FMT_FLAG_PAL |
                                                            AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_FLOAT | AV_PIX_FMT_FLAG_HWACCEL)))
        return false;
    if (d->log2_chroma_w > 1 || d->log2_chroma_h > 1 || std::strncmp(d->name, "xyz", 3) == 0) return false;
    const int bits = d->comp[0].depth;
    if (bits < 8 || bits > 16) return false;
    Component comp[4];
    const int n = std::min(4, int(d->nb_components));
    for (int i = 0; i < n; ++i) {
        const AVComponentDescriptor& c = d->comp[i];
        if (c.depth != bits || c.shift + c.depth > 16) return false;
        comp[i] = {dst->data[c.plane], dst->linesize[c.plane], c.step, c.offset, c.shift, c.shift + c.depth > 8};
        if (!comp[i].data) return false;
    }
    const bool alpha = n == 4 && (d->flags & AV_PIX_FMT_FLAG_ALPHA);
    const int w = dst->width, h = dst->height, sw = d->log2_chroma_w, sh = d->log2_chroma_h;
    const int cw = AV_CEIL_RSHIFT(w, sw), ch = AV_CEIL_RSHIFT(h, sh);
    const YcbcrCoding coding = ycbcrCoding(matrixOf(cs), range == AVCOL_RANGE_JPEG, bits);
    const YcbcrLevels lv = ycbcrLevels(coding);
    const double kr = coding.kr, kb = coding.kb, kg = 1 - kr - kb;
    // Co-sited with a luma sample along an axis (left; top or top left), or between two (centred).
    const bool cositedX = loc == AVCHROMA_LOC_LEFT || loc == AVCHROMA_LOC_TOPLEFT || loc == AVCHROMA_LOC_BOTTOMLEFT;
    const bool cositedY = loc == AVCHROMA_LOC_TOPLEFT || loc == AVCHROMA_LOC_TOP;
    auto pixel = [&](int x, int y) { return rgba + (size_t(y) * size_t(w) + size_t(x)) * 4; };
    // Luma (and alpha), each pixel.
    parallelRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < w; ++x) {
                const uint16_t* p = pixel(x, y);
                const double r = p[0] / 65535.0, g = p[1] / 65535.0, b = p[2] / 65535.0;
                comp[0].put(x, y, roundCode(lv.yOff + lv.yRange * (kr * r + kg * g + kb * b), bits));
                if (alpha) comp[3].put(x, y, roundCode(p[3] / 65535.0 * ycbcrTopCode(coding), bits));
            }
    });
    // Chroma: each luma row's Cb and Cr (as E′C) filtered along the row to the chroma columns, then down to the rows.
    auto rowChroma = [&](int y, std::vector<double>& out) {
        std::vector<double> c(size_t(w) * 2);
        for (int x = 0; x < w; ++x) {
            const uint16_t* p = pixel(x, y);
            const double r = p[0] / 65535.0, g = p[1] / 65535.0, b = p[2] / 65535.0, Y = kr * r + kg * g + kb * b;
            c[size_t(x) * 2] = (b - Y) / (2 * (1 - kb));
            c[size_t(x) * 2 + 1] = (r - Y) / (2 * (1 - kr));
        }
        out.assign(size_t(cw) * 2, 0);
        for (int i = 0; i < cw; ++i)
            for (int k = 0; k < 2; ++k) {
                auto at = [&](int x) { return c[size_t(std::clamp(x, 0, w - 1)) * 2 + size_t(k)]; };
                const int x = i << sw;
                out[size_t(i) * 2 + size_t(k)] = !sw ? at(x) : cositedX ? (at(x - 1) + 2 * at(x) + at(x + 1)) / 4 : (at(x) + at(x + 1)) / 2;
            }
    };
    parallelRows(ch, [&](int j0, int j1) {
        std::vector<double> a, b, c, v(size_t(cw) * 2);
        for (int j = j0; j < j1; ++j) {
            const int y = j << sh;
            if (!sh) {
                rowChroma(y, v);
            } else if (cositedY) {
                rowChroma(std::max(0, y - 1), a), rowChroma(y, b), rowChroma(std::min(h - 1, y + 1), c);
                for (size_t i = 0; i < v.size(); ++i) v[i] = (a[i] + 2 * b[i] + c[i]) / 4;
            } else {
                rowChroma(y, a), rowChroma(std::min(h - 1, y + 1), b);
                for (size_t i = 0; i < v.size(); ++i) v[i] = (a[i] + b[i]) / 2;
            }
            for (int i = 0; i < cw; ++i) {
                comp[1].put(i, j, roundCode(lv.cOff + lv.cRange * v[size_t(i) * 2], bits));
                comp[2].put(i, j, roundCode(lv.cOff + lv.cRange * v[size_t(i) * 2 + 1], bits));
            }
        }
    });
    return true;
}

}  // namespace montage
