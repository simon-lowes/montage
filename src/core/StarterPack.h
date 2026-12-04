// Montage — the starter pack: a little music, a few sound effects, titles and transitions to begin with, built in.
// The media are CC0 recordings made by people (nothing generated), each listed with where it came from, who made it,
// its licence and its SHA-256, and checked against them before it is used; the titles are Title settings and the
// transitions Montage's own transitions with a length, kept as project data. The list is src/resources/starter/
// starter.json.
#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <map>
#include <string>
#include <vector>

#include "Model.h"

namespace montage::starter {

struct MediaFile {
    QString file;      // under the pack ("media/bossa-nova.ogg")
    QString kind;      // "music" or "sound"
    QString name;      // for people ("Bossa nova")
    QString author;
    QString source;    // the page it was published on
    QString download;  // the file it was made from
    QString originalSha256;  // of that file, when it was changed
    QString changes;   // what was done to it ("The first 45 seconds ...")
    QString licence;   // SPDX: always "CC0-1.0"
    qint64 bytes = 0;
    QString sha256;    // of the file as it is in the pack
};

struct TitleStyle {
    QString id, name;
    std::map<std::string, double> params;        // the Title's own settings
    std::map<std::string, std::string> strings;  // its text
};

struct TransitionStyle {
    QString id, name;
    std::string type;  // a transition Montage has ("cross_dissolve")
    double seconds = 0.5;
    std::map<std::string, double> params;
};

struct Pack {
    std::vector<MediaFile> media;
    std::vector<TitleStyle> titles;
    std::vector<TransitionStyle> transitions;
};

// The list read from its JSON; false with why when it is not one.
bool parsePack(const QByteArray& json, Pack& out, QString* error = nullptr);
// The built-in pack (read once).
const Pack& pack();
// Where the built-in pack's files are (a Qt resource folder: ":/montage/starter").
QString packFolder();

// What is wrong with the pack, its files read from `folder` (one line each; empty when nothing is): a file missing or
// not of its size or SHA-256, a licence other than CC0-1.0, a file without its source or author, a title or a
// transition using a setting Montage does not have, and a file in the folder's media that is not listed.
QStringList problems(const Pack& p, const QString& folder);

// The media file copied out of the pack into `folder` (a file there already with the right SHA-256 is kept): its path,
// or "" with why. Checked against its SHA-256 before it is given.
QString copyMedia(const MediaFile& f, const QString& folder, QString* error = nullptr);

// A Title with the style's settings (a generator clip's effect).
Effect titleEffect(const TitleStyle& t, Id id);
// The transition between two clips (0 for a fade from or to nothing) at `fps`.
Transition transition(const TransitionStyle& t, Rational fps, Id clipA, Id clipB, Id id);

}  // namespace montage::starter
