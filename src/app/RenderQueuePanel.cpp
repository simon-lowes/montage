#include "RenderQueuePanel.h"

#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStandardPaths>
#include <QTimer>
#include <QtConcurrent>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>

#include "DialogJobs.h"
#include "FlowLayout.h"
#include "RenderQueue.h"
#include "Settings.h"
#include "WorkThreads.h"
#include "core/Preferences.h"
#include "render/BackgroundJobs.h"
#include "render/FarmServer.h"
#include "render/FarmService.h"
#include "render/FarmStore.h"

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace montage {

namespace {
constexpr const char* kKeyFile = "render-farm-server.key";
// Settings kept in the Windows registry: QSettings::fileName gives the key's name, not a file's.
bool isRegistry(const QString& settings) { return settings.startsWith(QLatin1String("\\HKEY_")); }
// The drives in this computer. (Never one of the network's: anyone who may write there could leave a key of their own, and
// one that does not answer holds the window up.)
QStringList ownDrives() {
    QStringList own;
    for (const QFileInfo& d : QDir::drives()) {
#ifdef Q_OS_WIN
        if (GetDriveTypeW(reinterpret_cast<const wchar_t*>(QDir::toNativeSeparators(d.absoluteFilePath()).utf16())) != DRIVE_FIXED) continue;
#endif
        own << d.absoluteFilePath();
    }
    return own;
}
}  // namespace

RenderQueuePanel::RenderQueuePanel(RenderQueue* queue, QWidget* parent) : QWidget(parent), queue_(queue) {
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(4, 4, 4, 4);
    list_ = new QTreeWidget(this);
    list_->setObjectName(QStringLiteral("renderQueue"));
    list_->setColumnCount(4);
    list_->setHeaderLabels({tr("Job"), tr("Preset"), tr("Output"), tr("Status")});
    list_->setRootIsDecorated(false);
    list_->setUniformRowHeights(true);
    list_->header()->setStretchLastSection(true);
    list_->header()->resizeSection(0, 180);
    list_->header()->resizeSection(1, 150);
    list_->header()->resizeSection(2, 220);
    auto* split = new QSplitter(Qt::Vertical, this);
    auto* local = new QWidget(split);
    auto* localLay = new QVBoxLayout(local);
    localLay->setContentsMargins(0, 0, 0, 0);
    localLay->addWidget(list_, 1);
    auto* row = new FlowLayout;  // (these rows wrap when the panel is docked narrow)
    auto button = [&](const QString& text, const char* name) {
        auto* b = new QPushButton(text, this);
        b->setObjectName(QString::fromLatin1(name));
        row->addWidget(b);
        return b;
    };
    start_ = button(tr("Start Queue"), "queueStart");
    stop_ = button(tr("Stop"), "queueStop");
    remove_ = button(tr("Remove"), "queueRemove");
    retry_ = button(tr("Retry"), "queueRetry");
    clear_ = button(tr("Clear Finished"), "queueClear");
    reveal_ = button(tr("Show File"), "queueReveal");
    send_ = button(tr("Send to Farm"), "queueSendToFarm");
    send_->setToolTip(tr("Send the job to the render farm, for its render nodes, and take it off this queue"));
    localLay->addLayout(row);
    auto* second = new FlowLayout;
    cancel_ = new QPushButton(tr("Cancel Job"), this);
    cancel_->setObjectName(QStringLiteral("queueCancel"));
    cancel_->setToolTip(tr("Stop the picked job (the others go on), or set a waiting one aside"));
    second->addWidget(cancel_);
    atOnce_ = new QSpinBox(this);
    atOnce_->setObjectName(QStringLiteral("queueAtOnce"));
    atOnce_->setRange(1, 16);
    atOnce_->setPrefix(tr("Render "));
    atOnce_->setSuffix(tr(" at once"));
    atOnce_->setToolTip(tr("How many jobs render side by side (each with its own progress and cancel); also how many\n"
                           "background calls MCP runs at once"));
    atOnce_->setValue(queue_->atOnce());
    // (one a facility's file locks, or the environment sets, is not changed: the box is off, saying why)
    if (const QString why = prefs::fixedBy(QStringLiteral("jobs/at_once")); !why.isEmpty()) {
        atOnce_->setEnabled(false);
        atOnce_->setToolTip(why);
    }
    connect(atOnce_, &QSpinBox::valueChanged, this, [this](int v) {
        if (!prefs::fixedBy(QStringLiteral("jobs/at_once")).isEmpty()) {
            const QSignalBlocker block(atOnce_);
            atOnce_->setValue(queue_->atOnce());
            return;
        }
        jobs::setAtOnce(v);
        queue_->setAtOnce(v);
    });
    second->addWidget(atOnce_);
    localLay->addLayout(second);
    localLay_ = localLay;

    // The render farm.
    auto* farmBox = new QWidget(split);
    auto* farmLay = new QVBoxLayout(farmBox);
    farmLay->setContentsMargins(0, 0, 0, 0);
    auto* farmRow = new FlowLayout;
    farmLabel_ = new QLabel(farmBox);
    farmLabel_->setWordWrap(true);
    farmLabel_->setObjectName(QStringLiteral("farmFolder"));
    auto* choose = new QPushButton(tr("Farm Folder…"), farmBox);
    choose->setObjectName(QStringLiteral("farmChoose"));
    choose->setToolTip(tr("A folder every computer reaches (a network share); start a render node on each with\n"
                          "montage-cli node <folder>"));
    // (Or a farm server's job database on the local network: `montage-cli farm-server`.)
    auto* server = new QPushButton(tr("Farm Server…"), farmBox);
    server->setObjectName(QStringLiteral("farmServer"));
    server->setToolTip(tr("A farm server's job database on the local network, started on one computer with\n"
                          "montage-cli farm-server --database FILE, which prints its address with its key"));
    nodes_ = new QLabel(farmBox);
    nodes_->setObjectName(QStringLiteral("farmNodes"));
    farmLay->addWidget(farmLabel_);
    farmRow->addWidget(nodes_);
    farmRow->addWidget(choose);
    farmRow->addWidget(server);
    farmLay->addLayout(farmRow);
    farmList_ = new QTreeWidget(farmBox);
    farmList_->setObjectName(QStringLiteral("farmJobs"));
    farmList_->setColumnCount(4);
    farmList_->setHeaderLabels({tr("Farm Job"), tr("Node"), tr("Output"), tr("Status")});
    farmList_->setRootIsDecorated(false);
    farmList_->setUniformRowHeights(true);
    farmList_->header()->setStretchLastSection(true);
    farmList_->header()->resizeSection(0, 180);
    farmList_->header()->resizeSection(1, 110);
    farmList_->header()->resizeSection(2, 220);
    farmLay->addWidget(farmList_, 1);
    auto* farmButtons = new FlowLayout;
    auto farmButton = [&](const QString& text, const char* name) {
        auto* b = new QPushButton(text, farmBox);
        b->setObjectName(QString::fromLatin1(name));
        farmButtons->addWidget(b);
        return b;
    };
    farmCancel_ = farmButton(tr("Cancel"), "farmCancel");
    farmRetry_ = farmButton(tr("Retry"), "farmRetry");
    farmRemove_ = farmButton(tr("Remove"), "farmRemove");
    // (beside the farm's own buttons: the queue's row is already the panel's widest)
    segments_ = new QSpinBox(farmBox);
    segments_->setObjectName(QStringLiteral("queueSegments"));
    segments_->setRange(1, 64);
    segments_->setSpecialValueText(tr("Whole"));
    segments_->setSuffix(tr(" segments"));
    segments_->setToolTip(tr("Split a job sent to the farm into segments (at cuts near equal lengths) that several nodes\n"
                             "render at once, then one joins: ProRes, DNxHR and FFV1 frame for frame, H.264, H.265 and AV1\n"
                             "with rate control per segment, and image sequences. The sound is rendered once, by the node that joins."));
    segments_->setValue(std::clamp(appSettings().value(QStringLiteral("renderFarm/segments"), 1).toInt(), 1, 64));
    connect(segments_, &QSpinBox::valueChanged, this, [](int v) { appSettings().setValue(QStringLiteral("renderFarm/segments"), v); });
    farmButtons->addWidget(segments_);
    farmLay->addLayout(farmButtons);
    split->addWidget(local);
    split->addWidget(farmBox);
    lay->addWidget(split, 1);
    farmTimer_ = new QTimer(this);
    farmTimer_->setInterval(1500);
    connect(farmTimer_, &QTimer::timeout, this, &RenderQueuePanel::readFarmLater);
    connect(&reading_, &QFutureWatcher<FarmView>::finished, this, [this] {
        // (A read of a farm since changed is dropped.)
        if (reading_.future().resultCount() && reading_.result().farm == farm_) showFarm(reading_.result());
        if (readAgain_) {
            readAgain_ = false;
            refreshFarm();
        }
    });
    connect(choose, &QPushButton::clicked, this, [this] {
        const QString f = QFileDialog::getExistingDirectory(this, tr("Render Farm Folder"), farm_);
        if (!f.isEmpty()) setFarmFolder(f);
    });
    connect(server, &QPushButton::clicked, this, [this] {
        bool ok = false;
        const QString was = FarmStore::isServer(farm_.toStdString()) ? farm_ : QString();
        const QString a = QInputDialog::getText(this, tr("Render Farm Server"), tr("The farm server's address (montage-farm://KEY@host:port):"),
                                                QLineEdit::Password, was, &ok)
                              .trimmed();
        if (!ok || a.isEmpty()) return;
        if (!FarmStore::isServer(a.toStdString())) {
            QMessageBox::warning(this, tr("Render Farm"), tr("A farm server's address starts with montage-farm://"));
            return;
        }
        setFarmFolder(a);
    });
    connect(send_, &QPushButton::clicked, this, [this] { sendToFarm(selectedJob()); });
    auto farmAction = [this](bool (*act)(const std::string&, const std::string&, std::string*)) {
        const std::string id = selectedFarmJob(), farm = farm_.toStdString();
        if (id.empty()) return;
        // (A farm server is asked on a worker: one not answering would hold the window as long as its client waits.)
        if (FarmStore::isServer(farm)) {
            ++farmBusy_;
            for (QPushButton* b : {farmCancel_, farmRetry_, farmRemove_}) b->setEnabled(false);
            auto* asking = new QFutureWatcher<std::string>(this);
            connect(asking, &QFutureWatcherBase::finished, this, [this, asking] {
                --farmBusy_;
                const std::string err = asking->result();
                asking->deleteLater();
                if (!err.empty()) farmWarning(QString::fromStdString(err));
                refreshFarm();
            });
            asking->setFuture(QtConcurrent::run([act, farm, id] {
                std::string err;
                return act(farm, id, &err) ? std::string() : err.empty() ? std::string("The farm server could not be asked") : err;
            }));
            return;
        }
        std::string err;
        if (!act(farm, id, &err)) QMessageBox::warning(this, tr("Render Farm"), QString::fromStdString(err));
        refreshFarm();
    };
    connect(farmCancel_, &QPushButton::clicked, this, [farmAction] { farmAction(&cancelFarmJob); });
    connect(farmRetry_, &QPushButton::clicked, this, [farmAction] { farmAction(&retryFarmJob); });
    connect(farmRemove_, &QPushButton::clicked, this, [farmAction] { farmAction(&removeFarmJob); });
    connect(farmList_, &QTreeWidget::itemSelectionChanged, this, &RenderQueuePanel::refreshFarm);
    connect(start_, &QPushButton::clicked, queue_, &RenderQueue::start);
    connect(stop_, &QPushButton::clicked, queue_, &RenderQueue::stop);
    connect(cancel_, &QPushButton::clicked, this, [this] { queue_->cancel(selectedJob()); });
    connect(remove_, &QPushButton::clicked, this, [this] { queue_->remove(selectedJob()); });
    connect(retry_, &QPushButton::clicked, this, [this] { queue_->retry(selectedJob()); });
    connect(clear_, &QPushButton::clicked, queue_, &RenderQueue::clearFinished);
    connect(reveal_, &QPushButton::clicked, this, [this] {
        if (const RenderQueue::Job* j = queue_->job(selectedJob()))
            QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(QString::fromStdString(j->settings.path)).absolutePath()));
    });
    connect(list_, &QTreeWidget::itemSelectionChanged, this, &RenderQueuePanel::refresh);
    connect(queue_, &RenderQueue::changed, this, &RenderQueuePanel::refresh);
    refresh();
    // (A farm server's address kept with its key by an earlier version: the key moved into its own file.)
    QString kept = appSettings().value(QStringLiteral("renderFarm/folder")).toString();
    if (FarmStore::isServer(kept.toStdString())) {
        QUrl url(kept);
        if (!url.userInfo().isEmpty()) {
            setFarmFolder(kept);
            return;
        }
        QSettings s = appSettings();
        // (This computer's drives looked through once: a farm without a key never has a file.)
        QStringList drives;
        const QString searched = QStringLiteral("renderFarm/keySearched");
        if (isRegistry(s.fileName()) && !s.value(searched, false).toBool()) drives = ownDrives();
        const QByteArray key = keptFarmServerKey(s.fileName(), QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation), drives);
        if (!drives.isEmpty() && (key.isEmpty() || QFileInfo::exists(farmServerKeyFile()))) s.setValue(searched, true);
        if (!key.isEmpty()) url.setUserInfo(QString::fromLatin1(key)), kept = url.toString();
    }
    setFarmFolder(kept);
}

