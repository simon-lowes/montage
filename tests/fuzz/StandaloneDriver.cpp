// Montage fuzzing — a driver for a fuzz target where libFuzzer cannot be linked (GCC, or a Clang without its runtime):
// libFuzzer's command line and behaviour for what run-fuzz.sh and a person reproducing a find use.
//
//   fuzz_<name> file...                       each file run once (a found input reproduced)
//   fuzz_<name> [options] dir|file...         every input run once, then mutated until -runs or -max_total_time
//
// Options (libFuzzer's): -runs=N, -max_total_time=S, -seed=N, -timeout=S (one input; default 25), -max_len=N,
// -artifact_prefix=P (where a crash's or a hang's input is written: P crash-<hash>, P timeout-<hash>), -dict=F (tokens
// in libFuzzer's dictionary format). Others are accepted and ignored. New inputs that reach code not reached before
// are written to the first folder given. Coverage comes from GCC's -fsanitize-coverage=trace-pc in Montage's engine
// (each basic block calls __sanitizer_cov_trace_pc, counted here as edges, AFL's way); built without it, the driver
// still replays and mutates, blind. A sanitizer's report ends the run, the input written first.
#include <algorithm>
#include <chrono>
#include <cctype>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include <fcntl.h>
#include <signal.h>
#include <sys/time.h>
#include <unistd.h>

extern "C" int LLVMFuzzerInitialize(int* argc, char*** argv);
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);
extern "C" void __sanitizer_set_death_callback(void (*callback)(void)) __attribute__((weak));

// A single allocation over 2 GB is a find (as libFuzzer's -malloc_limit_mb), not an abort of the process later.
extern "C" const char* __asan_default_options() {
    return "max_allocation_size_mb=2048:allocator_may_return_null=0:handle_abort=1:abort_on_error=0:detect_leaks=1";
}
// (abort_on_error: a report then ends in an abort, which the address sanitizer catches and hands to onDeath, as GCC
// keeps the two sanitizers' runtimes apart and the undefined behaviour one calls no death callback of the other's)
extern "C" const char* __ubsan_default_options() { return "print_stacktrace=1:halt_on_error=1:abort_on_error=1"; }

namespace {

// ---- Coverage --------------------------------------------------------------------------------------------------

constexpr size_t kMapSize = size_t(1) << 16;
uint8_t coverage[kMapSize];
uint8_t seen[kMapSize];  // the count buckets each edge has been seen in
thread_local uintptr_t previous = 0;
bool counted = false;

}  // namespace

extern "C" __attribute__((no_sanitize("address", "undefined"))) void __sanitizer_cov_trace_pc() {
    const uintptr_t pc = uintptr_t(__builtin_return_address(0));
    const uintptr_t here = (pc * 0x9E3779B97F4A7C15ull) >> 48;
    ++coverage[(here ^ previous) & (kMapSize - 1)];
    previous = here >> 1;
    counted = true;
}

namespace {

uint8_t bucket(uint8_t n) {
    if (n == 0) return 0;
    if (n <= 3) return uint8_t(1u << (n - 1));  // 1, 2, 3
    if (n <= 7) return 8;
    if (n <= 15) return 16;
    if (n <= 31) return 32;
    if (n <= 127) return 64;
    return 128;
}

// Whether the last run reached an edge, or an edge as often, not reached before (and remembers it); the edges reached.
bool newCoverage(size_t& edges) {
    bool fresh = false;
    edges = 0;
    for (size_t i = 0; i < kMapSize; ++i) {
        if (!coverage[i]) continue;
        const uint8_t b = bucket(coverage[i]);
        if (seen[i] & b) continue;
        seen[i] |= b;
        fresh = true;
    }
    for (size_t i = 0; i < kMapSize; ++i) edges += seen[i] != 0;
    return fresh;
}

// ---- The input being run, for the crash and hang handlers --------------------------------------------------------

const uint8_t* current = nullptr;
size_t currentSize = 0;
std::string artifactPrefix;
char crashPath[4096], timeoutPath[4096];
int timeoutSeconds = 25;

uint64_t hashOf(const uint8_t* d, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; ++i) h = (h ^ d[i]) * 1099511628211ull;
    return h;
}

void writeRaw(const char* path, const uint8_t* d, size_t n) {
    const int fd = ::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    while (n > 0) {
        const ssize_t w = ::write(fd, d, n);
        if (w <= 0) break;
        d += w;
        n -= size_t(w);
    }
    ::close(fd);
}

void say(const char* s) { (void)!::write(2, s, std::strlen(s)); }

