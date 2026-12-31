#include "GradePanel.h"

#include <QApplication>
#include <QButtonGroup>
#include <QDateTime>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QSignalBlocker>
#include <QSlider>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "ColorWheel.h"
#include "CurveEditor.h"
#include "EditorState.h"
#include "FlowLayout.h"
#include "GradeTarget.h"
#include "Language.h"
#include "core/EditOps.h"
#include "core/GradeGraph.h"
#include "render/TrimPasses.h"

namespace montage {

namespace {

const char* const kChannels[4][3] = {{"master", "Y", ""}, {"red", "R", "#ff6b6b"}, {"green", "G", "#5fd17a"}, {"blue", "B", "#6aa5ff"}};
const char* const kLevel = "0,0 1,1";  // a curve that changes nothing

const ParamInfo* control(const std::string& name) {
    static const std::vector<ParamInfo> params = [] {
        const EffectInfo* info = findEffectInfo("color_correct");
        return info ? info->params : std::vector<ParamInfo>();
    }();
    for (const ParamInfo& p : params)
        if (p.name == name) return &p;
    return nullptr;
}

// A control's name in the interface's language, without its unit: "Exposure" of "Exposure (stops)".
QString shortLabel(const ParamInfo& p) { return language::engine(p.label).section(QStringLiteral(" ("), 0, 0); }

}  // namespace

GradePanel::GradePanel(EditorState* state, QWidget* parent) : QWidget(parent), state_(state) {
    // The wheels at the panel's full height; beside them (or under them, in a narrow panel) the shot and its buttons over
    // the sliders and the curves.
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(6, 2, 6, 2);
    controlsArea_ = new QWidget(this);
    auto* parts = new FlowLayout(controlsArea_, 10);
    parts->addFilling(wheelsPart(), 3);
    auto* beside = new QWidget(controlsArea_);
    auto* column = new QVBoxLayout(beside);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(2);
    auto* top = new QHBoxLayout;
    top->setSpacing(4);
    title_ = new QLabel(this);
    title_->setObjectName(QStringLiteral("gradeShot"));
    title_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);  // (cut short to the room there is)
    top->addWidget(title_, 1);
    auto button = [&](const char* name, const QString& text, const QString& tip, bool checkable) {
        auto* b = new QToolButton(this);
        b->setObjectName(QLatin1String(name));
        b->setText(text);
        b->setToolTip(tip);
        b->setCheckable(checkable);
        top->addWidget(b);
        return b;
    };
    bypass_ = button("gradeBypass", tr("Bypass"), tr("See the shot without what this panel does to it"), true);
    key_ = button("gradeKeyframe", tr("Keyframe"), tr("Changes add keyframes at the playhead (a control with keyframes always does)"), true);
    reset_ = button("gradeReset", tr("Reset"), tr("Put every control here back to where it changes nothing"), false);
    column->addLayout(top);
    auto* tools = new QWidget(beside);
    auto* row = new FlowLayout(tools, 10);
    QWidget *sliders = slidersPart(), *curves = curvesPart();
    row->addFilling(sliders, 4);
    row->addFilling(curves, 3);
    column->addWidget(tools, 1);
    // (room for the sliders and the curves side by side comes before larger wheels)
    parts->addFilling(beside, 7, sliders->minimumSizeHint().width() + 10 + curves->minimumSizeHint().width());
    v->addWidget(controlsArea_, 1);

    connect(bypass_, &QToolButton::clicked, this, &GradePanel::setBypassed);
    connect(reset_, &QToolButton::clicked, this, &GradePanel::reset);
    for (auto sig : {&EditorState::projectChanged, &EditorState::selectionChanged, &EditorState::sequenceSwitched, &EditorState::gradeNodeSelected})
        connect(state_, sig, this, &GradePanel::refresh);
    connect(state_, &EditorState::playheadChanged, this, &GradePanel::refresh);
    refresh();
}

