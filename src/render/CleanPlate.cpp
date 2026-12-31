#include "CleanPlate.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>

#include "media/Double2.h"
#include "render/ColorSpace.h"
#include "render/Ofx.h"
#include "render/Processing.h"

namespace montage {

namespace {

thread_local CleanPlateContext tPlate;

// The screen colour's lead over the other two (Screen Balance weighing the larger against the smaller), as the
// Keyer measures it.
struct Dominance {
    int dom = 1, o1 = 2, o2 = 0;
    float balance = 0.5f;
    explicit Dominance(const float key[3], float b) : balance(b) {
        dom = (key[1] >= key[0] && key[1] >= key[2]) ? 1 : (key[2] >= key[0] ? 2 : 0);
        o1 = (dom + 1) % 3, o2 = (dom + 2) % 3;
    }
    // (of four colours at once: their reds, greens and blues)
    Float4 operator()(const Float4 (&c)[3]) const {
        const Float4 larger = c[o1] < c[o2] ? c[o2] : c[o1], smaller = c[o2] < c[o1] ? c[o2] : c[o1];
        return c[dom] - (balance * larger + (1 - balance) * smaller);
    }
};

// `img` (in `from`) into the colours the effect running now works in (currentWorkingSpace: a scene-referred
// sequence's display values, for the Keyer).
void intoEffectColours(Image& img, const ColorSpace* from) {
    const ColorSpace& here = currentWorkingSpace();
    if (!from || from == &here || img.empty()) return;
    const SceneGrading* sg = currentSceneGrading();
    if (sg && &here == sg->display) outputTransform(img, *from, here, sg->peakNits, sg->kind, true);
    else convertExactly(img, *from, here);
}

// `src` resampled (bilinear, pixel centres matched) to w x h.
Image resized(const Image& src, int w, int h) {
    if (src.width == w && src.height == h) return src;
    Image out(w, h);
    const double sx = double(src.width) / w, sy = double(src.height) / h;
    parallelRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const double fy = std::clamp((y + 0.5) * sy - 0.5, 0.0, double(src.height - 1));
            const int j0 = int(fy), j1 = std::min(j0 + 1, src.height - 1);
            const float b = float(fy - j0);
            for (int x = 0; x < w; ++x) {
                const double fx = std::clamp((x + 0.5) * sx - 0.5, 0.0, double(src.width - 1));
                const int i0 = int(fx), i1 = std::min(i0 + 1, src.width - 1);
                const float a = float(fx - i0);
                const float *p00 = src.at(i0, j0), *p10 = src.at(i1, j0), *p01 = src.at(i0, j1), *p11 = src.at(i1, j1);
                float* q = out.at(x, y);
                for (int k = 0; k < 4; ++k)
                    q[k] = (p00[k] * (1 - a) + p10[k] * a) * (1 - b) + (p01[k] * (1 - a) + p11[k] * a) * b;
            }
        }
    });
    return out;
}