void onDeath() {
    if (!current) return;
    writeRaw(crashPath, current, currentSize);
    say("==montage-fuzz== the input is written to ");
    say(crashPath);
    say("\n");
}

void onAlarm(int) {
    if (current) {
        writeRaw(timeoutPath, current, currentSize);
        say("==montage-fuzz== ALARM: an input ran for longer than -timeout; it is written to ");
        say(timeoutPath);
        say("\n");
    }
    _exit(70);
}

void runOne(const uint8_t* d, size_t n) {
    const uint64_t h = hashOf(d, n);
    std::snprintf(crashPath, sizeof crashPath, "%scrash-%016" PRIx64, artifactPrefix.c_str(), h);
    std::snprintf(timeoutPath, sizeof timeoutPath, "%stimeout-%016" PRIx64, artifactPrefix.c_str(), h);
    std::memset(coverage, 0, sizeof coverage);
    previous = 0;
    current = d;
    currentSize = n;
    itimerval t{};
    t.it_value.tv_sec = timeoutSeconds;
    setitimer(ITIMER_REAL, &t, nullptr);
    // (a copy of exactly the input's size, so a read past its end is caught)
    std::vector<uint8_t> copy(d, d + n);
    LLVMFuzzerTestOneInput(copy.empty() ? nullptr : copy.data(), copy.size());
    itimerval off{};
    setitimer(ITIMER_REAL, &off, nullptr);
    current = nullptr;
}

std::vector<uint8_t> readFile(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// libFuzzer's dictionary format: one token a line, `name="value"` or `"value"`, with \\, \" and \xAB escapes.
std::vector<std::string> readDictionary(const std::string& path) {
    std::vector<std::string> tokens;
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
        const size_t a = line.find('"'), b = line.rfind('"');
        if (line.empty() || line[0] == '#' || a == std::string::npos || b <= a) continue;
        std::string token;
        for (size_t i = a + 1; i < b; ++i) {
            if (line[i] == '\\' && i + 1 < b) {
                if (line[i + 1] == 'x' && i + 3 < b) {
                    token += char(std::strtol(line.substr(i + 2, 2).c_str(), nullptr, 16));
                    i += 3;
                } else {
                    token += line[++i];
                }
            } else {
                token += line[i];
            }
        }
        if (!token.empty()) tokens.push_back(token);
    }
    return tokens;
}

// ---- Mutation ----------------------------------------------------------------------------------------------------

struct Mutator {
    std::mt19937_64 random;
    size_t maxLen = 4096;
    std::vector<std::string> dictionary;
    const std::vector<std::vector<uint8_t>>* corpus = nullptr;

    size_t below(size_t n) { return n ? size_t(random() % n) : 0; }

    void mutate(std::vector<uint8_t>& d) {
        const int steps = 1 << below(4);
        for (int s = 0; s < steps; ++s) once(d);
        if (d.size() > maxLen) d.resize(maxLen);
    }

