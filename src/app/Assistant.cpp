#include "Assistant.h"

#include <QJsonDocument>
#include <QMetaObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QUrl>
#include <set>

#include "EditorState.h"
#include "LiveLink.h"
#include "Settings.h"
#include "automation/McpServer.h"
#include "core/ProjectMerge.h"
#include "core/WorkCount.h"
#include "media/Decoder.h"

namespace montage {

namespace {

constexpr int kMaxResultChars = 24000;  // of one tool's answer, as the model sees it

const char* kSystem =
    "You are the editing assistant inside Montage, a professional video editor. You edit the project the editor has open, "
    "using Montage's tools. Leave out the \"project\" argument: the tools then work on the open project, and each change "
    "you make is one undo step the editor can take back. Start by calling montage_live_context (what is open, the "
    "playhead, the selected clips) and montage_project_info (tracks, clips with their ids, media) when you need them. "
    "Times are seconds or timecode (HH:MM:SS:FF). Look at a frame with montage_render_frame when the picture matters. "
    "Do what is asked, then say briefly what you did; ask when a request is ambiguous. Do not render or export files "
    "unless asked.";

const char* kPlanSystem =
    " Plan first is on: change nothing yet. Look at the project with the tools that only read it, as you need, then call "
    "montage_propose_plan with the steps you would take, each one a change the editor can approve or skip on its own "
    "(say in each what it changes, with names, times and clip ids), and stop there. Tools that change the project are "
    "refused until the editor has approved a plan; you are then asked to carry out each approved step in turn.";

const char* kPlanTool = "montage_propose_plan";

// The project as a plan's revert compares it: the playhead and marks set aside (playback moves them), and what the
// files say (a growing recording's length is read again outside any edit).
Project withoutMarks(Project p) {
    for (Sequence& s : p.sequences) s.playhead = 0, s.inPoint = s.outPoint = -1;
    const MediaItem blank;
    for (MediaItem& m : p.media) copyProbedFacts(m, blank, !m.subclipOf);
    return p;
}

// `p` with the playhead, marks and probed facts `now` has.
void keepMarks(Project& p, const Project& now) {
    for (Sequence& s : p.sequences)
        if (const Sequence* cur = now.findSequence(s.id)) s.playhead = cur->playhead, s.inPoint = cur->inPoint, s.outPoint = cur->outPoint;
    for (MediaItem& m : p.media)
        if (const MediaItem* cur = now.findMedia(m.id); cur && cur->path == m.path) copyProbedFacts(m, *cur, !m.subclipOf);
}

QString firstLine(const QString& text) {
    const QString line = text.section('\n', 0, 0).trimmed();
    return line.size() > 200 ? line.left(197) + QStringLiteral("...") : line;
}

}  // namespace

QString AssistantConfig::effectiveEndpoint() const {
    QString e = endpoint.trimmed();
    if (e.isEmpty()) e = provider == "openai" ? QStringLiteral("http://localhost:11434") : QStringLiteral("https://api.anthropic.com");
    while (e.endsWith('/')) e.chop(1);
    return e;
}

QString AssistantConfig::effectiveModel() const {
    if (!model.trimmed().isEmpty()) return model.trimmed();
    return provider == "openai" ? QStringLiteral("llama3.1") : QStringLiteral("claude-opus-5-5");
}

QString AssistantConfig::effectiveKey() const {
    if (!apiKey.trimmed().isEmpty()) return apiKey.trimmed();
    return QString::fromLocal8Bit(qgetenv(provider == "openai" ? "OPENAI_API_KEY" : "ANTHROPIC_API_KEY"));
}

AssistantConfig AssistantSession::savedConfig() {
    QSettings s = appSettings();
    AssistantConfig c;
    c.provider = s.value(QStringLiteral("assistant/provider"), c.provider).toString();
    c.endpoint = s.value(QStringLiteral("assistant/endpoint")).toString();
    c.model = s.value(QStringLiteral("assistant/model")).toString();
    c.apiKey = s.value(QStringLiteral("assistant/apiKey")).toString();
    return c;
}

void AssistantSession::saveConfig(const AssistantConfig& c) {
    QSettings s = appSettings();
    s.setValue(QStringLiteral("assistant/provider"), c.provider);
    s.setValue(QStringLiteral("assistant/endpoint"), c.endpoint);
    s.setValue(QStringLiteral("assistant/model"), c.model);
    s.setValue(QStringLiteral("assistant/apiKey"), c.apiKey);
}

QJsonObject AssistantSession::planToolJson() {
    const QJsonObject step{{"type", "object"},
                           {"properties", QJsonObject{{"title", QJsonObject{{"type", "string"}, {"description", "What the step does, in a few words"}}},
                                                      {"details", QJsonObject{{"type", "string"},
                                                                              {"description", "What it changes: clips, tracks, times, settings, by name and id"}}}}},
                           {"required", QJsonArray{"title"}}};
    return QJsonObject{
        {"name", kPlanTool},
        {"title", "Propose a Plan"},
        {"description", "Plan first: proposes the changes you would make, as steps the editor approves or skips one by one "
                        "before anything changes. Each step should be one change that makes sense on its own. Call it once with "
                        "every step, then stop: you are asked to carry out each approved step in turn."},
        {"inputSchema", QJsonObject{{"type", "object"},
                                    {"properties", QJsonObject{{"summary", QJsonObject{{"type", "string"}, {"description", "The plan in a sentence"}}},
                                                               {"steps", QJsonObject{{"type", "array"}, {"items", step}, {"minItems", 1}}}}},
                                    {"required", QJsonArray{"steps"}}}},
        {"annotations", QJsonObject{{"readOnlyHint", true}}}};
}

AssistantSession::AssistantSession(LiveLink* link, QObject* parent) : QObject(parent), link_(link), config_(savedConfig()) {
    net_ = new QNetworkAccessManager(this);
    // A plan step's change, as the link applies it.
    connect(link_, &LiveLink::applied, this, [this](const QString& label) {
        if (runningStep_ >= 0 && label == stepLabel_) stepChanged_ = true;
    });
    connect(this, &AssistantSession::said, this, [this](const QString& text) {
        if (runningStep_ >= 0) stepSaid_ = text;
    });
}

AssistantSession::~AssistantSession() {
    ++generation_;
    if (reply_) reply_->abort();
}

const QJsonArray& AssistantSession::offeredTools() const {
    if (tools_.isEmpty() && link_) {
        work::add(work::Kind::ToolListsMade);
        link_->handle(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})", [this](QByteArray answer) {
            tools_ = QJsonDocument::fromJson(answer).object().value("result").toObject().value("tools").toArray();
        });
    }
    return tools_;
}

