// Montage — the Assistant: the editor
// asks in words ("cut the ums from the interview", "add a lower third for Jane at 10 seconds", "make a 30-second
// version") and a language model does it with Montage's MCP tools on the open project, through the agent link
// (app/LiveLink.h), so each change is an undo step "Assistant: …". Montage brings no model: it talks to Anthropic's
// Messages API (Claude) or to any OpenAI-compatible chat endpoint (OpenAI, or a local Ollama, LM Studio or llama.cpp
// server), with the key the editor gives or ANTHROPIC_API_KEY / OPENAI_API_KEY.
//
// Plan first (setPlanMode): the model may look at the project but changes nothing; it proposes a plan of steps
// (montage_propose_plan), which the editor reads and approves step by step. Carrying out the plan asks the model for
// each approved step in turn, and each step's changes are one undo step of their own ("Assistant plan step 2: …").
// Revert Plan puts the project back as it was before the plan in one click (one undo step), keeping changes the editor
// made since where they do not touch the plan's.
#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>

#include "core/Model.h"

class QNetworkAccessManager;
class QNetworkReply;

namespace montage {

class LiveLink;

struct AssistantConfig {
    QString provider = QStringLiteral("anthropic");  // "anthropic", or "openai" for OpenAI-compatible endpoints
    QString endpoint;  // "" = the provider's own (api.anthropic.com; a local Ollama for "openai")
    QString model;     // "" = the provider's default
    QString apiKey;    // "" = from the environment
    int maxTokens = 4096;
    int maxSteps = 24;  // model turns in one request before it is stopped
    QString effectiveEndpoint() const;
    QString effectiveModel() const;
    QString effectiveKey() const;
};

// One step of a plan the model proposed, as the editor sees it.
struct AssistantPlanStep {
    enum Status { Proposed, Running, Done, Unchanged, Failed, Reverted };
    QString title, details;
    bool approved = false;  // the editor's say: only approved steps are carried out
    Status status = Proposed;
    QString undoLabel;      // the undo step it made ("" when it changed nothing)
    QString outcome;        // what the model said it did, or why it failed
    Project before, after;  // the project before and after it (once carried out), for Revert Plan
};

struct AssistantPlan {
    int number = 0;  // 0: no plan
    QString summary;
    QList<AssistantPlanStep> steps;
    // Once a step has been carried out: the project before the plan, and which project that was
    // (EditorState::projectGeneration).
    bool started = false;
    Project before;
    uint64_t generation = 0;
    // The steps of plans before this one (in this project) that were carried out and not reverted, oldest first:
    // Revert Plan takes them back too, so proposing a new plan does not lose them.
    QList<AssistantPlanStep> earlier;
    // Whether any step of it, or of an earlier plan it holds, was carried out and not reverted.
    bool carriedOut() const {
        for (const QList<AssistantPlanStep>* list : {&steps, &earlier})
            for (const AssistantPlanStep& step : *list)
                if (!step.undoLabel.isEmpty() && step.status != AssistantPlanStep::Reverted) return true;
        return false;
    }
};

class AssistantSession : public QObject {
    Q_OBJECT
public:
    explicit AssistantSession(LiveLink* link, QObject* parent = nullptr);
    ~AssistantSession() override;

    static AssistantConfig savedConfig();
    static void saveConfig(const AssistantConfig& c);
    // New settings: a request in flight is stopped, and a different service starts a new conversation (each keeps it in
    // its own form).
    void setConfig(const AssistantConfig& c);
    const AssistantConfig& config() const { return config_; }

    // A request from the editor: the model works on it (calling tools as it needs) until it answers.
    void send(const QString& text);
    // The request in flight is dropped; a tool already running finishes. A plan step's tool calls (waiting, running or
    // in the background) are dropped or not applied, so nothing of the stopped step lands after it.
    void stop();
    void clear();  // a new conversation
    bool busy() const { return busy_; }
    int toolCount() const { return int(offeredTools().size()); }

    // Plan first: requests are answered with a plan to approve rather than with changes.
    void setPlanMode(bool on) { planMode_ = on; }
    bool planMode() const { return planMode_; }
    const AssistantPlan& plan() const { return plan_; }
    bool hasPlan() const { return plan_.number > 0 && !plan_.steps.isEmpty(); }
    void approveStep(int index, bool approved);
    // Carries out the approved steps not yet done, in order, each one undo step; false (with why) when there are none
    // or the session is busy. It stops at a step that fails.
    bool runApprovedSteps(QString* why = nullptr);
    bool runningPlan() const { return runningStep_ >= 0; }
    // Puts the project back as it was before the plan (and the plans carried out before it that it holds, see
    // AssistantPlan::earlier), in one undo step; false (with why) when nothing of it was
    // carried out, another project is open, or the session is busy. Where the editor changed things since, their
    // changes stay (`kept` gets how many of the plan's changes were left because the editor changed them too).
    bool revertPlan(QString* why = nullptr, int* kept = nullptr);
    void discardPlan();
    // The tool the model proposes a plan with (in plan mode only).
    static QJsonObject planToolJson();

signals:
    void said(const QString& text);  // the model's words
    void toolStarted(const QString& title, const QJsonObject& input);
    void toolFinished(const QString& title, const QString& summary, bool isError);
    void failed(const QString& message);
    void finished();
    void busyChanged(bool busy);
    void planChanged();  // proposed, a step's approval or status changed, reverted or discarded

private:
    struct Call {
        QString id, name;
        QJsonObject input;
    };
    void request();
    void onReply(QNetworkReply* reply);
    void runCalls(QList<Call> calls, QJsonArray results);
    void done(const QString& error = QString());
    QString title(const QString& tool) const;
    bool readOnlyTool(const QString& tool) const;
    // montage_propose_plan's answer (the plan taken, or why not).
    QJsonObject takePlan(const QJsonObject& input, bool& isError);
    void startStep(int index);
    void finishStep(const QString& error);

    QPointer<LiveLink> link_;
    AssistantConfig config_;
    QNetworkAccessManager* net_ = nullptr;
    QPointer<QNetworkReply> reply_;
    // The tools as the agent link offers them (every MCP tool, on the open project), asked for when first needed: with
    // the first request, not as the program starts.
    const QJsonArray& offeredTools() const;
    mutable QJsonArray tools_;  // (what offeredTools() keeps)
    QJsonArray messages_;  // the conversation, in the provider's own form
    bool busy_ = false;
    int steps_ = 0;
    int generation_ = 0;  // bumped by stop() and clear(), so late answers are dropped
    bool planMode_ = false;
    AssistantPlan plan_;
    int plansMade_ = 0;
    int runningStep_ = -1;     // the plan step being carried out (-1: none)
    QList<int> runQueue_;      // the approved steps still to carry out in this run
    bool stepChanged_ = false;  // it changed the project
    QString stepLabel_, stepGroup_, stepSaid_;
};

}  // namespace montage
