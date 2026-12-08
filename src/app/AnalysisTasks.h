// Montage — the analyses of media files as background tasks in the job store (DialogJobs.h): transcription, the
// visual and sound indexes, faces, shot descriptions and beats. Each runs file by file, and each file's result is kept
// as a finished part of the job, so a task cut short (Montage stopped, a crash, a kill) is taken up by the next
// Montage to start and passes over the files already analysed. Watched behind a progress dialog or left to run (Run
// in Background), it is listed in the Render Queue with its progress, can be paused and stopped there, and its results
// go into the project when it ends (transcripts, shot descriptions and beat markers as one undo step; indexes as
// project data, as before). What lives in the project is saved with it, so a file is analysed once and stays analysed
// when the project is opened again; beat grids are kept on disk by file (render/MusicEdit.h).
#pragma once

#include <QJsonObject>
#include <QString>
#include <vector>

#include "DialogJobs.h"
#include "core/Model.h"

class QWidget;

namespace montage {

class EditorState;

// The kind's name in the store.
inline constexpr const char* kMediaAnalysisKind = "media-analysis";

// The input of a task analysing `media` (ids) with `analysis` ("transcript", "visual", "sounds", "faces", "shots",
// "beats"); `options` are the analysis's own (a transcript's model, language, translate, speakers, speakerCount and
// vocabulary). A beats task given `clip` (and `everyBeat`) puts bar or beat markers on that clip of the sequence.
QJsonObject mediaAnalysisInput(const QString& analysis, const std::vector<Id>& media, const QJsonObject& options = {});

// Starts such a task and watches it behind a progress dialog titled `title` (Run in Background leaves it to run).
// Failed: the error is in the outcome; Done: its results were applied (`applied`'s "message" says what was done, and
// "errors" lists files that could not be analysed).
TaskOutcome runMediaAnalysis(EditorState* state, const QJsonObject& input, const QString& title, QWidget* parent);

void registerMediaAnalysisTaskKind();

// One file analysed as such a task analyses it (`analysis` as above), off the interface thread: its result as the
// task keeps it, or false with `error`. (Simple mode's background analysis runs the same analyses.)
// `background`: the asking task is work nobody asked for (TaskRun::background).
bool analyseMediaFile(const QString& analysis, const Project& p, const MediaItem& m, const QJsonObject& options,
                      const std::function<void(double)>& progress, const std::atomic<bool>* cancel, QJsonValue* out,
                      std::string* error, const std::atomic<bool>* paused = nullptr, bool background = false);

// The same analysis of the same file asked for by two tasks at once (two panels, Simple mode's background analysis and
// a dialog, a task taken up after a restart beside a new one, the beats of two clips of one file, a file in two
// selections): the first to ask runs `work`, and the others wait for its result and are given it, or its error. `key`
// names the analysis, the file and whatever changes what it finds. `work` reports how far it is to the function it is
// given, which passes it on to `progress`, and to that of each task waiting. Not waited for: one being stopped, or one
// paused (`paused` and `cancel` are the asking task's own); then the waiter works it out itself, unless the waiter is
// `background` work and the one paused is not. Nothing is kept once the last one has its result.
using SharedWork = std::function<bool(const std::function<void(double)>& progress, QJsonValue*, std::string*)>;
bool analyseShared(const std::string& key, const std::atomic<bool>* cancel, const std::atomic<bool>* paused, const SharedWork& work,
                   QJsonValue* out, std::string* error, const std::function<void(double)>& progress = {}, bool background = false);
// How many times analyseShared has run its `work` in this process (for tests).
int analysisWorkRuns();

}  // namespace montage