using Bytes16 = uint8_t __attribute__((vector_size(16)));
inline Bytes16 loadBytes16(const uint8_t* p) {
    Bytes16 v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

// The pixels of a mask (0 or 1) shrunk by r px (a pixel stays only when every pixel within r of it is set).
void shrinkMask(std::vector<uint8_t>& mask, int w, int h, double r) {
    if (r <= 0) return;
    if (!(r <= 200)) {  // (beyond what the bytes below count to, or not a number)
        std::vector<uint8_t> outside(mask.size());
        for (size_t i = 0; i < mask.size(); ++i) outside[i] = mask[i] ? 0 : 1;
        const std::vector<float> d = distanceTransform(outside, w, h);
        for (size_t i = 0; i < mask.size(); ++i) mask[i] = mask[i] && d[i] > r ? 1 : 0;
        return;
    }
    // Squared distances between pixels are whole numbers: the smallest that is out of reach (as distanceTransform's
    // distance, a float, is compared with r), and so how far up or down an unset pixel reaches in each column beside it.
    int beyond = 1;
    while (!(float(std::sqrt(double(beyond))) > r)) ++beyond;
    std::vector<uint8_t> reach;
    for (int dx = 0; dx * dx < beyond; ++dx) {
        int dy = 0;
        while (dx * dx + (dy + 1) * (dy + 1) < beyond) ++dy;
        reach.push_back(uint8_t(dy));
    }
    const int R = int(reach.size()) - 1, stride = R + w + 16 + R;
    std::vector<uint8_t> shrunk(mask.size());
    parallelRows(h, [&](int y0, int y1) {
        // Each pixel's distance to the nearest unset one of its column (255: none near; so too outside the picture),
        // from the rows above, then from those below; as far as R rows outside the band, which is as far as it matters.
        const int top = std::max(0, y0 - R), rows = std::min(h, y1 + R) - top;
        PixelVector<uint8_t> away(size_t(rows) * size_t(stride));
        auto row = [&](int y) { return away.data() + size_t(y - top) * size_t(stride); };
        auto nextTo = [&](int y, int other) {
            uint8_t* p = row(y);
            const uint8_t* q = row(other);
            for (int x = R; x < R + w; x += 16) {
                const Bytes16 here = loadBytes16(p + x), there = loadBytes16(q + x), further = there - Bytes16(there != 255);
                const Bytes16 least = further < here ? further : here;
                std::memcpy(p + x, &least, sizeof least);
            }
        };
        for (int y = top; y < top + rows; ++y) {
            uint8_t* p = row(y);
            const uint8_t* m = mask.data() + size_t(y) * size_t(w);
            std::memset(p, 255, size_t(stride));
            for (int x = 0; x < w; ++x) p[R + x] = m[x] ? 255 : 0;
            if (y > top) nextTo(y, y - 1);
        }
        for (int y = top + rows - 2; y >= y0; --y) nextTo(y, y + 1);
        for (int y = y0; y < y1; ++y) {
            const uint8_t* p = row(y) + R;
            uint8_t* out = shrunk.data() + size_t(y) * size_t(w);
            for (int x = 0; x < w; x += 16) {
                Bytes16 near = Bytes16(loadBytes16(p + x) <= reach[0]);
                for (int dx = 1; dx <= R; ++dx)
                    near |= Bytes16(loadBytes16(p + x - dx) <= reach[size_t(dx)]) | Bytes16(loadBytes16(p + x + dx) <= reach[size_t(dx)]);
                const Bytes16 stays = ~near & 1;
                std::memcpy(out + x, &stays, size_t(std::min(16, w - x)));
            }
        }
    });
    mask = std::move(shrunk);
}

// A pixel's four values in doubles, two at a time.
struct Double4 {
    Double2 a = {0, 0}, b = {0, 0};
    static Double4 from(const float* p) { return {load2(p), load2(p + 2)}; }
    Double4 operator+(const Double4& o) const { return {a + o.a, b + o.b}; }
    Double4 operator*(double k) const { return {a * k, b * k}; }
    Double4 operator/(double k) const { return {a / k, b / k}; }
    void store(float* p) const { store4(p, Float4{float(a[0]), float(a[1]), float(b[0]), float(b[1])}); }
};

// Fills the holes in a picture where `known` is zero: pulled down a pyramid of
// half-size levels (the mean of the known values below each cell) and pushed back up, each level's unknown cells
// then relaxed towards the mean of their neighbours `sweeps` times (an eighth of that on the finest level, a quarter
// on the next): a smooth, harmonic fill, so a straight ramp across a hole comes back straight. False, with the
// picture unchanged, when nothing is known.
bool fillHoles(Image& picture, const std::vector<uint8_t>& known, int sweeps) {
    struct Level {
        Image v;                // the values,
        PixelVector<float> wt;  // and how much of each cell is known (0..1)
        std::vector<std::vector<std::pair<int, int>>> holes;  // the runs of each row's cells not wholly known: [first, end)
        void allocate(int w, int h) { wt.resize(size_t(w) * size_t(h)), holes.resize(size_t(h)); }
        void findHoles(int y, int w) {
            const float* k = wt.data() + size_t(y) * size_t(w);
            for (int x = 0; x < w; ++x) {
                if (k[x] >= 1) continue;
                const int first = x;
                while (x < w && k[x] < 1) ++x;
                holes[size_t(y)].emplace_back(first, x);
            }
        }
    };
    std::vector<Level> levels(1);
    {
        const int w = picture.width, h = picture.height;
        Level& l = levels[0];
        l.allocate(w, h);
        parallelRows(h, [&](int y0, int y1) {
            for (size_t i = size_t(y0) * size_t(w); i < size_t(y1) * size_t(w); ++i) l.wt[i] = known[i] ? 1.0f : 0.0f;
            for (int y = y0; y < y1; ++y) l.findHoles(y, w);
        });
        if (std::all_of(l.holes.begin(), l.holes.end(), [](const auto& row) { return row.empty(); })) return true;
        if (std::all_of(l.holes.begin(), l.holes.end(), [&](const auto& row) { return row.size() == 1 && row[0] == std::pair(0, w); })) return false;
        l.v = std::move(picture);
    }
    // Pull: each cell of the next level the mean of the known values in its 2 x 2 below.
    while (levels.back().v.width > 1 || levels.back().v.height > 1) {
        const Level& f = levels.back();
        const int fw = f.v.width, fh = f.v.height;
        Level c;
        c.v = Image((fw + 1) / 2, (fh + 1) / 2, Image::Uninitialized{});
        c.allocate(c.v.width, c.v.height);
        parallelRows(c.v.height, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                float* wt = c.wt.data() + size_t(y) * size_t(c.v.width);
                for (int x = 0; x < c.v.width; ++x) {
                    const float *p = f.v.at(2 * x, 2 * y), *k = f.wt.data() + size_t(2 * y) * size_t(fw) + size_t(2 * x);
                    const int across = std::min(2, fw - 2 * x), down = std::min(2, fh - 2 * y);
                    float* out = c.v.at(x, y);
                    if (across == 2 && down == 2 && k[0] >= 1 && k[1] >= 1 && k[fw] >= 1 && k[fw + 1] >= 1) {  // (most of them)
                        const float* q = p + size_t(fw) * 4;
                        ((Double4() + Double4::from(p) + Double4::from(p + 4) + Double4::from(q) + Double4::from(q + 4)) * 0.25).store(out);
                        wt[x] = 1;
                        continue;
                    }
                    double sw = 0;
                    Double4 sum;
                    for (int dy = 0; dy < down; ++dy)
                        for (int dx = 0; dx < across; ++dx) {
                            const size_t i = size_t(dy) * size_t(fw) + size_t(dx);
                            if (k[i] <= 0) continue;
                            sw += k[i];
                            sum = sum + Double4::from(p + i * 4) * double(k[i]);
                        }
                    wt[x] = float(sw / (across * down));
                    (sw > 0 ? sum / sw : Double4()).store(out);
                }
                c.findHoles(y, c.v.width);
            }
        });
        levels.push_back(std::move(c));
    }
    // Push: each level's cells that are not wholly known take the level above (bilinear) for what they lack, then are
    // relaxed towards their neighbours' mean (red then black, so the result does not depend on the threads).
    for (int l = int(levels.size()) - 2; l >= 0; --l) {
        Level& f = levels[size_t(l)];
        const Image& c = levels[size_t(l) + 1].v;
        const int w = f.v.width, h = f.v.height;
        parallelRows(h, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                const double cy = std::clamp((y + 0.5) / 2 - 0.5, 0.0, double(c.height - 1));
                const int j0 = int(cy), j1 = std::min(j0 + 1, c.height - 1);
                const double b = cy - j0;
                for (const auto& [first, end] : f.holes[size_t(y)])
                    for (int x = first; x < end; ++x) {
                        const float k = f.wt[size_t(y) * size_t(w) + size_t(x)];
                        const double cx = std::clamp((x + 0.5) / 2 - 0.5, 0.0, double(c.width - 1));
                        const int i0 = int(cx), i1 = std::min(i0 + 1, c.width - 1);
                        const double a = cx - i0;
                        const Double4 up = (Double4::from(c.at(i0, j0)) * (1 - a) + Double4::from(c.at(i1, j0)) * a) * (1 - b) +
                                           (Double4::from(c.at(i0, j1)) * (1 - a) + Double4::from(c.at(i1, j1)) * a) * b;
                        float* p = f.v.at(x, y);
                        float had[4];
                        store4(had, load4(p) * k);
                        (Double4::from(had) + up * double(1 - k)).store(p);
                    }
            }
        });
        // (fewer on the two finest levels, where what is left to settle is local and a sweep costs the most)
        const int levelSweeps = sweeps <= 0 ? 0 : l == 0 ? std::max(1, sweeps / 8) : l == 1 ? std::max(1, sweeps / 4) : sweeps;
        for (int s = 0; s < levelSweeps; ++s)
            for (int colour = 0; colour < 2; ++colour)
                parallelRows(h, [&f, w, h, colour](int y0, int y1) {
                    const ptrdiff_t below = ptrdiff_t(w) * 4;
                    for (int y = y0; y < y1; ++y) {
                        float* row = f.v.row(y);
                        for (const auto& [first, end] : f.holes[size_t(y)])
                            for (int x = first + ((first + y + colour) & 1); x < end; x += 2) {
                                float* p = row + size_t(x) * 4;
                                if (x > 0 && x + 1 < w && y > 0 && y + 1 < h) {
                                    ((Double4() + Double4::from(p - 4) + Double4::from(p + 4) + Double4::from(p - below) + Double4::from(p + below)) * 0.25).store(p);
                                    continue;
                                }
                                Double4 sum;
                                int n = 0;
                                if (x > 0) sum = sum + Double4::from(p - 4), ++n;
                                if (x + 1 < w) sum = sum + Double4::from(p + 4), ++n;
                                if (y > 0) sum = sum + Double4::from(p - below), ++n;
                                if (y + 1 < h) sum = sum + Double4::from(p + below), ++n;
                                if (n) (sum / n).store(p);
                            }
                    }
                });
    }
    picture = std::move(levels[0].v);
    return true;
}

}  // namespace

