// C++ checks for the WebAssembly engine build, run under Node.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "Resample.h"
#include "WebMedia.h"
#include "core/IdeaGenerator.h"
#include "media/MediaReader.h"
#include "media/VisualSearch.h"

namespace {

int gPassed = 0;
int gFailed = 0;

#define CHECK(cond)                                                                           \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                       \
            ++gFailed;                                                                        \
            return;                                                                           \
        }                                                                                     \
    } while (0)

void builtinRecipesLink() {
    CHECK(!montage::ideas::builtinRecipes().empty());
    ++gPassed;
}

void visualSearchSaysNo() {
    CHECK(!montage::visualSearchAvailable());
    ++gPassed;
}

void picturesNotOpenedWithoutTheStore() {
    std::string err;
    auto pic = montage::reading::openPictures("x", &err);
    CHECK(pic == nullptr);
    CHECK(err == "Its pictures are not ready");
    ++gPassed;
}

void nearestFrameServed() {
    using namespace montage::web;
    const std::string p = "/test/nearest.mp4";
    forget(p);
    setPictureFacts(p, 1.0, 4.0, false, kFrameW, kFrameH);
    const size_t pxBytes = size_t(kFrameW) * size_t(kFrameH) * 4;
    std::vector<uint8_t> rgba(pxBytes * 3);
    for (int f = 0; f < 3; ++f) {
        const uint8_t v = uint8_t((f + 1) * 10);
        for (size_t i = 0; i < pxBytes; i += 4) {
            rgba[size_t(f) * pxBytes + i + 0] = v;
            rgba[size_t(f) * pxBytes + i + 1] = 0;
            rgba[size_t(f) * pxBytes + i + 2] = 0;
            rgba[size_t(f) * pxBytes + i + 3] = 255;
        }
    }
    addFrames(p, {0.0, 0.25, 0.5}, rgba.data(), 3);

    auto pic = montage::reading::openPictures(p);
    CHECK(pic != nullptr);
    auto a = pic->frameAt(0.3, kFrameW, kFrameH);
    CHECK(a != nullptr && a->width == kFrameW && a->height == kFrameH);
    CHECK(a->px[0] == 20 * 257);

    auto b = pic->frameAt(0.4, 32, 18);
    CHECK(b != nullptr && b->width == 32 && b->height == 18);
    CHECK(b->px[0] == 30 * 257);

    forget(p);
    ++gPassed;
}

void keepFramesEveryDrops() {
    using namespace montage::web;
    const std::string p = "/test/drop.mp4";
    forget(p);
    const size_t before = bytesHeld();
    setPictureFacts(p, 4.0, 25.0, false, kFrameW, kFrameH);
    const size_t pxBytes = size_t(kFrameW) * size_t(kFrameH) * 4;
    std::vector<double> times(100);
    std::vector<uint8_t> rgba(pxBytes * 100, 128);
    for (int i = 0; i < 100; ++i) times[size_t(i)] = double(i) / 25.0;
    addFrames(p, times, rgba.data(), 100);
    keepFramesEvery(p, 0.25);
    CHECK(bytesHeld() - before == 16 * pxBytes);
    forget(p);
    CHECK(bytesHeld() == before);
    ++gPassed;
}

void resampledSineKeepsLevel() {
    constexpr int from = 48000, to = 16000, secs = 2;
    std::vector<float> in(size_t(from) * secs * 2);
    for (int i = 0; i < from * secs; ++i) {
        const float v = float(0.5 * std::sin(2.0 * 3.14159265358979323846 * 1000.0 * i / from));
        in[size_t(i) * 2] = v;
        in[size_t(i) * 2 + 1] = v;
    }
    const std::vector<float> out = montage::web::resample(in, 2, from, to);
    const size_t outFrames = out.size() / 2;
    CHECK(std::llabs(static_cast<long long>(outFrames) - static_cast<long long>(to * secs)) <= secs);
    double sumSq = 0.0;
    const size_t skip = size_t(to) / 10;
    const size_t end = outFrames - skip;
    for (size_t i = skip; i < end; ++i) sumSq += double(out[i * 2]) * double(out[i * 2]);
    const double rms = std::sqrt(sumSq / double(end - skip));
    const double expected = 0.5 / std::sqrt(2.0);
    CHECK(std::fabs(rms - expected) / expected < 0.01);
    ++gPassed;
}

void soundBlocksCoverAll() {
    using namespace montage::web;
    const std::string p = "/test/blocks.mp4";
    forget(p);
    std::vector<float> sound(size_t(kSoundRate) * 5, 0.25f);  // 2.5 s stereo
    setSound(p, std::move(sound));
    std::vector<size_t> sizes;
    const bool ok = montage::reading::soundStereoBlocks(p, 16000, 16000, [&](const std::vector<float>& b) {
        sizes.push_back(b.size());
        return true;
    });
    CHECK(ok);
    CHECK(sizes.size() == 3 && sizes[0] == 32000 && sizes[1] == 32000 && sizes[2] == 16000);
    forget(p);
    ++gPassed;
}

}  // namespace

int main() {
    builtinRecipesLink();
    visualSearchSaysNo();
    picturesNotOpenedWithoutTheStore();
    nearestFrameServed();
    keepFramesEveryDrops();
    resampledSineKeepsLevel();
    soundBlocksCoverAll();
    std::printf("%d passed, %d failed\n", gPassed, gFailed);
    return gFailed == 0 ? 0 : 1;
}
