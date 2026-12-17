// Montage — comparing two saved versions of a project (File › Project History, app/ProjectHistoryDialog.h): every
// sequence in either, clip by clip (core/TimelineCompare.h: clips added, removed, trimmed, moved or changed), with
// sequences added, removed, renamed or set differently, markers added or removed, and media brought in, taken out or
// relinked. Anything else that differs (effects' presets, bins, the script...) is one line saying so.
#pragma once

#include <string>
#include <vector>

#include "Model.h"
#include "TimelineCompare.h"

namespace montage {

struct VersionDifference {
    enum Area { SequenceArea, ClipArea, MarkerArea, MediaArea, OtherArea };
    Area area = ClipArea;
    std::string change;        // "Added", "Removed", "Trimmed", "Moved", "Changed"
    Id sequence = 0;           // the sequence it is in (the newer version's; the older one's for one removed)
    std::string sequenceName;
    std::string name;          // the clip, sequence, marker or media item
    std::string track;         // "V1", "A2" (clips)
    FrameTime at = -1;         // where on the sequence (clips and markers), in its frames
    FrameTime length = 0;
    Rational fps{30, 1};       // the sequence's rate, for timecode
    std::string details;       // e.g. "in +12, out -30", "1920×1080 → 3840×2160", "relinked: a.mov → b.mov"
    Id before = 0, after = 0;  // the clip (or media item) in each version (0 where it is not in one)
};
const char* versionAreaName(VersionDifference::Area a);  // "Sequence", "Clip", "Marker", "Media", "Other"

// What changed from `older` to `newer` (two versions of one project): sequences in the newer version's order (one
// removed where it was), each with its own changes before its clips', then media. Playheads and marks are not changes.
std::vector<VersionDifference> compareProjectVersions(const Project& older, const Project& newer);

// One line for a difference ("Sequence 1 › V1 › Interview.mov: Trimmed (in +12, out -30) at 00:00:04:10").
std::string describeVersionDifference(const VersionDifference& d);

}  // namespace montage
