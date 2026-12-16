// Montage — a DPX file's header fields: who made it and when, the picture's transfer and colorimetry, the film it was
// scanned from (its edge code, format, frame position, slate) and the television timecode and rate. Read from either byte
// order; written into a DPX as an encoder left it (FFmpeg's writes the file and image headers only, its transfer
// always linear), the film and television headers added where it has none.
#pragma once

#include <cstdint>
#include <string>

namespace montage {

struct DpxHeader {
    // The file header.
    std::string fileName, created, creator, project, copyright;  // created as DPX gives it: "yyyy:mm:dd:hh:mm:ssLTZ"
    // The first image element: its transfer characteristic and colorimetric codes (-1: as they are), and its
    // description (Montage writes its colour space's ID there).
    int transfer = -1, colorimetric = -1;
    std::string description;
    // The orientation header.
    std::string inputDevice, inputSerial;
    // The film header: the edge code (manufacturer and film type codes, perforation offset, prefix, count), format, the
    // frame's position in its sequence, the sequence's length and the frames held, rate, shutter angle, frame ID and
    // slate (-1, 0 or empty: not given).
    std::string filmMaker, filmType, perfOffset, prefix, count, format, frameId, slate;
    int64_t framePosition = -1, sequenceLength = -1, heldCount = -1;
    double filmFrameRate = 0, shutterAngle = 0;
    // The television header: SMPTE timecode ("hh:mm:ss:ff", empty: none) and user bits, interlace, the frame rate
    // and gamma (0: not given).
    std::string timecode;
    uint32_t userBits = 0xFFFFFFFFu;
    int interlace = -1;
    double tvFrameRate = 0, gamma = 0;
    bool bigEndian = true;  // (as read)
};

// The DPX codes for a colour space's transfer and colorimetry: printing density for Cineon log, logarithmic for other
// logs, linear, ITU-R BT.709 for video and its primaries; user-defined (0) for what DPX has no code for.
void dpxColourCodes(const std::string& colorSpaceId, int& transfer, int& colorimetric);

// A DPX file's header (false if it is not DPX or is cut short).
bool readDpxHeader(const std::string& path, DpxHeader& out);
// The fields given (text not empty, numbers set) written into an existing DPX, its film and television headers added
// if it has none (the picture moved after them); the rest of its header as it was. False with the reason.
bool writeDpxHeader(const std::string& path, const DpxHeader& fields, std::string* error = nullptr);

}  // namespace montage