// A slider and a box for a control of the Color Correct, each showing it and setting it.
void GradePanel::addControl(const std::string& name, QSlider* slider, QDoubleSpinBox* box) {
    const ParamInfo& p = *control(name);
    const QString label = language::engine(p.label), id = QString::fromStdString(name);
    const QString tip = tr("%1: double-click its name or the slider to put it back").arg(label);
    slider->setObjectName(QStringLiteral("gradeSlider_") + id);
    slider->setAccessibleName(label);
    slider->setToolTip(tip);
    slider->setRange(0, 1000);
    slider->setMinimumWidth(32);
    slider->installEventFilter(this);
    slider->setProperty("gradeControl", id);
    box->setObjectName(QStringLiteral("grade_") + id);
    box->setAccessibleName(label);
    box->setToolTip(label);
    box->setRange(p.min, p.max);
    // (as many decimals as its step has, and more where its own neutral value needs them)
    int decimals = p.step >= 0.1 ? 1 : p.step >= 0.01 ? 2 : 3;
    for (double ten = std::pow(10.0, decimals); decimals < 4 && std::fabs(std::round(p.def * ten) / ten - p.def) > 1e-9; ten *= 10) ++decimals;
    box->setDecimals(decimals);
    box->setSingleStep(p.step);
    box->setKeyboardTracking(false);  // (typed values count once finished)
    box->setAccelerated(true);
    box->setButtonSymbols(QAbstractSpinBox::NoButtons);
    box->setMinimumWidth(48);
    const double min = p.min, max = p.max;
    controls_[name] = Control{slider, box, min, max, p.def};
    const QString step = tr("Change %1").arg(label);
    connect(slider, &QSlider::sliderPressed, this, [this] { held(true); });
    connect(slider, &QSlider::sliderReleased, this, [this] { held(false); });
    connect(slider, &QSlider::valueChanged, this, [this, name, step, min, max](int at) {
        if (!updating_) setControls(step, {{name, min + (max - min) * at / 1000.0}}, dragKey(name));
    });
    connect(box, &QDoubleSpinBox::valueChanged, this, [this, name, step](double to) {
        if (!updating_) setControls(step, {{name, to}}, dragKey(name));
    });
}

QWidget* GradePanel::wheelsPart() {
    auto* part = new QWidget(controlsArea_);
    auto* grid = new QGridLayout(part);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(6);
    grid->setVerticalSpacing(2);
    struct Made {
        const char* title;
        const char* name;
        double scale, neutral;
    };
    static const Made made[3] = {{QT_TR_NOOP("Lift"), "lift", 0.25, 0}, {QT_TR_NOOP("Gamma"), "gamma", 0.5, 0}, {QT_TR_NOOP("Gain"), "gain", 0.5, 1}};
    for (int i = 0; i < 3; ++i) {
        const std::string name = made[i].name;
        const QString title = tr(made[i].title);
        auto* wheel = new ColorWheel(title, made[i].scale, part);
        wheel->setObjectName(QStringLiteral("gradeWheel_") + QString::fromStdString(name));
        wheel->setAccessibleName(title);
        wheel->setMinimumSize(92, 96);
        wheel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        const std::array<std::string, 3> names{name + "_r", name + "_g", name + "_b"};
        const double neutral = made[i].neutral;
        wheels_.push_back({wheel, names, neutral});
        // The wheel moves its three channels apart; the part they share (the Inspector's channel sliders) is kept.
        connect(wheel, &ColorWheel::changed, this, [this, wheel, names, neutral, title](double r, double g, double b, bool final) {
            if (!final && !holding_) held(true);
            double common = 0;
            for (const std::string& n : names) common += (value(n) - neutral) / 3;
            setControls(tr("%1 Balance").arg(title), {{names[0], common + r + neutral}, {names[1], common + g + neutral}, {names[2], common + b + neutral}},
                        dragKey(names[0]));
            if (final) held(false);
        });
        grid->addWidget(wheel, 0, i);
        auto* row = new QHBoxLayout;
        row->setSpacing(2);
        auto* slider = new QSlider(Qt::Horizontal, part);
        auto* box = new QDoubleSpinBox(part);
        row->addWidget(slider, 1);
        row->addWidget(box);
        addControl(name, slider, box);
        grid->addLayout(row, 1, i);
        grid->setColumnStretch(i, 1);
    }
    grid->setRowStretch(0, 1);
    return part;
}

