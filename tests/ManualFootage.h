// Montage tests — the footage in the manual's pictures: eight places by the sea, painted here (no camera, no person, no
// maker's mark), each filmed by moving over its painting, with waves, wind and a slow tune made from sums of sines; and
// a short film cut from them, with a title, grades, a mix, captions and markers. Everything comes out of numbers in this
// file, the same each time, so nobody holds a right in it.
#pragma once

#include <QColor>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>
#include <algorithm>
#include <cmath>
#include <functional>
#include <random>
#include <string>
#include <vector>

#include "core/Captions.h"
#include "core/EditOps.h"
#include "core/Effects.h"
#include "core/Model.h"
#include "media/Decoder.h"
#include "render/Exporter.h"

namespace montage::testing {

namespace paint {

constexpr int kW = 2304, kH = 1296;

// Smooth noise along a line, -1 to 1: ridges, clouds, the edge of a wood.
class Noise {
public:
    explicit Noise(unsigned seed) : rng_(seed) {
        for (double& v : at_) v = double(rng_() % 20001) / 10000.0 - 1;
    }
    double operator()(double x) const {
        const double f = std::floor(x), t = x - f, s = t * t * (3 - 2 * t);
        const size_t i = size_t(int64_t(f) & 255);
        return at_[i] * (1 - s) + at_[(i + 1) & 255] * s;
    }
    double rough(double x, int octaves) const {
        double v = 0, a = 1, n = 0;
        for (int o = 0; o < octaves; ++o, x = x * 2.03 + 17.3, a *= 0.5) v += (*this)(x) * a, n += a;
        return v / n;
    }

private:
    std::mt19937 rng_;
    double at_[256];
};

inline QColor mix(const QColor& a, const QColor& b, double t) {
    return QColor::fromRgbF(float(a.redF() + (b.redF() - a.redF()) * t), float(a.greenF() + (b.greenF() - a.greenF()) * t),
                            float(a.blueF() + (b.blueF() - a.blueF()) * t));
}

inline void sky(QPainter& p, const std::vector<std::pair<double, QColor>>& stops, double bottom = kH) {
    QLinearGradient g(0, 0, 0, bottom);
    for (const auto& [at, c] : stops) g.setColorAt(at, c);
    p.fillRect(QRectF(0, 0, kW, bottom), g);
}

inline void glow(QPainter& p, QPointF c, double r, QColor colour, double strength) {
    QRadialGradient g(c, r);
    colour.setAlphaF(float(strength));
    g.setColorAt(0, colour);
    colour.setAlphaF(float(strength * 0.35));
    g.setColorAt(0.35, colour);
    colour.setAlphaF(0);
    g.setColorAt(1, colour);
    p.setPen(Qt::NoPen);
    p.setBrush(g);
    p.drawEllipse(c, r, r);
}

inline void ridge(QPainter& p, const Noise& n, double base, double height, double width, double from, const QColor& top, const QColor& bottom, int octaves = 5) {
    QPainterPath path(QPointF(0, kH));
    for (int x = 0; x <= kW; x += 3) path.lineTo(x, base - height * (0.5 + 0.5 * n.rough(from + x / width, octaves)));
    path.lineTo(kW, kH);
    path.closeSubpath();
    QLinearGradient g(0, base - height, 0, std::min<double>(kH, base + height));
    g.setColorAt(0, top);
    g.setColorAt(1, bottom);
    p.setPen(Qt::NoPen);
    p.setBrush(g);
    p.drawPath(path);
}

inline void clouds(QPainter& p, unsigned seed, double y, double spread, const QColor& c, int count, double alpha) {
    std::mt19937 rng(seed);
    auto r = [&] { return double(rng() % 10000) / 10000; };
    for (int i = 0; i < count; ++i) {
        const double x = r() * kW * 1.1 - kW * 0.05, cy = y + (r() - 0.5) * spread, w = 160 + r() * 420;
        for (int k = 0; k < 14; ++k) {
            const double dx = (r() - 0.5) * w, dy = -(r()) * w * 0.12 * (1 - std::fabs(dx) / w);
            const double size = w * (0.10 + 0.13 * r());
            QRadialGradient g(QPointF(x + dx, cy + dy), size);
            QColor in = c;
            in.setAlphaF(float(alpha * (0.35 + 0.3 * r())));
            g.setColorAt(0, in);
            in.setAlphaF(0);
            g.setColorAt(1, in);
            p.setBrush(g);
            p.setPen(Qt::NoPen);
            p.drawEllipse(QPointF(x + dx, cy + dy), size, size * 0.55);
        }
    }
}

// Water from `y` down: the sky's colours the other way up, with glints that grow towards us.
inline void sea(QPainter& p, unsigned seed, double y, const QColor& far, const QColor& near, const QColor& glint, double sunX, double sunny) {
    QLinearGradient g(0, y, 0, kH);
    g.setColorAt(0, far);
    g.setColorAt(1, near);
    p.fillRect(QRectF(0, y, kW, kH - y), g);
    std::mt19937 rng(seed);
    auto r = [&] { return double(rng() % 10000) / 10000; };
    for (int i = 0; i < 2600; ++i) {
        const double d = std::pow(r(), 1.7), wy = y + d * (kH - y), x = r() * kW;
        const double size = 6 + d * 110;
        const double lit = std::exp(-std::pow((x - sunX) / (90 + d * 330), 2)) * sunny;
        QColor c = mix(mix(far, near, d), glint, std::min(1.0, 0.18 * r() + lit));
        c.setAlphaF(float(0.25 + 0.55 * std::min(1.0, lit + 0.3 * r())));
        p.setPen(QPen(c, 1 + d * 4.5, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(x, wy), QPointF(x + size * (0.4 + r()), wy));
    }
}

inline void finish(QImage& img, unsigned seed) {
    // A little grain and darker corners, so it reads as filmed.
    std::mt19937 rng(seed);
    for (int y = 0; y < img.height(); ++y) {
        QRgb* l = reinterpret_cast<QRgb*>(img.scanLine(y));
        for (int x = 0; x < img.width(); ++x) {
            const double dx = double(x) / img.width() - 0.5, dy = double(y) / img.height() - 0.5;
            const double v = 1 - 0.55 * (dx * dx + dy * dy);
            const int n = int(rng() % 9) - 4;
            l[x] = qRgb(std::clamp(int(qRed(l[x]) * v) + n, 0, 255), std::clamp(int(qGreen(l[x]) * v) + n, 0, 255), std::clamp(int(qBlue(l[x]) * v) + n, 0, 255));
        }
    }
}

inline void dawn(QPainter& p) {
    sky(p, {{0, QColor(52, 74, 122)}, {0.35, QColor(148, 122, 150)}, {0.62, QColor(243, 168, 122)}, {0.8, QColor(255, 214, 150)}});
    glow(p, {1500, 760}, 900, QColor(255, 220, 150), 0.75);
    glow(p, {1500, 760}, 120, QColor(255, 250, 225), 1);
    clouds(p, 11, 360, 260, QColor(255, 190, 170), 16, 0.5);
    const QColor haze(243, 178, 140);
    const double base[] = {860, 940, 1030, 1130, 1240};
    for (int i = 0; i < 5; ++i) {
        const QColor c = mix(haze, QColor(28, 40, 58), 0.28 + i * 0.17);
        ridge(p, Noise(unsigned(20 + i)), base[i], 330 - i * 28, 420 - i * 40, i * 31.0, c, mix(c, haze, 0.55 - i * 0.1));
    }
}

inline void tree(QPainter& p, double x, double y, double h, const QColor& c) {
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    for (int k = 0; k < 6; ++k) {
        const double top = y - h + k * h * 0.15, w = h * (0.07 + 0.045 * k);
        p.drawPolygon(QPolygonF({{x, top}, {x - w, top + h * 0.26}, {x + w, top + h * 0.26}}));
    }
    p.drawRect(QRectF(x - h * 0.02, y - h * 0.12, h * 0.04, h * 0.14));
}

inline void lighthouse(QPainter& p) {
    sky(p, {{0, QColor(70, 128, 184)}, {0.55, QColor(166, 205, 226)}, {1, QColor(236, 232, 214)}}, 830);
    clouds(p, 5, 330, 330, QColor(255, 255, 255), 20, 0.75);
    sea(p, 6, 820, QColor(88, 142, 168), QColor(18, 62, 92), QColor(240, 248, 250), 500, 0.35);
    // the headland
    QPainterPath land(QPointF(kW, kH));
    const Noise n(8);
    for (int x = kW; x >= 1050; x -= 4) {
        const double u = double(x - 1050) / (kW - 1050);
        land.lineTo(x, 1010 - 270 * std::pow(u, 0.45) - 26 * n.rough(x / 70.0, 4));
    }
    land.lineTo(1010, 1100);
    land.lineTo(1100, kH);
    land.closeSubpath();
    QLinearGradient g(0, 700, 0, kH);
    g.setColorAt(0, QColor(112, 144, 74));
    g.setColorAt(0.22, QColor(92, 112, 66));
    g.setColorAt(0.36, QColor(132, 114, 92));
    g.setColorAt(1, QColor(58, 52, 50));
    p.setPen(Qt::NoPen);
    p.setBrush(g);
    p.drawPath(land);
    std::mt19937 rng(9);
    for (int i = 0; i < 500; ++i) {
        const double x = 1080 + double(rng() % 1224), y = 960 + double(rng() % 336);
        p.setPen(QPen(QColor(30, 26, 26, 60), 3));
        p.drawLine(QPointF(x, y), QPointF(x + 8 - double(rng() % 16), y + 20 + double(rng() % 50)));
    }
    // the tower
    const double x = 1660, foot = 830, top = 360;
    for (int i = 0; i < 5; ++i) {
        const double y0 = foot - (foot - top) * i / 5, y1 = foot - (foot - top) * (i + 1) / 5, w0 = 62 - 5.2 * i, w1 = 62 - 5.2 * (i + 1);
        QLinearGradient t(x - w0, 0, x + w0, 0);
        const QColor c = i % 2 ? QColor(196, 58, 46) : QColor(246, 242, 234);
        t.setColorAt(0, c.lighter(104));
        t.setColorAt(0.55, c);
        t.setColorAt(1, c.darker(165));
        p.setPen(Qt::NoPen);
        p.setBrush(t);
        p.drawPolygon(QPolygonF({{x - w0, y0}, {x + w0, y0}, {x + w1, y1}, {x - w1, y1}}));
    }
    p.setBrush(QColor(44, 44, 50));
    p.drawRect(QRectF(x - 52, top - 12, 104, 14));
    p.setBrush(QColor(255, 232, 160));
    p.drawRect(QRectF(x - 28, top - 66, 56, 54));
    p.setBrush(QColor(170, 46, 40));
    p.drawPolygon(QPolygonF({{x - 40, top - 66}, {x + 40, top - 66}, {x, top - 116}}));
    glow(p, {x, top - 40}, 240, QColor(255, 236, 170), 0.55);
    // the keeper's house
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(236, 230, 218));
    p.drawRect(QRectF(1790, 712, 190, 92));
    p.setBrush(QColor(128, 62, 50));
    p.drawPolygon(QPolygonF({{1772, 714}, {1998, 714}, {1950, 656}, {1820, 656}}));
    p.setBrush(QColor(62, 84, 104));
    for (int i = 0; i < 3; ++i) p.drawRect(QRectF(1812 + i * 56, 736, 26, 30));
}

inline void harbour(QPainter& p) {
    sky(p, {{0, QColor(104, 150, 196)}, {0.6, QColor(222, 214, 206)}, {1, QColor(250, 214, 176)}}, 800);
    clouds(p, 15, 210, 200, QColor(255, 244, 232), 14, 0.6);
    ridge(p, Noise(31), 700, 220, 500, 3, QColor(126, 146, 140), QColor(170, 176, 164));
    sea(p, 16, 790, QColor(150, 158, 160), QColor(34, 66, 84), QColor(255, 236, 210), 1500, 0.25);
    const QColor walls[] = {{214, 96, 72}, {238, 200, 110}, {112, 160, 168}, {240, 232, 216}, {198, 120, 132}, {126, 158, 104}, {232, 156, 88}};
    std::mt19937 rng(33);
    double x = -20;
    for (int i = 0; x < kW; ++i) {
        const double w = 118 + double(rng() % 80), h = 190 + double(rng() % 150);
        const QColor c = walls[(size_t(i) * 3 + rng() % 2) % 7];
        QLinearGradient g(x, 0, x + w, 0);
        g.setColorAt(0, c.darker(118));
        g.setColorAt(0.2, c);
        g.setColorAt(1, c.lighter(106));
        p.setPen(Qt::NoPen);
        p.setBrush(g);
        p.drawRect(QRectF(x, 790 - h, w, h));
        p.setBrush(QColor(108, 60, 48).lighter(90 + int(rng() % 30)));
        p.drawPolygon(QPolygonF({{x - 6, 790 - h}, {x + w + 6, 790 - h}, {x + w / 2, 790 - h - 62}}));
        for (double wy = 790 - h + 26; wy < 740; wy += 62)
            for (double wx = x + 20; wx < x + w - 30; wx += 44) {
                p.setBrush(rng() % 4 == 0 ? QColor(255, 224, 150) : QColor(66, 84, 98));
                p.drawRect(QRectF(wx, wy, 22, 32));
            }
        // its colours in the water
        for (int k = 0; k < 26; ++k) {
            QColor r = c.darker(120);
            r.setAlpha(90 - k * 3);
            p.setBrush(r);
            p.drawRect(QRectF(x + 10 * std::sin(k * 1.7 + i), 794 + k * h * 0.036, w, h * 0.022));
        }
        x += w + 2;
    }
    p.setBrush(QColor(92, 84, 78));
    p.drawRect(QRectF(0, 780, kW, 16));
    auto boat = [&](double bx, double by, double s, const QColor& hull) {
        p.setPen(QPen(QColor(58, 46, 40), 5 * s));
        p.drawLine(QPointF(bx, by), QPointF(bx, by - 300 * s));
        p.setPen(QPen(QColor(70, 60, 54, 190), 1.6 * s));
        p.drawLine(QPointF(bx, by - 300 * s), QPointF(bx - 130 * s, by));
        p.drawLine(QPointF(bx, by - 300 * s), QPointF(bx + 130 * s, by));
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(244, 240, 230));
        p.drawRect(QRectF(bx - 50 * s, by - 52 * s, 92 * s, 40 * s));
        p.setBrush(QColor(60, 80, 96));
        for (int k = 0; k < 3; ++k) p.drawRect(QRectF(bx - 42 * s + k * 28 * s, by - 44 * s, 18 * s, 16 * s));
        QPainterPath h(QPointF(bx - 150 * s, by - 14 * s));
        h.lineTo(bx + 160 * s, by - 26 * s);
        h.quadTo(bx + 130 * s, by + 46 * s, bx + 90 * s, by + 48 * s);
        h.lineTo(bx - 110 * s, by + 48 * s);
        h.closeSubpath();
        p.setBrush(hull);
        p.drawPath(h);
        p.setBrush(QColor(255, 255, 255, 200));
        p.drawRect(QRectF(bx - 140 * s, by - 8 * s, 280 * s, 6 * s));
        for (int k = 0; k < 12; ++k) {
            QColor r = hull.darker(130);
            r.setAlpha(110 - k * 8);
            p.setBrush(r);
            p.drawRect(QRectF(bx - 120 * s + 14 * std::sin(k * 1.3), by + 52 * s + k * 9 * s, 230 * s, 5 * s));
        }
    };
    boat(520, 930, 1.0, QColor(36, 92, 134));
    boat(1130, 890, 0.72, QColor(176, 60, 48));
    boat(1720, 1010, 1.35, QColor(40, 110, 92));
}

inline void forest(QPainter& p) {
    sky(p, {{0, QColor(196, 218, 150)}, {0.5, QColor(226, 236, 186)}, {1, QColor(96, 128, 70)}});
    glow(p, {1380, 250}, 1000, QColor(255, 252, 214), 0.85);
    std::mt19937 rng(41);
    for (int layer = 0; layer < 6; ++layer) {
        const double t = layer / 5.0;
        const QColor c = mix(QColor(150, 178, 112), QColor(26, 36, 26), t);
        const int trees = 26 - layer * 3;
        for (int i = 0; i < trees; ++i) {
            const double x = double(rng() % (kW + 200)) - 100, w = 14 + layer * 13 + double(rng() % 12);
            QLinearGradient g(x, 0, x + w, 0);
            g.setColorAt(0, c.darker(125));
            g.setColorAt(0.6, c);
            g.setColorAt(1, mix(c, QColor(236, 240, 190), 0.25));
            p.setPen(Qt::NoPen);
            p.setBrush(g);
            const double lean = double(rng() % 40) - 20, ground = 880 + layer * 78;
            p.drawPolygon(QPolygonF({{x - w * 0.25, ground}, {x + w * 1.25, ground}, {x + w * 0.8 + lean, -10}, {x + w * 0.2 + lean, -10}}));
        }
        for (int i = 0; i < 260; ++i) {  // leaves
            QColor l = mix(QColor(178, 206, 96), QColor(38, 66, 30), std::min(1.0, t * 0.9 + double(rng() % 20) / 100));
            l.setAlpha(110);
            p.setBrush(l);
            const double y = double(rng() % (460 - layer * 40)) - 40;
            p.drawEllipse(QPointF(double(rng() % kW), y), 20 + double(rng() % 46), 10 + double(rng() % 22));
        }
        ridge(p, Noise(unsigned(50 + layer)), 900 + layer * 80, 60, 130, layer * 9.0, mix(QColor(160, 188, 100), QColor(34, 50, 28), t),
              mix(QColor(120, 150, 80), QColor(22, 32, 20), t));
    }
    p.setCompositionMode(QPainter::CompositionMode_Screen);
    for (int i = 0; i < 7; ++i) {
        const double x = 700 + i * 170;
        QLinearGradient g(1380, 100, x - 200, kH);
        g.setColorAt(0, QColor(255, 250, 200, 110));
        g.setColorAt(1, QColor(255, 250, 200, 0));
        p.setBrush(g);
        p.drawPolygon(QPolygonF({{1340 + i * 12.0, 0}, {1372 + i * 12.0, 0}, {x - 60, double(kH)}, {x - 200, double(kH)}}));
    }
    p.setCompositionMode(QPainter::CompositionMode_SourceOver);
}

inline void city(QPainter& p) {
    sky(p, {{0, QColor(12, 16, 38)}, {0.55, QColor(48, 40, 82)}, {1, QColor(188, 100, 96)}}, 900);
    std::mt19937 rng(61);
    auto r = [&] { return double(rng() % 10000) / 10000; };
    for (int layer = 0; layer < 3; ++layer) {
        const QColor c = mix(QColor(70, 58, 98), QColor(12, 13, 26), layer * 0.5);
        for (double x = -30; x < kW;) {
            const double w = 70 + r() * 130, h = (300 + r() * 420) * (1 - layer * 0.17);
            p.setPen(Qt::NoPen);
            p.setBrush(c);
            p.drawRect(QRectF(x, 900 - h, w, h));
            if (r() > 0.7) p.drawRect(QRectF(x + w / 2 - 3, 900 - h - 70, 6, 70));
            for (double wy = 900 - h + 18; wy < 880; wy += 26)
                for (double wx = x + 10; wx < x + w - 14; wx += 22)
                    if (r() > 0.55) {
                        QColor l = r() > 0.25 ? QColor(255, 214, 140) : QColor(170, 210, 255);
                        l.setAlphaF(float((0.25 + 0.7 * r()) * (0.5 + layer * 0.25)));
                        p.setBrush(l);
                        p.drawRect(QRectF(wx, wy, 10, 14));
                    }
            x += w + r() * 14;
        }
    }
    // the river and its lights
    sea(p, 62, 900, QColor(60, 46, 80), QColor(10, 14, 32), QColor(255, 200, 130), 1200, 0.5);
    for (int i = 0; i < 90; ++i) {
        const double x = r() * kW;
        QColor l = r() > 0.3 ? QColor(255, 206, 130) : QColor(120, 190, 255);
        for (int k = 0; k < 22; ++k) {
            l.setAlphaF(float(0.34 * (1 - k / 22.0) * r()));
            p.setPen(QPen(l, 4));
            const double y = 906 + k * 15;
            p.drawLine(QPointF(x - 10 - k, y), QPointF(x + 10 + k, y));
        }
    }
    for (int i = 0; i < 15; ++i) glow(p, {60 + i * 156.0, 892}, 46, QColor(255, 210, 140), 0.9);
}

inline void viaduct(QPainter& p) {
    sky(p, {{0, QColor(96, 142, 190)}, {0.7, QColor(222, 222, 208)}, {1, QColor(240, 224, 190)}}, 900);
    clouds(p, 71, 250, 260, QColor(255, 252, 244), 16, 0.7);
    ridge(p, Noise(72), 760, 380, 560, 5, QColor(134, 154, 156), QColor(182, 186, 168));
    ridge(p, Noise(73), 880, 320, 430, 12, QColor(122, 142, 92), QColor(164, 168, 110));
    std::mt19937 rng(74);
    for (int i = 0; i < 130; ++i) tree(p, double(rng() % kW), 850 + double(rng() % 90), 46 + double(rng() % 40), QColor(64, 92, 58).lighter(90 + int(rng() % 40)));
    // arches
    const double deck = 640;
    QPainterPath stone;
    stone.setFillRule(Qt::OddEvenFill);
    stone.addRect(QRectF(-20, deck, kW + 40, 560));
    for (int i = 0; i < 9; ++i) {
        const double x = -90 + i * 280.0;
        QPainterPath a(QPointF(x + 34, 1300));
        a.lineTo(x + 34, deck + 170);
        a.arcTo(QRectF(x + 34, deck + 54, 212, 232), 180, -180);
        a.lineTo(x + 246, 1300);
        a.closeSubpath();
        stone.addPath(a);
    }
    QLinearGradient g(0, deck, 0, 1200);
    g.setColorAt(0, QColor(204, 180, 146));
    g.setColorAt(1, QColor(126, 104, 84));
    p.setPen(QPen(QColor(92, 74, 60), 3));
    p.setBrush(g);
    p.save();
    p.setClipRect(QRectF(0, 0, kW, 1190));
    p.drawPath(stone);
    p.restore();
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(168, 142, 112));
    p.drawRect(QRectF(0, deck - 18, kW, 24));
    // the train
    for (int i = 0; i < 5; ++i) {
        const double x = 560 + i * 262.0;
        QLinearGradient t(0, deck - 118, 0, deck - 18);
        t.setColorAt(0, i ? QColor(178, 52, 46) : QColor(44, 60, 70));
        t.setColorAt(1, i ? QColor(118, 28, 30) : QColor(20, 28, 34));
        p.setBrush(t);
        p.drawRoundedRect(QRectF(x, deck - 112, 250, 88), 12, 12);
        p.setBrush(QColor(246, 232, 190));
        for (int k = 0; k < (i ? 6 : 1); ++k) p.drawRoundedRect(QRectF(x + 18 + k * 38, deck - 92, 26, 28), 4, 4);
        p.setBrush(QColor(24, 24, 28));
        for (int k = 0; k < 4; ++k) p.drawEllipse(QPointF(x + 40 + k * 56, deck - 22), 13, 13);
    }
    p.setBrush(QColor(20, 28, 34));
    p.drawRect(QRectF(600, deck - 156, 28, 48));
    clouds(p, 75, deck - 210, 60, QColor(250, 250, 250), 5, 0.8);
    ridge(p, Noise(76), 1250, 200, 300, 2, QColor(92, 122, 62), QColor(44, 66, 38));
}

