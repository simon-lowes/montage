#include "SimpleExport.h"

#include <QDir>
#include <QString>
#include <algorithm>
#include <cmath>

namespace montage {

std::string exportShapeName(ExportShape shape) {
    switch (shape) {
    case ExportShape::Phone: return "Phone";
    case ExportShape::Widescreen: return "Widescreen";
    case ExportShape::Square: return "Square";
    }
    return {};
}

VersionShape exportShapeOf(ExportShape shape) {
    switch (shape) {
    case ExportShape::Phone: return {9, 16, "9x16"};
    case ExportShape::Square: return {1, 1, "1x1"};
    case ExportShape::Widescreen: break;
    }
    return {16, 9, "16x9"};
}

void simpleExportSize(int width, int height, int& outWidth, int& outHeight) {
    width = std::max(2, width), height = std::max(2, height);
    const int longSide = std::max(width, height), shortSide = std::min(width, height);
    const double scale = std::min({1.0, double(kSimpleExportLongSide) / longSide, double(kSimpleExportShortSide) / shortSide});
    auto even = [](double v) { return std::max(2, int(std::lround(v / 2)) * 2); };
    outWidth = even(width * scale);
    outHeight = even(height * scale);
}

ExportSettings simpleExportSettings(const Sequence& version, const std::string& path) {
    const ExportPreset* web = findExportPreset("H.264 - YouTube / Vimeo");
    ExportSettings st = web ? web->settings : ExportSettings{};
    st.path = path;
    simpleExportSize(version.width, version.height, st.width, st.height);
    st.audioCodec = "aac";
    st.loudnessTarget = kSimpleExportLoudness;
    return st;
}

std::string simpleExportPath(const std::string& folder, const Sequence& cut, ExportShape shape) {
    QString name = QString::fromStdString(cut.name + " - " + exportShapeName(shape));
    for (QChar& c : name)
        if (QStringLiteral("\\/:*?\"<>|").contains(c) || c.unicode() < 32) c = '-';
    return QDir(QString::fromStdString(folder)).filePath(name + QStringLiteral(".mp4")).toStdString();
}

bool prepareSimpleExport(Project& work, Id cut, ExportShape shape, Id& version, const std::function<void(double)>& progress,
                         const std::atomic<bool>* cancel, std::string* error) {
    version = 0;
    std::vector<Id> made;
    if (!makeVersionSequences(work, cut, {exportShapeOf(shape)}, made, 1, progress, cancel, error) || made.size() != 1) return false;
    version = made[0];
    return true;
}

bool simpleExport(const Project& p, Id cut, ExportShape shape, const std::string& path, const std::function<void(double)>& progress,
                  const std::atomic<bool>* cancel, std::string* error) {
    const Sequence* source = p.findSequence(cut);
    if (!source || source->duration() == 0) {
        if (error) *error = "There is nothing in the cut to export";
        return false;
    }
    // The reframing reads every shot, so it takes about as long as the render when there is any.
    const VersionShape v = exportShapeOf(shape);
    const bool reframes = v.aspectW * source->height != v.aspectH * source->width;
    const double split = reframes ? 0.5 : 0.0;
    Project work = p;
    Id version = 0;
    if (!prepareSimpleExport(work, cut, shape, version, [&](double f) { if (progress) progress(f * split); }, cancel, error)) return false;
    const Sequence* s = work.findSequence(version);
    if (!s) {
        if (error) *error = "The cut could not be reframed";
        return false;
    }
    const ExportSettings st = simpleExportSettings(*s, path);
    return exportSequence(work, *s, st, [&](double f, FrameTime) { if (progress) progress(split + f * (1 - split)); }, cancel, error);
}

}  // namespace montage
