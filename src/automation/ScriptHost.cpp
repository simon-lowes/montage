#include "ScriptHost.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QElapsedTimer>
#include <QJsonValue>
#include <QProcess>
#include <QThread>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "automation/McpServer.h"
#include "automation/PythonHost.h"

#ifndef Q_OS_WIN
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>

#include <cerrno>
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <wchar.h>
#endif

#ifdef MONTAGE_WITH_LUA
// (Lua is compiled as C++ here: its headers without lua.hpp's extern "C", and its errors are C++ exceptions.)
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
#endif

namespace montage {

ScriptOptions toolScriptOptions(McpServer& server, const QString& project) {
    ScriptOptions o;
    o.project = project;
    auto request = [&server](const QString& method, const QJsonObject& params) {
        static int id = 0;
        QJsonObject msg{{"jsonrpc", "2.0"}, {"id", ++id}, {"method", method}};
        if (!params.isEmpty()) msg["params"] = params;
        const std::vector<std::string> lines = server.handle(QJsonDocument(msg).toJson(QJsonDocument::Compact).toStdString());
        return lines.empty() ? QJsonObject() : QJsonDocument::fromJson(QByteArray::fromStdString(lines.back())).object();
    };
    auto takesProject = std::make_shared<QStringList>();
    for (const QJsonValue& v : request("tools/list", {}).value("result").toObject().value("tools").toArray()) {
        const QJsonObject t = v.toObject();
        o.tools << t.value("name").toString();
        if (t.value("inputSchema").toObject().value("properties").toObject().contains("project")) *takesProject << t.value("name").toString();
    }
    o.call = [request, takesProject, project](const QString& name, const QJsonObject& args, QString* error) {
        QJsonObject a = args;
        if (!project.isEmpty() && !a.contains("project") && takesProject->contains(name)) a["project"] = project;
        const QJsonObject reply = request("tools/call", QJsonObject{{"name", name}, {"arguments", a}});
        if (reply.contains("error")) {
            if (error) *error = reply.value("error").toObject().value("message").toString();
            return QJsonObject();
        }
        return reply.value("result").toObject();
    };
    return o;
}

#ifndef MONTAGE_WITH_LUA

bool scriptingAvailable() { return false; }
static bool runLuaScript(const QString&, const QString&, const ScriptOptions&, QString* error) {
    if (error) *error = QStringLiteral("This build of Montage has no Lua");
    return false;
}

#else

bool scriptingAvailable() { return true; }

namespace {

const char* kHostKey = "montage.host";
const char* kStopKey = "montage.stop";  // the error a stopped script is ended with (no pcall keeps it)
const char* kDoneKey = "montage.done";  // and a script that has described its panel (it ends there, successfully)
const char* kEndingKey = "montage.ending";  // which of the two is ending the script (the hook raises it again)
const char* kStopped = "Stopped";

const ScriptOptions& host(lua_State* L) {
    lua_getfield(L, LUA_REGISTRYINDEX, kHostKey);
    const auto* o = static_cast<const ScriptOptions*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return *o;
}

void hook(lua_State* L, lua_Debug*);

// Ends the script with the value under `key` (stopped, or done), which pcall, xpcall and coroutine.resume pass on (see
// kPrelude), and the hook from now on at every instruction raising it again, so a script that catches it anyway
// cannot go on for long.
[[noreturn]] void endScript(lua_State* L, const char* key) {
    lua_getfield(L, LUA_REGISTRYINDEX, key);
    lua_setfield(L, LUA_REGISTRYINDEX, kEndingKey);
    lua_sethook(L, hook, LUA_MASKCOUNT, 1);
    // The main thread too (raised in a coroutine, it could be caught where the prelude does not reach).
    lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_MAINTHREAD);
    if (lua_State* main = lua_tothread(L, -1); main && main != L) lua_sethook(main, hook, LUA_MASKCOUNT, 1);
    lua_pop(L, 1);
    lua_getfield(L, LUA_REGISTRYINDEX, key);
    lua_error(L);
    std::abort();  // (lua_error does not return)
}

[[noreturn]] void stopScript(lua_State* L) { endScript(L, kStopKey); }

// JSON null in a result's arrays and as montage.null (a NULL light userdata, as lua-cjson's).
bool isNull(lua_State* L, int index) { return lua_islightuserdata(L, index) && !lua_touserdata(L, index); }

void push(lua_State* L, const QJsonValue& v);

void pushObject(lua_State* L, const QJsonObject& o) {
    luaL_checkstack(L, 3, "a result nested too deeply");  // (a C function is promised only 20 slots)
    lua_createtable(L, 0, int(o.size()));
    for (auto it = o.begin(); it != o.end(); ++it) {
        if (it.value().isNull() || it.value().isUndefined()) continue;
        push(L, it.value());
        lua_setfield(L, -2, it.key().toUtf8().constData());
    }
}

void push(lua_State* L, const QJsonValue& v) {
    switch (v.type()) {
        case QJsonValue::Bool: lua_pushboolean(L, v.toBool()); break;
        case QJsonValue::Double: {
            const double d = v.toDouble();
            if (d == std::floor(d) && std::fabs(d) < 9.0e15) lua_pushinteger(L, lua_Integer(d));
            else lua_pushnumber(L, d);
            break;
        }
        case QJsonValue::String: {
            const QByteArray s = v.toString().toUtf8();
            lua_pushlstring(L, s.constData(), size_t(s.size()));
            break;
        }
        case QJsonValue::Array: {
            const QJsonArray a = v.toArray();
            luaL_checkstack(L, 3, "a result nested too deeply");
            lua_createtable(L, int(a.size()), 0);
            for (qsizetype i = 0; i < a.size(); ++i) {
                if (a[i].isNull()) lua_pushlightuserdata(L, nullptr);  // (nil would leave a hole that ends # and ipairs)
                else push(L, a[i]);
                lua_rawseti(L, -2, lua_Integer(i + 1));
            }
            break;
        }
        case QJsonValue::Object: pushObject(L, v.toObject()); break;
        default: lua_pushnil(L);
    }
}

// A Lua value as JSON: a table whose keys are whole numbers from 1 is an array (gaps as null), any other an object
// (keys strings or numbers); montage.null is null. What JSON cannot hold (NaN, infinity, integers past 2^53, a function,
// a key that is neither string nor number) is an error rather than a different value.
QJsonValue toJson(lua_State* L, int index, int depth = 0, int64_t* values = nullptr) {
    // (a table held many times over is copied each time: {t, t} nested 60 deep would be 2^60 values)
    int64_t count = 0;
    if (!values) values = &count;
    if (++*values > 1000000) luaL_error(L, "a tool's argument is too large (a million values, or a table held many times over)");
    index = lua_absindex(L, index);
    switch (lua_type(L, index)) {
        case LUA_TBOOLEAN: return bool(lua_toboolean(L, index));
        case LUA_TNUMBER: {
            if (lua_isinteger(L, index)) {
                const lua_Integer i = lua_tointeger(L, index);
                if (i > (lua_Integer(1) << 53) || i < -(lua_Integer(1) << 53)) luaL_error(L, "%I is too large for a tool's argument", i);
                return double(i);
            }
            const double d = lua_tonumber(L, index);
            if (!std::isfinite(d)) luaL_error(L, "a tool's argument cannot be %s", std::isnan(d) ? "NaN" : "infinite");
            return d;
        }
        case LUA_TLIGHTUSERDATA:
            if (isNull(L, index)) return QJsonValue(QJsonValue::Null);
            luaL_error(L, "a tool's argument cannot be a userdata");
            return {};
        case LUA_TSTRING: {
            size_t n = 0;
            const char* s = lua_tolstring(L, index, &n);
            return QString::fromUtf8(s, qsizetype(n));
        }
        case LUA_TTABLE: {
            if (depth > 64) luaL_error(L, "a table nested too deeply (or holding itself)");
            luaL_checkstack(L, 4, "a table nested too deeply");  // each level holds a key, a value and a copy
            lua_Integer keys = 0, last = 0;
            bool sequence = true;
            lua_pushnil(L);
            while (lua_next(L, index)) {
                ++keys;
                const int kt = lua_type(L, -2);
                if (kt != LUA_TSTRING && kt != LUA_TNUMBER) luaL_error(L, "a table key in a tool's argument must be a string or a number");
                if (lua_isinteger(L, -2) && lua_tointeger(L, -2) >= 1) last = std::max(last, lua_tointeger(L, -2));
                else sequence = false;
                lua_pop(L, 1);
            }
            // An array (with null for each gap, unless the gaps outnumber what is there).
            if (sequence && keys > 0 && last <= 2 * keys + 16) {
                QJsonArray a;
                for (lua_Integer i = 1; i <= last; ++i) {
                    lua_rawgeti(L, index, i);
                    a.append(lua_isnil(L, -1) ? QJsonValue(QJsonValue::Null) : toJson(L, -1, depth + 1, values));
                    lua_pop(L, 1);
                }
                return a;
            }
            QJsonObject o;
            lua_pushnil(L);
            while (lua_next(L, index)) {
                lua_pushvalue(L, -2);  // (a copy: tostring on the key itself would confuse lua_next)
                const QString key = QString::fromUtf8(lua_tostring(L, -1));
                lua_pop(L, 1);
                o[key] = toJson(L, -1, depth + 1, values);
                lua_pop(L, 1);
            }
            return o;
        }
        case LUA_TNIL:
        case LUA_TNONE: return QJsonValue();
        default:
            luaL_error(L, "a tool's argument cannot be a %s", luaL_typename(L, index));
            return {};
    }
}

// A tool's answer as Lua: its structured result, else its text; its error raised.
int callTool(lua_State* L, const QString& name, int argsIndex) {
    const ScriptOptions& o = host(L);
    QJsonObject args;
    if (!lua_isnoneornil(L, argsIndex)) {
        luaL_checktype(L, argsIndex, LUA_TTABLE);
        const QJsonValue v = toJson(L, argsIndex);
        args = v.toObject();
    }
    if (o.stopped && o.stopped()) stopScript(L);  // (before the tool: a stopped script changes nothing more)
    QString error;
    const QJsonObject result = o.call ? o.call(name, args, &error) : QJsonObject();
    if (o.stopped && o.stopped()) stopScript(L);
    if (result.isEmpty()) return luaL_error(L, "%s: %s", name.toUtf8().constData(), (error.isEmpty() ? QStringLiteral("no answer") : error).toUtf8().constData());
    QString text;
    for (const QJsonValue& c : result.value("content").toArray())
        if (c.toObject().value("type").toString() == QLatin1String("text")) text += c.toObject().value("text").toString();
    if (result.value("isError").toBool()) return luaL_error(L, "%s: %s", name.toUtf8().constData(), text.toUtf8().constData());
    if (result.contains("structuredContent")) {
        pushObject(L, result.value("structuredContent").toObject());
        if (!text.isEmpty()) {
            const QByteArray t = text.toUtf8();
            lua_pushlstring(L, t.constData(), size_t(t.size()));
            lua_setfield(L, -2, "message");
        }
    } else {
        lua_createtable(L, 0, 1);
        const QByteArray t = text.toUtf8();
        lua_pushlstring(L, t.constData(), size_t(t.size()));
        lua_setfield(L, -2, "text");
    }
    return 1;
}

int montageCall(lua_State* L) { return callTool(L, QString::fromUtf8(luaL_checkstring(L, 1)), 2); }

// montage.add_title{...}: the tool by its name without "montage_".
int montageShorthand(lua_State* L) {
    const QString name = QString::fromUtf8(lua_tostring(L, lua_upvalueindex(1)));
    // Called as montage.x{...} or montage:x{...}.
    const int argsIndex = lua_gettop(L) >= 2 && lua_istable(L, 1) && lua_rawequal(L, 1, lua_upvalueindex(2)) ? 2 : 1;
    return callTool(L, name, argsIndex);
}

int montageIndex(lua_State* L) {
    const QString key = QString::fromUtf8(luaL_checkstring(L, 2));
    const QString name = key.startsWith(QLatin1String("montage_")) ? key : QStringLiteral("montage_") + key;
    if (!host(L).tools.contains(name)) return luaL_error(L, "no tool montage.%s (montage.tools() lists them)", key.toUtf8().constData());
    lua_pushstring(L, name.toUtf8().constData());
    lua_pushvalue(L, 1);
    lua_pushcclosure(L, montageShorthand, 2);
    return 1;
}

int montageTools(lua_State* L) {
    const QStringList& tools = host(L).tools;
    lua_createtable(L, int(tools.size()), 0);
    for (qsizetype i = 0; i < tools.size(); ++i) {
        lua_pushstring(L, tools[i].toUtf8().constData());
        lua_rawseti(L, -2, lua_Integer(i + 1));
    }
    return 1;
}

int montagePrint(lua_State* L) {
    QStringList parts;
    for (int i = 1; i <= lua_gettop(L); ++i) parts << QString::fromUtf8(luaL_tolstring(L, i, nullptr)), lua_pop(L, 1);
    if (const ScriptOptions& o = host(L); o.print) o.print(parts.join(QLatin1Char('\t')));
    return 0;
}

// montage.json(value): a value as JSON text, to print a result.
int montageJson(lua_State* L) {
    const QJsonValue v = toJson(L, 1);
    const QByteArray s = v.isObject() ? QJsonDocument(v.toObject()).toJson(QJsonDocument::Indented)
                         : v.isArray() ? QJsonDocument(v.toArray()).toJson(QJsonDocument::Indented)
                                       : QJsonDocument(QJsonArray{v}).toJson(QJsonDocument::Compact).mid(1).chopped(1);
    lua_pushlstring(L, s.constData(), size_t(s.size()));
    return 1;
}

// montage.panel{...}: the script's panel described to the host, which answers with what it holds (or ends the script).
int montagePanel(lua_State* L) {
    const ScriptOptions& o = host(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    const QJsonValue description = toJson(L, 1);
    if (!o.panel) return luaL_error(L, "montage.panel: panels open in the Montage app (montage-cli script --press <button> answers one)");
    if (o.stopped && o.stopped()) stopScript(L);
    QString error;
    const std::optional<QJsonObject> values = o.panel(description.toObject(), &error);
    if (!error.isEmpty()) return luaL_error(L, "montage.panel: %s", error.toUtf8().constData());
    if (!values) endScript(L, kDoneKey);  // described: it runs again when a button is pressed
    pushObject(L, *values);
    return 1;
}

int montageSetPanel(lua_State* L) {
    const ScriptOptions& o = host(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    const QJsonValue values = toJson(L, 1);
    if (!o.setPanel) return luaL_error(L, "montage.set_panel: this script has no panel open");
    QString error;
    if (!o.setPanel(values.toObject(), &error)) return luaL_error(L, "montage.set_panel: %s", error.toUtf8().constData());
    return 0;
}

// montage.sleep(seconds): waits, the host kept alive (its window answering) and Stop heard.
int montageSleep(lua_State* L) {
    const ScriptOptions& o = host(L);
    const qint64 ms = qint64(std::clamp(double(luaL_checknumber(L, 1)), 0.0, 86400.0) * 1000);
    QElapsedTimer t;
    t.start();
    for (;;) {
        if (o.tick) o.tick();
        if (o.stopped && o.stopped()) stopScript(L);
        const qint64 left = ms - t.elapsed();
        if (left <= 0) break;
        QThread::msleep(std::min<qint64>(left, 5));
    }
    return 0;
}

// montage.now(): seconds on a steady clock (for timing waits).
int montageNow(lua_State* L) {
    static QElapsedTimer clock;
    if (!clock.isValid()) clock.start();
    lua_pushnumber(L, double(clock.nsecsElapsed()) / 1e9);
    return 1;
}

// --- os.execute and io.popen, run without holding up the host ---
//
// Lua's own wait in system() and pclose() for the program, so the app's window froze while one ran, and Stop could not
// end it. Here a program runs through the system's shell as a QProcess while the host is kept alive (its window
// answering) and Stop heard (the program is ended with the script). In the app (no standard input) what the program
// writes that the script does not read goes to the script's output; elsewhere (montage-cli) the program shares the
// terminal, as Lua's own would.

// The command `cmd` run as the system's shell runs it (sh -c, or cmd /c on Windows: text beyond ASCII kept). In the app
// (`ownGroup`) it leads a process group of its own on Unix, so that ending it ends what it started too (montage-cli
// leaves it in the terminal's, where Ctrl+C reaches it and it may read the terminal).
void shellCommand(QProcess& p, const QString& cmd, bool ownGroup) {
#ifdef Q_OS_WIN
    Q_UNUSED(ownGroup);
    p.setProgram(qEnvironmentVariable("COMSPEC", QStringLiteral("cmd.exe")));
    p.setNativeArguments(QStringLiteral("/d /s /c \"%1\"").arg(cmd));
#else
    p.setProgram(QStringLiteral("/bin/sh"));
    p.setArguments({QStringLiteral("-c"), cmd});
    if (ownGroup) p.setChildProcessModifier([] { ::setpgid(0, 0); });
#endif
}

// How a program's pipes are opened: in text mode on Windows, as the C library's popen and system do there ("\r\n"
// read as "\n", and "\n" written as "\r\n").
QIODevice::OpenMode pipeMode() {
#ifdef Q_OS_WIN
    return QIODevice::ReadWrite | QIODevice::Text;
#else
    return QIODevice::ReadWrite;
#endif
}

#ifdef Q_OS_WIN
// The programs attached to the console the shell `root` runs in: this process's own console's when the shell shares it,
// else the shell's, attached to for the moment where this process has none (the app). Empty when it cannot be told.
std::vector<DWORD> consoleOf(DWORD root) {
    static std::mutex attaching;  // (one console at a time is a process's)
    std::lock_guard<std::mutex> l(attaching);
    std::vector<DWORD> ids(4096);
    auto listed = [&]() -> std::vector<DWORD> {
        const DWORD n = GetConsoleProcessList(ids.data(), DWORD(ids.size()));
        if (n == 0 || n > ids.size()) return {};
        std::vector<DWORD> out(ids.begin(), ids.begin() + n);
        return std::find(out.begin(), out.end(), root) != out.end() ? out : std::vector<DWORD>{};
    };
    if (std::vector<DWORD> mine = listed(); !mine.empty()) return mine;
    if (GetConsoleProcessList(ids.data(), DWORD(ids.size())) != 0 || !AttachConsole(root)) return {};  // (a console of its own)
    std::vector<DWORD> its = listed();
    FreeConsole();
    return its;
}

// Whether the program `pid` is a Windows program, one with windows and no console (its file's subsystem, as its PE
// header names it): false when that cannot be told.
bool windowsProgram(DWORD pid) {
    const HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    std::vector<wchar_t> image(32768);
    DWORD n = DWORD(image.size());
    const BOOL named = QueryFullProcessImageNameW(h, 0, image.data(), &n);
    CloseHandle(h);
    if (!named || n == 0 || n >= image.size()) return false;
    image[n] = L'\0';
    const HANDLE f = CreateFileW(image.data(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    unsigned char head[4096];
    DWORD got = 0;
    const BOOL read = ReadFile(f, head, DWORD(sizeof head), &got, nullptr);
    CloseHandle(f);
    if (!read || got < 0x40 || head[0] != 'M' || head[1] != 'Z') return false;
    // ("PE\0\0" where the DOS header says, its file header's 20 bytes, then the optional header, with the subsystem 68
    // bytes in, in both its 32-bit and 64-bit forms)
    const quint64 pe = quint64(head[0x3c]) | quint64(head[0x3d]) << 8 | quint64(head[0x3e]) << 16 | quint64(head[0x3f]) << 24;
    if (pe + 4 + 20 + 70 > got || std::memcmp(head + pe, "PE\0\0", 4) != 0) return false;
    const unsigned subsystem = unsigned(head[pe + 4 + 20 + 68]) | unsigned(head[pe + 4 + 20 + 69]) << 8;
    return subsystem == 2;  // (IMAGE_SUBSYSTEM_WINDOWS_GUI)
}

// Ends what the program `p` started, and what they started in turn (Windows keeps no process group: the programs are
// found by who started them, each started after its starter, so a number used again by a later program is not taken
// for one of them). The shell's program would otherwise outlive it: "ping -t" run through cmd /c went on writing. Only
// those in the shell's console are ended, as a console's Ctrl+C would end them: a program started with "start" has a
// console of its own (or, a window's, none) and is left running, as Lua's own leaves it. (When the console cannot be
// told, every one but a program with a console of its own, one whose console host it started after it began, as
// "start" gives one, or a Windows program, which has none, and what they started.)
void endStarted(const QProcess& p) {
    const qint64 root = p.processId();
    if (root <= 0) return;
    const std::vector<DWORD> console = consoleOf(DWORD(root));
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    std::vector<std::pair<DWORD, DWORD>> all;           // (program, its starter)
    std::vector<std::pair<DWORD, DWORD>> consoleHosts;  // (console host, its starter): a program with a console of its own
    PROCESSENTRY32W e{};
    e.dwSize = sizeof e;
    for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e)) {
        all.emplace_back(e.th32ProcessID, e.th32ParentProcessID);
        if (_wcsicmp(e.szExeFile, L"conhost.exe") == 0 || _wcsicmp(e.szExeFile, L"OpenConsole.exe") == 0)
            consoleHosts.emplace_back(e.th32ProcessID, e.th32ParentProcessID);
    }
    CloseHandle(snap);
    auto started = [](DWORD pid) -> ULONGLONG {
        const HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!h) return 0;
        FILETIME made, ended, kernel, user;
        ULONGLONG at = 0;
        if (GetProcessTimes(h, &made, &ended, &kernel, &user)) at = (ULONGLONG(made.dwHighDateTime) << 32) | made.dwLowDateTime;
        CloseHandle(h);
        return at;
    };
    // (a console host started before the program began was another's, whose number the program has now; one whose
    // start cannot be told is taken as its own)
    auto ownConsole = [&](DWORD pid) {
        const ULONGLONG at = started(pid);
        return std::any_of(consoleHosts.begin(), consoleHosts.end(), [&](const auto& h) {
            if (h.second != pid) return false;
            const ULONGLONG hostAt = started(h.first);
            return hostAt == 0 || hostAt >= at;
        });
    };
    std::vector<DWORD> tree{DWORD(root)};
    std::vector<bool> own{false};  // (a program with a console of its own or none, or started by one)
    for (size_t i = 0; i < tree.size(); ++i) {
        const ULONGLONG starterAt = started(tree[i]);
        for (const auto& [pid, starter] : all)
            if (starter == tree[i] && pid != tree[i] && std::find(tree.begin(), tree.end(), pid) == tree.end() && started(pid) >= starterAt) {
                tree.push_back(pid);
                own.push_back(console.empty() && (own[i] || ownConsole(pid) || windowsProgram(pid)));
            }
    }
    for (size_t i = tree.size(); i-- > 1;) {
        if (!console.empty() && std::find(console.begin(), console.end(), tree[i]) == console.end()) continue;
        // (the shell's console not told, as when this process has a console the shell does not share, Qt having
        // started it without a window: a program whose console host it started has a console of its own, as "start"
        // gives one, and a Windows program has none; it and what it started are left)
        if (console.empty() && own[i]) continue;
        if (const HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, tree[i])) {
            TerminateProcess(h, 1);
            CloseHandle(h);
        }
    }
}
#endif

// Ends the program and what it started (on Unix its process group, when it leads one; on Windows every program it
// started).
void endProgram(QProcess& p) {
#ifndef Q_OS_WIN
    if (const qint64 pid = p.processId(); pid > 0 && ::getpgid(pid_t(pid)) == pid_t(pid)) ::kill(-pid_t(pid), SIGKILL);
#else
    endStarted(p);
#endif
    p.kill();
    p.waitForFinished(5000);
}

// Whole lines of `more` (added to what `held` kept) to the script's output; what follows the last line end is held,
// or written too when `flush`.
void printLines(const ScriptOptions& o, QByteArray& held, const QByteArray& more, bool flush) {
    held += more;
    for (qsizetype nl; (nl = held.indexOf('\n')) >= 0;) {
        QByteArray line = held.left(nl);
        held.remove(0, nl + 1);
        if (line.endsWith('\r')) line.chop(1);
        if (o.print) o.print(QString::fromUtf8(line));
    }
    if (flush && !held.isEmpty()) {
        if (o.print) o.print(QString::fromUtf8(held));
        held.clear();
    }
}

// One wait of 20 ms at most for `p`, with the host kept alive; a stopped script ends its program and stops.
void pump(lua_State* L, QProcess& p) {
    const ScriptOptions& o = host(L);
    if (o.tick) o.tick();
    if (o.stopped && o.stopped()) {
        endProgram(p);
        stopScript(L);
    }
    if (p.state() != QProcess::NotRunning) p.waitForReadyRead(20);
}

// What os.execute and a pipe's close return, as Lua's: true or fail, "exit" and the exit code ("signal" for a program
// that crashed or was ended).
int processResult(lua_State* L, const QProcess& p) {
    if (p.error() == QProcess::FailedToStart) {
        luaL_pushfail(L);
        lua_pushstring(L, p.errorString().toUtf8().constData());
        lua_pushinteger(L, 0);
        return 3;
    }
    const bool crashed = p.exitStatus() == QProcess::CrashExit;
    const int code = p.exitCode();
    if (!crashed && code == 0) lua_pushboolean(L, 1);
    else luaL_pushfail(L);
    lua_pushstring(L, crashed ? "signal" : "exit");
    lua_pushinteger(L, code);
    return 3;
}

int osExecute(lua_State* L) {
    const char* cmd = luaL_optstring(L, 1, nullptr);
    if (!cmd) {
        lua_pushboolean(L, 1);  // (a shell is there)
        return 1;
    }
    const ScriptOptions& o = host(L);
    QProcess p;
    shellCommand(p, QString::fromUtf8(cmd), o.noStdin);
    if (o.noStdin) {
        p.setProcessChannelMode(QProcess::MergedChannels);
    } else {
        p.setProcessChannelMode(QProcess::ForwardedChannels);
        p.setInputChannelMode(QProcess::ForwardedInputChannel);
    }
    p.start(pipeMode());
    if (!p.waitForStarted(10000)) return processResult(L, p);
    if (o.noStdin) p.closeWriteChannel();
    QByteArray held;
    while (p.state() != QProcess::NotRunning) {
        pump(L, p);
        if (o.noStdin) printLines(o, held, p.readAll(), false);
    }
    if (o.noStdin) printLines(o, held, p.readAll(), true);
    return processResult(L, p);
}

const char* kPipeMeta = "montage.pipe";

// io.popen's file: the program's output read as it comes (mode "r"), or its input written ("w").
struct Pipe {
    QProcess* proc = nullptr;
    QByteArray in;    // read and not yet taken by the script
    QByteArray held;  // the part of a line of its other output not yet shown
    bool writing = false;
    // (Unix, read: the program's output comes through a pipe of this pipe's own, not QProcess's, so that close() can
    // close its end as Lua's pclose does: QProcess has no way to, and goes on reading what it is sent)
    int fd = -1;
    bool eof = false;
};

// What the program has written to a pipe being read, as far as it has come (never waited for).
QByteArray takeOutput(Pipe& p) {
#ifndef Q_OS_WIN
    if (p.fd >= 0) {
        QByteArray got;
        char buf[65536];
        while (got.size() < (4 << 20)) {
            const ssize_t n = ::read(p.fd, buf, sizeof buf);
            if (n > 0) got.append(buf, qsizetype(n));
            else if (n == 0) {
                p.eof = true;
                break;
            } else if (errno != EINTR) break;
        }
        return got;
    }
#endif
    return p.proc->readAllStandardOutput();
}

Pipe* pipeOf(lua_State* L, int index = 1) {
    auto* p = static_cast<Pipe*>(luaL_checkudata(L, index, kPipeMeta));
    if (!p->proc) luaL_error(L, "attempt to use a closed file");
    return p;
}

// Its other output (standard error when read, its output when written to) shown, in the app.
void showOther(lua_State* L, Pipe& p, bool flush) {
    const ScriptOptions& o = host(L);
    if (!o.noStdin) return;
    printLines(o, p.held, p.writing ? p.proc->readAllStandardOutput() : p.proc->readAllStandardError(), flush);
}

// One wait of 20 ms at most for a pipe being read, as pump's: for its own pipe to have more, with its errors read and
// its end heard all the same.
void pumpRead(lua_State* L, Pipe& p) {
#ifndef Q_OS_WIN
    if (p.fd >= 0 && !p.eof) {
        const ScriptOptions& o = host(L);
        if (o.tick) o.tick();
        if (o.stopped && o.stopped()) {
            endProgram(*p.proc);
            stopScript(L);
        }
        pollfd f{p.fd, POLLIN, 0};
        ::poll(&f, 1, 20);
        if (p.proc->state() != QProcess::NotRunning) p.proc->waitForReadyRead(0);
        return;
    }
#endif
    pump(L, *p.proc);
}

// Reads into the pipe's buffer until `enough` or the program has ended.
void fill(lua_State* L, Pipe& p, const std::function<bool(const QByteArray&)>& enough) {
    for (;;) {
        p.in += takeOutput(p);
        showOther(L, p, false);
        if (enough(p.in)) return;
        if (p.proc->state() == QProcess::NotRunning) {
            p.in += takeOutput(p);
            showOther(L, p, true);
            return;
        }
        pumpRead(L, p);
    }
}

// One of read's formats: pushes what it read and returns true, or pushes fail (nothing left) and returns false.
bool readOne(lua_State* L, Pipe& p, int arg) {
    if (lua_type(L, arg) == LUA_TNUMBER) {
        lua_Integer n = luaL_checkinteger(L, arg);
        if (n < 0) n = std::numeric_limits<lua_Integer>::max();  // (as Lua's own: a count that big reads it all)
        fill(L, p, [n](const QByteArray& b) { return b.size() >= std::max<lua_Integer>(n, 1); });
        if (p.in.isEmpty()) {  // (at its end; 0 asks only whether there is more)
            luaL_pushfail(L);
            return false;
        }
        const qsizetype take = qsizetype(std::min<lua_Integer>(n, p.in.size()));
        lua_pushlstring(L, p.in.constData(), size_t(take));
        p.in.remove(0, take);
        return true;
    }
    const char* f = luaL_checkstring(L, arg);
    if (*f == '*') ++f;  // (Lua 5.3's "*l")
    switch (*f) {
        case 'l':
        case 'L': {
            fill(L, p, [](const QByteArray& b) { return b.contains('\n'); });
            const qsizetype nl = p.in.indexOf('\n');
            if (nl < 0 && p.in.isEmpty()) {
                luaL_pushfail(L);
                return false;
            }
            const qsizetype take = nl < 0 ? p.in.size() : nl + 1;
            lua_pushlstring(L, p.in.constData(), size_t(nl >= 0 && *f == 'l' ? nl : take));
            p.in.remove(0, take);
            return true;
        }
        case 'a':
            fill(L, p, [](const QByteArray&) { return false; });
            lua_pushlstring(L, p.in.constData(), size_t(p.in.size()));
            p.in.clear();
            return true;
        case 'n': {
            // A number, its whitespace before it skipped (read until something follows it).
            fill(L, p, [](const QByteArray& b) {
                const QByteArray t = b.trimmed();
                return !t.isEmpty() && (b.size() > 200 || std::any_of(b.begin() + b.indexOf(t.at(0)), b.end(), [](char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; }));
            });
            qsizetype i = 0;
            while (i < p.in.size() && std::isspace(static_cast<unsigned char>(p.in[i]))) ++i;
            // As Lua's own reads one: a sign, "0x" for hexadecimal, digits, a point and digits, an exponent ("e", or
            // "p" after "0x") with its sign and digits, at most 200 characters; what follows is left to be read.
            qsizetype j = i;
            auto at = [&](const char* set) {
                if (j < p.in.size() && j - i < 200 && p.in[j] && std::strchr(set, p.in[j])) return ++j, true;
                return false;
            };
            auto digits = [&](bool hex) {
                int n = 0;
                while (j < p.in.size() && j - i < 200 && (hex ? std::isxdigit(static_cast<unsigned char>(p.in[j])) : std::isdigit(static_cast<unsigned char>(p.in[j])))) ++j, ++n;
                return n;
            };
            at("+-");
            bool hex = false;
            int count = 0;
            if (at("0")) {
                if (at("xX")) hex = true;
                else count = 1;
            }
            count += digits(hex);
            if (at(".")) count += digits(hex);
            if (count > 0 && at(hex ? "pP" : "eE")) {
                at("+-");
                digits(false);
            }
            const QByteArray text = p.in.mid(i, j - i);
            p.in.remove(0, j);
            if (text.isEmpty() || lua_stringtonumber(L, text.constData()) == 0) {
                luaL_pushfail(L);
                return false;
            }
            return true;
        }
        default: return luaL_argerror(L, arg, "invalid format"), false;
    }
}

// read(...) from position `first` of the stack (a file's method, or lines' iterator with its formats).
int readFormats(lua_State* L, Pipe& p, int first, int last) {
    if (p.writing) {
        luaL_pushfail(L);
        lua_pushstring(L, "the file was opened to write");
        return 2;
    }
    if (first > last) return readOne(L, p, (lua_pushstring(L, "l"), lua_gettop(L))), 1;
    int n = 0;
    luaL_checkstack(L, last - first + 1, "too many arguments");
    for (int i = first; i <= last; ++i) {
        ++n;
        if (!readOne(L, p, i)) break;
    }
    return n;
}

int pipeRead(lua_State* L) { return readFormats(L, *pipeOf(L), 2, lua_gettop(L)); }

int pipeLinesNext(lua_State* L) {
    auto* p = static_cast<Pipe*>(lua_touserdata(L, lua_upvalueindex(1)));
    if (!p->proc) return luaL_error(L, "file is already closed");
    const int formats = int(lua_tointeger(L, lua_upvalueindex(2)));
    const int base = lua_gettop(L);
    luaL_checkstack(L, formats, "too many arguments");
    for (int i = 0; i < formats; ++i) lua_pushvalue(L, lua_upvalueindex(3 + i));
    return readFormats(L, *p, base + 1, base + formats);
}

int pipeLines(lua_State* L) {
    pipeOf(L);
    const int formats = lua_gettop(L) - 1;
    luaL_argcheck(L, formats <= 250, 252, "too many arguments");
    luaL_checkstack(L, formats + 2, "too many arguments");
    lua_pushvalue(L, 1);
    lua_pushinteger(L, formats);
    for (int i = 2; i <= formats + 1; ++i) lua_pushvalue(L, i);
    lua_pushcclosure(L, pipeLinesNext, 2 + formats);
    return 1;
}

int pipeWrite(lua_State* L) {
    Pipe* p = pipeOf(L);
    if (!p->writing) {
        luaL_pushfail(L);
        lua_pushstring(L, "the file was opened to read");
        return 2;
    }
    for (int i = 2; i <= lua_gettop(L); ++i) {
        size_t n = 0;
        const char* s = luaL_checklstring(L, i, &n);
        p->proc->write(s, qint64(n));
    }
    // (what it has taken so far, so that a program reading as it goes is not kept waiting)
    while (p->proc->bytesToWrite() > 0 && p->proc->state() != QProcess::NotRunning) {
        pump(L, *p->proc);
        p->proc->waitForBytesWritten(1);
        showOther(L, *p, false);
    }
    lua_settop(L, 1);
    return 1;
}

int pipeClose(lua_State* L) {
    Pipe* p = pipeOf(L);
    if (p->writing) p->proc->closeWriteChannel();
    // A pipe being read is closed as Lua's own pclose closes it: what the program wrote before is let go, and a program
    // that writes to it after is ended as a closed pipe ends it (SIGPIPE: "yes", "tail -f"), never waited for forever.
    bool ended = false;
    if (!p->writing) {
#ifndef Q_OS_WIN
        // (its own pipe closed: a program that writes to it after has SIGPIPE, or, ignoring that as Python and Node
        // do, its write fails and it ends as it chooses)
        if (p->fd >= 0) ::close(std::exchange(p->fd, -1));
#endif
        for (int i = 0; i < 16 && p->proc->waitForReadyRead(0); ++i) p->proc->readAllStandardOutput();  // (in the pipe now)
        p->proc->readAllStandardOutput();
        p->in.clear();
    }
    while (p->proc->state() != QProcess::NotRunning) {
        pump(L, *p->proc);
        showOther(L, *p, false);
        if (!p->writing && !p->proc->readAllStandardOutput().isEmpty() && !ended) {
            ended = true;
#ifdef Q_OS_WIN
            endStarted(*p->proc);
            p->proc->kill();
#else
            if (const qint64 pid = p->proc->processId(); pid > 0) ::kill(::getpgid(pid_t(pid)) == pid_t(pid) ? -pid_t(pid) : pid_t(pid), SIGPIPE);
#endif
        }
    }
    showOther(L, *p, true);
    const int n = processResult(L, *p->proc);
    delete p->proc;
    p->proc = nullptr;
    return n;
}

int pipeGc(lua_State* L) {
    auto* p = static_cast<Pipe*>(luaL_checkudata(L, 1, kPipeMeta));
#ifndef Q_OS_WIN
    if (p->fd >= 0) ::close(std::exchange(p->fd, -1));
#endif
    if (p->proc) {
        if (p->proc->state() != QProcess::NotRunning) endProgram(*p->proc);
        // (what it wrote that the script did not read is shown all the same, as when the pipe is closed: a pipe the
        // script let go is collected whenever Lua gets to it, after its program wrote its errors or before)
        showOther(L, *p, true);
        delete p->proc;
        p->proc = nullptr;
    }
    p->~Pipe();
    return 0;
}

// A to-be-closed pipe going out of scope is closed as close() closes it (its program waited for); the object itself
// goes with __gc.
int pipeCloseVariable(lua_State* L) {
    auto* p = static_cast<Pipe*>(luaL_checkudata(L, 1, kPipeMeta));
    if (p->proc) {
        lua_settop(L, 1);
        pipeClose(L);
    }
    return 0;
}

int pipeToString(lua_State* L) {
    auto* p = static_cast<Pipe*>(luaL_checkudata(L, 1, kPipeMeta));
    if (p->proc) lua_pushfstring(L, "file (%p)", static_cast<void*>(p));
    else lua_pushliteral(L, "file (closed)");
    return 1;
}

int pipeSelf(lua_State* L) {
    pipeOf(L);
    lua_settop(L, 1);
    return 1;
}

int pipeSetvbuf(lua_State* L) {
    pipeOf(L);
    lua_pushboolean(L, 1);
    return 1;
}

int pipeSeek(lua_State* L) {
    pipeOf(L);
    luaL_pushfail(L);
    lua_pushstring(L, "a program's pipe cannot seek");
    lua_pushinteger(L, 29);  // (ESPIPE)
    return 3;
}

int ioPopen(lua_State* L) {
    const char* cmd = luaL_checkstring(L, 1);
    const char* mode = luaL_optstring(L, 2, "r");
    luaL_argcheck(L, (mode[0] == 'r' || mode[0] == 'w') && mode[1] == '\0', 2, "invalid mode");
    const ScriptOptions& o = host(L);
    auto* p = new (lua_newuserdatauv(L, sizeof(Pipe), 0)) Pipe;
    luaL_setmetatable(L, kPipeMeta);
    p->writing = mode[0] == 'w';
    p->proc = new QProcess;
    shellCommand(*p->proc, QString::fromUtf8(cmd), o.noStdin);
    if (!o.noStdin) {
        // (montage-cli: what the script does not take goes to the terminal, as Lua's own popen leaves it: a program
        // written to has both its outputs there, one read has its errors there)
        p->proc->setProcessChannelMode(p->writing ? QProcess::ForwardedChannels : QProcess::ForwardedErrorChannel);
        if (!p->writing) p->proc->setInputChannelMode(QProcess::ForwardedInputChannel);
    } else if (p->writing) {
        p->proc->setProcessChannelMode(QProcess::MergedChannels);  // (both shown as they come: neither kept unread)
    }
#ifndef Q_OS_WIN
    int fds[2] = {-1, -1};
#ifdef __linux__
    const bool own = !p->writing && ::pipe2(fds, O_CLOEXEC) == 0;
#else
    const bool own = !p->writing && ::pipe(fds) == 0 && ::fcntl(fds[0], F_SETFD, FD_CLOEXEC) == 0 && ::fcntl(fds[1], F_SETFD, FD_CLOEXEC) == 0;
#endif
    if (own) {
        ::fcntl(fds[0], F_SETFL, ::fcntl(fds[0], F_GETFL) | O_NONBLOCK);
        p->proc->setStandardOutputFile(QProcess::nullDevice());
        const int w = fds[1];
        const bool group = o.noStdin;
        p->proc->setChildProcessModifier([w, group] {
            if (group) ::setpgid(0, 0);
            ::dup2(w, STDOUT_FILENO);  // (open across exec, as fd 1)
        });
        p->fd = fds[0];
    } else {
        for (int& f : fds)
            if (f >= 0) ::close(std::exchange(f, -1));
    }
#endif
    p->proc->start(pipeMode());
#ifndef Q_OS_WIN
    if (fds[1] >= 0) ::close(fds[1]);  // (the program's end: the program has it now)
#endif
    if (!p->proc->waitForStarted(10000)) {
        const QString why = p->proc->errorString();
#ifndef Q_OS_WIN
        if (p->fd >= 0) ::close(std::exchange(p->fd, -1));
#endif
        delete p->proc;
        p->proc = nullptr;
        luaL_pushfail(L);
        lua_pushfstring(L, "%s: %s", cmd, why.toUtf8().constData());
        lua_pushinteger(L, 0);
        return 3;
    }
    if (!p->writing && o.noStdin) p->proc->closeWriteChannel();
    return 1;
}

// io.type, knowing the pipes too.
int ioType(lua_State* L) {
    luaL_checkany(L, 1);
    if (auto* p = static_cast<Pipe*>(luaL_testudata(L, 1, kPipeMeta))) {
        lua_pushstring(L, p->proc ? "file" : "closed file");
        return 1;
    }
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_pushvalue(L, 1);
    lua_call(L, 1, 1);
    return 1;
}

void installShellCalls(lua_State* L) {
    if (luaL_newmetatable(L, kPipeMeta)) {
        static const luaL_Reg methods[] = {{"read", pipeRead},     {"lines", pipeLines}, {"write", pipeWrite},     {"close", pipeClose},
                                           {"flush", pipeSelf},    {"seek", pipeSeek},   {"setvbuf", pipeSetvbuf}, {nullptr, nullptr}};
        luaL_newlib(L, methods);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, pipeGc);
        lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, pipeCloseVariable);
        lua_setfield(L, -2, "__close");
        lua_pushcfunction(L, pipeToString);
        lua_setfield(L, -2, "__tostring");
    }
    lua_pop(L, 1);
    lua_getglobal(L, "os");
    lua_pushcfunction(L, osExecute);
    lua_setfield(L, -2, "execute");
    lua_pop(L, 1);
    lua_getglobal(L, "io");
    lua_pushcfunction(L, ioPopen);
    lua_setfield(L, -2, "popen");
    lua_getfield(L, -1, "type");
    lua_pushcclosure(L, ioType, 1);
    lua_setfield(L, -2, "type");
    lua_pop(L, 1);
}

