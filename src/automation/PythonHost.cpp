#include "PythonHost.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <algorithm>
#include <map>
#include <mutex>

#include "ScriptHost.h"
#include "core/Preferences.h"

namespace montage {

namespace {

// Read by the child from its first line of input: it takes over the pipes (the protocol on copies of them, standard
// output pointed at standard error and standard input at nothing, so programs it runs cannot break the protocol), says
// it is ready, reads the script and what goes with it, and runs it.
const char* kBoot = R"py(
import json, linecache, os, sys, threading, time, types, traceback

_in = open(os.dup(0), "rb")
_out = open(os.dup(1), "wb")
_null = os.open(os.devnull, os.O_RDONLY)
os.dup2(_null, 0)
os.dup2(2, 1)
# One message and its answer at a time, whichever thread the script calls from.
_lock = threading.RLock()


def _send(msg):
    with _lock:
        _out.write((json.dumps(msg, ensure_ascii=True, allow_nan=False) + "\n").encode("ascii"))
        _out.flush()


def _recv():
    line = _in.readline()
    if not line:
        os._exit(3)
    return json.loads(line)


def _ask(msg):
    with _lock:
        _send(msg)
        return _recv()


class _Output:
    encoding = "utf-8"
    errors = "strict"

    def __init__(self, err):
        self._err, self._buf = err, ""

    def write(self, s):
        if not isinstance(s, str):
            raise TypeError("write() argument must be str, not " + type(s).__name__)
        with _lock:
            # (A line ends at "\n", "\r\n" or a lone "\r", as progress bars write.)
            self._buf += s
            while True:
                i = min((self._buf.find(c) for c in "\r\n" if c in self._buf), default=-1)
                if i < 0 or (self._buf[i] == "\r" and i == len(self._buf) - 1):
                    break  # (a "\r" at the end may be followed by "\n")
                line = self._buf[:i]
                self._buf = self._buf[i + 2:] if self._buf.startswith("\r\n", i) else self._buf[i + 1:]
                _send({"t": "print", "text": line, "err": self._err})
        return len(s)

    def writelines(self, lines):
        for line in lines:
            self.write(line)

    def flush(self):
        # What is held is shown now (a prompt or progress written without a line end).
        with _lock:
            text = self._buf[:-1] if self._buf.endswith("\r") else self._buf
            if text:
                _send({"t": "print", "text": text, "err": self._err})
            self._buf = self._buf[len(text):]

    def end(self):
        with _lock:
            if self._buf.rstrip("\r"):
                _send({"t": "print", "text": self._buf.rstrip("\r"), "err": self._err})
            self._buf = ""

    def fileno(self):
        return 2 if self._err else 1  # (both are the host's output, for programs given them)

    def isatty(self):
        return False

    def writable(self):
        return True


class _NoInput:
    encoding = "utf-8"

    def read(self, *args):
        raise OSError("scripts have no standard input to read")

    readline = readlines = read

    def __iter__(self):
        return self

    def __next__(self):
        self.read()

    def fileno(self):
        return 0

    def isatty(self):
        return False

    def readable(self):
        return True


_send({"t": "ready"})
_init = _recv()
_stdout, _stderr = _Output(False), _Output(True)
sys.stdout, sys.stderr, sys.stdin = _stdout, _stderr, _NoInput()
_name = _init["name"]
_file = _init.get("file") or _name  # (tracebacks and __file__ name the file when there is one)
_tools = list(_init["tools"])


class ToolError(Exception):
    """A tool's error (or montage.panel's)."""


def _plain(v, depth=0, count=None):
    # What a tool's argument can be in JSON: an error rather than a different value.
    count = count if count is not None else [0]
    count[0] += 1
    if count[0] > 1000000:
        raise ValueError("a tool's argument is too large (a million values)")
    if depth > 64:
        raise ValueError("an argument nested too deeply (or holding itself)")
    if v is None or isinstance(v, (bool, str)):
        return v
    if isinstance(v, int):
        if abs(v) > 2 ** 53:
            raise ValueError("%d is too large for a tool's argument" % v)
        return v
    if isinstance(v, float):
        if v != v or v in (float("inf"), float("-inf")):
            raise ValueError("a tool's argument cannot be %s" % ("NaN" if v != v else "infinite"))
        return v
    if isinstance(v, dict):
        out = {}
        for k, x in v.items():
            if not isinstance(k, (str, int, float)) or isinstance(k, bool):
                raise ValueError("a key in a tool's argument must be a string or a number")
            out[str(k)] = _plain(x, depth + 1, count)
        return out
    if isinstance(v, (list, tuple)):
        return [_plain(x, depth + 1, count) for x in v]
    raise ValueError("a tool's argument cannot be a " + type(v).__name__)


def _args(args, kw):
    a = {}
    if args is not None:
        if not isinstance(args, dict):
            raise TypeError("a tool's arguments are a dict or keywords")
        a.update(args)
    a.update(kw)
    return _plain(a)


def call(name, args=None, /, **kw):
    """Runs tool `name` (montage_...) with `args` (a dict) or keywords (any name: `name` and `args` too); its result as a
    dict."""
    r = _ask({"t": "call", "name": str(name), "args": _args(args, kw)})
    if "error" in r:
        raise ToolError(r["error"])
    return r["result"]


def tools():
    """The tools' names."""
    return list(_tools)


def to_json(value):
    """A value as JSON text, to print a result."""
    return json.dumps(_plain(value), indent=4, ensure_ascii=False)


def _end(ok, error=None):
    _stdout.end()
    _stderr.end()
    _send({"t": "done"} if ok else {"t": "failed", "error": error})
    os._exit(0)


def panel(description=None, /, **kw):
    """The script's panel: described (the script ends here) or answered with what it holds."""
    with _lock:
        r = _ask({"t": "panel", "description": _args(description, kw)})
        if r.get("end"):
            _end(True)
    if "error" in r:
        raise ToolError(r["error"])
    return r["values"]


def set_panel(values=None, /, **kw):
    """Values shown on the script's panel (a label's value is its text)."""
    r = _ask({"t": "set_panel", "values": _args(values, kw)})
    if "error" in r:
        raise ToolError(r["error"])


_unfinished = []


class Job:
    """A tool call running in the background (montage.call_async)."""

