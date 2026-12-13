// Montage — Sequence › Conform Check: the editor's reference movie (the offline cut as signed off) laid against this
// sequence, each shot compared with it (render/ConformCheck.h). The table lists each shot's verdict (matches,
// reframed, slipped, another take, missing, no match) with what was found; double-click a row to go to it; Apply Fix puts the
// selected shots right (Apply All every one that can be), Add as Markers marks those that differ, each one undo step.
// Any other change to the project (an edit, an undo) drops the results, to be checked again. Match Transforms finds the
// position, scale and rotation of the clips selected in the timeline (else every shot) from the reference, however
// little they differ, and lists them the same way. A shot from the wrong take is offered the project's takes nearest
// the reference's picture (Take, best first). Reference in Viewer plays the reference in step with the sequence in the
// Program monitor, wiped beside it or as their difference, while the dialog is open.
#pragma once

#include <QDialog>
#include <QJsonObject>
#include <vector>

#include "render/ConformCheck.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;

namespace montage {

class EditorState;

class ConformCheckDialog : public QDialog {
    Q_OBJECT
public:
    explicit ConformCheckDialog(EditorState* state, QWidget* parent = nullptr);

    void setReference(Id media);
    void setReferenceStart(FrameTime t);
    // Runs the check as a background job (DialogJobs.h) behind its progress dialog; false when cancelled, when the
    // reference cannot be read, or when it was left to run in the background (its shots are listed when it ends).
    bool runCheck();
    // Transform matching (render/ConformCheck.h matchTransforms) on `clips` (empty: the clips selected in the timeline,
    // else every shot), as a background job like the check; its shots listed the same way.
    bool runMatchTransforms(std::vector<Id> clips = {});
    // The take a row's fix puts in: takes[take] of those offered (ConformShot::useTake); false if there is no such one.
    bool chooseTake(int row, int take);
    // Reference in Viewer: Off, Wipe or Difference, asked of the main window (conformViewRequested) for this sequence,
    // the reference and its start as set here; the dialog closing turns it off.
    void setViewMode(ConformViewMode mode);
    void setConformViewShown(const ConformView& v);  // what the viewer shows now (the dialog's control follows)
    const std::vector<ConformShot>& shots() const { return shots_; }
    void activate(int row);       // the playhead to the shot, its clip selected
    int applyFixes(bool all);     // the selected rows' fixes (all: every fixable shot), one undo step; how many
    int addMarkers();             // a marker for each shot that differs, one undo step; how many
    static int labelFor(ConformVerdict v);

signals:
    void conformViewRequested(const montage::ConformView& view);

private:
    void updateButtons();
    void forget();  // the results dropped: the sequence changed since the check (an edit, an undo)
    QJsonObject checkInput(Id reference, FrameTime referenceStart);
    bool runJob(const QString& kind, QJsonObject input);
    void showRow(int row);    // a row's cells from its shot
    void showTakes();         // the Take box for the selected row
    void requestView();       // the viewer's comparison asked for again (the mode, reference or start changed)
    QString projectToken() const;  // names the project's state as it is now
    bool showResult(const QJsonObject& result);  // a check's result (DialogTasks.h) listed

    EditorState* state_;
    Id sequence_ = 0;
    std::vector<ConformShot> shots_;
    std::vector<bool> fixed_;
    bool editing_ = false;  // our own edit (its change does not make the results stale)
    bool marked_ = false;   // markers added for these results
    bool changed_ = false;  // the project changed since the last check began
    QString jobToken_;      // names the last check begun here among the jobs in the store
    QComboBox* reference_ = nullptr;
    QLineEdit* start_ = nullptr;
    QLabel* summary_ = nullptr;
    QTableWidget* table_ = nullptr;
    QPushButton* applyButton_ = nullptr;
    QPushButton* applyAllButton_ = nullptr;
    QPushButton* markersButton_ = nullptr;
    QComboBox* take_ = nullptr;
    QComboBox* viewMode_ = nullptr;
    ConformViewMode viewShown_ = ConformViewMode::Off;
};

}  // namespace montage
