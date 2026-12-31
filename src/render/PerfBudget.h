// Montage — 4K real-time budgets as a regression gate (`montage-cli budget record|check`). A standard 4K workload (a
// clip of bars under moving grain, graded with Color Correct, a title over it) is played as the Program monitor plays it
// and rendered as an export renders it, and where each frame's time goes is measured by stage (core/StageTimes.h:
// decoding, compositing, the GPU's part, the monitor's 8-bit picture, conversion to the encoder's format, encoding,
// writing). What one computer measures is recorded as its budget, under a key made from its hardware, in a budgets file
// (several computers' in one); a later run on that computer is checked against it, and fails when the frame, or any
// stage, is slower than its budget by more than a stated margin, naming the stage.
//
// Noise: a run is measured up to `repeats` times and each stage's best (fastest) time kept, so that a stage counts as
// slow only when it is slow every time; and a stage within `floorMs` of its budget is never slow (a stage that takes
// almost nothing is all noise).
#pragma once

#include <QJsonObject>
#include <atomic>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "core/Model.h"

namespace montage::budget {

// One run of the workload: played ("playback") or rendered ("render"), on the GPU or not.
struct Run {
    std::string kind;  // "playback" or "render"
    bool gpu = false;
    int frames = 0;                       // frames timed
    double frameMs = 0;                   // wall time a frame
    double realTimeMs = 0;                // a frame's time at the workload's rate (1000 / fps)
    std::map<std::string, double> stages;  // each stage's own time a frame, ms
    std::string key() const { return kind + (gpu ? "/gpu" : "/cpu"); }
    bool realTime() const { return frameMs > 0 && frameMs <= realTimeMs; }
};

struct Budget {
    std::string machine;      // the key it is filed under (machineKey())
    std::string description;  // the computer in words (processor, cores, memory, system, GPU)
    std::string recorded;     // when (ISO 8601)
    std::string version;      // Montage's
    int width = 0, height = 0;
    double fps = 0;
    std::string source, output;  // the workload's clip codec and export codec
    bool sound = false;          // multi-cut V1 with two keyframed stereo audio tracks
    std::vector<Run> runs;
    const Run* run(const std::string& key) const;
    QJsonObject json() const;
    static std::optional<Budget> fromJson(const QJsonObject& o);
    std::string text() const;  // a table of the runs and stages
};

// This computer's key: its processor, core count, memory (GB), system and GPU device (when `gpu`), made safe as a name.
// Its description, the same in words.
std::string machineKey(bool gpu);
std::string machineDescription(bool gpu);

struct Options {
    int width = 3840, height = 2160;
    Rational fps{25, 1};
    int frames = 12;              // frames timed a run (one more is drawn first, untimed: decoders opened)
    std::string source = "h264";  // the clip's codec (render/SelfTest's ids: h264, hevc10, prores, dnxhr, av1)
    std::string output = "h264";  // the export's: "h264" (x264 veryfast), "prores" (422 HQ), "hevc10"
    bool playback = true, render = true;
    bool gpu = false;             // drawn on the GPU compositor (where it is set up)
    bool sound = false;           // split V1 every 4 frames and add two keyframed stereo audio tracks
    std::string folder;           // where the clip and the export go (empty: a folder of its own, removed after); a
                                  // clip made there already is used again
};

using Progress = std::function<void(const std::string& step, double fraction)>;

// The workload measured once on this computer. Empty runs, with `error`, on failure (no encoder for the clip, ...).
Budget measure(const Options& o, const Progress& progress = {}, const std::atomic<bool>* cancel = nullptr, std::string* error = nullptr);

// Budgets files: {"machines": {key: budget}}. The default one is in Montage's data folder ($MONTAGE_BUDGETS names
// another). record() files `b` under its machine, keeping the other computers' budgets.
std::string defaultFile();
bool record(const std::string& file, const Budget& b, std::string* error = nullptr);
std::optional<Budget> recorded(const std::string& file, const std::string& machine, std::string* error = nullptr);

struct Slow {
    std::string run;    // the run's key ("render/cpu")
    std::string stage;  // the stage ("encode"), or "frame" for the whole frame
    double ms = 0, budgetMs = 0;
    double over() const { return budgetMs > 0 ? ms / budgetMs - 1 : 0; }
};

struct Verdict {
    bool comparable = true;    // the same workload (size, rate, codecs) as the budget, and its runs
    bool passed = true;
    double margin = 0.25;
    std::vector<Slow> slow;    // every stage slower than its budget by more than the margin, the worst first
    std::string slowest;       // the worst's stage ("" none)
    std::vector<std::string> lines;  // each run and stage against its budget, in words
    std::string text() const;
};

// Measured runs (one Budget a repeat) against the recorded budget: each run's and stage's best over the repeats,
// against the budget plus `margin` (0.25: 25 % slower is allowed) and `floorMs`.
Verdict check(const Budget& budget, const std::vector<Budget>& measured, double margin = 0.25, double floorMs = 1.0);

// The workload a budget was measured with, to measure it again: its size, its rate (whole, or 24000/1001, 30000/1001
// and 60000/1001 as recorded), its clip and export, its runs and frames timed; the rest (the GPU, the folder) from `o`.
Options workloadOf(const Budget& budget, const Options& o);

// Measures up to `repeats` times (stopping once a measurement is within the budget) and checks it.
Verdict measureAndCheck(const Budget& budget, const Options& o, int repeats = 3, double margin = 0.25, const Progress& progress = {},
                        const std::atomic<bool>* cancel = nullptr, std::string* error = nullptr);

}  // namespace montage::budget