QString AssistantSession::title(const QString& tool) const {
    if (tool == kPlanTool) return tr("Propose a Plan");
    for (const QJsonValue& v : offeredTools())
        if (v.toObject().value("name").toString() == tool) return v.toObject().value("title").toString(tool);
    return tool;
}

bool AssistantSession::readOnlyTool(const QString& tool) const {
    for (const QJsonValue& v : offeredTools())
        if (v.toObject().value("name").toString() == tool) return v.toObject().value("annotations").toObject().value("readOnlyHint").toBool(false);
    return false;
}

void AssistantSession::send(const QString& text) {
    if (busy_ || text.trimmed().isEmpty()) return;
    messages_.append(QJsonObject{{"role", "user"}, {"content", text}});
    steps_ = 0;
    busy_ = true;
    emit busyChanged(true);
    request();
}

void AssistantSession::stop() {
    if (!busy_) return;
    ++generation_;
    if (reply_) reply_->abort();
    // A plan step's calls still to come or running (asked for at once or in the background) are dropped or not
    // applied: the step is over, and its changes are the ones made before this.
    if (runningStep_ >= 0 && link_) link_->cancelScript(stepGroup_);
    // Drop the half-finished exchange so the conversation stays well formed.
    while (!messages_.isEmpty()) {
        const QJsonObject last = messages_.last().toObject();
        if (last.value("role") == "user" && last.value("content").isString()) break;
        messages_.removeLast();
    }
    if (!messages_.isEmpty()) messages_.removeLast();
    done(tr("Stopped"));
}