const CleanPlateContext& currentCleanPlate() { return tPlate; }
CleanPlateScope::CleanPlateScope(CleanPlateContext context) : previous_(std::move(tPlate)) { tPlate = std::move(context); }
CleanPlateScope::~CleanPlateScope() { tPlate = std::move(previous_); }

PlateSettings plateSettings(const Effect& e, FrameTime t) {
    PlateSettings s;
    s.key[0] = float(e.p("key.r", t, 0.1)), s.key[1] = float(e.p("key.g", t, 0.75)), s.key[2] = float(e.p("key.b", t, 0.2));
    s.balance = float(std::clamp(e.p("balance", t, 0.5), 0.0, 1.0));
    s.threshold = float(std::clamp(e.p("plate_threshold", t, 50), 1.0, 100.0) / 100);
    s.erode = std::max(0.0, e.p("plate_erode", t, 3));
    s.frames = std::clamp(int(std::lround(e.p("plate_frames", t, 1))), 1, 9);
    s.spacing = std::max(1, int(std::lround(e.p("plate_spacing", t, 10))));
    s.blur = std::max(0.0, e.p("plate_blur", t, 0));
    return s;
}

std::vector<uint8_t> screenPixels(const Image& img, const PlateSettings& s) {
    const Dominance dominance(s.key, s.balance);
    const float least = s.threshold * std::max(1e-3f, dominance({all4(s.key[0]), all4(s.key[1]), all4(s.key[2])})[0]);
    std::vector<uint8_t> mask(size_t(img.width) * size_t(img.height), 0);
    parallelRows(img.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const float* p = img.row(y);
            uint8_t* out = mask.data() + size_t(y) * size_t(img.width);
            for (int x = 0; x < img.width; x += 4, p += 16) {
                const int n = std::min(4, img.width - x);
                float last[16] = {};  // (the row's last few, made up to four with transparent ones)
                if (n < 4) std::copy(p, p + n * 4, last);
                const Pixels4 c = loadPixels4(n < 4 ? last : p);
                const Int4 found = (c.a > 0) & (dominance({c.r / c.a, c.g / c.a, c.b / c.a}) >= least);
                for (int k = 0; k < n; ++k) out[x + k] = found[k] ? 1 : 0;
            }
        }
    });
    return mask;
}

