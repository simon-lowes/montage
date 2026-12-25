#include "CrashReport.h"

#include "ThreadStacks.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QStandardPaths>
#include <QSysInfo>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <mutex>
#include <set>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <csignal>
#else
#include <csignal>
#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#if __has_include(<execinfo.h>)
#include <dlfcn.h>
#include <execinfo.h>
#define MONTAGE_CRASH_BACKTRACE 1
#endif
#endif

namespace montage::crash {

namespace {

// What a handler reads: made before a crash, as nothing may be allocated or looked up once one has happened.
constexpr int kCommands = 32, kCommandBytes = 96, kLibraries = 64, kLibraryBytes = 128, kKept = 20;
char gHeader[2048];                       // the report's first lines (version, system)
char gFolder[1024];                       // the reports' folder (local 8-bit on Linux and macOS, UTF-8 on Windows)
char gStreakFile[1100];                   // the crashes in a row
char gCommands[kCommands][kCommandBytes];  // a ring: the next written is gCommandNext % kCommands
std::atomic<unsigned> gCommandNext{0};
char gLibraries[kLibraries][kLibraryBytes];
std::atomic<int> gLibraryCount{0};
std::mutex gLibraryMutex;
std::atomic<bool> gInstalled{false}, gWriting{false};
int gStreak = 0;
SafeStart gSafe;
#ifdef _WIN32
wchar_t gFolderW[1024];
wchar_t gStreakFileW[1100];
#endif

// The thread that writes the report: another that crashes meanwhile waits for it, as the first to finish ends Montage.
#ifdef _WIN32
using ThreadId = DWORD;
ThreadId thisThread() { return GetCurrentThreadId(); }
void nap() { Sleep(10); }
#else
using ThreadId = pthread_t;
ThreadId thisThread() { return pthread_self(); }
void nap() {
    timespec t{0, 10000000};
    nanosleep(&t, nullptr);
}
#endif
ThreadId gMainThread{};
std::atomic<ThreadId> gWriter{};

// Whether this thread is to write the report: the first that crashes. Any other waits until the first has ended
// Montage (ten seconds at the most: then it ends it itself); the first again, crashing as it writes, does not.
bool toWrite() {
    if (!gWriting.exchange(true)) {
        gWriter.store(thisThread());
        return true;
    }
    for (int i = 0; i < 1000 && gWriter.load() != thisThread(); ++i) nap();
    return false;
}

void copyInto(char* to, size_t size, const char* from) {
    size_t i = 0;
    for (; from[i] && i + 1 < size; ++i) to[i] = from[i];
    to[i] = 0;
}

// Writing without allocating (in a signal handler): text, and numbers made by hand.
struct Out {
#ifdef _WIN32
    HANDLE h = INVALID_HANDLE_VALUE;
    void raw(const char* s, size_t n) {
        DWORD done = 0;
        if (h != INVALID_HANDLE_VALUE && n) WriteFile(h, s, DWORD(n), &done, nullptr);
    }
#else
    int fd = -1;
    void raw(const char* s, size_t n) {
        while (fd >= 0 && n > 0) {
            const ssize_t w = ::write(fd, s, n);
            if (w <= 0) return;
            s += w, n -= size_t(w);
        }
    }
#endif
    void put(const char* s) { raw(s, std::strlen(s)); }
    void num(unsigned long long v, int width = 0) {
        char b[24];
        int n = 0;
        do {
            b[n++] = char('0' + v % 10);
            v /= 10;
        } while (v && n < 24);
        while (n < width && n < 24) b[n++] = '0';
        char r[24];
        for (int i = 0; i < n; ++i) r[i] = b[n - 1 - i];
        raw(r, size_t(n));
    }
    void hex(uintptr_t v) {
        char b[2 + 2 * sizeof(uintptr_t)];
        b[0] = '0', b[1] = 'x';
        for (size_t i = 0; i < 2 * sizeof(uintptr_t); ++i) b[2 + i] = "0123456789abcdef"[(v >> (4 * (2 * sizeof(uintptr_t) - 1 - i))) & 15];
        raw(b, sizeof b);
    }
};

// The UTC date and time of `t` as YYYYMMDD-HHMMSS (civil from days, by hand: no library call once crashed).
void stamp(int64_t t, char* out) {
    const int64_t days = t >= 0 ? t / 86400 : (t - 86399) / 86400, secs = t - days * 86400;
    const int64_t z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    const int64_t doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    const int64_t d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9, y = yoe + era * 400 + (m <= 2 ? 1 : 0);
    const int64_t v[6] = {y, m, d, secs / 3600, secs / 60 % 60, secs % 60};
    const int widths[6] = {4, 2, 2, 2, 2, 2};
    int at = 0;
    for (int k = 0; k < 6; ++k) {
        if (k == 3) out[at++] = '-';
        for (int i = widths[k] - 1; i >= 0; --i) {
            int64_t x = v[k];
            for (int j = 0; j < i; ++j) x /= 10;
            out[at++] = char('0' + (x % 10 + 10) % 10);
        }
    }
    out[at] = 0;
}

// The report's name: crash-<YYYYMMDD-HHMMSS>-<process>.txt (UTC).
void reportName(char* out, size_t size, unsigned long long pid) {
    char when[20];
    stamp(int64_t(std::time(nullptr)), when);
    char digits[24];
    int n = 0;
    do {
        digits[n++] = char('0' + pid % 10);
        pid /= 10;
    } while (pid && n < 23);
    char id[24];
    for (int i = 0; i < n; ++i) id[i] = digits[n - 1 - i];
    id[n] = 0;
    size_t at = 0;
    for (const char* part : {"crash-", static_cast<const char*>(when), "-", static_cast<const char*>(id), ".txt"})
        for (size_t i = 0; part[i] && at + 1 < size; ++i) out[at++] = part[i];
    out[at] = 0;
}

// The body after the header: how it ended, the commands, the libraries; the stack is the caller's.
void writeBody(Out& o, const char* how, const char* detail, uintptr_t address, bool withAddress) {
    o.put(gHeader);
    o.put("Ended by: ");
    o.put(how);
    if (detail && *detail) {
        o.put(" (");
        o.put(detail);
        o.put(")");
    }
    if (withAddress) {
        o.put(" at address ");
        o.hex(address);
    }
    // Which thread: the window's (the first), or another by the name Montage or the system gave it.
    o.put("\nThread: ");
    if (thisThread() == gMainThread) {
        o.put("the window's");
    } else {
        o.put("another");
#if defined(__linux__)
        char name[17] = {};
        if (prctl(PR_GET_NAME, name) == 0 && name[0]) {
            o.put(" (");
            o.put(name);
            o.put(")");
        }
#elif defined(__APPLE__)
        char name[64] = {};
        if (pthread_getname_np(pthread_self(), name, sizeof name) == 0 && name[0]) {
            o.put(" (");
            o.put(name);
            o.put(")");
        }
#endif
    }
    o.put("\n\nLast commands (oldest first):\n");
    const unsigned next = gCommandNext.load(std::memory_order_acquire);
    const unsigned first = next > unsigned(kCommands) ? next - unsigned(kCommands) : 0;
    if (next == 0) o.put("  (none)\n");
    for (unsigned i = first; i < next; ++i) {
        o.put("  ");
        o.put(gCommands[i % kCommands]);
        o.put("\n");
    }
    o.put("\nPlug-ins and other libraries loaded:\n");
    const int libs = gLibraryCount.load(std::memory_order_acquire);
    if (libs == 0) o.put("  (none)\n");
    for (int i = 0; i < libs; ++i) {
        o.put("  ");
        o.put(gLibraries[i]);
        o.put("\n");
    }
    o.put("\nStack:\n");
}

// The crashes in a row, one more than when this run began (the run crashed). Counted before the stack is walked: after
// a call through a bad pointer, or with the stack written over, the walk itself may fault and end the program there.
void countCrash() {
    char b[24];
    int n = 0;
    unsigned long long v = (unsigned long long)(gStreak + 1);
    do {
        b[n++] = char('0' + v % 10);
        v /= 10;
    } while (v && n < 23);
    char r[24];
    for (int i = 0; i < n; ++i) r[i] = b[n - 1 - i];
#ifdef _WIN32
    HANDLE h = CreateFileW(gStreakFileW, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD done = 0;
    WriteFile(h, r, DWORD(n), &done, nullptr);
    CloseHandle(h);
#else
    const int fd = ::open(gStreakFile, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    Out o;
    o.fd = fd;
    o.raw(r, size_t(n));
    ::close(fd);
#endif
}

#ifdef _WIN32

// "<module file name>+<offset>" for each return address (no symbols: dbghelp is not called once crashed).
void writeStack(Out& o, int skip) {
    void* frames[62];
    const USHORT n = CaptureStackBackTrace(DWORD(skip), 62, frames, nullptr);
    for (USHORT i = 0; i < n; ++i) {
        o.put("  ");
        HMODULE module = nullptr;
        wchar_t path[MAX_PATH];
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<LPCWSTR>(frames[i]), &module) &&
            module && GetModuleFileNameW(module, path, MAX_PATH)) {
            const wchar_t* base = path;
            for (const wchar_t* p = path; *p; ++p)
                if (*p == L'\\' || *p == L'/') base = p + 1;
            char narrow[MAX_PATH];
            const int len = WideCharToMultiByte(CP_UTF8, 0, base, -1, narrow, MAX_PATH, nullptr, nullptr);
            o.put(len > 0 ? narrow : "?");
            o.put("+");
            o.hex(uintptr_t(frames[i]) - uintptr_t(module));
        } else {
            o.hex(uintptr_t(frames[i]));
        }
        o.put("\n");
    }
}

void writeReport(const char* how, const char* detail, uintptr_t address, bool withAddress) {
    if (!toWrite()) return;
    char name[64];
    reportName(name, sizeof name, (unsigned long long)GetCurrentProcessId());
    wchar_t path[1200];
    size_t at = 0;
    for (size_t i = 0; gFolderW[i] && at + 2 < 1100; ++i) path[at++] = gFolderW[i];
    path[at++] = L'\\';
    for (size_t i = 0; name[i] && at + 1 < 1200; ++i) path[at++] = wchar_t(name[i]);
    path[at] = 0;
    Out o;
    o.h = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    writeBody(o, how, detail, address, withAddress);
    countCrash();
    writeStack(o, 2);
    if (o.h != INVALID_HANDLE_VALUE) CloseHandle(o.h);
}

const char* exceptionName(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION: return "EXCEPTION_ACCESS_VIOLATION";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "EXCEPTION_ILLEGAL_INSTRUCTION";
        case EXCEPTION_INT_DIVIDE_BY_ZERO: return "EXCEPTION_INT_DIVIDE_BY_ZERO";
        case EXCEPTION_STACK_OVERFLOW: return "EXCEPTION_STACK_OVERFLOW";
        case EXCEPTION_IN_PAGE_ERROR: return "EXCEPTION_IN_PAGE_ERROR";
        case EXCEPTION_DATATYPE_MISALIGNMENT: return "EXCEPTION_DATATYPE_MISALIGNMENT";
        case EXCEPTION_PRIV_INSTRUCTION: return "EXCEPTION_PRIV_INSTRUCTION";
        default: return "an exception nothing handled";
    }
}

LONG WINAPI onException(EXCEPTION_POINTERS* e) {
    const EXCEPTION_RECORD* r = e ? e->ExceptionRecord : nullptr;
    const bool access = r && (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION || r->ExceptionCode == EXCEPTION_IN_PAGE_ERROR) &&
                        r->NumberParameters >= 2;
    writeReport(r ? exceptionName(r->ExceptionCode) : "an exception nothing handled", access ? "a memory access fault" : "",
                access ? uintptr_t(r->ExceptionInformation[1]) : uintptr_t(r ? r->ExceptionAddress : nullptr), r != nullptr);
    // (the process ends here, its exit code the exception's, without the system's error dialog: the report is written)
    return EXCEPTION_EXECUTE_HANDLER;
}

void onAbort(int) { writeReport("SIGABRT", "Montage stopped itself: abort", 0, false); }

#else

void writeReport(const char* how, const char* detail, uintptr_t address, bool withAddress) {
    if (!toWrite()) return;
    char name[64];
    reportName(name, sizeof name, (unsigned long long)getpid());
    char path[1200];
    size_t at = 0;
    for (size_t i = 0; gFolder[i] && at + 2 < 1100; ++i) path[at++] = gFolder[i];
    path[at++] = '/';
    for (size_t i = 0; name[i] && at + 1 < 1200; ++i) path[at++] = name[i];
    path[at] = 0;
    Out o;
    o.fd = ::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    writeBody(o, how, detail, address, withAddress);
    countCrash();
#ifdef MONTAGE_CRASH_BACKTRACE
    void* frames[64];
    const int n = backtrace(frames, 64);
    // "<library's file name>+<offset> <function>+<offset>": the name alone, as a path may hold a user's or a project's.
    for (int i = 0; i < n; ++i) {
        o.put("  ");
        Dl_info at{};
        if (dladdr(frames[i], &at) && at.dli_fname) {
            const char* base = at.dli_fname;
            for (const char* p = base; *p; ++p)
                if (*p == '/') base = p + 1;
            o.put(base);
            o.put("+");
            o.hex(uintptr_t(frames[i]) - uintptr_t(at.dli_fbase));
            if (at.dli_sname) {
                o.put(" ");
                o.put(at.dli_sname);
                o.put("+");
                o.hex(uintptr_t(frames[i]) - uintptr_t(at.dli_saddr));
            }
        } else {
            o.hex(uintptr_t(frames[i]));
        }
        o.put("\n");
    }
#else
    o.put("  (not available on this system)\n");
#endif
    if (o.fd >= 0) ::close(o.fd);
}

void onSignal(int sig, siginfo_t* info, void*) {
    const char* name = "a signal";
    const char* what = "";
    switch (sig) {
        case SIGSEGV: name = "SIGSEGV", what = "a memory access fault"; break;
        case SIGBUS: name = "SIGBUS", what = "a memory access fault"; break;
        case SIGILL: name = "SIGILL", what = "an illegal instruction"; break;
        case SIGFPE: name = "SIGFPE", what = "an arithmetic fault"; break;
        case SIGABRT: name = "SIGABRT", what = "Montage stopped itself: abort"; break;
        default: break;
    }
    const bool fault = sig == SIGSEGV || sig == SIGBUS || sig == SIGILL || sig == SIGFPE;
    writeReport(name, what, fault && info ? uintptr_t(info->si_addr) : 0, fault && info);
    // (the signal again, with nothing to catch it, ends Montage as it would have, with its core file)
    signal(sig, SIG_DFL);
    raise(sig);
}

#endif

void onTerminate() {
    // (what the exception said is not written: it may name a file or a project)
    writeReport("std::terminate", std::current_exception() ? "an exception nothing caught" : "terminate called", 0, false);
    std::abort();
}

QString recoveryFolder() {
    QString base = qEnvironmentVariable("MONTAGE_RECOVERY_DIR");
    if (base.isEmpty()) base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/recovery";
    return base;
}

QStringList offeredNames() {
    QFile f(reportsFolder() + "/offered");
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts);
}