void hook(lua_State* L, lua_Debug*) {
    lua_getfield(L, LUA_REGISTRYINDEX, kEndingKey);
    if (!lua_isnil(L, -1)) lua_error(L);  // (ending: caught somewhere, raised again)
    lua_pop(L, 1);
    const ScriptOptions& o = host(L);
    if (o.tick) o.tick();
    if (o.stopped && o.stopped()) stopScript(L);
}

// Run before a script, with the stop value as its argument: the catching functions pass it on, so Stop (and Ctrl+C)
// end a script that catches errors too.
const char* kPrelude = R"lua(
local STOP, DONE = ...
local pcall0, xpcall0, error0 = pcall, xpcall, error
local function pass(ok, ...)
  if not ok and ((...) == STOP or (...) == DONE) then error0((...), 0) end
  return ok, ...
end
pcall = function(f, ...) return pass(pcall0(f, ...)) end
xpcall = function(f, handler, ...)
  return pass(xpcall0(f, function(e) if e == STOP or e == DONE then return e end return handler(e) end, ...))
end
local resume0, close0 = coroutine.resume, coroutine.close
coroutine.resume = function(co, ...) return pass(resume0(co, ...)) end
coroutine.close = function(co) return pass(close0(co)) end
local load0 = load
load = function(...)
  local f, e = load0(...)
  if f == nil and (e == STOP or e == DONE) then error0(e, 0) end
  return f, e
