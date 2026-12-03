// Montage tests — the scheduling priority of the calling thread and of a running process, said the system's own way,
// for the logs of tests run on real machines. (Kept apart from the tests so <windows.h>'s macros stay out of them.)
#include <cstdint>
#include <string>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__APPLE__)
#include <pthread.h>
#else
#include <cerrno>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

// The calling thread's: its nice value (Linux), its class of work (macOS), its priority (Windows).
std::string threadPriorityNow() {
#ifdef _WIN32
    return "thread priority " + std::to_string(GetThreadPriority(GetCurrentThread()));
#elif defined(__APPLE__)
    const qos_class_t q = qos_class_self();
    return q == QOS_CLASS_USER_INTERACTIVE ? "QoS user interactive"
           : q == QOS_CLASS_USER_INITIATED ? "QoS user initiated"
           : q == QOS_CLASS_DEFAULT        ? "QoS default"
           : q == QOS_CLASS_UTILITY        ? "QoS utility"
           : q == QOS_CLASS_BACKGROUND     ? "QoS background"
                                           : "QoS unspecified";
#else
    errno = 0;
    return "nice " + std::to_string(getpriority(PRIO_PROCESS, id_t(syscall(SYS_gettid))));
#endif
}

// A running process's priority class (Windows; "" elsewhere, where a child says its own).
std::string processPriority(int64_t pid) {
#ifdef _WIN32
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
    if (!h) return "unknown (not opened)";
    const DWORD c = GetPriorityClass(h);
    CloseHandle(h);
    switch (c) {
    case IDLE_PRIORITY_CLASS: return "idle";
    case BELOW_NORMAL_PRIORITY_CLASS: return "below normal";
    case NORMAL_PRIORITY_CLASS: return "normal";
    case ABOVE_NORMAL_PRIORITY_CLASS: return "above normal";
    case HIGH_PRIORITY_CLASS: return "high";
    case REALTIME_PRIORITY_CLASS: return "real time";
    default: return "unknown (" + std::to_string(unsigned(c)) + ")";
    }
#else
    (void)pid;
    return {};
#endif
}
