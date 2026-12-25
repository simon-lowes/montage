// Montage — every optional model Montage can download, and the model manager on the Models page of Preferences: what
// each model is for, its size, licence and source, whether it is on this computer, and Download (carried on from where
// an earlier download stopped, each file checked against its SHA-256 before it is kept), Stop and Remove.
//
// The list is the models the features download on first use (each feature still names a missing model and offers it,
// app/ModelPacks.h); scripts/fetch-models.sh fetches the same files, by the same addresses and checksums, for CI and
// for computers that are offline (test_app modelManagerDownloadsAndChecks holds the two to each other).
#pragma once

#include <QString>
#include <QWidget>
#include <vector>

#include "media/ModelFiles.h"

class QLabel;
class QProgressBar;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace montage {

class ModelPackDownload;

struct CatalogModel {
    ModelPack pack;
    QString name;      // its name for people ("Object Mask model")
    QString what;      // the features it is for, a sentence
    QString group;     // Pictures, Sound, Speech and text, Translation
    bool runnable = true;  // this build can run it (built with ONNX Runtime, whisper.cpp...)
};

// Every model, grouped as the manager lists them. Each has its licence as an SPDX expression (pack.licence; "A AND B"
// when its files come under two).
std::vector<CatalogModel> modelCatalog();
// A licence expression for people: "MIT License and Apache License 2.0".
QString licenceText(const std::string& spdx);
// Where a model comes from, for people: the site and the project, and the revision it is pinned to
// ("huggingface.co/opencv/face_detection_yunet at 3cc26e7").
QString modelSource(const ModelPack& pack);
// Bytes of a model in its folder now: whole files, and parts of files an earlier download left.
qint64 modelBytesHere(const ModelPack& pack);
// Whether the model's folder is Montage's own (under the models folder, or the transcription models' usual one), so that Remove may delete its files.
bool modelFolderIsMontages(const ModelPack& pack);

class ModelManager : public QWidget {
    Q_OBJECT
public:
    explicit ModelManager(QWidget* parent = nullptr);
    // (the models given, in place of the catalog: for testing)
    explicit ModelManager(std::vector<CatalogModel> models, QWidget* parent = nullptr);
    ~ModelManager() override;

    QTreeWidget* list() const { return list_; }
    const std::vector<CatalogModel>& models() const { return models_; }
    // What each row says it is now ("On this computer", "Not downloaded", "Partly downloaded: 3 MB of 9 MB"...).
    QString stateOf(const QString& id) const;
    // The line under the list: what is being downloaded, or what went wrong (in words, offline said so).
    QString status() const;

    // Downloads the models with these ids, one after another (those already here are passed over). False when one
    // cannot be downloaded (not in this build, or busy already).
    bool download(const QStringList& ids);
    // Stops the download (what came is kept, to carry on from).
    void stop();
    bool busy() const { return current_ != nullptr; }
    // Deletes the model's files (and parts of them; the "base" transcription model's in both folders it may be in).
    // False, with why in status(), when its folder is one of the user's own (named by its environment variable or in
    // Preferences), or it is being downloaded.
    bool remove(const QString& id);
    // Every row shown again as the models now are (after something else downloaded one, or a folder changed).
    void refresh();

signals:
    // A download asked for is over: every model asked for is here (ok), or not, with what went wrong.
    void downloadsFinished(bool ok);

private:
    void build();
    void next();
    const CatalogModel* find(const QString& id) const;
    QTreeWidgetItem* itemFor(const QString& id) const;
    void selectionChanged();

    std::vector<CatalogModel> models_;
    QTreeWidget* list_ = nullptr;
    QLabel* status_ = nullptr;
    QProgressBar* bar_ = nullptr;
    QPushButton* download_ = nullptr;
    QPushButton* stop_ = nullptr;
    QPushButton* remove_ = nullptr;
    QStringList queue_;
    QString currentId_;
    ModelPackDownload* current_ = nullptr;
    bool stopped_ = false;
    QStringList errors_;
};

}  // namespace montage