QString RenderQueuePanel::farmServerKeyFile() {
    return farmServerKeyFile(appSettings().fileName(), QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation));
}

QString RenderQueuePanel::farmServerKeyFile(const QString& settings, const QString& config) {
    return (isRegistry(settings) ? QDir(config) : QFileInfo(settings).dir()).filePath(QString::fromLatin1(kKeyFile));
}

QByteArray RenderQueuePanel::keptFarmServerKey(const QString& settings, const QString& config, const QStringList& drives) {
    const QString file = farmServerKeyFile(settings, config);
    auto read = [](const QString& path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? farmKeyText(f.read(4096)) : QByteArray();
    };
    if (const QByteArray key = read(file); !key.isEmpty()) return key;
    if (!isRegistry(settings)) return {};
    // "\HKEY_CURRENT_USER\Software\Montage\Montage": the folder it was taken to be in, on a drive.
    QString under = settings;
    under.replace(QLatin1Char('\\'), QLatin1Char('/'));
    under = under.section(QLatin1Char('/'), 1, -2);
    QByteArray key;
    QDateTime newest;
    QStringList old;
    for (const QString& drive : drives) {
        const QFileInfo fi(QDir(drive).filePath(under + QLatin1Char('/') + QString::fromLatin1(kKeyFile)));
        const QByteArray k = fi.isFile() ? read(fi.filePath()) : QByteArray();
        if (k.isEmpty()) continue;
        old << fi.filePath();
        if (key.isEmpty() || fi.lastModified() > newest) key = k, newest = fi.lastModified();
    }
    // (left where they are if it cannot be moved: it is still the key)
    if (key.isEmpty() || !writePrivateFile(file.toStdString(), key + '\n', true, true)) return key;
    for (const QString& drive : drives) {
        const QString path = QDir(drive).filePath(under + QLatin1Char('/') + QString::fromLatin1(kKeyFile));
        if (!old.contains(path) || !QFile::remove(path)) continue;
        // (and the folders made for it, unless they hold something else)
        for (QString folder = under; !folder.isEmpty() && QDir(drive).rmdir(folder);) folder = folder.section(QLatin1Char('/'), 0, -2);
    }
    return key;
}

