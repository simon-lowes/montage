// Montage — scripts (Resolve's Lua and Python scripting, Premiere's UXP scripts, Avid's scripting): Lua 5.4 programs (or Python
// ones, automation/PythonHost.h) that drive Montage through the same tools as its MCP server and AI agents. In a script `montage.add_title{text =
// "Hello", at = 2}` calls montage_add_title (any tool by its name without "montage_", or montage.call("montage_...",
// args)); arguments are tables, results come back as tables (a tool's structured result, else {text = ...}; JSON null in
// an array as montage.null), and a tool's error stops the script with its message. In the background,
// `montage.call_async("montage_render", {...}, function(result, err) ... end)` (or a tool's short name) returns a job at
// once: job:status() ("queued", "running", "done", "failed", "cancelled"), job:progress() (0 to 1, and its step),
// job:cancel(), job:done(), and job:wait() (its result, the tool's error raised); its callback runs on the script's
// thread when the job is seen to finish (polled, waited for, or at the end of the script, which waits for its jobs).
// montage.sleep(seconds) waits with the host kept alive, montage.now() is seconds on a steady clock. `montage.tools()` lists them, `montage.args` holds the script's
// arguments, and print() writes to the script's output. The host decides what a call works on: montage-cli runs
// scripts on project files, the app on the project open in it (each change one undo step). A script can have its own
// panel (montage.panel, automation/ScriptPanel.h): described when it first runs, and run again with what the panel
// holds whenever one of its buttons is pressed.
#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <functional>
#include <optional>

namespace montage {

struct ScriptOptions {
    // Runs tool `name` with `args`; the MCP result (content, structuredContent, isError), or empty with `error`.
    std::function<QJsonObject(const QString& name, const QJsonObject& args, QString* error)> call;
    QStringList tools;  // their names, for montage.tools() (and the shorthand names)
    std::function<void(const QString&)> print;
    std::function<bool()> stopped;  // asked now and then: true stops the script
    std::function<void()> tick;     // called now and then while the script runs (the app keeps its window alive)
    QStringList args;
    QString project;  // montage.project: the project the script works on ("" if none)
    QString file;     // the script's file (absolute), when it has one: Python's __file__ and sys.path[0]
    bool noStdin = false;  // no io.read or io.lines() from standard input (the app has none: they would wait for ever)
    // A panel opening again by itself (at start-up): no os.execute, io.popen, writing or removing files.
    bool quiet = false;
    // montage.panel{title = ..., controls = {...}}: given what it describes (as JSON), the host answers with what the
    // panel's controls hold (by id) and the button pressed ("pressed"), which montage.panel returns for the script to
    // go on with; or with nothing, which ends the script there, successfully, its panel described (it runs again from
    // the top when a button is pressed); or with an error, which stops it. Unset: montage.panel is an error.
    std::function<std::optional<QJsonObject>(const QJsonObject& description, QString* error)> panel;
    // montage.set_panel{id = value, ...}: shown on the panel (a label's value is its text); false with the error.
    std::function<bool(const QJsonObject& values, QString* error)> setPanel;
    // A Python script names packages its own environment does not have yet (automation/PythonHost.h): true lets them
    // be installed there (asked before anything is installed). Unset: they are not, and the script does not run.
    std::function<bool(const QString& script, const QStringList& packages)> allowInstall;
};

class McpServer;
// Calls go to `server`; a tool that takes a project gets `project` when the script names none.
ScriptOptions toolScriptOptions(McpServer& server, const QString& project = {});

bool scriptingAvailable();  // built with Lua
// Whether a script named `name` can run here: Python's (".py", automation/PythonHost.h) with a Python 3.8 or later on
// the computer, the rest (Lua) with Lua built in.
bool scriptAvailable(const QString& name);

// Runs `code` (named `name` in errors): Python when the name ends ".py", else Lua; false with the error (its line, or
// "Stopped") when it fails or is stopped.
bool runScript(const QString& code, const QString& name, const ScriptOptions& options, QString* error = nullptr);

}  // namespace montage