QWidget* GradePanel::slidersPart() {
    auto* part = new QWidget(controlsArea_);
    auto* grid = new QGridLayout(part);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(4);
    grid->setVerticalSpacing(1);
    static const char* const names[2][5] = {{"exposure", "contrast", "pivot", "saturation", "vibrance"}, {"temperature", "tint", "highlights", "shadows", "offset"}};
    for (int c = 0; c < 2; ++c) {
        for (int r = 0; r < 5; ++r) {
            const std::string name = names[c][r];
            // (a long name is cut short, whole in its tip, so that sliders and curves fit side by side)
            const QFontMetrics fm = fontMetrics();
            auto* label = new QLabel(fm.elidedText(shortLabel(*control(name)), Qt::ElideRight, fm.averageCharWidth() * 14), part);
            label->setToolTip(tr("%1: double-click its name or the slider to put it back").arg(language::engine(control(name)->label)));
            label->setProperty("gradeControl", QString::fromStdString(name));
            label->installEventFilter(this);
            auto* slider = new QSlider(Qt::Horizontal, part);
            auto* box = new QDoubleSpinBox(part);
            addControl(name, slider, box);
            grid->addWidget(label, r, c * 4);
            grid->addWidget(slider, r, c * 4 + 1);
            grid->addWidget(box, r, c * 4 + 2);
            grid->setRowStretch(r, 1);
        }
        grid->setColumnStretch(c * 4 + 1, 1);
    }
    grid->setColumnMinimumWidth(3, 6);
    return part;
}

QWidget* GradePanel::curvesPart() {
    auto* part = new QWidget(controlsArea_);
    auto* row = new QHBoxLayout(part);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(4);
    auto* buttons = new QVBoxLayout;
    buttons->setSpacing(2);
    channels_ = new QButtonGroup(this);
    const EffectInfo* info = findEffectInfo("curves");
    for (int i = 0; i < 4; ++i) {
        auto* b = new QToolButton(part);
        b->setObjectName(QStringLiteral("gradeCurve_") + QLatin1String(kChannels[i][0]));
        b->setText(QLatin1String(kChannels[i][1]));
        QString named = b->text();
        for (const auto& s : info->strings)
            if (s.name == kChannels[i][0]) named = language::engine(s.label);
        b->setToolTip(tr("Curve: %1").arg(named));
        b->setAccessibleName(b->toolTip());
        b->setCheckable(true);
        b->setChecked(i == 0);
        channels_->addButton(b, i);
        buttons->addWidget(b);
    }
    buttons->addStretch(1);
    row->addLayout(buttons);
    curve_ = new CurveEditor(CurveEditor::Mode::Tone, part);
    curve_->setObjectName(QStringLiteral("gradeCurve"));
    curve_->setMinimumSize(116, 92);
    row->addWidget(curve_, 1);
    connect(channels_, &QButtonGroup::idClicked, this, [this](int i) { showChannel(kChannels[i][0]); });
    connect(curve_, &CurveEditor::edited, this, [this](const QString& points, bool final) {
        if (!final && !holding_) held(true);
        setCurve(points, dragKey("curve:" + channel()));
        if (final) held(false);
    });
    return part;
}