inline void stars(QPainter& p) {
    sky(p, {{0, QColor(8, 12, 34)}, {0.6, QColor(28, 46, 92)}, {1, QColor(92, 104, 140)}});
    std::mt19937 rng(81);
    auto r = [&] { return double(rng() % 10000) / 10000; };
    p.setCompositionMode(QPainter::CompositionMode_Screen);
    for (int i = 0; i < 260; ++i) {  // the galaxy
        const double t = r(), x = t * kW * 1.1, y = 900 - t * 900 + (r() + r() - 1) * 190;
        glow(p, {x, y}, 70 + r() * 150, r() > 0.4 ? QColor(120, 130, 210) : QColor(210, 140, 170), 0.10);
    }
    p.setCompositionMode(QPainter::CompositionMode_SourceOver);
    for (int i = 0; i < 2600; ++i) {
        const double s = std::pow(r(), 7) * 4.6 + 0.9;
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(255, 250 - int(r() * 40), 230, 90 + int(r() * 165)));
        p.drawEllipse(QPointF(r() * kW, r() * 1000), s, s);
    }
    ridge(p, Noise(82), 1040, 320, 500, 7, QColor(24, 34, 62), QColor(16, 24, 44));
    for (int i = 0; i < 70; ++i) tree(p, r() * kW, 1090 + r() * 40, 90 + r() * 110, QColor(8, 14, 26));
    ridge(p, Noise(83), 1180, 70, 300, 1, QColor(12, 18, 30), QColor(6, 8, 14));
    glow(p, {1010, 1080}, 420, QColor(255, 176, 90), 0.6);
    QLinearGradient t(0, 940, 0, 1130);
    t.setColorAt(0, QColor(255, 206, 120));
    t.setColorAt(1, QColor(214, 110, 46));
    p.setPen(QPen(QColor(120, 56, 26), 4));
    p.setBrush(t);
    p.drawPolygon(QPolygonF({{850, 1132}, {1010, 938}, {1180, 1132}}));
    p.setBrush(QColor(96, 40, 22));
    p.drawPolygon(QPolygonF({{985, 1132}, {1010, 990}, {1046, 1132}}));
}

