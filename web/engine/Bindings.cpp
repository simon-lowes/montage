// Embind exports exposing montage::web::Session to JavaScript / Web Workers.
#include <emscripten/bind.h>
#include <emscripten/val.h>

#include <cstdint>
#include <string>
#include <vector>

#include "Session.h"
#include "WebMedia.h"

using emscripten::class_;
using emscripten::val;

namespace {

template <typename T>
std::vector<T> copyTypedArray(const val& arr) {
    const size_t len = arr["length"].as<size_t>();
    std::vector<T> out(len);
    if (len > 0) {
        val dst = val(emscripten::typed_memory_view(len, out.data()));
        dst.call<void>("set", arr);
    }
    return out;
}

void sessionAddFrames(montage::web::Session& self, const std::string& path, const val& timesF64, const val& rgbaU8) {
    const std::vector<double> times = copyTypedArray<double>(timesF64);
    const std::vector<uint8_t> rgba = copyTypedArray<uint8_t>(rgbaU8);
    const size_t frameBytes = size_t(montage::web::kFrameW) * size_t(montage::web::kFrameH) * 4;
    const size_t count = frameBytes > 0 ? std::min(times.size(), rgba.size() / frameBytes) : 0;
    self.addFrames(path, times, rgba.data(), count);
}

void sessionSetSound(montage::web::Session& self, const std::string& path, const val& stereoF32) {
    self.setSound(path, copyTypedArray<float>(stereoF32));
}

std::string sessionMeasureLoudness(const montage::web::Session& self, const val& stereoF32) {
    return self.measureLoudness(copyTypedArray<float>(stereoF32));
}

val sessionTitleImage(const montage::web::Session& self, double clipId, int w, int h) {
    const std::vector<uint8_t> rgba = self.titleImage(clipId, w, h, -1);
    val out = val::global("Uint8Array").new_(rgba.size());
    if (!rgba.empty()) {
        out.call<void>("set", val(emscripten::typed_memory_view(rgba.size(), rgba.data())));
    }
    return out;
}

val sessionTitleImageAt(const montage::web::Session& self, double clipId, int w, int h, double frame) {
    const std::vector<uint8_t> rgba = self.titleImage(clipId, w, h, frame);
    val out = val::global("Uint8Array").new_(rgba.size());
    if (!rgba.empty()) {
        out.call<void>("set", val(emscripten::typed_memory_view(rgba.size(), rgba.data())));
    }
    return out;
}

}  // namespace

EMSCRIPTEN_BINDINGS(montage_web_bindings) {
    class_<montage::web::Session>("Session")
        .constructor<>()
        .function("addMedia", &montage::web::Session::addMedia)
        .function("addFrames", &sessionAddFrames)
        .function("setSound", &sessionSetSound)
        .function("analyse", &montage::web::Session::analyse)
        .function("ideas", &montage::web::Session::ideas)
        .function("nextIdea", &montage::web::Session::nextIdea)
        .function("previewIdea", &montage::web::Session::previewIdea)
        .function("useIdea", &montage::web::Session::useIdea)
        .function("dismissIdea", &montage::web::Session::dismissIdea)
        .function("adjustIdea", &montage::web::Session::adjustIdea)
        .function("edit", &montage::web::Session::edit)
        .function("undo", &montage::web::Session::undo)
        .function("redo", &montage::web::Session::redo)
        .function("sequence", &montage::web::Session::sequence)
        .function("looks", &montage::web::Session::looks)
        .function("exportProject", &montage::web::Session::exportProject)
        .function("titleImage", &sessionTitleImage)
        .function("titleImageAt", &sessionTitleImageAt)
        .function("reframe", &montage::web::Session::reframe)
        .function("measureLoudness", &sessionMeasureLoudness)
        .function("preferences", &montage::web::Session::preferences)
        .function("setPreferences", &montage::web::Session::setPreferences)
        .function("forgetPreferences", &montage::web::Session::forgetPreferences)
        .function("bytesHeld", &montage::web::Session::bytesHeld);
}