    def __init__(self, r, tool, callback):
        self.id, self.tool, self.callback = r["job"], tool, callback
        self.state, self.fraction, self.step = r.get("status", "queued"), 0.0, ""
        self.result = self.error = None
        self.finished = False

    def _settle(self, r):
        self.state = r.get("status", self.state)
        self.fraction = r.get("progress", self.fraction)
        self.step = r.get("step", self.step)
        if self.state in ("done", "failed", "cancelled") and not self.finished:
            self.finished = True
            self.result = r.get("result")
            if self.state != "done":
                self.error = r.get("error") or self.state
            if self in _unfinished:
                _unfinished.remove(self)
            if self.callback is not None:
                self.callback(self.result, self.error, self)
        return self

    def poll(self):
        """Asks how it is doing (its callback runs if it has finished)."""
        if not self.finished:
            self._settle(call("montage_job", {"job": self.id}))
        return self

    def status(self):
        """queued, running, done, failed or cancelled."""
        return self.poll().state

    def progress(self):
        """How far it is (0 to 1) and what it is doing."""
        self.poll()
        return self.fraction, self.step

    def done(self):
        return self.poll().finished

    def cancel(self):
        """Stops it (work that can stop does)."""
        if not self.finished:
            self._settle(call("montage_job", {"job": self.id, "action": "cancel"}))
        return self

    def wait(self, timeout=None):
        """Its result once it has finished (the tool's error raised as ToolError); None if `timeout` seconds pass first."""
        deadline = None if timeout is None else time.monotonic() + timeout
        while not self.poll().finished:
            if deadline is not None and time.monotonic() >= deadline:
                return None
            time.sleep(0.02)
        if self.state != "done":
            raise ToolError("%s: %s" % (self.tool, self.error))
        return self.result