void AssistantSession::setConfig(const AssistantConfig& c) {
    stop();
    if (c.provider != config_.provider) {
        messages_ = QJsonArray();
        steps_ = 0;
    }
    config_ = c;
}

void AssistantSession::clear() {
    stop();
    messages_ = QJsonArray();
    steps_ = 0;
}

void AssistantSession::done(const QString& error) {
    if (!busy_) return;
    busy_ = false;
    emit busyChanged(false);
    if (!error.isEmpty()) emit failed(error);
    emit finished();
    if (runningStep_ >= 0) finishStep(error);
}

// ---- Plan first -----------------------------------------------------------------------------------------------------

QJsonObject AssistantSession::takePlan(const QJsonObject& input, bool& isError) {
    auto refuse = [&isError](const QString& why) {
        isError = true;
        return QJsonObject{{"text", why}};
    };
    if (runningStep_ >= 0)
        return refuse(QStringLiteral("A plan is being carried out: carry out the step you were asked for, without proposing another plan."));
    AssistantPlan plan;
    plan.summary = input.value("summary").toString().trimmed();
    for (const QJsonValue& v : input.value("steps").toArray()) {
        AssistantPlanStep step;
        if (v.isString()) {
            step.title = v.toString().trimmed();
        } else {
            step.title = v.toObject().value("title").toString().trimmed();
            step.details = v.toObject().value("details").toString().trimmed();
        }
        if (step.title.isEmpty()) step.title = step.details.section('\n', 0, 0).left(120);
        if (!step.title.isEmpty()) plan.steps.push_back(step);
    }
    if (plan.steps.isEmpty()) return refuse(QStringLiteral("A plan needs at least one step, each with a title."));
    // A plan carried out (in part) in this project and not reverted is kept with the new one, so Revert Plan still takes
    // its steps back (with the new plan's): the project as it was before the first of them.
    EditorState* st = link_ ? link_->editorState() : nullptr;
    if (plan_.started && st && plan_.generation == st->projectGeneration()) {
        for (const QList<AssistantPlanStep>* list : {&plan_.earlier, &plan_.steps})
            for (const AssistantPlanStep& step : *list)
                if (!step.undoLabel.isEmpty() && step.status != AssistantPlanStep::Reverted) plan.earlier.push_back(step);
        if (!plan.earlier.isEmpty()) {
            plan.started = true;
            plan.before = plan_.before;
            plan.generation = plan_.generation;
        }
    }
    plan.number = ++plansMade_;
    runQueue_.clear();
    plan_ = std::move(plan);
    emit planChanged();
    return QJsonObject{{"text", QStringLiteral("The plan (%1 steps) is shown to the editor, who approves or skips each step. Stop here: "
                                               "you will be asked to carry out each approved step in turn.")
                                    .arg(plan_.steps.size())}};
}

void AssistantSession::approveStep(int index, bool approved) {
    if (index < 0 || index >= plan_.steps.size() || plan_.steps[index].approved == approved) return;
    plan_.steps[index].approved = approved;
    emit planChanged();
}

bool AssistantSession::runApprovedSteps(QString* why) {
    auto fail = [why](const QString& w) {
        if (why) *why = w;
        return false;
    };
    EditorState* st = link_ ? link_->editorState() : nullptr;
    if (!st) return fail(tr("The agent link is gone"));
    if (busy_) return fail(tr("The Assistant is busy: wait for it, or stop it"));
    if (!hasPlan()) return fail(tr("There is no plan: turn on Plan First and ask"));
    if (plan_.started && plan_.generation != st->projectGeneration()) return fail(tr("The plan was begun in another project"));
    if (st->readOnly()) return fail(tr("The project is open read-only"));
    runQueue_.clear();
    for (int i = 0; i < plan_.steps.size(); ++i) {
        const AssistantPlanStep& step = plan_.steps[i];
        if (step.approved && (step.status == AssistantPlanStep::Proposed || step.status == AssistantPlanStep::Failed)) runQueue_.push_back(i);
    }
    if (runQueue_.isEmpty()) return fail(tr("No approved step is left to carry out"));
    startStep(runQueue_.takeFirst());
    return true;
}

