// Montage — spatial audio metadata: Google's Spatial Audio box (SA3D) in an MP4 or MOV file's audio sample entry,
// which tells YouTube and 360° players that the track's channels are an ambisonic field (AmbiX: ACN channel order,
// SN3D normalisation) rather than speakers. FFmpeg reads it (the stream's layout becomes ambisonic) but does not
// write it, so Montage adds it to the files it exports. (Spatial video's boxes go into the video sample entry the
// same way: render/SpatialVideo.h.)
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace montage {

// Adds an SA3D box of `order` (1 = first order, four channels) to each audio track of an MP4/MOV file with that many
// channels and none yet (none such: nothing to do). The media data stay where they are (chunk offsets are moved when
// the movie header comes first). A movie header at the end is rewritten after it, the old one left as free space only
// once the new one is written, so nothing is copied and a failure leaves the file as it was; otherwise the file is
// written again beside itself and swapped in. `headLockedStereo`: the tracks hold a stereo pair after the field (two
// channels more), and the box says so.
bool writeSpatialAudioBox(const std::string& path, int order, std::string* error = nullptr, bool headLockedStereo = false);

// The ambisonic order the first audio track with an SA3D box declares, or 0 when none has one, the file is not MP4/MOV,
// or the box is not one Montage can play (a type other than periphonic, an ordering other than ACN, a normalisation
// other than SN3D or N3D, or a channel count or map that does not fit the order). `channelMap`, if given, is set to
// the box's map: for each ACN component in turn, the track's channel that holds it (0, 1, 2 ... as exports write it).
// `present`, if given, says whether there was a box at all (one Montage can play or not); `n3d` whether the box says
// its field is in N3D (read as AmbiX: media/Decoder.h decodeAmbisonic). A box with head-locked stereo (the field's
// channels and a stereo pair after them) is read as its field; `headLocked`, if given, is set to the pair's channels
// (empty without one).
int readSpatialAudioBox(const std::string& path, std::vector<int>* channelMap = nullptr, bool* present = nullptr, bool* n3d = nullptr,
                        std::vector<int>* headLocked = nullptr);

// Adds `boxes` (whole boxes, one after another) at the end of the first video track's sample entry, as
// writeSpatialAudioBox adds its box.
bool addVideoEntryBoxes(const std::string& path, const std::vector<uint8_t>& boxes, std::string* error = nullptr);

}  // namespace montage
