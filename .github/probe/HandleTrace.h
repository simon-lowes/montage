// Windows only, for finding what keeps semaphores and events open: every module's imports of the calls that make and
// close them are pointed here, and what is still open is listed with who made it.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <iterator>
#include <string>
#include <vector>
namespace handletrace {
constexpr int kFrames = 24;
struct Rec { void* stack[kFrames]; unsigned short n; char kind; bool live; int gen; };
inline Rec recs[1 << 16];
inline SRWLOCK lock = SRWLOCK_INIT;
inline int gen = 0;
inline int refused = 0;
inline void* refusedStack[64][kFrames];
inline int refusedCode[64];
__attribute__((noinline)) inline void made(HANDLE h, char kind) {
    const DWORD err = GetLastError();
    const size_t i = reinterpret_cast<uintptr_t>(h) >> 2;
    if (h && i < std::size(recs)) {
        Rec r{};
        r.n = CaptureStackBackTrace(2, kFrames, r.stack, nullptr);
        r.kind = kind; r.live = true; r.gen = gen;
        AcquireSRWLockExclusive(&lock);
        recs[i] = r;
        ReleaseSRWLockExclusive(&lock);
    }
    SetLastError(err);
}
inline decltype(&CreateSemaphoreA) oSemA; inline decltype(&CreateSemaphoreW) oSemW;
inline decltype(&CreateSemaphoreExA) oSemExA; inline decltype(&CreateSemaphoreExW) oSemExW;
inline decltype(&CreateEventA) oEvA; inline decltype(&CreateEventW) oEvW;
inline decltype(&CreateEventExA) oEvExA; inline decltype(&CreateEventExW) oEvExW;
inline decltype(&CloseHandle) oClose;
using CondDestroy = int (*)(void*);
inline CondDestroy oDestroy;
__attribute__((noinline)) inline HANDLE WINAPI hSemA(LPSECURITY_ATTRIBUTES a, LONG b, LONG c, LPCSTR d) { HANDLE h = oSemA(a, b, c, d); made(h, 'S'); return h; }
__attribute__((noinline)) inline HANDLE WINAPI hSemW(LPSECURITY_ATTRIBUTES a, LONG b, LONG c, LPCWSTR d) { HANDLE h = oSemW(a, b, c, d); made(h, 'S'); return h; }
__attribute__((noinline)) inline HANDLE WINAPI hSemExA(LPSECURITY_ATTRIBUTES a, LONG b, LONG c, LPCSTR d, DWORD e, DWORD f) { HANDLE h = oSemExA(a, b, c, d, e, f); made(h, 'S'); return h; }
__attribute__((noinline)) inline HANDLE WINAPI hSemExW(LPSECURITY_ATTRIBUTES a, LONG b, LONG c, LPCWSTR d, DWORD e, DWORD f) { HANDLE h = oSemExW(a, b, c, d, e, f); made(h, 'S'); return h; }
__attribute__((noinline)) inline HANDLE WINAPI hEvA(LPSECURITY_ATTRIBUTES a, BOOL b, BOOL c, LPCSTR d) { HANDLE h = oEvA(a, b, c, d); made(h, 'E'); return h; }
__attribute__((noinline)) inline HANDLE WINAPI hEvW(LPSECURITY_ATTRIBUTES a, BOOL b, BOOL c, LPCWSTR d) { HANDLE h = oEvW(a, b, c, d); made(h, 'E'); return h; }
__attribute__((noinline)) inline HANDLE WINAPI hEvExA(LPSECURITY_ATTRIBUTES a, LPCSTR b, DWORD c, DWORD d) { HANDLE h = oEvExA(a, b, c, d); made(h, 'E'); return h; }
__attribute__((noinline)) inline HANDLE WINAPI hEvExW(LPSECURITY_ATTRIBUTES a, LPCWSTR b, DWORD c, DWORD d) { HANDLE h = oEvExW(a, b, c, d); made(h, 'E'); return h; }
__attribute__((noinline)) inline BOOL WINAPI hClose(HANDLE h) {
    const size_t i = reinterpret_cast<uintptr_t>(h) >> 2;
    if (h && i < std::size(recs)) { AcquireSRWLockExclusive(&lock); recs[i].live = false; ReleaseSRWLockExclusive(&lock); }
    return oClose(h);
}
__attribute__((noinline)) inline int hDestroy(void* c) {
    const int r = oDestroy(c);
    if (r) {
        AcquireSRWLockExclusive(&lock);
        if (refused < 64) { refusedCode[refused] = r; CaptureStackBackTrace(1, kFrames, refusedStack[refused], nullptr); }
        ++refused;
        ReleaseSRWLockExclusive(&lock);
    }
    return r;
}
struct Hook { const char* name; void* to; void** from; };
inline int patched = 0;
inline void patch(HMODULE mod) {
    auto* base = reinterpret_cast<uint8_t*>(mod);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const auto dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return;
    static const Hook hooks[] = {
        {"CreateSemaphoreA", (void*)hSemA, (void**)&oSemA}, {"CreateSemaphoreW", (void*)hSemW, (void**)&oSemW},
        {"CreateSemaphoreExA", (void*)hSemExA, (void**)&oSemExA}, {"CreateSemaphoreExW", (void*)hSemExW, (void**)&oSemExW},
        {"CreateEventA", (void*)hEvA, (void**)&oEvA}, {"CreateEventW", (void*)hEvW, (void**)&oEvW},
        {"CreateEventExA", (void*)hEvExA, (void**)&oEvExA}, {"CreateEventExW", (void*)hEvExW, (void**)&oEvExW},
        {"CloseHandle", (void*)hClose, (void**)&oClose}, {"pthread_cond_destroy", (void*)hDestroy, (void**)&oDestroy}};
    for (auto* d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); d->Name; ++d) {
        if (!d->OriginalFirstThunk) continue;
        auto* names = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + d->OriginalFirstThunk);
        auto* iat = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + d->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++iat) {
            if (IMAGE_SNAP_BY_ORDINAL64(names->u1.Ordinal)) continue;
            const char* name = reinterpret_cast<const char*>(reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData)->Name);
            for (const Hook& h : hooks)
                if (!std::strcmp(name, h.name) && iat->u1.Function != reinterpret_cast<ULONGLONG>(h.to)) {
                    if (!*h.from) *h.from = reinterpret_cast<void*>(iat->u1.Function);
                    DWORD old;
                    if (!VirtualProtect(&iat->u1.Function, 8, PAGE_READWRITE, &old)) continue;
                    iat->u1.Function = reinterpret_cast<ULONGLONG>(h.to);
                    VirtualProtect(&iat->u1.Function, 8, old, &old);
                    ++patched;
                }
        }
    }
}
inline void install() {
    HMODULE mods[1024];
    DWORD need = 0;
    if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &need)) return;
    for (size_t i = 0; i < std::min<size_t>(need / sizeof(HMODULE), 1024); ++i) {
        char path[MAX_PATH] = {};
        GetModuleFileNameA(mods[i], path, sizeof path);
        CharLowerA(path);
        if (std::strstr(path, "\\windows\\")) continue;  // (Windows' own are left alone)
        patch(mods[i]);
    }
}
// module+offset, and the nearest name the module exports below it.
inline std::string where(void* at) {
    HMODULE mod = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCSTR>(at), &mod)) return "?";
    char path[MAX_PATH] = {};
    GetModuleFileNameA(mod, path, sizeof path);
    const char* file = std::strrchr(path, '\\');
    auto* base = reinterpret_cast<uint8_t*>(mod);
    const auto rva = static_cast<DWORD>(static_cast<uint8_t*>(at) - base);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const auto dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    std::string near_;
    if (dir.VirtualAddress) {
        auto* ex = reinterpret_cast<IMAGE_EXPORT_DIRECTORY*>(base + dir.VirtualAddress);
        auto* fn = reinterpret_cast<DWORD*>(base + ex->AddressOfFunctions);
        auto* nm = reinterpret_cast<DWORD*>(base + ex->AddressOfNames);
        auto* ord = reinterpret_cast<WORD*>(base + ex->AddressOfNameOrdinals);
        DWORD best = 0;
        for (DWORD i = 0; i < ex->NumberOfNames; ++i)
            if (const DWORD f = fn[ord[i]]; f <= rva && f > best) { best = f; near_ = reinterpret_cast<const char*>(base + nm[i]); }
        if (best) { char b[32]; std::snprintf(b, sizeof b, "+0x%lx", static_cast<unsigned long>(rva - best)); near_ += b; }
    }
    char b[64];
    std::snprintf(b, sizeof b, "+0x%lx", static_cast<unsigned long>(rva));
    return std::string(file ? file + 1 : path) + b + (near_.empty() ? "" : " (" + near_ + ")");
}
inline std::string text(void* const* stack, int n) {
    std::string s;
    for (int i = 0; i < n && stack[i]; ++i) s += "    " + where(stack[i]) + "\n";
    return s;
}
// What was made since `since` and is still open, one entry for each stack.
inline void report(int since, FILE* out) {
    std::vector<Rec> open;
    AcquireSRWLockExclusive(&lock);
    const int no = refused;
    ReleaseSRWLockExclusive(&lock);
    for (size_t i = 0; i < std::size(recs); ++i) {
        AcquireSRWLockExclusive(&lock);
        const Rec r = recs[i];
        ReleaseSRWLockExclusive(&lock);
        DWORD flags;
        if (r.live && r.gen >= since && GetHandleInformation(reinterpret_cast<HANDLE>(i << 2), &flags)) open.push_back(r);
    }
    std::map<std::string, std::pair<int, std::string>> by;
    int s = 0, e = 0;
    for (const Rec& r : open) {
        (r.kind == 'S' ? s : e)++;
        auto& at = by[std::string(1, r.kind) + "\n" + text(r.stack, r.n)];
        ++at.first;
        at.second += " " + std::to_string(r.gen);
    }
    std::fprintf(out, "== open since %d: %d semaphores, %d events; %d imports patched; pthread_cond_destroy refused %d times\n", since, s, e, patched, no);
    for (const auto& [stack, n] : by) std::fprintf(out, "-- %d of (made in turns%s) %s", n.first, n.second.c_str(), stack.c_str());
    for (int i = 0; i < std::min(no, 64); ++i) std::fprintf(out, "-- refused with %d:\n%s", refusedCode[i], text(refusedStack[i], kFrames).c_str());
    std::fflush(out);
}
}  // namespace handletrace
