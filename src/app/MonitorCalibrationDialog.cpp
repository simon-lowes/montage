#include "MonitorCalibrationDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QProcess>
#include <QPushButton>
#include <QScreen>
#include <QSpinBox>
#include <QStandardPaths>
#include <QVBoxLayout>
#include <condition_variable>
#include <mutex>
#include <unordered_map>

#include "DisplayCalibration.h"
#include "PatchGenerator.h"
#include "ReferenceOutputPanel.h"
#include "Settings.h"
#include "render/LutExport.h"
#include "render/Processing.h"

namespace montage {

namespace {

// Synchronises the probe worker thread with the GUI thread showing a patch, waking immediately on cancellation so
// ~MonitorCalibrationDialog() can cancel and join() cleanly without pumping processEvents() or risking re-entrancy.
struct ProbeSync {
    std::mutex m;
    std::condition_variable cv;
    bool shown = false;
    bool cancelled = false;
};

std::mutex& probeSyncMapMutex() {
    static std::mutex m;
    return m;
}

std::unordered_map<const std::atomic<bool>*, std::shared_ptr<ProbeSync>>& probeSyncMap() {
    static std::unordered_map<const std::atomic<bool>*, std::shared_ptr<ProbeSync>> map;
    return map;
}

void cancelProbeSync(const std::shared_ptr<std::atomic<bool>>& cancel, bool erase) {
    if (!cancel) return;
    cancel->store(true);
    std::shared_ptr<ProbeSync> sync;
    {
        std::lock_guard<std::mutex> lock(probeSyncMapMutex());
        auto it = probeSyncMap().find(cancel.get());
        if (it != probeSyncMap().end()) {
            sync = it->second;
            if (erase) probeSyncMap().erase(it);
        }
    }
    if (sync) {
        {
            std::lock_guard<std::mutex> lock(sync->m);
            sync->cancelled = true;
        }
        sync->cv.notify_all();
    }
}

void eraseProbeSync(const std::shared_ptr<std::atomic<bool>>& cancel) {
    if (!cancel) return;
    std::lock_guard<std::mutex> lock(probeSyncMapMutex());
    probeSyncMap().erase(cancel.get());
}

}  // namespace

MonitorCalibrationDialog::MonitorCalibrationDialog(PatchGenerator* generator, ReferenceOutputController* output, QWidget* parent)
    : QDialog(parent), generator_(generator), output_(output) {
    setWindowTitle(tr("Monitor Calibration"));
    setObjectName(QStringLiteral("monitorCalibration"));
    auto* lay = new QVBoxLayout(this);

    auto* lutBox = new QGroupBox(tr("Calibration LUTs"), this);
    auto* lutLay = new QVBoxLayout(lutBox);
    auto* about = new QLabel(tr("A display's calibration LUT (.cube, .3dl or .clf, made by calibration software) corrects "
                                "the pictures shown on it, after the viewer's colour transform. It never goes into "
                                "renders, exports or exported LUTs."),
                             lutBox);
    about->setWordWrap(true);
    lutLay->addWidget(about);
    luts_ = new QGridLayout;
    lutLay->addLayout(luts_);
    bypass_ = new QCheckBox(tr("Bypass all calibration"), lutBox);
    bypass_->setObjectName(QStringLiteral("bypassCalibration"));
    bypass_->setToolTip(tr("Show every display uncorrected, to compare"));
    bypass_->setChecked(DisplayCalibration::instance().bypassed());
    connect(bypass_, &QCheckBox::toggled, this, [](bool on) { DisplayCalibration::instance().setBypassed(on); });
    lutLay->addWidget(bypass_);
    lay->addWidget(lutBox);

    auto* genBox = new QGroupBox(tr("Patch generator"), this);
    auto* form = new QFormLayout(genBox);
    auto* genAbout = new QLabel(tr("Calibration software measures a display through Montage: set it to drive a network "
                                   "pattern generator, start it listening, then start here. Patches fill the chosen "
                                   "display (Esc stops) or go out on the reference output."),
                                genBox);
    genAbout->setWordWrap(true);
    form->addRow(genAbout);
    QSettings s = appSettings();
    host_ = new QLineEdit(s.value(QStringLiteral("calibration/patchHost"), QStringLiteral("127.0.0.1")).toString(), genBox);
    host_->setObjectName(QStringLiteral("patchHost"));
    host_->setToolTip(tr("The computer running the calibration software"));
    form->addRow(tr("Software at"), host_);
    port_ = new QSpinBox(genBox);
    port_->setObjectName(QStringLiteral("patchPort"));
    port_->setRange(1, 65535);
    port_->setValue(s.value(QStringLiteral("calibration/patchPort"), kPatchGeneratorPort).toInt());
    form->addRow(tr("Port"), port_);
    target_ = new QComboBox(genBox);
    target_->setObjectName(QStringLiteral("patchTarget"));
    form->addRow(tr("Show on"), target_);
    through_ = new QCheckBox(tr("Through the display's calibration (to verify it)"), genBox);
    through_->setObjectName(QStringLiteral("patchThroughCalibration"));
    through_->setToolTip(tr("Off to measure the display for a new calibration; on to check one"));
    through_->setChecked(generator_->throughCalibration());
    form->addRow(through_);
    startStop_ = new QPushButton(genBox);
    startStop_->setObjectName(QStringLiteral("patchStartStop"));
    status_ = new QLabel(genBox);
    status_->setObjectName(QStringLiteral("patchStatus"));
    status_->setWordWrap(true);
    form->addRow(startStop_, status_);
    lay->addWidget(genBox);
    connect(startStop_, &QPushButton::clicked, this, [this] {
        if (generator_->active()) {
            generator_->stop();
            return;
        }
        const QVariant t = target_->currentData();
        generator_->setReferenceOutput(t.toInt() < 0);
        const QList<QScreen*> screens = QGuiApplication::screens();
        generator_->setScreen(t.toInt() >= 0 && t.toInt() < screens.size() ? screens[t.toInt()] : nullptr);
        generator_->setThroughCalibration(through_->isChecked());
        QSettings st = appSettings();
        st.setValue(QStringLiteral("calibration/patchHost"), host_->text().trimmed());
        st.setValue(QStringLiteral("calibration/patchPort"), port_->value());
        QString why;
        if (!generator_->start(host_->text(), port_->value(), &why)) QMessageBox::warning(this, windowTitle(), why);
    });
    connect(generator_, &PatchGenerator::statusChanged, this, &MonitorCalibrationDialog::refreshPatch);

    // Montage measuring the display itself, through a measuring program (a separate one the user installs).
    auto* probeBox = new QGroupBox(tr("Measure with a probe"), this);
    auto* probeForm = new QFormLayout(probeBox);
    auto* probeAbout = new QLabel(tr("Montage shows patches on the chosen screen and reads each through your measuring "
                                     "program (one that reads the probe once when run with -e -O and prints "
                                     "\u201cResult is XYZ\u201d), then makes a calibration LUT for Rec. 709, D65 and BT.1886 "
                                     "and sets it as the screen's."),
                                  probeBox);
    probeAbout->setWordWrap(true);
    probeForm->addRow(probeAbout);
    auto* programRow = new QHBoxLayout;
    probeProgram_ = new QLineEdit(s.value(QStringLiteral("calibration/probeProgram")).toString(), probeBox);
    probeProgram_->setObjectName(QStringLiteral("probeProgram"));
    probeProgram_->setToolTip(tr("The measuring program, installed separately"));
    programRow->addWidget(probeProgram_, 1);
    auto* browse = new QPushButton(tr("Choose…"), probeBox);
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString f = QFileDialog::getOpenFileName(this, tr("Measuring program"), QFileInfo(probeProgram_->text()).absolutePath());
        if (!f.isEmpty()) probeProgram_->setText(QDir::toNativeSeparators(f));
    });
    programRow->addWidget(browse);
    probeForm->addRow(tr("Program"), programRow);
    probeArguments_ = new QLineEdit(s.value(QStringLiteral("calibration/probeArguments")).toString(), probeBox);
    probeArguments_->setObjectName(QStringLiteral("probeArguments"));
    probeArguments_->setToolTip(tr("Your own arguments for it, put before Montage's (a display type, a correction file)"));
    probeForm->addRow(tr("Arguments"), probeArguments_);
    probeSettle_ = new QDoubleSpinBox(probeBox);
    probeSettle_->setObjectName(QStringLiteral("probeSettle"));
    probeSettle_->setRange(0, 5);
    probeSettle_->setSingleStep(0.1);
    probeSettle_->setSuffix(tr(" s"));
    probeSettle_->setValue(s.value(QStringLiteral("calibration/probeSettle"), 0.5).toDouble());
    probeSettle_->setToolTip(tr("How long a patch is shown before it is read, for the display to settle"));
    probeForm->addRow(tr("Settle time"), probeSettle_);
    probeMeasure_ = new QPushButton(tr("Measure"), probeBox);
    probeMeasure_->setObjectName(QStringLiteral("probeMeasure"));
    probeStatus_ = new QLabel(tr("Uses the screen chosen under Show on"), probeBox);
    probeStatus_->setObjectName(QStringLiteral("probeStatus"));
    probeStatus_->setWordWrap(true);
    probeForm->addRow(probeMeasure_, probeStatus_);
    lay->addWidget(probeBox);
    connect(probeMeasure_, &QPushButton::clicked, this, [this] { measuring() ? stopProbe() : measureWithProbe(); });

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::close);
    lay->addWidget(buttons);

    connect(&DisplayCalibration::instance(), &DisplayCalibration::changed, this, &MonitorCalibrationDialog::fillLuts);
    connect(qGuiApp, &QGuiApplication::screenAdded, this, [this] { fillLuts(), fillTargets(); });
    connect(qGuiApp, &QGuiApplication::screenRemoved, this, [this] { fillLuts(), fillTargets(); });
    if (output_) connect(output_, &ReferenceOutputController::runningChanged, this, &MonitorCalibrationDialog::fillLuts);
    fillLuts();
    fillTargets();
    refreshPatch();
}

