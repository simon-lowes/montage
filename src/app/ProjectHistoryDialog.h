// Montage — File › Project History: the open project's saved versions (each save, the auto-saves every few minutes,
// versions kept under a name, and the project as it was before a restore; app/Recovery.h keeps them), newest first,
// with the project as it is now at the top. Pick one to compare it with now, or two to compare them with each other:
// the differences are listed clip by clip (core/VersionCompare.h), and double-clicking one compared with now goes to
// it. Restore brings the picked version back as the open project in one undo step, the project as it was kept in the
// history first; Keep Version… keeps the project as it is now under a name.
#pragma once

#include <QDialog>
#include <map>
#include <memory>
#include <vector>

#include "Recovery.h"
#include "core/VersionCompare.h"

class QLabel;
class QPushButton;
class QTableWidget;

namespace montage {

class EditorState;

class ProjectHistoryDialog : public QDialog {
    Q_OBJECT
public:
    ProjectHistoryDialog(EditorState* state, RecoveryManager* recovery, QWidget* parent = nullptr);

    void reload();
    // Rows of the list: 0 is the project as it is now, then the versions, newest first.
    int versionCount() const;
    QString versionFile(int row) const;  // "" for the project as it is now
    QString versionCell(int row, int column) const;
    enum VersionColumn { When, Kind, Name, Sequences, Clips, VersionColumns };

    // Compares two rows (the older version first, whichever order they are given in); false when one cannot be read.
    bool compare(int rowA, int rowB);
    const std::vector<VersionDifference>& differences() const { return differences_; }
    int differenceCount() const;
    QString differenceCell(int row, int column) const;
    enum DifferenceColumn { What, Sequence, Item, Track, Timecode, Details, DifferenceColumns };
    QString summary() const;
    // When the comparison's newer side is the project now: the playhead to the change and its clip selected.
    void goTo(int differenceRow);

    // Where the project's versions are kept, as the dialog says it: beside the project, or on this computer and why.
    QString whereKept() const;

    bool restore(int row, QString* error = nullptr);
    // The project as it is now kept as a version under `name`; its file ("" when it could not be written).
    QString keepVersion(const QString& name, QString* error = nullptr);

private:
    const Project* projectAt(int row, QString* error);
    void updateButtons();

    EditorState* state_;
    RecoveryManager* recovery_;
    QList<RecoveryManager::Version> versions_;
    std::map<QString, std::shared_ptr<Project>> loaded_;  // versions read, by file
    std::vector<VersionDifference> differences_;
    bool newerIsNow_ = false;
    QTableWidget* list_ = nullptr;
    QTableWidget* table_ = nullptr;
    QLabel* summary_ = nullptr;
    QLabel* where_ = nullptr;
    QPushButton* compare_ = nullptr;
    QPushButton* restore_ = nullptr;
    QPushButton* keep_ = nullptr;
};

}  // namespace montage
