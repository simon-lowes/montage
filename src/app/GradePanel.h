// Montage — the Grade panel: the controls a colourist reaches for most, side by side under the picture: Lift, Gamma and
// Gain wheels with their masters, exposure, contrast and the tone controls, and the curves. They grade the shot at the
// playhead (the picked clip when the playhead is in it, else the top one shown there): its Color Correct and Curves, in
// the corrector picked in the Nodes panel when its grade has nodes. An effect is added by the first change, never by
// looking; a drag is one undo step; a change to a picked clip goes to every picked clip.
#pragma once

#include <QWidget>
#include <array>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "core/Model.h"

class QButtonGroup;
class QDoubleSpinBox;
class QLabel;
class QSlider;
class QToolButton;

namespace montage {

class ColorWheel;
class CurveEditor;
class EditorState;

class GradePanel : public QWidget {
    Q_OBJECT
public:
    explicit GradePanel(EditorState* state, QWidget* parent = nullptr);

    // What the controls grade: the shot, its corrector (0: a stack), and the frame of it at the playhead. The first is
    // the one shown; the rest the other picked clips.
    struct Target {
        Id clip = 0;
        int node = 0;
        FrameTime at = 0;
    };
    std::vector<Target> targets() const;
    // The edits (`key`: those that make one undo step); false when there is nothing to grade.
    bool setControls(const QString& label, const std::vector<std::pair<std::string, double>>& values, const QString& key = QString());
    bool setCurve(const QString& points, const QString& key = QString());
    void reset();
    void setBypassed(bool on);
    // The curve shown: "master", "red", "green" or "blue".
    std::string channel() const;
    void showChannel(const std::string& name);
    void refresh();

protected:
    void showEvent(QShowEvent* e) override;
    void hideEvent(QHideEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    bool eventFilter(QObject* o, QEvent* e) override;

private:
    struct Wheel {
        ColorWheel* wheel;
        std::array<std::string, 3> names;
        double neutral;
    };
    struct Control {
        QSlider* slider;
        QDoubleSpinBox* box;
        double min, max, def;
    };
    void addControl(const std::string& name, QSlider* slider, QDoubleSpinBox* box);
    QWidget* wheelsPart();
    QWidget* slidersPart();
    QWidget* curvesPart();
    double value(const std::string& name) const;
    void showTitle();
    // A drag begun and ended: its changes are one undo step (with a double click's that follows).
    void held(bool on);
    QString dragKey(const std::string& what);
    // `fn` changes a target's effect (false: it was so already); the effect is made first where there is none, unless what
    // is asked for is `idle`: what a new effect does anyway.
    bool change(const QString& label, const std::string& effect, bool idle, const std::function<bool(Effect&, const Target&)>& fn, const QString& key);

    EditorState* state_;
    QLabel* title_;
    QString titleText_;
    QToolButton* bypass_;
    QToolButton* key_;
    QToolButton* reset_;
    QWidget* controlsArea_;
    std::vector<Wheel> wheels_;
    std::map<std::string, Control> controls_;
    CurveEditor* curve_ = nullptr;
    QButtonGroup* channels_ = nullptr;
    struct Bypassed {
        Id clip;
        int node;
        std::string type;
        bool operator==(const Bypassed&) const = default;
    };
    std::vector<Bypassed> bypassed_;  // switched off by Bypass here
    std::vector<Target> held_;  // while a control is dragged
    bool holding_ = false;
    int drag_ = 0;
    qint64 released_ = 0;
    bool updating_ = false;
};

}  // namespace montage