std::vector<GradePanel::Target> GradePanel::targets() const {
    if (holding_) return held_;
    std::vector<Target> out;
    const Sequence* s = state_->sequence();
    if (!s) return out;
    const FrameTime t = state_->playhead();
    const Id primary = state_->primaryClip() ? state_->primaryClip()->id : 0;
    auto add = [&](const Clip& c) {
        const FrameTime at = std::clamp<FrameTime>(t - c.start, 0, std::max<FrameTime>(0, c.duration - 1));
        out.push_back({c.id, gradeNodeOf(c, c.id == primary ? state_->selectedGradeNode() : 0), at});
    };
    auto picture = [&](Id id) -> const Clip* {
        const auto at = edit::locate(*s, id);
        return at && at->track.kind == TrackKind::Video ? edit::clipById(*s, id) : nullptr;
    };
    // A picked clip the playhead is in (the first picked before the rest), else the shot shown there.
    const std::vector<Id>& selected = state_->selectedClips();
    if (selected.size() > 8) {
        const std::vector<const Clip*> atNow = state_->selectedVideoClipsAt(t);
        const Clip* shown = nullptr;
        for (const Clip* c : atNow)
            if (c->id == primary) {
                shown = c;
                break;
            }
        if (!shown && !atNow.empty()) shown = atNow.front();
        if (!shown) {
            shown = trimShot(*s, t);
            if (shown) add(*shown);
            return out;
        }
        add(*shown);
        std::unordered_map<Id, const Clip*> videoById;
        for (const Track& tr : s->videoTracks)
            for (const Clip& c : tr.clips)
                if (state_->isSelected(c.id)) videoById.emplace(c.id, &c);
        for (Id id : selected)
            if (id != shown->id)
                if (const auto it = videoById.find(id); it != videoById.end()) add(*it->second);
        return out;
    }
    std::vector<Id> picked = selected;
    if (auto it = std::find(picked.begin(), picked.end(), primary); it != picked.end()) std::rotate(picked.begin(), it, it + 1);
    const Clip* shown = nullptr;
    for (Id id : picked)
        if (const Clip* c = shown ? nullptr : picture(id); c && c->contains(t)) shown = c;
    if (!shown) {
        shown = trimShot(*s, t);
        if (shown) add(*shown);
        return out;
    }
    add(*shown);
    for (Id id : picked)
        if (const Clip* c = id != shown->id ? picture(id) : nullptr) add(*c);
    return out;
}

double GradePanel::value(const std::string& name) const {
    const double def = control(name)->def;
    const Sequence* s = state_->sequence();
    const std::vector<Target> on = targets();
    const Clip* c = s && !on.empty() ? edit::clipById(*s, on[0].clip) : nullptr;
    const Effect* e = c ? nodeEffect(*s, *c, on[0].node, "color_correct") : nullptr;
    return e ? e->p(name, on[0].at, def) : def;
}

void GradePanel::held(bool on) {
    if (on == holding_) return;
    if (on) {
        // (the shot it began on, though the sequence plays on)
        held_ = targets();
        if (QDateTime::currentMSecsSinceEpoch() - released_ > QApplication::doubleClickInterval()) ++drag_;
    } else {
        released_ = QDateTime::currentMSecsSinceEpoch();
        if (state_->undoGroup().startsWith(QLatin1String("grade:"))) state_->setUndoGroup(QString());
    }
    holding_ = on;
    if (!on) refresh();
}

QString GradePanel::dragKey(const std::string& what) {
    const std::vector<Target> on = targets();
    const QString key = QStringLiteral("grade:%1:%2:%3:%4").arg(on.empty() ? 0 : on[0].clip).arg(on.empty() ? 0 : on[0].node).arg(QString::fromStdString(what)).arg(drag_);
    if (holding_) state_->setUndoGroup(key);  // (one step however long it takes)
    return key;
}

bool GradePanel::change(const QString& label, const std::string& effect, bool idle, const std::function<bool(Effect&, const Target&)>& fn, const QString& key) {
    const std::vector<Target> on = targets();
    if (on.empty()) {
        state_->message(tr("No clip at the playhead to grade"));
        refresh();
        return false;
    }
    return state_->edit(label, [&](Project& p, Sequence& s) {
        bool any = false;
        // (A node several of them share is changed once. Told by the effect itself: the halves of a cut clip have effects
        // of the same id.)
        std::vector<const Effect*> done;
        for (const Target& t : on) {
            Clip* c = edit::clipById(s, t.clip);
            if (!c || (idle && !nodeEffect(s, *c, t.node, effect))) continue;  // (no effect made to change nothing)
            Effect* e = nodeEffectMade(p, s, *c, t.node, effect);
            if (!e || std::find(done.begin(), done.end(), e) != done.end()) continue;
            any |= fn(*e, t);
            done.push_back(e);
        }
        return any;
    }, key);
}

