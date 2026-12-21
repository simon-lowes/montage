#include "render/FarmService.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QUrl>
#include <atomic>

#include "render/RenderFarm.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#ifdef _MSC_VER
#pragma comment(lib, "advapi32.lib")
#endif
#elif defined(__APPLE__)
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace montage {

double farmMemoryGb() {
#if defined(__APPLE__)
    uint64_t bytes = 0;
    size_t n = sizeof bytes;
    if (sysctlbyname("hw.memsize", &bytes, &n, nullptr, 0) == 0) return double(bytes) / (1024.0 * 1024 * 1024);
    return 0;
#elif defined(_WIN32)
    MEMORYSTATUSEX m{};
    m.dwLength = sizeof m;
    if (GlobalMemoryStatusEx(&m)) return double(m.ullTotalPhys) / (1024.0 * 1024 * 1024);
    return 0;
#else
    const long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGE_SIZE);
    return pages > 0 && size > 0 ? double(pages) * double(size) / (1024.0 * 1024 * 1024) : 0;
#endif
}

namespace {

QString qs(const std::string& s) { return QString::fromStdString(s); }

bool hasLineBreakOrNul(const std::string& s) {
    for (char c : s)
        if (c == '\r' || c == '\n' || c == '\0') return true;
    return false;
}

bool validServiceName(const std::string& name) {
    if (name.empty() || name.size() > 128) return false;
    if (name.front() == '.' || name.front() == '-') return false;
    if (name.find("..") != std::string::npos) return false;
    for (unsigned char c : name) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

// The arguments with a farm server's key taken out of its address (kept for the environment instead).
[[maybe_unused]] std::vector<std::string> withoutKey(const std::vector<std::string>& args, std::string* key) {
    std::vector<std::string> out;
    for (const std::string& a : args) {
        if (a.rfind("montage-farm://", 0) == 0) {
            QUrl url(qs(a));
            if (!url.userName().isEmpty()) *key = url.userName(QUrl::FullyDecoded).toStdString();
            url.setUserInfo({});
            out.push_back(url.toString().toStdString());
        } else {
            out.push_back(a);
        }
    }
    return out;
}

bool validServiceConfig(const FarmService& s, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    if (!validServiceName(s.name))
        return fail("Invalid service name \"" + s.name + "\": use letters, digits, '.', '_' or '-' (no paths or '..')");
    if (hasLineBreakOrNul(s.description)) return fail("Service description cannot contain line breaks or NUL");
    if (hasLineBreakOrNul(s.program)) return fail("Service program path cannot contain line breaks or NUL");
    for (const std::string& a : s.arguments)
        if (hasLineBreakOrNul(a)) return fail("Service arguments cannot contain line breaks or NUL");
    std::string key;
    withoutKey(s.arguments, &key);
    if (hasLineBreakOrNul(key)) return fail("Farm key cannot contain line breaks or NUL");
    return true;
}

// systemd's quoting of one word of ExecStart: in double quotes, with \, " escaped, and its specifiers (%) and
// variables ($) doubled. Rejects CR, LF, and NUL to prevent systemd unit directive injection.
[[maybe_unused]] bool systemdWord(const std::string& w, std::string* out) {
    if (hasLineBreakOrNul(w)) return false;
    std::string quoted = "\"";
    for (char c : w) {
        if (c == '\\' || c == '"') quoted += '\\';
        if (c == '%') quoted += '%';
        if (c == '$') quoted += '$';
        quoted += c;
    }
    *out = quoted + "\"";
    return true;
}
[[maybe_unused]] std::string xml(const std::string& t) {
    return QString(qs(t)).toHtmlEscaped().toStdString();
}

[[maybe_unused]] bool writeFile(const std::string& path, const std::string& text, bool ownerOnly, std::string* error) {
    QDir().mkpath(QFileInfo(qs(path)).absolutePath());
#ifndef _WIN32
    // Created with final permissions on open (0600 for secret/owner-only files), written in full, then atomically renamed.
    const mode_t mode = ownerOnly ? 0600 : 0644;
    const QByteArray target = QFile::encodeName(qs(path));
    QByteArray tmp;
    int fd = -1;
    for (int attempt = 0; attempt < 16 && fd < 0; ++attempt) {
        const quint64 rnd = QRandomGenerator::system()->generate64();
        tmp = QFile::encodeName(qs(path) + QStringLiteral(".partial.%1.%2").arg(qint64(::getpid())).arg(rnd, 0, 16));
        fd = ::open(tmp.constData(), O_WRONLY | O_CREAT | O_EXCL, mode);
        if (fd < 0 && errno != EEXIST) break;
    }
    if (fd < 0) {
        if (error) *error = "Cannot write " + path + ": " + std::strerror(errno);
        return false;
    }
    (void)::fchmod(fd, mode);
    size_t done = 0;
    while (done < text.size()) {
        const ssize_t n = ::write(fd, text.data() + done, text.size() - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        done += size_t(n);
    }
    const bool whole = done == text.size() && ::fsync(fd) == 0;
    const int saved = errno;
    if (::close(fd) != 0 || !whole || ::rename(tmp.constData(), target.constData()) != 0) {
        const int err = whole ? errno : saved;
        ::unlink(tmp.constData());
        if (error) *error = "Cannot write " + path + ": " + std::strerror(err);
        return false;
    }
    return true;
#else
    QFile f(qs(path));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) *error = "Cannot write " + path + (f.errorString().isEmpty() ? std::string() : ": " + f.errorString().toStdString());
        return false;
    }
    const QByteArray bytes = QByteArray::fromStdString(text);
    const bool ok = f.write(bytes) == bytes.size();
    f.close();
    if (!ok) {
        if (error) *error = "Cannot write " + path;
        return false;
    }
    f.setPermissions(ownerOnly ? QFileDevice::ReadOwner | QFileDevice::WriteOwner
                               : QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadGroup | QFileDevice::ReadOther);
    return true;
#endif
}

// Runs the system's tool; false with what it said.
[[maybe_unused]] bool run(const QString& program, const QStringList& args, std::string* said) {
    QProcess p;
    p.start(program, args);
    if (!p.waitForFinished(30000) || p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        if (said)
            *said = (program + ' ' + args.join(' ')).toStdString() + ": " +
                    QString::fromLocal8Bit(p.readAllStandardError() + p.readAllStandardOutput()).trimmed().toStdString();
        return false;
    }
    return true;
}

#if defined(_WIN32)
std::wstring wide(const std::string& s) { return qs(s).toStdWString(); }
std::wstring windowsWord(const std::string& w) {
    // (CommandLineToArgvW's rules: quoted, a run of backslashes before a quote doubled)
    std::wstring in = wide(w), out = L"\"";
    size_t slashes = 0;
    for (wchar_t c : in) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        if (c == L'"') out.append(slashes * 2 + 1, L'\\');
        else out.append(slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, L'\\');
    return out + L"\"";
}
std::string lastError() {
    wchar_t* text = nullptr;
    const DWORD e = GetLastError();
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0,
                   reinterpret_cast<LPWSTR>(&text), 0, nullptr);
    std::string out = text ? QString::fromWCharArray(text).trimmed().toStdString() : "error " + std::to_string(e);
    if (text) LocalFree(text);
    return out;
}

