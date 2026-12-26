// Montage — numbered image sequences (VFX plates and renders, animation, time-lapse): shot_1001.exr to shot_1048.exr
// as one clip. A sequence's media path is FFmpeg's pattern for its
// files with its frame rate and first number after a separator no file name holds, so everything that opens media
// by path (decoders, thumbnails, the frame cache) opens it like a movie: "dir/shot_%04d.exr\x1e" "24,1:1001-1048"
// (no "/" after the separator, so path functions see one file name).
#pragma once

#include <string>

#include "core/EditOps.h"
#include "core/Model.h"

namespace montage {

struct ImageSequence {
    std::string pattern;  // the files, with the number as %d or %0Nd (and any % of the names as %%)
    int first = 0, last = 0;
    Rational fps{24, 1};
    int frames() const { return last - first + 1; }
};

bool isImageSequencePath(const std::string& path);
bool parseImageSequencePath(const std::string& path, ImageSequence& out);
std::string imageSequencePath(const ImageSequence& s);
// The file holding frame `n` (in the sequence's own numbering).
std::string imageSequenceFrame(const ImageSequence& s, int n);
// A pattern is FFmpeg's: a % of a folder's or a file's own name is written %%, and the number is the one %d or %0Nd.
// Text put in a pattern as it is (each % doubled), and back; where the number is in a file name (false: none).
std::string escapeFramePattern(const std::string& text);
std::string unescapeFramePattern(const std::string& text);
bool findFrameNumberSpec(const std::string& name, size_t& at, size_t& length);
// A saved pattern as FFmpeg's. Projects saved before patterns were FFmpeg's hold the names' own % as they are
// ("Grade 100%/50%_wipe.%04d.png", read then as printf read them): those come back with each such % written %%, the
// last number of the file name kept. A pattern already FFmpeg's comes back as it is.
std::string ffmpegFramePattern(const std::string& pattern);
// A path someone gave for numbered frames, as a pattern: numbered where its file name has a %d or %0Nd of its own (not in
// a written %%), the folder's and the name's other % then the names' own (a folder with only written %% is a pattern's
// already); else the path itself, not numbered. Only a real frame number counts: "100% Final/shot_%04d.png" is
// numbered, "100% Final/50%_wipe.png" is not.
std::string numberedFramePattern(const std::string& path, bool& numbered);
// The pattern an export of numbered frames writes: the path's own number, else "_%06d" before its extension, the rest
// of the path as it is on disk.
std::string exportFramePattern(const std::string& path);
// "shot_[1001-1048].exr".
std::string imageSequenceName(const ImageSequence& s);
// The file a media path is on disk: itself, a sequence's first frame, or a Photoshop layer's file.
std::string mediaFileOnDisk(const std::string& path);
// A pattern's file name as documents for other programs write it: the number as wide as it is written, a '#' a digit (one
// for an unpadded number: "shot_####.exr"), and the name's own % as they are on disk (a pattern writes them %%).
std::string hashedFrameName(const std::string& pattern);
// What a media path's file is called in such a document: its name on disk, a sequence's as hashedFrameName; nothing of how
// it is read (Interpret Footage).
std::string mediaFileName(const std::string& path);

// The unbroken numbered run `file` belongs to: the same folder, the same name either side of the number and the
// same way of writing it (padded to a width or not), from `file`'s number down and up while the files are there.
// False for a file with no number or alone. A gap ends the run.
bool detectImageSequence(const std::string& file, ImageSequence& out);
// Formats rendered as frames (EXR, DPX, PNG, TIFF, TGA, BMP), grouped into sequences on import; camera stills
// (JPEG, HEIC...) are grouped only when asked.
// A DNG frame of a CinemaDNG clip (it carries the TimeCodes or FrameRate tag); its frame rate if it says.
bool cinemaDng(const std::string& file, double* fps = nullptr);
bool isFrameFormat(const std::string& file);
// A frame rate as typed: whole numbers exact, the NTSC rates (23.976, 29.97, 59.94...) as n/1001.
Rational rateFor(double fps);

namespace edit {

// Interpret Footage on an image sequence: its frames played at `fps`. Clips keep starting on the same frame and keep
// their length on the timeline, shortened where the sequence no longer reaches.
Result setImageSequenceRate(Project& p, Id media, Rational fps);

}  // namespace edit

}  // namespace montage