    void once(std::vector<uint8_t>& d) {
        static const int64_t interesting[] = {0, 1, -1, 2, 7, 8, 15, 16, 31, 32, 63, 64, 100, 127, 128, 255, 256, 512, 1000,
                                              1024, 4096, 32767, 32768, 65535, 65536, 100000, 0x7fffffff, int64_t(0x80000000),
                                              int64_t(0xffffffff), int64_t(0x100000000), INT64_MAX, INT64_MIN};
        static const char* const numbers[] = {"0", "-1", "1", "65535", "4294967295", "4294967296", "2147483647", "-2147483648",
                                              "9223372036854775807", "1e308", "-1e308", "nan", "inf", "0.0", "1e-320",
                                              "99999999999999999999", "-0", "3.5"};
        switch (below(d.empty() ? 3 : 13)) {
        case 0:  // insert random bytes
        case 1: {
            const size_t at = below(d.size() + 1), n = 1 + below(8);
            std::vector<uint8_t> bytes(n);
            for (auto& b : bytes) b = uint8_t(random());
            d.insert(d.begin() + ptrdiff_t(at), bytes.begin(), bytes.end());
            break;
        }
        case 2: {  // insert a dictionary token, or a piece of another input
            const size_t at = below(d.size() + 1);
            if (!dictionary.empty() && below(2)) {
                const std::string& t = dictionary[below(dictionary.size())];
                d.insert(d.begin() + ptrdiff_t(at), t.begin(), t.end());
            } else if (corpus && !corpus->empty()) {
                const auto& other = (*corpus)[below(corpus->size())];
                if (other.empty()) break;
                const size_t from = below(other.size()), n = 1 + below(std::min<size_t>(other.size() - from, 64));
                d.insert(d.begin() + ptrdiff_t(at), other.begin() + ptrdiff_t(from), other.begin() + ptrdiff_t(from + n));
            }
            break;
        }
        case 3: d[below(d.size())] ^= uint8_t(1u << below(8)); break;
        case 4: d[below(d.size())] = uint8_t(random()); break;
        case 5: {  // erase a run
            const size_t at = below(d.size()), n = 1 + below(std::min<size_t>(d.size() - at, 16));
            d.erase(d.begin() + ptrdiff_t(at), d.begin() + ptrdiff_t(at + n));
            break;
        }
        case 6: {  // copy a run over another place
            const size_t from = below(d.size()), to = below(d.size());
            const size_t n = 1 + below(std::min(d.size() - from, d.size() - to));
            std::memmove(&d[to], &d[from], n);
            break;
        }
        case 7: {  // duplicate a run
            const size_t from = below(d.size()), n = 1 + below(std::min<size_t>(d.size() - from, 32));
            std::vector<uint8_t> run(d.begin() + ptrdiff_t(from), d.begin() + ptrdiff_t(from + n));
            d.insert(d.begin() + ptrdiff_t(below(d.size() + 1)), run.begin(), run.end());
            break;
        }
        case 8:  // an interesting integer, 1, 2, 4 or 8 bytes, either byte order
        case 9: {
            const size_t width = size_t(1) << below(4);
            if (d.size() < width) break;
            const size_t at = below(d.size() - width + 1);
            uint64_t v = uint64_t(interesting[below(sizeof interesting / sizeof *interesting)]);
            if (below(4) == 0) v += uint64_t(int64_t(below(33)) - 16);
            const bool big = below(2);
            for (size_t i = 0; i < width; ++i) d[at + (big ? width - 1 - i : i)] = uint8_t(v >> (8 * i));
            break;
        }
        case 10:
        case 11: {  // a number written in text replaced by another
            std::vector<size_t> starts;
            for (size_t i = 0; i < d.size(); ++i)
                if (std::isdigit(d[i]) && (i == 0 || !std::isdigit(d[i - 1]))) starts.push_back(i);
            if (starts.empty()) {
                d[below(d.size())] = uint8_t('0' + below(10));
                break;
            }
            const size_t at = starts[below(starts.size())];
            size_t end = at;
            while (end < d.size() && (std::isdigit(d[end]) || d[end] == '.')) ++end;
            std::string with;
            if (below(2)) {
                with = numbers[below(sizeof numbers / sizeof *numbers)];
            } else {
                // (in unsigned arithmetic, which wraps, as the number written may be any)
                const uint64_t v = uint64_t(std::atoll(std::string(d.begin() + ptrdiff_t(at), d.begin() + ptrdiff_t(end)).c_str()));
                with = std::to_string(int64_t(below(2) ? v * (1 + below(1000)) : v + below(5) - 2));
            }
            d.erase(d.begin() + ptrdiff_t(at), d.begin() + ptrdiff_t(end));
            d.insert(d.begin() + ptrdiff_t(at), with.begin(), with.end());
            break;
        }
        default: {  // cross over with another input: this one's start, the other's end
            if (!corpus || corpus->empty()) break;
            const auto& other = (*corpus)[below(corpus->size())];
            const size_t keep = below(d.size() + 1), from = below(other.size() + 1);
            d.resize(keep);
            d.insert(d.end(), other.begin() + ptrdiff_t(from), other.end());
            break;
        }
        }
    }
};

long option(const std::string& arg, const char* name, long fallback) {
    const std::string prefix = std::string("-") + name + "=";
    return arg.rfind(prefix, 0) == 0 ? std::atol(arg.c_str() + prefix.size()) : fallback;
}

}  // namespace

