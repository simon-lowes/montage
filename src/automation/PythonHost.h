// Montage — Python scripts (Resolve's and Avid's Python scripting), next to Lua's (automation/ScriptHost.h): run by
// the Python 3 the computer has ($MONTAGE_PYTHON, else python3 or python on the PATH; 3.8 or later), so the user's
// own packages are there, as a child process that asks Montage for each tool. The same tools and the same `montage`
// module as Lua's table: `montage.add_title(text="Hello", at=2)` (keywords or a dict) calls montage_add_title,
// `montage.call("montage_...", {...})` any tool, results are dicts (a tool's structured result, its text as
// "message"; else {"text": ...}), and a tool's error raises montage.ToolError. montage.tools(), montage.args (also
// sys.argv[1:]), montage.project, montage.json(value), montage.panel(...), montage.set_panel(...) and background calls
// (montage.call_async(name, args, callback): a montage.Job with status(), progress(), cancel(), done() and wait()) as
// in Lua; print()
// and sys.stderr write to the script's output. Scripts have no standard input. Stop ends the process. A panel opening
// again by itself (quiet) runs with Python's audit hooks refusing programs and changes to files.
#pragma once

#include <QString>

namespace montage {

struct ScriptOptions;

// The Python found: $MONTAGE_PYTHON when set (only it; "builtin" names Montage's own), else python3 or python on the
// PATH, else Montage's own; looked for once for each setting and PATH; empty with none of 3.8 or later.
QString pythonInterpreter();
bool pythonAvailable();
// Montage's own Python (montage-python beside the app, or $MONTAGE_EMBEDDED_PYTHON): an interpreter linked into a
// program of Montage's, built where Python's embedding files were found (MONTAGE_WITH_EMBEDDED_PYTHON); empty when
// there is none. Scripts run in it as in any other Python, in a process of their own.
QString embeddedPython();
bool pythonIsBuiltin();  // whether the Python found is Montage's own

// The packages a script says it needs, from its metadata block (PEP 723: "# /// script" ... "# ///", its
// "dependencies"); empty when it names none. Such a script runs in a virtual environment of its own, made with
// `python -m venv` on its first run (in $MONTAGE_SCRIPT_ENVS, else "Script Environments" in Montage's data folder,
// one for each script's file), with the packages installed there by pip once the host allows it
// (ScriptOptions::allowInstall), so they are kept apart from the computer's Python and from other scripts'. It is
// asked again only for packages the script names later.
QStringList scriptRequirements(const QString& code);
// Whether a named package is one pip may be given: a PEP 508 requirement by name (extras, versions and a marker
// allowed), never one of pip's options, a path or a URL. A script naming any other is refused before anything is made.
bool pythonRequirementValid(const QString& requirement);
QString scriptEnvironmentFolder(const QString& name, const QString& file);
// Whether a script's file name makes it Python (".py").
bool isPythonScript(const QString& name);

// Runs Python `code` (named `name` in errors and tracebacks); false with the error ("<name>:<line>: <Type>: <message>",
// or "Stopped") when it fails or is stopped. The traceback's lines from the script itself go to its output first.
bool runPythonScript(const QString& code, const QString& name, const ScriptOptions& options, QString* error = nullptr);

}  // namespace montage
