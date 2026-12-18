// Montage — File › Tethered Capture (see TetherDialog.h).
#include "TetherDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QVBoxLayout>
#include <QtConcurrent>
#include <utility>

#include "EditorState.h"
#include "Settings.h"
#include "media/Decoder.h"

namespace montage {

TetherDialog::TetherDialog(EditorState* state, QWidget* parent) : QDialog(parent), state_(state) {
    setObjectName(QStringLiteral("tetherDialog"));
    setWindowTitle(tr("Tethered Capture"));
    QSettings s = appSettings();
    auto* form = new QFormLayout;
    program_ = new QLineEdit(s.value(QStringLiteral("tether/program"), QStringLiteral("gphoto2")).toString(), this);
    program_->setObjectName(QStringLiteral("tetherProgram"));
    program_->setToolTip(tr("gphoto2, installed separately: it talks to the camera"));
    form->addRow(tr("Program:"), program_);
    auto* cameraRow = new QHBoxLayout;
    camera_ = new QComboBox(this);
    camera_->setObjectName(QStringLiteral("tetherCamera"));
    camera_->addItem(tr("The first camera found"), QString());
    cameraRow->addWidget(camera_, 1);
    detect_ = new QPushButton(tr("Detect"), this);
    detect_->setObjectName(QStringLiteral("tetherDetect"));
    connect(detect_, &QPushButton::clicked, this, [this] { detect(); });
    cameraRow->addWidget(detect_);
    form->addRow(tr("Camera:"), cameraRow);
    auto* folderRow = new QHBoxLayout;
    const QString pictures = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    folder_ = new QLineEdit(s.value(QStringLiteral("tether/folder"), QDir(pictures).filePath(QStringLiteral("Tethered"))).toString(), this);
    folder_->setObjectName(QStringLiteral("tetherFolder"));
    folderRow->addWidget(folder_, 1);
    auto* browse = new QPushButton(tr("Choose…"), this);
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString d = QFileDialog::getExistingDirectory(this, tr("Folder for the shots"), folder_->text());
        if (!d.isEmpty()) folder_->setText(d);
    });
    folderRow->addWidget(browse);
    form->addRow(tr("Save to:"), folderRow);
    bin_ = new QLineEdit(tr("Tethered"), this);
    bin_->setObjectName(QStringLiteral("tetherBin"));
    form->addRow(tr("Bin:"), bin_);
    live_ = new QCheckBox(tr("Live view"), this);
    live_->setObjectName(QStringLiteral("tetherLiveView"));
    live_->setToolTip(tr("The camera's live picture, where it gives one"));
    connect(live_, &QCheckBox::toggled, this, [this](bool on) { setLiveView(on); });
    form->addRow(QString(), live_);

    picture_ = new QLabel(this);
    picture_->setObjectName(QStringLiteral("tetherPicture"));
    picture_->setMinimumSize(320, 213);
    picture_->setAlignment(Qt::AlignCenter);
    picture_->setText(tr("No live view"));
    status_ = new QLabel(this);
    status_->setObjectName(QStringLiteral("tetherStatus"));
    status_->setWordWrap(true);
    count_ = new QLabel(this);

    auto* buttons = new QHBoxLayout;
    start_ = new QPushButton(tr("Start"), this);
    start_->setObjectName(QStringLiteral("tetherStart"));
    connect(start_, &QPushButton::clicked, this, [this] { running() ? stop() : (void)start(); });
    capture_ = new QPushButton(tr("Take Shot"), this);
    capture_->setObjectName(QStringLiteral("tetherCapture"));
    capture_->setToolTip(tr("Take a shot with the camera (its own shutter button works too)"));
    connect(capture_, &QPushButton::clicked, this, [this] { capture(); });
    buttons->addWidget(start_);
    buttons->addWidget(capture_);
    buttons->addStretch();
    buttons->addWidget(count_);

    auto* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(picture_, 1);
    layout->addLayout(buttons);
    layout->addWidget(status_);
    refresh();
}

TetherDialog::~TetherDialog() {
    if (session_) session_->stop();  // (what it still sends finds the dialog gone)
}

void TetherDialog::setProgram(const QString& program) { program_->setText(program); }
void TetherDialog::setFolder(const QString& dir) { folder_->setText(dir); }
void TetherDialog::setBin(const QString& bin) { bin_->setText(bin); }

QString TetherDialog::statusText() const { return status_->text(); }

QImage TetherDialog::liveFrame() const { return session_ ? session_->liveFrame() : QImage(); }

