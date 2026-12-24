// Montage — what the program holds, counted by itself (core/ResourceUse.h).
#include "ResourceUse.h"

#include <cstdio>
#include <cstdlib>

#if defined(_WIN32)
#include <malloc.h>
#include <windows.h>
#include <tlhelp32.h>
#elif defined(__APPLE__)
#include <libproc.h>
#include <mach/mach.h>
#include <malloc/malloc.h>
#include <unistd.h>
#else
#include <dirent.h>
#include <malloc.h>
#include <unistd.h>
#endif

#include <map>
#include <string>

namespace montage {

#if defined(_WIN32)

ResourceUse resourceUse() {
    ResourceUse r;
    // (K32GetProcessMemoryInfo with the extended counters, looked up so no import library is needed)
    struct Counters {
        DWORD cb, PageFaultCount;
        SIZE_T PeakWorkingSetSize, WorkingSetSize, QuotaPeakPagedPoolUsage, QuotaPagedPoolUsage, QuotaPeakNonPagedPoolUsage,
            QuotaNonPagedPoolUsage, PagefileUsage, PeakPagefileUsage, PrivateUsage;
    } c{};
    c.cb = sizeof c;
    using Fn = BOOL(WINAPI*)(HANDLE, void*, DWORD);
    static Fn fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "K32GetProcessMemoryInfo")));
    if (fn && fn(GetCurrentProcess(), &c, sizeof c)) {
        r.heapBytes = int64_t(c.PrivateUsage);  // (where the heaps cannot say: below)
        r.residentBytes = int64_t(c.WorkingSetSize);
    }
    // What the process's heaps (the C runtime's among them) have handed out and not had back, heap by heap
    // (HeapSummary, looked up: older systems and some SDKs lack it).
    struct Summary {
        DWORD cb;
        SIZE_T cbAllocated, cbCommitted, cbReserved, cbMaxReserve;
    };
    using SummaryFn = BOOL(WINAPI*)(HANDLE, DWORD, Summary*);
    static SummaryFn summary = reinterpret_cast<SummaryFn>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "HeapSummary")));
    if (summary) {
        HANDLE heaps[256];
        const DWORD n = GetProcessHeaps(256, heaps);
        int64_t allocated = 0;
        bool told = n > 0 && n <= 256;
        for (DWORD i = 0; told && i < n; ++i) {
            Summary s{};
            s.cb = sizeof s;
            told = summary(heaps[i], 0, &s) != 0;
            allocated += int64_t(s.cbAllocated);
        }
        if (told) r.heapBytes = allocated;
    }
    DWORD handles = 0;
    if (GetProcessHandleCount(GetCurrentProcess(), &handles)) r.openFiles = int(handles);
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        THREADENTRY32 te{};
        te.dwSize = sizeof te;
        int n = 0;
        const DWORD self = GetCurrentProcessId();
        for (BOOL more = Thread32First(snap, &te); more; more = Thread32Next(snap, &te))
            if (te.th32OwnerProcessID == self) ++n;
        CloseHandle(snap);
        r.threads = n;
    }
    return r;
}

#elif defined(__APPLE__)

ResourceUse resourceUse() {
    ResourceUse r;
    malloc_statistics_t stats{};
    malloc_zone_statistics(nullptr, &stats);  // (every zone)
    r.heapBytes = int64_t(stats.size_in_use);
    mach_task_basic_info info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS)
        r.residentBytes = int64_t(info.resident_size);
    const int bytes = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, nullptr, 0);
    if (bytes > 0) {
        // (asked again for the list itself: the first answer is only room enough for it)
        std::string buf(size_t(bytes), '\0');
        const int got = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, buf.data(), bytes);
        if (got >= 0) r.openFiles = got / int(sizeof(proc_fdinfo));
    }
    thread_act_array_t list = nullptr;
    mach_msg_type_number_t threads = 0;
    if (task_threads(mach_task_self(), &list, &threads) == KERN_SUCCESS) {
        r.threads = int(threads);
        for (mach_msg_type_number_t i = 0; i < threads; ++i) mach_port_deallocate(mach_task_self(), list[i]);
        vm_deallocate(mach_task_self(), vm_address_t(list), vm_size_t(threads * sizeof(thread_act_t)));
    }
    return r;
}

#else

namespace {

// Entries of a /proc folder, not counting "." and "..".
int entries(const char* folder, bool lessItself) {
    DIR* d = opendir(folder);
    if (!d) return -1;
    int n = 0;
    while (const dirent* e = readdir(d))
        if (e->d_name[0] != '.') ++n;
    closedir(d);
    return lessItself ? n - 1 : n;  // (the folder's own descriptor, open while it was read)
}

}  // namespace

ResourceUse resourceUse() {
    ResourceUse r;
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 33))
    const struct mallinfo2 m = mallinfo2();
    r.heapBytes = int64_t(m.uordblks) + int64_t(m.hblkhd);  // (handed out from the arenas, and mapped on their own)
