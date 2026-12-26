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
#include <sddl.h>
#ifdef _MSC_VER
#pragma comment(lib, "advapi32.lib")
#endif
#elif defined(__APPLE__)
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <pwd.h>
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

// A value in systemd's EnvironmentFile: in double quotes, with \, ", $ and ` escaped (without them it drops a backslash
// and takes quotes round the value away). Not as in ExecStart: % and $ stand for themselves there.
[[maybe_unused]] std::string systemdEnvironmentValue(const std::string& v) {
    std::string quoted = "\"";
    for (char c : v) {
        if (c == '\\' || c == '"' || c == '$' || c == '`') quoted += '\\';
        quoted += c;
    }
    return quoted + "\"";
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

// (Made with its permissions from the start: writePrivateFile.)
[[maybe_unused]] bool writeFile(const std::string& path, const std::string& text, bool ownerOnly, std::string* error) {
    return writePrivateFile(path, QByteArray::fromStdString(text), ownerOnly, true, error);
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

// An account's SID as text ("S-1-5-80-..."), "" when the account is not known (a service's own account exists once
// its service does).
std::string accountSid(const std::string& account) {
    BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD sidSize = sizeof sid;
    wchar_t domain[256];
    DWORD domainSize = 256;
    SID_NAME_USE use;
    if (!LookupAccountNameW(nullptr, wide(account).c_str(), sid, &sidSize, domain, &domainSize, &use)) return {};
    LPWSTR text = nullptr;
    if (!ConvertSidToStringSidW(sid, &text)) return {};
    const std::string out = QString::fromWCharArray(text).toStdString();
    LocalFree(text);
    return out;
}
// Where a service's key is kept: the computer's program data, never its command line.
std::string serviceKeyFile(const std::string& name) {
    const QString data = qEnvironmentVariable("ProgramData", QStringLiteral("C:\\ProgramData"));
    return QDir::toNativeSeparators(data + QStringLiteral("/Montage/") + qs(name) + QStringLiteral(".key")).toStdString();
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

bool writePrivateFile(const std::string& path, const QByteArray& data, bool ownerOnly, bool replace, std::string* error, const std::string& reader) {
    auto fail = [&](const std::string& e) {
        if (error) *error = e;
        return false;
    };
    const QString file = qs(path);
    if (!QDir().mkpath(QFileInfo(file).absolutePath())) return fail("Cannot make the folder of " + path);
#if defined(_WIN32)
    if (replace && QFileInfo(file).exists() && !QFile::remove(file)) return fail("Cannot replace " + path);
    // (The system, administrators and the file's owner; everyone to read where it is not private; `reader` to read.)
    std::wstring sddl = L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;OW)";
    if (!ownerOnly) sddl += L"(A;;FR;;;WD)";
    if (!reader.empty()) sddl += L"(A;;FR;;;" + wide(reader) + L")";
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr))
        return fail("Cannot make the permissions of " + path + ": " + lastError());
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof sa;
    sa.lpSecurityDescriptor = sd;
    sa.bInheritHandle = FALSE;
    const std::wstring where = QDir::toNativeSeparators(file).toStdWString();
    HANDLE h = CreateFileW(where.c_str(), GENERIC_WRITE, 0, &sa, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    LocalFree(sd);
    if (h == INVALID_HANDLE_VALUE) return fail("Cannot write " + path + ": " + lastError());
    DWORD wrote = 0;
    const bool ok = WriteFile(h, data.constData(), DWORD(data.size()), &wrote, nullptr) && wrote == DWORD(data.size());
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(where.c_str());
        return fail("Cannot write " + path);
    }
    return true;
#else
    // (`reader`, a user's name: the file made theirs, which only an administrator can.)
    const passwd* owner = reader.empty() ? nullptr : getpwnam(reader.c_str());
    if (!reader.empty() && !owner) return fail("There is no user " + reader + " on this computer");
    const mode_t mode = ownerOnly ? 0600 : 0644;
    const QByteArray target = QFile::encodeName(file);
    // One that replaces another is written whole beside it and put in its place in one step, so whoever reads it (or a
    // power cut) finds the old one or the new one, never none or part of one.
    QByteArray made = target;
    int fd = -1;
    if (!replace) {
        fd = ::open(made.constData(), O_WRONLY | O_CREAT | O_EXCL, mode);
    } else {
        for (int attempt = 0; attempt < 16 && fd < 0; ++attempt) {
            made = QFile::encodeName(file + QStringLiteral(".partial.%1.%2").arg(qint64(::getpid())).arg(QRandomGenerator::system()->generate64(), 0, 16));
            fd = ::open(made.constData(), O_WRONLY | O_CREAT | O_EXCL, mode);
            if (fd < 0 && errno != EEXIST) break;
        }
    }
    if (fd < 0) return fail("Cannot write " + path + ": " + std::strerror(errno));
    (void)::fchmod(fd, mode);  // (whatever the umask)
    int err = 0;
    if (owner && owner->pw_uid != ::geteuid() && ::fchown(fd, owner->pw_uid, owner->pw_gid) != 0) err = errno;
    for (qsizetype done = 0; done < data.size() && !err;) {
        const ssize_t n = ::write(fd, data.constData() + done, size_t(data.size() - done));
        if (n > 0) done += qsizetype(n);
        else if (n == 0) err = EIO;
        else if (errno != EINTR) err = errno;
    }
    if (!err && ::fsync(fd) != 0) err = errno;
    if (::close(fd) != 0 && !err) err = errno;
    if (!err && replace && ::rename(made.constData(), target.constData()) != 0) err = errno;
    if (err) {
        ::unlink(made.constData());
        return fail("Cannot write " + path + ": " + std::strerror(err));
    }
    return true;
#endif
}

