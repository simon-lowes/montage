// Montage — Simple mode's background analysis: while Simple mode is on, every media item not yet analysed, and each
// one added, is analysed once in the background through the job store (DialogJobs.h): where its shots change, how
// loud and lively each half second is and how loud it is overall, a music file's beats and bars, and, when their
// models are on this computer, what is said, a sentence for each shot and the visual search index. The results go
// into the project as it is (no undo step) and are saved with it (core/StoredAnalysis.h), so a file is analysed once
// and stays analysed when the project is opened again. The analyses that need no model run first, so the ideas that
// use them show straight away; nothing is ever downloaded from here.
//
// The models are offered once, in one prompt (offerSimpleModels): every optional model not yet on this computer, what
// each is for, its size and its weights' licence, and the total. Each download is checked against its SHA-256, and
// only models whose licence Montage accepts are offered (media/ModelFiles.h modelLicenceAccepted).
#pragma once

#include <QDialog>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <cstdint>
#include <map>
#include <memory>
#include <vector>

#include "core/StoredAnalysis.h"
#include "media/ModelFiles.h"

class QLabel;
class QProgressBar;
class QPushButton;
class QWidget;

namespace montage {

class EditorState;
class ModelPackDownload;

// The kind's name in the job store.
inline constexpr const char* kSimpleAnalysisKind = "simple-analysis";
void registerSimpleAnalysisTaskKind();

// Whether this analysis can run on this computer now: no model needed, or its model is downloaded and this build
// can run it.
bool simpleAnalysisAvailable(AnalysisKind k);

class SimpleAnalysis : public QObject {
    Q_OBJECT
public:
    // `window`: whose job store the analyses run in (DialogJobs::of).
    SimpleAnalysis(EditorState* state, QWidget* window);
    ~SimpleAnalysis() override;

    // On while Simple mode is shown: analyses what is not yet analysed now and whatever is added later. Off stops what
    // runs (what it finished is kept) and queues nothing more; on again asks again for what was stopped by hand.
    // Another project opened stops what was asked for the one before. The analyses run as background work
    // (DialogJobs.h TaskKind::background): they never keep a task the user started waiting.
    void setActive(bool on);
    bool active() const { return active_; }
    // Looks for media that wants analysing now (it also looks by itself whenever the project changes, and after
    // models are downloaded).
    void rescan();
    // Analyses waiting or running (one for each file and analysis).
    int pending() const;
    // Analyses run (not passed over) in this process, over every window: for tests that check a file is analysed once.
    static int runs();

signals:
    // The item's analysis results changed (ideas that use them may be made now).
    void analysed(montage::Id media);
    // Once after the analysed() signals of one look (for whoever refreshes once for them all).
    void analysedBatch();
    // Nothing is waiting any more.
    void idle();
    // A model file found at another address has been checked (what is missing may have changed).
    void modelsChecked();

private:
    void projectChanged();
    void taskEnded(const QString& id);
    void stopAll();     // stops this window's analyses (what they finished is kept)
    void newProject();  // another project is open

    QPointer<EditorState> state_;
    QPointer<QWidget> window_;
    bool active_ = false;
    uint64_t generation_ = 0;                    // of the project the analyses are for (EditorState::projectGeneration)
    QTimer scan_, offlineLook_;
    QSet<QString> queued_;                       // "<media id>:<path>:<analysis>" running or waiting
    QSet<QString> heldBack_;                     // asked for and not made (stopped by hand...): not asked again for now
    std::map<QString, QStringList> tasks_;       // task id -> its keys
    struct Seen {
        const void* analysis = nullptr;
        const void* transcript = nullptr;
        const void* visual = nullptr;
        size_t shots = 0;
    };
    std::map<Id, Seen> seen_;
};

// The optional models Simple mode can use, in the order offered: the speech model (what is said), the picture
// description model (each shot in a sentence), the visual search model (themes), and the language model (titles and
// themes in words). Those this build cannot run are left out.
struct OptionalModel {
    ModelPack pack;
    QString what;  // what it is for, a sentence
};
std::vector<OptionalModel> simpleModels();
// Those not yet on this computer (whose licence is accepted). Without `wait`, the speech model downloaded by the
// Transcribe dialog counts as missing until its file has been checked (off the window's thread; then
// SimpleAnalysis::modelsChecked).
std::vector<OptionalModel> missingSimpleModels(bool wait = false);
bool simpleModelsMissing();
int64_t missingSimpleModelBytes();

// The one prompt: lists `models` with what each is for, its size and licence, and the total; Download fetches them one
// after another (each checked against its SHA-256 before it is kept), Not now closes it. A model whose licence is not
// accepted is named but never fetched.
class ModelOfferDialog : public QDialog {
    Q_OBJECT
public:
    explicit ModelOfferDialog(std::vector<OptionalModel> models, QWidget* parent = nullptr);
    ~ModelOfferDialog() override;
    // Starts the downloads (the Download button).
    void download();
    bool downloading() const { return bool(current_); }
    // Every offered model is now on this computer.
    bool allInstalled() const;
    QStringList errors() const { return errors_; }
    // The models offered (licence accepted) and those named but not offered.
    const std::vector<OptionalModel>& offered() const { return offered_; }
    const std::vector<OptionalModel>& refused() const { return refused_; }
    int64_t totalBytes() const;

signals:
    void downloadsFinished(bool ok);

private:
    void next();
    void finish();

    std::vector<OptionalModel> offered_, refused_;
    size_t index_ = 0;
    int64_t done_ = 0;
    ModelPackDownload* current_ = nullptr;
    bool stopped_ = false;
    QStringList errors_;
    QLabel* status_ = nullptr;
    QProgressBar* bar_ = nullptr;
    QPushButton* downloadButton_ = nullptr;
    QPushButton* closeButton_ = nullptr;
};

// Shows the prompt for the models still missing (nothing when none is) and waits for it. True when, afterwards, none is
// missing. Windows' background analyses look again for what the new models can do.
bool offerSimpleModels(QWidget* parent);

}  // namespace montage
