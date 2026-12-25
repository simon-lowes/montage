// Montage — sequence settings: name, frame size, frame rate, audio sample
// rate, colour space and working space, for editing the active sequence or creating a new one.
#pragma once

#include <QDialog>
#include <QSpinBox>
#include <QString>
#include <optional>

#include "core/Model.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;

namespace montage {

class EditorState;

struct NewSequenceSpec {
    QString name;
    int width = 1920;
    int height = 1080;
    Rational fps{30, 1};
    int sampleRate = 48000;
    std::string colorSpace = "rec709";
    bool colorSpaceChosen = false;       // the user's choice (Sequence::colorSpaceChosen)
    double hdrPeakNits = 1000;
    std::string audioLayout = "stereo";  // "stereo", "5.1" or "7.1"
    bool spherical = false;              // a 360° sequence (Sequence::spherical)
    bool vr180 = false;                  // with spherical: the front half of the sphere (Sequence::vr180)
    bool stereo3d = false;               // a stereoscopic 3D sequence (Sequence::stereo3d)
    std::string filmGauge;               // cut on film: the gauge it is counted in (Sequence::filmGauge)
    std::string workingSpace;            // graded scene-referred in this space (Sequence::workingSpace); "" = as delivered
    std::string outputTransform;         // (Sequence::outputTransform)
    // The stereo fold-down's levels and what AC-3 and E-AC-3 exports state about the production (Sequence's).
    double downmixCentreDb = -3, downmixSurroundDb = -3;
    std::string preferredDownmix;
    int mixingLevel = 0;
    std::string roomType;
    double shutterAngle = 180;  // what new transforms and Motion Blurs are blurred through (Sequence::shutterAngle)
};

// Spin box that only accepts even values (most encoders need even frame sizes).
// Odd input is rounded up on commit (down at the maximum).
class EvenSpinBox : public QSpinBox {
public:
    explicit EvenSpinBox(QWidget* parent = nullptr);

protected:
    QValidator::State validate(QString& input, int& pos) const override;
    void fixup(QString& input) const override;
};

class SequenceSettingsDialog : public QDialog {
    Q_OBJECT
public:
    explicit SequenceSettingsDialog(QWidget* parent = nullptr);

    void setSpec(const NewSequenceSpec& spec);
    NewSequenceSpec spec() const;
    // Frame rate cannot change once a sequence holds clips (positions are frames).
    void setFrameRateLocked(bool locked, const QString& reason = QString());

    // Shows the dialog for the active sequence and applies changes as one undo
    // step. Returns true if the sequence was changed.
    static bool editActive(EditorState* state, QWidget* parent);
    // Asks for the settings of a new sequence; defaults to the last values used.
    static std::optional<NewSequenceSpec> askNew(QWidget* parent, const QString& defaultName = QString());

private:
    void selectPresetForSize();
    void applyPreset();
    void selectFrameRate(Rational fps);
    void selectSampleRate(int rate);
    void updateSummary();

    QLineEdit* name_ = nullptr;
    QComboBox* sizePreset_ = nullptr;
    EvenSpinBox* width_ = nullptr;
    EvenSpinBox* height_ = nullptr;
    QComboBox* frameRate_ = nullptr;
    QComboBox* sampleRate_ = nullptr;
    QComboBox* colorSpace_ = nullptr;
    std::string colorSpaceGiven_;    // what setSpec showed in it...
    bool colorSpaceChosen_ = false;  // ... and whether that, or what it shows now, was the user's choice
    QSpinBox* hdrPeak_ = nullptr;
    QComboBox* workingSpace_ = nullptr;
    QComboBox* outputTransform_ = nullptr;
    QComboBox* audioLayout_ = nullptr;
    QComboBox* downmixCentre_ = nullptr;
    QComboBox* downmixSurround_ = nullptr;
    QComboBox* preferredDownmix_ = nullptr;
    QSpinBox* mixingLevel_ = nullptr;
    QComboBox* roomType_ = nullptr;
    QComboBox* filmGauge_ = nullptr;
    QSpinBox* shutter_ = nullptr;
    QCheckBox* spherical_ = nullptr;
    QCheckBox* vr180_ = nullptr;
    QCheckBox* stereo3d_ = nullptr;
    QLabel* summary_ = nullptr;
    QPushButton* okButton_ = nullptr;
    bool updating_ = false;
};

}  // namespace montage
