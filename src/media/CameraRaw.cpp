#include "CameraRaw.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <memory>

#include "DngOpcodes.h"

#ifdef MONTAGE_WITH_LIBRAW
#include <libraw/libraw.h>
#endif

namespace montage {

bool rawAvailable() {
#ifdef MONTAGE_WITH_LIBRAW
    return true;
#else
    return false;
#endif
}

bool isRawPath(const std::string& path) {
    const size_t dot = path.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string ext = path.substr(dot + 1);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    static const char* const kExts[] = {"cr2", "cr3", "crw", "nef", "nrw", "arw", "srf", "sr2", "raf", "rw2", "orf", "pef",
                                        "dng", "srw", "3fr", "fff", "iiq", "mos", "mef", "mrw", "x3f", "erf", "kdc", "rwl", "raw"};
    return std::any_of(std::begin(kExts), std::end(kExts), [&](const char* e) { return ext == e; });
}

#ifdef MONTAGE_WITH_LIBRAW
namespace {

std::unique_ptr<LibRaw> openRaw(const std::string& path, std::string* error) {
    auto raw = std::make_unique<LibRaw>();
    // As most raw developers do: the camera's white balance, AHD demosaicing,
    // Rec.709 primaries and curve (LibRaw's sRGB output with its default BT.709 gamma), 16 bits, at the exposure the
    // camera recorded: no automatic brightening, which would differ from frame to frame of a CinemaDNG run.
    auto& p = raw->imgdata.params;
    p.no_auto_bright = 1;
    p.use_camera_wb = 1;
    p.use_camera_matrix = 1;
    p.output_color = 1;
    p.output_bps = 16;
    p.user_qual = 3;
    const int rc = raw->open_file(path.c_str());
    if (rc != LIBRAW_SUCCESS) {
        if (error) *error = "Cannot read " + path + " as a camera raw file: " + libraw_strerror(rc);
        return nullptr;
    }
    return raw;
}

// LibRaw's output curve (dcraw's gamma_curve, mode 2): a power `pwr` with a straight part of slope `ts` at the
// bottom, as LibRaw makes the Rec.709 curve from 0.45 and 4.5. Linear 0..1 in, 0..1 out.
struct OutputCurve {
    double g[5]{};
    OutputCurve(double pwr, double ts) {
        g[0] = pwr, g[1] = ts;
        double bnd[2] = {0, 0};
        bnd[g[1] >= 1] = 1;
        if (g[1] != 0 && (g[1] - 1) * (g[0] - 1) <= 0) {
            for (int i = 0; i < 48; ++i) {
                g[2] = (bnd[0] + bnd[1]) / 2;
                if (g[0] != 0) bnd[(std::pow(g[2] / g[1], -g[0]) - 1) / g[0] - 1 / g[2] > -1] = g[2];
                else bnd[g[2] / std::exp(1 - 1 / g[2]) < g[1]] = g[2];
            }
            g[3] = g[2] / g[1];
            if (g[0] != 0) g[4] = g[2] * (1 / g[0] - 1);
        }
    }
    double operator()(double r) const {
        if (r >= 1) return 1;
        if (r <= 0) return 0;
        return r < g[3] ? r * g[1] : std::pow(r, g[0]) * (1 + g[4]) - g[4];
    }
};

// A DNG's opcode lists 1 and 2 applied to its raw values as LibRaw unpacked them (list 1 to the whole stored picture,
// list 2 to the active area): a Bayer mosaic's, or a linear DNG's planes (demosaiced already, or monochrome). `kept`
// gets the part of the active area TrimBounds kept (empty when none trimmed). False when `cancel` stopped it.
bool applyMosaicOpcodes(LibRaw& raw, const DngOpcodeLists& lists, const std::atomic<bool>* cancel, DngBounds& kept) {
    kept = {};
    auto& rd = raw.imgdata.rawdata;
    const auto& sz = raw.imgdata.sizes;
    const auto& col = raw.imgdata.color;
    const unsigned filters = raw.imgdata.idata.filters;
    // What the values are: a Bayer mosaic (one plane), a monochrome one, or a linear DNG's three or four planes.
    uint16_t* data = nullptr;
    int planes = 1, pixelStride = 1;
    bool bayer = false;
    if (rd.raw_image && filters && filters != 9) data = rd.raw_image, bayer = true;  // (X-Trans: passed over)
    else if (rd.raw_image && !filters) data = rd.raw_image;
    else if (rd.color4_image) data = &rd.color4_image[0][0], pixelStride = 4, planes = std::clamp(int(raw.imgdata.idata.colors), 1, 4);
    else if (rd.color3_image) data = &rd.color3_image[0][0], pixelStride = 3, planes = 3;
    if (!data || sz.raw_pitch < 2) return true;
    const int stride = int(sz.raw_pitch / 2);
    auto run = [&](int stage, uint16_t* at, int w, int h, const double* pattern, int rows, int cols, DngBounds* trim) {
        const DngOpcodeList& list = lists.list[stage - 1];
        const double black = stage == 1 ? 0 : col.black, white = stage == 1 ? 65535 : col.maximum > 0 ? col.maximum : 65535;
        if (bayer) return applyDngMosaicOpcodes(list, stage, at, w, h, stride, black, white, pattern, rows, cols, cancel, {}, trim) >= 0;
        double planeBlack[4];
        for (int c = 0; c < 4; ++c) planeBlack[c] = col.black + col.cblack[c];
        return applyDngLinearOpcodes(list, stage, at, w, h, planes, pixelStride, stride, planeBlack, white, cancel, {}, trim) >= 0;
    };
    // List 1 over the whole stored picture; the part it keeps, in it.
    DngBounds keep1{0, 0, sz.raw_height, sz.raw_width};
    if (!lists.list[0].empty()) {
        DngBounds t;
        if (!run(1, data, sz.raw_width, sz.raw_height, nullptr, 0, 0, &t)) return false;
        if (!t.empty()) keep1 = t;
    }
    // List 2 over the active area (of what list 1 kept).
    const int top = std::max(int(sz.top_margin), keep1.top), left = std::max(int(sz.left_margin), keep1.left);
    const int bottom = std::min(int(sz.top_margin + sz.height), keep1.bottom), right = std::min(int(sz.left_margin + sz.width), keep1.right);
    if (bottom <= top || right <= left || bottom > sz.raw_height || right > sz.raw_width) return true;
    DngBounds keep2{top, left, bottom, right};
    if (!lists.list[1].empty()) {
        // The black level by position: each mosaic colour's, and the DNG's BlackLevel pattern (its repeat in cblack[4], [5],
        // its values from cblack[6]) where LibRaw has not yet folded it in (counted from the area's corner).
        const unsigned pr = col.cblack[4], pc = col.cblack[5];
        const bool repeat = pr > 0 && pc > 0 && pr <= 64 && pc <= 64 && 6 + pr * pc <= LIBRAW_CBLACK_SIZE;
        const int rows = repeat ? int(pr % 2 ? pr * 2 : pr) : 2, cols = repeat ? int(pc % 2 ? pc * 2 : pc) : 2;
        std::vector<double> pattern(size_t(rows) * size_t(cols));
        const int dy = top - int(sz.top_margin), dx = left - int(sz.left_margin);
        for (int y = 0; y < rows; ++y)
            for (int x = 0; x < cols; ++x) {
                const int ay = y + dy, ax = x + dx;
                pattern[size_t(y) * size_t(cols) + size_t(x)] = (bayer ? col.cblack[std::clamp(raw.COLOR(ay, ax), 0, 3)] : 0) +
                                                              (repeat ? col.cblack[6 + (unsigned(ay) % pr) * pc + unsigned(ax) % pc] : 0);
            }
        uint16_t* active = data + size_t(top) * size_t(stride) + size_t(left) * size_t(pixelStride);
        DngBounds t;
        if (!run(2, active, right - left, bottom - top, pattern.data(), rows, cols, &t)) return false;
        if (!t.empty()) keep2 = DngBounds{top + t.top, left + t.left, top + t.bottom, left + t.right};
    }
    // What is kept, in the active area's pixels (when not the whole of it).
    const DngBounds inActive{keep2.top - int(sz.top_margin), keep2.left - int(sz.left_margin), keep2.bottom - int(sz.top_margin),
                             keep2.right - int(sz.left_margin)};
    if (inActive.top != 0 || inActive.left != 0 || inActive.bottom != sz.height || inActive.right != sz.width) kept = inActive;
    return true;
}

std::string cameraName(const LibRaw& raw) {
    const auto& id = raw.imgdata.idata;
    std::string make = id.make, model = id.model;
    // Most models already start with the maker's name.
    if (!make.empty() && model.rfind(make, 0) != 0) return make + " " + model;
    return model.empty() ? make : model;
}


// XYZ to the camera's raw values: LibRaw's matrix for the model, else the DNG's ColorMatrix (the one for daylight when
// there are two), else worked back from its camera to sRGB matrix and the daylight multipliers.
bool cameraFromXyz(const LibRaw& raw, float out[3][3]) {
    auto nonzero = [](const float m[][3]) {
        double sum = 0;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) sum += std::fabs(m[r][c]);
        return sum > 1e-6;
    };
    auto copy = [&](const float m[][3]) {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) out[r][c] = m[r][c];
        return true;
    };
    const auto& col = raw.imgdata.color;
    if (nonzero(col.cam_xyz)) return copy(col.cam_xyz);
    const libraw_dng_color_t* pick = nullptr;
    for (const auto& d : col.dng_color)
        if (nonzero(d.colormatrix) && (!pick || d.illuminant == 21 || d.illuminant == 23)) pick = &d;  // D65, D50
    if (pick) return copy(pick->colormatrix);
    // rgb_cam takes white-balanced camera values to sRGB: camera = diag(1 / pre_mul) * inverse(rgb_cam) * sRGB-from-XYZ.
    double m[3][3], inv[3][3];
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) m[r][c] = col.rgb_cam[r][c];
    const double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                       m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    if (std::fabs(det) < 1e-9 || col.pre_mul[0] <= 0 || col.pre_mul[1] <= 0 || col.pre_mul[2] <= 0) return false;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            inv[c][r] = (m[(r + 1) % 3][(c + 1) % 3] * m[(r + 2) % 3][(c + 2) % 3] - m[(r + 1) % 3][(c + 2) % 3] * m[(r + 2) % 3][(c + 1) % 3]) / det;
    static const double srgbFromXyz[3][3] = {{3.2406, -1.5372, -0.4986}, {-0.9689, 1.8758, 0.0415}, {0.0557, -0.2040, 1.0570}};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) {
            double v = 0;
            for (int k = 0; k < 3; ++k) v += inv[r][k] * srgbFromXyz[k][c];
            out[r][c] = float(v / col.pre_mul[r]);
        }
    return true;
}

}  // namespace
#endif