MonitorCalibrationDialog::~MonitorCalibrationDialog() {
    cancelProbeSync(probeCancel_, true);
    if (probeThread_.joinable()) probeThread_.join();
    if (probeWindow_) delete probeWindow_.data();
}

void MonitorCalibrationDialog::stopProbe() {
    cancelProbeSync(probeCancel_, false);
    probeStatus_->setText(tr("Stopping…"));
}

void MonitorCalibrationDialog::measureWithProbe() {
    if (probeThread_.joinable()) return;
    const QString program = probeProgram_->text().trimmed();
    if (program.isEmpty()) {
        QMessageBox::warning(this, windowTitle(), tr("Choose the measuring program first."));
        return;
    }
    const QList<QScreen*> screens = QGuiApplication::screens();
    const int at = target_->currentData().toInt();
    if (at < 0 || at >= screens.size()) {
        QMessageBox::warning(this, windowTitle(), tr("Choose a screen under Show on: the probe measures a screen."));
        return;
    }
    QScreen* screen = screens[at];
    QSettings st = appSettings();
    st.setValue(QStringLiteral("calibration/probeProgram"), program);
    st.setValue(QStringLiteral("calibration/probeArguments"), probeArguments_->text());
    st.setValue(QStringLiteral("calibration/probeSettle"), probeSettle_->value());
    ProbeProgram prog;
    prog.program = QDir::fromNativeSeparators(program).toStdString();
    for (const QString& a : QProcess::splitCommand(probeArguments_->text())) prog.arguments.push_back(a.toStdString());
    prog.settleSeconds = probeSettle_->value();
    if (!probeWindow_) probeWindow_ = new PatchWindow(nullptr);
    probeWindow_->setObjectName(QStringLiteral("probePatch"));
    probeWindow_->setScreen(screen);
    probeWindow_->setGeometry(screen->geometry());
    probeWindow_->showFullScreen();
    probeWindow_->raise();
    connect(probeWindow_, &PatchWindow::closed, this, &MonitorCalibrationDialog::stopProbe, Qt::UniqueConnection);
    probeCancel_ = std::make_shared<std::atomic<bool>>(false);
    probeDone_ = std::make_shared<std::atomic<bool>>(false);
    auto sync = std::make_shared<ProbeSync>();
    {
        std::lock_guard<std::mutex> lock(probeSyncMapMutex());
        probeSyncMap()[probeCancel_.get()] = sync;
    }
    probeMeasure_->setText(tr("Stop"));
    probeStatus_->setText(tr("Measuring…"));
    const QString target = DisplayCalibration::screenTarget(screen);
    const QString name = screen->name();
    auto cancel = probeCancel_;
    auto done = probeDone_;
    MonitorCalibrationDialog* targetObj = this;
    QPointer<MonitorCalibrationDialog> self(this);
    probeThread_ = std::thread([=] {
        auto show = [&](const double rgb[3]) {
            {
                std::lock_guard<std::mutex> lock(sync->m);
                if (sync->cancelled || cancel->load()) return false;
                sync->shown = false;
            }
            const double r = rgb[0], g = rgb[1], b = rgb[2];
            const bool posted = QMetaObject::invokeMethod(
                targetObj,
                [self, sync, cancel, r, g, b] {
                    if (self && self->probeWindow_ && !cancel->load()) {
                        CalibrationPatch p;
                        p.bits = 16, p.bitsGiven = true;
                        CalibrationPatch::Shape shape;
                        const double vals[3] = {r, g, b};
                        for (int k = 0; k < 3; ++k) shape.rgb[k] = int(std::lround(vals[k] * 65535));
                        p.shapes.push_back(shape);
                        self->probeWindow_->setPatch(p, nullptr);  // (around the screen's calibration: the display itself is measured)
                        self->probeWindow_->repaint();
                        emit self->probePatchShown(r, g, b);
                    }
                    {
                        std::lock_guard<std::mutex> lock(sync->m);
                        sync->shown = true;
                    }
                    sync->cv.notify_all();
                },
                Qt::QueuedConnection);
            if (!posted) return false;
            std::unique_lock<std::mutex> lock(sync->m);
            sync->cv.wait(lock, [&] { return sync->shown || sync->cancelled || cancel->load(); });
            return !sync->cancelled && !cancel->load();
        };
        auto progress = [=](double f) {
            if (cancel->load()) return;
            QMetaObject::invokeMethod(
                targetObj,
                [self, cancel, f] {
                    if (self && !cancel->load()) self->probeStatus_->setText(tr("Measuring: %1 %").arg(int(f * 100)));
                },
                Qt::QueuedConnection);
        };
        ProbeCalibration cal;
        std::string error;
        const bool ok = calibrateWithProbe(prog, show, cal, cancel.get(), &error, progress);
        done->store(true);
        QMetaObject::invokeMethod(
            targetObj,
            [self, cancel, ok, cal, error, target, name] {
                eraseProbeSync(cancel);
                if (!self) return;
                if (self->probeThread_.joinable()) self->probeThread_.join();
                if (self->probeWindow_) self->probeWindow_->hide();
                self->probeMeasure_->setText(tr("Measure"));
                bool saved = false;
                if (ok && cal.lut) {
                    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/Calibration");
                    QDir().mkpath(dir);
                    QString safe = name;
                    for (QChar& c : safe)
                        if (!c.isLetterOrNumber()) c = QLatin1Char('-');
                    const QString when = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH-mm-ss"));
                    const QString file = dir + QStringLiteral("/%1 probe %2.cube").arg(safe, when);
                    std::string why;
                    QString setWhy;
                    if (!writeCubeLut(*cal.lut, file.toStdString(), "Montage probe calibration", &why))
                        self->probeStatus_->setText(tr("The LUT could not be saved: %1").arg(QString::fromStdString(why)));
                    else if (!DisplayCalibration::instance().setLutPath(target, file, &setWhy))
                        self->probeStatus_->setText(setWhy);
                    else {
                        saved = true;
                        self->probeStatus_->setText(tr("Calibrated: ΔE2000 %1 on average (at most %2), uncalibrated %3 (at most %4). Saved as %5.")
                                                        .arg(cal.meanAfter, 0, 'f', 2)
                                                        .arg(cal.maxAfter, 0, 'f', 2)
                                                        .arg(cal.meanBefore, 0, 'f', 2)
                                                        .arg(cal.maxBefore, 0, 'f', 2)
                                                        .arg(QDir::toNativeSeparators(file)));
                    }
                } else {
                    self->probeStatus_->setText(cancel->load() ? tr("Stopped") : QString::fromStdString(error));
                }
                emit self->probeFinished(saved);
            },
            Qt::QueuedConnection);
    });
}