void RenderQueuePanel::setFarmFolder(const QString& folder) {
    farm_ = folder;
    // (A farm server's key kept apart from the settings, which other users of the computer may be able to read: in a
    // file only this user may read, made so from the start.)
    if (FarmStore::isServer(folder.toStdString())) {
        const QString key = QUrl(folder).userInfo();
        // (Read and closed: Windows does not replace a file that is open.)
        const bool same = [&] {
            QFile kept(farmServerKeyFile());
            return kept.open(QIODevice::ReadOnly) && farmKeyText(kept.read(4096)) == key.toLatin1();
        }();
        if (!key.isEmpty() && !same && !writePrivateFile(farmServerKeyFile().toStdString(), key.toLatin1() + '\n', true, true))
            farmWarning(tr("The farm server's key could not be kept for next time: %1").arg(QDir::toNativeSeparators(farmServerKeyFile())));
        appSettings().setValue(QStringLiteral("renderFarm/folder"), QString::fromStdString(FarmStore::shown(folder.toStdString())));
    } else {
        appSettings().setValue(QStringLiteral("renderFarm/folder"), folder);
    }
    // (A farm server's key is never shown.)
    const bool server = FarmStore::isServer(folder.toStdString());
    farmLabel_->setText(folder.isEmpty() ? tr("No render farm folder")
                        : server     ? tr("Farm server: %1").arg(QString::fromStdString(FarmStore::shown(folder.toStdString())))
                                     : tr("Farm: %1").arg(QDir::toNativeSeparators(folder)));
    farmLabel_->setToolTip(farmLabel_->text());
    if (folder.isEmpty()) farmTimer_->stop();
    else farmTimer_->start();
    refresh();
    refreshFarm();
}