SERVICE_STATUS_HANDLE gStatusHandle = nullptr;
SERVICE_STATUS gStatus{};
std::atomic<bool> gServiceStop{false};
std::function<int(const std::function<bool()>&)> gBody;
std::wstring gServiceName;
int gExit = 0;

void report(DWORD state, DWORD exitCode = NO_ERROR, DWORD waitMs = 0) {
    gStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    gStatus.dwCurrentState = state;
    gStatus.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
    gStatus.dwWin32ExitCode = exitCode ? ERROR_SERVICE_SPECIFIC_ERROR : NO_ERROR;
    gStatus.dwServiceSpecificExitCode = exitCode;
    gStatus.dwWaitHint = waitMs;
    ++gStatus.dwCheckPoint;
    SetServiceStatus(gStatusHandle, &gStatus);
}
DWORD WINAPI control(DWORD code, DWORD, LPVOID, LPVOID) {
    if (code == SERVICE_CONTROL_STOP || code == SERVICE_CONTROL_SHUTDOWN) {
        gServiceStop = true;
        report(SERVICE_STOP_PENDING, NO_ERROR, 120000);
        return NO_ERROR;
    }
    return code == SERVICE_CONTROL_INTERROGATE ? NO_ERROR : ERROR_CALL_NOT_IMPLEMENTED;
}
void WINAPI serviceMain(DWORD, LPWSTR*) {
    gStatusHandle = RegisterServiceCtrlHandlerExW(gServiceName.c_str(), control, nullptr);
    if (!gStatusHandle) return;
    report(SERVICE_RUNNING);
    gExit = gBody([] { return gServiceStop.load(); });
    report(SERVICE_STOPPED, DWORD(gExit));
}
#endif

}  // namespace

