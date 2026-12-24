#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1  // (RTLD_NEXT)
#endif
#include "ThreadStacks.h"

#include <atomic>
#include <cerrno>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#include <cstdint>
#include <cstring>
#include <pthread.h>
#include <sys/mman.h>
#endif
#ifdef __linux__
#include <dlfcn.h>
#include <memory>
#include <new>
#endif
#ifdef __APPLE__
#include <pthread/introspection.h>
#endif

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define MONTAGE_SANITIZER_STACKS 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define MONTAGE_SANITIZER_STACKS 1
#endif
#endif

namespace montage::threadstacks {

namespace {

std::atomic<int> gGiven{0};

#ifdef _WIN32

void giveRoom() {
    ULONG bytes = ULONG(kBytes);
    if (SetThreadStackGuarantee(&bytes)) gGiven.fetch_add(1, std::memory_order_relaxed);
}

void NTAPI onThread(PVOID, DWORD reason, PVOID) {
    if (reason == DLL_THREAD_ATTACH) giveRoom();  // (called on the new thread, before what it was started for)
}

#elif !defined(MONTAGE_SANITIZER_STACKS)

// A stack given is told from any other by its size, which nothing else asks for, and the mark after it (macOS's hook has
// nowhere to remember what a thread was given).
constexpr std::size_t kMapped = kBytes + 4096, kSize = kBytes + 1008;
constexpr char kMark[16] = "montage's stack";

bool isOurs(const stack_t& s) {
    return !(s.ss_flags & SS_DISABLE) && s.ss_sp && s.ss_size == kSize &&
           std::memcmp(static_cast<const char*>(s.ss_sp) + kSize, kMark, sizeof kMark) == 0;
}

// This thread's stack for the handler, if it has none: the memory, or null (it has one of its own, or none could be
// had, and the thread runs as it would have).
void* give() {
    stack_t now{};
    if (sigaltstack(nullptr, &now) != 0 || !(now.ss_flags & SS_DISABLE)) return nullptr;
    // (taken from the system, not the program's allocator: untouched, it costs an address)
    void* mem = mmap(nullptr, kMapped, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (mem == MAP_FAILED) return nullptr;
    std::memcpy(static_cast<char*>(mem) + kSize, kMark, sizeof kMark);
    stack_t s{};
    s.ss_sp = mem;
    s.ss_size = kSize;
    if (sigaltstack(&s, nullptr) != 0) {
        munmap(mem, kMapped);
        return nullptr;
    }
    gGiven.fetch_add(1, std::memory_order_relaxed);
    return mem;
}

// As the thread ends: the stack let go, unless it is in use. `given` is what give() returned, where it is known: let go
// also when something since gave the thread another.
void take(void* given) {
    stack_t now{};
    if (sigaltstack(nullptr, &now) != 0 || (now.ss_flags & SS_ONSTACK)) return;
    if (isOurs(now)) {
        stack_t off{};
        off.ss_flags = SS_DISABLE;
        off.ss_size = kSize;
        if (sigaltstack(&off, nullptr) != 0) return;
        given = now.ss_sp;
    }
    if (given) munmap(given, kMapped);
}

#ifdef __APPLE__

pthread_introspection_hook_t gNextHook = nullptr;

void onThread(unsigned int event, pthread_t thread, void* addr, size_t size) {
    // (both called on the thread itself)
    if (event == PTHREAD_INTROSPECTION_THREAD_START) give();
    if (event == PTHREAD_INTROSPECTION_THREAD_TERMINATE) take(nullptr);
    if (gNextHook) gNextHook(event, thread, addr, size);
}

#endif

#ifdef __linux__

pthread_key_t gEnd;
bool gHasEnd = false;
pthread_once_t gEndOnce = PTHREAD_ONCE_INIT;

void makeEnd() {
    gHasEnd = pthread_key_create(&gEnd, take) == 0;
}

struct Start {
    void* (*run)(void*);
    void* arg;
};

// What each new thread runs: its stack for the handler, then what it was started for. (May be unwound through, by
// pthread_exit and a cancellation: the stack goes with the thread's keys.)
void* begin(void* p) {
    const Start s = *static_cast<Start*>(p);
    delete static_cast<Start*>(p);
    if (gHasEnd)
        if (void* mem = give()) pthread_setspecific(gEnd, mem);
    return s.run(s.arg);
}

#endif

#endif

}  // namespace

int given() { return gGiven.load(std::memory_order_relaxed); }

#ifdef _WIN32

void install() {
    static std::atomic<bool> done{false};
    if (!done.exchange(true)) giveRoom();  // (a program's first thread does not reach the callback)
}

bool here() {
    ULONG bytes = 0;  // (0 asks what is kept)
    return SetThreadStackGuarantee(&bytes) && bytes >= kBytes;
}

#elif defined(MONTAGE_SANITIZER_STACKS)

void install() {}
bool here() {
    stack_t now{};
    return sigaltstack(nullptr, &now) == 0 && !(now.ss_flags & SS_DISABLE);
}

#else

void install() {
    static std::atomic<bool> done{false};
    if (done.exchange(true)) return;
    give();
#ifdef __APPLE__
    gNextHook = pthread_introspection_hook_install(onThread);
#endif
}

bool here() {
    stack_t now{};
    return sigaltstack(nullptr, &now) == 0 && !(now.ss_flags & SS_DISABLE);
}

#endif

}  // namespace montage::threadstacks

#if defined(_WIN32)

// Among the callbacks the system runs as each thread of the process starts (the C library lists them in this section).
#if defined(__GNUC__)
extern "C" const PIMAGE_TLS_CALLBACK montage_thread_stacks __attribute__((section(".CRT$XLF"), used)) = montage::threadstacks::onThread;
#elif defined(_MSC_VER)
#pragma comment(linker, "/INCLUDE:_tls_used")
#pragma comment(linker, "/INCLUDE:montage_thread_stacks")
#pragma const_seg(".CRT$XLF")
extern "C" const PIMAGE_TLS_CALLBACK montage_thread_stacks = montage::threadstacks::onThread;
#pragma const_seg()
#endif

#elif defined(__linux__) && !defined(MONTAGE_SANITIZER_STACKS)

#ifdef __GLIBC__
#define MONTAGE_AS_DECLARED noexcept
#else
#define MONTAGE_AS_DECLARED
#endif

// The program's own pthread_create, found before the C library's by everything in the process.
extern "C" __attribute__((visibility("default"))) int pthread_create(pthread_t* thread, const pthread_attr_t* attr,
                                                                     void* (*run)(void*), void* arg) MONTAGE_AS_DECLARED {
    using namespace montage::threadstacks;
    using Create = int (*)(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);
    static std::atomic<Create> real{nullptr};
    Create next = real.load(std::memory_order_acquire);
    if (!next) {
        next = reinterpret_cast<Create>(dlsym(RTLD_NEXT, "pthread_create"));
        if (!next) return EAGAIN;
        real.store(next, std::memory_order_release);
    }
    pthread_once(&gEndOnce, makeEnd);
    std::unique_ptr<Start> s(new (std::nothrow) Start{run, arg});
    if (!s) return next(thread, attr, run, arg);
    const int r = next(thread, attr, begin, s.get());
    if (r == 0) static_cast<void>(s.release());  // (the thread's now)
    return r;
}

#endif
