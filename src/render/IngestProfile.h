// Montage — broadcasters' ingest profiles for long-GOP deliveries, and a sequence delivered as files that join at its
// edits. A profile fixes what an ingest check holds a long-GOP file to: the codec, picture and sampling, the GOP
// structure (N pictures from one I-picture to the next, M from one anchor to the next, every GOP closed), and the
// buffer model (a constant bit rate into a stated buffer: render/HrdCheck.h). A delivery is made as one file for each
// part between the edits asked for, each its own encode starting on a closed GOP, and each later file's buffer
// starting where the one before left it, so the files played one after another (as a playout server joins them) are
// one stream that keeps the model and has no picture referring across the join.
// checkIngest reads a file's coded pictures (MPEG-2 GOP and picture headers, H.264 and HEVC NAL units and slice
// headers) and holds them and its buffer model to the profile.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/Model.h"
#include "render/Exporter.h"
#include "render/HrdCheck.h"

namespace montage {

struct IngestProfile {
    std::string id, name;
    std::string codec;            // mpeg2video, libx264 or libx265
    std::string container;        // "mxf" (MPEG-2 only) or "ts"
    std::string pixFmt;           // yuv422p, yuv420p, yuv420p10le
    std::string codecProfile;     // what the stream must state (FFmpeg's name): "4:2:2", "High", "Main 10"
    int width = 1920, height = 1080;
    // N: pictures from one I-picture to the next, at 25 and 50 frames a second, and at 24, 30 and 60 (and their
    // 1000/1001 rates).
    int gop25 = 12, gop30 = 15;
    int bFrames = 2;              // M - 1: B-pictures between two anchors
    bool everyGopClosed = true;   // (else only each file's first)
    int64_t bitRate = 0;          // a constant rate, bits/s
    int64_t bufferBits = 0;
    double startFullness = 0;     // the first file's buffer before its first picture (0: the encoder's own)
    int gopFor(Rational fps) const;
};

// The profiles Montage knows: MPEG-2 4:2:2P@HL long GOP at 50 Mb/s in MXF (RDD 9's), H.264 High long GOP HD at
// 20 Mb/s and HEVC Main 10 long GOP UHD at 40 Mb/s in MPEG-TS, each CBR with a second's buffer (MPEG-2's the
// 17,825,792 bits RDD 9 states) and closed GOPs.
const std::vector<IngestProfile>& ingestProfiles();
const IngestProfile* ingestProfile(const std::string& id);

// `base` (sound, preset, colour...) made to code what `profile` asks at `fps`: codec, size, sampling, GOP, B-pictures,
// closed GOPs, the stated HRD at its rate and buffer.
ExportSettings ingestExportSettings(const IngestProfile& profile, ExportSettings base, Rational fps);

// A coded picture, in decoding order.
struct IngestPicture {
    char type = '?';            // 'I', 'P' or 'B'
    bool gopStart = false;      // an I-picture that starts a GOP (MPEG-2: after a GOP header; H.264 and HEVC: IRAP)
    bool closed = false;        // (a GOP start) nothing after it refers to a picture before it
    int64_t shown = 0;          // its place in display order (from the file's first)
};

struct IngestCheck {
    bool read = false;          // the file was read (else `error`)
    std::string error;
    std::vector<std::string> problems;  // what the profile does not allow; none: it passes
    bool passes() const { return read && problems.empty(); }
    // What the file is.
    std::string codec, codecProfile, pixFmt;
    int width = 0, height = 0;
    Rational rate{0, 1};
    std::vector<IngestPicture> pictures;
    std::vector<int> gopLengths;      // each GOP's pictures, in decoding order
    int anchorSpacing = 0;            // M: the most pictures from one anchor to the next, in display order
    bool everyGopClosed = false, firstClosed = false;
    bool leadingBefore = false;       // pictures shown before the first I-picture
    HrdReport hrd;
    // Seconds the first picture waits in the buffer, and the wait the next file's first picture must state to join
    // on at a constant rate (its bits arriving straight after this file's last).
    double startDelay = 0, joinDelay = 0;
    int64_t bits = 0;                 // the pictures' bits, as the buffer model counts them
};

IngestCheck checkIngest(const std::string& path, const IngestProfile& profile);
// What is wrong with `after` played straight on from `before` (empty: nothing): its first picture waiting longer than
// `before` leaves it, so the buffer runs dry at the join.
std::string ingestJoinProblem(const IngestCheck& before, const IngestCheck& after);

// The video of `files` one after another as a single elementary stream (MPEG-2 video, H.264 or HEVC in Annex B), as
// a playout server joining them would decode it: for checks of the joins. MPEG-2 pictures are joined as they are (each
// states its own vbv_delay); H.264 and HEVC access units have their picture timing counted on across each join and
// each file's buffering period kept where it meets where the buffer stands, with nothing padded.
bool joinIngestFiles(const std::vector<std::string>& files, const std::string& out, std::string* error = nullptr);

struct IngestDelivery {
    std::vector<std::string> files;
    std::vector<FrameTime> starts;    // each file's first frame in the sequence
    std::vector<IngestCheck> checks;  // each file's, against the profile
    bool passes() const;
};

// `seq` from `base.in` to `base.out` (the whole without them) as files of `profile`, one for each part between
// `edits` (frames of the sequence; those outside the range are passed over), named `folder/name_01.ext` on. Each
// file's buffer starts where the one before it ended (the first at the profile's fullness). `progress` hears the
// fraction of the whole done.
bool deliverIngest(const Project& p, const Sequence& seq, const IngestProfile& profile, const ExportSettings& base,
                   const std::vector<FrameTime>& edits, const std::string& folder, const std::string& name, IngestDelivery& out,
                   std::string* error = nullptr, const std::function<void(double)>& progress = {});

}  // namespace montage