namespace {

// The plates last made from several frames, for the same frame asked for again (the viewer redrawing, a keyer and its
// view of the plate): each costs the other frames' decodes and a median over them. Told apart by the settings, the frame,
// the size and a sample of the picture's pixels (another clip at the same time is another picture).
struct PlateKey {
    PlateSettings s;
    FrameTime t = 0;
    int w = 0, h = 0;
    double pixelScale = 0;
    const ColorSpace* space = nullptr;
    uint64_t sample = 0;
    uint64_t clip = 0, media = 0;
    bool operator==(const PlateKey& o) const {
        return std::equal(s.key, s.key + 3, o.s.key) && s.balance == o.s.balance && s.threshold == o.s.threshold && s.erode == o.s.erode &&
               s.frames == o.s.frames && s.spacing == o.s.spacing && s.blur == o.s.blur && t == o.t && w == o.w && h == o.h &&
               pixelScale == o.pixelScale && space == o.space && sample == o.sample && clip == o.clip && media == o.media;
    }
};
// The other frames plates are made from, as they were fetched (in the effect's colours, at the picture's size), so the
// next frame's plate decodes one new frame, not all of them again: up to 1 GiB, the least recently used going first.
// A clip's are dropped when its picture at a time it has kept differs (an edit upstream of the keyer, a slip).
struct KeptFrame {
    uint64_t clip = 0, media = 0;
    FrameTime t = 0;
    int w = 0, h = 0;
    const ColorSpace* space = nullptr;
    uint64_t sample = 0;  // (of the frame's pixels, as pixelSample)
    bool self = false;    // the picture the plate was made for (as the keyer has it), not one fetched
    std::shared_ptr<const Image> image;
};
std::mutex keptMutex;
std::deque<KeptFrame> keptFrames;  // (the most recently used first)
constexpr size_t kKeptBytes = size_t(1) << 30, kKeptCount = 2048;
struct MadePlate {
    PlateKey key;
    std::shared_ptr<const Image> plate;
    std::shared_ptr<const std::vector<uint8_t>> found;
};
std::mutex plateMutex;
std::deque<MadePlate> madePlates;  // (the last two)

Image buildCleanPlate(const PlateSettings& s, FrameTime t, const Image& img, double pixelScale, std::vector<uint8_t>* found, bool* whole);

uint64_t pixelSample(const Image& img) {
    uint64_t hash = 1469598103934665603ull;
    const size_t n = img.px.size(), step = std::max<size_t>(1, n / 4096) | 1;
    for (size_t i = 0; i < n; i += step) {
        uint32_t bits;
        std::memcpy(&bits, &img.px[i], 4);
        hash = (hash ^ bits) * 1099511628211ull;
    }
    return hash;
}

}  // namespace