end
)lua";

// Background calls, on top of montage.call and montage_job (given the montage table); returns what ends them with the
// script: waited for (their callbacks run) when it succeeded, else cancelled.
const char* kJobs = R"lua(
local montage = ...
local unfinished = {}
local Job = {}
Job.__index = Job
local function settle(j, r)
  j.state = r.status or j.state
  j.fraction = r.progress or j.fraction
  j.step = r.step or j.step
  if (j.state == "done" or j.state == "failed" or j.state == "cancelled") and not j.finished then
    j.finished = true
    j.result = r.result
    if j.state ~= "done" then j.err = r.error or j.state end
    for i = #unfinished, 1, -1 do if unfinished[i] == j then table.remove(unfinished, i) end end
    if j.callback then j.callback(j.result, j.err, j) end
  end
  return j
end
function Job:poll()
  if not self.finished then settle(self, montage.call("montage_job", {job = self.id})) end
  return self
end
function Job:status() return self:poll().state end
function Job:progress() self:poll() return self.fraction or 0, self.step or "" end
function Job:done() return self:poll().finished end
function Job:cancel()
  if not self.finished then settle(self, montage.call("montage_job", {job = self.id, action = "cancel"})) end
  return self
end
function Job:wait(timeout)
  local deadline = timeout and montage.now() + timeout
  while not self:poll().finished do
    if deadline and montage.now() >= deadline then return nil end
    montage.sleep(0.02)
  end
  if self.state ~= "done" then error(self.tool .. ": " .. tostring(self.err), 2) end
  return self.result