int main(int argc, char** argv) {
    long runs = -1, maxTime = 0, seed = 0, maxLen = 0;
    std::string dict;
    std::vector<std::string> inputs;
    bool fuzzing = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a.size() > 1 && a[0] == '-' && a.find('=') != std::string::npos) {
            runs = option(a, "runs", runs);
            maxTime = option(a, "max_total_time", maxTime);
            seed = option(a, "seed", seed);
            timeoutSeconds = int(option(a, "timeout", timeoutSeconds));
            maxLen = option(a, "max_len", maxLen);
            if (a.rfind("-artifact_prefix=", 0) == 0) artifactPrefix = a.substr(17);
            if (a.rfind("-dict=", 0) == 0) dict = a.substr(6);
            if (a.rfind("-runs=", 0) == 0 || a.rfind("-max_total_time=", 0) == 0) fuzzing = true;
        } else if (a.size() > 1 && a[0] == '-') {
            std::fprintf(stderr, "%s: unknown option %s\n", argv[0], a.c_str());
            return 1;
        } else {
            inputs.push_back(a);
        }
    }
    if (seed == 0) seed = long(std::chrono::steady_clock::now().time_since_epoch().count() & 0x7fffffff);
    LLVMFuzzerInitialize(&argc, &argv);
    if (__sanitizer_set_death_callback) __sanitizer_set_death_callback(onDeath);
    signal(SIGALRM, onAlarm);

    bool anyFolder = false;
    for (const std::string& in : inputs) anyFolder = anyFolder || std::filesystem::is_directory(in);
    if (!anyFolder && !fuzzing) {
        // Each file run once, as libFuzzer reproduces a find.
        for (const std::string& in : inputs) {
            const std::vector<uint8_t> d = readFile(in);
            std::fprintf(stderr, "Running: %s\n", in.c_str());
            const auto t0 = std::chrono::steady_clock::now();
            runOne(d.data(), d.size());
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            std::fprintf(stderr, "Executed %s in %lld ms\n", in.c_str(), (long long)ms);
        }
        return 0;
    }

    std::vector<std::vector<uint8_t>> corpus;
    std::string outFolder;
    size_t longest = 0;
    for (const std::string& in : inputs) {
        std::vector<std::filesystem::path> files;
        if (std::filesystem::is_directory(in)) {
            if (outFolder.empty()) outFolder = in;
            for (const auto& e : std::filesystem::recursive_directory_iterator(in))
                if (e.is_regular_file()) files.push_back(e.path());
            std::sort(files.begin(), files.end());
        } else {
            files.push_back(in);
        }
        for (const auto& f : files) {
            corpus.push_back(readFile(f));
            longest = std::max(longest, corpus.back().size());
        }
    }
    Mutator m;
    m.random.seed(uint64_t(seed));
    m.maxLen = maxLen > 0 ? size_t(maxLen) : std::max<size_t>(4096, std::min<size_t>(longest, 1 << 20));
    if (!dict.empty()) m.dictionary = readDictionary(dict);
    std::fprintf(stderr, "INFO: Seed: %ld\nINFO: %zu inputs, the longest %zu bytes; -max_len %zu\n", seed, corpus.size(), longest, m.maxLen);

    const auto start = std::chrono::steady_clock::now();
    auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
    // Every input once; those adding nothing are kept too (they are the seeds), while new ones made below are kept only
    // when they add coverage.
    std::vector<std::vector<uint8_t>> kept;
    size_t edges = 0;
    long done = 0;
    for (const auto& d : corpus) {
        runOne(d.data(), d.size());
        newCoverage(edges);
        kept.push_back(d);
        ++done;
    }
    std::fprintf(stderr, "#%ld INITED cov: %zu corp: %zu%s\n", done, edges, kept.size(),
                 counted ? "" : " (no coverage: the engine was built without -fsanitize-coverage=trace-pc)");
    if (kept.empty()) kept.push_back({});
    m.corpus = &kept;
    double lastReport = 0;
    while ((runs < 0 || done < runs) && (maxTime <= 0 || elapsed() < double(maxTime))) {
        if (runs < 0 && maxTime <= 0) break;
        std::vector<uint8_t> d = kept[m.below(kept.size())];
        m.mutate(d);
        runOne(d.data(), d.size());
        ++done;
        if (newCoverage(edges)) {
            kept.push_back(d);
            if (!outFolder.empty()) {
                char name[32];
                std::snprintf(name, sizeof name, "%016" PRIx64, hashOf(d.data(), d.size()));
                writeRaw((std::filesystem::path(outFolder) / name).c_str(), d.data(), d.size());
            }
            std::fprintf(stderr, "#%ld NEW cov: %zu corp: %zu len: %zu\n", done, edges, kept.size(), d.size());
        }
        if (elapsed() - lastReport > 30) {
            lastReport = elapsed();
            std::fprintf(stderr, "#%ld pulse cov: %zu corp: %zu exec/s: %.0f\n", done, edges, kept.size(), done / std::max(1.0, elapsed()));
        }
    }
    std::fprintf(stderr, "Done %ld runs in %.0f s; cov: %zu corp: %zu\n", done, elapsed(), edges, kept.size());
    return 0;
}