bool probeRaw(const std::string& path, RawInfo& info, std::string* error) {
#ifdef MONTAGE_WITH_LIBRAW
    auto raw = openRaw(path, error);
    if (!raw) return false;
    raw->adjust_sizes_info_only();  // the developed size, turned upright
    info.width = raw->imgdata.sizes.iwidth;
    info.height = raw->imgdata.sizes.iheight;
    info.camera = cameraName(*raw);
    if (info.width <= 0 || info.height <= 0) {
        if (error) *error = path + " has no picture LibRaw can develop";
        return false;
    }
    return true;
#else
    if (error) *error = "This build of Montage cannot read camera raw files (built without LibRaw)";
    (void)path, (void)info;
    return false;
#endif
}

bool whiteBalanceMultipliers(const float camFromXyz[3][3], double kelvin, double tint, float out[3]) {
    // The light's chromaticity on the Planckian locus (Kim et al.'s cubic fit, 1667 K to 25000 K).
    const double t = std::clamp(kelvin, 1667.0, 25000.0);
    const double x = t <= 4000 ? -0.2661239e9 / (t * t * t) - 0.2343589e6 / (t * t) + 0.8776956e3 / t + 0.179910
                               : -3.0258469e9 / (t * t * t) + 2.1070379e6 / (t * t) + 0.2226347e3 / t + 0.240390;
    const double y = t <= 2222   ? -1.1063814 * x * x * x - 1.34811020 * x * x + 2.18555832 * x - 0.20219683
                     : t <= 4000 ? -0.9549476 * x * x * x - 1.37418593 * x * x + 2.09137015 * x - 0.16748867
                                 : 3.0817580 * x * x * x - 5.87338670 * x * x + 3.75112997 * x - 0.37001483;
    const double xyz[3] = {x / y, 1.0, (1 - x - y) / y};
    double cam[3];
    for (int r = 0; r < 3; ++r) cam[r] = camFromXyz[r][0] * xyz[0] + camFromXyz[r][1] * xyz[1] + camFromXyz[r][2] * xyz[2];
    if (cam[0] <= 1e-6 || cam[1] <= 1e-6 || cam[2] <= 1e-6) return false;
    // What makes that light grey, with green kept at 1; the tint takes green down (magenta) or up (green).
    out[0] = float(cam[1] / cam[0]);
    out[1] = float(std::pow(2.0, -tint / 150.0));
    out[2] = float(cam[1] / cam[2]);
    return true;
}

