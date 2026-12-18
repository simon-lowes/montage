// Montage — ADM-OSC: the OSC messages object-based audio tools (trackers, show controllers, spatial renderers and
// panners) send to say where each audio object is, in ADM's own terms (ITU-R BS.2076):
//
//   /adm/obj/<n>/azim <degrees>  /elev <degrees>  /dist <0..1>  /aed <azim> <elev> <dist>   (polar)
//   /adm/obj/<n>/x <-1..1>  /y  /z  /xy <x> <y>  /xyz <x> <y> <z>                              (cartesian)
//   /adm/obj/<n>/gain <linear>  /mute <0|1>
//
// Azimuth counts round to the left from the front, as ADM counts it; X from left (-1) to right, Y from behind (-1) to in
// front, Z from below (-1) to overhead. Object n (from 1) is a sequence's n-th audio track made an audio object, the
// numbering its ADM master gives them while every object is heard. Polar positions move a panner round by angle and
// distance (written into a master by BS.2127's mapping, as the panner's own moves are), elevation as its height (30
// degrees and above overhead, as ADM files are read); cartesian ones are placed as an ADM file's objects are. This file
// only reads and writes the messages; app/OscControl takes them and moves the tracks' panners.
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "control/Osc.h"
#include "core/Model.h"

namespace montage::admosc {

// What one message says about an object (only what it gives is set).
struct Change {
    int object = 0;  // from 1
    std::optional<double> azimuth, elevation, distance;
    std::optional<double> x, y, z;
    std::optional<double> gainDb;
    std::optional<bool> mute;
    bool positions() const { return azimuth || elevation || distance || x || y || z; }
};

// Whether the address is ADM-OSC's (/adm/...).
bool isAdmAddress(const std::string& address);
// The change a message makes; false with the reason when it is malformed (a value missing or not a number, no object
// number). An object parameter Montage does not use (its name, width, the renderer's distance settings) is no change:
// true, with nothing set.
bool parse(const osc::Message& m, Change& out, std::string* error = nullptr);
// The panner position after `c`, from `current` (its width, LFE and object flag kept; a position given in part keeps
// the rest of where it was, in the coordinates the message used).
SurroundPan apply(const Change& c, const SurroundPan& current);
// Where an object is, as ADM-OSC says it: /adm/obj/<n>/xyz and /adm/obj/<n>/aed.
std::vector<osc::Message> positionMessages(int object, const SurroundPan& p);

}  // namespace montage::admosc
