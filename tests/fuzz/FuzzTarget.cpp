// Montage fuzzing — the fuzz targets, in libFuzzer's form: linked with libFuzzer (Clang, -fsanitize=fuzzer) or with
// StandaloneDriver.cpp, which calls them the same way. One program holds every reader; it runs the one its name says
// (fuzz_<name>, a link to it), or the one MONTAGE_FUZZ_TARGET names.
#include <cstdio>
#include <cstdlib>
#include <string>

#include "FuzzReaders.h"

namespace {
const montage::fuzz::Target* reader = nullptr;
}

extern "C" int LLVMFuzzerInitialize(int* argc, char*** argv) {
    std::string name;
    if (const char* chosen = std::getenv("MONTAGE_FUZZ_TARGET")) {
        name = chosen;
    } else if (argc && *argc > 0) {
        name = (*argv)[0];
        name = name.substr(name.find_last_of("/\\") + 1);
        if (name.rfind("fuzz_", 0) == 0) name = name.substr(5);
    }
    reader = montage::fuzz::target(name);
    if (!reader) {
        std::fprintf(stderr, "No reader named \"%s\": run this program as fuzz_<name> (or with MONTAGE_FUZZ_TARGET=<name>), "
                             "one of:", name.c_str());
        for (const auto& t : montage::fuzz::targets()) std::fprintf(stderr, " %s", t.name);
        std::fprintf(stderr, "\n");
        std::exit(2);
    }
    montage::fuzz::initialize();
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    reader->read(data, size);
    return 0;
}
