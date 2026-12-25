// Montage — project file (.montage, JSON) reading and writing.
#pragma once

#include <functional>
#include <string>

#include "Model.h"

namespace montage {

constexpr int kProjectFormatVersion = 1;

// Serialises to a JSON document. Media paths are stored absolute and also
// relative to `projectPath`'s directory, so a project folder can be moved.
std::string projectToJson(const Project& p, const std::string& projectPath = {});
// One clip as JSON (as in project files).
std::string clipToJsonString(const Clip& c);
std::string captionTrackToJsonString(const CaptionTrack& t);
bool captionTrackFromJsonString(const std::string& json, CaptionTrack& out);
// A caption style alone (for saved looks), as in project files.
std::string captionStyleToJsonString(const CaptionStyle& st);
bool captionStyleFromJsonString(const std::string& json, CaptionStyle& out);
std::string objectMaskToJsonString(const ObjectMask& m);
bool clipFromJsonString(const std::string& json, Clip& out);
// One effect (with its parameters and keyframes) as JSON, as in project files.
std::string effectToJsonString(const Effect& e);
// A clip's compositing graph (core/CompositeGraph.h) as JSON text, as a project keeps it (a preset), and back; false
// when the text is not one.
std::string compositeGraphToJsonString(const CompositeGraph& g);
// A colour node graph (core/GradeGraph.h) as JSON, compounds' insides with it.
std::string gradeGraphToJsonString(const GradeGraph& g);
bool gradeGraphFromJsonString(const std::string& json, GradeGraph& out);
bool compositeGraphFromJsonString(const std::string& json, CompositeGraph& out);
bool effectFromJsonString(const std::string& json, Effect& out);
// A project a newer Montage saved (core/ProjectCompat.h) holds things this build would leave out, and what it then renders,
// merges or brings in is not what was made. Refuse (what everything that reads a project does unless it says otherwise)
// fails, with an error that says so; Read reads what this build knows of it, and is for a caller that tells the person.
enum class NewerProject { Refuse, Read };
bool projectFromJson(const std::string& json, Project& out, std::string* error = nullptr, const std::string& projectPath = {},
                     NewerProject newer = NewerProject::Refuse);

// Written beside the file and put in its place once it is all on the disk: a full disk, or a crash part-way, leaves the
// file as it was. `replace` is asked just before that, when given: false leaves the file as it was too (and no error).
bool saveProject(const Project& p, const std::string& path, std::string* error = nullptr, const std::function<bool()>& replace = {});
bool loadProject(const std::string& path, Project& out, std::string* error = nullptr, NewerProject newer = NewerProject::Refuse);

}  // namespace montage
