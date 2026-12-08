// Montage — the sample project the first-run window opens: made on this computer the first time it is asked for,
// from Montage's own generators (gradients, shapes, particles) rendered to three short shots, a music bed it
// synthesises, and a title, cut together in a project with its bins. Nothing is downloaded and nothing large ships
// with Montage, and every part of it is Montage's own work, free to use however the user likes.
#pragma once

#include <QString>
#include <QStringList>
#include <atomic>
#include <functional>
#include <vector>

namespace montage {

// Where the sample project is made: "Sample Project" in Montage's data folder.
QString sampleProjectFolder();
// The sample project's file in `folder` ("" when it has not been made there, or a part of it is missing).
QString existingSampleProject(const QString& folder = sampleProjectFolder());

// Makes it in `folder` (its shots in "Footage", the music in "Music", the project "Sample Project.montage"), each
// part that is already there and whole left as it is; the project's path in `project`. `progress` goes from 0 to 1.
bool makeSampleProject(const QString& folder, QString* project, const std::function<void(double)>& progress = {},
                       const std::atomic<bool>* cancel = nullptr, QString* error = nullptr);

// The music bed: `seconds` of stereo (interleaved) at `rate`, the same every time (chords, a bass line and a plucked
// figure, faded in and out).
std::vector<float> sampleMusicBed(double seconds, int rate);
// Written as a 16-bit WAV file.
bool writeWav16(const QString& path, const std::vector<float>& stereo, int rate, QString* error = nullptr);

}  // namespace montage
