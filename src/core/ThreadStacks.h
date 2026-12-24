// Montage — a crash's own stack on every thread.
//
// A thread whose stack has run out cannot run the handler that writes the crash report on that same stack: the handler
// needs one of its own, and the system keeps it by thread. Every thread of the process is given one as it starts,
// whoever starts it (std::thread, QThread and its pools, a library, a plug-in, the system's own pools):
//   Linux    Montage's programs define pthread_create, which passes the call on and has the new thread take its stack
//            first. (A thread made by the bare system call, or by a library loaded with RTLD_DEEPBIND, has none.)
//   macOS    the system's hook called on each thread as it starts.
//   Windows  a TLS callback of the program, which has the system keep room on the thread's stack for the handler
//            (SetThreadStackGuarantee).
// Not in a build with AddressSanitizer or ThreadSanitizer, which keep such stacks themselves.
#pragma once

#include <cstddef>

namespace montage::threadstacks {

// The size of each: the handler, the unwinder and the largest frame the kernel saves for a signal.
inline constexpr std::size_t kBytes = 64 * 1024;

// Gives this thread (the first) its own, and on macOS has every thread started from here on given one. Linking this
// is what gives the others theirs on Linux and Windows. Again does nothing.
void install();

// Whether this thread has a stack for the handler, and how many threads have been given one (for the tests).
bool here();
int given();

}  // namespace montage::threadstacks