FarmServiceFiles farmServiceFiles(const FarmService& s) {
    FarmServiceFiles f;
    if (!validServiceConfig(s, nullptr)) return f;
    std::string key;
    const std::vector<std::string> args = withoutKey(s.arguments, &key);
#if defined(__APPLE__)
    const std::string home = QDir::homePath().toStdString();
    f.where = s.system ? "/Library/LaunchDaemons/" + s.name + ".plist" : home + "/Library/LaunchAgents/" + s.name + ".plist";
    const std::string logs = s.system ? "/Library/Logs/Montage/" : home + "/Library/Logs/Montage/";
    std::string d = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                    "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
                    "<plist version=\"1.0\">\n<dict>\n"
                    "  <key>Label</key><string>" + xml(s.name) + "</string>\n"
                    "  <key>ProgramArguments</key>\n  <array>\n"
                    "    <string>" + xml(s.program) + "</string>\n";
    for (const std::string& a : args) d += "    <string>" + xml(a) + "</string>\n";
    d += "  </array>\n"
         "  <key>RunAtLoad</key><true/>\n"
         "  <key>KeepAlive</key><true/>\n"
         "  <key>ThrottleInterval</key><integer>5</integer>\n"
         "  <key>ExitTimeOut</key><integer>120</integer>\n"
         "  <key>ProcessType</key><string>Background</string>\n";
    if (!key.empty()) d += "  <key>EnvironmentVariables</key>\n  <dict><key>MONTAGE_FARM_KEY</key><string>" + xml(key) + "</string></dict>\n";
    d += "  <key>StandardOutPath</key><string>" + xml(logs + s.name + ".log") + "</string>\n"
         "  <key>StandardErrorPath</key><string>" + xml(logs + s.name + ".log") + "</string>\n"
         "</dict>\n</plist>\n";
    f.definition = d;
#elif defined(_WIN32)
    // (The command the service manager runs: the key stays in the address, as Windows keeps a service's command for
    // administrators.)
    std::wstring cmd = windowsWord(s.program);
    for (const std::string& a : s.arguments) cmd += L" " + windowsWord(a);
    cmd += L" --service";
    f.definition = QString::fromStdWString(cmd).toStdString();
    f.where = "the service manager (" + s.name + ")";
    (void)args;
#else
    const QString config = qEnvironmentVariableIsEmpty("XDG_CONFIG_HOME") ? QDir::homePath() + QStringLiteral("/.config") : qEnvironmentVariable("XDG_CONFIG_HOME");
    f.where = s.system ? "/etc/systemd/system/" + s.name + ".service" : (config + QStringLiteral("/systemd/user/")).toStdString() + s.name + ".service";
    if (hasLineBreakOrNul(f.where)) return {};
    std::string exec;
    if (!systemdWord(s.program, &exec)) return {};
    for (const std::string& a : args) {
        std::string quoted;
        if (!systemdWord(a, &quoted)) return {};
        exec += " " + quoted;
    }
    std::string d = "[Unit]\n"
                    "Description=" + s.description + "\n"
                    "After=network-online.target\n"
                    "Wants=network-online.target\n\n"
                    "[Service]\n"
                    "Type=simple\n"
                    "ExecStart=" + exec + "\n"
                    "Restart=always\n"
                    "RestartSec=5\n"
                    // (a node given SIGINT gives its job back before it ends; a farm server closes its database)
                    "KillSignal=SIGINT\n"
                    "TimeoutStopSec=120\n"
                    "Environment=QT_QPA_PLATFORM=offscreen\n";
    if (!key.empty()) {
        f.environmentWhere = s.system ? "/etc/montage/" + s.name + ".env" : (config + QStringLiteral("/montage/")).toStdString() + s.name + ".env";
        std::string envWord;
        if (!systemdWord(f.environmentWhere, &envWord)) return {};
        f.environment = "MONTAGE_FARM_KEY=" + key + "\n";
        d += "EnvironmentFile=" + envWord + "\n";
    }
    d += "\n[Install]\nWantedBy=" + std::string(s.system ? "multi-user.target" : "default.target") + "\n";
    f.definition = d;
#endif
    return f;
}