std::string farmServiceUser(const std::string& name, const std::string& asked, std::string* error) {
    auto fail = [&](const std::string& e) {
        if (error) *error = e;
        return std::string();
    };
#if defined(_WIN32)
    if (!asked.empty())
        return fail("On Windows a node's service runs as its own account, NT SERVICE\\" + name + ": to run it as another, set its log-on account in Services");
    return "NT SERVICE\\" + name;
#else
    std::string who = asked;
    if (who.empty()) {
        const QByteArray sudo = qgetenv("SUDO_USER");
        if (!sudo.isEmpty() && sudo != "root") {
            who = sudo.toStdString();
        } else if (geteuid() != 0) {
            if (const passwd* pw = getpwuid(geteuid())) who = pw->pw_name;
        }
    }
    if (who.empty())
        return fail("A render node for the whole computer never runs as root: name the user it runs as (--service-user NAME), one who may "
                    "read the media and write in its output folders");
    const passwd* pw = getpwnam(who.c_str());
    if (!pw) return fail("There is no user " + who + " on this computer (--service-user)");
    if (pw->pw_uid == 0) return fail("A render node never runs as root (" + who + "): name another user (--service-user NAME)");
    (void)name;
    return who;
#endif
}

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
    // (Its key in a file of its own that only the user it runs as reads: launchctl shows a job's definition, its
    // environment with it, to every user.)
    if (!key.empty()) {
        f.environmentWhere = (s.system ? std::string() : home) + "/Library/Application Support/Montage/Services/" + s.name + ".key";
        f.environment = key + "\n";
        d += "    <string>--key-file</string>\n    <string>" + xml(f.environmentWhere) + "</string>\n";
    }
    d += "  </array>\n"
         "  <key>RunAtLoad</key><true/>\n"
         "  <key>KeepAlive</key><true/>\n"
         "  <key>ThrottleInterval</key><integer>5</integer>\n"
         "  <key>ExitTimeOut</key><integer>120</integer>\n"
         "  <key>ProcessType</key><string>Background</string>\n";
    if (s.system && !s.user.empty()) d += "  <key>UserName</key><string>" + xml(s.user) + "</string>\n";
    d += "  <key>StandardOutPath</key><string>" + xml(logs + s.name + ".log") + "</string>\n"
         "  <key>StandardErrorPath</key><string>" + xml(logs + s.name + ".log") + "</string>\n"
         "</dict>\n</plist>\n";
    f.definition = d;
#elif defined(_WIN32)
    // (The command the service manager runs, which every user may read: a farm server's key is taken out of the
    // address and kept in a file only the system, administrators and the service's account read.)
    std::wstring cmd = windowsWord(s.program);
    for (const std::string& a : args) cmd += L" " + windowsWord(a);
    if (!key.empty()) {
        f.environmentWhere = serviceKeyFile(s.name);
        f.environment = key + "\n";
        cmd += L" --key-file " + windowsWord(f.environmentWhere);
    }
    cmd += L" --service";
    f.definition = QString::fromStdWString(cmd).toStdString();
    f.where = "the service manager (" + s.name + (s.user.empty() ? "" : ", run as " + s.user) + ")";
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
                    "Type=simple\n" +
                    (s.system && !s.user.empty() ? "User=" + s.user + "\n" : std::string()) +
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
        f.environment = "MONTAGE_FARM_KEY=" + systemdEnvironmentValue(key) + "\n";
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
    const std::wstring name = wide(s.name), display = wide(s.description), command = qs(f.definition).toStdWString(), account = wide(s.user);
    SC_HANDLE svc = CreateServiceW(scm, name.c_str(), display.c_str(), SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START,
                                   SERVICE_ERROR_NORMAL, command.c_str(), nullptr, nullptr, nullptr, account.empty() ? nullptr : account.c_str(), nullptr);
    if (!svc) {
        if (error) *error = "Cannot make the service " + s.name + ": " + lastError();
        CloseServiceHandle(scm);
        return false;
    }
    // Its key, for its account (which exists now) to read, and no other user.
    if (!f.environment.empty()) {
        const std::string reader = s.user.empty() ? std::string() : accountSid(s.user);
        std::string why;
        if ((!s.user.empty() && reader.empty()) || !writePrivateFile(f.environmentWhere, QByteArray::fromStdString(f.environment), true, true, &why, reader)) {
            if (error) *error = "Cannot keep the service's key in " + f.environmentWhere + (why.empty() ? std::string() : ": " + why);
            DeleteService(svc);
            CloseServiceHandle(svc);
            CloseServiceHandle(scm);
            return false;
        }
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
                (s.user.empty() ? std::string(". It runs as the local system account")
                                : ". It runs as its own account, " + s.user + ": give it access to its media and output folders, or set another log-on account in Services") +
                ".";
    return true;
#elif defined(__APPLE__)
    if (!f.environment.empty() &&
        !writePrivateFile(f.environmentWhere, QByteArray::fromStdString(f.environment), true, true, error, s.system ? s.user : std::string()))
        return false;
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
                (s.system ? (s.user.empty() ? std::string() : ". It runs as " + s.user) : ". To start it before anyone logs in: loginctl enable-linger");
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
    if (ok) QFile::remove(qs(serviceKeyFile(name)));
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