void AssistantSession::startStep(int index) {
    EditorState* st = link_->editorState();
    AssistantPlanStep& step = plan_.steps[index];
    if (!plan_.started) {
        plan_.started = true;
        plan_.before = st->project();
        plan_.generation = st->projectGeneration();
    }
    runningStep_ = index;
    stepChanged_ = false;
    stepSaid_.clear();
    stepLabel_ = tr("Assistant plan step %1: %2").arg(index + 1).arg(step.title);
    stepGroup_ = QStringLiteral("assistant-plan-%1-step-%2").arg(plan_.number).arg(index + 1);
    step.before = st->project();
    // The step's changes are one undo step however long the model takes between them.
    st->setUndoGroup(stepGroup_);
    step.status = AssistantPlanStep::Running;
    step.outcome.clear();
    emit planChanged();
    QStringList skipped;
    for (int i = 0; i < plan_.steps.size(); ++i)
        if (i != index && !plan_.steps[i].approved) skipped << QString::number(i + 1);
    QString text = QStringLiteral("The editor approved step %1 of your plan. Carry out step %1 now, and only that step: %2")
                       .arg(index + 1)
                       .arg(step.title);
    if (!step.details.isEmpty()) text += QStringLiteral(" (%1)").arg(step.details);
    text += QStringLiteral(". Do not do any other step of the plan");
    if (!skipped.isEmpty()) text += QStringLiteral("; the editor skipped step %1").arg(skipped.join(", "));
    text += QStringLiteral(". When it is done, say in a sentence what you changed.");
    messages_.append(QJsonObject{{"role", "user"}, {"content", text}});
    steps_ = 0;
    busy_ = true;
    emit busyChanged(true);
    request();
}

void AssistantSession::finishStep(const QString& error) {
    const int index = runningStep_;
    runningStep_ = -1;
    EditorState* st = link_ ? link_->editorState() : nullptr;
    if (st && st->undoGroup() == stepGroup_) st->setUndoGroup({});
    if (index < 0 || index >= plan_.steps.size()) return;
    AssistantPlanStep& step = plan_.steps[index];
    if (stepChanged_) {
        step.undoLabel = stepLabel_;
        if (st) step.after = st->project();
    }
    step.outcome = error.isEmpty() ? stepSaid_ : error;
    step.status = !error.isEmpty() ? AssistantPlanStep::Failed : stepChanged_ ? AssistantPlanStep::Done : AssistantPlanStep::Unchanged;
    if (!error.isEmpty()) runQueue_.clear();
    emit planChanged();
    if (!runQueue_.isEmpty()) {
        const int generation = generation_;
        QMetaObject::invokeMethod(this, [this, generation] {
            if (generation != generation_ || busy_ || runQueue_.isEmpty() || !link_) return;
            startStep(runQueue_.takeFirst());
        }, Qt::QueuedConnection);
    }
}