bool GradePanel::setControls(const QString& label, const std::vector<std::pair<std::string, double>>& values, const QString& key) {
    const bool keyframe = key_->isChecked();
    const bool idle = !keyframe && std::all_of(values.begin(), values.end(), [](const auto& v) { return std::fabs(v.second - control(v.first)->def) < 1e-9; });
    return change(label, "color_correct", idle, [&](Effect& e, const Target& t) {
        bool any = false;
        for (const auto& [name, v] : values) {
            const ParamInfo* p = control(name);
            Param& q = e.params.try_emplace(name, Param(p->def)).first->second;
            const double to = std::clamp(v, p->min, p->max);
            if (!q.expr.empty()) continue;
            if (keyframe && !q.animated()) q.addKey(t.at, to);
            else if (q.animated() || q.at(t.at) != to) q.set(t.at, to);
            else continue;
            any = true;
        }
        return any;
    }, key);
}

bool GradePanel::setCurve(const QString& points, const QString& key) {
    const std::string name = channel(), to = points.toStdString();
    return change(tr("Change Curve"), "curves", to == kLevel, [&](Effect& e, const Target&) {
        const std::string was = e.s(name);
        if (was == to || (was.empty() && to == kLevel)) return false;
        e.strings[name] = to;
        return true;
    }, key);
}

void GradePanel::reset() {
    const std::vector<Target> on = targets();
    if (on.empty()) return;
    state_->edit(tr("Reset Grade"), [&](Project&, Sequence& s) {
        bool any = false;
        for (const Target& t : on) {
            Clip* c = edit::clipById(s, t.clip);
            if (!c) continue;
            // (their masks and the controls this panel does not show stay)
            if (Effect* e = nodeEffect(s, *c, t.node, "color_correct")) {
                for (const auto& [name, k] : controls_) e->params[name] = Param(k.def);
                for (const Wheel& w : wheels_)
                    for (const std::string& name : w.names) e->params[name] = Param(w.neutral);
                any = true;
            }
            if (Effect* e = nodeEffect(s, *c, t.node, "curves")) {
                for (const auto& ch : kChannels) e->strings[ch[0]] = kLevel;
                any = true;
            }
        }
        return any;
    });
}

void GradePanel::setBypassed(bool off) {
    const std::vector<Target> on = targets();
    state_->edit(off ? tr("Bypass Grade") : tr("Grade On"), [&](Project&, Sequence& s) {
        std::vector<std::pair<Bypassed, Effect*>> found;
        for (const Target& t : on)
            for (const char* type : {"color_correct", "curves"})
                if (Clip* c = edit::clipById(s, t.clip))
                    if (Effect* e = nodeEffect(s, *c, t.node, type); e && e->enabled == off) found.push_back({{t.clip, t.node, type}, e});
        // Switched on again: those a bypass here switched off, not one that was off before it. (All, where none was.)
        auto here = [&](const Bypassed& b) { return std::find(bypassed_.begin(), bypassed_.end(), b) != bypassed_.end(); };
        if (!off && std::any_of(found.begin(), found.end(), [&](const auto& f) { return here(f.first); }))
            std::erase_if(found, [&](const auto& f) { return !here(f.first); });
        for (const auto& [what, e] : found) {
            e->enabled = !off;
            std::erase(bypassed_, what);
            if (off) bypassed_.push_back(what);
        }
        return !found.empty();
    });
    refresh();
}

std::string GradePanel::channel() const { return kChannels[std::clamp(channels_->checkedId(), 0, 3)][0]; }

void GradePanel::showChannel(const std::string& name) {
    for (int i = 0; i < 4; ++i)
        if (name == kChannels[i][0]) {
            channels_->button(i)->setChecked(true);
            curve_->setLineColour(QColor(QLatin1String(kChannels[i][2])));
        }
    refresh();
}