Image makeCleanPlate(const PlateSettings& s, FrameTime t, const Image& img, double pixelScale, std::vector<uint8_t>* found) {
    const int w = img.width, h = img.height;
    if (img.empty()) return {};
    const CleanPlateContext& context = currentCleanPlate();
    const PlateKey key{s, t, w, h, pixelScale, context.space, s.frames > 1 ? pixelSample(img) : 0, context.clip, context.media};
    if (s.frames > 1) {
        std::lock_guard lock(plateMutex);
        for (const MadePlate& m : madePlates)
            if (m.key == key) {
                if (found) *found = *m.found;
                return *m.plate;
            }
    }
    std::vector<uint8_t> screen;
    bool whole = false;
    Image plate = buildCleanPlate(s, t, img, pixelScale, &screen, &whole);
    // (only one made from every frame it asks for: one missing some, the clip's ends or a fetch that failed, is made again)
    if (s.frames > 1 && whole && !plate.empty()) {
        std::lock_guard lock(plateMutex);
        madePlates.push_front({key, std::make_shared<const Image>(plate), std::make_shared<const std::vector<uint8_t>>(screen)});
        if (madePlates.size() > 2) madePlates.pop_back();
    }
    if (found) *found = std::move(screen);
    return plate;
}

namespace {

Image buildCleanPlate(const PlateSettings& s, FrameTime t, const Image& img, double pixelScale, std::vector<uint8_t>* found, bool* whole) {
    const int w = img.width, h = img.height;
    const double erode = s.erode * pixelScale;
    // This frame, and the others either side of it the clip has (in the colours the effect runs in).
    std::vector<std::shared_ptr<const Image>> others;
    if (s.frames > 1)
        if (const ofx::FrameFetch& fetch = ofx::currentFetch()) {
            const CleanPlateContext& context = currentCleanPlate();
            const bool keep = context.clip != 0;  // (frames of no known clip are not kept)
            auto same = [&](const KeptFrame& k, FrameTime at, bool self) {
                return k.clip == context.clip && k.media == context.media && k.t == at && k.w == w && k.h == h && k.space == context.space &&
                       k.self == self;
            };
            if (keep) {
                // This frame as kept before: if it has changed, so may the others.
                const uint64_t sample = pixelSample(img);
                std::lock_guard lock(keptMutex);
                bool changed = false;
                for (const KeptFrame& k : keptFrames) changed = changed || (same(k, t, true) && k.sample != sample);
                if (changed)
                    keptFrames.erase(std::remove_if(keptFrames.begin(), keptFrames.end(),
                                                    [&](const KeptFrame& k) { return k.clip == context.clip; }),
                                     keptFrames.end());
            }
            auto remember = [&](FrameTime at, std::shared_ptr<const Image> image, bool self) {
                if (!keep) return;
                const uint64_t sample = pixelSample(*image);
                std::lock_guard lock(keptMutex);
                for (auto it = keptFrames.begin(); it != keptFrames.end(); ++it)
                    if (same(*it, at, self)) {
                        keptFrames.erase(it);
                        break;
                    }
                keptFrames.push_front({context.clip, context.media, at, w, h, context.space, sample, self, std::move(image)});
                while (keptFrames.size() > kKeptCount) keptFrames.pop_back();
                size_t bytes = 0;
                for (auto it = keptFrames.begin(); it != keptFrames.end(); ++it) {
                    bytes += (*it).image->px.size() * sizeof(float);
                    if (bytes > kKeptBytes && it != keptFrames.begin()) {
                        keptFrames.erase(it, keptFrames.end());
                        break;
                    }
                }
            };
            auto kept = [&](FrameTime at, bool self) -> std::shared_ptr<const Image> {
                if (!keep) return nullptr;
                std::lock_guard lock(keptMutex);
                for (auto it = keptFrames.begin(); it != keptFrames.end(); ++it)
                    if (same(*it, at, self)) {
                        KeptFrame k = std::move(*it);
                        keptFrames.erase(it);
                        keptFrames.push_front(k);
                        return k.image;
                    }
                return nullptr;
            };
            // The others are taken on a grid of the spacing, around the point of it nearest this frame, so the frames
            // around one share them, and playing decodes about one new frame each spacing, not one for every other frame.
            const int half = (s.frames - 1) / 2, extra = s.frames - 1 - 2 * half;
            const FrameTime spacing = s.spacing, nearest = t + spacing / 2;
            const FrameTime centre = nearest - ((nearest % spacing) + spacing) % spacing;
            for (int k = -half; k <= half + extra; ++k) {
                if (k == 0) continue;
                const FrameTime at = centre + FrameTime(k) * spacing;
                if (std::shared_ptr<const Image> o = kept(at, false)) {
                    others.push_back(std::move(o));
                    continue;
                }
                Image o;
                if (!fetch(double(at), o) || o.empty()) continue;
                intoEffectColours(o, context.space);
                auto made = std::make_shared<const Image>(resized(o, w, h));
                remember(at, made, false);
                others.push_back(std::move(made));
            }
            // (and this frame's sample, kept to see whether it changes: a small picture, not the frame)
            if (keep && !kept(t, true)) {
                const uint64_t sample = pixelSample(img);
                std::lock_guard lock(keptMutex);
                keptFrames.push_back({context.clip, context.media, t, w, h, context.space, sample, true, std::make_shared<const Image>()});
                while (keptFrames.size() > kKeptCount) keptFrames.pop_back();
            }
        }
    *whole = int(others.size()) == s.frames - 1;
    std::vector<std::vector<uint8_t>> masks;
    std::vector<const Image*> frames{&img};
    for (const auto& o : others) frames.push_back(o.get());
    for (const Image* f : frames) {
        masks.push_back(screenPixels(*f, s));
        shrinkMask(masks.back(), w, h, erode);
    }
    if (found) *found = masks.front();
    Image plate(w, h, Image::Uninitialized{});
    std::vector<uint8_t> known(size_t(w) * size_t(h), 0);
    parallelRows(h, [&](int y0, int y1) {
        std::vector<float> samples;
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < w; ++x) {
                const size_t i = size_t(y) * size_t(w) + size_t(x);
                float* q = plate.at(x, y);
                store4(q, all4(0));
                if (frames.size() == 1) {
                    if (!masks[0][i]) continue;
                    const float* p = img.at(x, y);
                    store4(q, load4(p) / p[3]);
                    known[i] = 1;
                    continue;
                }
                for (int ch = 0; ch < 3; ++ch) {
                    samples.clear();
                    for (size_t f = 0; f < frames.size(); ++f)
                        if (masks[f][i]) {
                            const float* p = frames[f]->at(x, y);
                            samples.push_back(p[ch] / p[3]);
                        }
                    if (samples.empty()) break;
                    // (the median; of an even count, the mean of the middle two)
                    const size_t m = samples.size() / 2;
                    std::nth_element(samples.begin(), samples.begin() + std::ptrdiff_t(m), samples.end());
                    float value = samples[m];
                    if (samples.size() % 2 == 0) value = 0.5f * (value + *std::max_element(samples.begin(), samples.begin() + std::ptrdiff_t(m)));
                    q[ch] = value;
                    known[i] = 1;
                }
            }
    });
    if (!fillHoles(plate, known, 40)) return {};
    parallelRows(h, [&](int y0, int y1) {
        for (float *p = plate.row(y0), *end = plate.row(y1); p < end; p += 4) p[3] = 1;
    });
    if (s.blur * pixelScale > 0) gaussianBlur(plate, s.blur * pixelScale);
    return plate;
}

}  // namespace

