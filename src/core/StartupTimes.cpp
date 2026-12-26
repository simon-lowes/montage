#include "StartupTimes.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#include <sys/time.h>
#include <unistd.h>
#elif defined(__linux__)
#include <ctime>
#include <fstream>
#include <unistd.h>
#endif

namespace montage::startup {

namespace {

using Clock = std::chrono::steady_clock;

bool gOn = false, gQuit = false, gAnswered = false;
Clock::time_point gBegan = Clock::now();
double gBefore = 0;  // milliseconds of the process before begin()
std::vector<Row> gRows;
std::vector<Clock::time_point> gFrom;
int gDepth = 0;

double since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

// How long this process has run, in milliseconds; 0 where it is not known.
double processAge() {
#ifdef _WIN32
    FILETIME made, exited, kernel, user, now;
    if (!GetProcessTimes(GetCurrentProcess(), &made, &exited, &kernel, &user)) return 0;
    GetSystemTimeAsFileTime(&now);
    const auto ticks = [](const FILETIME& f) { return (long long)((unsigned long long)f.dwHighDateTime << 32 | f.dwLowDateTime); };
    return double(ticks(now) - ticks(made)) / 1e4;
#elif defined(__APPLE__)
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, int(getpid())};
    kinfo_proc info{};
    size_t size = sizeof info;
    timeval now{};
    if (sysctl(mib, 4, &info, &size, nullptr, 0) != 0 || size == 0 || gettimeofday(&now, nullptr) != 0) return 0;
    const timeval& made = info.kp_proc.p_starttime;
    return double(now.tv_sec - made.tv_sec) * 1000 + double(now.tv_usec - made.tv_usec) / 1000;
#elif defined(__linux__)
    // (its start is the 22nd field, in clock ticks since the computer started; the name before it may hold spaces)
    std::ifstream f("/proc/self/stat");
    const std::string all{std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
    size_t at = all.rfind(')');
    for (int field = 2; field < 22 && at != std::string::npos; ++field) at = all.find(' ', at + 1);
    timespec now{};
    if (at == std::string::npos || clock_gettime(CLOCK_BOOTTIME, &now) != 0) return 0;
    const double made = std::strtod(all.c_str() + at, nullptr) * 1000 / double(sysconf(_SC_CLK_TCK));
    return double(now.tv_sec) * 1000 + double(now.tv_nsec) / 1e6 - made;
#else
    return 0;
#endif
}

void print(const Row& r) { std::fprintf(stderr, "%8.1f ms  %*s%s\n", r.ms, 2 * r.depth, "", r.name.c_str()); }

}  // namespace

void begin(int argc, char** argv) {
    const char* env = std::getenv("MONTAGE_STARTUP_TIMES");
    gOn = env && *env;
    gQuit = gOn && std::strcmp(env, "quit") == 0;
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--startup-times") == 0) gOn = true;
    gBegan = Clock::now();
    if (!gOn) return;
    gBefore = processAge();
    if (gBefore < 0 || gBefore > 600000) gBefore = 0;  // (a clock set meanwhile)
    if (gBefore > 0) gRows.push_back({"Loading the program and its libraries", 0, gBefore}), gFrom.push_back(gBegan);
}

bool printing() { return gOn; }
bool quitWhenPrinted() { return gQuit; }
double sinceStart() { return gBefore + since(gBegan); }
std::vector<Row> rows() { return gRows; }

Part::Part(const char* name) {
    if (!gOn) return;
    at_ = int(gRows.size());
    gRows.push_back({name, gDepth++, 0});
    gFrom.push_back(Clock::now());
}

Part::~Part() {
    if (at_ < 0) return;
    --gDepth;
    gRows[size_t(at_)].ms = since(gFrom[size_t(at_)]);
    if (!gAnswered) return;
    Row r = gRows[size_t(at_)];
    r.name = "afterwards: " + r.name;
    print(r);
}

void answered() {
    if (!gOn || gAnswered) return;
    gAnswered = true;
    const double all = sinceStart();
    std::fprintf(stderr, "Montage's start, by part:\n");
    for (const Row& r : gRows) print(r);
    std::fprintf(stderr, "%8.1f ms  in all, until the window answered\n", all);
    std::fflush(stderr);
}

}  // namespace montage::startup
