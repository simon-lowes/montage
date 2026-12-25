// Montage — Interpret Footage: how the selected videos and stills are read, for every clip made from them: the
// frame rate they play at (with their sound at the new speed or keeping its pitch), their pixel aspect ratio, their
// alpha, their field order, and, for files it makes a difference to, whether they are mirrored and where their sound is
// placed. For a sound file that last alone. From the media bin's context menu.
#pragma once

#include <QDialog>
#include <optional>
#include <string>

#include "core/Interpretation.h"
#include "core/Model.h"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QRadioButton;

namespace montage {

class InterpretFootageDialog : public QDialog {
    Q_OBJECT
public:
    // Starts from how `first` is read; `count` items will take the choices.
    InterpretFootageDialog(const MediaItem& first, int count, QWidget* parent = nullptr);
    // The choices (fps 0 = the file's own rate).
    Interpretation interpretation() const;
    // Whether the RAW highlight mode was offered (not for ProRes RAW, which clips at the sensor's white): when not,
    // each item keeps its own.
    bool highlightsShown() const { return highlightsShown_; }
    // Pulldown: "" none, "keep" as each item has it, "auto" each item's cadence to be found, "A" to "D" where it starts.
    QString pulldownChoice() const;
    // Whether how it is turned (Interpretation::orientation) and where its sound is placed (sound) were offered: files that
    // ask to be mirrored, and those whose sound's times differ from it laid end to end. When not, each item keeps its own.
    bool orientationShown() const { return orientation_ != nullptr; }
    bool soundTimingShown() const { return soundTiming_ != nullptr; }
    // How SDR pictures are brought into HDR (render/ColorSpace.h ToneMapping id); not offered (null) for HDR or camera
    // media, which keep theirs.
    std::optional<std::string> sdrExpand() const;

private:
    QRadioButton* fileRate_ = nullptr;
    QRadioButton* assumeRate_ = nullptr;
    QComboBox* rate_ = nullptr;
    QCheckBox* keepPitch_ = nullptr;
    QRadioButton* filePar_ = nullptr;
    QRadioButton* conformPar_ = nullptr;
    QComboBox* parPreset_ = nullptr;
    QDoubleSpinBox* par_ = nullptr;
    QComboBox* alpha_ = nullptr;
    QComboBox* fields_ = nullptr;
    QComboBox* pulldown_ = nullptr;
    QComboBox* stereo_ = nullptr;
    QCheckBox* swapEyes_ = nullptr;
    QComboBox* sdrExpand_ = nullptr;
    QComboBox* orientation_ = nullptr;
    QComboBox* soundTiming_ = nullptr;
    // Camera RAW (stills and CinemaDNG).
    QDoubleSpinBox* exposure_ = nullptr;
    QComboBox* whiteBalance_ = nullptr;
    QDoubleSpinBox* temperature_ = nullptr;
    QDoubleSpinBox* tint_ = nullptr;
    QComboBox* highlights_ = nullptr;
    QCheckBox* half_ = nullptr;
    QCheckBox* opcodes_ = nullptr;
    bool raw_ = false;  // the settings apply (camera RAW media)
    bool highlightsShown_ = true;
};

}  // namespace montage