    def __repr__(self):
        return "<montage.Job %s (%s, %s)>" % (self.id, self.tool, self.state)


def call_async(name, args=None, callback=None, /, **kw):
    """Runs tool `name` in the background: a Job at once. `callback(result, error, job)` runs when it is seen to finish
    (polled, waited for, or at the end of the script, which waits for its jobs)."""
    name = str(name)
    if not name.startswith("montage_"):
        name = "montage_" + name
    a = _args(args, kw)
    a["async"] = True
    job = Job(call(name, a), name, callback)
    _unfinished.append(job)
    return job


def jobs():
    """The background calls not yet seen to finish."""
    return list(_unfinished)


def poll():
    """Asks each unfinished job how it is doing; how many are left."""
    for j in jobs():
        j.poll()
    return len(_unfinished)


def wait_all():
    while poll() > 0:
        time.sleep(0.02)


_m = types.ModuleType("montage", "Montage's tools, as the MCP server's (montage.tools() lists them).")
_m.ToolError, _m.call, _m.tools, _m.json, _m.panel, _m.set_panel = ToolError, call, tools, to_json, panel, set_panel
_m.Job, _m.call_async, _m.jobs, _m.poll, _m.wait_all, _m.sleep, _m.now = Job, call_async, jobs, poll, wait_all, time.sleep, time.monotonic
_m.args, _m.project, _m.null = list(_init["args"]), _init["project"], None


def _tool(attr):
    name = attr if attr.startswith("montage_") else "montage_" + attr
    if attr.startswith("__") or name not in _tools:
        raise AttributeError("no tool montage.%s (montage.tools() lists them)" % attr)
    return lambda args=None, /, **kw: call(name, args, **kw)


_m.__getattr__ = _tool
sys.modules["montage"] = _m
sys.argv = [_file] + list(_init["args"])
if _init.get("file"):
    sys.path.insert(0, os.path.dirname(_file))  # (as `python script.py`: modules beside it)

if _init.get("quiet"):
    # A panel opening again by itself: nothing run, written, moved or removed (the user did not ask). (A guard against
    # a script doing so unawares, as Lua's, and no sandbox: a script written to get round it still can. The ways found
    # that take only a call or two are closed below; writing memory through ctypes is not, as a Union of a number and a
    # pointer does it with no audit event, and refusing pointer types would break libraries that define them as they are
    # imported.)
    def _refuse_afresh(name):
        # A module whose calls that raise no event were taken away below, imported again once it is taken out of
        # sys.modules: a fresh one would have them back.
        if name in ("ctypes", "_ctypes"):
            # (refused as a module that is not there, which libraries that can do without it catch)
            raise ModuleNotFoundError("import %s: ctypes is not available while a panel opens" % name, name=name)
        if name == "_posixsubprocess":
            raise PermissionError("import _posixsubprocess: starting programs is not available while a panel opens")

    def _quiet_hook():
        write = os.O_WRONLY | os.O_RDWR | os.O_CREAT | os.O_TRUNC | os.O_APPEND
        blocked = frozenset({
            "subprocess.Popen", "os.system", "os.posix_spawn", "os.fork", "os.forkpty", "os.remove", "os.rmdir",
            "os.rename", "os.mkdir", "os.chmod", "os.chown", "os.truncate", "os.link", "os.symlink", "os.utime",
            "os.startfile", "os.kill", "os.killpg", "os.setxattr", "os.removexattr", "os.chflags", "os.lchflags",
            "signal.pthread_kill", "shutil.rmtree", "shutil.move", "shutil.copyfile", "shutil.copytree",
            "shutil.chown", "shutil.make_archive", "shutil.unpack_archive", "_winapi.CreateProcess",
            "_winapi.CreateJunction", "_winapi.CreateNamedPipe", "winreg.SetValue", "winreg.SetValueEx",
            "winreg.CreateKey", "winreg.DeleteKey", "winreg.DeleteValue"})
        # (_winapi.CreateFile: only opening a file that is there, for nothing that changes it: generic write and all,
        # delete, write DAC and owner, and the file's own write, append, attribute and extended attribute rights)
        writes, open_existing = 0x40000000 | 0x10000000 | 0x10000 | 0x40000 | 0x80000 | 0x2 | 0x4 | 0x10 | 0x100, 3

        def hook(event, args):
            if event in blocked or event.startswith(("os.exec", "os.spawn", "ctypes.", "_ctypes", "socket.")):
                raise PermissionError(event + " is not available while a panel opens")
            if event == "import":
                _refuse_afresh(args[0])
            if event == "_winapi.CreateFile" and (args[1] & writes or args[3] != open_existing):
                raise PermissionError("_winapi.CreateFile: only reading while a panel opens")
            if event == "open":
                mode, flags = args[1], args[2]
                if (mode is not None and any(c in str(mode) for c in "wax+")) or (mode is None and flags & write):
                    raise PermissionError("open: only reading while a panel opens")
            if event == "sqlite3.connect" and str(args[0]) not in (":memory:", ""):
                raise PermissionError("sqlite3.connect: only in memory while a panel opens")

        return hook

    try:
        # Imported before the guard, as libraries import it (pandas does, whether or not it uses it): what it is then
        # asked to do raises its events and is refused, and its functions that raise none (writing memory, a pointer made
        # another type) are taken away, by their private names too.
        import ctypes

        def _no_ctypes(*args, **kw):
            raise PermissionError("ctypes is not available while a panel opens")

        ctypes.memmove = ctypes.memset = ctypes.cast = ctypes._cast = _no_ctypes
    except ImportError:
        pass
    try:
        import _posixsubprocess  # (multiprocessing starts its Python through it, with no audit event)

        def _refused(*args, **kw):
            raise PermissionError("starting programs is not available while a panel opens")

        _posixsubprocess.fork_exec = _refused
    except ImportError:
        pass
    # importlib.import_module, or a loader asked itself, raises no import event for a module built into Python: they make
    # it by these two, which refuse as the event does. (A fresh ctypes, Python source, takes what it calls from _ctypes.)
    import _imp