void MonitorCalibrationDialog::addLutRow(int row, const QString& label, const QString& target, const QString& tip) {
    auto* name = new QLabel(label, this);
    name->setToolTip(tip);
    luts_->addWidget(name, row, 0);
    const QString path = DisplayCalibration::instance().lutPath(target);
    const QString error = DisplayCalibration::instance().error(target);
    auto* file = new QLabel(path.isEmpty() ? tr("None") : QFileInfo(path).fileName(), this);
    file->setObjectName(QStringLiteral("lutFile:") + target);
    file->setToolTip(path.isEmpty() ? tip : QDir::toNativeSeparators(path) + (error.isEmpty() ? QString() : QStringLiteral("\n") + error));
    if (!error.isEmpty()) {
        file->setText(tr("%1 (cannot be read)").arg(file->text()));
        file->setStyleSheet(QStringLiteral("color: #e05050;"));
    }
    luts_->addWidget(file, row, 1);
    auto* choose = new QPushButton(tr("Choose…"), this);
    choose->setObjectName(QStringLiteral("lutChoose:") + target);
    connect(choose, &QPushButton::clicked, this, [this, target, path] {
        const QString dir = path.isEmpty() ? QDir::homePath() : QFileInfo(path).absolutePath();
        const QString f = QFileDialog::getOpenFileName(this, tr("Calibration LUT"), dir,
                                                       tr("Calibration LUTs (*.cube *.3dl *.clf *.ctf);;All files (*)"));
        if (f.isEmpty()) return;
        QString why;
        if (!DisplayCalibration::instance().setLutPath(target, f, &why)) QMessageBox::warning(this, windowTitle(), why);
    });
    luts_->addWidget(choose, row, 2);
    auto* clear = new QPushButton(tr("None"), this);
    clear->setObjectName(QStringLiteral("lutClear:") + target);
    clear->setEnabled(!path.isEmpty());
    connect(clear, &QPushButton::clicked, this, [target] { DisplayCalibration::instance().setLutPath(target, QString()); });
    luts_->addWidget(clear, row, 3);
}

