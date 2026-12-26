// Montage — project and sequence templates: ordinary starting points for a new project or sequence, the user's own
// (saved from a project or one of its sequences) and a few Montage ships. A template keeps settings, sequences with
// their tracks, buses, track effects and titles, bins, smart bins, the project's presets and word lists, and an export
// preset to start from. It holds no media and no clips that play media: never a slot to fill.
//
// The user's templates are files (".montage-template", JSON: {"montage-template": 1, "kind", "name", "description",
// "exportPreset", "project": the project as its file holds it}) in the templates folder, a setting on the Libraries
// page of the Preferences. Project files are not changed by any of this.
#pragma once

#include <QString>
#include <vector>

#include "Model.h"

namespace montage::templates {

enum class Kind { Project, Sequence };

struct Template {
    QString name, description;  // a shipped template's in English (shown translated under "montage::Templates")
    Kind kind = Kind::Project;
    bool shipped = false;
    QString file;          // the user's own: its file
    QString exportPreset;  // an export preset's name to start the project's exports from ("" none)
    bool newer = false;    // a newer Montage saved it: listed (userTemplates), with no project, as this one cannot use it
    // What it starts from: a whole project (its active sequence the one a new sequence is made from), or for a
    // sequence template a project holding that sequence (and those it nests).
    Project project;
};

// What a template keeps of a project: media and every clip, take and lane that plays media taken out (a nested
// sequence kept, with its item in the bin), and what belongs to the footage alone (people found, a screenplay's
// lined takes, watch folders, the merge base) left behind. Generated clips (titles, mattes, shapes) stay.
Project stripped(const Project& p);
Template fromProject(const Project& p, const QString& name, const QString& description = {});
// One sequence (with the sequences it nests), new ids throughout.
Template fromSequence(const Project& p, Id sequence, const QString& name, const QString& description = {});

// The templates Montage ships (a few common shapes of project), made here rather than read from files.
const std::vector<Template>& shipped();

// The folder the user's templates are kept in: the setting, else "Project Templates" in Montage's data folder.
QString userFolder();
// The user's templates in `folder` (by name); a file that is not one is passed over.
std::vector<Template> userTemplates(const QString& folder = userFolder());
// Shipped first, then the user's.
std::vector<Template> all(const QString& folder = userFolder());

// Written to the folder under its name (a name already there is replaced); the file's path in `path`.
bool save(const Template& t, const QString& folder, QString* path = nullptr, QString* error = nullptr);
// (One a newer Montage saved is not read: false, with `out` its name, description and file, and `newer` set.)
bool read(const QString& path, Template& out, QString* error = nullptr);
bool remove(const Template& t, QString* error = nullptr);  // only a user's own

// A new, unsaved project from the template ("Untitled", its active sequence first in the bin).
Project newProject(const Template& t);
// The template's active sequence (and those it nests) added to `into`, new ids throughout; the new sequence's id
// (0 when the template has none).
Id addSequence(Project& into, const Template& t);

}  // namespace montage::templates
