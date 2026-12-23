#include "Sofa.h"

#include <QFile>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <mutex>
#include <system_error>
#include <thread>

#include "core/Zip.h"

#ifdef MONTAGE_WITH_MYSOFA
#include <mysofa.h>
#endif

namespace montage {

bool sofaSupported() {
#ifdef MONTAGE_WITH_MYSOFA
    return true;
#else
    return false;
#endif
}

#ifdef MONTAGE_WITH_MYSOFA
namespace {

// A zip's SOFA file: the only one, or the one at the rate wanted ("44k", "48k", "96k" in its name), else the 48 kHz one.
bool sofaFromZip(const std::string& path, double sampleRate, std::string& out, std::string* error) {
    ZipReader zip;
    if (!zip.openFile(path)) {
        if (error) *error = "Not a zip archive";
        return false;
    }
    const std::string want = std::to_string(int(std::lround(sampleRate / 1000 - 0.05))) + "k";  // 44100 -> "44k"
    const ZipReader::Entry* pick = nullptr;
    int best = -1;
    for (const auto& e : zip.entries()) {
        std::string name = e.name;
        for (char& c : name) c = char(std::tolower(static_cast<unsigned char>(c)));
        if (name.size() < 5 || name.compare(name.size() - 5, 5, ".sofa") != 0) continue;
        const int score = name.find(want) != std::string::npos ? 2 : name.find("48k") != std::string::npos ? 1 : 0;
        if (score > best) best = score, pick = &e;
    }
    if (!pick) {
        if (error) *error = "The archive holds no SOFA file";
        return false;
    }
    return zip.read(*pick, out, error);
}

}  // namespace
#endif

std::shared_ptr<const Hrirs> readSofa(const std::string& path, double sampleRate, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return std::shared_ptr<const Hrirs>();
    };
#ifndef MONTAGE_WITH_MYSOFA
    (void)path, (void)sampleRate;
    return fail("This build of Montage cannot read SOFA files (it was built without libmysofa)");
#else
    std::string bytes;
    std::string lower = path;
    for (char& c : lower) c = char(std::tolower(static_cast<unsigned char>(c)));
    if (lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".zip") == 0) {
        std::string why;
        if (!sofaFromZip(path, sampleRate > 0 ? sampleRate : 48000, bytes, &why)) return fail(why);
    } else {
        QFile f(QString::fromStdString(path));
        if (!f.open(QIODevice::ReadOnly)) return fail("Cannot open " + path);
        bytes = f.readAll().toStdString();
    }
    int err = 0;
    MYSOFA_HRTF* h = mysofa_load_data(bytes.data(), bytes.size(), &err);
    if (!h) return fail("Not a SOFA file libmysofa can read (error " + std::to_string(err) + ")");
    struct Free {
        MYSOFA_HRTF* h;
        ~Free() { mysofa_free(h); }
    } guard{h};
    if ((err = mysofa_check(h)) != MYSOFA_OK)
        return fail("Not head-related impulse responses (SimpleFreeFieldHRIR) libmysofa accepts (error " + std::to_string(err) + ")");
    if (h->R != 2 || h->M < 1 || h->N < 1) return fail("Not two ears' impulse responses");
    const double sr = std::isfinite(sampleRate) && sampleRate > 0 ? std::clamp(sampleRate, 8000.0, 384000.0) : 48000.0;
    if (!h->DataSamplingRate.values || h->DataSamplingRate.elements < 1 || !std::isfinite(h->DataSamplingRate.values[0]) ||
        std::fabs(h->DataSamplingRate.values[0] - sr) > 0.5)
        if ((err = mysofa_resample(h, float(sr))) != MYSOFA_OK) return fail("Cannot resample the responses (error " + std::to_string(err) + ")");
    if (h->R != 2 || h->M < 1 || h->N < 1) return fail("Not two ears' impulse responses");
    constexpr uint32_t kMaxSofaMeasurements = uint32_t(1) << 20;
    constexpr uint32_t kMaxSofaSamples = uint32_t(1) << 20;
    if (h->M > kMaxSofaMeasurements || h->N > kMaxSofaSamples) return fail("SOFA dimensions are larger than Montage can read");
    const size_t M = size_t(h->M), N = size_t(h->N);
    if (!h->SourcePosition.values || size_t(h->SourcePosition.elements) < M * 3) return fail("SOFA source positions are truncated");
    if (!h->DataIR.values || size_t(h->DataIR.elements) < M * 2 * N) return fail("SOFA impulse responses are truncated");
    // As mysofa_open does: the level that of the front, and the positions as unit vectors (X ahead, Y left, Z up).
    mysofa_loudness(h);
    mysofa_tocartesian(h);
    auto out = std::make_shared<Hrirs>();
    const char* title = mysofa_getAttribute(h->attributes, const_cast<char*>("Title"));
    const char* listener = mysofa_getAttribute(h->attributes, const_cast<char*>("ListenerShortName"));
    out->name = title && *title ? title : listener && *listener ? listener : "SOFA";
    out->sampleRate = sr;
    const size_t cap = std::max<size_t>(1, size_t(std::lround(512.0 * sr / 48000.0)));
    // Delays (one per ear, or per measurement and ear) become leading zeros.
    auto delayOf = [&](size_t m, size_t ear) -> float {
        if (!h->DataDelay.values || ear >= 2) return 0.0f;
        const size_t elems = size_t(h->DataDelay.elements);
        if (elems == 2) return h->DataDelay.values[ear];
        if (elems == M * 2 && m < M) return h->DataDelay.values[m * 2 + ear];
        return 0.0f;
    };
    auto delaySamples = [&](size_t m, size_t ear) -> size_t {
        const float d = delayOf(m, ear);
        if (!std::isfinite(d) || d <= 0.0f) return 0;
        if (double(d) >= double(cap)) return cap;
        return std::min<size_t>(cap, size_t(std::llround(double(d))));
    };
    size_t lead = 0;
    for (size_t m = 0; m < M; ++m)
        for (size_t e = 0; e < 2; ++e) lead = std::max(lead, delaySamples(m, e));
    const size_t outLen = N >= cap || lead >= cap - N ? cap : N + lead;
    out->length = int(outLen);
    for (const auto& d : binauralDirections()) {
        const double az = -d[0] * M_PI / 180, el = d[1] * M_PI / 180;
        const double want[3] = {std::cos(az) * std::cos(el), std::sin(az) * std::cos(el), std::sin(el)};
        size_t best = 0;
        double bestDot = -2;
        for (size_t m = 0; m < M; ++m) {
            const float* p = &h->SourcePosition.values[m * 3];
            const double len = std::sqrt(double(p[0]) * p[0] + double(p[1]) * p[1] + double(p[2]) * p[2]);
            if (!std::isfinite(len) || len <= 0) continue;
            const double dot = (p[0] * want[0] + p[1] * want[1] + p[2] * want[2]) / len;
            if (dot > bestDot) bestDot = dot, best = m;
        }
        out->directions.push_back(d);
        for (size_t e = 0; e < 2; ++e) {
            std::vector<float>& ir = e == 0 ? out->left : out->right;
            const size_t at = ir.size();
            ir.resize(at + outLen, 0.0f);
            const size_t shift = delaySamples(best, e);
            const float* src = &h->DataIR.values[(best * 2 + e) * N];
            const size_t count = shift < outLen ? std::min(N, outLen - shift) : 0;
            for (size_t i = 0; i < count; ++i) ir[at + shift + i] = src[i];
            // Cut short: the last 32 taps faded out.
            if (shift > outLen || N > outLen - shift) {
                const size_t fade = std::min<size_t>(32, outLen);
                for (size_t i = 0; i < fade; ++i) ir[at + (outLen - 1 - i)] *= float(i) / 32;
            }
        }
    }
    return out;