#elif defined(__GLIBC__)
    const struct mallinfo m = mallinfo();
    r.heapBytes = int64_t(unsigned(m.uordblks)) + int64_t(unsigned(m.hblkhd));
#endif
    if (FILE* f = std::fopen("/proc/self/statm", "r")) {
        long size = 0, resident = 0;
        if (std::fscanf(f, "%ld %ld", &size, &resident) == 2) r.residentBytes = int64_t(resident) * int64_t(sysconf(_SC_PAGESIZE));
        std::fclose(f);
    }
    r.openFiles = entries("/proc/self/fd", true);
    r.threads = entries("/proc/self/task", false);
    return r;
}

#endif

void handBackFreeMemory() {
#if defined(_WIN32)
    _heapmin();  // (the C runtime's heap: what it can decommit)
#elif defined(__APPLE__)
    malloc_zone_pressure_relief(nullptr, 0);  // (every zone)
#elif defined(__GLIBC__)
    // malloc_trim gives back the free pages within every arena, but of the free end of an arena only the main one's: a
    // thread's own keeps as much as twice the largest block ever freed (up to 64 MB) there. So that end is taken in
    // pieces (each less than what is mapped on its own), which are freed with the last still held: free pages within the
    // arena, then. (Memory taken past the end in use is only touched at each piece's start.)
    constexpr size_t piece = 120 * 1024, pieces = (size_t(64) << 20) / piece;
    void* volatile held[pieces];  // (volatile, or the compiler leaves the pairs out)
    for (size_t i = 0; i < pieces; ++i) held[i] = std::malloc(piece);
    for (size_t i = 0; i + 1 < pieces; ++i) std::free(held[i]);
    malloc_trim(0);
    std::free(held[pieces - 1]);
#endif
}

std::string openFileKinds() {
#if defined(_WIN32)
    // (NtQueryObject's type of each handle there is, looked up: winternl.h declares it only in part)
    using AskFn = LONG(WINAPI*)(HANDLE, int, void*, ULONG, ULONG*);
    static AskFn ask = reinterpret_cast<AskFn>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryObject")));
    struct Name {
        USHORT length, room;
        PWSTR text;
    };
    std::map<std::string, int> kinds;
    DWORD total = 0;
    if (!ask || !GetProcessHandleCount(GetCurrentProcess(), &total)) return {};
    // (Handles are multiples of four, given out from the lowest free one.)
    DWORD seen = 0;
    for (uintptr_t h = 4; seen < total && h < (uintptr_t(1) << 20); h += 4) {
        alignas(8) char type[2048];
        ULONG got = 0;
        if (ask(reinterpret_cast<HANDLE>(h), 2, type, sizeof type, &got) < 0) continue;
        ++seen;
        const Name* n = reinterpret_cast<const Name*>(type);
        std::string kind;
        for (USHORT i = 0; n->text && i < n->length / sizeof(wchar_t); ++i) kind += char(n->text[i]);
        ++kinds[kind];
    }
    std::string out;
    for (const auto& [kind, count] : kinds) out += (out.empty() ? "" : ", ") + kind + " " + std::to_string(count);
    return out;
#else
    return {};
#endif
}

std::string threadKinds() {
#if defined(_WIN32)
    // (NtQueryInformationThread's Win32 start address of each thread, looked up, and the module that address is in)
    using AskFn = LONG(WINAPI*)(HANDLE, int, void*, ULONG, ULONG*);
    static AskFn ask = reinterpret_cast<AskFn>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread")));
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return {};
    std::map<std::string, int> kinds;
    THREADENTRY32 te{};
    te.dwSize = sizeof te;
    const DWORD self = GetCurrentProcessId();
    for (BOOL more = ask ? Thread32First(snap, &te) : FALSE; more; more = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != self) continue;
        std::string kind = "unknown";
        if (const HANDLE thread = OpenThread(THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID)) {
            void* start = nullptr;
            HMODULE owner = nullptr;
            wchar_t path[MAX_PATH];
            if (ask(thread, 9, &start, sizeof start, nullptr) >= 0 && start &&
                GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCWSTR>(start), &owner)) {
                const DWORD n = GetModuleFileNameW(owner, path, MAX_PATH);
                kind.clear();
                for (DWORD i = 0; i < n; ++i) {
                    if (path[i] == L'\\') kind.clear();
                    else kind += path[i] < 128 ? char(path[i]) : '?';
                }
            }
            CloseHandle(thread);
        }
        ++kinds[kind];
    }
    CloseHandle(snap);
    std::string out;
    for (const auto& [kind, count] : kinds) out += (out.empty() ? "" : ", ") + kind + " " + std::to_string(count);
    return out;
#else
    return {};
#endif
}

std::string describe(const ResourceUse& r) {
    char buf[160];
    std::snprintf(buf, sizeof buf, "heap %.1f MB, resident %.1f MB, %d open files, %d threads", double(r.heapBytes) / 1e6,
                  double(r.residentBytes) / 1e6, r.openFiles, r.threads);
    return buf;
}

}  // namespace montage
