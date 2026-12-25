// Montage — project files from other builds of Montage. Every project file says how much it may hold: its format
// version and its level, the phase of Montage's development whose builds first wrote all of it. A build reads any
// project of its own level or earlier as it was meant. A file of a higher version or level comes from a newer Montage:
// it is read (what this build knows of it opens and plays), but it is not this build's to write over, since what it
// does not know would be left out; saveProject refuses to replace one, and the editor opens it read-only, saying what
// would be lost.
//
// Raise kProjectLevel in a phase whose projects hold something an earlier build would drop: a key of the file, a key of a
// media path's interpretation, an effect or a setting of one. tests/data/project-keys.txt lists them all with the level
// each came with, and test_core's projectKeysHaveTheirLevel fails on one that is not in it.
#pragma once

#include <string>
#include <vector>

namespace montage {

constexpr int kProjectLevel = 27;
// Whether a project of this format version and level comes from a newer Montage than this build.
bool projectLevelIsNewer(int version, int level);
// What a reader that refuses one says (core/ProjectIO.h, NewerProject).
extern const char* const kNewerProjectError;

struct ProjectOrigin {
    bool project = false;    // the text is a Montage project at all
    int version = 0;         // its format version
    int level = 0;           // its level (0: written before levels were, which this build reads as meant)
    bool newer = false;      // a newer Montage wrote it
    // What this build would leave out of it (only worked out for a newer one): each as where it is and its name, as
    // "clips › depthLayers" (the object it is in, as the file names it, and the key), one for each kind.
    std::vector<std::string> unknown;
};

// From a project file's text. `projectPath` as for projectFromJson (media paths beside the project).
ProjectOrigin projectOrigin(const std::string& json, const std::string& projectPath = {});
// The same of a file (one that cannot be read, or is not a project: not newer).
ProjectOrigin projectFileOrigin(const std::string& path);
// What would be left out of a newer project, as a list for a message: "a, b, c and 4 more", "" when nothing is known.
std::string unknownText(const ProjectOrigin& origin, size_t most = 5);
// From a file, read only as far as needed to know whether a newer Montage wrote it; false for one that is not there or
// is not a project.
bool projectFileIsNewer(const std::string& path);

}  // namespace montage