bool TetherDialog::detect() {
    if (detecting_) return false;
    detecting_ = true;
    detect_->setEnabled(false);
    status_->setText(tr("Looking for cameras…"));
    QPointer<TetherDialog> self(this);
    const std::string program = program_->text().toStdString();
    QFutureWatcher<std::pair<std::vector<TetherCamera>, std::string>> watcher;
    QEventLoop wait;
    connect(&watcher, &QFutureWatcherBase::finished, &wait, &QEventLoop::quit);
    watcher.setFuture(QtConcurrent::run([program] {
        std::string err;
        std::vector<TetherCamera> found = detectTetherCameras(program, &err);
        return std::make_pair(std::move(found), std::move(err));
    }));
    if (!watcher.isFinished()) wait.exec();
    if (!self) return false;  // (closed for good meanwhile)
    detecting_ = false;
    const auto [cameras, err] = watcher.result();
    refresh();
    const QString chosen = camera_->currentData().toString();
    camera_->clear();
    camera_->addItem(tr("The first camera found"), QString());
    for (const TetherCamera& c : cameras)
        camera_->addItem(QStringLiteral("%1 (%2)").arg(QString::fromStdString(c.model), QString::fromStdString(c.port)), QString::fromStdString(c.port));
    // (the camera chosen before kept; else the only one found)
    if (const int i = chosen.isEmpty() ? -1 : camera_->findData(chosen); i >= 0) camera_->setCurrentIndex(i);
    else if (cameras.size() == 1) camera_->setCurrentIndex(1);
    status_->setText(!err.empty() ? QString::fromStdString(err)
                     : cameras.empty() ? tr("No camera found: is it on, plugged in, and not mounted as a drive?")
                                       : tr("%n camera(s) found", nullptr, int(cameras.size())));
    return !cameras.empty();
}

bool TetherDialog::start() {
    if (running()) return true;
    TetherSettings s;
    s.program = program_->text().trimmed().toStdString();
    s.port = camera_->currentData().toString().toStdString();
    s.folder = QDir::cleanPath((overLink_ && !linkFolder_.isEmpty() ? linkFolder_ : folder_->text()).trimmed()).toStdString();
    s.liveView = live_->isChecked();
    if (s.program.empty()) s.program = "gphoto2";
    binName_ = bin_->text().trimmed();
    if (!session_) session_ = std::make_unique<TetherSession>();
    QPointer<TetherDialog> self(this);
    session_->onShot = [self](const TetherShot& shot) {
        QMetaObject::invokeMethod(qApp, [self, shot] {
            if (self) self->land(shot);
        }, Qt::QueuedConnection);
    };
    session_->onLiveFrame = [self] {
        QMetaObject::invokeMethod(qApp, [self] {
            if (!self || !self->session_) return;
            const QImage img = self->session_->liveFrame();
            if (img.isNull()) return;
            self->picture_->setPixmap(QPixmap::fromImage(img.scaled(self->picture_->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation)));
            emit self->liveFrameShown();
        }, Qt::QueuedConnection);
    };
    session_->onEnded = [self](const std::string& error) {
        QMetaObject::invokeMethod(qApp, [self, error] {
            if (self) self->ended(QString::fromStdString(error));
        }, Qt::QueuedConnection);
    };
    std::string err;
    if (!session_->start(s, &err)) {
        status_->setText(QString::fromStdString(err));
        refresh();
        return false;
    }
    if (!overLink_) {  // (what the agent link starts is not remembered for the next session)
        QSettings st = appSettings();
        st.setValue(QStringLiteral("tether/program"), program_->text().trimmed());
        st.setValue(QStringLiteral("tether/folder"), folder_->text().trimmed());
    }
    shots_ = 0;
    status_->setText(tr("Tethered: shots taken on the camera or here land in the bin \"%1\"").arg(binName_));
    refresh();
    return true;
}

void TetherDialog::stop() {
    if (session_) session_->stop();
}

void TetherDialog::capture() {
    if (running()) session_->capture();
}

void TetherDialog::setLiveView(bool on) {
    if (live_->isChecked() != on) live_->setChecked(on);  // (comes back here)
    if (session_) session_->setLiveView(on);
    if (!on) picture_->setText(tr("No live view"));
}

// A shot saved: into the bin, with what its file says of it.
void TetherDialog::land(const TetherShot& shot) {
    MediaItem m;
    std::string err;
    if (!probeMedia(shot.path, m, &err)) {
        status_->setText(tr("Shot %1 could not be read: %2").arg(shot.number).arg(QString::fromStdString(err)));
        return;
    }
    m.bin = binName_.toStdString();
    for (const auto& [k, v] : shot.metadata) m.metadata.emplace(k, v);
    if (m.created.empty()) m.created = shot.created;
    Id id = 0;
    const bool ok = state_->edit(tr("Tethered Shot %1").arg(QString::fromStdString(m.name)), [&](Project& p, Sequence&) {
        m.id = id = p.newId();
        p.media.push_back(m);
        return true;
    });
    if (!ok) {
        status_->setText(tr("Shot %1 could not be added to the project").arg(shot.number));
        return;
    }
    state_->startAudioDecode(m);
    ++shots_;
    imported_.push_back(id);
    status_->setText(tr("Shot %1: %2").arg(shot.number).arg(QString::fromStdString(m.name)));
    refresh();
    emit shotImported(id);
}

