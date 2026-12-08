// Montage — proposed edits in the window (core/ProposedEdit.h): a plan a script or an agent's tool offers waits in a
// bar over the timeline, hidden while none waits. The editor previews it in the Program monitor (a temporary cut: the
// project and the timeline stay as they are), uses it (one undo step, as a new version of the cut unless the proposer
// asked for the current one), dismisses it for good, or sets it aside. Agents and scripts offer plans with the agent
// link's montage_offer_edit and read what became of them with its "status".
#pragma once

#include <QByteArray>
#include <QFrame>
#include <QJsonObject>
#include <QString>
#include <deque>
#include <functional>
#include <map>
#include <string>

#include "core/ProposedEdit.h"

class QLabel;
class QPushButton;

namespace montage {

class EditorState;
class PlaybackController;

class ProposalBar : public QFrame {
    Q_OBJECT
public:
    // `restoreProgram` puts the Program monitor back on the open sequence after a preview.
    ProposalBar(EditorState* state, PlaybackController* program, std::function<void()> restoreProgram, QWidget* parent = nullptr);

    // Puts the plan before the editor (after any already waiting); false, with why, when it does not check in the open
    // project or its fingerprint was dismissed.
    bool offer(const proposal::EditPlan& plan, QString* why = nullptr);
    int waiting() const { return int(queue_.size()); }
    const proposal::EditPlan* current() const { return queue_.empty() ? nullptr : &queue_.front().plan; }

    // The first plan waiting, shown in the Program monitor (or not).
    bool preview(bool on);
    bool previewing() const { return previewing_; }
    // Uses it in one undo step; the sequence holding its cut (0 when none could be made).
    Id use();
    // Dismissed for good (its fingerprint kept in the user's store).
    void dismiss();
    // Put aside for now: not used, not dismissed.
    void setAside();
    // What became of a plan offered here: "waiting", "used", "dismissed", "set aside", "withdrawn" (another project
    // was opened before it was answered; "" for one never offered).
    QString statusOf(const std::string& fingerprint) const;

    // The agent link's montage_offer_edit.
    static QByteArray toolJson();
    QString runTool(const QJsonObject& args, QJsonObject& structured, bool& isError);

signals:
    void changed();

private:
    struct Offered {
        proposal::EditPlan plan;
        std::string fingerprint;
        uint64_t generation = 0;  // the project it was offered in (EditorState::projectGeneration) and its file
        QString file;
    };
    // Whether `o` was offered in the project open now (its ids name the same media and sequences).
    bool sameProject(const Offered& o) const;
    // Offers made in another project are withdrawn; the bar shows what is left as it is now.
    void followProject();
    void showFirst();
    void next(const QString& outcome);

    EditorState* state_;
    PlaybackController* program_;
    std::function<void()> restoreProgram_;
    std::deque<Offered> queue_;
    std::map<std::string, QString> outcomes_;
    bool previewing_ = false;
    QLabel* text_ = nullptr;
    QPushButton* preview_ = nullptr;
    QPushButton* use_ = nullptr;
    QPushButton* dismiss_ = nullptr;
    QPushButton* aside_ = nullptr;
};

}  // namespace montage
