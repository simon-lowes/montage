// Montage — time labels: what each frame of a delivered file came from, as SMPTE ST 2120-1 extensible time labels
// (TLX) and ST 2134 compatible time labels (DMS-TLC, the same labels carried in MXF).
//
// A label is a set of items, each a set of named attributes. Montage writes the items ST 2134 defines, under its names
// (the TLX model names items and attributes, and ST 2134's are the ones registered): TLCMediaCount (TLCCount, the frame
// of the file the label starts on, and ItemDuration, the frames it stands for), TLCSourceName (TLCName: the tape or roll, else the media's name),
// TLCSourceIdentifier (TLCIdentifier and TLCIdentifierKind: the media file's name, kind "FileName") and
// TLCBasicTimecode (the source's timecode at that frame: ItemRate, ItemDuration, BasicTimecodeStart as a frame count,
// BasicTimecodeRoundedBase and BasicTimecodeDropFrame). Labels are sparse, as ST 2120-1 lets an encoder make them: one
// label stands for ItemDuration frames over which the source's timecode advances a frame a frame, and a decoder infers
// the labels between (`timeLabelAt`). A clip played at another speed gets a label a frame.
//
// The JSON representation (ST 2120-1 7.3) is a label sequence: an array of labels ordered by TLCMediaCount, each an
// object of items, each item an object of attributes (numbers without a decimal point for integers, no null). Items a
// reader does not know are kept as they were read.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <QByteArray>
#include <QJsonObject>

#include "core/Model.h"

namespace montage {

struct TimeLabel {
    int64_t count = 0;     // TLCMediaCount: the first frame of the file it labels
    int64_t duration = 1;  // how many frames it stands for (ItemDuration)
    std::string sourceName;                  // TLCSourceName ("" = none)
    std::string identifier, identifierKind;  // TLCSourceIdentifier ("" = none)
    // TLCBasicTimecode (rate 0: none): the source frame's count from midnight at `rate`, its rounded base (frames in
    // a timecode second) and drop-frame counting.
    Rational rate{0, 1};
    int64_t timecode = 0;
    int roundedBase = 0;
    bool dropFrame = false;
    QJsonObject other;  // items not known here, as read
    bool hasTimecode() const { return rate.num > 0 && rate.den > 0; }
    bool operator==(const TimeLabel&) const = default;
};

// The labels of `s`'s frames [in, out), counted from `in` (the file's first frame): each frame labelled by the topmost
// enabled clip of an enabled video track there. Frames with no picture have no label. A clip of a file that was
// imported with labels (its metadata "time_labels", which the import fills from `readTimeLabels`) passes its frames'
// labels on, so a file delivered, imported and delivered again still names what it first came from.
std::vector<TimeLabel> sequenceTimeLabels(const Project& p, const Sequence& s, FrameTime in, FrameTime out);
// The labels of a file delivered at another rate: delivered frame o (of `frames`) shows programme frame
// `programmeFrame(o)` (both counted from the range's start, as `labels` are) and takes that frame's label, the labels
// made sparse again where they run on a frame a frame.
std::vector<TimeLabel> deliveredTimeLabels(const std::vector<TimeLabel>& labels, int64_t frames,
                                           const std::function<int64_t(int64_t)>& programmeFrame);
// The label of frame `frame` of the file, inferred from the sparse label it falls in (its timecode advanced); false if
// no label covers it.
bool timeLabelAt(const std::vector<TimeLabel>& labels, int64_t frame, TimeLabel& out);
// Formatted as SMPTE ST 12 timecode (HH:MM:SS:FF, ';' before the frames when drop-frame), "" without one.
std::string timeLabelTimecode(const TimeLabel& l);

// The JSON representation and its reading (an array of labels, or a single label object); false with `error` if it
// is not one.
QByteArray timeLabelsJson(const std::vector<TimeLabel>& labels);
bool parseTimeLabelsJson(const QByteArray& json, std::vector<TimeLabel>& labels, std::string* error = nullptr);

// Where a file's labels go beside it: `stem` + ".tlx.json".
std::string timeLabelsSidecarPath(const std::string& stem);
// A media file's time labels: the TLX JSON beside it (named after the file, with or without its extension), else
// the DMS-TLC track in its header when it is MXF (render/Dmcvt.h readMxfTimeLabels). False if it has none.
bool readTimeLabels(const std::string& mediaPath, std::vector<TimeLabel>& labels);

}  // namespace montage