void cleanPlate(const Effect& e, FrameTime t, Image& img, double pixelScale) {
    std::vector<uint8_t> found;
    Image plate = makeCleanPlate(plateSettings(e, t), t, img, pixelScale, &found);
    if (std::lround(e.p("view", t, 0)) == 1) {  // the screen found, white
        for (size_t i = 0; i < size_t(img.width) * size_t(img.height); ++i) {
            const float v = i < found.size() && found[i] ? 1.0f : 0.0f;
            img.px[i * 4] = img.px[i * 4 + 1] = img.px[i * 4 + 2] = v;
            img.px[i * 4 + 3] = 1;
        }
        return;
    }
    if (!plate.empty()) img = std::move(plate);  // (no screen: the picture as it was)
}

Image keyerPlate(const Effect& e, FrameTime t, const Image& img, double pixelScale) {
    const int mode = int(std::lround(e.p("clean_plate", t, 0)));
    if (mode == 1) return makeCleanPlate(plateSettings(e, t), t, img, pixelScale);
    if (mode != 2) return {};
    const CleanPlateContext& ctx = currentCleanPlate();
    if (!ctx.plate || ctx.plate->empty()) return {};
    Image plate = resized(*ctx.plate, img.width, img.height);
    intoEffectColours(plate, ctx.space);
    const double blur = std::max(0.0, e.p("plate_blur", t, 0)) * pixelScale;
    if (blur > 0) gaussianBlur(plate, blur);
    return plate;
}

