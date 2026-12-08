// Montage — what Simple mode's background analysis has found in a media file, kept with the project so that each file
// is analysed once: where its shots change, how loud and how lively each half second is, and a music file's beats and
// bars. The analyses that need a model keep their results where they always have (MediaItem's transcript, shots and
// visual index); this notes that they were made, so that a file with nothing to find (no speech, say) is not analysed
// again when the project is opened later.
//
// Which analyses are ready for a project is asked here (analysisReadiness): the ideas Simple mode offers use only what
// is ready, so those that need no model show first and the rest appear as analysis finishes.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "Model.h"

namespace montage {

enum class AnalysisKind {
    SceneCuts,   // where a new shot starts (videos)
    Liveliness,  // sound above its usual level and movement in the picture, each half second (videos)
    Beats,       // beats and bars (sound-only files: the user's music)
    Transcript,  // what is said (files with sound; needs the speech model)
    Shots,       // a sentence describing each shot (videos; needs the picture description model)
    Visual,      // the visual search index (videos; needs the visual search model)
};
inline constexpr AnalysisKind kAllAnalyses[] = {AnalysisKind::SceneCuts, AnalysisKind::Liveliness, AnalysisKind::Beats,
                                                AnalysisKind::Transcript, AnalysisKind::Shots,     AnalysisKind::Visual};

// The analysis's name as the project file and the job store keep it: "cuts", "liveliness", "beats", "transcript",
// "shots", "visual".
const char* analysisName(AnalysisKind k);
bool analysisFromName(const std::string& name, AnalysisKind* out);
// Whether it needs a downloaded model (the transcript, shot descriptions and the visual index).
bool analysisNeedsModel(AnalysisKind k);

// The seconds each liveliness score covers (render/Highlights.h's kHighlightStep).
inline constexpr double kAnalysisStep = 0.5;

struct StoredAnalysis {
    // The analyses made (analysisName), each once for the file; one that found nothing is still made.
    std::vector<std::string> done;
    // Analyses that could not be made, with why (not tried again by themselves).
    std::map<std::string, std::string> failed;
    std::vector<double> cuts;      // seconds where a new shot starts, in order
    std::vector<double> loudness;  // each kAnalysisStep: how far above its usual level the sound is, 0..1
    std::vector<double> movement;  // each kAnalysisStep: how much moves in the picture, 0..1
    double lufs = 0;               // integrated loudness (BS.1770), LUFS; 0 = not measured (or silent)
    // A music file's beat grid (media/Beats.h BeatGrid): beats per minute, the beats and the first beat of each bar.
    double tempo = 0;
    std::vector<double> beats, downbeats;
    int beatsPerBar = 4;
    double beatsDuration = 0;  // of the audio listened to, seconds

    bool has(AnalysisKind k) const;
    bool tried(AnalysisKind k) const;  // made, or failed
    void markDone(AnalysisKind k);
    void markFailed(AnalysisKind k, const std::string& why);
    bool operator==(const StoredAnalysis&) const = default;
};

// How lively each kAnalysisStep is, as render/Highlights scores it with no look asked for: sound and movement added
// (each weighted) and smoothed over a second either side. Empty when liveliness was not analysed.
std::vector<double> livelinessCurve(const StoredAnalysis& a, double soundWeight = 1, double motionWeight = 1);
// The smoothing alone (a stretch, not a spike), as Highlights applies it to its scores.
std::vector<double> smoothLiveliness(const std::vector<double>& score);

std::string storedAnalysisToJson(const StoredAnalysis& a);
bool storedAnalysisFromJson(const std::string& json, StoredAnalysis& out);

// Whether the analysis means anything for the item: cuts, liveliness, shots and the visual index for videos; beats for
// sound-only files; the transcript for anything with sound. Nested sequences and stills have none.
bool analysisApplies(const MediaItem& m, AnalysisKind k);
// Whether it has been made for the item (its result is in the project, or it was made and found nothing).
bool analysisDone(const MediaItem& m, AnalysisKind k);
// Whether it was tried and could not be made.
bool analysisFailed(const MediaItem& m, AnalysisKind k);

struct AnalysisReadiness {
    int done = 0;    // items it has been made for
    int failed = 0;  // items it could not be made for
    int total = 0;   // items it applies to
    // Made for every item it applies to (and there is at least one).
    bool ready() const { return total > 0 && done == total; }
    // Made for some (ideas may use those already).
    bool any() const { return done > 0; }
};
// Over `media` (empty: every item of the project).
AnalysisReadiness analysisReadiness(const Project& p, AnalysisKind k, const std::vector<Id>& media = {});
// The analyses the item still needs (that apply, are not made and have not failed), in the order they run.
std::vector<AnalysisKind> analysesWanted(const MediaItem& m, bool withModels);

// What is still true of a file once part of it, from `shift` seconds for `span` seconds, is copied into a new one (the
// Project Manager's trimmed copies): shot changes and beats moved to the new file's time and those outside left out;
// liveliness and loudness kept only when the whole file is copied with its sound as it was (else they are made again);
// the visual index, which the copy drops, noted as not made. Null when nothing is left.
std::shared_ptr<const StoredAnalysis> storedAnalysisForPart(const StoredAnalysis& a, double shift, double span, bool sameSound);
// The same footage found again (a strict relink): what could not be analysed is tried again, and liveliness that an
// unreadable file left as nothing but zeros (before Montage noticed) is made again. Null when nothing is left.
std::shared_ptr<const StoredAnalysis> storedAnalysisRelinked(const StoredAnalysis& a);

}  // namespace montage
