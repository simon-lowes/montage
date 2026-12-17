// Montage — a sequence's sound handed to a sound editor's application as an open DAW session, and taken back after
// their edits. The format is DAWproject 1.0: a ZIP holding project.xml and metadata.xml, its XML Schema and documents
// published under the MIT licence and read and written by several current DAWs; it holds tracks with their faders, pans
// and mutes, clips with fades, gain and pan envelopes, automation lanes and markers, in seconds or beats.
//
// What is written: each audio track as a track (its fader in decibels, its pan normalised, its mute, its volume and pan
// automation as it plays), each clip with sound as a clip on it (to the sample: its file, where it starts in it, its
// length, a constant speed as a warp, its fades; a crossfade as the two clips overlapping with a fade each), its volume
// and pan as gain and pan envelopes inside the clip (the keys where the format has their interpolation, linear and
// hold, and points between them within kInterchangeCurveError where it has not: easings and expressions), and the
// sequence's markers. Times are in seconds. The files are referenced where they are, not copied.
//
// What is read: tracks (folder tracks flattened), clips in seconds or beats (at the session's tempo) and clips inside
// clips, Audio and Warps content, fades, gain and pan envelopes (in decibels or as amplitudes), track faders, pans,
// mutes and their automation, and markers; media embedded in the ZIP is unpacked beside it. Overlapping clips with
// fades become crossfades centred on the overlap.
#pragma once

#include <string>
#include <vector>

#include "Interchange.h"
#include "Model.h"

namespace montage {

// A point of an envelope or automation lane: seconds (from the clip's start on the timeline, or the sequence's start),
// the value (decibels for gain and volume, -1..1 for pan), and whether it holds to the next point.
struct DawPoint {
    double t = 0, v = 0;
    bool hold = false;
    bool operator==(const DawPoint&) const = default;
};

struct DawClip {
    Id clip = 0;                     // the Montage clip it was written from (0 when read)
    int track = 0;                   // audio track index
    std::string path, name;
    bool enabled = true;
    double time = 0, duration = 0;   // seconds on the timeline that sound (a crossfade's overlap included)
    double source = 0;               // seconds into the file at `time`
    double speed = 1;                // seconds of the file a second on the timeline
    double fadeIn = 0, fadeOut = 0;  // seconds
    std::vector<DawPoint> gain, pan;
    int channels = 2, sampleRate = 48000;
    double fileSeconds = 0;
};

struct DawTrack {
    std::string name, color;
    double volumeDb = 0, pan = 0;
    bool muted = false, solo = false;
    int channels = 2;
    std::vector<DawPoint> volume, panLane;  // automation, when the track plays it
};

struct DawMarker {
    double time = 0;
    std::string name, comment;
};

struct DawSession {
    std::string name;
    double rate = 25;                // frames a second of the sequence it was written from (or is read into)
    int sampleRate = 48000;
    std::vector<DawTrack> tracks;
    std::vector<DawClip> clips;
    std::vector<DawMarker> markers;
    std::vector<std::string> warnings;
};

// What writing a sequence puts in the session.
DawSession dawSessionOf(const Project& p, const Sequence& s);
// The session's project.xml.
std::string dawProjectXml(const DawSession& session);
// A project.xml read (file paths as they are written); false with why when it is not one.
bool readDawProjectXml(const std::string& xml, DawSession& out, std::string* error = nullptr);

struct DawExportResult {
    int tracks = 0, clips = 0, crossfades = 0, markers = 0;
    std::vector<std::string> warnings;
};
// Writes the sequence's sound as a .dawproject file.
bool exportDawProject(const Project& p, const Sequence& s, const std::string& path, DawExportResult* result = nullptr,
                      std::string* error = nullptr);
// Reads a .dawproject file: its files resolved (relative to the session's folder; embedded ones unpacked into a folder
// beside it named after it, "<name> Media").
bool readDawProject(const std::string& path, DawSession& out, std::string* error = nullptr);

// A session as a new sequence of `p` at `fps` (made active), its files added as media (probed, else offline).
ImportResult importDawProject(Project& p, const std::string& path, Rational fps = {25, 1}, const MediaProber& probe = {});

// What a session edited elsewhere changes on the sequence it was written from.
struct DawUpdateResult {
    bool ok = false;
    std::string error;
    int moved = 0, trimmed = 0, gains = 0, pans = 0, fades = 0, added = 0, removed = 0, tracks = 0, markers = 0;
    std::vector<std::string> warnings;
    bool changed() const { return moved || trimmed || gains || pans || fades || added || removed || tracks || markers; }
};
// Brings a session's edits onto `s`: each clip in it matched to the clip it was written from (by its file and track,
// and where it sits in the file or on the timeline), and what differs from what was written taken up: clips moved,
// trimmed, moved to another track, removed or added, fades and crossfades, gain and pan envelopes (a clip's own keys,
// easings and expressions kept where its envelope is as written), track faders, pans, mutes and automation, markers.
// One edit for the caller's undo step; nothing is changed when the session is as written.
DawUpdateResult updateFromDawSession(Project& p, Sequence& s, const DawSession& session, const MediaProber& probe = {});
DawUpdateResult updateFromDawProject(Project& p, Sequence& s, const std::string& path, const MediaProber& probe = {});

}  // namespace montage