void edgeExtend(const Effect& e, FrameTime t, Image& img) {
    const float amount = float(std::clamp(e.p("amount", t, 100), 0.0, 100.0) / 100);
    const float solid = float(std::clamp(e.p("solid", t, 95), 1.0, 100.0) / 100);
    const int w = img.width, h = img.height;
    if (amount <= 0 || img.empty()) return;
    // The solid foreground's colours, pushed out over everything else.
    Image v(w, h, Image::Uninitialized{});
    std::vector<uint8_t> known(size_t(w) * size_t(h), 0);
    std::atomic<bool> edges{false};
    parallelRows(h, [&](int y0, int y1) {
        bool soft = false;
        for (size_t i = size_t(y0) * size_t(w); i < size_t(y1) * size_t(w); ++i) {
            const float a = img.px[i * 4 + 3];
            store4(&v.px[i * 4], a >= solid ? load4(&img.px[i * 4]) / a : all4(0));
            known[i] = a >= solid;
            soft = soft || (a > 0 && !known[i]);
        }
        if (soft) edges = true;
    });
    if (!edges || !fillHoles(v, known, 2)) return;
    parallelRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < w; ++x) {
                const size_t i = size_t(y) * size_t(w) + size_t(x);
                float* p = &img.px[i * 4];
                if (known[i] || p[3] <= 0) continue;
                for (int ch = 0; ch < 3; ++ch) p[ch] += (v.px[i * 4 + size_t(ch)] * p[3] - p[ch]) * amount;
            }
    });
}

}  // namespace montage