    def _refusing(make):
        def made(spec, *more):
            _refuse_afresh(spec.name)
            if spec.name == "_imp":
                raise ImportError("import _imp: not made again while a panel opens")
            return make(spec, *more)

        return made

    _imp.create_builtin = _refusing(_imp.create_builtin)
    if hasattr(_imp, "create_dynamic"):
        _imp.create_dynamic = _refusing(_imp.create_dynamic)
    for _module in ("ctypes", "_ctypes"):  # (ctypes keeps the addresses it took from _ctypes)
        for _addr in ("_memmove_addr", "_memset_addr", "_cast_addr"):
            if hasattr(sys.modules.get(_module), _addr):
                delattr(sys.modules[_module], _addr)
    sys.addaudithook(_quiet_hook())
    del _quiet_hook, _refusing

_code = _init["code"]
if _code.startswith("\ufeff"):
    _code = _code[1:]
# (Its traceback shows the lines that ran, even when the file has changed since or there is none.)
linecache.cache[_file] = (len(_code), None, _code.splitlines(True), _file)
# (The script's own __main__, as `python script.py` gives it.)
_main = types.ModuleType("__main__")
_main.__file__, _main.montage = _file, _m
sys.modules["__main__"] = _main
def _cancel_jobs():
    for j in jobs():  # (a script's background calls stop with it when it fails)
        try:
            j.cancel()
        except BaseException:
            pass


try:
    exec(compile(_code, _file, "exec"), _main.__dict__)
    wait_all()  # (its background calls finish, their callbacks run, before it ends)
except SystemExit as e:
    if e.code is None or e.code == 0:
        try:
            wait_all()
        except BaseException as w:
            _cancel_jobs()
            _end(False, "%s: %s: %s" % (_name, type(w).__name__, w))
        _end(True)
    _cancel_jobs()
    _end(False, "%s: exited with %s" % (_name, e.code))
except BaseException as e:
    _cancel_jobs()
    # Where in the script it went wrong: its last line there (or the syntax error's), and its own lines of the
    # traceback (Montage's are no help to the script's author).
    frames = [f for f in traceback.extract_tb(e.__traceback__) if f.filename == _file]
    syntax = isinstance(e, SyntaxError) and e.filename == _file
    line = e.lineno if syntax else (frames[-1].lineno if frames else None)
    if len(frames) > 1:
        sys.stderr.write("Traceback (most recent call last):\n" + "".join(traceback.format_list(frames)))
    # (The whole message, however many lines; a syntax error's as Python words it.)
    text = str(e)
    what = (type(e).__name__ + ": " + e.msg if syntax else type(e).__name__ + (": " + text if text else ""))
    _end(False, ("%s:%d: " % (_name, line) if line else _name + ": ") + what)
_end(True)
)py";

QByteArray line(const QJsonObject& o) { return QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n'; }

// The interpreter `exe` runs, when it is Python 3.8 or later (a launcher's or shim's own Python; else empty).
QString usablePython(const QString& exe) {
    QProcess p;
    p.start(exe, {QStringLiteral("-c"), QStringLiteral("import sys; print(sys.version_info >= (3, 8)); print(sys.executable)")});
    if (!p.waitForFinished(5000) || p.exitStatus() != QProcess::NormalExit) {
        p.kill();
        p.waitForFinished(1000);
        return {};
    }
    const QStringList lines = QString::fromUtf8(p.readAllStandardOutput()).split('\n', Qt::SkipEmptyParts);
    if (lines.value(0).trimmed() != QLatin1String("True")) return {};
    const QString real = lines.value(1).trimmed();
    return !real.isEmpty() && QFileInfo(real).isExecutable() ? real : exe;
}

}  // namespace

QString embeddedPython() {
    const QString env = qEnvironmentVariable("MONTAGE_EMBEDDED_PYTHON");
    if (!env.isEmpty()) return QFileInfo(env).isExecutable() ? env : QString();
    if (!QCoreApplication::instance()) return {};
#ifdef Q_OS_WIN
    const QString exe = QCoreApplication::applicationDirPath() + QStringLiteral("/montage-python.exe");
#else
    const QString exe = QCoreApplication::applicationDirPath() + QStringLiteral("/montage-python");
#endif
    return QFileInfo(exe).isExecutable() ? exe : QString();
}

namespace {

QString findPython(const QString& setting) {
    // Montage's own, when asked for by name.
    if (setting.compare(QLatin1String("builtin"), Qt::CaseInsensitive) == 0) {
        const QString own = embeddedPython();
        return own.isEmpty() ? QString() : usablePython(own);
    }
    // (One named is the one used: not another behind the user's back when it is not usable.)
    if (!setting.isEmpty()) return usablePython(QFileInfo(setting).isAbsolute() ? setting : QStandardPaths::findExecutable(setting));
    QStringList names{QStringLiteral("python3"), QStringLiteral("python")};
#ifdef Q_OS_WIN
    names << QStringLiteral("py");  // (the launcher, when python.exe is only the Store's alias)
#endif
    for (const QString& n : names) {
#ifdef Q_OS_MACOS
        // (An app opened from the Finder has a short PATH: Homebrew's and python.org's Python before the system's
        // /usr/bin/python3, which may only offer to install the developer tools.)
        QString exe = QStandardPaths::findExecutable(n, {QStringLiteral("/opt/homebrew/bin"), QStringLiteral("/usr/local/bin")});
        if (exe.isEmpty()) exe = QStandardPaths::findExecutable(n);
#else
        const QString exe = QStandardPaths::findExecutable(n);
#endif
        if (exe.isEmpty()) continue;
        if (const QString real = usablePython(exe); !real.isEmpty()) return real;
    }
    // None on the computer: Montage's own, when it has one.
    const QString own = embeddedPython();
    return own.isEmpty() ? QString() : usablePython(own);
}

}  // namespace

QString pythonInterpreter() {
    // (Looked for once for each setting, PATH and Montage's own Python: each look starts programs.)
    static std::mutex m;
    static std::map<QString, QString> found;
    const QString setting = prefs::text(QStringLiteral("programs/python"));
    const QString key = setting + QLatin1Char('\n') + qEnvironmentVariable("PATH") + QLatin1Char('\n') + embeddedPython();
    std::lock_guard lock(m);
    if (auto it = found.find(key); it != found.end()) return it->second;
    return found[key] = findPython(setting);
}

bool pythonIsBuiltin() {
    const QString exe = pythonInterpreter(), own = embeddedPython();
    return !exe.isEmpty() && !own.isEmpty() && QFileInfo(exe).canonicalFilePath() == QFileInfo(own).canonicalFilePath();
}

bool pythonAvailable() { return !pythonInterpreter().isEmpty(); }

bool isPythonScript(const QString& name) { return name.endsWith(QLatin1String(".py"), Qt::CaseInsensitive); }

QStringList scriptRequirements(const QString& code) {
    // The script's metadata block (PEP 723): "# /// script" to "# ///", each line a comment holding TOML.
    static const QRegularExpression block(QStringLiteral("(?m)^# /// script\\r?$\\n((?:^#(?:| .*)\\r?$\\n)+)^# ///\\r?$"));
    const QRegularExpressionMatch m = block.match(code);
    if (!m.hasMatch()) return {};
    QString toml;
    for (QString line : m.captured(1).split(QLatin1Char('\n'))) {
        if (line.endsWith(QLatin1Char('\r'))) line.chop(1);
        if (line.isEmpty()) continue;
        toml += line.mid(line.startsWith(QLatin1String("# ")) ? 2 : 1) + QLatin1Char('\n');
    }
    // Its "dependencies": an array of strings (which may hold "[" and "]" themselves, and comments between them), a key
    // of the block itself (one under a table such as [tool.x] is that tool's own).
    static const QRegularExpression table(QStringLiteral("(?m)^\\s*\\["));
    if (const QRegularExpressionMatch t = table.match(toml); t.hasMatch()) toml.truncate(t.capturedStart());
    static const QRegularExpression key(QStringLiteral("(?m)^\\s*dependencies\\s*=\\s*\\["));
    const QRegularExpressionMatch k = key.match(toml);
    if (!k.hasMatch()) return {};
    QStringList out;
    for (qsizetype i = k.capturedEnd(); i < toml.size(); ++i) {
        const QChar c = toml[i];
        if (c == QLatin1Char(']')) break;
        if (c == QLatin1Char('#')) {
            while (i < toml.size() && toml[i] != QLatin1Char('\n')) ++i;
        } else if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
            QString text;
            for (++i; i < toml.size() && toml[i] != c; ++i) {
                if (c == QLatin1Char('"') && toml[i] == QLatin1Char('\\') && i + 1 < toml.size()) ++i;
                text += toml[i];
            }
            if (!text.trimmed().isEmpty()) out << text.trimmed();
        }
    }
    return out;
}

