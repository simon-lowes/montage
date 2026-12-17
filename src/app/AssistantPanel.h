// Montage — the Assistant panel (Window › Assistant): a conversation with a language model that edits the open
// project with Montage's tools (app/Assistant.h). Each tool it runs is listed as it goes, every change is an undo
// step, and Stop drops a request mid-way. Settings choose Claude (Anthropic's API) or an OpenAI-compatible endpoint
// (OpenAI, or a local Ollama, LM Studio or llama.cpp server), the model and the key.
// Plan First shows the model's plan before anything changes: each step is ticked to approve it, Carry Out Approved
// Steps runs them (each one undo step), and Revert Plan takes the whole plan back in one click.
#pragma once

#include <QWidget>

class QCheckBox;
class QGroupBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QTextBrowser;

namespace montage {

class AssistantSession;
class LiveLink;

class AssistantPanel : public QWidget {
    Q_OBJECT
public:
    AssistantPanel(LiveLink* link, QWidget* parent = nullptr);
    AssistantSession* session() const { return session_; }
    void ask(const QString& text);  // as if typed and sent
    QString transcriptText() const;
    bool settingsDialog();          // true when changed
    // The plan's buttons, as clicked (false, with the reason logged, when refused).
    bool runPlan();
    bool revertPlan();

private:
    void append(const QString& who, const QString& html, const QString& colour);
    void refreshHeader();
    void refreshPlan();

    AssistantSession* session_;
    QLabel* header_ = nullptr;
    QTextBrowser* log_ = nullptr;
    QLineEdit* input_ = nullptr;
    QPushButton* send_ = nullptr;
    QPushButton* stop_ = nullptr;
    QCheckBox* planFirst_ = nullptr;
    QGroupBox* planBox_ = nullptr;
    QLabel* planSummary_ = nullptr;
    QListWidget* planSteps_ = nullptr;
    QPushButton* runPlan_ = nullptr;
    QPushButton* revertPlan_ = nullptr;
    QPushButton* discardPlan_ = nullptr;
    int shownPlan_ = 0;      // the plan number last listed
    bool listing_ = false;   // (filling the list: its changes are not the editor's)
};

}  // namespace montage
