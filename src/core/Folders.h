// Montage — where Montage puts what it makes: new projects, and what it can make again (rendered frames, analyses,
// proxies, beats, browser graphics). Each is a setting (core/Preferences.h: projects/folder, cache/folder) the first
// run shows and Preferences can change; unset, the system's own places are used.
#pragma once

#include <QString>

namespace montage {

// Where a new project is saved first (the Save dialog's folder until a project has been saved somewhere): the chosen
// folder, else "Montage" in the user's documents folder.
QString projectsFolder();
// The folder everything Montage can make again is kept under (each kind in a folder of its own inside it): the chosen
// folder, else the system's cache folder for Montage. Read when Montage starts: a change is used from the next start.
QString cacheFolder();

}  // namespace montage