bool pythonRequirementValid(const QString& requirement) {
    // A requirement as PEP 508 writes one: a project name, its extras, then version specifiers or "@ <url>", and an
    // environment marker. Never one of pip's options ("-e", "--index-url=...") or a bare path.
    static const QString name = QStringLiteral("[A-Za-z0-9](?:[A-Za-z0-9._-]*[A-Za-z0-9])?");
    static const QString op = QStringLiteral("(?:~=|===|==|!=|<=|>=|<|>)\\s*[A-Za-z0-9_.*+!-]+");
    static const QString marker = QStringLiteral(";[A-Za-z0-9_.'\" <>=!~(),-]*");
    static const QRegularExpression valid(QStringLiteral("^%1\\s*(?:\\[\\s*(?:%1(?:\\s*,\\s*%1)*)?\\s*\\])?\\s*"
                                                         "(?:@\\s*[A-Za-z][A-Za-z0-9+.-]*:\\S+(?:\\s+%3)?"
                                                         "|(?:\\(?\\s*%2(?:\\s*,\\s*%2)*\\s*\\)?)?\\s*(?:%3)?)$")
                                              .arg(name, op, marker));
    return requirement.size() <= 2000 && valid.match(requirement).hasMatch();
}

QString scriptEnvironmentFolder(const QString& name, const QString& file) {
    QString base = qEnvironmentVariable("MONTAGE_SCRIPT_ENVS");
    if (base.isEmpty()) base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/Script Environments");
    // Keyed by the script's file (or its name, for one not saved): its name kept readable, a hash keeping them apart.
    const QString id = file.isEmpty() ? name : QFileInfo(file).absoluteFilePath();
    QString readable = QFileInfo(name).completeBaseName();
    readable.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_-]")), QStringLiteral("_"));
    const QString hash = QString::fromLatin1(QCryptographicHash::hash(id.toUtf8(), QCryptographicHash::Sha1).toHex().left(12));
    return base + QLatin1Char('/') + readable.left(40) + QLatin1Char('-') + hash;
}