bool developRaw(const std::string& path, RawImage& out, std::string* error, const RawSettings& settings, const std::atomic<bool>* cancel,
                const std::function<void(double)>& opcodeProgress) {
#ifdef MONTAGE_WITH_LIBRAW
    auto stop = [&] { return cancel && cancel->load(); };
    auto cancelled = [&] {
        if (error) *error = "Developing " + path + " was cancelled";
        return false;
    };
    if (stop()) return cancelled();
    auto raw = openRaw(path, error);
    if (!raw) return false;
    // (LibRaw asks between its steps whether to go on)
    if (cancel)
        raw->set_progress_handler([](void* data, enum LibRaw_progress, int, int) { return static_cast<const std::atomic<bool>*>(data)->load() ? 1 : 0; },
                                  const_cast<std::atomic<bool>*>(cancel));
    auto& p = raw->imgdata.params;
    if (settings.exposure != 0) {
        // LibRaw's own exposure shift reaches -2 to +3 stops (rolling brightened highlights off rather than clipping
        // them); the rest is a straight gain before the output curve.
        const double gain = std::pow(2.0, settings.exposure);
        const double shift = std::clamp(gain, 0.25, 8.0);
        p.exp_correc = 1;
        p.exp_shift = float(shift);
        p.exp_preser = settings.exposure > 0 ? 0.5f : 0.0f;
        p.bright = float(gain / shift);
    }
    if (settings.temperature > 0) {
        float camFromXyz[3][3];
        float mul[3];
        if (cameraFromXyz(*raw, camFromXyz) && whiteBalanceMultipliers(camFromXyz, settings.temperature, settings.tint, mul)) {
            p.use_camera_wb = 0;
            p.use_auto_wb = 0;
            p.user_mul[0] = mul[0], p.user_mul[1] = mul[1], p.user_mul[2] = mul[2], p.user_mul[3] = mul[1];
        }
    }
    if (settings.temperature <= 0 && settings.tint != 0) {
        // A tint on the camera's own white balance.
        const float* as = raw->imgdata.color.cam_mul[1] > 0 ? raw->imgdata.color.cam_mul : raw->imgdata.color.pre_mul;
        if (as[1] > 0) {
            p.use_camera_wb = 0;
            p.use_auto_wb = 0;
            const float g = as[1] * float(std::pow(2.0, -settings.tint / 150.0));
            p.user_mul[0] = as[0] / as[1], p.user_mul[1] = g / as[1], p.user_mul[2] = as[2] / as[1], p.user_mul[3] = g / as[1];
        }
    }
    p.highlight = settings.highlights == 1 ? 2 : settings.highlights == 2 ? 5 : 0;
    if (p.highlight != 0) {
        // To keep highlights LibRaw scales by the largest white balance multiplier instead of the smallest, which
        // darkens the whole picture by their ratio (a stop or more); that is given back so the exposure holds.
        const auto& col = raw->imgdata.color;
        const float* mul = p.user_mul[0] > 0 ? p.user_mul : p.use_camera_wb && col.cam_mul[0] > 0 && col.cam_mul[1] > 0 ? col.cam_mul : col.pre_mul;
        float lo = 0, hi = 0;
        for (int c = 0; c < 4; ++c) {
            if (mul[c] <= 0) continue;
            lo = lo > 0 ? std::min(lo, mul[c]) : mul[c];
            hi = std::max(hi, mul[c]);
        }
        if (lo > 0) p.bright *= hi / lo;
    }
    if (settings.half) p.half_size = 1;
    DngOpcodeLists opcodes;
    if (settings.dngOpcodes) readDngOpcodeLists(path, opcodes);
    // List 3 works on the demosaiced picture as the sensor saw it (before it is turned upright), linear: LibRaw is asked
    // for that, and the output curve and the turn are made here once the opcodes are applied.
    // A TrimBounds in lists 1 or 2 cuts the developed picture, which is done here too.
    const bool pictureOpcodes = !opcodes.list[2].empty() || dngListTrims(opcodes.list[0]) || dngListTrims(opcodes.list[1]);
    const int flip = raw->imgdata.sizes.flip;
    int fullWidth = raw->imgdata.sizes.width, fullHeight = raw->imgdata.sizes.height;
    if (pictureOpcodes) {
        p.user_flip = 0;
        p.gamm[0] = p.gamm[1] = 1;
    }
    int rc = raw->unpack();
    DngBounds kept;
    if (rc == LIBRAW_SUCCESS && !opcodes.empty() && !applyMosaicOpcodes(*raw, opcodes, cancel, kept)) return cancelled();
    if (rc == LIBRAW_SUCCESS) rc = raw->dcraw_process();
    if (stop() || rc == LIBRAW_CANCELLED_BY_CALLBACK) return cancelled();
    if (rc != LIBRAW_SUCCESS) {
        if (error) *error = "Cannot develop " + path + ": " + libraw_strerror(rc);
        return false;
    }
    libraw_processed_image_t* img = raw->dcraw_make_mem_image(&rc);
    if (!img || rc != LIBRAW_SUCCESS) {
        if (error) *error = "Cannot develop " + path + ": " + libraw_strerror(rc);
        if (img) LibRaw::dcraw_clear_mem(img);
        return false;
    }
    std::unique_ptr<libraw_processed_image_t, void (*)(libraw_processed_image_t*)> hold(img, LibRaw::dcraw_clear_mem);
    if (img->type != LIBRAW_IMAGE_BITMAP || img->bits != 16 || (img->colors != 3 && img->colors != 1)) {
        if (error) *error = "Unexpected developed image from " + path;
        return false;
    }
    const auto* src = reinterpret_cast<const uint16_t*>(img->data);
    if (pictureOpcodes) {
        int w = img->width, h = img->height;
        const int planes = img->colors;
        std::vector<float> lin(size_t(w) * size_t(h) * size_t(planes));
        if (!kept.empty() && fullWidth > 0 && fullHeight > 0) {
            // Cut to what lists 1 and 2 kept (at half size, its half), before list 3 works on it.
            const double sy = double(h) / fullHeight, sx = double(w) / fullWidth;
            const int top = std::clamp(int(std::lround(kept.top * sy)), 0, h - 1), left = std::clamp(int(std::lround(kept.left * sx)), 0, w - 1);
            const int bottom = std::clamp(int(std::lround(kept.bottom * sy)), top + 1, h), right = std::clamp(int(std::lround(kept.right * sx)), left + 1, w);
            const int nw = right - left, nh = bottom - top;
            lin.resize(size_t(nw) * size_t(nh) * size_t(planes));
            for (int y = 0; y < nh; ++y)
                for (int x = 0; x < nw * planes; ++x)
                    lin[size_t(y) * size_t(nw) * size_t(planes) + size_t(x)] = src[(size_t(top + y) * size_t(w) + size_t(left)) * size_t(planes) + size_t(x)] / 65535.0f;
            w = nw, h = nh;
            fullWidth = kept.right - kept.left, fullHeight = kept.bottom - kept.top;
        } else {
            for (size_t i = 0; i < lin.size(); ++i) lin[i] = src[i] / 65535.0f;
        }
        DngBounds trimmed;
        if (applyDngPictureOpcodes(opcodes.list[2], lin.data(), w, h, planes, fullWidth, fullHeight, cancel, opcodeProgress, &trimmed) < 0)
            return cancelled();
        if (!trimmed.empty()) w = trimmed.right - trimmed.left, h = trimmed.bottom - trimmed.top;
        // The Rec.709 curve LibRaw would have made, then the turn upright (dcraw's flip_index).
        const OutputCurve curve(0.45, 4.5);
        std::vector<uint16_t> table(65536);
        for (size_t i = 0; i < table.size(); ++i) table[i] = uint16_t(std::lround(std::min(65535.0, 65536.0 * curve(double(i) / 65536.0))));
        const bool swap = flip & 4;
        out.width = swap ? h : w;
        out.height = swap ? w : h;
        out.rgb.resize(size_t(out.width) * size_t(out.height) * 3);
        for (int row = 0; row < out.height; ++row)
            for (int c = 0; c < out.width; ++c) {
                int r = row, k = c;
                if (swap) std::swap(r, k);
                if (flip & 2) r = h - 1 - r;
                if (flip & 1) k = w - 1 - k;
                const float* s = &lin[(size_t(r) * size_t(w) + size_t(k)) * size_t(planes)];
                uint16_t* d = &out.rgb[(size_t(row) * size_t(out.width) + size_t(c)) * 3];
                for (int ch = 0; ch < 3; ++ch) d[ch] = table[size_t(std::clamp(std::lround(s[planes == 3 ? ch : 0] * 65535.0f), 0L, 65535L))];
            }
        return true;
    }
    out.width = img->width;
    out.height = img->height;
    out.rgb.resize(size_t(out.width) * size_t(out.height) * 3);
    if (img->colors == 3) std::memcpy(out.rgb.data(), src, out.rgb.size() * sizeof(uint16_t));
    else
        for (size_t i = 0; i < size_t(out.width) * size_t(out.height); ++i) out.rgb[i * 3] = out.rgb[i * 3 + 1] = out.rgb[i * 3 + 2] = src[i];
    return true;
#else
    if (error) *error = "This build of Montage cannot read camera raw files (built without LibRaw)";
    (void)path, (void)out, (void)settings, (void)cancel, (void)opcodeProgress;
    return false;
#endif
}

}  // namespace montage
