#include "Theme.h"

#include <QApplication>
#include <QFontDatabase>
#include <QHash>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPolygonF>
#include <QProxyStyle>
#include <QStyleFactory>
#include <QStyleOption>
#include <QSettings>
#include <QWidget>
#include <algorithm>
#include <cmath>
#include <iterator>

#include "Settings.h"
#include "core/MediaLog.h"
#include "core/Preferences.h"

namespace montage::theme {

namespace {
struct Colours {
    QColor window, panel, panelAlt, border, text, textDim, accent, playhead, inOut, snap, videoClip, audioClip,
        generatorClip, compoundClip, disabledClip, selection, transition, meterGreen, meterYellow, meterRed, base, hover,
        checked, separator;
};
// The dark theme, and the high-contrast one: black grounds, white text, yellow for focus and selection, clips dark
// enough for their white names (7:1 or more).
const Colours kDark{{0x1c, 0x1d, 0x21}, {0x24, 0x26, 0x2b}, {0x2c, 0x2f, 0x35}, {0x3a, 0x3d, 0x44}, {0xdc, 0xde, 0xe3},
                    {0x9a, 0xa0, 0xaa}, {0x3d, 0x8b, 0xff}, {0xff, 0x4d, 0x4d}, {0x3d, 0x8b, 0xff, 50}, {0xff, 0xd0, 0x40},
                    {0x3f, 0x6f, 0xb5}, {0x3c, 0x9a, 0x6e}, {0x8a, 0x5c, 0xc9}, {0xc9, 0x7c, 0x3a}, {0x55, 0x58, 0x5e},
                    {0xff, 0xff, 0xff}, {0xff, 0xff, 0xff, 70}, {0x3c, 0xc8, 0x6e}, {0xf0, 0xc8, 0x3c}, {0xf0, 0x46, 0x46},
                    {0x18, 0x19, 0x1c}, {0x33, 0x36, 0x3d}, {0x2a, 0x4a, 0x7a}, {0x16, 0x17, 0x1a}};
const Colours kHighContrast{{0x00, 0x00, 0x00}, {0x0a, 0x0a, 0x0a}, {0x1a, 0x1a, 0x1a}, {0xc8, 0xc8, 0xc8},
                            {0xff, 0xff, 0xff}, {0xe6, 0xe6, 0xe6}, {0xff, 0xd4, 0x00}, {0xff, 0x5a, 0x5a},
                            {0xff, 0xd4, 0x00, 70}, {0x00, 0xe5, 0xff}, {0x00, 0x40, 0x99}, {0x00, 0x66, 0x3a},
                            {0x5a, 0x2a, 0x99}, {0x7a, 0x3f, 0x00}, {0x33, 0x33, 0x33}, {0xff, 0xff, 0x00},
                            {0xff, 0xff, 0xff, 110}, {0x30, 0xff, 0x70}, {0xff, 0xe0, 0x30}, {0xff, 0x50, 0x50},
                            {0x00, 0x00, 0x00}, {0x2a, 0x2a, 0x2a}, {0x4d, 0x40, 0x00}, {0xc8, 0xc8, 0xc8}};
bool gHighContrast = false;
double gTextScale = 1;
double gBasePointSize = 0;  // the application font's own size, before scaling

const Colours& current() { return gHighContrast ? kHighContrast : kDark; }


// Colours for core/MediaLog.h's label names, in the same order.
const QColor kLabelColors[] = {
    QColor(),                  QColor(0x8a, 0x5c, 0xc9), QColor(0x5b, 0x6e, 0xd8), QColor(0x2a, 0x9d, 0x8f),
    QColor(0xb2, 0x8d, 0xd8), QColor(0x2f, 0x8f, 0xc9), QColor(0x3d, 0x8a, 0x48), QColor(0xd1, 0x5f, 0x8c),
    QColor(0xe0, 0x93, 0x3c), QColor(0xd8, 0xc2, 0x3a), QColor(0xa8, 0x8a, 0x64), QColor(0xc8, 0x46, 0x46),
};
static_assert(std::size(kLabelColors) == 12);
}  // namespace

QColor labelColor(int index) {
    if (index <= 0 || index >= labelCount()) return QColor();
    return kLabelColors[index];
}

int labelCount() { return std::min(montage::labelCount(), int(std::size(kLabelColors))); }

const char* labelName(int index) { return index <= 0 || index >= labelCount() ? "Default" : montage::labelName(index); }

void setHighContrast(bool on) {
    gHighContrast = on;
    const Colours& c = current();
    kWindow = c.window, kPanel = c.panel, kPanelAlt = c.panelAlt, kBorder = c.border, kText = c.text, kTextDim = c.textDim;
    kAccent = c.accent, kPlayhead = c.playhead, kInOut = c.inOut, kSnap = c.snap, kVideoClip = c.videoClip;
    kAudioClip = c.audioClip, kGeneratorClip = c.generatorClip, kCompoundClip = c.compoundClip, kDisabledClip = c.disabledClip;
    kSelection = c.selection, kTransition = c.transition, kMeterGreen = c.meterGreen, kMeterYellow = c.meterYellow;
    kMeterRed = c.meterRed;
}

bool highContrast() { return gHighContrast; }

void setTextScale(double scale) { gTextScale = std::clamp(scale, 1.0, 2.0); }

double textScale() { return gTextScale; }

void loadSettings() {
    setHighContrast(prefs::toggle(QStringLiteral("ui/highContrast")));
    setTextScale(prefs::number(QStringLiteral("ui/textScale")));
}

void saveSettings() {
    prefs::set(QStringLiteral("ui/highContrast"), gHighContrast);
    prefs::set(QStringLiteral("ui/textScale"), gTextScale);
}

double contrastRatio(const QColor& a, const QColor& b) {
    auto luminance = [](const QColor& c) {
        auto lin = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
        return 0.2126 * lin(c.redF()) + 0.7152 * lin(c.greenF()) + 0.0722 * lin(c.blueF());
    };
    const double la = luminance(a), lb = luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

QFont monoFont(int pointSize) {
    QFont f = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    f.setPointSizeF(pointSize * gTextScale);
    return f;
}

namespace {
// An icon drawn in a square of 16.
void draw(QPainter& p, const QString& name, const QColor& color) {
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    auto tri = [&](double x0, double x1, double y0, double y1, bool right) {
        QPainterPath path;
        if (right) {
            path.moveTo(x0, y0);
            path.lineTo(x1, (y0 + y1) / 2);
            path.lineTo(x0, y1);
        } else {
            path.moveTo(x1, y0);
            path.lineTo(x0, (y0 + y1) / 2);
            path.lineTo(x1, y1);
        }
        path.closeSubpath();
        p.drawPath(path);
    };
    if (name == "play") tri(4, 13, 2.5, 13.5, true);
    else if (name == "pause") {
        p.drawRect(QRectF(4, 3, 3, 10));
        p.drawRect(QRectF(9, 3, 3, 10));
    } else if (name == "step-back") {
        p.drawRect(QRectF(3, 3.5, 2, 9));
        tri(6, 13, 3.5, 12.5, false);
    } else if (name == "step-forward") {
        tri(3, 10, 3.5, 12.5, true);
        p.drawRect(QRectF(11, 3.5, 2, 9));
    } else if (name == "to-in" || name == "to-out") {
        bool in = name == "to-in";
        p.setPen(QPen(color, 1.6));
        p.setBrush(Qt::NoBrush);
        double bx = in ? 4 : 12;
        p.drawLine(QPointF(bx, 3), QPointF(bx, 13));
        p.drawLine(QPointF(bx, 3), QPointF(bx + (in ? 2.5 : -2.5), 3));
        p.drawLine(QPointF(bx, 13), QPointF(bx + (in ? 2.5 : -2.5), 13));
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        if (in) tri(7, 13, 4.5, 11.5, false);
        else tri(3, 9, 4.5, 11.5, true);
    } else if (name == "mark-in" || name == "mark-out") {
        bool in = name == "mark-in";
        p.setPen(QPen(color, 1.8));
        double bx = in ? 6 : 10;
        p.drawLine(QPointF(bx, 2.5), QPointF(bx, 13.5));
        p.drawLine(QPointF(bx, 2.5), QPointF(bx + (in ? 4 : -4), 2.5));
        p.drawLine(QPointF(bx, 13.5), QPointF(bx + (in ? 4 : -4), 13.5));
    } else if (name == "peaking") {
        // A focus frame's corners round a crisp mark.
        p.setPen(QPen(color, 1.4));
        p.setBrush(Qt::NoBrush);
        for (int corner = 0; corner < 4; ++corner) {
            const double x = corner % 2 ? 13.5 : 2.5, y = corner / 2 ? 13.5 : 2.5, dx = corner % 2 ? -3.5 : 3.5, dy = corner / 2 ? -3.5 : 3.5;
            p.drawLine(QPointF(x, y), QPointF(x + dx, y));
            p.drawLine(QPointF(x, y), QPointF(x, y + dy));
        }
        p.drawLine(QPointF(5.5, 10.5), QPointF(8, 5.5));
        p.drawLine(QPointF(8, 5.5), QPointF(10.5, 10.5));
    } else if (name == "save") {
        p.setPen(QPen(color, 1.4));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(QRectF(2.5, 2.5, 11, 11), 1.5, 1.5);
        p.drawRect(QRectF(5, 2.5, 6, 3.5));
        p.drawRect(QRectF(4.5, 8.5, 7, 5));
    } else if (name == "still") {
        // A camera: one frame taken as a picture.
        QPainterPath body;
        body.setFillRule(Qt::OddEvenFill);
        body.moveTo(1.5, 5.2);
        body.lineTo(4.6, 5.2);
        body.lineTo(5.8, 3.2);
        body.lineTo(10.2, 3.2);
        body.lineTo(11.4, 5.2);
        body.lineTo(14.5, 5.2);
        body.lineTo(14.5, 13);
        body.lineTo(1.5, 13);
        body.closeSubpath();
        body.addEllipse(QPointF(8, 8.9), 2.9, 2.9);
        p.setPen(QPen(color, 0.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(body);
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(8, 8.9), 1.3, 1.3);
    } else if (name == "folder") {
        p.setBrush(kTextDim);
        QPainterPath path;
        path.moveTo(1.5, 4);
        path.lineTo(1.5, 13);
        path.lineTo(14.5, 13);
        path.lineTo(14.5, 5);
        path.lineTo(7.5, 5);
        path.lineTo(6, 3);
        path.lineTo(2.5, 3);
        path.closeSubpath();
        p.drawPath(path);
    } else if (name == "home") {
        p.setBrush(kTextDim);
        QPainterPath path;
        path.moveTo(8, 2);
        path.lineTo(15, 8.5);
        path.lineTo(13, 8.5);
        path.lineTo(13, 14);
        path.lineTo(9.5, 14);
        path.lineTo(9.5, 10);
        path.lineTo(6.5, 10);
        path.lineTo(6.5, 14);
        path.lineTo(3, 14);
        path.lineTo(3, 8.5);
        path.lineTo(1, 8.5);
        path.closeSubpath();
        p.drawPath(path);
    } else if (name == "stop") {
        p.drawRect(QRectF(3.5, 3.5, 9, 9));
    } else if (name == "play-back") {
        tri(3, 12, 2.5, 13.5, false);
    } else if (name == "rewind") {
        tri(1.5, 8, 3.5, 12.5, false);
        tri(8, 14.5, 3.5, 12.5, false);
    } else if (name == "fast-forward") {
        tri(1.5, 8, 3.5, 12.5, true);
        tri(8, 14.5, 3.5, 12.5, true);
    } else if (name == "previous") {
        tri(5, 10, 4, 12, false);
    } else if (name == "next") {
        tri(6, 11, 4, 12, true);
    } else if (name == "up") {
        p.drawPolygon(QPolygonF({{3, 11.5}, {8, 4.5}, {13, 11.5}}));
    } else if (name == "down") {
        p.drawPolygon(QPolygonF({{3, 4.5}, {8, 11.5}, {13, 4.5}}));
    } else if (name == "remove") {
        p.setPen(QPen(color, 1.8, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(4, 4), QPointF(12, 12));
        p.drawLine(QPointF(12, 4), QPointF(4, 12));
    } else if (name == "reset") {
        // Three quarters of a turn back, its arrow at the end.
        p.setPen(QPen(color, 1.5));
        p.setBrush(Qt::NoBrush);
        p.drawArc(QRectF(3.2, 3.4, 9.6, 9.6), 140 * 16, 290 * 16);
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawPolygon(QPolygonF({{2.0, 2.4}, {2.4, 7.4}, {6.9, 5.4}}));
    } else if (name == "stopwatch") {
        p.setPen(QPen(color, 1.4));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(QPointF(8, 9), 5, 5);
        p.drawLine(QPointF(8, 9), QPointF(8, 5.8));
        p.drawLine(QPointF(8, 9), QPointF(10.2, 9));
        p.drawLine(QPointF(6.4, 1.9), QPointF(9.6, 1.9));
        p.drawLine(QPointF(8, 1.9), QPointF(8, 4));
    } else if (name == "key" || name == "no-key") {
        if (name == "no-key") p.setBrush(Qt::NoBrush);
        p.setPen(QPen(color, 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPolygon(QPolygonF({{8, 3.2}, {12.8, 8}, {8, 12.8}, {3.2, 8}}));
    } else if (name == "eye") {
        QPainterPath lids;
        lids.moveTo(1.5, 8);
        lids.quadTo(8, 0.8, 14.5, 8);
        lids.quadTo(8, 15.2, 1.5, 8);
        p.setPen(QPen(color, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawPath(lids);
        p.setBrush(color);
        p.drawEllipse(QPointF(8, 8), 1.7, 1.7);
    } else if (name == "sound") {
        // A quaver.
        p.drawEllipse(QRectF(3.5, 9.6, 5, 3.8));
        p.drawRect(QRectF(7.3, 2.5, 1.2, 9));
        p.setPen(QPen(color, 1.4, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(8.2, 3.2), QPointF(12, 6.8));
    } else if (name == "view-icons") {
        for (int i = 0; i < 4; ++i) p.drawRect(QRectF(i % 2 ? 9 : 2.5, i / 2 ? 9 : 2.5, 4.5, 4.5));
    } else if (name == "view-list") {
        for (int i = 0; i < 3; ++i) p.drawRect(QRectF(2.5, 3.2 + i * 4, 11, 1.8));
    } else if (name == "view-board") {
        // Cards put down anywhere.
        p.drawRect(QRectF(1.5, 2.5, 5.5, 4));
        p.drawRect(QRectF(9, 4.5, 5.5, 4));
        p.drawRect(QRectF(4, 9.5, 5.5, 4));
    }
}
}  // namespace

QIcon icon(const char* name) {
    // (A row of the Inspector asks for several each time it is laid out: each is drawn once for a colour.)
    // Never taken down: pictures may not outlive the application.
    static auto& drawn = *new QHash<QPair<QByteArray, QRgb>, QIcon>;
    QIcon& result = drawn[{name, kText.rgba()}];
    if (!result.isNull()) return result;
    for (int size : {16, 32, 48}) {
        QPixmap pm(size, size);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        paintIcon(p, QRectF(0, 0, size, size), name, kText);
        p.end();
        result.addPixmap(pm);
    }
    return result;
}

void paintIcon(QPainter& p, const QRectF& in, const char* name, const QColor& color) {
    const double side = std::min(in.width(), in.height());
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    p.translate(in.center().x() - side / 2, in.center().y() - side / 2);
    p.scale(side / 16, side / 16);
    draw(p, QString::fromLatin1(name), color);
    p.restore();
}

namespace {
// Fusion, with tab names never shortened to "Tra…": a crowded dock shows scroll arrows instead; check boxes and radio
// buttons whose outlines show on dark panels (Fusion's own are drawn darker than the panel, so an empty one is not seen);
// and the folder and transport icons in the interface's own drawing.
class Style : public QProxyStyle {
public:
    Style() : QProxyStyle(QStyleFactory::create("Fusion")) {}
    int styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget, QStyleHintReturn* ret) const override {
        if (hint == SH_TabBar_ElideMode) return Qt::ElideNone;
        return QProxyStyle::styleHint(hint, option, widget, ret);
    }
    QIcon standardIcon(StandardPixmap which, const QStyleOption* option, const QWidget* widget) const override {
        switch (which) {
            case SP_DirIcon:
            case SP_DirClosedIcon:
            case SP_DirOpenIcon: return icon("folder");
            case SP_DirHomeIcon: return icon("home");
            case SP_MediaPlay: return icon("play");
            case SP_MediaPause: return icon("pause");
            case SP_MediaStop: return icon("stop");
            default: return QProxyStyle::standardIcon(which, option, widget);
        }
    }
    void drawPrimitive(PrimitiveElement element, const QStyleOption* o, QPainter* p, const QWidget* widget) const override {
        const bool box = element == PE_IndicatorCheckBox || element == PE_IndicatorItemViewItemCheck;
        if (!box && element != PE_IndicatorRadioButton) return QProxyStyle::drawPrimitive(element, o, p, widget);
        const bool on = o->state & State_On, partly = o->state & State_NoChange;
        const Colours& c = current();
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        if (!(o->state & State_Enabled)) p->setOpacity(p->opacity() * 0.45);
        const double side = std::min(o->rect.width(), o->rect.height()) - 1;
        const QRectF r(o->rect.center().x() + 0.5 - side / 2, o->rect.center().y() + 0.5 - side / 2, side, side);
        const bool lit = on || (partly && box);
        p->setPen(QPen(lit || (o->state & (State_HasFocus | State_MouseOver)) ? kAccent : kTextDim, gHighContrast ? 1.6 : 1.1));
        p->setBrush(lit ? kAccent : c.base);
        if (box) p->drawRoundedRect(r, 2.5, 2.5);
        else p->drawEllipse(r);
        const QColor mark = gHighContrast ? QColor(Qt::black) : QColor(Qt::white);
        const double s = side;
        if (!box && on) {
            p->setPen(Qt::NoPen);
            p->setBrush(mark);
            p->drawEllipse(r.center(), s * 0.2, s * 0.2);
        } else if (box && partly) {
            p->setPen(QPen(mark, s * 0.15, Qt::SolidLine, Qt::RoundCap));
            p->drawLine(QPointF(r.left() + s * 0.28, r.center().y()), QPointF(r.right() - s * 0.28, r.center().y()));
        } else if (box && on) {
            p->setPen(QPen(mark, s * 0.15, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            const QPointF tick[] = {{r.left() + s * 0.24, r.top() + s * 0.53}, {r.left() + s * 0.43, r.top() + s * 0.72}, {r.left() + s * 0.77, r.top() + s * 0.31}};
            p->drawPolyline(tick, 3);
        }
        p->restore();
    }
};
}  // namespace

void apply(QApplication& app) {
    // (Once: with a style sheet set the application's style is a wrapper round it, so it cannot be asked.)
    static bool styled = false;
    if (!styled) {
        app.setStyle(new Style);
        styled = true;
    }
    const Colours& c = current();
    QPalette p;
    p.setColor(QPalette::Window, kWindow);
    p.setColor(QPalette::WindowText, kText);
    p.setColor(QPalette::Base, c.base);
    p.setColor(QPalette::AlternateBase, kPanel);
    p.setColor(QPalette::ToolTipBase, kPanelAlt);
    p.setColor(QPalette::ToolTipText, kText);
    p.setColor(QPalette::Text, kText);
    p.setColor(QPalette::Button, kPanelAlt);
    p.setColor(QPalette::ButtonText, kText);
    p.setColor(QPalette::BrightText, Qt::white);
    p.setColor(QPalette::Highlight, kAccent);
    p.setColor(QPalette::HighlightedText, gHighContrast ? QColor(Qt::black) : QColor(Qt::white));
    p.setColor(QPalette::Link, kAccent);
    p.setColor(QPalette::PlaceholderText, kTextDim);
    p.setColor(QPalette::Disabled, QPalette::Text, kTextDim);
    p.setColor(QPalette::Disabled, QPalette::ButtonText, kTextDim);
    p.setColor(QPalette::Disabled, QPalette::WindowText, kTextDim);
    app.setPalette(p);
    QFont font = app.font();
    if (gBasePointSize <= 0) gBasePointSize = font.pointSizeF() > 0 ? font.pointSizeF() : 9;
    font.setPointSizeF(gBasePointSize * gTextScale);
    app.setFont(font);
    // (The focused field's border is the accent, and in high contrast twice as thick: where the keyboard is shows.)
    const QString focusWidth = gHighContrast ? QStringLiteral("2px") : QStringLiteral("1px");
    QString sheet = QStringLiteral(R"(
        QMainWindow::separator { background: @sep; width: 4px; height: 4px; }
        QDockWidget { titlebar-close-icon: none; color: @text; }
        QDockWidget::title { background: @panel; padding: 4px 8px; border-bottom: 1px solid @sep; }
        QTabBar::tab { background: @panel; color: @dim; padding: 5px 12px; border: none; }
        QTabBar::tab:selected { background: @alt; color: @text; border-bottom: 2px solid @accent; }
        QToolBar { background: @panel; border: none; spacing: 2px; padding: 2px; }
        QToolButton { border: 1px solid transparent; border-radius: 3px; padding: 3px; }
        QToolButton:hover { background: @hover; }
        QToolButton:checked { background: @checked; border-color: @accent; }
        QToolButton:focus { border: @focus solid @accent; }
        QToolButton[popupMode="1"] { padding-right: 15px; }
        QToolButton[popupMode="1"][layoutDirection="1"] { padding-right: 3px; padding-left: 15px; }
        QToolButton::menu-button { width: 13px; border: none; border-radius: 3px; }
        QToolButton::menu-button:hover { background: @checked; }
        QToolButton::menu-arrow { image: url(:/montage/theme/down.png); width: 8px; height: 8px; }
        QToolButton::menu-arrow:disabled { image: url(:/montage/theme/down-off.png); }
        QToolButton[popupMode="2"][text] { padding-right: 13px; }
        QToolButton[popupMode="2"][layoutDirection="1"][text] { padding-right: 3px; padding-left: 13px; }
        QToolButton::menu-indicator { image: url(:/montage/theme/down.png); width: 8px; height: 8px;
            subcontrol-origin: border; subcontrol-position: center right; right: 2px; }
        QToolButton::menu-indicator:disabled { image: url(:/montage/theme/down-off.png); }
        QStatusBar { background: @panel; color: @dim; }
        QGroupBox { border: 1px solid @border; border-radius: 4px; margin-top: 10px; padding-top: 6px; }
        QGroupBox::title { subcontrol-origin: margin; left: 8px; padding: 0 4px; color: @text; }
        QScrollArea { border: none; }
        QLineEdit, QSpinBox, QDoubleSpinBox, QComboBox, QPlainTextEdit {
            background: @base; border: 1px solid @border; border-radius: 3px; padding: 2px 4px; }
        QLineEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus, QComboBox:focus, QPlainTextEdit:focus { border: @focus solid @accent; }
        QSpinBox::up-arrow, QDoubleSpinBox::up-arrow { image: url(:/montage/theme/up.png); width: 8px; height: 8px; }
        QSpinBox::down-arrow, QDoubleSpinBox::down-arrow { image: url(:/montage/theme/down.png); width: 8px; height: 8px; }
        QSpinBox::up-arrow:disabled, QSpinBox::up-arrow:off, QDoubleSpinBox::up-arrow:disabled, QDoubleSpinBox::up-arrow:off {
            image: url(:/montage/theme/up-off.png); }
        QSpinBox::down-arrow:disabled, QSpinBox::down-arrow:off, QDoubleSpinBox::down-arrow:disabled, QDoubleSpinBox::down-arrow:off {
            image: url(:/montage/theme/down-off.png); }
        QSlider::groove:horizontal { height: 4px; background: @border; border-radius: 2px; }
        QSlider::handle:horizontal { width: 10px; margin: -5px 0; background: @text; border-radius: 5px; }
        QMenu { background: @panel; border: 1px solid @border; }
        QMenu::item:selected { background: @checked; }
        QWidget#firstRun { background: @panel; border: 1px solid @border; border-radius: 6px; }
        QListWidget#startRecent, QListWidget#startTemplates {
            background: @base; border: 1px solid @border; border-radius: 6px; padding: 4px; outline: none; }
        QListWidget#startRecent::item, QListWidget#startTemplates::item {
            padding: 6px 8px; border-radius: 4px; }
        QListWidget#startRecent::item:hover, QListWidget#startTemplates::item:hover { background: @hover; }
        QListWidget#startRecent::item:selected, QListWidget#startTemplates::item:selected {
            background: @checked; color: @text; border: 1px solid @accent; }
        QPushButton#startSample {
            background: @ctaBg; color: @ctaFg; border: 1px solid @accent; border-radius: 4px;
            padding: 6px 14px; font-weight: 600; }
        QPushButton#startSample:hover { background: @checked; }
        QPushButton#startOpen, QPushButton#startEmpty {
            background: @alt; color: @text; border: 1px solid @border; border-radius: 4px; padding: 6px 12px; }
        QPushButton#startOpen:hover, QPushButton#startEmpty:hover { background: @hover; }
        QListView#simpleMedia {
            background: @base; border: 1px solid @border; border-radius: 6px; padding: 6px; outline: none; }
        QListView#simpleMedia::item { padding: 6px; border-radius: 5px; }
        QListView#simpleMedia::item:hover { background: @hover; }
        QListView#simpleMedia::item:selected {
            background: @checked; color: @text; border: 1px solid @accent; }
        QLabel#simpleMediaEmpty {
            background: @panel; color: @dim; border: 1px dashed @border; border-radius: 6px; padding: 14px; }
        QPushButton#simpleAdd {
            background: @ctaBg; color: @ctaFg; border: 1px solid @accent; border-radius: 4px;
            padding: 6px 12px; font-weight: 600; }
        QPushButton#simpleAdd:hover { background: @checked; }
        QPushButton#simpleStarter {
            background: @alt; color: @text; border: 1px solid @border; border-radius: 4px; padding: 6px 12px; }
        QPushButton#simpleStarter:hover { background: @hover; }
        QWidget#simpleStoryRow, QWidget#simpleClipSettings {
            background: @panel; border: 1px solid @border; border-radius: 6px; }
        QLabel#simpleTime { color: @text; padding: 0 4px; }
    )");
    const QColor ctaBg = gHighContrast ? kAccent : QColor(0x24, 0x52, 0x9b);
    const QColor ctaFg = gHighContrast ? QColor(Qt::black) : QColor(Qt::white);
    const std::pair<const char*, QColor> names[] = {{"@sep", c.separator}, {"@text", kText},   {"@dim", kTextDim},
                                                    {"@panel", kPanel},    {"@alt", kPanelAlt}, {"@accent", kAccent},
                                                    {"@hover", c.hover},   {"@checked", c.checked}, {"@border", kBorder},
                                                    {"@base", c.base},     {"@ctaBg", ctaBg},  {"@ctaFg", ctaFg}};
    for (const auto& [name, colour] : names) sheet.replace(QLatin1String(name), colour.name());
    sheet.replace(QLatin1String("@focus"), focusWidth);
    app.setStyleSheet(sheet);
    for (QWidget* w : QApplication::allWidgets()) w->update();
}

}  // namespace montage::theme