void RenderQueuePanel::setDialogJobs(DialogJobs* jobs) {
    if (tasks_ || !jobs) return;
    tasks_ = jobs;
    taskBox_ = new QWidget(this);
    auto* lay = new QVBoxLayout(taskBox_);
    lay->setContentsMargins(0, 0, 0, 0);
    taskList_ = new QTreeWidget(taskBox_);
    taskList_->setObjectName(QStringLiteral("backgroundTasks"));
    taskList_->setColumnCount(2);
    taskList_->setHeaderLabels({tr("Background Task"), tr("Status")});
    taskList_->setRootIsDecorated(false);
    taskList_->setUniformRowHeights(true);
    taskList_->header()->setStretchLastSection(true);
    taskList_->header()->resizeSection(0, 260);
    taskList_->setMaximumHeight(110);
    lay->addWidget(taskList_);
    auto* row = new QHBoxLayout;
    auto button = [&](const QString& text, const char* name, const QString& tip) {
        auto* b = new QPushButton(text, taskBox_);
        b->setObjectName(QString::fromLatin1(name));
        b->setToolTip(tip);
        row->addWidget(b);
        return b;
    };
    taskPause_ = button(tr("Pause"), "taskPause", tr("Hold the picked task where it is, or let it go on"));
    taskUp_ = button(tr("Move Up"), "taskMoveUp", tr("Run the picked waiting task before the one above it"));
    taskStop_ = button(tr("Stop Task"), "taskStop", tr("Stop the picked task: nothing is changed"));
    taskApply_ = button(tr("Apply Result"), "taskApply",
                        tr("A result kept because the project changed while its task ran: apply it now, as one undo step"));
    taskDiscard_ = button(tr("Discard"), "taskDiscard", tr("Set the picked result aside"));
    row->addStretch(1);
    lay->addLayout(row);
    localLay_->addWidget(taskBox_);
    connect(taskPause_, &QPushButton::clicked, this, [this] {
        const QString id = selectedTask();
        for (const DialogJobs::TaskInfo& t : tasks_->tasks())
            if (t.id == id) tasks_->setPaused(id, !t.paused);
    });
    connect(taskUp_, &QPushButton::clicked, this, [this] { tasks_->moveUp(selectedTask()); });
    connect(taskStop_, &QPushButton::clicked, this, [this] { tasks_->stop(selectedTask()); });
    connect(taskApply_, &QPushButton::clicked, this, [this] {
        QString said;
        if (!tasks_->applyOffered(selectedTask(), &said) && said.isEmpty()) said = tr("The result could not be applied to the project as it is now");
        if (!said.isEmpty()) emit taskSaid(said);
    });
    connect(taskDiscard_, &QPushButton::clicked, this, [this] { tasks_->discardOffered(selectedTask()); });
    connect(taskList_, &QTreeWidget::itemSelectionChanged, this, [this] { refreshTasks(); });
    connect(tasks_, &DialogJobs::tasksChanged, this, &RenderQueuePanel::refreshTasks);
    refreshTasks();
}