bool AssistantSession::revertPlan(QString* why, int* kept) {
    auto fail = [why](const QString& w) {
        if (why) *why = w;
        return false;
    };
    if (kept) *kept = 0;
    EditorState* st = link_ ? link_->editorState() : nullptr;
    if (!st) return fail(tr("The agent link is gone"));
    if (busy_) return fail(tr("The Assistant is busy: wait for it, or stop it"));
    if (!plan_.carriedOut()) return fail(tr("Nothing of the plan has been carried out"));
    if (plan_.generation != st->projectGeneration()) return fail(tr("The plan was carried out in another project"));
    if (st->readOnly()) return fail(tr("The project is open read-only"));
    // Each step taken back in turn, the last first: where nothing changed since, the project as it was before the step;
    // otherwise the step's own changes taken out of what is there now (a three-way merge from the project after the
    // step), so changes the editor made since stay. Where both changed the same thing, the editor's stands.
    // (this plan's steps, then those of the plans before it, the newest first)
    QList<const AssistantPlanStep*> order;
    QList<int> numbers;
    for (int i = int(plan_.steps.size()) - 1; i >= 0; --i) order << &plan_.steps[i], numbers << i + 1;
    for (int i = int(plan_.earlier.size()) - 1; i >= 0; --i) order << &plan_.earlier[i], numbers << 0;
    Project now = st->project();
    int conflicts = 0;
    for (int k = 0; k < order.size(); ++k) {
        const AssistantPlanStep& step = *order[k];
        if (step.undoLabel.isEmpty() || step.status == AssistantPlanStep::Reverted) continue;
        if (withoutMarks(now) == withoutMarks(step.after)) {
            Project back = step.before;
            keepMarks(back, now);
            now = std::move(back);
            continue;
        }
        MergeResult merged = mergeProjects(step.after, now, step.before);
        if (!merged.ok)
            return fail(numbers[k] ? tr("Step %1 could not be taken out: %2").arg(numbers[k]).arg(QString::fromStdString(merged.error))
                                   : tr("A step of an earlier plan (%1) could not be taken out: %2").arg(step.title, QString::fromStdString(merged.error)));
        conflicts += int(merged.conflicts.size());
        Project back = std::move(merged.project);
        back.mergeBase = now.mergeBase;
        back.mergeIds = now.mergeIds;
        keepMarks(back, now);
        now = std::move(back);
    }
    std::set<Id> had;
    for (const MediaItem& m : st->project().media) had.insert(m.id);
    st->setUndoGroup({});
    st->edit(tr("Revert Assistant Plan"), [&now](Project& p, Sequence&) {
        p = std::move(now);
        return true;
    });
    for (const MediaItem& m : st->project().media)
        if (!had.count(m.id) && m.hasAudio) st->startAudioDecode(m);
    for (QList<AssistantPlanStep>* list : {&plan_.steps, &plan_.earlier})
        for (AssistantPlanStep& step : *list)
            if (!step.undoLabel.isEmpty()) step.status = AssistantPlanStep::Reverted;
    if (kept) *kept = conflicts;
    emit planChanged();
    return true;
}

void AssistantSession::discardPlan() {
    if (runningStep_ >= 0) stop();
    runQueue_.clear();
    plan_ = AssistantPlan();
    emit planChanged();
}

void AssistantSession::request() {
    const bool openai = config_.provider == "openai";
    const QString key = config_.effectiveKey();
    if (!openai && key.isEmpty()) return done(tr("Add an Anthropic API key in the Assistant's settings, or set ANTHROPIC_API_KEY"));
    QJsonObject body{{"model", config_.effectiveModel()}, {"max_tokens", config_.maxTokens}};
    QJsonArray tools;
    QJsonArray offered = offeredTools();
    const bool planning = planMode_ && runningStep_ < 0;
    if (planning) offered.append(planToolJson());
    const QString system = planning ? QString::fromLatin1(kSystem) + QString::fromLatin1(kPlanSystem) : QString::fromLatin1(kSystem);
    for (const QJsonValue& v : offered) {
        const QJsonObject t = v.toObject();
        if (openai)
            tools.append(QJsonObject{{"type", "function"},
                                     {"function", QJsonObject{{"name", t.value("name")}, {"description", t.value("description")}, {"parameters", t.value("inputSchema")}}}});
        else
            tools.append(QJsonObject{{"name", t.value("name")}, {"description", t.value("description")}, {"input_schema", t.value("inputSchema")}});
    }
    QString url = config_.effectiveEndpoint();
    if (openai) {
        QJsonArray messages{QJsonObject{{"role", "system"}, {"content", system}}};
        for (const QJsonValue& m : messages_) messages.append(m);
        body["messages"] = messages;
        if (!tools.isEmpty()) body["tools"] = tools;
        url += url.endsWith("/v1") ? "/chat/completions" : "/v1/chat/completions";
    } else {
        // The tools and instructions are the same every turn: cached.
        if (!tools.isEmpty()) {
            QJsonObject last = tools.last().toObject();
            last["cache_control"] = QJsonObject{{"type", "ephemeral"}};
            tools[tools.size() - 1] = last;
            body["tools"] = tools;
        }
        body["system"] = system;
        body["messages"] = messages_;
        url += "/v1/messages";
    }
    QNetworkRequest req{QUrl(url)};
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setTransferTimeout(300000);
    if (openai) {
        if (!key.isEmpty()) req.setRawHeader("Authorization", "Bearer " + key.toUtf8());
    } else {
        req.setRawHeader("x-api-key", key.toUtf8());
        req.setRawHeader("anthropic-version", "2023-06-01");
    }
    reply_ = net_->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    const int generation = generation_;
    QNetworkReply* r = reply_;
    connect(r, &QNetworkReply::finished, this, [this, r, generation] {
        r->deleteLater();
        if (generation == generation_) onReply(r);
    });
}

