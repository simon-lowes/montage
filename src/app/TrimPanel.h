// Montage — the Trims panel: the sequence's trim targets (render/TrimPasses.h),
// the one the Program monitor and reference output show, and the shot at the playhead's trim for it (lift, gamma,
// gain, saturation, highlight roll-off, mid-tone detail, the shot's peak; a control with keyframes is set at the
// playhead). A nested sequence's clip with no trim of its own shows the trim made inside it on the shot there, and its
// edits, Reset and Copy are of that trim, where it was made (the nested sequence's shot), as the picture shows it.
// Copy puts the shot's trim on the selected clips; Analyse Trims works out a starting trim for every shot
// that has none (render/AutoTrims.h); Master Beside splits the Program monitor between the master and the target;
// Queue Passes renders every target into a folder.
#pragma once

#include <QWidget>
#include <map>

#include "core/Model.h"

class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QToolButton;

namespace montage {

class EditorState;

class TrimPanel : public QWidget {
    Q_OBJECT
public:
    explicit TrimPanel(EditorState* state, QWidget* parent = nullptr);

    // The target shown ("" the master).
    QString shown() const;
    void showTarget(const QString& target);
    // The edits; false (with a message) when they cannot be made.
    bool addTarget(const QString& preset);
    bool removeShown();
    bool setControl(const QString& name, double value);
    bool resetShot();
    bool copyToSelection();
    // The shot at the playhead (0: none).
    Id shot() const;
    // The trim the controls edit for the target shown: the shot's own, or, for a nested sequence's clip with none of
    // its own, the one made inside it that the picture shows (`sequence` the nested sequence, `clip` its shot there,
    // `at` the frame there). `clip` 0: none (no shot, or the master shown).
    struct Trimmed {
        Id sequence = 0;
        Id clip = 0;
        FrameTime at = 0;
        bool inside = false;
    };
    Trimmed trimmed() const;
    void refresh();
    void refreshShot();  // the shot at the playhead and its controls
    bool masterBeside() const;
    void setMasterBeside(bool on);  // (without telling)
    // The master beside as two pictures side by side (else split by a divider).
    bool sideBySide() const;

signals:
    void shownChanged(const QString& target);
    void queueRequested();
    void analyseRequested();
    void masterBesideToggled(bool on);
    void sideBySideToggled(bool on);

private:
    EditorState* state_;
    QComboBox* targets_;
    QToolButton* add_;
    QToolButton* remove_;
    QComboBox* toneMapping_;
    QLabel* shotLabel_;
    std::map<std::string, QDoubleSpinBox*> controls_;
    QToolButton* key_;
    QPushButton* reset_;
    QPushButton* copy_;
    QPushButton* analyse_;
    QToolButton* beside_;
    QToolButton* sideBySide_;
    QPushButton* queue_;
    bool updating_ = false;
};

}  // namespace montage