QString RenderQueuePanel::selectedTask() const {
    const QTreeWidgetItem* item = taskList_ ? taskList_->currentItem() : nullptr;
    return item ? item->data(0, Qt::UserRole).toString() : QString();
}

void RenderQueuePanel::refreshTasks() {
    if (!tasks_) return;
    std::vector<DialogJobs::TaskInfo> rows = tasks_->tasks();
    const size_t live = rows.size();
    for (const DialogJobs::TaskInfo& t : tasks_->offeredTasks()) rows.push_back(t);
    const QString picked = selectedTask();
    {
        const QSignalBlocker block(taskList_);
        // (rows are kept while their tasks are: only texts change as one goes on)
        while (taskList_->topLevelItemCount() > int(rows.size())) delete taskList_->takeTopLevelItem(taskList_->topLevelItemCount() - 1);
        while (taskList_->topLevelItemCount() < int(rows.size())) new QTreeWidgetItem(taskList_);
        for (size_t i = 0; i < rows.size(); ++i) {
            const DialogJobs::TaskInfo& t = rows[i];
            QTreeWidgetItem* item = taskList_->topLevelItem(int(i));
            item->setData(0, Qt::UserRole, t.id);
            item->setData(0, Qt::UserRole + 1, i >= live);
            item->setText(0, t.title);
            item->setText(1, i >= live   ? tr("Result kept: %1").arg(t.note)
                             : t.paused  ? tr("Paused at %1%").arg(int(t.progress * 100))
                             : t.running ? tr("%1%").arg(int(t.progress * 100))
                                         : tr("Waiting"));
            if (t.id == picked) taskList_->setCurrentItem(item);
        }
    }
    const QTreeWidgetItem* item = taskList_->currentItem();
    const bool offered = item && item->data(0, Qt::UserRole + 1).toBool(), running = item && !offered;
    bool waiting = false, paused = false;
    for (const DialogJobs::TaskInfo& t : tasks_->tasks())
        if (item && t.id == item->data(0, Qt::UserRole).toString()) waiting = !t.running, paused = t.paused;
    taskPause_->setEnabled(running && !waiting);
    taskPause_->setText(paused ? tr("Resume") : tr("Pause"));
    taskUp_->setEnabled(running && waiting);
    taskStop_->setEnabled(running);
    taskApply_->setEnabled(offered);
    taskDiscard_->setEnabled(offered);
    taskBox_->setVisible(!rows.empty());
}