inline void beach(QPainter& p) {
    sky(p, {{0, QColor(58, 140, 200)}, {0.7, QColor(170, 216, 232)}, {1, QColor(236, 240, 230)}}, 760);
    clouds(p, 91, 420, 240, QColor(255, 255, 255), 14, 0.8);
    sea(p, 92, 750, QColor(70, 160, 178), QColor(120, 200, 196), QColor(255, 255, 255), 900, 0.3);
    QPainterPath sand(QPointF(0, kH));
    const Noise n(93);
    for (int x = 0; x <= kW; x += 4) sand.lineTo(x, 990 + 60 * std::sin(x / 520.0) + 12 * n(x / 90.0));
    sand.lineTo(kW, kH);
    QLinearGradient g(0, 940, 0, kH);
    g.setColorAt(0, QColor(206, 178, 132));
    g.setColorAt(0.12, QColor(236, 212, 164));
    g.setColorAt(1, QColor(216, 184, 134));
    p.setPen(QPen(QColor(255, 255, 255, 220), 12));
    p.setBrush(g);
    p.drawPath(sand);
    // two kites on their lines
    auto kite = [&](QPointF c, double s, double turn, const QColor& a, const QColor& b, QPointF to) {
        QPainterPath line(c);
        line.quadTo(QPointF((c.x() + to.x()) / 2 + 90, (c.y() + to.y()) / 2 + 130), to);
        p.setPen(QPen(QColor(60, 60, 70, 170), 2));
        p.setBrush(Qt::NoBrush);
        p.drawPath(line);
        p.save();
        p.translate(c);
        p.rotate(turn);
        QPainterPath tail(QPointF(0, 130 * s));
        tail.cubicTo(-90 * s, 210 * s, 90 * s, 280 * s, -20 * s, 390 * s);
        p.setPen(QPen(b, 7 * s));
        p.drawPath(tail);
        p.setPen(QPen(QColor(50, 40, 40), 3));
        p.setBrush(a);
        p.drawPolygon(QPolygonF({{0, -120 * s}, {80 * s, -20 * s}, {0, 130 * s}}));
        p.setBrush(b);
        p.drawPolygon(QPolygonF({{0, -120 * s}, {-80 * s, -20 * s}, {0, 130 * s}}));
        p.restore();
    };
    kite({980, 330}, 1.35, 24, QColor(228, 62, 50), QColor(250, 196, 60), {420, 1080});
    kite({1700, 240}, 0.8, -18, QColor(48, 120, 200), QColor(244, 240, 232), {1980, 1040});
    // a parasol
    p.setPen(QPen(QColor(150, 120, 90), 10));
    p.drawLine(QPointF(1500, 1200), QPointF(1470, 990));
    for (int i = 0; i < 6; ++i) {
        p.setPen(Qt::NoPen);
        p.setBrush(i % 2 ? QColor(246, 242, 234) : QColor(224, 92, 66));
        p.drawPie(QRectF(1310, 900, 320, 230), (i * 30) * 16, 30 * 16);
    }
}