bool installFarmService(const FarmService& s, std::string* error, std::string* said) {
    if (!validServiceConfig(s, error)) return false;
    const FarmServiceFiles f = farmServiceFiles(s);
    if (f.where.empty() || f.definition.empty()) {
        if (error) *error = "Invalid service configuration";
        return false;
    }
#if defined(_WIN32)
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    if (!scm) {
        if (error) *error = "Cannot reach the service manager (run as an administrator): " + lastError();
        return false;
    }
    const std::wstring name = wide(s.name), display = wide(s.description), command = qs(f.definition).toStdWString();
    SC_HANDLE svc = CreateServiceW(scm, name.c_str(), display.c_str(), SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START,
                                   SERVICE_ERROR_NORMAL, command.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr);
    if (!svc) {
        if (error) *error = "Cannot make the service " + s.name + ": " + lastError();
        CloseServiceHandle(scm);
        return false;
    }
    std::wstring text = display;
    SERVICE_DESCRIPTIONW description{text.data()};
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_DESCRIPTION, &description);
    // Started again five seconds after it stops, however it stops.
    SC_ACTION again[3] = {{SC_ACTION_RESTART, 5000}, {SC_ACTION_RESTART, 5000}, {SC_ACTION_RESTART, 5000}};
    SERVICE_FAILURE_ACTIONSW actions{};
    actions.dwResetPeriod = 86400;
    actions.cActions = 3;
    actions.lpsaActions = again;
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_FAILURE_ACTIONS, &actions);
    SERVICE_FAILURE_ACTIONS_FLAG onErrors{TRUE};
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_FAILURE_ACTIONS_FLAG, &onErrors);
    const bool started = StartServiceW(svc, 0, nullptr) != 0;
    const std::string why = started ? std::string() : lastError();
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    if (said)
        *said = "Installed the service " + s.name + (started ? " and started it" : " (not started: " + why + ")") +
                ". It runs as the local system account: to reach network shares with a user's rights, set its log-on account in Services.";
    return true;
#elif defined(__APPLE__)
    if (!writeFile(f.where, f.definition, true, error)) return false;
    QDir().mkpath(QString::fromStdString(s.system ? "/Library/Logs/Montage" : (QDir::homePath() + "/Library/Logs/Montage").toStdString()));
    const QString domain = s.system ? QStringLiteral("system") : QStringLiteral("gui/%1").arg(getuid());
    std::string why;
    run(QStringLiteral("/bin/launchctl"), {QStringLiteral("bootout"), domain + '/' + qs(s.name)}, nullptr);  // (an older one)
    if (!run(QStringLiteral("/bin/launchctl"), {QStringLiteral("bootstrap"), domain, qs(f.where)}, &why)) {
        if (error) *error = "Wrote " + f.where + " but could not start it: " + why;
        return false;
    }
    if (said) *said = "Installed " + f.where + " and started it; launchd starts it again whenever it stops";
    return true;