void GradePanel::refresh() {
    if (!isVisible() || updating_) return;  // (caught up when shown; a control switched off below lets go of its drag)
    const Sequence* s = state_->sequence();
    // The shot being dragged is gone (deleted from the keyboard, another sequence opened): nothing changes until the
    // mouse is let go, as a control switched off under it would never hear of that.
    if (holding_ && (!s || held_.empty() || !edit::clipById(*s, held_[0].clip))) return;
    const std::vector<Target> on = targets();
    const Clip* c = s && !on.empty() ? edit::clipById(*s, on[0].clip) : nullptr;
    const Effect* correct = c ? nodeEffect(*s, *c, on[0].node, "color_correct") : nullptr;
    const Effect* curves = c ? nodeEffect(*s, *c, on[0].node, "curves") : nullptr;
    updating_ = true;
    if (!c) {
        titleText_ = tr("No clip at the playhead");
    } else {
        titleText_ = QString::fromStdString(c->name);
        if (const GradeNode* n = on[0].node ? findGradeNode(c->grade, on[0].node) : nullptr) titleText_ += QStringLiteral(" · ") + language::engineUnlessNamed(n->label, gradeNodeName(*n));
        if (on.size() > 1) titleText_ += QStringLiteral(" · ") + tr("%n clip(s) picked", "", int(on.size()));
    }
    showTitle();
    controlsArea_->setEnabled(c);
    key_->setEnabled(c);
    reset_->setEnabled(correct || curves);
    bypass_->setEnabled(correct || curves);
    bypass_->setChecked((correct || curves) && (!correct || !correct->enabled) && (!curves || !curves->enabled));
    for (auto& [name, k] : controls_) {
        const double v = correct ? correct->p(name, on[0].at, k.def) : k.def;
        const bool driven = correct && correct->params.count(name) && !correct->params.at(name).expr.empty();  // (by its expression)
        k.box->setEnabled(!driven);
        k.slider->setEnabled(!driven);
        // (what is being typed stays, unless the value it stands for has changed: as exact as the box shows)
        if (!k.box->hasFocus() || std::fabs(k.box->value() - v) > 0.5 * std::pow(10.0, -k.box->decimals()) + 1e-9) k.box->setValue(v);
        if (!k.slider->isSliderDown()) k.slider->setValue(int(std::lround((v - k.min) / (k.max - k.min) * 1000)));
    }
    for (const Wheel& w : wheels_) {
        if (holding_ && w.wheel->isDragging()) continue;
        double v[3];
        for (size_t i = 0; i < 3; ++i) v[i] = (correct ? correct->p(w.names[i], on[0].at, w.neutral) : w.neutral) - w.neutral;
        w.wheel->setBalance(v[0], v[1], v[2]);
    }
    if (!holding_ || !curve_->dragging()) {
        QString points = curves ? QString::fromStdString(curves->s(channel())) : QString();
        if (points.isEmpty()) points = QLatin1String(kLevel);
        if (curve_->points() != points) curve_->setPoints(points);
    }
    // A channel whose curve does something is marked.
    for (int i = 0; i < 4; ++i) {
        const std::string points = curves ? curves->s(kChannels[i][0]) : std::string();
        QFont f = channels_->button(i)->font();
        const bool shaped = !points.empty() && points != kLevel;
        if (f.underline() != shaped) {
            f.setUnderline(shaped);
            channels_->button(i)->setFont(f);
        }
    }
    updating_ = false;
}

void GradePanel::showTitle() {
    title_->setText(title_->fontMetrics().elidedText(titleText_, Qt::ElideRight, std::max(0, title_->width() - 2)));
    title_->setToolTip(titleText_);
}

void GradePanel::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    refresh();
}

void GradePanel::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    held(false);  // (hidden in the middle of a drag, a control never hears that it was let go)
}

void GradePanel::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    showTitle();
}

bool GradePanel::eventFilter(QObject* o, QEvent* e) {
    if (e->type() == QEvent::MouseButtonDblClick && static_cast<QMouseEvent*>(e)->button() == Qt::LeftButton) {
        const std::string name = o->property("gradeControl").toString().toStdString();
        if (const ParamInfo* p = control(name)) {
            setControls(tr("Change %1").arg(language::engine(p->label)), {{name, p->def}}, dragKey(name));
            return true;
        }
    }
    return QWidget::eventFilter(o, e);
}

}  // namespace montage