// The reports, newest first (by name: the time is in it).
QFileInfoList reports() {
    QFileInfoList all = QDir(reportsFolder()).entryInfoList({QStringLiteral("crash-*.txt")}, QDir::Files, QDir::Name | QDir::Reversed);
    return all;
}

}  // namespace

QString reportsFolder() { return recoveryFolder() + "/crashes"; }

bool installed() { return gInstalled.load(); }

void install() {
    if (gInstalled.exchange(true)) return;
    const QString folder = reportsFolder();
    QDir().mkpath(folder);
    // The newest kept, the rest let go (and the list of those offered with them).
    const QFileInfoList all = reports();
    for (int i = kKept; i < all.size(); ++i) QFile::remove(all[i].absoluteFilePath());
    // Crashes in a row before this start.
    {
        QFile f(folder + "/in-a-row");
        gStreak = f.open(QIODevice::ReadOnly) ? std::max(0, QString::fromLatin1(f.readAll()).trimmed().toInt()) : 0;
    }
#ifdef _WIN32
    const std::wstring wf = QDir::toNativeSeparators(folder).toStdWString(), ws = QDir::toNativeSeparators(folder + "/in-a-row").toStdWString();
    for (size_t i = 0; i <= wf.size() && i < 1023; ++i) gFolderW[i] = wf.c_str()[i];
    for (size_t i = 0; i <= ws.size() && i < 1099; ++i) gStreakFileW[i] = ws.c_str()[i];
#endif
    copyInto(gFolder, sizeof gFolder, QFile::encodeName(folder).constData());
    copyInto(gStreakFile, sizeof gStreakFile, QFile::encodeName(folder + "/in-a-row").constData());
    const QString header = QStringLiteral(
                               "Montage crash report\n"
                               "Written on this computer when Montage closed unexpectedly. Nothing was sent anywhere, and it "
                               "holds no project content.\n\n"
                               "Version: %1\nQt: %2\nSystem: %3 (%4 %5, %6; built for %7)\n")
                               .arg(QStringLiteral(MONTAGE_VERSION), QString::fromLatin1(qVersion()), QSysInfo::prettyProductName(),
                                    QSysInfo::kernelType(), QSysInfo::kernelVersion(), QSysInfo::currentCpuArchitecture(),
                                    QSysInfo::buildAbi());
    copyInto(gHeader, sizeof gHeader, header.toUtf8().constData());
    gMainThread = thisThread();
    threadstacks::install();  // (the handler's own stack, on this thread and every other)
    std::set_terminate(onTerminate);
#ifdef _WIN32
    SetUnhandledExceptionFilter(onException);
    signal(SIGABRT, onAbort);
#else
#ifdef MONTAGE_CRASH_BACKTRACE
    // (the unwinder loaded now: loading it inside a handler is not safe)
    void* warm[4];
    backtrace(warm, 4);
#endif
    struct sigaction sa {};
    sa.sa_sigaction = onSignal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;  // (not reset as it runs: a second thread's crash would end the first's report)
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) sigaction(sig, &sa, nullptr);
#endif
}