namespace {

// An environment's own Python, where its venv put it ("" when there is none): Scripts\python.exe for the Windows
// Python, bin/python.exe for MSYS2's, bin/python elsewhere.
QString environmentPython(const QString& folder) {
#ifdef Q_OS_WIN
    const QStringList places{QStringLiteral("/Scripts/python.exe"), QStringLiteral("/bin/python.exe"), QStringLiteral("/bin/python3.exe")};
#else
    const QStringList places{QStringLiteral("/bin/python"), QStringLiteral("/bin/python3")};
#endif
    for (const QString& p : places)
        if (QFileInfo(folder + p).isFile()) return folder + p;
    return {};
}

// Runs `exe args` to its end, what it writes going to the script's output, with the host kept alive and Stop heard.
bool runStep(const QString& exe, const QStringList& args, const ScriptOptions& o, QString* why) {
    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    // (What venv and pip write as UTF-8, as it is read, not in the console's code page on Windows.)
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("PYTHONUTF8"), QStringLiteral("1"));
    env.insert(QStringLiteral("PYTHONIOENCODING"), QStringLiteral("utf-8"));
    p.setProcessEnvironment(env);
    p.start(exe, args);
    if (!p.waitForStarted(10000)) return *why = QStringLiteral("%1 could not start: %2").arg(QFileInfo(exe).fileName(), p.errorString()), false;
    p.closeWriteChannel();
    QByteArray held;
    auto show = [&](bool all) {
        held += p.readAll();
        for (qsizetype nl; (nl = held.indexOf('\n')) >= 0;) {
            const QString line = QString::fromUtf8(held.left(nl)).remove(QLatin1Char('\r'));
            held.remove(0, nl + 1);
            if (o.print && !line.isEmpty()) o.print(line);
        }
        if (all && !held.trimmed().isEmpty() && o.print) o.print(QString::fromUtf8(held).trimmed());
    };
    while (p.state() != QProcess::NotRunning) {
        if (o.stopped && o.stopped()) {
            p.kill();
            p.waitForFinished(5000);
            return *why = QStringLiteral("Stopped"), false;
        }
        if (o.tick) o.tick();
        p.waitForReadyRead(20);
        show(false);
    }
    show(true);
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0)
        return *why = QStringLiteral("%1 %2 ended with exit code %3").arg(QFileInfo(exe).fileName(), args.mid(0, 3).join(QLatin1Char(' '))).arg(p.exitCode()), false;
    return true;
}