end
Job.__tostring = function(j) return "job " .. tostring(j.id) .. " (" .. j.tool .. ", " .. tostring(j.state) .. ")" end
montage.call_async = function(tool, args, callback)
  if type(args) == "function" then args, callback = nil, args end
  local name = tostring(tool)
  if name:sub(1, 8) ~= "montage_" then name = "montage_" .. name end
  local a = {}
  if args ~= nil then
    if type(args) ~= "table" then error("montage.call_async: a tool's arguments are a table", 2) end
    for k, v in pairs(args) do a[k] = v end
  end
  a.async = true
  local r = montage.call(name, a)
  local j = setmetatable({id = r.job, tool = name, state = r.status or "queued", fraction = 0, step = "", callback = callback}, Job)
  unfinished[#unfinished + 1] = j
  return j
end
montage.jobs = function() return table.move(unfinished, 1, #unfinished, 1, {}) end
montage.poll = function()
  for _, j in ipairs(montage.jobs()) do j:poll() end
  return #unfinished
end
montage.wait_all = function()
  while montage.poll() > 0 do montage.sleep(0.02) end
end
return function(ok)
  local err
  if ok then
    local waited, e = pcall(montage.wait_all)
    if waited then return end
    err = e
  end
  for _, j in ipairs(montage.jobs()) do pcall(j.cancel, j) end
  if err ~= nil then error(err, 0) end
end
)lua";
const char* kJobsEnd = "montage.jobs_end";

}  // namespace