void TetherDialog::ended(const QString& error) {
    status_->setText(error.isEmpty() ? tr("Stopped after %n shot(s)", nullptr, shots_) : error);
    picture_->setText(tr("No live view"));
    if (!error.isEmpty()) state_->message(tr("Tethered capture ended: %1").arg(error), 8000);
    refresh();
    emit sessionEnded(error);
}

void TetherDialog::refresh() {
    const bool on = running();
    start_->setText(on ? tr("Stop") : tr("Start"));
    capture_->setEnabled(on);
    for (QWidget* w : {static_cast<QWidget*>(program_), static_cast<QWidget*>(folder_), static_cast<QWidget*>(bin_),
                       static_cast<QWidget*>(camera_), static_cast<QWidget*>(detect_)})
        w->setEnabled(!on);
    detect_->setEnabled(!on && !detecting_);
    count_->setText(tr("%n shot(s)", nullptr, shots_));
}

// ---- The agent link's tool

QByteArray TetherDialog::toolJson() {
    return QByteArrayLiteral(R"json({"name":"montage_tethered_capture","title":"Tethered capture (stills from a camera on USB)",
"description":"A stills camera on USB taking shots straight into the project, through gphoto2 (installed separately, run as its own program; which program is chosen in File > Tethered Capture, not here), as File > Tethered Capture does. \"detect\": the cameras found (model, port). \"start\": port (\"\" the first camera), folder (where shots are saved), bin (default Tethered), live_view; shots taken with the camera's own shutter button land too. \"capture\": a shot. \"live_view\" (on): the camera's live picture, where it gives one. \"stop\" and \"status\" (running, shots, the media made in order, live_view, status: why a session ended, e.g. the camera unplugged). Each shot lands in the bin in order with its Exif (camera, lens, iso, shutter, aperture, focal_length, when taken), one undo step each.",
"inputSchema":{"type":"object","properties":{
"action":{"type":"string","enum":["detect","start","capture","live_view","stop","status"]},
"port":{"type":"string"},"folder":{"type":"string"},"bin":{"type":"string"},
"live_view":{"type":"boolean"},"on":{"type":"boolean"}},"required":["action"]}})json");
}

QString TetherDialog::runTool(const QJsonObject& args, QJsonObject& structured, bool& isError) {
    isError = false;
    const QString action = args.value("action").toString();
    // The agent link runs only the gphoto2 the person chose here: a program named over it would be run, and kept for
    // their next session.
    if (args.contains("program")) {
        isError = true;
        return tr("The program run for tethered capture is chosen in File › Tethered Capture, not over the agent link");
    }
    if (action == QLatin1String("detect")) {
        detect();
        QJsonArray cams;
        for (int i = 1; i < camera_->count(); ++i) cams.append(QJsonObject{{"name", camera_->itemText(i)}, {"port", camera_->itemData(i).toString()}});
        structured["cameras"] = cams;
        return statusText();
    }
    if (action == QLatin1String("start")) {
        // (its folder for this session only: the person's own stays in the dialog, and is what a Start there uses)
        linkFolder_ = args.contains("folder") ? args.value("folder").toString() : QString();
        if (args.contains("bin")) setBin(args.value("bin").toString());
        if (args.contains("live_view")) live_->setChecked(args.value("live_view").toBool());
        if (args.contains("port")) {
            const QString port = args.value("port").toString();
            int i = camera_->findData(port);
            if (i < 0) {
                camera_->addItem(port, port);
                i = camera_->count() - 1;
            }
            camera_->setCurrentIndex(i);
        }
        overLink_ = true;
        isError = !start();
        overLink_ = false;
        linkFolder_.clear();
        return statusText();
    }
    if (action == QLatin1String("capture")) {
        if (!running()) {
            isError = true;
            return tr("No tethered session is running (see \"start\")");
        }
        capture();
        return tr("Shot asked for");
    }
    if (action == QLatin1String("live_view")) {
        setLiveView(args.value("on").toBool(true));
        return live_->isChecked() ? tr("Live view on") : tr("Live view off");
    }
    if (action == QLatin1String("stop")) {
        stop();
        return statusText();
    }
    if (action == QLatin1String("status")) {
        structured["running"] = running();
        structured["shots"] = shots_;
        structured["live_view"] = session_ && session_->liveView();
        QJsonArray media;
        for (Id id : imported_) media.append(double(id));
        structured["media"] = media;
        structured["status"] = statusText();
        return statusText();
    }
    isError = true;
    return tr("Unknown action \"%1\"").arg(action);
}

}  // namespace montage
