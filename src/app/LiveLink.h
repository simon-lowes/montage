// Montage — the agent link (the project in front of the editor; Montage's MCP tools otherwise edit project files on
// disk): AI agents edit the
// project open in the app through every MCP tool, each call one undo step named "Assistant: <tool>", and can read
// and move the playhead and selection. Served as MCP over HTTP on this computer only (127.0.0.1), with a key: the
// address and key are written to liveConnectionFile() for `montage-cli mcp --live`, the stdio bridge.
//
// A tool runs on a copy of the open project saved beside it (so files it writes land beside the project), off the
// UI thread; when it changed the copy, the copy becomes the open project in one undo step, unless the editor
// changed the project meanwhile (then nothing is applied and the agent is told). Calls run one at a time.
// A call with "async": true is answered at once with a job id and runs in its turn as any other; montage_job, answered
// at once on the UI thread, reads its status, progress and result (the change applied when it finishes) or cancels it.
#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QJsonValue>
#include <atomic>
#include <mutex>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/Model.h"

class QTcpServer;
class QTcpSocket;

namespace montage {

class EditorState;
class McpServer;

// A tool's result on the open project (`loaded`, worked from `before`), to apply to the project as it is `now`:
// nothing if the editor changed it meanwhile. Set aside: the playhead and marks (playback moves them) and what files
// say (a growing recording's length is read again outside any edit): files read again in Montage meanwhile keep what
// it read, and files the tool read again itself are named in `reread` (on disk), to be reloaded.
std::optional<Project> mergeToolResult(const Project& before, const Project& now, Project loaded, std::vector<std::string>* reread = nullptr);

class LiveLink : public QObject {
    Q_OBJECT
public:
    explicit LiveLink(EditorState* state, QObject* parent = nullptr);
    ~LiveLink() override;

    // Listens on 127.0.0.1 (`port` 0: any free one) with a new key, and writes the connection file.
    bool start(quint16 port = 0, QString* error = nullptr);
    void stop();  // and removes the connection file; agents' queued calls are dropped and one running is not applied
    bool running() const;
    quint16 port() const;
    QString token() const { return token_; }
    QString url() const;
    bool busy() const { return busy_; }
    EditorState* editorState() const { return state_; }

    // One JSON-RPC message, as the HTTP endpoint takes it; `done` gets the answer ("" for a notification), now or
    // once the tool has run.
    // `external`: from an agent outside the app (the HTTP endpoint), so dropped or not applied when the link stops;
    // the Assistant panel's calls are not.
    // `caller`: who asked (an HTTP client's session, the Assistant panel, a script), so a cancel names only its own
    // calls even when two clients use the same JSON-RPC ids.
    void handle(const QByteArray& message, std::function<void(QByteArray)> done, bool external = false, const QString& caller = {});
    // A script's call (app/ScriptConsole.h): as the Assistant's, but a change it makes is undone as `label` and joins
    // the run's other changes in one undo step (`group`: the run's merge key, set with EditorState::setUndoGroup);
    // montage_undo takes back only the run's own step.
    void handleScript(const QByteArray& message, std::function<void(QByteArray)> done, const QString& label, const QString& group);
    // A stopped script's calls: those waiting are answered as not run, and one running is not applied.
    void cancelScript(const QString& group);