#else
    if (!f.environment.empty() && !writeFile(f.environmentWhere, f.environment, true, error)) return false;
    if (!writeFile(f.where, f.definition, !s.system, error)) return false;
    QStringList scope;
    if (!s.system) scope << QStringLiteral("--user");
    std::string why;
    if (!run(QStringLiteral("systemctl"), scope + QStringList{QStringLiteral("daemon-reload")}, &why) ||
        !run(QStringLiteral("systemctl"), scope + QStringList{QStringLiteral("enable"), QStringLiteral("--now"), qs(s.name)}, &why)) {
        if (error) *error = "Wrote " + f.where + " but could not start it (" + why + "): run systemctl " + (s.system ? "" : "--user ") + "enable --now " + s.name;
        return false;
    }
    if (said)
        *said = "Installed " + f.where + " and started it; systemd starts it again whenever it stops" +
                (s.system ? std::string() : ". To start it before anyone logs in: loginctl enable-linger");
    return true;
#endif
}

bool removeFarmService(const std::string& name, bool system, std::string* error) {
    if (!validServiceName(name)) {
        if (error) *error = "Invalid service name \"" + name + "\": use letters, digits, '.', '_' or '-' (no paths or '..')";
        return false;
    }
#if defined(_WIN32)
    (void)system;
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    SC_HANDLE svc = scm ? OpenServiceW(scm, wide(name).c_str(), SERVICE_STOP | DELETE | SERVICE_QUERY_STATUS) : nullptr;
    if (!svc) {
        if (error) *error = "No service " + name + ": " + lastError();
        if (scm) CloseServiceHandle(scm);
        return false;
    }
    SERVICE_STATUS st{};
    ControlService(svc, SERVICE_CONTROL_STOP, &st);
    const bool ok = DeleteService(svc) != 0;
    if (!ok && error) *error = "Cannot remove the service " + name + ": " + lastError();
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return ok;
#else
    FarmService s;
    s.name = name;
    s.system = system;
    s.arguments = {"montage-farm://key@host"};  // (so the environment file's place is worked out too)
    const FarmServiceFiles f = farmServiceFiles(s);
    if (f.where.empty()) {
        if (error) *error = "Invalid service name \"" + name + "\"";
        return false;
    }
#if defined(__APPLE__)
    const QString domain = system ? QStringLiteral("system") : QStringLiteral("gui/%1").arg(getuid());
    run(QStringLiteral("/bin/launchctl"), {QStringLiteral("bootout"), domain + '/' + qs(name)}, nullptr);
#else
    QStringList scope;
    if (!system) scope << QStringLiteral("--user");
    run(QStringLiteral("systemctl"), scope + QStringList{QStringLiteral("disable"), QStringLiteral("--now"), qs(name)}, nullptr);
#endif
    if (!QFileInfo::exists(qs(f.where))) {
        if (error) *error = "No service " + name + " (" + f.where + ")";
        return false;
    }
    QFile::remove(qs(f.where));
    if (!f.environmentWhere.empty()) QFile::remove(qs(f.environmentWhere));
#if !defined(__APPLE__)
    run(QStringLiteral("systemctl"), scope + QStringList{QStringLiteral("daemon-reload")}, nullptr);
#endif
    return true;
#endif
}

bool runAsWindowsService(const std::string& name, const std::function<int(const std::function<bool()>&)>& body, int* exitCode) {
#if defined(_WIN32)
    if (!validServiceName(name)) return false;
    gServiceName = wide(name);
    gBody = body;
    SERVICE_TABLE_ENTRYW table[] = {{gServiceName.data(), serviceMain}, {nullptr, nullptr}};
    if (!StartServiceCtrlDispatcherW(table)) return false;
    if (exitCode) *exitCode = gExit;
    return true;
#else
    (void)name, (void)body, (void)exitCode;
    return false;
#endif
}

}  // namespace montage