// The Python of the script's own environment, made with `python -m venv` and with `needs` installed into it when it
// first needs them (and the host has allowed it); empty with why when it cannot be had.
QString environmentFor(const QString& python, const QStringList& needs, const QString& name, const ScriptOptions& o, QString* why) {
    for (const QString& n : needs)
        if (!pythonRequirementValid(n)) {
            *why = QStringLiteral("%1 names \"%2\" as a package it needs, which is not a package's name (with any version it needs)").arg(name, n);
            return {};
        }
    const QString folder = scriptEnvironmentFolder(name, o.file);
    const QString record = folder + QStringLiteral("/montage-environment.json");
    QJsonObject kept;
    if (QFile f(record); f.open(QIODevice::ReadOnly)) kept = QJsonDocument::fromJson(f.readAll()).object();
    QString exe = environmentPython(folder);
    // (Made by another Python than the one used now, or no longer there: made again.)
    const bool usable = !exe.isEmpty() && QFileInfo(exe).isExecutable() && kept.value("python").toString() == python;
    QStringList installed;
    if (usable)
        for (const QJsonValue& v : kept.value("installed").toArray()) installed << v.toString();
    QStringList missing;
    for (const QString& n : needs)
        if (!installed.contains(n)) missing << n;
    if (usable && missing.isEmpty()) return exe;
    if (!o.allowInstall || !o.allowInstall(name, missing)) {
        *why = QStringLiteral("%1 needs Python packages not yet installed in its own environment: %2 (allow them to be installed to run it)")
                   .arg(name, missing.join(QStringLiteral(", ")));
        return {};
    }
    if (!usable) {
        QDir(folder).removeRecursively();
        if (o.print) o.print(QStringLiteral("Making %1's own Python environment in %2…").arg(name, QDir::toNativeSeparators(folder)));
        if (!QDir().mkpath(QFileInfo(folder).path()) || !runStep(python, {QStringLiteral("-m"), QStringLiteral("venv"), folder}, o, why)) {
            QDir(folder).removeRecursively();
            return {};
        }
        exe = environmentPython(folder);
        if (exe.isEmpty()) {
            *why = QStringLiteral("python -m venv made %1 with no Python in it").arg(QDir::toNativeSeparators(folder));
            QDir(folder).removeRecursively();
            return {};
        }
    }
    if (o.print) o.print(QStringLiteral("Installing %1…").arg(missing.join(QStringLiteral(", "))));
    if (!runStep(exe, QStringList{QStringLiteral("-m"), QStringLiteral("pip"), QStringLiteral("install"), QStringLiteral("--disable-pip-version-check"), QStringLiteral("--no-input"),
                             QStringLiteral("--")} + missing, o,
                 why))
        return {};
    installed += missing;
    QSaveFile f(record);
    if (f.open(QIODevice::WriteOnly)) {
        f.write(QJsonDocument(QJsonObject{{"python", python}, {"installed", QJsonArray::fromStringList(installed)}}).toJson());
        f.commit();
    }
    return exe;
}

}  // namespace

