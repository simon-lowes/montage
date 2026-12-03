// Montage's own Python (automation/PythonHost.h): the Python interpreter linked into a program of Montage's, run as
// scripts' Python when the computer has none (or when the Python setting is "builtin"). It is a whole interpreter, as
// the python program is (-c, -m venv, -m pip and the rest), so that scripts run in it as in any other: in a process of
// their own, which Stop can end. A Python standard library shipped in a "python" folder beside it is used; else the
// one of the Python it was built with.
#include <Python.h>

#include <filesystem>
#include <string>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace {

// This program's own file.
std::filesystem::path self(const char* argv0) {
    std::error_code ec;
#ifdef _WIN32
    wchar_t buf[32768];
    const DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(sizeof buf / sizeof buf[0]));
    if (n > 0 && n < sizeof buf / sizeof buf[0]) return std::filesystem::path(std::wstring(buf, n));
#elif defined(__APPLE__)
    char buf[4096];
    uint32_t size = sizeof buf;
    if (_NSGetExecutablePath(buf, &size) == 0) return std::filesystem::weakly_canonical(buf, ec);
#else
    if (auto p = std::filesystem::read_symlink("/proc/self/exe", ec); !ec) return p;
#endif
    return std::filesystem::absolute(argv0 ? argv0 : "", ec);
}

}  // namespace

int main(int argc, char** argv) {
    PyConfig config;
    PyConfig_InitPythonConfig(&config);
    // (A copy of the standard library beside the program, as a package ships it, before the one it was built against,
    // named as the Python found when it was built placed it: a library's own built-in idea of it can be wrong.)
    std::error_code ec;
    std::filesystem::path home = self(argc > 0 ? argv[0] : nullptr).parent_path() / "python";
#ifdef MONTAGE_PYTHON_HOME
    if (!std::filesystem::is_directory(home, ec)) home = std::filesystem::path(MONTAGE_PYTHON_HOME);
#endif
    PyStatus status = PyStatus_Ok();
    if (!home.empty() && std::filesystem::is_directory(home, ec)) {
#ifdef _WIN32
        status = PyConfig_SetString(&config, &config.home, home.wstring().c_str());
#else
        status = PyConfig_SetBytesString(&config, &config.home, home.string().c_str());
#endif
    }
    if (!PyStatus_Exception(status)) status = PyConfig_SetBytesArgv(&config, argc, argv);
    if (!PyStatus_Exception(status)) status = Py_InitializeFromConfig(&config);
    PyConfig_Clear(&config);
    if (PyStatus_Exception(status)) {
        if (PyStatus_IsExit(status)) return status.exitcode;
        Py_ExitStatusException(status);
    }
    return Py_RunMain();
}
