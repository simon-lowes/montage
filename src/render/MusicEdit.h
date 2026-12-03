// Montage — music on the timeline: beat and bar markers for a clip, and
// fitting a music clip to a length (media/Beats.h does the listening).
#pragma once

#include <QJsonObject>
#include <QString>
#include <atomic>
#include <functional>
#include <string>

#include "core/EditOps.h"
#include "core/Model.h"
#include "media/Beats.h"

namespace montage {

// The beat grid of a clip's media file: listened to once for each file as it is (its path, size and time), and kept
// for the session and on disk (beatsCacheFolder), so a file reopened in a later session is not listened to again.
bool mediaBeats(const Project& p, Id mediaId, BeatGrid& out, const std::atomic<bool>* cancel = nullptr,
                std::string* error = nullptr);
// Where beat grids are kept: $MONTAGE_BEATS_CACHE, else "beats" in Montage's cache folder.
QString beatsCacheFolder();
QJsonObject beatGridToJson(const BeatGrid& g);
BeatGrid beatGridFromJson(const QJsonObject& o);
void forgetSessionBeats();  // the session's grids let go (as a restart would: those on disk stay)

// Sequence markers where the clip plays its bars ("Bar 12"), or every beat
// ("12.3": bar 12, beat 3). Replaces the markers this put there before.
// Returns how many were added.
int addBeatMarkers(Sequence& s, const Clip& c, const BeatGrid& g, bool everyBeat);

// Works out how to re-edit the clip's source range so it lasts `target`
// frames (media/Beats.h fitMusic). Segments come back in media seconds.
bool analyzeMusicFit(const Project& p, const Sequence& s, const Clip& c, FrameTime target, MusicFit& fit,
                     const std::atomic<bool>* cancel = nullptr, std::string* error = nullptr);

// Replaces the clip with one clip per segment, back to back from its start,
// joined by short equal-power crossfades. Each piece starts a fraction of a
// frame into its segment as needed, so the beat runs on across the joins.
// Only for audio clips at normal speed that are not linked to a picture.
edit::Result applyMusicFit(Project& p, Sequence& s, Id clipId, const MusicFit& fit, double crossfadeSeconds = 0.08);

// Cuts picture to the music: `media` (videos or stills, in order, starting
// again when the music outlasts them) laid back to back on video track
// `videoTrack` from the music clip's first beat (or bar), a cut every `every`
// beats (or bars), until the clip ends. Each piece is the middle of its
// media; a video too short for its piece is passed over for the next one.
// Picture only. `created` lists the clips made.
edit::Result cutToBeat(Project& p, Sequence& s, const Clip& music, const BeatGrid& g, const std::vector<Id>& media, int every, bool bars,
                       int videoTrack);

}  // namespace montage
