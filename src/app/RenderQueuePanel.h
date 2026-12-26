// Montage — the Render Queue panel: the queued exports with their status and
// progress, and Start, Stop, Remove, Retry, Clear Finished and Show File; Cancel Job for one job, and how many render
// at once. Below them the render farm
// (render/RenderFarm.h): a folder shared with other computers, where Send to Farm puts the picked job for the render
// nodes there, its jobs and nodes shown as they go (read again on a worker every second and a half while the panel shows),
// with Cancel, Retry and Remove. Under the queue's own buttons, while there are any, the tasks the dialogs run in the
// background (DialogJobs.h).
#pragma once

#include <QFutureWatcher>
#include <QSet>
#include <QWidget>

#include "render/RenderFarm.h"

class QLabel;
class QSpinBox;
class QPushButton;
class QTimer;
class QTreeWidget;
class QVBoxLayout;

namespace montage {

class DialogJobs;
class RenderQueue;

class RenderQueuePanel : public QWidget {
    Q_OBJECT
public:
    explicit RenderQueuePanel(RenderQueue* queue, QWidget* parent = nullptr);

    // The farm's folder ("" none), kept in the settings: a farm server's address there without its key, which is kept
    // in a file beside them that only this user may read (farmServerKeyFile).
    QString farmFolder() const { return farm_; }
    void setFarmFolder(const QString& folder);
    static QString farmServerKeyFile();
    // The same for settings kept at `settings` (QSettings::fileName) and this user's configuration folder: in it when
    // the settings are in the Windows registry, whose name is not a file's; else beside them.
    static QString farmServerKeyFile(const QString& settings, const QString& config);
    // The key kept there. Earlier versions took the registry's name for a file's, so the key went into a folder of that
    // name on the drive Montage was started from: one found under any of `drives` (the last written, if several) is moved
    // to where it belongs, and those files removed.
    static QByteArray keptFarmServerKey(const QString& settings, const QString& config, const QStringList& drives);
    // The local job `id` (waiting, failed or cancelled) sent to the farm and taken off the queue; false with the error
    // shown. To a farm server it is sent on a worker (true once on its way): it leaves the queue once the server has
    // it, and a failure is shown then.
    bool sendToFarm(int id);
    void refreshFarm();
    // The dialogs' background tasks (DialogJobs.h) listed under the queue while there are any: those running or
    // waiting, with Pause, Move Up and Stop, and the results kept and offered, with Apply Result and Discard.
    void setDialogJobs(DialogJobs* jobs);

signals:
    void taskSaid(const QString& text);  // what applying a task's result did, for the status bar

private:
    struct FarmView {
        QString farm;
        std::vector<FarmJob> jobs;
        std::vector<FarmNodeInfo> nodes;
    };
    void refresh();
    void refreshTasks();
    QString selectedTask() const;
    void readFarmLater();
    void showFarm(const FarmView& view);
    int selectedJob() const;
    std::string selectedFarmJob() const;
    void farmWarning(const QString& text);  // shown without holding the window

    RenderQueue* queue_;
    DialogJobs* tasks_ = nullptr;
    QWidget* taskBox_ = nullptr;
    QTreeWidget* taskList_ = nullptr;
    QPushButton* taskPause_ = nullptr;
    QPushButton* taskUp_ = nullptr;
    QPushButton* taskStop_ = nullptr;
    QPushButton* taskApply_ = nullptr;
    QPushButton* taskDiscard_ = nullptr;
    QVBoxLayout* localLay_ = nullptr;
    QTreeWidget* list_;
    QPushButton* start_;
    QPushButton* stop_;
    QPushButton* cancel_;
    QSpinBox* atOnce_;
    QPushButton* remove_;
    QPushButton* retry_;
    QPushButton* clear_;
    QPushButton* reveal_;
    QPushButton* send_;
    QSpinBox* segments_;  // a job sent to the farm in this many (1: whole)
    QString farm_;
    QLabel* farmLabel_;
    QLabel* nodes_;
    QTreeWidget* farmList_;
    QPushButton* farmCancel_;
    QPushButton* farmRetry_;
    QPushButton* farmRemove_;
    QTimer* farmTimer_;
    FarmHeartbeats beats_;  // (rendering jobs and nodes that stopped answering)
    QFutureWatcher<FarmView> reading_;
    bool readAgain_ = false;  // a farm server read again once the read going ends
    int farmBusy_ = 0;        // Cancel, Retry or Remove asked of a farm server, on a worker
    QSet<int> sending_;       // local jobs on their way to a farm server
};

}  // namespace montage