bool RenderQueuePanel::sendToFarm(int id) {
    const RenderQueue::Job* j = queue_->job(id);
    if (!j || farm_.isEmpty() || j->status == RenderQueue::Status::Rendering || sending_.contains(id)) return false;
    // (one that had ended when Montage was started has its project read now)
    std::string unread;
    const std::shared_ptr<const Project> project = queue_->projectOf(id, &unread);
    if (!project) {
        farmWarning(tr("Not sent to the render farm: %1").arg(QString::fromStdString(unread)));
        return false;
    }
    if (FarmStore::isServer(farm_.toStdString())) {
        // (On a worker: a server not answering would hold the window as long as its client waits.)
        sending_.insert(id);
        refresh();
        const std::string farm = farm_.toStdString(), name = j->name.toStdString();
        const Id sequence = j->sequence;
        const ExportSettings settings = j->settings;
        const int stems = j->stems, segments = segments_->value();
        auto* sending = new QFutureWatcher<std::string>(this);
        connect(sending, &QFutureWatcherBase::finished, this, [this, sending, id] {
            sending_.remove(id);
            const std::string err = sending->result();
            sending->deleteLater();
            if (!err.empty()) farmWarning(tr("Not sent to the render farm: %1").arg(QString::fromStdString(err)));
            else if (const RenderQueue::Job* k = queue_->job(id); k && k->status != RenderQueue::Status::Rendering) queue_->remove(id);
            refresh();
            refreshFarm();
        });
        sending->setFuture(QtConcurrent::run(longWork(), [=] {
            std::string err;
            if (submitFarmJob(farm, name, *project, sequence, settings, stems, nullptr, &err, segments)) return std::string();
            return err.empty() ? std::string("The farm server could not be reached") : err;
        }));
        return true;
    }
    std::string err;
    if (!submitFarmJob(farm_.toStdString(), j->name.toStdString(), *project, j->sequence, j->settings, j->stems, nullptr, &err, segments_->value())) {
        QMessageBox::warning(this, tr("Render Farm"), tr("Not sent to the render farm: %1").arg(QString::fromStdString(err)));
        return false;
    }
    queue_->remove(id);
    refreshFarm();
    return true;
}

void RenderQueuePanel::farmWarning(const QString& text) {
    auto* box = new QMessageBox(QMessageBox::Warning, tr("Render Farm"), text, QMessageBox::Ok, this);
    box->setObjectName(QStringLiteral("farmWarning"));
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->open();
}

std::string RenderQueuePanel::selectedFarmJob() const {
    const QTreeWidgetItem* it = farmList_->currentItem();
    return it && it->isSelected() ? it->data(0, Qt::UserRole).toString().toStdString() : std::string();
}

