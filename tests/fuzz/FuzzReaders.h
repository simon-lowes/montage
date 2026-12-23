// Montage fuzzing — every reader of files from outside, each as a function taking the file's bytes: the fuzz targets
// (tests/fuzz) feed them what the fuzzer makes, and test_core and test_media feed them the inputs the fuzzing found
// (tests/data/fuzz/<target>/), each of which once crashed, hung or read out of bounds.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace montage::fuzz {

struct Target {
    const char* name;   // the fuzz program is fuzz_<name>; its found inputs are in tests/data/fuzz/<name>/
    const char* suite;  // "core" (test_core reads its found inputs) or "media" (test_media does)
    const char* what;   // the reader, in a few words
    void (*read)(const uint8_t* data, size_t size);
};

// Every target, in the order tests/fuzz/targets.cmake lists them.
const std::vector<Target>& targets();
const Target* target(const std::string& name);

// Once per process, before the first input: what the readers need (a Qt application object, a scratch folder).
void initialize();
// The scratch folder's files and the folder itself removed (also done at exit).
void cleanUp();

// Every input fuzzing found (`dataDir`/fuzz/<target>/<file>) read again by its target, for the targets of `suite`
// ("core" or "media"): how many were read, the slowest and how long it took, and what is wrong with the folder (a
// folder named for no target, or an input that cannot be read) or "".
struct Replayed {
    int inputs = 0;
    std::string slowest;  // "<target>/<file>"
    int64_t slowestMs = 0;
    std::string error;
};
Replayed replayFound(const std::string& suite, const std::string& dataDir);

}  // namespace montage::fuzz
