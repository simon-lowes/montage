// Montage — one-button export, for Simple mode: the cut as a file for a phone (vertical, 9:16), a wide screen (16:9)
// or a square frame (1:1), at a sensible quality with its loudness levelled. Built on Export Versions
// (render/Versions.h): the shape is made by a copy of the cut reframed round each shot's subject (Auto Reframe), and
// the file by the same exporter as every export. The project the editor has is not changed: the reframed copy lives
// only in the project handed to the render. Full mode's Export dialog and its remembered settings are not touched.
#pragma once

#include <atomic>
#include <functional>
#include <string>

#include "core/Model.h"
#include "render/Exporter.h"
#include "render/Versions.h"

namespace montage {

enum class ExportShape { Phone, Widescreen, Square };

// "Phone", "Widescreen", "Square".
std::string exportShapeName(ExportShape shape);
// 9:16, 16:9, 1:1.
VersionShape exportShapeOf(ExportShape shape);

// The loudness every one-button export is levelled to (integrated, LUFS), as streaming and social sites play.
constexpr double kSimpleExportLoudness = -14;
// The largest frame: the longer side at most this, the shorter at most kSimpleExportShortSide.
constexpr int kSimpleExportLongSide = 1920;
constexpr int kSimpleExportShortSide = 1080;

// The frame size a version of `width` x `height` exports at: its own, made smaller (never larger) until it fits
// kSimpleExportLongSide x kSimpleExportShortSide, in proportion, both sides even.
void simpleExportSize(int width, int height, int& outWidth, int& outHeight);

// The settings for exporting `version` to `path`: H.264 for the web (its preset's quality) with AAC sound, at
// simpleExportSize, the loudness levelled to kSimpleExportLoudness.
ExportSettings simpleExportSettings(const Sequence& version, const std::string& path);

// "<folder>/<cut's name> - Phone.mp4" (characters a file name cannot hold replaced).
std::string simpleExportPath(const std::string& folder, const Sequence& cut, ExportShape shape);

// The sequence to render, in `work` (a copy of the project, which this may add to): the cut itself when it already
// has the shape, else a copy of it reframed to follow each shot's subject. False, with why, if the cut is empty, its
// footage cannot be read, or when cancelled.
bool prepareSimpleExport(Project& work, Id cut, ExportShape shape, Id& version, const std::function<void(double)>& progress = {},
                         const std::atomic<bool>* cancel = nullptr, std::string* error = nullptr);

// Both, then the render: the cut `cut` of `p` written to `path` in that shape. `p` is not changed. Progress runs
// 0..1 across the reframing (when there is any) and the render.
bool simpleExport(const Project& p, Id cut, ExportShape shape, const std::string& path, const std::function<void(double)>& progress = {},
                  const std::atomic<bool>* cancel = nullptr, std::string* error = nullptr);

}  // namespace montage
