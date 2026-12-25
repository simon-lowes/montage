// Windows only, and a file of its own: windows.h defines words the tests use as macros.
#include "Direct3DCompile.h"

#ifdef _WIN32
#include <windows.h>

#include <d3dcompiler.h>

std::string compileForDirect3D(const std::string& source, const std::string& entry, const std::string& profile, bool* compiled) {
    *compiled = false;
    // (loaded as Qt loads it, so the test needs no library to link)
    static const HMODULE library = LoadLibraryW(L"d3dcompiler_47.dll");
    if (!library) return "d3dcompiler_47.dll could not be loaded";
    const auto compile = reinterpret_cast<decltype(&D3DCompile)>(reinterpret_cast<void*>(GetProcAddress(library, "D3DCompile")));
    if (!compile) return "d3dcompiler_47.dll has no D3DCompile";
    ID3DBlob *code = nullptr, *messages = nullptr;
    // (no flags: Qt gives none)
    const HRESULT result = compile(source.data(), source.size(), nullptr, nullptr, nullptr, entry.c_str(), profile.c_str(), 0, 0, &code, &messages);
    std::string said;
    if (messages) {
        said.assign(static_cast<const char*>(messages->GetBufferPointer()), messages->GetBufferSize());
        messages->Release();
    }
    *compiled = SUCCEEDED(result) && code;
    if (code) code->Release();
    return said;
}
#endif