void noteCommand(const QString& id) {
    if (id.isEmpty()) return;
    const unsigned at = gCommandNext.load(std::memory_order_relaxed);
    copyInto(gCommands[at % kCommands], kCommandBytes, id.toUtf8().constData());
    gCommandNext.store(at + 1, std::memory_order_release);
}

void noteLibrary(const std::string& path) {
    const QString name = QFileInfo(QString::fromStdString(path)).fileName();
    if (name.isEmpty()) return;
    const QByteArray utf8 = name.toUtf8();
    std::lock_guard lock(gLibraryMutex);
    const int n = gLibraryCount.load(std::memory_order_relaxed);
    for (int i = 0; i < n; ++i)
        if (std::strncmp(gLibraries[i], utf8.constData(), kLibraryBytes - 1) == 0) return;
    if (n >= kLibraries) return;
    copyInto(gLibraries[n], kLibraryBytes, utf8.constData());
    gLibraryCount.store(n + 1, std::memory_order_release);
}

int crashesInARow() { return gStreak; }

void endedCleanly() {
    if (!gInstalled.load()) return;
    QFile::remove(reportsFolder() + "/in-a-row");
}

QStringList unofferedReports() {
    const QStringList offered = offeredNames();
    QStringList out;
    for (const QFileInfo& fi : reports())
        if (!offered.contains(fi.fileName())) out << fi.absoluteFilePath();
    return out;
}