void MonitorCalibrationDialog::fillLuts() {
    while (QLayoutItem* item = luts_->takeAt(0)) {
        if (QWidget* w = item->widget()) w->deleteLater();
        delete item;
    }
    int row = 0;
    const QList<QScreen*> screens = QGuiApplication::screens();
    for (int i = 0; i < screens.size(); ++i) {
        const QRect g = screens[i]->geometry();
        const QString name = tr("Screen %1: %2 (%3 × %4)").arg(i + 1).arg(screens[i]->name()).arg(g.width()).arg(g.height());
        addLutRow(row++, name, DisplayCalibration::screenTarget(screens[i]),
                  tr("The viewers and full-screen output on this display (their Rec. 709 pictures)"));
        addLutRow(row++, tr("%1, HDR viewer").arg(name), DisplayCalibration::screenTarget(screens[i], true),
                  tr("The HDR viewer on this display: a LUT made for a PQ signal in BT.2020 primaries"));
    }
    if (output_ && output_->running()) {
        addLutRow(row++, tr("Reference output: %1").arg(QString::fromStdString(output_->device().name)), output_->calibrationTarget(),
                  tr("The signal sent to this device (in its own colour: BT.709, BT.2020, PQ or HLG)"));
    } else {
        auto* note = new QLabel(tr("Start the reference output to choose its LUT."), this);
        note->setEnabled(false);
        luts_->addWidget(note, row++, 0, 1, 4);
    }
    if (bypass_) bypass_->setChecked(DisplayCalibration::instance().bypassed());
}

void MonitorCalibrationDialog::fillTargets() {
    const QVariant was = target_->currentData();
    target_->clear();
    const QList<QScreen*> screens = QGuiApplication::screens();
    for (int i = 0; i < screens.size(); ++i) target_->addItem(tr("Screen %1: %2").arg(i + 1).arg(screens[i]->name()), i);
    target_->addItem(tr("Reference output"), -1);
    const int at = was.isValid() ? target_->findData(was) : -1;
    if (at >= 0) target_->setCurrentIndex(at);
}

void MonitorCalibrationDialog::refreshPatch() {
    const bool on = generator_->active();
    startStop_->setText(on ? tr("Stop") : tr("Start"));
    host_->setEnabled(!on);
    port_->setEnabled(!on);
    target_->setEnabled(!on);
    through_->setEnabled(!on);
    status_->setText(generator_->status());
}

}  // namespace montage
