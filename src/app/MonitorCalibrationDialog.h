// Montage — Playback › Video Output › Monitor Calibration…: each display's calibration LUT (app/DisplayCalibration.h)
// for its SDR pictures and its HDR viewer, the reference output's, a switch to bypass them all, and the network patch
// generator (app/PatchGenerator.h) that calibration software measures a display through, and a display measured with a
// probe by Montage itself, through a measuring program the user installs (render/MonitorCalibration.h
// calibrateWithProbe).
#pragma once

#include <QDialog>
#include <QPointer>
#include <atomic>
#include <memory>
#include <thread>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QGridLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;

namespace montage {

class PatchGenerator;
class PatchWindow;
class ReferenceOutputController;

class MonitorCalibrationDialog : public QDialog {
    Q_OBJECT
public:
    MonitorCalibrationDialog(PatchGenerator* generator, ReferenceOutputController* output, QWidget* parent = nullptr);
    ~MonitorCalibrationDialog() override;
    bool measuring() const { return probeThread_.joinable(); }

signals:
    // A patch is on the screen for the probe (code values 0..1, as sent to the display).
    void probePatchShown(double red, double green, double blue);
    // A probe measurement has ended (`ok`: its LUT was saved and set as the screen's calibration).
    void probeFinished(bool ok);

private:
    void measureWithProbe();
    void stopProbe();
    void fillLuts();
    void fillTargets();
    void refreshPatch();
    void addLutRow(int row, const QString& label, const QString& target, const QString& tip);
    PatchGenerator* generator_;
    ReferenceOutputController* output_;
    QGridLayout* luts_ = nullptr;
    QCheckBox* bypass_ = nullptr;
    QLineEdit* host_ = nullptr;
    QSpinBox* port_ = nullptr;
    QComboBox* target_ = nullptr;
    QCheckBox* through_ = nullptr;
    QPushButton* startStop_ = nullptr;
    QLabel* status_ = nullptr;
    QLineEdit* probeProgram_ = nullptr;
    QLineEdit* probeArguments_ = nullptr;
    QDoubleSpinBox* probeSettle_ = nullptr;
    QPushButton* probeMeasure_ = nullptr;
    QLabel* probeStatus_ = nullptr;
    QPointer<PatchWindow> probeWindow_;
    std::thread probeThread_;
    std::shared_ptr<std::atomic<bool>> probeCancel_, probeDone_;
};

}  // namespace montage
