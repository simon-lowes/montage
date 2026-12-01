// Montage — Lua's file names as UTF-8 on Windows (LuaUtf8.h). Compiled into Lua's library on Windows only.
#include "LuaUtf8.h"

#ifdef _WIN32
#include <windows.h>

#include <deque>
#include <map>
#include <mutex>
#include <string>

namespace {

// UTF-8 text as UTF-16; text that is not UTF-8 is taken in the ANSI code page, as the C library took it before.
std::wstring wide(const char* s) {
    if (!s) return {};
    UINT page = CP_UTF8;
    int n = MultiByteToWideChar(page, MB_ERR_INVALID_CHARS, s, -1, nullptr, 0);
    if (n <= 0) {
        page = CP_ACP;
        n = MultiByteToWideChar(page, 0, s, -1, nullptr, 0);
    }
    if (n <= 0) return {};
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(page, page == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0, s, -1, &w[0], n);
    w.resize(size_t(n - 1));
    return w;
}

std::string utf8(const wchar_t* w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    s.resize(size_t(n - 1));
    return s;
}

}  // namespace

FILE* montage_lua_fopen(const char* name, const char* mode) { return _wfopen(wide(name).c_str(), wide(mode).c_str()); }

FILE* montage_lua_freopen(const char* name, const char* mode, FILE* f) {
    return _wfreopen(wide(name).c_str(), wide(mode).c_str(), f);
}

int montage_lua_remove(const char* name) { return _wremove(wide(name).c_str()); }

int montage_lua_rename(const char* from, const char* to) { return _wrename(wide(from).c_str(), wide(to).c_str()); }

char* montage_lua_getenv(const char* name) {
    // (getenv's answer outlives the call: each text given is kept for good, and given again while it is the same)
    static std::mutex m;
    static std::deque<std::string> texts;
    static std::map<std::wstring, std::string*> latest;
    const std::wstring key = wide(name);
    const wchar_t* value = _wgetenv(key.c_str());
    if (!value) return nullptr;
    const std::string text = utf8(value);
    std::lock_guard<std::mutex> lock(m);
    std::string*& slot = latest[key];
    if (!slot || *slot != text) {
        texts.push_back(text);
        slot = &texts.back();
    }
    return &(*slot)[0];
}
#endif