bool runPythonScript(const QString& code, const QString& name, const ScriptOptions& options, QString* error) {
    auto fail = [error](const QString& e) {
        if (error) *error = e;
        return false;
    };
    const QString exe = pythonInterpreter();
    if (exe.isEmpty()) return fail(QStringLiteral("No Python 3.8 or later was found: install one, or set MONTAGE_PYTHON to it"));
    // A script that names packages it needs runs in an environment of its own, with them installed there only.
    QString python = exe;
    if (const QStringList needs = scriptRequirements(code); !needs.isEmpty()) {
        QString why;
        python = environmentFor(exe, needs, name, options, &why);
        if (python.isEmpty()) return fail(why);
    }
    QProcess proc;
    // (-u: nothing held back; -X utf8: text as UTF-8 whatever the locale)
    proc.start(python, {QStringLiteral("-u"), QStringLiteral("-X"), QStringLiteral("utf8"), QStringLiteral("-c"),
                     QStringLiteral("import sys\n"
                                    // (Not the working directory's modules in place of the standard ones.)
                                    "if sys.path[:1] == ['']: del sys.path[0]\n"
                                    "import json\n"
                                    "exec(json.loads(sys.stdin.buffer.readline()))")});
    if (!proc.waitForStarted(10000)) return fail(QStringLiteral("Python could not start: %1").arg(proc.errorString()));
    proc.write(QJsonDocument(QJsonArray{QString::fromUtf8(kBoot)}).toJson(QJsonDocument::Compact).mid(1).chopped(1) + '\n');
    auto stop = [&] {
        proc.kill();
        proc.waitForFinished(5000);
        return fail(QStringLiteral("Stopped"));
    };
    QStringList tools = options.tools;
    QJsonArray args;
    for (const QString& a : options.args) args.append(a);
    const QJsonObject init{{"code", code}, {"name", name}, {"args", args}, {"project", options.project},
                           {"tools", QJsonArray::fromStringList(tools)}, {"quiet", options.quiet}, {"file", options.file}};
    QByteArray out, err;
    QString lastErr;  // the end of what it wrote to standard error (an interpreter that dies says why there)
    bool ended = false, ok = false, initSent = false;
    QString failure;
    auto print = [&](const QString& text) {
        if (options.print) options.print(text);
    };
    // One message from the script.
    auto handle = [&](const QByteArray& raw) {
        const QJsonObject m = QJsonDocument::fromJson(raw).object();
        const QString t = m.value("t").toString();
        if (t == QLatin1String("ready")) {
            if (!initSent) proc.write(line(init));
            initSent = true;
        } else if (t == QLatin1String("print")) {
            print(m.value("text").toString());
        } else if (t == QLatin1String("call")) {
            const QString tool = m.value("name").toString();
            if (options.stopped && options.stopped()) return false;  // (before the tool: a stopped script changes nothing)
            QString e;
            const QJsonObject result = options.call ? options.call(tool, m.value("args").toObject(), &e) : QJsonObject();
            if (options.stopped && options.stopped()) return false;
            QString text;
            for (const QJsonValue& c : result.value("content").toArray())
                if (c.toObject().value("type").toString() == QLatin1String("text")) text += c.toObject().value("text").toString();
            if (result.isEmpty()) {
                proc.write(line({{"error", QStringLiteral("%1: %2").arg(tool, e.isEmpty() ? QStringLiteral("no answer") : e)}}));
            } else if (result.value("isError").toBool()) {
                proc.write(line({{"error", QStringLiteral("%1: %2").arg(tool, text)}}));
            } else if (result.contains("structuredContent")) {
                QJsonObject r = result.value("structuredContent").toObject();
                if (!text.isEmpty()) r["message"] = text;
                proc.write(line({{"result", r}}));
            } else {
                proc.write(line({{"result", QJsonObject{{"text", text}}}}));
            }
        } else if (t == QLatin1String("panel")) {
            if (!options.panel) {
                proc.write(line({{"error", QStringLiteral("montage.panel: panels open in the Montage app (montage-cli script --press <button> answers one)")}}));
                return true;
            }
            if (options.stopped && options.stopped()) return false;
            QString e;
            const std::optional<QJsonObject> values = options.panel(m.value("description").toObject(), &e);
            if (!e.isEmpty()) proc.write(line({{"error", QStringLiteral("montage.panel: %1").arg(e)}}));
            else if (!values) proc.write(line({{"end", true}}));  // described: it runs again when a button is pressed
            else proc.write(line({{"values", *values}}));
        } else if (t == QLatin1String("set_panel")) {
            QString e;
            if (!options.setPanel) proc.write(line({{"error", QStringLiteral("montage.set_panel: this script has no panel open")}}));
            else if (!options.setPanel(m.value("values").toObject(), &e)) proc.write(line({{"error", QStringLiteral("montage.set_panel: %1").arg(e)}}));
            else proc.write(line({{"ok", true}}));
        } else if (t == QLatin1String("done")) {
            ended = ok = true;
        } else if (t == QLatin1String("failed")) {
            ended = true;
            failure = m.value("error").toString();
        } else if (!raw.trimmed().isEmpty()) {
            print(QString::fromUtf8(raw));  // (not a message: shown as it is)
        }
        return true;
    };
    auto drain = [&] {
        out += proc.readAllStandardOutput();
        err += proc.readAllStandardError();
        for (;;) {
            // What programs it runs (or Python itself) write: the script's output too, a line at each "\n", "\r\n" or
            // lone "\r" (progress written over itself).
            const qsizetype n = err.indexOf('\n'), r = err.indexOf('\r');
            const qsizetype nl = n < 0 ? r : r < 0 ? n : std::min(n, r);
            if (nl < 0 || (err[nl] == '\r' && nl == err.size() - 1)) break;
            const QString text = QString::fromUtf8(err.left(nl));
            err.remove(0, err[nl] == '\r' && nl + 1 < err.size() && err[nl + 1] == '\n' ? nl + 2 : nl + 1);
            print(text);
            lastErr = (lastErr + '\n' + text).right(2000);
        }
        for (qsizetype nl; (nl = out.indexOf('\n')) >= 0;) {
            const QByteArray raw = out.left(nl);
            out.remove(0, nl + 1);
            if (!handle(raw)) return false;
        }
        return true;
    };
    for (;;) {
        if (options.stopped && options.stopped()) return stop();
        if (options.tick) options.tick();
        proc.waitForReadyRead(20);
        if (!drain()) return stop();
        if (proc.state() == QProcess::NotRunning) {
            if (!drain()) return stop();
            break;
        }
    }
    if (err.endsWith('\r')) err.chop(1);
    if (!err.isEmpty()) print(QString::fromUtf8(err)), lastErr += QString::fromUtf8(err);
    if (ended) return ok || fail(failure);
    if (proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0) return true;  // (os._exit(0))
    const QString why = lastErr.trimmed().section('\n', -1);
    return fail(QStringLiteral("%1: Python ended (exit code %2)%3").arg(name).arg(proc.exitCode()).arg(why.isEmpty() ? QString() : ": " + why));
}

}  // namespace montage