struct Place {
    const char* name;
    const char* seen;  // as Describe Shots would put it
    void (*draw)(QPainter&);
    // How the camera moves over it: where it looks at the start and the end (percent of the frame off the middle) and
    // how close.
    double fromX, fromY, fromScale, toX, toY, toScale;
};
inline const std::vector<Place>& places() {
    static const std::vector<Place> all = {
        {"Dawn over the hills", "sunrise over the hills", dawn, 0, -2, 104, 0, 3, 112},
        {"Lighthouse", "a lighthouse by the sea", lighthouse, 4, 0, 104, -6, 2, 116},
        {"Harbour", "boats in a harbour by the sea", harbour, 7, 0, 116, -7, 0, 116},
        {"Forest path", "a path through the forest", forest, 0, 0, 104, 0, 0, 124},
        {"City at night", "a city at night", city, -5, 0, 112, 5, 0, 112},
        {"Viaduct", "a train crossing the hills", viaduct, 6, 0, 114, -6, 0, 114},
        {"Camp under the stars", "a tent in the forest at night", stars, 0, 6, 114, 0, -5, 114},
        {"Kites on the beach", "kites over a beach by the sea", beach, 0, 4, 112, 0, -4, 112}};
    return all;
}

}  // namespace paint

// A sound file of `seconds`, 48 kHz stereo, 16 bits: `at(t, channel)` between -1 and 1.
inline bool writeSound(const QString& path, double seconds, const std::function<double(double, int)>& at) {
    const uint32_t rate = 48000, frames = uint32_t(seconds * rate), bytes = frames * 4;
    QByteArray b;
    b.reserve(int(bytes) + 44);
    auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) b.append(char(v >> (8 * i) & 255)); };
    auto u16 = [&](uint32_t v) { for (int i = 0; i < 2; ++i) b.append(char(v >> (8 * i) & 255)); };
    b.append("RIFF"), u32(36 + bytes), b.append("WAVEfmt "), u32(16), u16(1), u16(2), u32(rate), u32(rate * 4), u16(4), u16(16), b.append("data"), u32(bytes);
    for (uint32_t i = 0; i < frames; ++i)
        for (int c = 0; c < 2; ++c) u16(uint32_t(uint16_t(int16_t(std::lround(std::clamp(at(double(i) / rate, c), -1.0, 1.0) * 32000)))));
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(b) == b.size();
}