void markOffered(const QStringList& paths) {
    if (paths.isEmpty()) return;
    // (the names of reports still kept: those let go are not listed any more)
    QStringList names;
    const QFileInfoList kept = reports();
    for (const QString& n : offeredNames())
        if (std::any_of(kept.begin(), kept.end(), [&](const QFileInfo& fi) { return fi.fileName() == n; })) names << n;
    for (const QString& p : paths)
        if (const QString n = QFileInfo(p).fileName(); !names.contains(n)) names << n;
    QDir().mkpath(reportsFolder());
    QFile f(reportsFolder() + "/offered");
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(names.join('\n').toUtf8() + '\n');
}

SafeStart decideSafeStart(bool asked, Qt::KeyboardModifiers held, int crashes) {
    if (asked) return {true, SafeReason::Asked};
    if (held & Qt::ShiftModifier) return {true, SafeReason::ShiftHeld};
    if (crashes >= 2) return {true, SafeReason::CrashedTwice};
    return {};
}

void setSafeStart(const SafeStart& s) { gSafe = s; }
SafeStart safeStart() { return gSafe; }

SafeStart beginSession(bool asked) {
    install();
    const SafeStart s = decideSafeStart(asked, QGuiApplication::queryKeyboardModifiers(), crashesInARow());
    setSafeStart(s);
    return s;
}

}  // namespace montage::crash