static bool runLuaScript(const QString& code, const QString& name, const ScriptOptions& options, QString* error) {
    lua_State* L = luaL_newstate();
    if (!L) {
        if (error) *error = QStringLiteral("Lua could not start");
        return false;
    }
    luaL_openlibs(L);
    lua_pushlightuserdata(L, const_cast<ScriptOptions*>(&options));
    lua_setfield(L, LUA_REGISTRYINDEX, kHostKey);
    lua_newtable(L);  // the stop value: a table only the host and the prelude hold
    lua_setfield(L, LUA_REGISTRYINDEX, kStopKey);
    lua_newtable(L);  // the panel described: another
    lua_setfield(L, LUA_REGISTRYINDEX, kDoneKey);
    // Nothing that takes the stop hook away, and no C modules (Lua is built into Montage, not a library to load).
    lua_getglobal(L, "debug");
    lua_pushnil(L);
    lua_setfield(L, -2, "sethook");
    lua_pop(L, 1);
    lua_getglobal(L, "package");
    lua_pushstring(L, "");
    lua_setfield(L, -2, "cpath");
    lua_pushnil(L);
    lua_setfield(L, -2, "loadlib");
    lua_getfield(L, -1, "searchers");
    for (int i = 4; i >= 3; --i) lua_pushnil(L), lua_rawseti(L, -2, i);  // (the C and all-in-one searchers)
    lua_pop(L, 2);
    // Programs run without holding up the host, and ended by Stop.
    installShellCalls(L);
    // A panel opening again at start-up runs with nothing that changes files or runs programs (the user did not ask).
    if (options.quiet) {
        luaL_dostring(L, "local function no(name) return function() error(name .. ' is not available while a panel opens', 2) end end\n"
                         "for _, n in ipairs{'execute', 'remove', 'rename', 'tmpname'} do os[n] = no('os.' .. n) end\n"
                         "io.popen = no('io.popen'); io.output = no('io.output'); io.write = no('io.write'); io.tmpfile = no('io.tmpfile')\n"
                         "local open0 = io.open\n"
                         "io.open = function(f, mode) if mode ~= nil and not tostring(mode):match('^rb?$') then error('io.open: only reading while a panel opens', 2) end return open0(f, mode) end\n"
                         // (debug reaches the functions replaced here, through their upvalues and the registry)
                         "debug = nil; package.loaded.debug = nil");
    }
    // Without a terminal (the app), reading standard input would wait for ever.
    if (options.noStdin) {
        luaL_dostring(L, "local lines0 = io.lines\n"
                         "io.read = function() error('io.read: scripts in the app have no input to read', 2) end\n"
                         "io.lines = function(f, ...) if f == nil then error('io.lines needs a file here', 2) end return lines0(f, ...) end\n"
                         "io.stdin = nil\n"
                         // (io.input() with nothing named is standard input, until a file is named)
                         "local input0, named = io.input, false\n"
                         "io.input = function(f) if f == nil and not named then error('io.input: scripts in the app have no input to read', 2) end if f ~= nil then named = true end return input0(f) end");
    }
    lua_pushcfunction(L, montagePrint);
    lua_setglobal(L, "print");
    // os.exit would end Montage itself (unsaved, in the app): a script ends with error() or by returning.
    lua_getglobal(L, "os");
    lua_pushcfunction(L, [](lua_State* L) -> int { return luaL_error(L, "os.exit is not available: end a script with error() or return"); });
    lua_setfield(L, -2, "exit");
    lua_pop(L, 1);
    // The montage table, its tools found by name.
    lua_newtable(L);
    lua_pushcfunction(L, montageCall);
    lua_setfield(L, -2, "call");
    lua_pushcfunction(L, montageTools);
    lua_setfield(L, -2, "tools");
    lua_pushcfunction(L, montageJson);
    lua_setfield(L, -2, "json");
    lua_pushcfunction(L, montagePanel);
    lua_setfield(L, -2, "panel");
    lua_pushcfunction(L, montageSetPanel);
    lua_setfield(L, -2, "set_panel");
    lua_pushcfunction(L, montageSleep);
    lua_setfield(L, -2, "sleep");
    lua_pushcfunction(L, montageNow);
    lua_setfield(L, -2, "now");
    lua_createtable(L, int(options.args.size()), 0);
    for (qsizetype i = 0; i < options.args.size(); ++i) {
        lua_pushstring(L, options.args[i].toUtf8().constData());
        lua_rawseti(L, -2, lua_Integer(i + 1));
    }
    lua_setfield(L, -2, "args");
    lua_pushstring(L, options.project.toUtf8().constData());
    lua_setfield(L, -2, "project");
    lua_pushlightuserdata(L, nullptr);
    lua_setfield(L, -2, "null");
    lua_newtable(L);  // its metatable
    lua_pushcfunction(L, montageIndex);
    lua_setfield(L, -2, "__index");
    lua_setmetatable(L, -2);
    lua_setglobal(L, "montage");
    // The prelude, given the stop value.
    if (luaL_loadstring(L, kPrelude) != LUA_OK) {
        if (error) *error = QString::fromUtf8(lua_tostring(L, -1));
        lua_close(L);
        return false;
    }
    lua_getfield(L, LUA_REGISTRYINDEX, kStopKey);
    lua_getfield(L, LUA_REGISTRYINDEX, kDoneKey);
    lua_call(L, 2, 0);
    // Background calls (montage.call_async), and what ends them with the script.
    if (luaL_loadstring(L, kJobs) != LUA_OK) {
        if (error) *error = QString::fromUtf8(lua_tostring(L, -1));
        lua_close(L);
        return false;
    }
    lua_getglobal(L, "montage");
    lua_call(L, 1, 1);
    lua_setfield(L, LUA_REGISTRYINDEX, kJobsEnd);
    lua_sethook(L, hook, LUA_MASKCOUNT, 20000);
    // As lua.c reads a file: a UTF-8 byte order mark and a first "#!" line skipped (the line kept, for line numbers).
    QByteArray src = code.toUtf8();
    if (src.startsWith("\xEF\xBB\xBF")) src.remove(0, 3);
    if (src.startsWith('#')) src.remove(0, src.indexOf('\n') < 0 ? src.size() : src.indexOf('\n'));
    const QByteArray chunk = ("=" + name).toUtf8();
    bool ok = luaL_loadbuffer(L, src.constData(), size_t(src.size()), chunk.constData()) == LUA_OK && lua_pcall(L, 0, 0, 0) == LUA_OK;
    {
        // Its background calls: waited for, their callbacks run (an error there is the script's), when it succeeded;
        // else cancelled (not when it is ending: stopped, or its panel described, which take no more calls).
        lua_getfield(L, LUA_REGISTRYINDEX, kEndingKey);
        const bool ending = !lua_isnil(L, -1);
        lua_pop(L, 1);
        if (!ending) {
            const int top = lua_gettop(L);  // (the script's error, when it failed, stays on top)
            lua_getfield(L, LUA_REGISTRYINDEX, kJobsEnd);
            lua_pushboolean(L, ok);
            if (ok) {
                ok = lua_pcall(L, 1, 0, 0) == LUA_OK;  // (its error left on top)
            } else {
                lua_pcall(L, 1, 0, 0);
                lua_settop(L, top);
            }
        }
    }
    if (!ok) {
        // Ended at montage.panel, its panel described: a success.
        lua_getfield(L, LUA_REGISTRYINDEX, kDoneKey);
        ok = lua_rawequal(L, -1, -2);
        lua_pop(L, 1);
    }
    if (!ok && error) {
        lua_getfield(L, LUA_REGISTRYINDEX, kStopKey);
        const bool stopped = lua_rawequal(L, -1, -2);
        lua_pop(L, 1);
        *error = stopped ? QString::fromLatin1(kStopped)
                 : lua_isstring(L, -1) ? QString::fromUtf8(lua_tostring(L, -1))
                                       : QStringLiteral("%1: the script raised a %2").arg(name, QString::fromUtf8(luaL_typename(L, -1)));
    }
    lua_close(L);
    return ok;
}

#endif

bool scriptAvailable(const QString& name) { return isPythonScript(name) ? pythonAvailable() : scriptingAvailable(); }

bool runScript(const QString& code, const QString& name, const ScriptOptions& options, QString* error) {
    if (isPythonScript(name)) return runPythonScript(code, name, options, error);
    return runLuaScript(code, name, options, error);
}

}  // namespace montage