void RenderQueuePanel::refreshFarm() {
    // (A farm server is read on a worker: one not answering would hold the window while its client waits for it.)
    // (One asked while a read goes is made after it, so what an action changed is shown.)
    if (FarmStore::isServer(farm_.toStdString())) {
        if (reading_.isRunning()) {
            readAgain_ = true;
            return;
        }
        const QString farm = farm_;
        reading_.setFuture(QtConcurrent::run([farm] { return FarmView{farm, farmJobs(farm.toStdString()), farmNodes(farm.toStdString())}; }));
        return;
    }
    FarmView v;
    if (!farm_.isEmpty()) v = {farm_, farmJobs(farm_.toStdString()), farmNodes(farm_.toStdString())};
    showFarm(v);
}

void RenderQueuePanel::readFarmLater() {
    // (A share can be slow: read on a worker, shown when read; skipped while the panel is hidden or a read is going.)
    if (farm_.isEmpty() || !isVisible() || reading_.isRunning()) return;
    const QString farm = farm_;
    reading_.setFuture(QtConcurrent::run([farm] { return FarmView{farm, farmJobs(farm.toStdString()), farmNodes(farm.toStdString())}; }));
}

void RenderQueuePanel::showFarm(const FarmView& view) {
    const std::string keep = selectedFarmJob();
    const std::vector<FarmJob>& jobs = view.jobs;
    bool same = farmList_->topLevelItemCount() == int(jobs.size());
    for (int i = 0; same && i < int(jobs.size()); ++i)
        same = farmList_->topLevelItem(i)->data(0, Qt::UserRole).toString().toStdString() == jobs[size_t(i)].id;
    if (!same) {
        const QSignalBlocker block(farmList_);
        farmList_->clear();
        for (const FarmJob& j : jobs) {
            auto* it = new QTreeWidgetItem(farmList_, {QString::fromStdString(j.name), {}, QDir::toNativeSeparators(QString::fromStdString(j.output)), {}});
            it->setData(0, Qt::UserRole, QString::fromStdString(j.id));
            it->setToolTip(0, tr("%1, sent by %2").arg(QString::fromStdString(j.id), QString::fromStdString(j.submittedBy)));
            it->setToolTip(2, it->text(2));
            if (j.id == keep) {
                farmList_->setCurrentItem(it);
                it->setSelected(true);
            }
        }
    }
    // The nodes answering (not stopped, their heartbeat moving here): what a waiting job may wait on.
    std::vector<FarmNodeInfo> answering;
    for (const FarmNodeInfo& n : view.nodes)
        if (n.state != "stopped" && !beats_.stale("node|" + n.name, n.beat)) answering.push_back(n);
    const FarmJob* sel = nullptr;
    for (int i = 0; i < int(jobs.size()); ++i) {
        const FarmJob& j = jobs[size_t(i)];
        if (j.id == keep) sel = &j;
        QString status;
        switch (j.state) {
            case FarmState::Waiting:
                // (Beyond every answering node's limits: said why.)
                if (const std::string why = farmJobBlocked(j, answering); !why.empty()) status = tr("Waiting: %1").arg(QString::fromStdString(why));
                else status = tr("Waiting for a node");
                break;
            case FarmState::Rendering:
                status = j.cancelRequested ? tr("Cancelling") : tr("Rendering %1%").arg(int(j.progress * 100));
                // (Its heartbeat unchanged for a minute here: a node watching the farm will take the job back.)
                if (beats_.stale(j.id + "|" + j.claim, j.beat)) status += tr(" (its node is not answering)");
                break;
            case FarmState::Done:
                status = tr("Done") + (j.encoder.empty() ? QString() : QStringLiteral(" (") + QString::fromStdString(j.encoder) + ')');
                break;
            case FarmState::Failed: status = tr("Failed: %1").arg(QString::fromStdString(j.error)); break;
            case FarmState::Cancelled: status = tr("Cancelled"); break;
        }
        QTreeWidgetItem* it = farmList_->topLevelItem(i);
        it->setText(1, QString::fromStdString(j.node));
        it->setText(3, status);
        it->setToolTip(3, status);
    }
    QStringList nodes;
    // (A node whose heartbeat has not moved for a minute here is not counted: it crashed, or its computer is off.)
    for (const FarmNodeInfo& n : answering)
        nodes << QString::fromStdString(n.name) + ": " + (n.state == "rendering" ? tr("rendering") : tr("idle")) + " (" +
                     QString::fromStdString(farmLimitsText(n.limits)) + ")";
    const int alive = int(answering.size());
    nodes_->setText(farm_.isEmpty() ? QString() : alive ? tr("%n node(s)", nullptr, alive) : tr("No nodes running"));
    nodes_->setToolTip(nodes.join('\n'));
    farmCancel_->setEnabled(!farmBusy_ && sel && (sel->state == FarmState::Waiting || (sel->state == FarmState::Rendering && !sel->cancelRequested)));
    farmRetry_->setEnabled(!farmBusy_ && sel && (sel->state == FarmState::Failed || sel->state == FarmState::Cancelled || sel->state == FarmState::Done));
    farmRemove_->setEnabled(!farmBusy_ && sel && sel->state != FarmState::Rendering);
}