    // A tool the app answers itself on the UI thread (one the engine has no part in, such as the reference monitor
    // output), listed with the others. `run` gives the text, sets `structured` and `isError`.
    using AppTool = std::function<QString(const QJsonObject& args, QJsonObject& structured, bool& isError)>;
    void addAppTool(const QByteArray& toolJson, AppTool run);

signals:
    void runningChanged(bool on);
    // A tool changed the open project: the undo step's name.
    void applied(const QString& label);

private:
    std::vector<std::pair<QJsonObject, AppTool>> appTools_;
    struct Job {
        QJsonObject message;
        std::function<void(QByteArray)> done;
        bool external = false;  // from an agent over HTTP (the Assistant panel calls in-process)
        QString label, group;   // a script's: its undo step's name and merge key ("" for the Assistant's and agents')
        QString async;          // a background call's job id (its message runs under that id)
        uint64_t generation = 0;  // the open project when it was asked for (a call on it is refused once another opens)
        QString caller;           // who asked (for cancelling)
        qint64 size = 0;          // the message's size (the queue is bounded)
        std::function<void()> local;  // run on the UI thread in its turn instead of a tool (montage_undo behind queued calls)
    };
    // Background calls, by job id.
    struct AsyncJob {
        QString tool, status = QStringLiteral("queued");  // queued, running, done, failed, cancelled
        QJsonObject result;  // the tool's, when finished
        bool cancel = false;
        bool read = false;   // its result was read once finished (read jobs are forgotten first)
    };
    std::map<QString, AsyncJob> asyncJobs_;
    int asyncMade_ = 0;
    QString runningAsync_;  // the background call running ("" for none)
    QJsonValue runningId_;  // the running call's request id, as its server knows it (for cancelling its work)
    QJsonValue runningOriginalId_;  // the id its caller gave
    QString runningCaller_;
    uint64_t callsMade_ = 0;  // for the worker's own request ids, unique across callers
    void cancelCall(const QString& caller, const QJsonValue& id);
    void pruneJobs();
    // Progress the tools report, by the token their call carried (a job's id), from the worker's thread.
    struct ProgressBoard {
        std::mutex m;
        std::map<QString, std::pair<double, QString>> of;
    };
    std::shared_ptr<ProgressBoard> progress_ = std::make_shared<ProgressBoard>();
    QJsonObject jobReport(const QString& id);
    // montage_job: `done` gets the result (at once, or once the job has finished when asked to wait).
    void answerJob(const QJsonObject& args, std::function<void(const QJsonObject& result)> done);
    void cancelJob(const QString& id);
    void settleJob(const QString& id, const QByteArray& reply);
    void dispatch(const QByteArray& message, std::function<void(QByteArray)> done, bool external, const QString& label, const QString& group,
                  const QString& caller);
    QString runningGroup_;  // the script whose call is running ("" for others)
    struct ToolInfo {
        QString title;
        bool takesProject = false;  // works on a project (one it reads, not a new one it writes)
    };
    void onConnection();
    void onReadable(QTcpSocket* socket);
    void respond(QTcpSocket* socket, int status, const QByteArray& body, const QByteArray& session = {});
    QByteArray patchedToolList(const QByteArray& list) const;
    QJsonObject contextResult(const QJsonObject& args, bool& isError);
    bool targetsOpenProject(const QJsonObject& args) const;
    QString snapshotPath() const;
    void pump();
    void finish(const Job& job, const QString& tool, const Project& before, const QByteArray& snapshot, const QString& path,
                const std::string& answer);

    EditorState* state_;
    QTcpServer* server_ = nullptr;
    QString token_;
    std::unique_ptr<McpServer> protocol_;  // answers protocol messages on the UI thread
    std::shared_ptr<McpServer> worker_;    // runs tools, one at a time, off it (kept alive by a running tool)
    // What the server says of a tool (null for one it has not): its list is read the first time one is called.
    const ToolInfo* toolInfo(const QString& tool);
    std::map<QString, ToolInfo> tools_;  // (what toolInfo() keeps)
    std::deque<Job> queue_;
    bool busy_ = false;
    std::shared_ptr<std::atomic<bool>> cancel_;  // the running tool's: its result is not to be applied
    // The running tool's copy of the open project, and whether its work has returned: a link destroyed after that
    // (its finish never to be delivered) removes the copy itself; one destroyed before leaves it to the work.
    struct RunningCopy {
        std::mutex m;
        bool returned = false;
        QString path;
    };
    std::shared_ptr<RunningCopy> copy_;
    bool runningExternal_ = false;
    std::map<QTcpSocket*, QByteArray> buffers_;
};

}  // namespace montage
