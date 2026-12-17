#include "RateConversion.h"

#include <algorithm>
#include <cmath>
#include <numeric>

#include "Exporter.h"

namespace montage {

namespace {

bool near(Rational r, double v) { return r.valid() && std::fabs(r.toDouble() - v) < 1e-3; }

// Where each picture of a pulldown cycle starts, in fields from the cycle's start, and the picture each field is of.
struct Cycle {
    std::vector<int> starts, picture;
    int pictures = 4, frames = 5;  // pictures in the cycle, and frames (its fields over two)
};
const Cycle& cycleOf(PulldownCadence c) {
    static const auto make = [](PulldownCadence c) {
        Cycle out;
        int at = 0;
        for (int n : pulldownFieldCounts(c)) {
            out.starts.push_back(at);
            for (int k = 0; k < n; ++k) out.picture.push_back(int(out.starts.size()) - 1);
            at += n;
        }
        out.pictures = int(out.starts.size());
        out.frames = at / 2;
        return out;
    };
    static const Cycle twoThree = make(PulldownCadence::TwoThree), twoThreeThreeTwo = make(PulldownCadence::TwoThreeThreeTwo),
                       twoTwoTwoFour = make(PulldownCadence::TwoTwoTwoFour), euro = make(PulldownCadence::Euro);
    switch (c) {
        case PulldownCadence::TwoThree: return twoThree;
        case PulldownCadence::TwoThreeThreeTwo: return twoThreeThreeTwo;
        case PulldownCadence::TwoTwoTwoFour: return twoTwoTwoFour;
        case PulldownCadence::Euro: return euro;
    }
    return twoThree;
}

// Floor division (programme frames before the range's start are negative).
int64_t floorDiv(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

// a * b / c for programme and delivered frame counts (rounded to the nearest).
int64_t scaled(int64_t v, int64_t mul, int64_t div) {
    if (div <= 0) return v;
    const long double x = (long double)v * (long double)mul / (long double)div;
    return int64_t(std::llround(double(x)));
}

}  // namespace

double RateConversion::speed() const { return mode == Mode::Speed && from.valid() && to.valid() ? to.toDouble() / from.toDouble() : 1.0; }

void RateConversion::speedRatio(int64_t& num, int64_t& den) const {
    if (mode != Mode::Speed || !from.valid() || !to.valid()) {
        num = den = 1;
        return;
    }
    num = int64_t(to.num) * from.den;
    den = int64_t(to.den) * from.num;
    const int64_t g = std::gcd(num, den);
    if (g > 1) num /= g, den /= g;
}

bool planRateConversion(const Sequence& seq, const ExportSettings& s, RateConversion& out, std::string* error) {
    out = RateConversion{};
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    if (s.rateChange.empty()) return true;
    out.from = seq.fps;
    out.to = s.rate;
    out.keepPitch = s.rateKeepPitch;
    if (s.videoCodec == "gif") return fail("An animated GIF has a frame rate of its own: leave the frame rate as it is");
    if (s.rateChange == "pulldown") {
        out.mode = RateConversion::Mode::Pulldown;
        const bool film = near(seq.fps, 24000.0 / 1001.0) || near(seq.fps, 24.0);
        if (!film) return fail("Pulldown is added to 23.976 or 24 frame sequences");
        if (!parsePulldownCadence(s.cadence, out.cadence)) return fail("The pulldown cadence is 2:3, 2:3:3:2, 2:2:2:4 or euro");
        const double f = seq.fps.toDouble();
        if (out.cadence == PulldownCadence::Euro) {
            // Euro pulldown: 24 as 25 interlaced or 50 progressive, the programme's length kept.
            if (!near(seq.fps, 24.0)) return fail("Euro pulldown is added to 24 frame sequences");
            if (!out.to.valid()) out.to = Rational{25, 1};
            if (near(out.to, 25.0)) out.fields = true;
            else if (!near(out.to, 50.0)) return fail("With Euro pulldown a 24 sequence goes out at 25 (interlaced) or 50");
            return true;
        }
        if (!out.to.valid()) out.to = near(seq.fps, 24.0) ? Rational{30, 1} : Rational{30000, 1001};
        if (std::fabs(out.to.toDouble() - f * 1.25) < 1e-3) out.fields = true;
        else if (std::fabs(out.to.toDouble() - f * 2.5) >= 1e-3)
            return fail("With pulldown a " + std::string(near(seq.fps, 24.0) ? "24" : "23.976") + " sequence goes out at " +
                        (near(seq.fps, 24.0) ? "30 (interlaced) or 60" : "29.97 (interlaced) or 59.94"));
        return true;
    }
    if (s.rateChange != "speed" && s.rateChange != "convert")
        return fail("Unknown frame rate change \"" + s.rateChange + "\" (pulldown, speed or convert)");
    out.mode = s.rateChange == "speed" ? RateConversion::Mode::Speed : RateConversion::Mode::Convert;
    if (!out.to.valid() || out.to.toDouble() < 1 || out.to.toDouble() > 240) return fail("Give the frame rate to deliver at (1 to 240)");
    if (out.to == seq.fps || std::fabs(out.to.toDouble() - seq.fpsValue()) < 1e-6) return fail("The sequence is already at that frame rate");
    if (out.mode == RateConversion::Mode::Speed) {
        const double k = out.to.toDouble() / seq.fpsValue();
        if (k < 0.5 || k > 2) return fail("A speed change goes from half to twice the speed");
    }
    return true;
}

int64_t deliveredFrames(const RateConversion& c, int64_t frames) {
    if (frames <= 0) return 0;
    switch (c.mode) {
        case RateConversion::Mode::None:
        case RateConversion::Mode::Speed: return frames;
        case RateConversion::Mode::Pulldown: {
            const Cycle& k = cycleOf(c.cadence);
            return c.fields ? scaled(frames, k.frames, k.pictures) : scaled(frames, 2 * k.frames, k.pictures);
        }
        case RateConversion::Mode::Convert:
            return std::max<int64_t>(1, scaled(frames, int64_t(c.to.num) * c.from.den, int64_t(c.to.den) * c.from.num));
    }
    return frames;
}

int64_t deliveredFrameOf(const RateConversion& c, int64_t f) {
    switch (c.mode) {
        case RateConversion::Mode::None:
        case RateConversion::Mode::Speed: return f;
        case RateConversion::Mode::Pulldown: {
            // The first delivered frame showing it (in fields A A, B B, B C, C D: each the frame where its first field is;
            // repeated frames: the field's own).
            const Cycle& k = cycleOf(c.cadence);
            const int64_t g = floorDiv(f, k.pictures), r = f - g * k.pictures;
            const int64_t field = k.starts[size_t(r)];
            return c.fields ? g * k.frames + field / 2 : g * 2 * k.frames + field;
        }
        case RateConversion::Mode::Convert: return scaled(f, int64_t(c.to.num) * c.from.den, int64_t(c.to.den) * c.from.num);
    }
    return f;
}

DeliveredPicture deliveredPicture(const RateConversion& c, int64_t o, int64_t frames) {
    DeliveredPicture d;
    const int64_t last = std::max<int64_t>(0, frames - 1);
    auto clampTo = [&](int64_t v) { return std::clamp<int64_t>(v, 0, last); };
    switch (c.mode) {
        case RateConversion::Mode::None:
        case RateConversion::Mode::Speed: d.a = d.b = clampTo(o); break;
        case RateConversion::Mode::Pulldown: {
            const Cycle& k = cycleOf(c.cadence);
            if (c.fields) {
                // Its first field's picture and its second's (2:3: A A, B B, B C, C D, D D).
                const int64_t base = (o / k.frames) * k.pictures;
                const int j = int(o % k.frames);
                d.a = clampTo(base + k.picture[size_t(2 * j)]);
                d.b = clampTo(base + k.picture[size_t(2 * j + 1)]);
                d.woven = d.a != d.b;
            } else {
                // Each frame repeated as often as its fields: 2, 3, 2, 3 times (2:3), 2, 3, 3, 2, or 2, 2, 2, 4.
                const int64_t base = (o / (2 * k.frames)) * k.pictures;
                d.a = d.b = clampTo(base + k.picture[size_t(o % (2 * k.frames))]);
            }
            break;
        }
        case RateConversion::Mode::Convert: {
            // Programme position of the delivered frame: o * from / to, exactly where it lands on a frame.
            const int64_t num = o * int64_t(c.from.num) * c.to.den, den = int64_t(c.from.den) * c.to.num;
            const int64_t whole = den > 0 ? num / den : o;
            d.a = clampTo(whole);
            d.t = den > 0 ? double(num - whole * den) / double(den) : 0.0;
            d.b = clampTo(whole + 1);
            if (d.b == d.a || d.t < 1e-9) d.t = 0, d.b = d.a;
            break;
        }
    }
    return d;
}

Sequence deliveredSequence(const Sequence& seq, const RateConversion& c, FrameTime in, FrameTime out) {
    Sequence d = seq;
    if (!c.active()) return d;
    d.fps = c.to;
    // (the range's end is the delivered end, which rounds the last frames up)
    auto at = [&](FrameTime f) { return f >= out ? deliveredFrames(c, out - in) : deliveredFrameOf(c, f - in); };
    for (TrackRef r : allTracks(d))
        for (Clip& clip : trackAt(d, r)->clips) {
            const FrameTime start = deliveredFrameOf(c, clip.start - in), end = at(clip.start + clip.duration);
            clip.start = start;
            clip.duration = std::max<FrameTime>(1, end - start);
        }
    for (CaptionTrack& t : d.captionTracks) {
        std::vector<Caption> kept;
        for (Caption cap : t.captions) {
            if (cap.end <= in || cap.start >= out) continue;
            cap.start = at(std::max(cap.start, in));
            cap.end = std::max(cap.start + 1, at(std::min(cap.end, out)));
            kept.push_back(std::move(cap));
        }
        t.captions = std::move(kept);
    }
    std::vector<Marker> markers;
    for (Marker m : d.markers) {
        if (m.t < in || m.t >= out) continue;
        const FrameTime e = m.duration > 0 ? at(std::min(m.t + m.duration, out)) : 0;
        m.t = at(m.t);
        if (m.duration > 0) m.duration = std::max<FrameTime>(1, e - m.t);
        markers.push_back(std::move(m));
    }
    d.markers = std::move(markers);
    d.inPoint = d.outPoint = -1;
    d.playhead = 0;
    return d;
}

bool editBetween(const Sequence& seq, FrameTime f) {
    for (const Track& t : seq.videoTracks) {
        if (t.muted) continue;
        for (const Clip& c : t.clips) {
            if (!c.enabled || (c.start != f && c.start + c.duration != f)) continue;
            bool covered = false;
            for (const Transition& tr : t.transitions) {
                const Clip* a = nullptr;
                for (const Clip& x : t.clips)
                    if (x.id == tr.clipA || (tr.clipA == 0 && x.id == tr.clipB)) a = &x;
                if (!a) continue;
                // (centred on the edit: the outgoing clip's end, or the incoming one's start for a fade in)
                const FrameTime edit = tr.clipA ? a->start + a->duration : a->start;
                covered |= edit == f && tr.duration > 0;
            }
            if (!covered) return true;
        }
    }
    return false;
}

ShotLook shotLook(const Image& img) {
    constexpr int kW = 64, kH = 36, kBins = 16;
    ShotLook s;
    s.hist.assign(kBins * 3, 0.0f);
    s.luma.assign(size_t(kW) * kH, 0.0f);
    if (img.empty()) return s;
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) {
            // (the middle of each cell)
            const int sx = std::min(img.width - 1, int((x + 0.5) * img.width / kW));
            const int sy = std::min(img.height - 1, int((y + 0.5) * img.height / kH));
            const float* p = img.at(sx, sy);
            const float r = std::clamp(p[0], 0.0f, 1.0f), g = std::clamp(p[1], 0.0f, 1.0f), b = std::clamp(p[2], 0.0f, 1.0f);
            const float l = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            const float cb = (b - l) / 1.8556f + 0.5f, cr = (r - l) / 1.5748f + 0.5f;
            s.luma[size_t(y) * kW + size_t(x)] = l;
            // (shared between the two nearest bins, so a flat picture changing a little is not taken for a new one)
            auto add = [&](int at, float v) {
                const float pos = std::clamp(v * kBins - 0.5f, 0.0f, float(kBins - 1));
                const int lo = std::min(int(pos), kBins - 2);
                s.hist[size_t(at + lo)] += 1 - (pos - float(lo));
                s.hist[size_t(at + lo + 1)] += pos - float(lo);
            };
            add(0, l);
            add(kBins, cb);
            add(2 * kBins, cr);
        }
    for (float& v : s.hist) v /= float(kW * kH);
    return s;
}

double shotDifference(const ShotLook& a, const ShotLook& b) {
    if (a.hist.size() != b.hist.size() || a.luma.size() != b.luma.size() || a.luma.empty()) return 0;
    double h = 0;
    for (size_t i = 0; i < a.hist.size(); ++i) h += std::fabs(a.hist[i] - b.hist[i]);
    h /= 6.0;  // three histograms, each L1 distance <= 2
    double p = 0;
    for (size_t i = 0; i < a.luma.size(); ++i) p += std::fabs(a.luma[i] - b.luma[i]);
    p /= double(a.luma.size());
    return std::clamp(0.6 * h + 0.4 * std::min(1.0, p * 3.0), 0.0, 1.0);
}

bool looksLikeCut(const ShotLook& a, const ShotLook& b, const ShotLook* before, const ShotLook* after) {
    const double d = shotDifference(a, b);
    double around = 0;
    if (before) around = std::max(around, shotDifference(*before, a));
    if (after) around = std::max(around, shotDifference(b, *after));
    return d > 0.2 && d > around * 3 + 0.05;
}

namespace {

void twice(Param& p) {
    for (Keyframe& k : p.keys) {
        const double t = 2 * k.time();
        k.t = FrameTime(std::floor(t));
        k.sub = t - double(k.t);
        k.inDt *= 2;
        k.outDt *= 2;
    }
    p.exprFrom *= 2;
}
void twice(Effect& e) {
    for (auto& [name, param] : e.params) twice(param);
}
void twice(std::vector<Effect>& effects) {
    for (Effect& e : effects) twice(e);
}
void twice(Marker& m) {
    m.t *= 2;
    m.duration *= 2;
    if (m.drawnAt >= 0) m.drawnAt *= 2;
}
void twice(Clip& c) {
    c.start *= 2;
    c.duration *= 2;
    c.sourceIn *= 2;
    for (Effect* e : {&c.generator, &c.motion, &c.audio, &c.timing}) twice(*e);
    twice(c.effects);
    for (auto& [id, trim] : c.trims) twice(trim);
    for (GradeVersion& g : c.gradeVersions) twice(g.effects);
    for (CompositeNode& n : c.composite.nodes) {
        n.offset *= 2;  // (a media input's frame, in sequence frames)
        twice(n.generator);
        twice(n.effects);
    }
    for (Marker& m : c.markers) twice(m);
    for (Take& t : c.takes) t.offset *= 2;
}

}  // namespace

Sequence fieldRateSequence(const Sequence& seq) {
    Sequence d = seq;
    d.fps = Rational{seq.fps.num * 2, seq.fps.den};
    for (std::vector<Track>* tracks : {&d.videoTracks, &d.audioTracks})
        for (Track& t : *tracks) {
            for (Clip& c : t.clips) twice(c);
            for (Transition& x : t.transitions) {
                x.duration *= 2;
                // (the same moment within the frame, counted in fields: frame 2f is mixed as the sequence's frame f
                // is, 2f + 1 halfway between f and f + 1)
                x.phase *= 2;
                twice(x.params);
            }
            twice(t.effects);
            for (Param* a : {&t.volumeAuto, &t.panAuto, &t.volumeTrim, &t.surroundXAuto, &t.surroundYAuto, &t.surroundZAuto, &t.muteAuto}) twice(*a);
            for (TakeLane& l : t.lanes) l.start *= 2;
        }
    for (Marker& m : d.markers) twice(m);
    for (CaptionTrack& t : d.captionTracks)
        for (Caption& c : t.captions) {
            c.start *= 2;
            c.end *= 2;
        }
    for (ColorGroup& g : d.colorGroups) {
        twice(g.pre);
        twice(g.post);
    }
    for (SharedNode& n : d.sharedNodes) twice(n.effects);
    twice(d.masterEffects);
    if (d.inPoint >= 0) d.inPoint *= 2;
    if (d.outPoint >= 0) d.outPoint = d.outPoint * 2 + 1;
    d.playhead *= 2;
    return d;
}

Project fieldRateProject(const Project& p) {
    Project d = p;
    for (Sequence& s : d.sequences) s = fieldRateSequence(s);
    return d;
}

}  // namespace montage