void AssistantSession::onReply(QNetworkReply* reply) {
    const QByteArray data = reply->readAll();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QJsonObject o = QJsonDocument::fromJson(data).object();
    if (reply->error() != QNetworkReply::NoError || status >= 400 || o.isEmpty()) {
        QString why = o.value("error").toObject().value("message").toString();
        if (why.isEmpty()) why = o.value("error").toString();
        if (why.isEmpty()) why = reply->errorString();
        return done(status ? tr("The model's service answered %1: %2").arg(status).arg(why) : why);
    }
    QList<Call> calls;
    if (config_.provider == "openai") {
        QJsonObject msg = o.value("choices").toArray().at(0).toObject().value("message").toObject();
        msg["role"] = "assistant";
        if (!msg.contains("content") || msg.value("content").isNull()) msg["content"] = QString();
        messages_.append(msg);
        if (const QString text = msg.value("content").toString().trimmed(); !text.isEmpty()) emit said(text);
        for (const QJsonValue& v : msg.value("tool_calls").toArray()) {
            const QJsonObject f = v.toObject().value("function").toObject();
            QJsonValue args = f.value("arguments");
            calls.push_back({v.toObject().value("id").toString(), f.value("name").toString(),
                             args.isString() ? QJsonDocument::fromJson(args.toString().toUtf8()).object() : args.toObject()});
        }
    } else {
        const QJsonArray content = o.value("content").toArray();
        messages_.append(QJsonObject{{"role", "assistant"}, {"content", content}});
        for (const QJsonValue& v : content) {
            const QJsonObject b = v.toObject();
            if (b.value("type") == "text" && !b.value("text").toString().trimmed().isEmpty()) emit said(b.value("text").toString().trimmed());
            if (b.value("type") == "tool_use") calls.push_back({b.value("id").toString(), b.value("name").toString(), b.value("input").toObject()});
        }
    }
    if (calls.isEmpty()) return done();
    runCalls(calls, {});
}

