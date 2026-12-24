// Montage — what the program holds from the computer, counted by the program itself: memory handed out by the
// allocator and not handed back, memory resident, files (and sockets, pipes...) open, threads running. A long session —
// hours of looped playback, long exports, review viewers coming and going, a farm node taking job after job — must hand
// back what each part took, and these say whether it did on every system Montage runs on (Linux, macOS and Windows,
// each asked in its own way). -1 where a system cannot say.
#pragma once

#include <cstdint>
#include <string>

namespace montage {

struct ResourceUse {
    int64_t heapBytes = -1;      // in use from the allocator (malloc / new; on Windows, from the process's heaps)
    int64_t residentBytes = -1;  // in memory (resident set, working set)
    int openFiles = -1;          // descriptors (handles on Windows) open
    int threads = -1;            // threads of this process
};

ResourceUse resourceUse();
// Hands back to the system the memory the allocator holds free where it keeps it until asked: glibc keeps what each
// thread's arena had freed, resident, so that a part run on threads of its own over and over (a review stream's viewer
// joining and leaving) holds more each time though it frees all it took. Called by such a part's own thread, last, once
// the threads it started have ended: only it can hand back the end of its arena.
void handBackFreeMemory();
// For messages: "heap 12.3 MB, resident 80.1 MB, 14 open files, 9 threads".
std::string describe(const ResourceUse& r);
// What the open files counted are, by kind ("Event 812, File 40, ..."): Windows counts every handle among them. ""
// elsewhere, where they are files, sockets and pipes.
std::string openFileKinds();
// What the threads counted began in ("Qt6Core.dll 4, ntdll.dll 9, ..."): on Windows the system runs threads of its own
// here (ntdll's), which it starts and ends as it likes. "" elsewhere, where every thread is one Montage or a library
// it uses started.
std::string threadKinds();

}  // namespace montage
