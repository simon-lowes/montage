// Montage — what this copy of Montage was built from, for Help › About Montage: the commit and its date,
// the compiler, the build type and the processor. BuildInfo.cpp is written at every build by cmake/BuildInfo.cmake.
#pragma once

#include <QString>

namespace montage::build {

const char* commit();    // "e0675b7a1c", or "unknown" (a source archive built without MONTAGE_BUILD_COMMIT)
const char* date();      // the commit's date, "2026-12-18"
const char* compiler();  // "GNU 13.3.0"
const char* type();      // "Release", "RelWithDebInfo"...
const char* arch();      // "x86_64", "arm64", "AMD64"...

// All of them on one line: "e0675b7a1c (2026-12-18), Release, GNU 13.3.0, x86_64".
inline QString describe() {
    return QStringLiteral("%1 (%2), %3, %4, %5")
        .arg(QLatin1String(commit()), QLatin1String(date()), QLatin1String(type()), QLatin1String(compiler()), QLatin1String(arch()));
}

}  // namespace montage::build