// The footage in `folder` and the film cut from it ("The Coast Road", 1920 x 1080 at 25 frames a second). `step` is told
// what is being made.
inline bool makeManualProject(const QString& folder, Project& p, std::string* error, const std::function<void(const QString&)>& step = {}) {
    constexpr double kPi = 3.14159265358979323846;
    auto say = [&](const QString& s) { if (step) step(s); };
    QDir().mkpath(folder);
    const QDir dir(folder);
    p = Project();
    p.name = "The Coast Road";
    p.sequences.push_back(makeSequence(p, "The Coast Road", 1920, 1080, Rational{25, 1}, 3, 4));
    p.activeSequence = p.sequences.back().id;
    p.bins = {"Shots", "Sound"};
    auto import = [&](const QString& path, const char* bin, const char* name) -> Id {
        MediaItem m;
        if (!probeMedia(path.toStdString(), m, error)) return 0;
        m.id = p.newId();
        m.bin = bin;
        if (name) m.name = name;
        p.media.push_back(m);
        return m.id;
    };
    constexpr int kShot = 150;
    std::vector<Id> shots;
    for (size_t i = 0; i < paint::places().size(); ++i) {
        const paint::Place& place = paint::places()[i];
        say(QString::fromLatin1(place.name));
        const QString still = dir.filePath(QStringLiteral("painting-%1.png").arg(i)), film = dir.filePath(QStringLiteral("%1.mp4").arg(QLatin1String(place.name)));
        QImage img(paint::kW, paint::kH, QImage::Format_RGB32);
        {
            QPainter painter(&img);
            painter.setRenderHint(QPainter::Antialiasing);
            place.draw(painter);
        }
        paint::finish(img, unsigned(100 + i));
        if (!img.save(still)) return false;
        Project one;
        one.sequences.push_back(makeSequence(one, "shot", 1280, 720, Rational{25, 1}, 1, 1));
        one.activeSequence = one.sequences.back().id;
        MediaItem m;
        if (!probeMedia(still.toStdString(), m, error)) return false;
        m.id = one.newId();
        one.media.push_back(m);
        Clip c = makeClip(one, m, TrackKind::Video, *one.active());
        c.duration = kShot;
        auto move = [&](const char* name, double from, double to) {
            c.motion.params[name].addKey(0, from, Interp::Linear);
            c.motion.params[name].addKey(kShot - 1, to, Interp::Linear);
        };
        move("scale", place.fromScale, place.toScale);
        move("pos_x", place.fromX * 12.8, place.toX * 12.8);
        move("pos_y", place.fromY * 7.2, place.toY * 7.2);
        edit::overwrite(one, *one.active(), {TrackKind::Video, 0}, c);
        ExportSettings s;
        s.path = film.toStdString();
        s.videoCodec = "libx264", s.crf = 16, s.preset = "veryfast", s.pixFmt = "yuv420p";
        s.audioCodec = "none";
        if (!exportSequence(one, *one.active(), s, {}, nullptr, error)) return false;
        const Id id = import(film, "Shots", place.name);
        if (!id) return false;
        p.media.back().shots = {{0, kShot / 25.0, place.seen}};
        shots.push_back(id);
    }
    say(QStringLiteral("Sound"));
    // Waves that come and go, a tune on four chords, and footsteps on gravel.
    std::vector<double> hiss(48000 * 2);
    {
        std::mt19937 rng(7);
        double low = 0;
        for (double& v : hiss) low += (double(rng() % 20001) / 10000 - 1 - low) * 0.12, v = low;
    }
    auto noise = [&](double t, int c) { return hiss[size_t(int64_t(t * 48000 + c * 9973)) % hiss.size()]; };
    if (!writeSound(dir.filePath("Waves.wav"), 44, [&](double t, int c) {
            const double swell = std::pow(0.5 + 0.5 * std::sin(2 * kPi * (t / 7.3 + 0.07 * c)), 2);
            return noise(t, c) * (0.22 + 0.9 * swell);
        }))
        return false;
    if (!writeSound(dir.filePath("Footsteps.wav"), 20, [&](double t, int c) {
            const double s = std::fmod(t, 0.62);
            return noise(t, c) * 1.6 * std::exp(-s * 26) * (0.7 + 0.3 * std::sin(std::floor(t / 0.62) * 2.1));
        }))
        return false;
    const double chords[4][4] = {{146.83, 220, 293.66, 369.99}, {123.47, 185, 246.94, 293.66}, {98, 196, 246.94, 392}, {110, 220, 277.18, 329.63}};
    if (!writeSound(dir.filePath("Coast Theme.wav"), 44, [&](double t, int c) {
            const int bar = int(t / 2.4);
            const double in = t - bar * 2.4;
            double v = 0;
            for (int k = 0; k < 4; ++k) v += 0.09 * std::sin(2 * kPi * chords[bar % 4][k] * t) * std::min(1.0, in * 6) * std::exp(-in * 0.35);
            for (int k = 0; k < 8; ++k) {  // plucked notes over them
                const double s = in - k * 0.3;
                if (s >= 0) v += 0.22 * std::sin(2 * kPi * chords[bar % 4][(k * 3 + bar) % 4] * 2 * t) * std::exp(-s * 5) * (((k + c) % 2) ? 1 : 0.6);
            }
            return v * std::min(1.0, t / 2) * std::min(1.0, (44 - t) / 3);
        }))
        return false;
    const Id waves = import(dir.filePath("Waves.wav"), "Sound", nullptr), steps = import(dir.filePath("Footsteps.wav"), "Sound", nullptr),
             tune = import(dir.filePath("Coast Theme.wav"), "Sound", nullptr);
    if (!waves || !steps || !tune) return false;

    // The film.
    Sequence& s = *p.active();
    const auto v = [](int i) { return TrackRef{TrackKind::Video, i}; };
    const auto a = [](int i) { return TrackRef{TrackKind::Audio, i}; };
    const struct { int shot, in, length; } cut[] = {{0, 10, 125}, {1, 20, 110}, {2, 25, 105}, {3, 10, 120}, {5, 20, 115}, {7, 15, 110}, {4, 20, 120}, {6, 5, 140}};
    FrameTime at = 0;
    std::vector<Id> clips;
    for (const auto& c : cut) {
        const edit::Result r = edit::placeMedia(p, s, shots[size_t(c.shot)], at, c.in, c.in + c.length, v(0), a(0), false);
        if (!r.ok || r.created.empty()) {
            if (error) *error = r.error.empty() ? "a shot was not placed" : r.error;
            return false;
        }
        clips.push_back(r.created.front());
        at += c.length;
    }
    edit::addTransition(p, s, clips[0], edit::Edge::Out, "cross_dissolve", 16);
    edit::addTransition(p, s, clips[3], edit::Edge::Out, "cross_dissolve", 20);
    edit::addTransition(p, s, clips[6], edit::Edge::Out, "cross_dissolve", 24);
    // Two cutaways over it, one small in a corner, and the title.
    edit::placeMedia(p, s, shots[7], 262, 40, 110, v(1), a(0), false);
    if (const edit::Result r = edit::placeMedia(p, s, shots[1], 600, 30, 100, v(1), a(0), false); r.ok && !r.created.empty())
        if (Clip* c = edit::clipById(s, r.created.front())) c->motion.params["scale"] = 32, c->motion.params["pos_x"] = 560, c->motion.params["pos_y"] = -300, c->effects.push_back(makeEffect(p, "drop_shadow"));
    Clip title = makeGeneratorClip(p, "title", 90);
    title.name = "The Coast Road";
    title.start = 18;
    title.generator.strings["text"] = "The Coast Road";
    title.generator.strings["font"] = "Oswald";
    title.generator.params["size"] = 150;
    title.generator.params["shadow"] = 6;
    title.motion.params["opacity"].addKey(0, 0);
    title.motion.params["opacity"].addKey(15, 100, Interp::Smooth);
    title.motion.params["opacity"].addKey(75, 100, Interp::Smooth);
    title.motion.params["opacity"].addKey(89, 0);
    edit::overwrite(p, s, v(2), title);
    // Grades: a warmer dawn, a cooler harbour, a lifted wood.
    auto grade = [&](size_t i, const std::vector<std::pair<const char*, double>>& set) {
        Clip* c = edit::clipById(s, clips[i]);
        Effect e = makeEffect(p, "color_correct");
        for (const auto& [name, value] : set) e.params[name] = value;
        c->effects.insert(c->effects.begin(), e);
    };
    grade(0, {{"temperature", 12}, {"contrast", 1.08}, {"saturation", 1.12}});
    grade(1, {{"temperature", 6}, {"contrast", 1.1}, {"saturation", 1.15}, {"gain_r", 1.06}, {"gain_b", 0.95}, {"lift_b", 0.02}});
    grade(2, {{"temperature", -6}, {"saturation", 0.94}});
    grade(3, {{"gamma", 0.05}, {"saturation", 1.1}});
    // The mix: waves under everything, steps in the wood, the tune faded in, music and effects on buses.
    edit::placeMedia(p, s, waves, 0, 0, double(std::min<FrameTime>(at, 44 * 25)), v(0), a(1), false);
    edit::placeMedia(p, s, steps, 340, 0, 230, v(0), a(2), false);
    edit::placeMedia(p, s, tune, 0, 0, double(std::min<FrameTime>(at, 44 * 25)), v(0), a(3), false);
    const char* names[] = {"Dialogue", "Atmosphere", "Effects", "Music"};
    const double faders[] = {0, -9, -5, -7};
    for (int i = 0; i < 4; ++i) s.audioTracks[size_t(i)].name = names[i], s.audioTracks[size_t(i)].volumeDb = faders[i];
    s.audioTracks[1].pan = -0.1;
    s.audioTracks[2].pan = 0.25;
    s.audioTracks[1].effects.push_back(makeEffect(p, "parametric_eq"));
    s.audioTracks[3].effects.push_back(makeEffect(p, "compressor"));
    // Captions, chapters and a note.
    CaptionTrack track;
    track.id = p.newId();
    track.name = "English";
    const struct { int from, to; const char* text; } said[] = {{20, 118, "The road leaves the hills before six."},
                                                              {130, 225, "Nobody has kept the light\nsince the winter."},
                                                              {240, 330, "By nine the boats are back,\nand the quay smells of salt."},
                                                              {345, 450, "There is a path through the wood\nthat the map does not show."},
                                                              {462, 560, "The slow train still runs, twice a day."},
                                                              {580, 680, "In the afternoon, a good wind."},
                                                              {700, 790, "And the lights come on across the water."},
                                                              {815, 920, "We will sleep outside tonight."}};
    for (const auto& c : said) {
        Caption cap;
        cap.start = c.from, cap.end = c.to, cap.text = c.text;
        track.captions.push_back(cap);
    }
    s.captionTracks.push_back(track);
    auto marker = [&](FrameTime t, const char* name, int colour, bool chapter) {
        Marker m;
        m.t = t, m.name = name, m.color = colour, m.chapter = chapter;
        s.markers.push_back(m);
    };
    marker(0, "Morning", 2, true);
    marker(340, "The wood", 2, true);
    marker(500, "Whistle here?", 1, false);
    marker(685, "Evening", 2, true);
    return true;
}

}  // namespace montage::testing