int RenderQueuePanel::selectedJob() const {
    const QTreeWidgetItem* it = list_->currentItem();
    return it && it->isSelected() ? it->data(0, Qt::UserRole).toInt() : 0;
}

void RenderQueuePanel::refresh() {
    const int keep = selectedJob();
    const auto& jobs = queue_->jobs();
    // Rebuild only when the jobs change; otherwise just update the status column.
    bool same = list_->topLevelItemCount() == int(jobs.size());
    for (int i = 0; same && i < int(jobs.size()); ++i) same = list_->topLevelItem(i)->data(0, Qt::UserRole).toInt() == jobs[size_t(i)].id;
    if (!same) {
        // (Not refreshed again from inside the rebuild by its selection signals.)
        const QSignalBlocker block(list_);
        list_->clear();
        for (const auto& j : jobs) {
            auto* it = new QTreeWidgetItem(list_, {j.name, j.preset, QDir::toNativeSeparators(QString::fromStdString(j.settings.path)), {}});
            it->setData(0, Qt::UserRole, j.id);
            it->setToolTip(2, it->text(2));
            if (j.id == keep) {
                list_->setCurrentItem(it);
                it->setSelected(true);
            }
        }
    }
    for (int i = 0; i < int(jobs.size()); ++i) {
        const auto& j = jobs[size_t(i)];
        QString status;
        switch (j.status) {
            case RenderQueue::Status::Waiting: status = j.resumed ? tr("Waiting (stopped part way: renders again)") : tr("Waiting"); break;
            case RenderQueue::Status::Rendering: status = tr("Rendering %1%").arg(int(j.progress * 100)); break;
            case RenderQueue::Status::Done:
                status = tr("Done %1").arg(j.finished.toString("HH:mm")) + (j.encoder.isEmpty() ? QString() : " (" + j.encoder + ")");
                if (!j.note.isEmpty()) status += QStringLiteral("  ·  ") + j.note;
                break;
            case RenderQueue::Status::Failed: status = tr("Failed: %1").arg(j.error); break;
            case RenderQueue::Status::Cancelled: status = tr("Cancelled"); break;
        }
        list_->topLevelItem(i)->setText(3, status);
        list_->topLevelItem(i)->setToolTip(3, status);
    }
    const RenderQueue::Job* sel = queue_->job(selectedJob());
    const bool waiting = std::any_of(jobs.begin(), jobs.end(), [](const auto& j) { return j.status == RenderQueue::Status::Waiting; });
    start_->setEnabled(!queue_->running() && waiting);
    stop_->setEnabled(queue_->running());
    remove_->setEnabled(sel && sel->status != RenderQueue::Status::Rendering);
    cancel_->setEnabled(sel && (sel->status == RenderQueue::Status::Rendering || sel->status == RenderQueue::Status::Waiting));
    retry_->setEnabled(sel && (sel->status == RenderQueue::Status::Failed || sel->status == RenderQueue::Status::Cancelled ||
                               sel->status == RenderQueue::Status::Done));
    clear_->setEnabled(std::any_of(jobs.begin(), jobs.end(), [](const auto& j) { return j.status == RenderQueue::Status::Done; }));
    reveal_->setEnabled(sel != nullptr);
    send_->setEnabled(sel && !farm_.isEmpty() && sel->status != RenderQueue::Status::Rendering && sel->status != RenderQueue::Status::Done &&
                      !sending_.contains(sel->id));
}

}  // namespace montage