#endif
}

const ModelPack& sadieKu100Pack() {
    static const ModelPack pack = [] {
        ModelPack p;
        p.id = "sadie-ku100";
        p.title = "KU100 head-related impulse responses";
        p.directoryEnv = "MONTAGE_HRTF_DIR";
        p.urlEnv = "MONTAGE_HRTF_URL";
        p.files.push_back({"D1_HRIR_SOFA.zip", "https://zenodo.org/records/12092466/files/D1_HRIR_SOFA.zip?download=1",
                           "366321fa78f211bacc0ec6bea96701625b196a5db54ec16748b0eab0b9705f75", 38151804});
        return p;
    }();
    return pack;
}

namespace {

struct Loaded {
    std::shared_ptr<const Hrirs> hrirs;
    std::string error;
    bool done = false;  // false while being read in the background
};
// The choice and what has been read for it, by rate. Made once and never destroyed, so a background read still
// running as the program exits finds it there.
struct HrtfState {
    std::mutex m;
    std::string choice;
    std::atomic<uint64_t> generation{1};
    std::map<double, Loaded> cache;
};
HrtfState& hrtf() {
    static HrtfState* s = new HrtfState;
    return *s;
}

std::shared_ptr<const Hrirs> loadHrtf(const std::string& choice, double sampleRate, std::string& why) {
    if (choice == "ku100") {
        const ModelPack& pack = sadieKu100Pack();
        if (!pack.installed()) {
            why = "SADIE II's KU100 responses are not downloaded";
            return nullptr;
        }
        return readSofa(pack.path(pack.files.front()), sampleRate, &why);
    }
    return readSofa(choice, sampleRate, &why);
}

}  // namespace

void setBinauralHrtf(const std::string& choice) {
    HrtfState& st = hrtf();
    std::lock_guard lock(st.m);
    if (choice == st.choice) return;
    st.choice = choice;
    st.cache.clear();
    ++st.generation;
}

std::string binauralHrtf() {
    HrtfState& st = hrtf();
    std::lock_guard lock(st.m);
    return st.choice;
}

uint64_t binauralHrtfGeneration() { return hrtf().generation.load(); }

std::shared_ptr<const Hrirs> binauralHrirs(double sampleRate, bool wait, std::string* error) {
    HrtfState& st = hrtf();
    std::unique_lock lock(st.m);
    if (st.choice.empty()) return nullptr;
    const std::string choice = st.choice;
    if (auto it = st.cache.find(sampleRate); it != st.cache.end() && (it->second.done || !wait)) {
        if (error) *error = it->second.error;
        return it->second.hrirs;
    }
    if (!wait) {
        // Read in the background (a measured set takes a moment); the spherical head meanwhile, and renderers made
        // again (a new generation) once it is in.
        st.cache[sampleRate] = Loaded{};
        try {
            std::thread([choice, sampleRate] {
                std::string why;
                auto h = loadHrtf(choice, sampleRate, why);
                HrtfState& st = hrtf();
                std::lock_guard lock(st.m);
                if (choice != st.choice) return;
                st.cache[sampleRate] = Loaded{h, why, true};
                ++st.generation;
            }).detach();
        } catch (const std::system_error&) {
            st.cache[sampleRate] = Loaded{nullptr, "Cannot start reading the responses", true};
        }
        return nullptr;
    }
    lock.unlock();
    std::string why;
    auto h = loadHrtf(choice, sampleRate, why);
    lock.lock();
    if (choice == st.choice && !st.cache[sampleRate].done) {
        st.cache[sampleRate] = Loaded{h, why, true};
        ++st.generation;  // (renderers made while it was read in the background)
    }
    if (error) *error = why;
    return h;
}

}  // namespace montage