void AssistantSession::runCalls(QList<Call> calls, QJsonArray results) {
    const bool openai = config_.provider == "openai";
    if (calls.isEmpty()) {
        if (openai)
            for (const QJsonValue& r : results) messages_.append(r);
        else
            messages_.append(QJsonObject{{"role", "user"}, {"content", results}});
        if (++steps_ >= config_.maxSteps) return done(tr("Stopped after %1 steps; ask again to carry on").arg(steps_));
        return request();
    }
    if (!link_) return done(tr("The agent link is gone"));
    const Call call = calls.takeFirst();
    const QString name = title(call.name);
    emit toolStarted(name, call.input);
    static int nextId = 0;
    const QJsonObject msg{{"jsonrpc", "2.0"}, {"id", ++nextId}, {"method", "tools/call"},
                          {"params", QJsonObject{{"name", call.name}, {"arguments", call.input}}}};
    const int generation = generation_;
    QPointer<AssistantSession> self(this);
    auto answered = [self, call, name, calls, results, generation, openai](QByteArray answer) mutable {
        if (!self || generation != self->generation_) return;
        const QJsonObject reply = QJsonDocument::fromJson(answer).object();
        const QJsonObject result = reply.value("result").toObject();
        bool isError = result.value("isError").toBool() || reply.contains("error");
        QString text;
        QJsonArray blocks;  // for Claude: the text and any pictures (a rendered frame)
        if (reply.contains("error")) text = reply.value("error").toObject().value("message").toString();
        for (const QJsonValue& v : result.value("content").toArray()) {
            const QJsonObject c = v.toObject();
            if (c.value("type") == "text") text += (text.isEmpty() ? "" : "\n") + c.value("text").toString();
            else if (c.value("type") == "image" && !openai)
                blocks.append(QJsonObject{{"type", "image"},
                                          {"source", QJsonObject{{"type", "base64"}, {"media_type", c.value("mimeType")}, {"data", c.value("data")}}}});
            else if (c.value("type") == "image") text += "\n[a picture, not shown to this model]";
        }
        const QString summary = firstLine(text);
        if (result.contains("structuredContent"))
            text += "\n" + QString::fromUtf8(QJsonDocument(result.value("structuredContent").toObject()).toJson(QJsonDocument::Compact));
        if (text.size() > kMaxResultChars) text = text.left(kMaxResultChars) + "\n[cut short]";
        if (text.isEmpty()) text = isError ? QStringLiteral("Failed") : QStringLiteral("Done");
        emit self->toolFinished(name, summary, isError);
        if (!self || generation != self->generation_) return;  // (stopped meanwhile: the calls after it are not made)
        if (openai) {
            results.append(QJsonObject{{"role", "tool"}, {"tool_call_id", call.id}, {"content", text}});
        } else {
            blocks.prepend(QJsonObject{{"type", "text"}, {"text", text}});
            QJsonObject r{{"type", "tool_result"}, {"tool_use_id", call.id}, {"content", blocks}};
            if (isError) r["is_error"] = true;
            results.append(r);
        }
        self->runCalls(calls, results);
    };
    // Plan first: the plan is taken here, and nothing that changes the project runs until the editor approves (the
    // context tool only moves the playhead or selection, which are not changes to the project).
    // A tool that leaves the project as it is may still write a file where it is asked to (an export, a frame saved, a
    // production made): not before a plan is approved either.
    const bool planning = planMode_ && runningStep_ < 0;
    QString writes;
    if (planning && call.name != kPlanTool && call.name != QLatin1String("montage_live_context") && readOnlyTool(call.name))
        writes = mcpCallPaths(call.name, call.input, true).writtenAs.join(QStringLiteral(", "));
    if (call.name == kPlanTool || (planning && call.name != QLatin1String("montage_live_context") && (!readOnlyTool(call.name) || !writes.isEmpty()))) {
        bool isError = false;
        QJsonObject said;
        if (call.name == kPlanTool) {
            said = takePlan(call.input, isError);
        } else if (!writes.isEmpty()) {
            isError = true;
            said = QJsonObject{{"text", QStringLiteral("Not run: plan first is on, and this call writes %1. Look without writing files, "
                                                       "or propose it as a step with %2.")
                                            .arg(writes, QLatin1String(kPlanTool))}};
        } else {
            isError = true;
            said = QJsonObject{{"text", QStringLiteral("Not run: plan first is on, so nothing changes until the editor approves a plan. "
                                                       "Propose this change as a step with %1.")
                                            .arg(kPlanTool)}};
        }
        QJsonObject result{{"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", said.value("text")}}}}};
        if (isError) result["isError"] = true;
        answered(QJsonDocument(QJsonObject{{"jsonrpc", "2.0"}, {"id", msg.value("id")}, {"result", result}}).toJson(QJsonDocument::Compact));
        return;
    }
    const QByteArray message = QJsonDocument(msg).toJson(QJsonDocument::Compact);
    if (runningStep_ >= 0) link_->handleScript(message, answered, stepLabel_, stepGroup_);  // the step's own undo step
    else link_->handle(message, answered);
}

}  // namespace montage
