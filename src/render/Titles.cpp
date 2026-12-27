#include "Titles.h"

#include <QByteArray>
#include <QFont>
#include <QFontMetricsF>
#include <QGlyphRun>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QRawFont>
#include <QTextBoundaryFinder>
#include <QTextLayout>
#include <QTransform>
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <list>
#include <memory>
#include <mutex>
#include <numeric>
#include <set>
#include <tuple>

#include "Processing.h"
#include "TemporalFx.h"
#include "core/WideRegisters.h"

namespace montage {

namespace {

// How far an animation has got (0 hidden, 1 settled), eased out.
double easeOut(double p) { return 1 - std::pow(1 - std::clamp(p, 0.0, 1.0), 3); }
double smoothstep(double v) { return v * v * (3 - 2 * v); }

// ---------------------------------------------------------------------------
// Styles

// A character's style once the title's settings and its runs are taken into account, in output pixels.
struct CharStyle {
    QString family;
    int pixelSize = 1;
    bool bold = true, italic = false;
    double tracking = 0, baseline = 0, outline = 0;
    std::map<std::string, double> axes;
    std::array<double, 3> fill{1, 1, 1}, outlineColor{0, 0, 0};
    bool operator==(const CharStyle&) const = default;
    // What changes the layout (fill and outline do not).
    bool sameShape(const CharStyle& o) const {
        return family == o.family && pixelSize == o.pixelSize && bold == o.bold && italic == o.italic && tracking == o.tracking &&
               axes == o.axes;
    }
};

std::array<double, 3> colourParam(const Effect& g, const std::string& base, double t, std::array<double, 3> def = {0, 0, 0}) {
    return {std::clamp(g.pAt(base + ".r", t, def[0]), 0.0, 1.0), std::clamp(g.pAt(base + ".g", t, def[1]), 0.0, 1.0),
            std::clamp(g.pAt(base + ".b", t, def[2]), 0.0, 1.0)};
}

// The title's own style for line `line` (lines after the first in theirs with "Style Lines After the First"): px
// output pixels per sequence pixel.
CharStyle baseStyle(const Effect& g, double t, double px, double defaultSize, int line) {
    CharStyle s;
    s.family = QString::fromStdString(g.s("font", "Sans Serif"));
    const bool sub = line > 0 && g.pAt("sub_style", t) > 0.5;
    const double size = g.pAt("size", t, defaultSize) * px;
    s.pixelSize = std::max(1, int(std::lround(sub ? size * g.pAt("sub_scale", t, 60) / 100.0 : size)));
    s.bold = g.pAt("bold", t, 1) > 0.5;
    s.italic = g.pAt("italic", t) > 0.5;
    s.tracking = g.pAt("tracking", t) * px;
    s.outline = g.pAt("outline", t) * px;
    s.fill = sub ? colourParam(g, "sub_color", t) : colourParam(g, "color", t);
    s.outlineColor = colourParam(g, "outline_color", t);
    for (const std::string& tag : titleAxes(g)) s.axes[tag] = g.pAt("axis." + tag, t);
    return s;
}

void applyRun(CharStyle& s, const TextRun& r, double px) {
    if (!r.font.empty()) s.family = QString::fromStdString(r.font);
    if (r.size > 0) s.pixelSize = std::max(1, int(std::lround(r.size * px)));
    if (r.bold >= 0) s.bold = r.bold > 0;
    if (r.italic >= 0) s.italic = r.italic > 0;
    if (r.color) s.fill = *r.color;
    if (r.outline >= 0) s.outline = r.outline * px;
    if (r.outlineColor) s.outlineColor = *r.outlineColor;
    if (r.tracking) s.tracking = *r.tracking * px;
    if (r.baseline != 0) s.baseline = r.baseline * px;
    for (const auto& [tag, v] : r.axes) s.axes[tag] = v;
}

bool setsNothing(const TextRun& r) {
    return r.font.empty() && r.size <= 0 && r.bold < 0 && r.italic < 0 && !r.color && r.outline < 0 && !r.outlineColor && !r.tracking &&
           r.baseline == 0 && r.axes.empty();
}

// Whether the character at `at` of `text` is of a script written upright in vertical text (Chinese, Japanese, Korean,
// Yi, and the full-width forms and the symbols and punctuation made for them), as vertical text with mixed
// orientation sets it; the rest are turned a quarter.
bool writtenUpright(const QString& text, int at) {
    if (at < 0 || at >= text.size()) return false;
    char32_t c = text[at].unicode();
    if (QChar::isHighSurrogate(c) && at + 1 < text.size() && text[at + 1].isLowSurrogate()) c = QChar::surrogateToUcs4(text[at], text[at + 1]);
    switch (QChar::script(c)) {
        case QChar::Script_Han:
        case QChar::Script_Hiragana:
        case QChar::Script_Katakana:
        case QChar::Script_Hangul:
        case QChar::Script_Bopomofo:
        case QChar::Script_Yi: return true;
        default: break;
    }
    return (c >= 0x3000 && c <= 0x303F) || (c >= 0xFF00 && c <= 0xFFEF);
}

QFont fontOf(const CharStyle& s) {
    QFont f(s.family);
    f.setPixelSize(s.pixelSize);
    f.setBold(s.bold);
    f.setItalic(s.italic);
    f.setLetterSpacing(QFont::AbsoluteSpacing, s.tracking);
    f.setHintingPreference(QFont::PreferNoHinting);
    for (const auto& [tag, v] : s.axes) {
        // The weight axis also picks the weight, so a family of static weights takes its nearest (and builds without
        // variable axes draw it as well as they can).
        if (tag == "wght") f.setWeight(QFont::Weight(std::clamp(int(std::lround(v)), 1, 1000)));
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
        if (const auto tg = QFont::Tag::fromString(QString::fromStdString(tag))) f.setVariableAxis(*tg, float(v));
#endif
    }
    return f;
}

// The style of every character of `text` (lines split at '\n'), runs laid over the title's.
std::vector<CharStyle> charStyles(const Effect& g, double t, double px, double defaultSize, const QString& text,
                                  const std::vector<TextRun>& runs) {
    std::vector<CharStyle> out(size_t(text.size()));
    std::vector<CharStyle> bases;
    int line = 0;
    for (int i = 0; i < text.size(); ++i) {
        if (size_t(line) >= bases.size()) bases.push_back(baseStyle(g, t, px, defaultSize, line));
        out[size_t(i)] = bases[size_t(line)];
        if (text[i] == '\n') ++line;
    }
    for (const TextRun& r : runs)
        for (int i = std::max(0, r.from); i < std::min<int>(int(text.size()), r.from + r.len); ++i) applyRun(out[size_t(i)], r, px);
    return out;
}

// ---------------------------------------------------------------------------
// Layout

struct Cluster {
    int from = 0, len = 0;  // in its line
    double x0 = 0, x1 = 0;  // left and right edges, line pixels
    bool space = false;
    QPainterPath path;      // pen at the line's start, baseline at 0
    std::vector<std::pair<quint32, QPointF>> glyphs;
    CharStyle style;
};

struct LineLayout {
    QString text;
    int start = 0;  // its first character in the title's text
    double width = 0, height = 0, ascent = 0;
    std::vector<Cluster> clusters;
};

LineLayout layoutLine(const QString& text, int start, const std::vector<CharStyle>& styles, const CharStyle& lineBase) {
    LineLayout out;
    out.text = text;
    out.start = start;
    QTextLayout layout(text, fontOf(text.isEmpty() ? lineBase : styles[size_t(start)]));
    QList<QTextLayout::FormatRange> formats;
    for (int i = 0; i < text.size();) {
        int e = i + 1;
        while (e < text.size() && styles[size_t(start + e)].sameShape(styles[size_t(start + i)])) ++e;
        QTextLayout::FormatRange r;
        r.start = i;
        r.length = e - i;
        r.format.setFont(fontOf(styles[size_t(start + i)]), QTextCharFormat::FontPropertiesAll);
        formats << r;
        i = e;
    }
    layout.setFormats(formats);
    QTextOption opt;
    opt.setWrapMode(QTextOption::NoWrap);
    opt.setAlignment(Qt::AlignLeft | Qt::AlignAbsolute);
    layout.setTextOption(opt);
    layout.setCacheEnabled(true);
    layout.beginLayout();
    QTextLine line = layout.createLine();
    if (line.isValid()) {
        line.setLeadingIncluded(false);
        line.setLineWidth(1e7);
    }
    layout.endLayout();
    if (!line.isValid()) return out;
    out.width = line.naturalTextWidth();
    out.ascent = line.ascent();
    out.height = line.ascent() + line.descent();
    const double baseline = line.y() + line.ascent();
    // A glyph shared by several clusters (a ligature, a conjunct) goes with the first of them only.
    std::set<std::tuple<quint32, double, double>> taken;
    QTextBoundaryFinder bf(QTextBoundaryFinder::Grapheme, text);
    for (int a = 0; a < text.size();) {
        bf.setPosition(a);
        int b = bf.toNextBoundary();
        if (b <= a) b = a + 1;
        Cluster c;
        c.from = a;
        c.len = b - a;
        const double xa = line.cursorToX(a), xb = line.cursorToX(b);
        c.x0 = std::min(xa, xb);
        c.x1 = std::max(xa, xb);
        c.space = text.mid(a, b - a).trimmed().isEmpty();
        c.style = styles[size_t(start + a)];
        c.path.setFillRule(Qt::WindingFill);
        for (const QGlyphRun& run : layout.glyphRuns(a, b - a)) {
            const QRawFont rf = run.rawFont();
            const QList<quint32> ids = run.glyphIndexes();
            const QList<QPointF> pos = run.positions();
            for (int k = 0; k < ids.size() && k < pos.size(); ++k) {
                if (!taken.emplace(ids[k], pos[k].x(), pos[k].y()).second) continue;
                c.glyphs.emplace_back(ids[k], pos[k]);
                QPainterPath gp = rf.pathForGlyph(ids[k]);
                gp.translate(pos[k].x(), pos[k].y() - baseline);
                c.path.addPath(gp);
            }
        }
        if (c.style.baseline != 0) c.path.translate(0, -c.style.baseline);
        out.clusters.push_back(std::move(c));
        a = b;
    }
    return out;
}

// A frame's layouts, kept while one frame of a title is drawn at several times through the shutter (letter motion
// blur): the text is laid out once for the frame, and again only if its lines or its letters' styles differ at one of
// those times. One for each thread, inside renderTitle only.
struct FrameLayouts {
    struct Kept {
        QStringList lines;
        std::vector<CharStyle> styles, bases;
        std::vector<LineLayout> out;
    };
    std::vector<Kept> kept;
};
thread_local FrameLayouts* tFrameLayouts = nullptr;
std::atomic<long> gTitleLayouts{0};
std::atomic<long> gTitlesPainted{0};
std::atomic<long> gSvgBent{0};

std::vector<LineLayout> layoutText(const QStringList& lines, const std::vector<CharStyle>& styles, const Effect& g, double t,
                                   double px, double defaultSize) {
    std::vector<CharStyle> bases;
    for (int i = 0; i < lines.size(); ++i) bases.push_back(baseStyle(g, t, px, defaultSize, i));
    if (tFrameLayouts)
        for (const FrameLayouts::Kept& k : tFrameLayouts->kept)
            if (k.lines == lines && k.styles == styles && k.bases == bases) return k.out;
    std::vector<LineLayout> out;
    int start = 0;
    for (int i = 0; i < lines.size(); ++i) {
        out.push_back(layoutLine(lines[i], start, styles, bases[size_t(i)]));
        start += int(lines[i].size()) + 1;
    }
    ++gTitleLayouts;
    if (tFrameLayouts && tFrameLayouts->kept.size() < 8) tFrameLayouts->kept.push_back({lines, styles, bases, out});
    return out;
}

// ---------------------------------------------------------------------------
// Text animations

struct Animator {
    int k = 0, by = 0, shape = 0, sweep = 0;
    double start = 0, end = 100, offset = 0, ease = 0, amount = 100, sweepDur = 1, random = 0;
    int seed = 0;
    bool shuffle = false;
    mutable std::vector<int> order;  // the shuffled positions, for `orderOf` units (each frame's own copy)
    mutable int orderOf = -1;
    double x = 0, y = 0, scale = 100, rotation = 0, opacity = 100, blur = 0, tracking = 0, fillMix = 0, outlineMix = 0;
    std::array<double, 3> fill{1, 1, 1}, outlineColor{0, 0, 0};
};

Animator readAnimator(const Effect& g, int k, double t) {
    Animator a;
    a.k = k;
    const std::string pre = "ta" + std::to_string(k) + ".";
    auto p = [&](const char* n, double def) { return g.pAt(pre + n, t, def); };
    a.by = int(std::lround(p("by", 0)));
    a.shape = int(std::lround(p("shape", 0)));
    a.start = p("start", 0);
    a.end = p("end", 100);
    a.offset = p("offset", 0);
    a.ease = std::clamp(p("ease", 0) / 100.0, 0.0, 1.0);
    a.amount = p("amount", 100);
    a.sweep = int(std::lround(p("sweep", 0)));
    a.sweepDur = std::max(0.01, p("sweep_dur", 1.0));
    a.random = std::clamp(p("random", 0) / 100.0, 0.0, 1.0);
    a.seed = int(std::lround(p("seed", 0)));
    a.shuffle = p("shuffle", 0) > 0.5;
    a.x = p("x", 0);
    a.y = p("y", 0);
    a.scale = p("scale", 100);
    a.rotation = p("rotation", 0);
    a.opacity = p("opacity", 100);
    a.blur = std::max(0.0, p("blur", 0));
    a.tracking = p("tracking", 0);
    a.fillMix = std::clamp(p("fill_mix", 0) / 100.0, 0.0, 1.0);
    a.outlineMix = std::clamp(p("outline_mix", 0) / 100.0, 0.0, 1.0);
    a.fill = colourParam(g, pre + "fill", t, {1, 1, 1});
    a.outlineColor = colourParam(g, pre + "outline_color", t);
    return a;
}

uint64_t splitmix(uint64_t& s) {
    uint64_t z = (s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
double random01(int seed, int k, int i) {
    uint64_t s = uint64_t(uint32_t(seed)) * 0x100000001B3ull ^ uint64_t(uint32_t(k)) << 40 ^ uint64_t(uint32_t(i)) * 0x9E3779B1ull;
    splitmix(s);
    return double(splitmix(s) >> 11) * (1.0 / 9007199254740992.0);
}

// Where unit i of n sits in the selector's order (a seeded shuffle with Random Order).
int unitPosition(const Animator& a, int i, int n) {
    if (!a.shuffle || n < 2) return i;
    if (a.orderOf != n) {
        a.order.assign(static_cast<size_t>(n), 0);
        std::iota(a.order.begin(), a.order.end(), 0);
        uint64_t s = uint64_t(uint32_t(a.seed)) * 0x2545F4914F6CDD1Dull + uint64_t(a.k);
        for (int j = n - 1; j > 0; --j) std::swap(a.order[size_t(j)], a.order[size_t(splitmix(s) % uint64_t(j + 1))]);
        a.orderOf = n;
    }
    return a.order[size_t(i)];
}

double selection(const Animator& a, double sec, double remaining, int i, int n) {
    if (n <= 0 || i < 0) return 0;
    const int pos = unitPosition(a, i, n);
    double s = std::min(a.start, a.end) / 100.0, e = std::max(a.start, a.end) / 100.0;
    double off = a.offset / 100.0, gain = 1;
    // Sweeps: across the text from wholly before it to wholly after it (In; Out is In played backwards at the end), or
    // the whole selection let go of (In) or taken up (Out) together.
    if (a.sweep == 1 || a.sweep == 2) {
        const double p = std::clamp((a.sweep == 1 ? sec : remaining) / a.sweepDur, 0.0, 1.0);
        off += -e + (1 - s + e) * p;
    } else if (a.sweep == 3 || a.sweep == 4) {
        gain = 1 - smoothstep(std::clamp((a.sweep == 3 ? sec : remaining) / a.sweepDur, 0.0, 1.0));
    }
    s += off, e += off;
    double v = 0;
    if (a.shape == 0) {
        const double lo = double(pos) / n, hi = double(pos + 1) / n;
        v = std::clamp((std::min(hi, e) - std::max(lo, s)) * n, 0.0, 1.0);
    } else {
        const double x = (pos + 0.5) / n;
        const double u = e > s ? (x - s) / (e - s) : (x < s ? -1.0 : 2.0);
        const bool in = u >= 0 && u <= 1;
        switch (a.shape) {
            case 1: v = std::clamp(u, 0.0, 1.0); break;      // ramp up
            case 2: v = 1 - std::clamp(u, 0.0, 1.0); break;  // ramp down
            case 3: v = in ? 1 - std::abs(2 * u - 1) : 0; break;  // triangle
            case 4: v = in ? std::sqrt(std::max(0.0, 1 - (2 * u - 1) * (2 * u - 1))) : 0; break;  // round
            case 5: v = in ? 0.5 - 0.5 * std::cos(2 * M_PI * u) : 0; break;  // smooth
            default: break;
        }
    }
    v += a.ease * (smoothstep(v) - v);
    if (a.random > 0) v *= 1 - a.random + a.random * random01(a.seed, a.k, i);
    return v * gain * a.amount / 100.0;
}

// ---------------------------------------------------------------------------
// Paths

}  // namespace

TitlePathCurve svgPathCurve(const std::string& d) {
    TitlePathCurve out;
    using Seg = TitlePathCurve::Segment;
    size_t i = 0;
    auto skip = [&] {
        while (i < d.size() && (std::isspace(static_cast<unsigned char>(d[i])) || d[i] == ',')) ++i;
    };
    auto number = [&](double& v) {
        skip();
        if (i >= d.size()) return false;
        // (an SVG number, its decimal point a point in every locale)
        size_t j = i;
        auto digits = [&] {
            const size_t from = j;
            while (j < d.size() && std::isdigit(static_cast<unsigned char>(d[j]))) ++j;
            return j > from;
        };
        if (j < d.size() && (d[j] == '+' || d[j] == '-')) ++j;
        bool any = digits();
        if (j < d.size() && d[j] == '.') ++j, any = digits() || any;
        if (!any) return false;
        if (j < d.size() && (d[j] == 'e' || d[j] == 'E')) {
            size_t e = j + 1;
            if (e < d.size() && (d[e] == '+' || d[e] == '-')) ++e;
            if (e < d.size() && std::isdigit(static_cast<unsigned char>(d[e]))) {
                j = e;
                digits();
            }
        }
        bool ok = false;
        v = QByteArray(d.data() + i, qsizetype(j - i)).toDouble(&ok);
        if (!ok || !std::isfinite(v)) return false;
        i = j;
        return true;
    };
    // (an arc's flags may be written without spaces: "a 10 10 0 01 20 0")
    auto flag = [&](double& v) {
        skip();
        if (i >= d.size() || (d[i] != '0' && d[i] != '1')) return false;
        v = d[i++] == '1' ? 1 : 0;
        return true;
    };
    auto line = [&](QPointF a, QPointF b) {
        if (a == b) return;
        Seg g;
        g.p[0] = a, g.p[1] = b;
        out.segments.push_back(g);
    };
    auto cubic = [&](QPointF a, QPointF b, QPointF c, QPointF e) {
        Seg g;
        g.kind = 1;
        g.p[0] = a, g.p[1] = b, g.p[2] = c, g.p[3] = e;
        out.segments.push_back(g);
    };
    // An elliptic arc from a to b (SVG's endpoint form, as its implementation notes turn it into a centre and angles).
    auto arc = [&](QPointF a, double rx, double ry, double phiDeg, bool large, bool sweep, QPointF b) {
        rx = std::abs(rx), ry = std::abs(ry);
        if (a == b) return;
        if (rx < 1e-12 || ry < 1e-12) return line(a, b);
        const double phi = phiDeg * M_PI / 180, c = std::cos(phi), s = std::sin(phi);
        const double hx = (a.x() - b.x()) / 2, hy = (a.y() - b.y()) / 2;
        const double x1 = c * hx + s * hy, y1 = -s * hx + c * hy;
        const double lambda = x1 * x1 / (rx * rx) + y1 * y1 / (ry * ry);
        if (lambda > 1) rx *= std::sqrt(lambda), ry *= std::sqrt(lambda);
        const double num = rx * rx * ry * ry - rx * rx * y1 * y1 - ry * ry * x1 * x1, den = rx * rx * y1 * y1 + ry * ry * x1 * x1;
        double k = den > 0 ? std::sqrt(std::max(0.0, num / den)) : 0;
        if (large == sweep) k = -k;
        const double cx1 = k * rx * y1 / ry, cy1 = -k * ry * x1 / rx;
        const QPointF centre(c * cx1 - s * cy1 + (a.x() + b.x()) / 2, s * cx1 + c * cy1 + (a.y() + b.y()) / 2);
        const double t1 = std::atan2((y1 - cy1) / ry, (x1 - cx1) / rx);
        double dt = std::atan2((-y1 - cy1) / ry, (-x1 - cx1) / rx) - t1;
        if (sweep && dt < 0) dt += 2 * M_PI;
        if (!sweep && dt > 0) dt -= 2 * M_PI;
        Seg g;
        g.kind = 3;
        g.p[0] = centre;
        g.p[1] = QPointF(rx * c, rx * s);
        g.p[2] = QPointF(-ry * s, ry * c);
        g.from = t1, g.to = t1 + dt;
        out.segments.push_back(g);
    };
    char cmd = 0;
    QPointF cur, start, ctrl;
    char lastCmd = 0;
    bool begun = false;
    while (true) {
        skip();
        if (i >= d.size() || out.segments.size() >= size_t(kTitlePathMostSegments)) break;
        if (std::isalpha(static_cast<unsigned char>(d[i]))) cmd = d[i++];
        else if (!cmd) break;
        const bool rel = std::islower(static_cast<unsigned char>(cmd));
        const QPointF o = rel ? cur : QPointF();
        double a[7];
        auto need = [&](int n) {
            for (int k = 0; k < n; ++k)
                if (!number(a[k])) return false;
            return true;
        };
        const char up = char(std::toupper(static_cast<unsigned char>(cmd)));
        if (up == 'M' && begun) break;  // (the first subpath only)
        switch (up) {
            case 'M':
                if (!need(2)) return out;
                cur = start = o + QPointF(a[0], a[1]);
                begun = true;
                cmd = rel ? 'l' : 'L';  // further pairs are lines
                break;
            case 'L':
                if (!need(2)) return out;
                line(cur, o + QPointF(a[0], a[1]));
                cur = o + QPointF(a[0], a[1]);
                break;
            case 'H': {
                if (!need(1)) return out;
                const QPointF e((rel ? cur.x() : 0) + a[0], cur.y());
                line(cur, e);
                cur = e;
                break;
            }
            case 'V': {
                if (!need(1)) return out;
                const QPointF e(cur.x(), (rel ? cur.y() : 0) + a[0]);
                line(cur, e);
                cur = e;
                break;
            }
            case 'C':
                if (!need(6)) return out;
                ctrl = o + QPointF(a[2], a[3]);
                cubic(cur, o + QPointF(a[0], a[1]), ctrl, o + QPointF(a[4], a[5]));
                cur = o + QPointF(a[4], a[5]);
                break;
            case 'S': {
                if (!need(4)) return out;
                const QPointF c1 = (lastCmd == 'C' || lastCmd == 'S') ? 2 * cur - ctrl : cur;
                ctrl = o + QPointF(a[0], a[1]);
                cubic(cur, c1, ctrl, o + QPointF(a[2], a[3]));
                cur = o + QPointF(a[2], a[3]);
                break;
            }
            case 'Q':
            case 'T': {
                if (!need(up == 'Q' ? 4 : 2)) return out;
                const QPointF q = up == 'Q' ? o + QPointF(a[0], a[1]) : (lastCmd == 'Q' || lastCmd == 'T') ? 2 * cur - ctrl : cur;
                const QPointF e = up == 'Q' ? o + QPointF(a[2], a[3]) : o + QPointF(a[0], a[1]);
                ctrl = q;
                cubic(cur, cur + 2.0 / 3 * (q - cur), e + 2.0 / 3 * (q - e), e);  // (the quadratic raised to a cubic)
                cur = e;
                break;
            }
            case 'A':
                if (!number(a[0]) || !number(a[1]) || !number(a[2]) || !flag(a[3]) || !flag(a[4]) || !number(a[5]) || !number(a[6])) return out;
                arc(cur, a[0], a[1], a[2], a[3] > 0.5, a[4] > 0.5, o + QPointF(a[5], a[6]));
                cur = o + QPointF(a[5], a[6]);
                break;
            case 'Z':
                line(cur, start);
                cur = start;
                out.closed = !out.segments.empty();
                lastCmd = 'Z';
                cmd = 0;  // a number after Z starts nothing
                if (out.closed) return out;
                continue;
            default: return out;
        }
        lastCmd = up;
    }
    // (an outline that ends where it began is closed)
    if (!out.segments.empty() && QLineF(cur, start).length() < 1e-6) out.closed = true;
    return out;
}

TitlePathCurve mappedCurve(TitlePathCurve c, const QTransform& m) {
    const QTransform lin(m.m11(), m.m12(), m.m21(), m.m22(), 0, 0);
    for (TitlePathCurve::Segment& g : c.segments) {
        if (g.kind == 2) {
            // (as an arc of conjugate axes, which any affine map keeps one)
            const double cr = std::cos(g.rotation), sr = std::sin(g.rotation);
            const QPointF r = g.p[1];
            g.kind = 3;
            g.p[1] = QPointF(r.x() * cr, r.x() * sr);
            g.p[2] = QPointF(-r.y() * sr, r.y() * cr);
        }
        if (g.kind == 3) {
            g.p[0] = m.map(g.p[0]);
            g.p[1] = lin.map(g.p[1]);
            g.p[2] = lin.map(g.p[2]);
        } else {
            for (int k = 0; k < (g.kind == 0 ? 2 : 4); ++k) g.p[k] = m.map(g.p[k]);
        }
    }
    return c;
}

int titleTextUnitAt(const std::vector<TitleTextUnit>& units, int line, int from) {
    // (the last unit starting at or before the character, if it reaches it)
    const auto after = std::upper_bound(units.begin(), units.end(), std::make_pair(line, from), [](const std::pair<int, int>& k, const TitleTextUnit& u) {
        return k.first != u.line ? k.first < u.line : k.second < u.from;
    });
    if (after == units.begin()) return -1;
    const TitleTextUnit& u = *(after - 1);
    return u.line == line && from >= u.from && from < u.from + u.len ? int(after - 1 - units.begin()) : -1;
}

namespace {

// A point of a curve's segment at u in [0, 1], and its direction there (not normalised).
void segmentAt(const TitlePathCurve::Segment& g, double u, QPointF& p, QPointF& d) {
    switch (g.kind) {
        case 1: {
            const double v = 1 - u;
            p = v * v * v * g.p[0] + 3 * v * v * u * g.p[1] + 3 * v * u * u * g.p[2] + u * u * u * g.p[3];
            d = 3 * v * v * (g.p[1] - g.p[0]) + 6 * v * u * (g.p[2] - g.p[1]) + 3 * u * u * (g.p[3] - g.p[2]);
            // (a handle on its anchor: the direction towards the next control point that is not)
            if (QPointF::dotProduct(d, d) < 1e-18) d = (u < 0.5 ? (g.p[2] == g.p[0] ? g.p[3] : g.p[2]) - g.p[0] : g.p[3] - (g.p[1] == g.p[3] ? g.p[0] : g.p[1]));
            return;
        }
        case 3: {
            const double th = g.from + (g.to - g.from) * u, c = std::cos(th), s = std::sin(th);
            p = g.p[0] + c * g.p[1] + s * g.p[2];
            d = (g.to - g.from) * (-s * g.p[1] + c * g.p[2]);
            return;
        }
        case 2: {
            const double th = g.from + (g.to - g.from) * u, c = std::cos(g.rotation), s = std::sin(g.rotation);
            const double x = g.p[1].x() * std::cos(th), y = g.p[1].y() * std::sin(th);
            const double dx = -g.p[1].x() * std::sin(th) * (g.to - g.from), dy = g.p[1].y() * std::cos(th) * (g.to - g.from);
            p = g.p[0] + QPointF(x * c - y * s, x * s + y * c);
            d = QPointF(dx * c - dy * s, dx * s + dy * c);
            return;
        }
        default:
            p = g.p[0] + (g.p[1] - g.p[0]) * u;
            d = g.p[1] - g.p[0];
    }
}

// A baseline to set text on, by distance along it: a circle, a polyline (a wave, or SVG path data flattened), or a
// curve (a mask's or a shape's path), the curve's points and directions worked out where they fall on it.
struct PathSampler {
    bool circle = false, closed = false;
    QPointF centre;
    double radius = 0, dir = 1;
    std::vector<QPointF> pts;
    std::vector<double> cum;
    // A curve: its segments, and a table of (distance, segment + u) to find where a distance falls.
    TitlePathCurve curve;
    std::vector<double> curveCum, curveAt;
    double length() const {
        if (circle) return 2 * M_PI * radius;
        if (!curve.segments.empty()) return curveCum.empty() ? 0 : curveCum.back();
        return cum.empty() ? 0 : cum.back();
    }
    // Set off along the normal (the curve's offset, outwards): +1 or -1 as the curve runs clockwise on screen or not.
    double side = 1;
    // The curve's point and direction at u of segment k, set off by its offset.
    void curvePoint(size_t k, double u, QPointF& p, QPointF& d) const {
        segmentAt(curve.segments[k], u, p, d);
        if (curve.offset == 0) return;
        const double l = std::hypot(d.x(), d.y());
        if (l > 1e-12) p += curve.offset * side / l * QPointF(d.y(), -d.x());
    }
    void fromCurve(TitlePathCurve c) {
        curve = std::move(c);
        closed = curve.closed;
        side = 1;
        auto steps = [](const TitlePathCurve::Segment& g) {
            return g.kind == 0 ? 1 : g.kind == 1 ? 256 : std::max(256, int(std::ceil(std::abs(g.to - g.from) * 128)));
        };
        if (curve.offset != 0 && curve.closed) {
            // Which way round it runs (y down: a positive area clockwise on screen, its outside to the left).
            double area = 0;
            QPointF first, prev, d;
            bool any = false;
            for (const TitlePathCurve::Segment& g : curve.segments)
                for (int i = 0, n = steps(g); i <= n; ++i) {
                    QPointF q;
                    segmentAt(g, double(i) / n, q, d);
                    if (any) area += prev.x() * q.y() - q.x() * prev.y();
                    else first = q, any = true;
                    prev = q;
                }
            if (any) area += prev.x() * first.y() - first.x() * prev.y();
            side = area >= 0 ? 1 : -1;
        }
        curveCum.assign(1, 0.0);
        curveAt.assign(1, 0.0);
        for (size_t k = 0; k < curve.segments.size(); ++k) {
            const int n = steps(curve.segments[k]);
            QPointF prev, d;
            curvePoint(k, 0, prev, d);
            for (int i = 1; i <= n; ++i) {
                QPointF q;
                curvePoint(k, double(i) / n, q, d);
                curveCum.push_back(curveCum.back() + QLineF(prev, q).length());
                curveAt.push_back(double(k) + double(i) / n);
                prev = q;
            }
        }
    }
    // The point at distance s and the direction there (radians, y down).
    void at(double s, QPointF& p, double& angle) const {
        if (circle) {
            const double th = -M_PI / 2 + dir * s / radius;
            p = centre + radius * QPointF(std::cos(th), std::sin(th));
            angle = th + dir * M_PI / 2;
            return;
        }
        if (!curve.segments.empty()) {
            const double L = length();
            if (closed && L > 0) s = std::fmod(std::fmod(s, L) + L, L);
            // Past the ends of an open curve: carried on along the end's direction.
            const double within = std::clamp(s, 0.0, L);
            size_t j = size_t(std::upper_bound(curveCum.begin(), curveCum.end(), within) - curveCum.begin());
            j = std::clamp<size_t>(j, 1, curveCum.size() - 1);
            const double seg = std::max(1e-12, curveCum[j] - curveCum[j - 1]);
            double at = curveAt[j - 1] + (curveAt[j] - curveAt[j - 1]) * std::clamp((within - curveCum[j - 1]) / seg, 0.0, 1.0);
            const size_t k = std::min(curve.segments.size() - 1, size_t(std::floor(at)));
            const double u = std::clamp(at - double(k), 0.0, 1.0);
            QPointF d;
            curvePoint(k, u, p, d);
            angle = std::atan2(d.y(), d.x());
            if (s != within) p += QPointF(std::cos(angle), std::sin(angle)) * (s - within);
            return;
        }
        if (pts.size() < 2) {
            p = pts.empty() ? QPointF() : pts[0], angle = 0;
            return;
        }
        const double L = length();
        if (closed && L > 0) s = std::fmod(std::fmod(s, L) + L, L);
        size_t j;
        if (s <= 0) j = 1;
        else if (s >= L) j = pts.size() - 1;
        else j = size_t(std::upper_bound(cum.begin(), cum.end(), s) - cum.begin());
        j = std::clamp<size_t>(j, 1, pts.size() - 1);
        const QPointF a = pts[j - 1], b = pts[j];
        const double seg = std::max(1e-12, cum[j] - cum[j - 1]);
        const double u = (s - cum[j - 1]) / seg;  // past the ends: carried on along the end's direction
        p = a + (b - a) * u;
        angle = std::atan2(b.y() - a.y(), b.x() - a.x());
    }
    void fromPolygon(std::vector<QPointF> poly, bool isClosed) {
        closed = isClosed;
        pts.clear();
        for (const QPointF& q : poly)
            if (pts.empty() || QLineF(pts.back(), q).length() > 1e-9) pts.push_back(q);
        cum.assign(pts.size(), 0);
        for (size_t j = 1; j < pts.size(); ++j) cum[j] = cum[j - 1] + QLineF(pts[j - 1], pts[j]).length();
    }
};

// A curve run the other way.
TitlePathCurve reversedCurve(TitlePathCurve c) {
    std::reverse(c.segments.begin(), c.segments.end());
    for (TitlePathCurve::Segment& g : c.segments) {
        if (g.kind == 0) std::swap(g.p[0], g.p[1]);
        else if (g.kind == 1) std::swap(g.p[0], g.p[3]), std::swap(g.p[1], g.p[2]);
        else std::swap(g.from, g.to);
    }
    return c;
}

// The title's path at frame t around (cx, cy) in output pixels; false for none.
bool titlePath(const Effect& g, double t, double scale, double cx, double cy, int w, int h, const TitlePathFn& from, PathSampler& out) {
    const int shape = int(std::lround(g.pAt("path_shape", t)));
    const bool reverse = g.pAt("path_reverse", t) > 0.5;
    if (shape == 4 || shape == 5) {
        std::optional<TitlePathCurve> c = from ? from(t) : std::nullopt;
        if (!c || c->segments.empty()) return false;
        out.fromCurve(reverse ? reversedCurve(std::move(*c)) : std::move(*c));
        return out.length() > 1e-9;
    }
    if (shape == 1) {
        out.circle = true;
        out.closed = true;
        out.centre = QPointF(cx, cy);
        out.radius = std::max(1.0, g.pAt("path_radius", t, 300) * scale);
        out.dir = reverse ? -1 : 1;
        return true;
    }
    if (shape == 2) {
        const double amp = g.pAt("path_radius", t, 300) * scale * 0.25, lambda = std::max(4.0, g.pAt("path_wavelength", t, 600) * scale);
        const double half = 2.0 * std::max(w, h);
        std::vector<QPointF> poly;
        const int n = std::max(64, int(2 * half / 2));
        for (int i = 0; i <= n; ++i) {
            const double x = -half + 2 * half * i / n;
            poly.emplace_back(cx + x, cy + amp * std::sin(2 * M_PI * x / lambda));
        }
        if (reverse) std::reverse(poly.begin(), poly.end());
        out.fromPolygon(std::move(poly), false);
        return true;
    }
    if (shape == 3) {
        // Its lines, curves and arcs worked out exactly where the letters fall, as a mask's are.
        TitlePathCurve c = svgPathCurve(g.s("path_data"));
        if (c.segments.empty()) return false;
        QTransform tr;
        tr.translate(cx, cy);
        tr.scale(scale, scale);
        c = mappedCurve(std::move(c), tr);
        out.fromCurve(reverse ? reversedCurve(std::move(c)) : std::move(c));
        return out.length() > 1e-9;
    }
    return false;
}

// ---------------------------------------------------------------------------
// The title

// Legacy text animation's motion of one unit at progress pr (Rise, Fade, Pop, Drop, Wave; Scramble changes letters).
void unitMotion(int textAnim, double pr, double sec, int u, double uh, double& dyU, double& scU, double& opU) {
    const double e = easeOut(pr);
    dyU = 0, scU = 1, opU = 1;
    switch (textAnim) {
        case 1: dyU = (1 - e) * 0.6 * uh, opU = e; break;  // rise into place
        case 2: opU = e; break;                             // fade in
        case 3: {                                           // pop, overshooting a little
            const double c1 = 1.70158, c3 = c1 + 1;
            scU = pr <= 0 ? 0 : 1 + c3 * std::pow(pr - 1, 3) + c1 * std::pow(pr - 1, 2);
            opU = std::min(1.0, 2 * pr);
            break;
        }
        case 4: {  // drop in from above and bounce
            double b = pr;
            const double n1 = 7.5625, d1 = 2.75;
            if (b < 1 / d1) b = n1 * b * b;
            else if (b < 2 / d1) b -= 1.5 / d1, b = n1 * b * b + 0.75;
            else if (b < 2.5 / d1) b -= 2.25 / d1, b = n1 * b * b + 0.9375;
            else b -= 2.625 / d1, b = n1 * b * b + 0.984375;
            dyU = -(1 - b) * 1.2 * uh;
            opU = std::min(1.0, 3 * pr);
            break;
        }
        case 5: dyU = 0.12 * uh * std::sin(2 * M_PI * (sec * 0.8 - u * 0.09)); break;  // a wave running through
        default: break;
    }
}

// What a frame of a title draws.
struct Piece {
    QPainterPath path;
    double opacity = 1;
    bool sub = false;
    // A styled title's: its own colours, outline and blur (output pixels).
    bool styled = false;
    QColor fill, outlineColor;
    double outline = 0, blur = 0;
    static Piece plain(QPainterPath path, double opacity, bool sub) {
        Piece p;
        p.path = std::move(path);
        p.opacity = opacity;
        p.sub = sub;
        return p;
    }
};

struct TitleScene {
    bool hidden = false;
    std::vector<Piece> pieces;
    std::vector<TitleGlyph> glyphs;
    double cx = 0, cy = 0, dx = 0, dy = 0, sc = 1, op = 1, wipe = 1;
    QRectF block;
    double barW = 0, barGap = 0, left = 0, blockW = 0, boxOp = 0;
    int barKind = 0;
    bool anyLines = false;
};

bool titleIsStyledAt(const Effect& g, double t);

// A plain title animated by letter or word: the longest line whose units are each placed by measuring the line from
// its start (see buildTitle). Longer lines are rare, and placing their letters that way costs the letters squared;
// so too many lines a little shorter, so a title's lines are measured so, from its first, only while the squares of
// their lengths add up to no more than this length's square (the others placed as the longer ones are).
constexpr int kLineMeasuredFromItsStart = 1000;

TitleScene buildTitle(const Effect& g, double t, int w, int h, double scale, FrameTime duration, double fps, const TitlePathFn& pathFn,
                      const TitleLayerFn& layerFn) {
    TitleScene sc0;
    QFont f(QString::fromStdString(g.s("font", "Sans Serif")));
    f.setPixelSize(std::max(1, int(std::lround(g.pAt("size", t, 96) * scale))));
    f.setBold(g.pAt("bold", t, 1) > 0.5);
    f.setItalic(g.pAt("italic", t) > 0.5);
    f.setLetterSpacing(QFont::AbsoluteSpacing, g.pAt("tracking", t) * scale);
    f.setHintingPreference(QFont::PreferNoHinting);
    // Lines after the first can have their own size and colour.
    const bool sub = g.pAt("sub_style", t) > 0.5;
    QFont fs = f;
    if (sub) fs.setPixelSize(std::max(1, int(std::lround(g.pAt("size", t, 96) * scale * g.pAt("sub_scale", t, 60) / 100.0))));
    const QString fullText = QString::fromStdString(g.s("text", "Title"));
    const QStringList lines = fullText.split('\n');
    auto fontOfLine = [&](int i) -> const QFont& { return i > 0 && sub ? fs : f; };
    sc0.anyLines = !lines.isEmpty();
    const bool styled = titleIsStyledAt(g, t);
    // An SVG's text: laid out as the SVG says, in the layer's place (render/Compositor.cpp titleLayerSource), its
    // letters drawn at the layer's scale there.
    const std::optional<SvgTextLayout> svg = parseSvgTextLayout(g.s("svg_text"));
    QTransform layerTo;
    if (svg) {
        const std::optional<QTransform> at = layerFn ? layerFn(t) : std::nullopt;
        layerTo = at ? *at : QTransform::fromScale(scale, scale) * QTransform::fromTranslate(w / 2.0, h / 2.0);
        // (and moved as far as the title's Position has been from where it was laid out)
        layerTo = layerTo * QTransform::fromTranslate((g.pAt("pos_x", t) - svg->atX) * scale, (g.pAt("pos_y", t) - svg->atY) * scale);
    }
    const double layoutPx = svg ? std::max(1e-6, std::sqrt(std::abs(layerTo.determinant()))) : scale;

    // Animation: how far in (from the start) and out (towards the end) at this frame.
    fps = fps > 0 ? fps : 30;
    const double sec = double(t) / fps;
    const int inKind = int(std::lround(g.pAt("anim_in", t))), outKind = int(std::lround(g.pAt("anim_out", t)));
    const double inDur = std::max(0.01, g.pAt("anim_in_dur", t, 0.5)), outDur = std::max(0.01, g.pAt("anim_out_dur", t, 0.5));
    const double pin = inKind ? std::clamp(sec / inDur, 0.0, 1.0) : 1.0;
    const double pout = outKind && duration > 0 ? std::clamp((double(duration - 1 - t)) / fps / outDur, 0.0, 1.0) : 1.0;
    double dx = 0, dy = 0, sc = 1, op = 1, wipe = 1, typed = 1;
    auto animate = [&](int kind, double p, bool entering) {
        const double e = easeOut(p), sign = entering ? 1 : -1;
        switch (kind) {
            case 1: op *= e; break;                                                // fade
            case 2: dy += sign * (1 - e) * 0.12 * h; op *= std::min(1.0, 2 * p); break;   // slide up
            case 3: dy -= sign * (1 - e) * 0.12 * h; op *= std::min(1.0, 2 * p); break;   // slide down
            case 4: dx += sign * (1 - e) * 0.15 * w; op *= std::min(1.0, 2 * p); break;   // slide left
            case 5: dx -= sign * (1 - e) * 0.15 * w; op *= std::min(1.0, 2 * p); break;   // slide right
            case 6: {                                                                       // pop, overshooting a little
                const double c1 = 1.70158, c3 = c1 + 1, q = std::clamp(p, 0.0, 1.0);
                const double back = 1 + c3 * std::pow(q - 1, 3) + c1 * std::pow(q - 1, 2);
                sc *= entering ? 0.6 + 0.4 * back : 0.6 + 0.4 * q;
                op *= std::min(1.0, 2 * q);
                break;
            }
            case 7: typed = std::min(typed, p); break;  // typewriter
            case 8: wipe = std::min(wipe, e); break;    // wipe from the left
            default: break;
        }
    };
    animate(inKind, pin, true);
    animate(outKind, pout, false);
    if (op <= 0 || wipe <= 0) {
        sc0.hidden = true;
        return sc0;
    }

    // Text animation units (letters, words or lines) and how far through its turn each is, from the text itself.
    const int textAnim = int(std::lround(g.pAt("text_anim", t)));
    const int by = int(std::lround(g.pAt("text_anim_by", t)));  // 0 letters, 1 words, 2 lines
    const double across = std::max(0.1, g.pAt("text_anim_dur", t, 1.0));
    const bool animateOut = g.pAt("text_anim_out", t) > 0.5;
    using Unit = TitleTextUnit;
    std::vector<Unit> units;
    if (textAnim != 0)
        for (int i = 0; i < lines.size(); ++i) {
            const QString& ln = lines[i];
            if (by == 2) {
                if (!ln.trimmed().isEmpty()) units.push_back({i, 0, int(ln.size())});
                continue;
            }
            for (int k = 0; k < ln.size();) {
                if (ln[k].isSpace()) {
                    ++k;
                    continue;
                }
                int e = k + 1;
                if (by == 1)
                    while (e < ln.size() && !ln[e].isSpace()) ++e;
                units.push_back({i, k, e - k});
                k = e;
            }
        }
    const int n = int(units.size());
    // Each unit takes a share of the time, starting one after another so the last ends `across` in.
    const double unitDur = std::clamp(across * (n > 1 ? 0.45 : 1.0), 0.08, across);
    const double stagger = n > 1 ? (across - unitDur) / (n - 1) : 0;
    auto unitProgress = [&](int u) {
        double pr = std::clamp((sec - u * stagger) / unitDur, 0.0, 1.0);
        if (animateOut && duration > 0) {
            const double remaining = double(duration - 1 - t) / fps;  // the last unit leaves last
            pr = std::min(pr, std::clamp((remaining - (n - 1 - u) * stagger) / unitDur, 0.0, 1.0));
        }
        return pr;
    };
    static const QString noise = QStringLiteral("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789#$%&*@");

    // A styled title: laid out with its runs (letters still shuffling under Scramble shown as such).
    std::vector<LineLayout> rich;
    if (styled) {
        QStringList shownLines = lines;
        if (textAnim == 6)
            for (int u = 0; u < n; ++u)
                if (unitProgress(u) < 1)
                    for (int k = 0; k < units[size_t(u)].len; ++k) {
                        QString& ln = shownLines[units[size_t(u)].line];
                        const int at = units[size_t(u)].from + k;
                        if (ln[at].isSpace() || ln[at].isSurrogate()) continue;
                        const uint32_t hsh = uint32_t(u + 1) * 73856093u ^ uint32_t(k + 1) * 19349663u ^ uint32_t(FrameTime(std::floor(t)) / 2 + 1) * 83492791u;
                        ln[at] = noise[int(hsh % uint32_t(noise.size()))];
                    }
        const std::vector<TextRun> runs = parseTextRuns(g.s("runs"));
        rich = layoutText(shownLines, charStyles(g, t, layoutPx, 96, shownLines.join('\n'), runs), g, t, layoutPx, 96);
        // Measured on the real letters, so the block does not move while they shuffle.
        if (shownLines != lines) {
            const std::vector<LineLayout> real = layoutText(lines, charStyles(g, t, layoutPx, 96, fullText, runs), g, t, layoutPx, 96);
            for (size_t i = 0; i < rich.size(); ++i) rich[i].width = real[i].width, rich[i].height = real[i].height, rich[i].ascent = real[i].ascent;
        }
    }

    // Layout on the whole text, so nothing moves while it types on.
    std::vector<double> widths, heights, ascents;
    double blockW = 0, totalH = 0;
    for (int i = 0; i < lines.size(); ++i) {
        if (styled) {
            widths.push_back(rich[size_t(i)].width);
            heights.push_back(rich[size_t(i)].height);
            ascents.push_back(rich[size_t(i)].ascent);
        } else {
            QFontMetricsF fm(fontOfLine(i));
            widths.push_back(fm.horizontalAdvance(lines[i]));
            heights.push_back(fm.height());
            ascents.push_back(fm.ascent());
        }
        blockW = std::max(blockW, widths.back());
    }
    const double spacing = g.pAt("line_spacing", t, 1.15);
    std::vector<double> tops;
    for (int i = 0; i < lines.size(); ++i) {
        tops.push_back(totalH);
        totalH += i + 1 < lines.size() ? heights[size_t(i)] * spacing : heights[size_t(i)];
    }
    const double boxOp = g.pAt("box_opacity", t) / 100.0;
    const double pad = boxOp > 0 ? g.pAt("box_padding", t, 24) * scale : 0.0;
    const int barKind = int(std::lround(g.pAt("bar", t)));
    const double barW = barKind ? g.pAt("bar_width", t, 8) * scale : 0.0, barGap = barKind == 1 ? barW * 1.5 : 0.0;
    // Placement: Free is Position from the centre; the anchors sit inside the title-safe area (8 %).
    const int anchor = int(std::lround(g.pAt("anchor", t)));
    const double mx = 0.08 * w, my = 0.08 * h, px = g.pAt("pos_x", t) * scale, py = g.pAt("pos_y", t) * scale;
    const double halfW = blockW / 2 + pad, halfH = totalH / 2 + pad + (barKind == 2 ? barW * 2 : 0);
    double cx = w * 0.5 + px, cy = h * 0.5 + py;
    if (anchor == 1 || anchor == 4) cx = mx + barW + barGap + halfW + px;
    if (anchor == 3 || anchor == 5) cx = w - mx - halfW + px;
    if (anchor == 2) cx = w * 0.5 + px;
    if (anchor >= 1 && anchor <= 3) cy = h - my - halfH + py;
    if (anchor == 4 || anchor == 5) cy = my + halfH + py;
    const int align = int(g.pAt("align", t, 1));
    double left = cx - blockW / 2, top = cy - totalH / 2;
    // Roll and crawl: from where it starts to where it ends over the clip, at a steady speed between the eases.
    if (const int motion = int(std::lround(g.pAt("motion", t))); motion > 0 && duration > 1) {
        const double u = std::clamp(double(t) / double(duration - 1), 0.0, 1.0);
        const double a = std::clamp(g.pAt("motion_ease", t) * fps / double(duration - 1), 0.0, 0.5);
        const double k = a <= 0 ? u
                         : u < a ? u * u / (2 * a * (1 - a))
                         : u > 1 - a ? 1 - (1 - u) * (1 - u) / (2 * a * (1 - a))
                                     : (u - a / 2) / (1 - a);
        const bool startOff = g.pAt("start_off", t, 1) > 0.5, endOff = g.pAt("end_off", t, 1) > 0.5;
        if (motion == 1) {
            // Up the frame. Not off screen: where it is laid out if it fits, else its first (last) line inside the safe area.
            const bool fits = 2 * halfH <= h - 2 * my;
            const double from = startOff ? h + halfH : (fits ? cy : my + halfH);
            const double to = endOff ? -halfH : (fits ? cy : h - my - halfH);
            dy += from + (to - from) * k - cy;
        } else {
            const double hw = halfW + (barKind == 1 ? (barW + barGap) / 2 : 0.0);
            const bool fits = 2 * hw <= w - 2 * mx, leftward = motion == 2;
            const double enter = leftward ? w + hw : -hw, exit = leftward ? -hw : w + hw;
            const double from = startOff ? enter : (fits ? cx : (leftward ? mx + hw : w - mx - hw));
            const double to = endOff ? exit : (fits ? cx : (leftward ? w - mx - hw : mx + hw));
            dx += from + (to - from) * k - cx;
        }
    }

    // The text (typed so far), first line and the rest apart; with a text animation, each
    // letter, word or line on its own, moved, scaled and faded by how far through its turn it is.
    std::vector<Piece>& pieces = sc0.pieces;
    int totalChars = 0;
    std::vector<int> lineStart;
    for (const QString& l : lines) lineStart.push_back(totalChars), totalChars += int(l.size());
    int budget = int(std::floor(typed * totalChars + 1e-9));
    auto lineX = [&](int i) {
        const double lw = widths[size_t(i)];
        return align == 0 ? left : (align == 2 ? left + blockW - lw : cx - lw / 2);
    };
    auto plain = [&] {
        QPainterPath mainPath, subPath;
        for (int i = 0; i < lines.size(); ++i) {
            const QString shown = lines[i].left(std::max(0, budget - lineStart[size_t(i)]));
            if (shown.isEmpty()) continue;
            const double y = top + tops[size_t(i)] + ascents[size_t(i)];
            (i > 0 && sub ? subPath : mainPath).addText(QPointF(lineX(i), y), fontOfLine(i), shown);
        }
        pieces.clear();
        pieces.push_back(Piece::plain(mainPath, 1, false));
        pieces.push_back(Piece::plain(subPath, 1, true));
    };
    if (styled) {
        // Every glyph cluster a unit: placed on its line (or the path), then moved by the text animations.
        std::vector<Animator> anims;
        for (int k : textAnimators(g)) anims.push_back(readAnimator(g, k, t));
        const double remaining = duration > 0 ? double(duration - 1 - t) / fps : 1e9;
        // Indices for the selectors: letters, letters not spaces, words, lines.
        struct Index {
            int letter = -1, solid = -1, word = -1;
        };
        std::vector<std::vector<Index>> idx(rich.size());
        int nLetters = 0, nSolid = 0, nWords = 0;
        for (size_t i = 0; i < rich.size(); ++i) {
            bool inWord = false;
            for (const Cluster& c : rich[i].clusters) {
                Index x;
                x.letter = nLetters++;
                if (!c.space) {
                    x.solid = nSolid++;
                    if (!inWord) ++nWords;
                    x.word = nWords - 1;
                }
                inWord = !c.space;
                idx[i].push_back(x);
            }
        }
        const int nLines = int(rich.size());
        // Legacy units by their first character.
        auto legacyUnit = [&](int line, int from) { return titleTextUnitAt(units, line, from); };
        PathSampler path;
        const bool onPath = !svg && titlePath(g, t, scale, cx, cy, w, h, pathFn, path);
        // An SVG's text: each letter where its x, y, dx and dy put it (or along its textPath), turned by its rotate,
        // through the text's transform to the layer and the layer's to the frame.
        std::vector<QTransform> svgPlace;
        std::vector<char> svgShown;
        // (method="stretch": each letter placed in the path's own terms, along it and across it, then bent along it)
        std::function<QPointF(QPointF)> svgBendPoint;
        std::function<QPainterPath(const QTransform&, const QPainterPath&)> svgBend;
        std::vector<int> lineBase(rich.size() + 1, 0);
        for (size_t i = 0; i < rich.size(); ++i) lineBase[i + 1] = lineBase[i] + int(rich[i].clusters.size());
        if (svg) {
            const QTransform textTo = svg->matrix * layerTo;
            const double k = std::max(1e-9, std::sqrt(std::abs(textTo.determinant())));
            const int n = lineBase.back();
            // (vertical: each letter's place kept as along the column, then across it, so that textLength and the
            // anchor work along the column as they do along a line)
            const bool vertical = svg->vertical;
            std::vector<QPointF> pos(static_cast<size_t>(n));
            std::vector<double> adv(static_cast<size_t>(n)), ascent(size_t(n), 0.0), descent(size_t(n), 0.0);
            std::vector<char> upright(size_t(n), 0);
            std::vector<int> chunk(size_t(n), 0);
            PathSampler along;
            const bool alongPath = !svg->path.empty() && [&] {
                TitlePathCurve pc = mappedCurve(svgPathCurve(svg->path), svg->pathMatrix);
                if (pc.segments.empty()) return false;
                along.fromCurve(std::move(pc));
                return along.length() > 1e-9;
            }();
            QPointF pen;
            int chunks = 0;
            for (size_t i = 0, gi = 0; i < rich.size(); ++i)
                for (const Cluster& cl : rich[i].clusters) {
                    const size_t q = gi++;
                    adv[q] = (cl.x1 - cl.x0) / k;
                    if (vertical) {
                        const QFontMetricsF fm(fontOf(cl.style));
                        ascent[q] = fm.ascent() / k, descent[q] = fm.descent() / k;
                        upright[q] = svg->orient == 1 || (svg->orient == 0 && writtenUpright(rich[i].text, cl.from));
                        if (upright[q]) adv[q] = ascent[q] + descent[q];
                    }
                    // (an absolute x or y starts a chunk of text, anchored on its own)
                    const bool hasX = q < svg->x.size() && svg->x[q], hasY = !alongPath && q < svg->y.size() && svg->y[q];
                    const double ddx = q < svg->dx.size() ? svg->dx[q] : 0.0, ddy = q < svg->dy.size() ? svg->dy[q] : 0.0;
                    if (vertical) {
                        if (hasX) pen.setY(*svg->x[q]);
                        if (hasY) pen.setX(*svg->y[q]);
                        pen += QPointF(ddy, ddx);
                    } else {
                        if (hasX) pen.setX(*svg->x[q]);
                        if (hasY) pen.setY(*svg->y[q]);
                        pen += QPointF(ddx, ddy);
                    }
                    if (q > 0 && (hasX || hasY)) ++chunks;
                    pos[q] = pen;
                    chunk[q] = chunks;
                    pen.rx() += adv[q];
                }
            // textLength: the letters take that length from the first one's start, by the same gap more (or less)
            // after each letter, or, with their glyphs adjusted too, by stretching letters and gaps alike.
            double stretch = 1;
            if (svg->textLength > 0 && n > 0) {
                double a = 1e300, b = -1e300;
                for (int q = 0; q < n; ++q) a = std::min(a, pos[size_t(q)].x()), b = std::max(b, pos[size_t(q)].x() + adv[size_t(q)]);
                const double natural = b - a;
                if (svg->adjustGlyphs) {
                    if (natural > 1e-9) {
                        stretch = std::clamp(svg->textLength / natural, 1e-3, 1e3);
                        for (int q = 0; q < n; ++q) pos[size_t(q)].rx() = a + (pos[size_t(q)].x() - a) * stretch, adv[size_t(q)] *= stretch;
                    }
                } else if (n > 1) {
                    const double gap = (svg->textLength - natural) / (n - 1);
                    for (int q = 0; q < n; ++q) pos[size_t(q)].rx() += q * gap;
                }
            }
            if (svg->anchor != 0) {
                // (each chunk's extent in one pass over the letters: every letter can be a chunk of its own)
                std::vector<double> lo(size_t(chunks) + 1, 1e300), hi(size_t(chunks) + 1, -1e300);
                for (int q = 0; q < n; ++q) {
                    const size_t ch = size_t(chunk[size_t(q)]);
                    lo[ch] = std::min(lo[ch], pos[size_t(q)].x()), hi[ch] = std::max(hi[ch], pos[size_t(q)].x() + adv[size_t(q)]);
                }
                for (int q = 0; q < n; ++q) {
                    const size_t ch = size_t(chunk[size_t(q)]);
                    if (hi[ch] >= lo[ch]) pos[size_t(q)].rx() -= (hi[ch] - lo[ch]) * (svg->anchor == 1 ? 0.5 : 1.0);
                }
            }
            const double startAt = alongPath ? (svg->startPercent ? svg->start / 100 * along.length() : svg->start) : 0.0;
            svgPlace.assign(size_t(n), QTransform());
            svgShown.assign(size_t(n), 1);
            const bool bend = alongPath && svg->stretch;
            if (bend) {
                // A point in the path's terms (how far along it, how far across it: down the letter, as the text's y
                // is) to the frame: on the path there, out along its normal; past an open path's ends, carried on
                // along its ends' directions.
                // (its own copy of the path: it is used after this block, where the path's sampler is gone)
                const auto line = std::make_shared<const PathSampler>(along);
                const bool right = svg->pathRight;
                svgBendPoint = [line, right, textTo](QPointF a) {
                    QPointF pt;
                    double ang = 0;
                    line->at(right ? line->length() - a.x() : a.x(), pt, ang);
                    if (right) ang += M_PI;
                    return textTo.map(pt + a.y() * QPointF(-std::sin(ang), std::cos(ang)));
                };
            }
            for (size_t i = 0, gi = 0; i < rich.size(); ++i)
                for (const Cluster& cl : rich[i].clusters) {
                    const size_t q = gi++;
                    const double r = q < svg->rotate.size() && svg->rotate[q] ? *svg->rotate[q] : 0.0;
                    // The glyph at the text's size, turned about its origin (its baseline's start).
                    QTransform turn;
                    turn.rotate(r);
                    const QTransform own = QTransform::fromTranslate(-cl.x0, 0) * QTransform::fromScale(stretch / k, 1 / k) * turn;
                    const double y = pos[q].y() + svg->down;
                    if (vertical) {
                        // Down the column (pos: along it, then across it): upright, its box's top at the pen and its
                        // middle on the column; or turned a quarter clockwise, its middle (half way between its ascent
                        // and descent) on the column.
                        const double down = pos[q].x(), across = pos[q].y();
                        if (upright[q]) {
                            const QTransform tall = QTransform::fromTranslate(-cl.x0, 0) * QTransform::fromScale(1 / k, 1 / k) * turn *
                                                    QTransform::fromTranslate(0, ascent[q]) * QTransform::fromScale(1, stretch);
                            svgPlace[q] = tall * QTransform::fromTranslate(across - (cl.x1 - cl.x0) / k / 2, down) * textTo;
                        } else {
                            QTransform quarter;
                            quarter.rotate(90);
                            svgPlace[q] = own * quarter * QTransform::fromTranslate(across - (ascent[q] - descent[q]) / 2, down) * textTo;
                        }
                    } else if (bend) {
                        // In the path's terms, bent along it as it is drawn; off the ends of an open path it is not.
                        const double mid = startAt + pos[q].x() + adv[q] / 2;
                        if (!along.closed && (mid < 0 || mid > along.length())) {
                            svgShown[q] = 0;
                            continue;
                        }
                        svgPlace[q] = own * QTransform::fromTranslate(startAt + pos[q].x(), y);
                    } else if (alongPath) {
                        // Its middle at its distance along the path, turned to the path there, dy across it; off the
                        // ends of an open path it is not drawn.
                        const double mid = startAt + pos[q].x() + adv[q] / 2;
                        if (!along.closed && (mid < 0 || mid > along.length())) {
                            svgShown[q] = 0;
                            continue;
                        }
                        QPointF pt;
                        double ang = 0;
                        // (side="right": along the path taken backwards, from its end)
                        along.at(svg->pathRight ? along.length() - mid : mid, pt, ang);
                        if (svg->pathRight) ang += M_PI;
                        QTransform onIt;
                        onIt.rotateRadians(ang);
                        svgPlace[q] = own * QTransform::fromTranslate(-adv[q] / 2, y) * onIt * QTransform::fromTranslate(pt.x(), pt.y()) * textTo;
                    } else {
                        svgPlace[q] = own * QTransform::fromTranslate(pos[q].x(), y) * textTo;
                    }
                }
            if (bend) {
                // A letter's outline bent: flattened finely (to 1/512 of a frame pixel), its edges cut to half a frame
                // pixel or less, and each point bent. The title's letters share kMostBentPointsPerTitle between them
                // (each at most kMostBentPoints): a letter that long in the path's terms (drawn huge, or through a tiny
                // transform) is cut more coarsely, and one of more corners than its share keeps every so many of them.
                long letters = 0;
                for (size_t i = 0, gi = 0; i < rich.size(); ++i)
                    for (const Cluster& cl : rich[i].clusters)
                        if (svgShown[gi++] && !cl.space) ++letters;
                const qsizetype share = qsizetype(std::clamp<long>(kMostBentPointsPerTitle / std::max(1L, letters), 64, kMostBentPoints));
                const double fine = 256 * k;
                svgBend = [fine, k, share, bendPoint = svgBendPoint](const QTransform& toPath, const QPainterPath& glyph) {
                    QPainterPath out;
                    out.setFillRule(Qt::WindingFill);
                    QList<QPolygonF> polys = glyph.toSubpathPolygons(toPath * QTransform::fromScale(fine, fine));
                    if (qsizetype(polys.size()) * 2 > share) return out;  // (a letter of more pieces than half that is not drawn)
                    qsizetype corners = 0;
                    for (const QPolygonF& poly : polys) corners += std::max<qsizetype>(0, poly.size() - 1);
                    if (corners >= share) {
                        // (every so many corners kept, and each piece's last: half the share at most)
                        const qsizetype every = corners / (share / 2) + 1;
                        for (QPolygonF& poly : polys) {
                            QPolygonF kept;
                            for (qsizetype i = 0; i < poly.size(); i += every) kept << poly[i];
                            if (poly.size() > 1 && (poly.size() - 1) % every != 0) kept << poly.back();
                            poly = std::move(kept);
                        }
                        corners = 0;
                        for (const QPolygonF& poly : polys) corners += std::max<qsizetype>(0, poly.size() - 1);
                    }
                    double length = 0;
                    for (const QPolygonF& poly : polys)
                        for (qsizetype i = 1; i < poly.size(); ++i) length += QLineF(poly[i - 1], poly[i]).length() / fine;
                    // the longest edge bent as a line, in the path's terms
                    const double most = std::max(0.5 / k, length / double(std::max<qsizetype>(1, share - corners)));
                    long made = 0;
                    for (const QPolygonF& poly : polys) {
                        if (poly.size() < 2) continue;
                        QPolygonF bent;
                        QPointF prev = poly[0] / fine;
                        bent << bendPoint(prev);
                        for (int i = 1; i < poly.size(); ++i) {
                            const QPointF cur = poly[i] / fine;
                            const double over = QLineF(prev, cur).length() / most;
                            const int cuts = over >= 1 ? (over < 4096 ? int(std::ceil(over)) : 4096) : 1;
                            for (int c = 1; c <= cuts; ++c) bent << bendPoint(prev + (cur - prev) * (double(c) / cuts));
                            prev = cur;
                        }
                        made += bent.size();
                        out.addPolygon(bent);
                        out.closeSubpath();
                    }
                    gSvgBent += made;
                    return out;
                };
            }
        }
        const double pathLen = onPath ? path.length() : 0;
        const bool upright = g.pAt("path_upright", t) > 0.5;
        // Along the path: placed as the text is aligned, at its start, middle or end, or spread from end to end.
        const int pathAlign = int(std::lround(g.pAt("path_align", t)));
        const int placeAlign = pathAlign >= 1 && pathAlign <= 3 ? pathAlign - 1 : align;
        const bool spread = onPath && pathAlign == 4;
        QRectF placedBounds;
        for (size_t i = 0; i < rich.size(); ++i) {
            const LineLayout& L = rich[i];
            const int nc = int(L.clusters.size());
            // Each cluster's selection by each animation, and the tracking they add (spreading from the left).
            std::vector<std::vector<double>> sel(size_t(nc), std::vector<double>(anims.size(), 0.0));
            std::vector<double> trackAdd(size_t(nc), 0.0);
            for (int c = 0; c < nc; ++c)
                for (size_t a = 0; a < anims.size(); ++a) {
                    const Animator& an = anims[a];
                    const Index& x = idx[i][size_t(c)];
                    double v = 0;
                    switch (an.by) {
                        case 0: v = selection(an, sec, remaining, x.letter, nLetters); break;
                        case 1: v = selection(an, sec, remaining, x.solid, nSolid); break;
                        case 2: v = selection(an, sec, remaining, x.word, nWords); break;
                        default: v = selection(an, sec, remaining, int(i), nLines); break;
                    }
                    sel[size_t(c)][a] = v;
                    trackAdd[size_t(c)] += an.tracking * scale * v;
                }
            std::vector<int> visual(static_cast<size_t>(nc));
            std::iota(visual.begin(), visual.end(), 0);
            std::stable_sort(visual.begin(), visual.end(), [&](int a, int b) { return L.clusters[size_t(a)].x0 < L.clusters[size_t(b)].x0; });
            std::vector<double> shift(size_t(nc), 0.0);
            double run = 0;
            for (int c : visual) shift[size_t(c)] = run, run += trackAdd[size_t(c)];
            const double lineW = L.width + run;
            const double alignShift = align == 0 ? 0.0 : (align == 2 ? -run : -run / 2);
            const double baseY = top + tops[i] + ascents[i];
            // On a path: where the line's alignment point sits along it, and how far below the first line it is.
            const double alignRef = spread || placeAlign == 0 ? 0.0 : (placeAlign == 2 ? lineW : lineW / 2);
            const double anchorAt = (path.closed || spread ? 0.0 : pathLen * (placeAlign == 0 ? 0.0 : placeAlign == 2 ? 1.0 : 0.5)) +
                                    pathLen * g.pAt("path_offset", t) / 100.0;
            // Spread: what the path has to spare shared between the gaps (and after the last letter on a loop).
            std::vector<double> spreadAdd(size_t(nc), 0.0);
            if (spread && nc > 0) {
                const double gap = (pathLen - lineW) / std::max(1, path.closed ? nc : nc - 1);
                for (size_t v = 0; v < visual.size(); ++v) spreadAdd[size_t(visual[v])] = gap * double(v);
            }
            const double below = tops[i] + ascents[i] - (ascents.empty() ? 0 : ascents[0]);
            for (int c = 0; c < nc; ++c) {
                const Cluster& cl = L.clusters[size_t(c)];
                if (lineStart[i] + cl.from >= budget) continue;  // not typed on yet
                const double mid = (cl.x0 + cl.x1) / 2 + shift[size_t(c)];
                QTransform place;
                double placedAngle = 0;
                if (svg) {
                    const size_t q = size_t(lineBase[i] + c);
                    if (!svgShown[q]) continue;
                    place = svgPlace[q];
                    placedAngle = std::atan2(place.m12(), place.m11()) * 180 / M_PI;
                    if (svgBend) {
                        // (bent: turned as the path is under its middle)
                        const QPointF a = svgBendPoint(place.map(QPointF(mid, 0))), b = svgBendPoint(place.map(QPointF(mid + 1e-3, 0)));
                        placedAngle = std::atan2(b.y() - a.y(), b.x() - a.x()) * 180 / M_PI;
                    }
                } else if (onPath) {
                    QPointF pt;
                    double ang;
                    path.at(anchorAt + mid + spreadAdd[size_t(c)] - alignRef, pt, ang);
                    place.translate(pt.x(), pt.y());
                    if (!upright) place.rotateRadians(ang), placedAngle = ang * 180 / M_PI;
                    place.translate(0, below);
                    place.translate(-mid, 0);
                } else {
                    place.translate(lineX(int(i)) + alignShift, baseY);
                }
                const QPointF baselineMid = svgBend ? svgBendPoint(place.map(QPointF(mid, 0))) : place.map(QPointF(mid, 0));
                // The animations, about the cluster's middle.
                double ox = 0, oy = 0, scl = 1, rot = 0, opac = 1, blur = 0;
                std::array<double, 3> fill = cl.style.fill, oc = cl.style.outlineColor;
                for (size_t a = 0; a < anims.size(); ++a) {
                    const Animator& an = anims[a];
                    const double v = sel[size_t(c)][a];
                    if (v == 0) continue;
                    ox += an.x * scale * v;
                    oy += an.y * scale * v;
                    scl *= std::max(0.0, 1 + (an.scale / 100.0 - 1) * v);
                    rot += an.rotation * v;
                    opac *= std::max(0.0, 1 + (an.opacity / 100.0 - 1) * v);
                    blur += an.blur * scale * std::abs(v);
                    const double fm = std::clamp(an.fillMix * v, 0.0, 1.0), om = std::clamp(an.outlineMix * v, 0.0, 1.0);
                    for (int ch = 0; ch < 3; ++ch) {
                        fill[size_t(ch)] += (an.fill[size_t(ch)] - fill[size_t(ch)]) * fm;
                        oc[size_t(ch)] += (an.outlineColor[size_t(ch)] - oc[size_t(ch)]) * om;
                    }
                }
                double dyU = 0, scU = 1, opU = 1;
                if (textAnim != 0 && textAnim != 6)
                    if (const int u = legacyUnit(int(i), cl.from); u >= 0) unitMotion(textAnim, unitProgress(u), sec, u, heights[i], dyU, scU, opU);
                opac = std::min(1.0, opac * opU);
                scl *= scU;
                const QPointF pivot(mid, -L.ascent * 0.35);
                QTransform anim;
                anim.translate(pivot.x() + ox, pivot.y() + oy + dyU);
                anim.rotate(rot);
                anim.scale(scl, scl);
                anim.translate(-pivot.x(), -pivot.y());
                QTransform shiftTr;
                shiftTr.translate(shift[size_t(c)], 0);
                const QTransform m = shiftTr * anim * place;
                Piece pc;
                const bool drawnBent = svgBend && opac > 0 && scl > 0;
                if (opac > 0 && scl > 0) pc.path = svgBend ? svgBend(m, cl.path) : m.map(cl.path);
                if (!cl.space) {
                    // Its box where it is placed, before the animations move it (bent: the outline just bent, when they
                    // leave it where it is).
                    const bool still = ox == 0 && oy == 0 && dyU == 0 && rot == 0 && scl == 1;
                    const QRectF placedBox = !svgBend ? place.mapRect(cl.path.boundingRect().translated(shift[size_t(c)], 0))
                                             : drawnBent && still ? pc.path.boundingRect()
                                                                  : svgBend(place, cl.path.translated(shift[size_t(c)], 0)).boundingRect();
                    placedBounds = placedBounds.isNull() ? placedBox : placedBounds.united(placedBox);
                }
                pc.opacity = opac;
                pc.styled = true;
                pc.fill = QColor::fromRgbF(float(fill[0]), float(fill[1]), float(fill[2]));
                pc.outlineColor = QColor::fromRgbF(float(oc[0]), float(oc[1]), float(oc[2]));
                pc.outline = cl.style.outline;
                pc.blur = blur;
                TitleGlyph tg;
                tg.index = L.start + cl.from;
                tg.length = cl.len;
                tg.line = int(i);
                tg.path = pc.path;
                tg.baselineMid = baselineMid;
                tg.angle = placedAngle;
                tg.glyphs = cl.glyphs;
                tg.fill = pc.fill;
                tg.outlineColor = pc.outlineColor;
                tg.outline = pc.outline;
                tg.opacity = opac;
                tg.blur = blur;
                sc0.glyphs.push_back(std::move(tg));
                if (!pc.path.isEmpty()) pieces.push_back(std::move(pc));
            }
        }
        // Text on a path: its box, bar and wipe go round where the glyphs are.
        if ((onPath || svg) && !placedBounds.isNull()) {
            left = placedBounds.left();
            top = placedBounds.top();
            blockW = placedBounds.width();
            totalH = placedBounds.height();
        }
    } else if (textAnim == 0) {
        plain();
    } else {
        bool settled = true;  // every unit in place: drawn as the plain title is, kerned across the units
        // How far along its line a unit starts: the advance of the line's text before it. In a line of up to
        // kLineMeasuredFromItsStart characters that text is measured whole for each unit, as it always was, while
        // the squares of the lengths of the lines so measured, from the first, add up to no more than that length's
        // square. In a longer line, or past that (where that is the letters squared), each stretch from one unit's
        // start to the next is measured once, with the character after it so that the kerning across the join is
        // counted, and added to the last: the unit starts where the whole line, laid out at once, has it.
        std::vector<char> fromStart(size_t(lines.size()), 0);
        {
            long long left = (long long)kLineMeasuredFromItsStart * kLineMeasuredFromItsStart;
            for (qsizetype i = 0; i < lines.size(); ++i)
                if (const long long len = lines[i].size(); len <= kLineMeasuredFromItsStart && len * len <= left) fromStart[size_t(i)] = 1, left -= len * len;
        }
        const QFontMetricsF fmMain(f), fmSub(fs);
        int atLine = -1, atFrom = 0;
        double atX = 0;
        auto startOf = [&](const Unit& un, const QFontMetricsF& fm) {
            const QString& ln = lines[un.line];
            if (fromStart[size_t(un.line)]) return fm.horizontalAdvance(ln.left(un.from));
            if (un.line != atLine || un.from < atFrom) atLine = un.line, atFrom = 0, atX = 0;
            if (un.from > atFrom) {
                const QString next = ln.mid(un.from, ln.at(un.from).isHighSurrogate() ? 2 : 1);
                atX += fm.horizontalAdvance(ln.mid(atFrom, un.from - atFrom) + next) - fm.horizontalAdvance(next);
            }
            atFrom = un.from;
            return atX;
        };
        for (int u = 0; u < n; ++u) {
            const Unit& un = units[size_t(u)];
            const int typedHere = budget - lineStart[size_t(un.line)] - un.from;
            if (typedHere <= 0) continue;  // not typed on yet
            QString shown = lines[un.line].mid(un.from, std::min(un.len, typedHere));
            const QFont& font = fontOfLine(un.line);
            const QFontMetricsF& fm = un.line > 0 && sub ? fmSub : fmMain;
            const double x0 = lineX(un.line) + startOf(un, fm);
            const double y = top + tops[size_t(un.line)] + ascents[size_t(un.line)];
            const double uw = fm.horizontalAdvance(shown), uh = heights[size_t(un.line)];
            const double pr = unitProgress(u);
            double dyU = 0, scU = 1, opU = 1;
            unitMotion(textAnim, pr, sec, u, uh, dyU, scU, opU);
            if (textAnim == 6 && pr < 1)  // letters shuffling until they settle
                for (int k = 0; k < shown.size(); ++k)
                    if (!shown[k].isSpace()) {
                        const uint32_t hsh = uint32_t(u + 1) * 73856093u ^ uint32_t(k + 1) * 19349663u ^ uint32_t(FrameTime(std::floor(t)) / 2 + 1) * 83492791u;
                        shown[k] = noise[int(hsh % uint32_t(noise.size()))];
                    }
            if (dyU != 0 || scU != 1 || opU != 1 || (textAnim == 6 && pr < 1)) settled = false;
            if (opU <= 0 || scU <= 0) continue;
            QPainterPath path;
            path.addText(QPointF(x0, y), font, shown);
            const double pcx = x0 + uw / 2, pcy = y - fm.ascent() * 0.35;
            QTransform tr;
            tr.translate(pcx, pcy + dyU);
            tr.scale(scU, scU);
            tr.translate(-pcx, -pcy);
            pieces.push_back(Piece::plain(tr.map(path), opU, un.line > 0 && sub));
        }
        if (settled) plain();
    }
    sc0.cx = cx, sc0.cy = cy, sc0.dx = dx, sc0.dy = dy, sc0.sc = sc, sc0.op = op, sc0.wipe = wipe;
    sc0.block = QRectF(left - pad, top - pad, blockW + 2 * pad, totalH + 2 * pad);
    sc0.barW = barW, sc0.barGap = barGap, sc0.left = left, sc0.blockW = blockW, sc0.boxOp = boxOp, sc0.barKind = barKind;
    return sc0;
}

// A blurred piece: drawn (shadow, outline, fill) into a layer of its own in device pixels, blurred and laid down.
void drawBlurred(QPainter& pa, const Piece& pc, double sh, double shOp, double ow, int w, int h) {
    const QTransform dev = pa.transform();
    const double scaleNow = std::sqrt(std::abs(dev.determinant()));
    const double radius = pc.blur * std::max(1e-3, scaleNow);
    QRectF r = pc.path.boundingRect().adjusted(-ow, -ow, ow + std::max(0.0, sh), ow + std::max(0.0, sh));
    r = dev.mapRect(r).adjusted(-3 * radius - 2, -3 * radius - 2, 3 * radius + 2, 3 * radius + 2);
    const QRect area = r.toAlignedRect().intersected(QRect(0, 0, w, h));
    if (area.isEmpty()) return;
    QImage layer(area.size(), QImage::Format_RGBA8888_Premultiplied);
    layer.fill(Qt::transparent);
    {
        QPainter lp(&layer);
        lp.setRenderHint(QPainter::Antialiasing);
        lp.translate(-area.topLeft());
        lp.setTransform(dev, true);
        if (sh > 0 && shOp > 0) lp.fillPath(pc.path.translated(sh, sh), QColor::fromRgbF(0, 0, 0, float(shOp * pc.opacity)));
        if (pc.outline > 0 && ow > 0) {
            QColor oc = pc.outlineColor;
            oc.setAlphaF(float(std::clamp(pc.opacity, 0.0, 1.0)));
            lp.strokePath(pc.path, QPen(oc, pc.outline * 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        }
        QColor fc = pc.fill;
        fc.setAlphaF(float(std::clamp(pc.opacity, 0.0, 1.0)));
        lp.fillPath(pc.path, fc);
    }
    Image img(layer.width(), layer.height());
    const float k = 1.0f / 255.0f;
    for (int y = 0; y < img.height; ++y) {
        const uchar* s = layer.constScanLine(y);
        float* d = img.row(y);
        for (int x = 0; x < img.width * 4; ++x) d[x] = s[x] * k;
    }
    gaussianBlur(img, radius);
    for (int y = 0; y < img.height; ++y) {
        uchar* d = layer.scanLine(y);
        const float* s = img.row(y);
        for (int x = 0; x < img.width * 4; ++x) d[x] = uchar(std::clamp(int(std::lround(s[x] * 255.0f)), 0, 255));
    }
    pa.save();
    pa.resetTransform();
    pa.drawImage(area.topLeft(), layer);
    pa.restore();
}

}  // namespace

// ---------------------------------------------------------------------------
// Runs

std::vector<TextRun> parseTextRuns(const std::string& json) {
    std::vector<TextRun> out;
    if (json.empty()) return out;
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(json));
    if (!doc.isArray()) return out;
    auto rgb = [](const QJsonValue& v) -> std::optional<std::array<double, 3>> {
        const QJsonArray a = v.toArray();
        if (a.size() < 3) return std::nullopt;
        return std::array<double, 3>{std::clamp(a[0].toDouble(), 0.0, 1.0), std::clamp(a[1].toDouble(), 0.0, 1.0),
                                     std::clamp(a[2].toDouble(), 0.0, 1.0)};
    };
    for (const QJsonValue& v : doc.array()) {
        const QJsonObject o = v.toObject();
        TextRun r;
        r.from = o.value("from").toInt(-1);
        r.len = o.value("len").toInt(0);
        if (r.from < 0 || r.len <= 0 || r.from > (1 << 24)) continue;
        r.len = std::min(r.len, 1 << 24);
        r.font = o.value("font").toString().toStdString();
        r.size = std::max(0.0, o.value("size").toDouble(0));
        if (o.contains("bold")) r.bold = o.value("bold").toBool() ? 1 : 0;
        if (o.contains("italic")) r.italic = o.value("italic").toBool() ? 1 : 0;
        if (o.contains("color")) r.color = rgb(o.value("color"));
        if (o.contains("outline")) r.outline = std::max(0.0, o.value("outline").toDouble());
        if (o.contains("outline_color")) r.outlineColor = rgb(o.value("outline_color"));
        if (o.contains("tracking")) r.tracking = o.value("tracking").toDouble();
        r.baseline = o.value("baseline").toDouble(0);
        const QJsonObject axes = o.value("axes").toObject();
        for (auto it = axes.begin(); it != axes.end(); ++it)
            if (it.key().size() == 4) r.axes[it.key().toStdString()] = it.value().toDouble();
        out.push_back(std::move(r));
    }
    return out;
}

std::string textRunsJson(const std::vector<TextRun>& runs) {
    QJsonArray arr;
    auto rgb = [](const std::array<double, 3>& c) { return QJsonArray{c[0], c[1], c[2]}; };
    for (const TextRun& r : runs) {
        QJsonObject o;
        o["from"] = r.from;
        o["len"] = r.len;
        if (!r.font.empty()) o["font"] = QString::fromStdString(r.font);
        if (r.size > 0) o["size"] = r.size;
        if (r.bold >= 0) o["bold"] = r.bold > 0;
        if (r.italic >= 0) o["italic"] = r.italic > 0;
        if (r.color) o["color"] = rgb(*r.color);
        if (r.outline >= 0) o["outline"] = r.outline;
        if (r.outlineColor) o["outline_color"] = rgb(*r.outlineColor);
        if (r.tracking) o["tracking"] = *r.tracking;
        if (r.baseline != 0) o["baseline"] = r.baseline;
        if (!r.axes.empty()) {
            QJsonObject axes;
            for (const auto& [tag, v] : r.axes) axes[QString::fromStdString(tag)] = v;
            o["axes"] = axes;
        }
        arr.append(o);
    }
    return arr.isEmpty() ? std::string() : QJsonDocument(arr).toJson(QJsonDocument::Compact).toStdString();
}

std::vector<TextRun> addTextRun(std::vector<TextRun> runs, const TextRun& add) {
    runs.push_back(add);
    std::erase_if(runs, [](const TextRun& r) { return r.len <= 0 || r.from < 0 || setsNothing(r); });
    return runs;
}

std::vector<TextRun> shiftTextRuns(std::vector<TextRun> runs, const QString& before, const QString& after) {
    // The one stretch that changed: what lies before it and after it is the same in both.
    int pre = 0;
    const int most = int(std::min(before.size(), after.size()));
    while (pre < most && before[pre] == after[pre]) ++pre;
    int post = 0;
    while (post < most - pre && before[before.size() - 1 - post] == after[after.size() - 1 - post]) ++post;
    const int cutEnd = int(before.size()) - post, added = int(after.size()) - post - pre;
    auto map = [&](int pos) {
        if (pos < pre) return pos;
        if (pos >= cutEnd && pos > pre) return pos - (cutEnd - pre) + added;  // after the change
        if (pos == pre && cutEnd > pre) return pre;  // a run from where the cut starts takes what replaces it
        return pre + added;  // typed at its start (or cut from its middle): after the new text
    };
    for (TextRun& r : runs) {
        const int a = map(r.from), b = map(r.from + r.len);
        r.from = a, r.len = b - a;
    }
    std::erase_if(runs, [](const TextRun& r) { return r.len <= 0; });
    return runs;
}

namespace {
void overlay(TextRun& s, const TextRun& r) {
    if (!r.font.empty()) s.font = r.font;
    if (r.size > 0) s.size = r.size;
    if (r.bold >= 0) s.bold = r.bold;
    if (r.italic >= 0) s.italic = r.italic;
    if (r.color) s.color = r.color;
    if (r.outline >= 0) s.outline = r.outline;
    if (r.outlineColor) s.outlineColor = r.outlineColor;
    if (r.tracking) s.tracking = r.tracking;
    if (r.baseline != 0) s.baseline = r.baseline;
    for (const auto& [tag, v] : r.axes) s.axes[tag] = v;
}
}  // namespace

std::vector<TitleStyleSpan> titleStyleSpans(const Effect& g, FrameTime t) {
    const QString text = QString::fromStdString(g.s("text", "Title"));
    const std::vector<TextRun> runs = parseTextRuns(g.s("runs"));
    const bool sub = g.p("sub_style", t) > 0.5;
    std::vector<TitleStyleSpan> out;
    int line = 0;
    for (int i = 0; i < text.size(); ++i) {
        TextRun st;
        st.font = g.s("font", "Sans Serif");
        st.size = g.p("size", t, 96) * (line > 0 && sub ? g.p("sub_scale", t, 60) / 100.0 : 1.0);
        st.bold = g.p("bold", t, 1) > 0.5;
        st.italic = g.p("italic", t) > 0.5;
        const std::array<double, 3> fill = colourParam(g, line > 0 && sub ? "sub_color" : "color", t);
        st.color = fill;
        st.outline = g.p("outline", t);
        st.outlineColor = colourParam(g, "outline_color", t);
        st.tracking = g.p("tracking", t);
        for (const TextRun& r : runs)
            if (i >= r.from && i < r.from + r.len) overlay(st, r);
        if (st.outline <= 0) st.outline = 0, st.outlineColor = std::array<double, 3>{0, 0, 0};
        if (!out.empty() && out.back().style == st) out.back().text += text[i];
        else out.push_back({QString(text[i]), st});
        if (text[i] == '\n') ++line;
    }
    return out;
}

void applyTitleStyleSpans(Effect& g, const std::vector<std::pair<QString, std::optional<TextRun>>>& spans) {
    QString text;
    std::vector<std::pair<TextRun, int>> counts;
    for (const auto& [str, st] : spans) {
        text += str;
        if (!st) continue;
        auto it = std::find_if(counts.begin(), counts.end(), [&](const auto& c) { return c.first == *st; });
        if (it == counts.end()) counts.emplace_back(*st, int(str.size()));
        else it->second += int(str.size());
    }
    g.strings["text"] = text.toStdString();
    g.strings.erase("runs");
    if (counts.empty()) return;
    const TextRun base = std::max_element(counts.begin(), counts.end(), [](const auto& a, const auto& b) { return a.second < b.second; })->first;
    if (!base.font.empty()) g.strings["font"] = base.font;
    if (base.size > 0) g.params["size"] = Param(base.size);
    if (base.bold >= 0) g.params["bold"] = Param(double(base.bold));
    if (base.italic >= 0) g.params["italic"] = Param(double(base.italic));
    const char* ch[3] = {".r", ".g", ".b"};
    for (int k = 0; k < 3; ++k) {
        if (base.color) g.params[std::string("color") + ch[k]] = Param((*base.color)[size_t(k)]);
        if (base.outlineColor) g.params[std::string("outline_color") + ch[k]] = Param((*base.outlineColor)[size_t(k)]);
    }
    if (base.outline >= 0) g.params["outline"] = Param(base.outline);
    if (base.tracking) g.params["tracking"] = Param(*base.tracking);
    std::vector<TextRun> runs;
    int at = 0;
    for (const auto& [str, st] : spans) {
        // (A title has no baseline shift or axes of its own: those stay runs even in its own style.)
        if (st && (!(*st == base) || st->baseline != 0 || !st->axes.empty())) {
            TextRun r;
            r.from = at, r.len = int(str.size());
            if (st->font != base.font && !st->font.empty()) r.font = st->font;
            if (st->size != base.size && st->size > 0) r.size = st->size;
            if (st->bold != base.bold) r.bold = st->bold;
            if (st->italic != base.italic) r.italic = st->italic;
            if (st->color != base.color) r.color = st->color;
            if (st->outline != base.outline) r.outline = std::max(0.0, st->outline);
            if (st->outlineColor != base.outlineColor) r.outlineColor = st->outlineColor;
            if (st->tracking != base.tracking) r.tracking = st->tracking.value_or(0);
            r.baseline = st->baseline;
            r.axes = st->axes;
            if (!setsNothing(r)) runs.push_back(r);
        }
        at += int(str.size());
    }
    if (!runs.empty()) g.strings["runs"] = textRunsJson(runs);
}

// ---------------------------------------------------------------------------
// Text animations

double textSelection(const Effect& g, int k, double t, double fps, FrameTime duration, int i, int n) {
    fps = fps > 0 ? fps : 30;
    const double remaining = duration > 0 ? (double(duration - 1) - t) / fps : 1e9;
    return selection(readAnimator(g, k, t), t / fps, remaining, i, n);
}

namespace {

bool titleIsStyledAt(const Effect& g, double t) {
    if (std::lround(g.pAt("path_shape", t)) > 0) return true;
    if (!g.s("svg_text").empty()) return true;
    if (!textAnimators(g).empty()) return true;
    if (!titleAxes(g).empty()) return true;
    const std::vector<TextRun> runs = parseTextRuns(g.s("runs"));
    if (runs.empty()) return false;
    // Runs that change nothing (a style the title already has) leave it plain.
    const QString text = QString::fromStdString(g.s("text", "Title"));
    // (At eight times the size, so a run a fraction of a pixel bigger still counts.)
    return charStyles(g, t, 8, 96, text, runs) != charStyles(g, t, 8, 96, text, {});
}

// Whether two frames of a title draw the same (so motion blur between them has nothing to blur).
bool sameScene(const TitleScene& a, const TitleScene& b) {
    if (a.hidden != b.hidden || a.pieces.size() != b.pieces.size() || a.cx != b.cx || a.cy != b.cy || a.dx != b.dx || a.dy != b.dy ||
        a.sc != b.sc || a.op != b.op || a.wipe != b.wipe || a.block != b.block || a.boxOp != b.boxOp)
        return false;
    for (size_t i = 0; i < a.pieces.size(); ++i) {
        const Piece &p = a.pieces[i], &q = b.pieces[i];
        if (p.opacity != q.opacity || p.fill != q.fill || p.outlineColor != q.outlineColor || p.outline != q.outline || p.blur != q.blur ||
            p.sub != q.sub || !(p.path == q.path))
            return false;
    }
    return true;
}

}  // namespace

std::string svgTextLayoutJson(const SvgTextLayout& l) {
    auto matrix = [](const QTransform& m) { return QJsonArray{m.m11(), m.m12(), m.m21(), m.m22(), m.dx(), m.dy()}; };
    auto opt = [](const std::vector<std::optional<double>>& v) {
        QJsonArray a;
        for (const auto& x : v) a.append(x ? QJsonValue(*x) : QJsonValue());
        return a;
    };
    auto list = [](const std::vector<double>& v) {
        QJsonArray a;
        for (double x : v) a.append(x);
        return a;
    };
    QJsonObject o;
    o["m"] = matrix(l.matrix);
    if (!l.x.empty()) o["x"] = opt(l.x);
    if (!l.y.empty()) o["y"] = opt(l.y);
    if (!l.rotate.empty()) o["rotate"] = opt(l.rotate);
    if (!l.dx.empty()) o["dx"] = list(l.dx);
    if (!l.dy.empty()) o["dy"] = list(l.dy);
    if (l.anchor) o["anchor"] = l.anchor;
    if (!l.path.empty()) {
        o["path"] = QString::fromStdString(l.path);
        o["pm"] = matrix(l.pathMatrix);
        o["start"] = l.start;
        if (l.startPercent) o["start_pct"] = true;
        if (l.pathRight) o["right"] = true;
        if (l.stretch) o["stretch"] = true;
    }
    if (l.textLength > 0) {
        o["length"] = l.textLength;
        if (l.adjustGlyphs) o["glyphs"] = true;
    }
    if (l.down != 0) o["down"] = l.down;
    if (l.vertical) {
        o["vertical"] = true;
        if (l.orient) o["orient"] = l.orient;
    }
    if (l.atX != 0 || l.atY != 0) o["at"] = QJsonArray{l.atX, l.atY};
    return QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
}

std::optional<SvgTextLayout> parseSvgTextLayout(const std::string& json) {
    if (json.empty()) return std::nullopt;
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(json));
    if (!doc.isObject()) return std::nullopt;
    const QJsonObject o = doc.object();
    constexpr int kMost = 1 << 16;  // characters
    auto finite = [](double v) { return std::isfinite(v) && std::abs(v) < 1e9 ? v : 0.0; };
    auto matrix = [&](const QJsonValue& v, QTransform& m) {
        const QJsonArray a = v.toArray();
        if (a.size() != 6) return;
        m = QTransform(finite(a[0].toDouble()), finite(a[1].toDouble()), finite(a[2].toDouble()), finite(a[3].toDouble()), finite(a[4].toDouble()),
                       finite(a[5].toDouble()));
    };
    auto opt = [&](const char* k) {
        std::vector<std::optional<double>> out;
        for (const QJsonValue& v : o.value(k).toArray()) {
            if (out.size() >= size_t(kMost)) break;
            out.push_back(v.isDouble() ? std::optional<double>(finite(v.toDouble())) : std::nullopt);
        }
        return out;
    };
    auto list = [&](const char* k) {
        std::vector<double> out;
        for (const QJsonValue& v : o.value(k).toArray()) {
            if (out.size() >= size_t(kMost)) break;
            out.push_back(finite(v.toDouble()));
        }
        return out;
    };
    SvgTextLayout l;
    matrix(o.value("m"), l.matrix);
    l.x = opt("x"), l.y = opt("y"), l.rotate = opt("rotate");
    l.dx = list("dx"), l.dy = list("dy");
    l.anchor = std::clamp(o.value("anchor").toInt(), 0, 2);
    l.path = o.value("path").toString().toStdString();
    matrix(o.value("pm"), l.pathMatrix);
    l.start = finite(o.value("start").toDouble());
    l.startPercent = o.value("start_pct").toBool();
    l.pathRight = o.value("right").toBool();
    l.textLength = std::max(0.0, finite(o.value("length").toDouble()));
    l.adjustGlyphs = o.value("glyphs").toBool();
    l.down = finite(o.value("down").toDouble());
    l.stretch = o.value("stretch").toBool();
    l.vertical = o.value("vertical").toBool();
    l.orient = std::clamp(o.value("orient").toInt(), 0, 2);
    const QJsonArray at = o.value("at").toArray();
    if (at.size() == 2) l.atX = finite(at[0].toDouble()), l.atY = finite(at[1].toDouble());
    return l;
}

std::vector<std::string> titleAxes(const Effect& g) {
    std::vector<std::string> out;
    for (auto it = g.params.lower_bound("axis."); it != g.params.end() && it->first.rfind("axis.", 0) == 0; ++it)
        if (it->first.size() > 5 && it->first.size() <= 9) out.push_back(it->first.substr(5));
    return out;
}

bool titleIsStyled(const Effect& g, FrameTime t) { return titleIsStyledAt(g, double(t)); }

std::vector<TitleGlyph> titleGlyphs(const Effect& g, FrameTime t, int w, int h, double scale, FrameTime duration, double fps,
                                    const TitlePathFn& path, const TitleLayerFn& layer) {
    if (!titleIsStyled(g, t)) return {};
    return buildTitle(g, double(t), w, h, scale, duration, fps, path, layer).glyphs;
}

namespace {

// The scene's transform about its middle (the title's own animation in and out).
QTransform sceneTransform(const TitleScene& s) {
    QTransform m;
    m.translate(s.cx + s.dx, s.cy + s.dy);
    m.scale(s.sc, s.sc);
    m.translate(-s.cx, -s.cy);
    return m;
}

// Where a piece can draw on the frame (its fill, outline, shadow and blur, and a pixel or two for smoothing).
QRect pieceFootprint(const Piece& pc, const QTransform& m, double sh, double ow) {
    if (pc.path.isEmpty()) return {};
    const double o = std::max(ow, pc.outline) + 1, sc = std::sqrt(std::abs(m.determinant()));
    QRectF r = pc.path.boundingRect().adjusted(-o + std::min(0.0, sh), -o + std::min(0.0, sh), o + std::max(0.0, sh), o + std::max(0.0, sh));
    const double b = pc.blur > 0.05 ? 3 * pc.blur * std::max(1e-3, sc) + 2 : 0.0;
    return m.mapRect(r).adjusted(-b - 2, -b - 2, b + 2, b + 2).toAlignedRect();
}

bool samePiece(const Piece& p, const Piece& q) {
    return p.opacity == q.opacity && p.fill == q.fill && p.outlineColor == q.outlineColor && p.outline == q.outline && p.blur == q.blur &&
           p.sub == q.sub && p.styled == q.styled && p.path == q.path;
}

// What paintScene reads from the title itself, beside its scene. (Add to it whatever paintScene comes to read: a still
// title is drawn again only when one of these or its scene changes.)
constexpr const char* kPainted[] = {"opacity", "shadow", "shadow_opacity", "outline", "color.r", "color.g", "color.b", "sub_color.r",
                                    "sub_color.g", "sub_color.b", "outline_color.r", "outline_color.g", "outline_color.b", "box_color.r",
                                    "box_color.g", "box_color.b", "bar_color.r", "bar_color.g", "bar_color.b"};
using PaintedValues = std::array<double, std::size(kPainted)>;

// A title's picture as last drawn: only the part of the frame it reaches.
struct DrawnTitle {
    TitleScene scene;
    PaintedValues values{};
    int w = 0, h = 0;
    double scale = 0;
    QImage picture;
    QRect at;  // where the picture sits on the frame (empty: nothing was drawn)
};

// Exactly the same outline (QPainterPath's own comparison lets small differences by, and a slow move is made of them).
bool sameOutline(const QPainterPath& a, const QPainterPath& b) {
    const int n = a.elementCount();
    if (n != b.elementCount() || a.fillRule() != b.fillRule()) return false;
    for (int i = 0; i < n; ++i) {
        const QPainterPath::Element p = a.elementAt(i), q = b.elementAt(i);
        if (p.x != q.x || p.y != q.y || p.type != q.type) return false;
    }
    return true;
}

bool paintsTheSame(const TitleScene& a, const TitleScene& b) {
    auto numbers = [](const TitleScene& s) {
        return std::make_tuple(s.hidden, s.anyLines, s.barKind, s.cx, s.cy, s.dx, s.dy, s.sc, s.op, s.wipe, s.block.x(), s.block.y(), s.block.width(),
                               s.block.height(), s.barW, s.barGap, s.left, s.blockW, s.boxOp, s.pieces.size());
    };
    if (numbers(a) != numbers(b)) return false;
    for (size_t i = 0; i < a.pieces.size(); ++i) {
        const Piece &p = a.pieces[i], &q = b.pieces[i];
        if (p.opacity != q.opacity || p.sub != q.sub || p.styled != q.styled || p.fill != q.fill || p.outlineColor != q.outlineColor ||
            p.outline != q.outline || p.blur != q.blur || !sameOutline(p.path, q.path))
            return false;
    }
    return true;
}

// The titles drawn last, newest first: a title holds still for most of its length, and drawing it is slow beside
// putting it on the frame. Kept to a few and to a small part of memory.
class DrawnTitles {
public:
    std::shared_ptr<const DrawnTitle> find(const TitleScene& s, const PaintedValues& v, int w, int h, double scale) {
        std::lock_guard lock(m_);
        for (auto it = kept_.begin(); it != kept_.end(); ++it) {
            const DrawnTitle& d = **it;
            if (d.w != w || d.h != h || d.scale != scale || d.values != v || !paintsTheSame(d.scene, s)) continue;
            kept_.splice(kept_.begin(), kept_, it);
            return kept_.front();
        }
        return nullptr;
    }
    void keep(std::shared_ptr<const DrawnTitle> d) {
        std::lock_guard lock(m_);
        kept_.push_front(std::move(d));
        qsizetype bytes = 0;
        size_t n = 0;
        for (auto it = kept_.begin(); it != kept_.end(); ++n) {
            bytes += (*it)->picture.sizeInBytes();
            it = n > 0 && (n >= 12 || bytes > (qsizetype(96) << 20)) ? kept_.erase(it) : std::next(it);
        }
    }

private:
    std::mutex m_;
    std::list<std::shared_ptr<const DrawnTitle>> kept_;
};
DrawnTitles& drawnTitles() {
    static DrawnTitles all;
    return all;
}

// The part of a drawn picture that has anything on it.
QRect drawnPart(const QImage& qi) {
    const int w = qi.width(), h = qi.height();
    const uchar* bits = qi.constBits();
    const size_t stride = size_t(qi.bytesPerLine());
    std::vector<std::pair<int, int>> ends(size_t(h), {w, -1});
    parallelRows(h, [&](int y0, int y1) {
        const std::vector<uchar> clear(size_t(w) * 4, 0);
        for (int y = y0; y < y1; ++y) {
            const uchar* row = bits + size_t(y) * stride;
            if (std::memcmp(row, clear.data(), clear.size()) == 0) continue;
            auto empty = [&](int x) { return std::memcmp(row + size_t(x) * 4, clear.data(), 4) == 0; };
            int a = 0, b = w - 1;
            while (empty(a)) ++a;
            while (empty(b)) --b;
            ends[size_t(y)] = {a, b};
        }
    });
    QRect part;
    for (int y = 0; y < h; ++y)
        if (ends[size_t(y)].second >= 0) part |= QRect(QPoint(ends[size_t(y)].first, y), QPoint(ends[size_t(y)].second, y));
    return part;
}

// `picture` at `at` on an otherwise clear w x h frame, as floats.
Image onClearFrame(const QImage& picture, QRect at, int w, int h) {
    clearWideRegisters();  // (it has just been drawn)
    Image img(w, h, Image::Uninitialized{});
    const uchar* bits = picture.constBits();
    const size_t stride = size_t(picture.bytesPerLine());
    parallelRows(h, [&](int y0, int y1) {
        const float k = 1.0f / 255.0f;
        for (int y = y0; y < y1; ++y) {
            float* d = img.row(y);
            if (at.isEmpty() || y < at.top() || y > at.bottom()) {
                std::fill(d, d + size_t(w) * 4, 0.0f);
                continue;
            }
            const uchar* src = bits + size_t(y - at.top()) * stride;
            float* from = d + size_t(at.left()) * 4;
            const size_t n = size_t(at.width()) * 4;
            std::fill(d, from, 0.0f);
            for (size_t x = 0; x < n; ++x) from[x] = src[x] * k;
            std::fill(from + n, d + size_t(w) * 4, 0.0f);
        }
    });
    return img;
}

// A scene drawn within `area` of the w x h frame: its pieces, or those `keep` marks (then without its box or bar).
QImage paintScene(const Effect& g, double t, const TitleScene& s, int h, double scale, const std::vector<char>* keep, QRect area) {
    ++gTitlesPainted;
    QImage qi(area.size(), QImage::Format_RGBA8888_Premultiplied);
    qi.fill(Qt::transparent);
    {
        QPainter pa(&qi);
        pa.setRenderHint(QPainter::Antialiasing);
        pa.setRenderHint(QPainter::TextAntialiasing);
        auto col = [&](const char* base, double a) {
            std::string b(base);
            return QColor::fromRgbF(float(std::clamp(g.pAt(b + ".r", t), 0.0, 1.0)), float(std::clamp(g.pAt(b + ".g", t), 0.0, 1.0)),
                                    float(std::clamp(g.pAt(b + ".b", t), 0.0, 1.0)), float(std::clamp(a, 0.0, 1.0)));
        };
        auto withAlpha = [](QColor c, double a) {
            c.setAlphaF(float(std::clamp(a, 0.0, 1.0)));
            return c;
        };
        pa.setOpacity(std::clamp(g.pAt("opacity", t, 100) / 100.0 * s.op, 0.0, 1.0));
        pa.translate(-area.left(), -area.top());
        pa.translate(s.cx + s.dx, s.cy + s.dy);
        pa.scale(s.sc, s.sc);
        pa.translate(-s.cx, -s.cy);
        const QRectF& block = s.block;
        if (s.wipe < 1) {
            const double from = block.left() - s.barW - s.barGap;
            pa.setClipRect(QRectF(from, -h, (block.right() - from) * s.wipe, 3.0 * h));
        }
        if (!keep) {
            if (s.boxOp > 0 && s.anyLines) pa.fillRect(block, col("box_color", s.boxOp));
            if (s.barKind == 1) pa.fillRect(QRectF(block.left() - s.barGap - s.barW, block.top(), s.barW, block.height()), col("bar_color", 1.0));
            if (s.barKind == 2) pa.fillRect(QRectF(s.left, block.bottom() + s.barW, s.blockW, s.barW), col("bar_color", 1.0));
        }
        const double sh = g.pAt("shadow", t, 4) * scale;
        const double shOp = g.pAt("shadow_opacity", t, 50) / 100.0;
        const double ow = g.pAt("outline", t) * scale;
        // A styled title's pieces: blurred ones on their own first; the rest merged where they look alike (so joined
        // scripts draw without seams), then drawn as a plain title's are.
        std::vector<Piece> merged;
        for (size_t i = 0; i < s.pieces.size(); ++i) {
            const Piece& pc = s.pieces[i];
            if (keep && !(*keep)[i]) continue;
            if (!pc.styled) {
                merged.push_back(pc);
                continue;
            }
            if (pc.blur > 0.05) {
                drawBlurred(pa, pc, sh, shOp, std::max(ow, pc.outline), area.width(), area.height());
                continue;
            }
            if (!merged.empty() && merged.back().styled && merged.back().fill == pc.fill && merged.back().outline == pc.outline &&
                merged.back().outlineColor == pc.outlineColor && merged.back().opacity == pc.opacity) {
                merged.back().path.addPath(pc.path);
            } else {
                merged.push_back(pc);
                merged.back().path.setFillRule(Qt::WindingFill);
            }
        }
        if (sh > 0 && shOp > 0)
            for (const Piece& pc : merged) pa.fillPath(pc.path.translated(sh, sh), QColor::fromRgbF(0, 0, 0, float(shOp * pc.opacity)));
        for (const Piece& pc : merged) {
            if (pc.styled) {
                if (pc.outline > 0)
                    pa.strokePath(pc.path, QPen(withAlpha(pc.outlineColor, pc.opacity), pc.outline * 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            } else if (ow > 0) {
                pa.strokePath(pc.path, QPen(col("outline_color", pc.opacity), ow * 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            }
        }
        for (const Piece& pc : merged)
            pa.fillPath(pc.path, pc.styled ? withAlpha(pc.fill, pc.opacity) : col(pc.sub ? "sub_color" : "color", pc.opacity));
    }
    return qi;
}

// A whole scene's picture on the w x h frame, as last drawn where that is the same.
std::shared_ptr<const DrawnTitle> drawnScene(const Effect& g, double t, const TitleScene& s, int w, int h, double scale) {
    PaintedValues values;
    for (size_t i = 0; i < values.size(); ++i) values[i] = g.pAt(kPainted[i], t, 1e300);  // (not set: a value no title has)
    if (const std::shared_ptr<const DrawnTitle> was = drawnTitles().find(s, values, w, h, scale)) return was;
    auto now = std::make_shared<DrawnTitle>();
    now->scene = s, now->values = values, now->w = w, now->h = h, now->scale = scale;
    now->scene.glyphs.clear();  // (not drawn from)
    const QRect frame(0, 0, w, h);
    now->picture = paintScene(g, t, s, h, scale, nullptr, frame);
    now->at = drawnPart(now->picture);
    // (only the part it reaches is kept, unless that is most of the frame)
    if (qint64(now->at.width()) * now->at.height() < qint64(w) * h / 2) now->picture = now->at.isEmpty() ? QImage() : now->picture.copy(now->at);
    else now->at = frame;
    drawnTitles().keep(now);
    return now;
}

Image drawScene(const Effect& g, double t, const TitleScene& s, int w, int h, double scale, const std::vector<char>* keep, QRect area) {
    area = area.intersected(QRect(0, 0, w, h));
    if (area.isEmpty() || s.hidden) return Image(std::max(0, area.width()), std::max(0, area.height()));
    if (keep || area != QRect(0, 0, w, h)) return onClearFrame(paintScene(g, t, s, h, scale, keep, area), QRect(QPoint(0, 0), area.size()), area.width(), area.height());
    const std::shared_ptr<const DrawnTitle> drawn = drawnScene(g, t, s, w, h, scale);
    return onClearFrame(drawn->picture, drawn->at, w, h);
}

// How long a letter is seen through the shutter, in frames (0: no motion blur).
double shutterFrames(const Effect& g, FrameTime t) {
    if (g.p("letter_blur", t) <= 0.5 || motionBlurOff()) return 0;
    return std::clamp(g.p("letter_shutter", t, 180), 0.0, 720.0) / 360.0;
}

}  // namespace

long titleLayoutsMade() { return gTitleLayouts.load(); }
long titlesPainted() { return gTitlesPainted.load(); }
long svgBentPoints() { return gSvgBent.load(); }

Image renderTitle(const Effect& g, FrameTime t, int w, int h, double scale, FrameTime duration, double fps, const TitlePathFn& path,
                  const TitleLayerFn& layer) {
    const double shutter = shutterFrames(g, t);
    const int n = std::clamp(int(std::lround(g.p("letter_samples", t, 16))), 2, 64);
    if (shutter <= 0) return renderTitleAt(g, double(t), w, h, scale, duration, fps, path, layer);
    // (the frame's text laid out once for all its times: see FrameLayouts)
    FrameLayouts layouts;
    struct Scope {
        FrameLayouts* was;
        explicit Scope(FrameLayouts* now) : was(tFrameLayouts) { tFrameLayouts = now; }
        ~Scope() { tFrameLayouts = was; }
    } scope(&layouts);
    // The times through the shutter, centred on the frame; a title that draws the same at the first, middle and last
    // of them is drawn once.
    std::vector<double> times;
    for (int i = 0; i < n; ++i) times.push_back(double(t) + ((i + 0.5) / n - 0.5) * shutter);
    std::vector<TitleScene> scenes(times.size());
    scenes.front() = buildTitle(g, times.front(), w, h, scale, duration, fps, path, layer);
    scenes.back() = buildTitle(g, times.back(), w, h, scale, duration, fps, path, layer);
    {
        const TitleScene now = buildTitle(g, double(t), w, h, scale, duration, fps, path, layer);
        if (sameScene(scenes.front(), scenes.back()) && sameScene(scenes.front(), now)) return drawScene(g, double(t), now, w, h, scale, nullptr, QRect(0, 0, w, h));
    }
    for (size_t k = 1; k + 1 < times.size(); ++k) scenes[k] = buildTitle(g, times[k], w, h, scale, duration, fps, path, layer);
    // The letters that draw the same at every time are drawn once, and the frame is drawn again at every time only
    // over the part of it the moving ones reach, with whatever else reaches that part. (Outside it every time draws
    // the same pixels, and inside it each time draws them as the whole title would, so the average is unchanged.)
    // Not with a box or bar behind the text, when the title as a whole moves, fades or changes colour, or its
    // letters come and go.
    const TitleScene& s0 = scenes.front();
    bool split = !s0.hidden && s0.boxOp <= 0 && s0.barKind == 0;
    for (const TitleScene& sc : scenes)
        split = split && !sc.hidden && sc.pieces.size() == s0.pieces.size() && sc.cx == s0.cx && sc.cy == s0.cy && sc.dx == s0.dx &&
                sc.dy == s0.dy && sc.sc == s0.sc && sc.op == s0.op && sc.wipe == s0.wipe && sc.block == s0.block && sc.boxOp == s0.boxOp &&
                sc.barKind == s0.barKind;
    // (what drawScene reads from the title at each time)
    static const char* const kDrawn[] = {"opacity", "shadow", "shadow_opacity", "outline", "color.r", "color.g", "color.b", "sub_color.r",
                                         "sub_color.g", "sub_color.b", "outline_color.r", "outline_color.g", "outline_color.b"};
    for (const char* key : kDrawn)
        for (size_t k = 1; split && k < times.size(); ++k) split = g.pAt(key, times[k], -1) == g.pAt(key, times[0], -1);
    std::vector<char> moving(s0.pieces.size(), 0);
    std::vector<QRect> reach(s0.pieces.size());
    QRect area;  // where the moving letters reach
    if (split) {
        const double sh = g.pAt("shadow", times[0], 4) * scale, ow = g.pAt("outline", times[0]) * scale;
        const QTransform m = sceneTransform(s0);
        for (size_t i = 0; i < s0.pieces.size(); ++i)
            for (const TitleScene& sc : scenes) {
                reach[i] |= pieceFootprint(sc.pieces[i], m, sh, ow);
                if (!samePiece(sc.pieces[i], s0.pieces[i])) moving[i] = 1;
            }
        for (size_t i = 0; i < moving.size(); ++i)
            if (moving[i]) area |= reach[i];
        area = area.intersected(QRect(0, 0, w, h));
        split = std::count(moving.begin(), moving.end(), 0) > 0;
    }
    if (!split) {
        Image sum(w, h);
        for (size_t k = 0; k < scenes.size(); ++k) {
            const Image one = drawScene(g, times[k], scenes[k], w, h, scale, nullptr, QRect(0, 0, w, h));
            for (size_t i = 0; i < sum.px.size(); ++i) sum.px[i] += one.px[i];
        }
        const float k = 1.0f / float(n);
        for (float& v : sum.px) v *= k;
        return sum;
    }
    // The still letters once, over only as much of the frame as they reach.
    std::vector<char> still(moving.size()), near(moving.size());
    QRect stillArea;
    for (size_t i = 0; i < moving.size(); ++i) {
        still[i] = !moving[i];
        near[i] = moving[i] || reach[i].intersects(area);
        if (still[i]) stillArea |= reach[i];
    }
    Image out(w, h);
    auto lay = [&](const Image& part, QRect at, float k, bool add) {
        for (int y = 0; y < at.height(); ++y) {
            float* d = out.row(at.top() + y) + size_t(at.left()) * 4;
            const float* src = part.px.data() + size_t(y) * size_t(at.width()) * 4;
            for (int x = 0; x < at.width() * 4; ++x) d[x] = (add ? d[x] : 0.0f) + src[x] * k;
        }
    };
    stillArea = stillArea.intersected(QRect(0, 0, w, h));
    if (!stillArea.isEmpty()) lay(drawScene(g, times.front(), s0, w, h, scale, &still, stillArea), stillArea, 1.0f, false);
    if (area.isEmpty()) return out;
    // Drawn over all of any blurred letter reaching that part (its blur needs the whole of it), kept only there.
    QRect drawn = area;
    for (size_t i = 0; i < near.size(); ++i)
        if (near[i] && s0.pieces[i].styled && s0.pieces[i].blur > 0.05) drawn |= reach[i];
    drawn = drawn.intersected(QRect(0, 0, w, h));
    Image sum(area.width(), area.height());
    for (size_t k = 0; k < scenes.size(); ++k) {
        const Image one = drawScene(g, times[k], scenes[k], w, h, scale, &near, drawn);
        for (int y = 0; y < area.height(); ++y) {
            const float* src = one.row(area.top() - drawn.top() + y) + size_t(area.left() - drawn.left()) * 4;
            float* d = sum.row(y);
            for (int x = 0; x < area.width() * 4; ++x) d[x] += src[x];
        }
    }
    lay(sum, area, 1.0f / float(n), false);
    return out;
}

Image renderTitleAt(const Effect& g, double t, int w, int h, double scale, FrameTime duration, double fps, const TitlePathFn& path,
                    const TitleLayerFn& layer) {
    const TitleScene s = buildTitle(g, t, w, h, scale, duration, fps, path, layer);
    if (s.hidden) return Image(w, h);
    return drawScene(g, t, s, w, h, scale, nullptr, QRect(0, 0, w, h));
}

bool renderTitlePart(const Effect& g, FrameTime t, int w, int h, double scale, FrameTime duration, double fps, const TitlePathFn& path,
                     const TitleLayerFn& layer, PlacedPicture& out) {
    if (shutterFrames(g, t) > 0) return false;
    out = {};
    const TitleScene s = buildTitle(g, double(t), w, h, scale, duration, fps, path, layer);
    if (s.hidden || w <= 0 || h <= 0) return true;
    const std::shared_ptr<const DrawnTitle> drawn = drawnScene(g, double(t), s, w, h, scale);
    if (drawn->at.isEmpty()) return true;
    out.x = drawn->at.x(), out.y = drawn->at.y();
    out.picture = onClearFrame(drawn->picture, QRect(QPoint(0, 0), drawn->at.size()), drawn->at.width(), drawn->at.height());
    return true;
}

std::vector<TitleCharOutline> titleCharOutlines(const Effect& g, double t, double px, double defaultSize, double lineSpacing,
                                                const QString& defaultText, int& letters, int& solids, int& words, int& nLines) {
    const std::vector<TextRun> runs = parseTextRuns(g.s("runs"));
    const QString text = QString::fromStdString(g.s("text", defaultText.toStdString()));
    const std::vector<CharStyle> styles = charStyles(g, double(t), px, defaultSize, text, runs);
    const std::vector<LineLayout> lines = layoutText(text.split('\n'), styles, g, double(t), px, defaultSize);
    double blockW = 0;
    for (const LineLayout& l : lines) blockW = std::max(blockW, l.width);
    const int align = int(std::lround(g.pAt("align", t, 1)));
    std::vector<TitleCharOutline> out;
    letters = solids = words = 0;
    nLines = int(lines.size());
    double y = 0;
    for (size_t i = 0; i < lines.size(); ++i) {
        const LineLayout& l = lines[i];
        const double x = align == 0 ? 0 : align == 2 ? blockW - l.width : (blockW - l.width) / 2;
        bool inWord = false;
        for (const Cluster& c : l.clusters) {
            TitleCharOutline o;
            o.path = c.path.translated(x, y + l.ascent);
            o.path.setFillRule(Qt::WindingFill);
            o.letter = letters++;
            o.line = int(i);
            if (!c.space) {
                o.solid = solids++;
                if (!inWord) ++words;
                o.word = words - 1;
            }
            inWord = !c.space;
            out.push_back(std::move(o));
        }
        y += l.height * lineSpacing;
    }
    return out;
}

QPainterPath styledTextOutline(const Effect& g, double t, double px, double defaultSize, double lineSpacing) {
    const std::vector<TextRun> runs = parseTextRuns(g.s("runs"));
    if (runs.empty()) return {};
    const QString text = QString::fromStdString(g.s("text", "3D Title"));
    const std::vector<CharStyle> styles = charStyles(g, t, px, defaultSize, text, runs);
    if (styles == charStyles(g, t, px, defaultSize, text, {})) return {};
    const std::vector<LineLayout> lines = layoutText(text.split('\n'), styles, g, t, px, defaultSize);
    double blockW = 0;
    for (const LineLayout& l : lines) blockW = std::max(blockW, l.width);
    const int align = int(std::lround(g.pAt("align", t, 1)));
    QPainterPath out;
    out.setFillRule(Qt::WindingFill);
    double y = 0;
    for (size_t i = 0; i < lines.size(); ++i) {
        const LineLayout& l = lines[i];
        const double x = align == 0 ? 0 : align == 2 ? blockW - l.width : (blockW - l.width) / 2;
        for (const Cluster& c : l.clusters) out.addPath(c.path.translated(x, y + l.ascent));
        y += l.height * lineSpacing;
    }
    return out;
}

}  // namespace montage
