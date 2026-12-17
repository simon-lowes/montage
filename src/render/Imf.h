// Montage — IMF masters (SMPTE ST 2067, Application #2E as ST 2067-21:2026 has it): the Interoperable Master Package
// Netflix, Amazon, Disney+, Apple and broadcasters ask for instead of a ProRes file (DaVinci Resolve Studio and Avid
// Media Composer export it; Premiere and Final Cut need a third-party tool).
//
// The picture is rendered at the sequence's size (or HD, UHD or 4K, fitted on black) in the colour the master is
// delivered in (Rec.709 SDR, P3-D65 or Rec.2020 PQ, Rec.2020 HLG), as full-range RGB 4:4:4 of 10 or 12 bits, and coded
// in the JPEG 2000 IMF profiles (render/Jpeg2000.h): lossless (the reversible 5-3 profiles, as studios ask) or capped
// at a bit rate, several frames at a time. The sound is the mix at 48 kHz, 24 bits, stereo, 5.1 or 7.1 DS with
// multichannel labels. Both go into AS-02 track files (render/DcpMxf.h), described by a Composition Playlist
// (ST 2067-3) whose essence descriptor list repeats each file's descriptors (as RegXML), with the Application #2E
// identification, a Packing List with each file's SHA-1 (ST 2067-2) and an Asset Map (ST 429-9). Netflix's Photon,
// the reference IMF checker, passes these packages.
//
// Versions: each caption track becomes a timed text virtual track (an IMSC 1.1 Text document wrapped as a track file,
// with its language): subtitles, captions for the deaf and hard of hearing, or forced narrative. Several sound
// versions each get a main audio virtual track and a track file: the programme in its language (the main mix or a dub,
// heard through the roles chosen), music and effects (without the Dialogue role), or the described version (with the
// Description role). A supplemental package carries only what changed since an earlier package (the latest of a chain,
// as Netflix asks: each supplemental built on the one before): the pictures the editor changed (the old cut compared
// with the new one, each reused stretch checked against the old package's frames), the sound where its samples
// differ, timed text that is new; its composition plays the earlier packages' track files by id around them. An IMF
// package, original or supplemental, can also be opened as a sequence.
//
// Segments: a composition can be in parts, reels or acts (at frames chosen, or at the chapter markers), each segment
// holding every virtual track's sequence for its stretch (the track files cut there by entry point). A supplemental can
// replace one segment with a new version of it (longer or shorter): the segments around it play the earlier packages'
// files as they are, and only the new segment is coded. Opened as a sequence, each segment starts at a chapter marker.
//
// Editions: Application #2E is made to ST 2067-21:2026 (its identification http://www.smpte-ra.org/ns/2067-21/5ED,
// pictures to 8192 x 6224 in the 8K IMF profiles), or, for services that ask for it, to the identification before it
// (http://www.smpte-ra.org/ns/2067-21/2021, ST 2067-21:2023's Table 15; pictures to 4096 x 3112), made as before but
// that HTJ2K pictures now go under it too (Montage wrote /2023, which no edition defines).
//
// Markers (ST 2067-206:2026): in every application (Application #2E to the 2026 edition), the sequence's markers
// within the master travel as event-based, text-based metadata (render/ImfEvents.h), a Simple Scheme document (XML,
// or JSON when asked) in a Timed Events Track File on a SimpleSchemeMediaTimedEventsSequence whose parameter set
// relates it to the picture; a supplemental carries only the events that changed (its composition plays the earlier
// track file around them) and plays another maker's timed events tracks of the earlier package again as they are;
// opening any package brings a Simple Scheme events track, XML or JSON, back as markers.
//
// Archival masters (Application #5, ST 2067-50): the programme as ACES 2065-1, half-float OpenEXR frames (ST 2065-4)
// wrapped frame by frame (ST 2065-5), graded (the grade in the pictures, in the working space's light) or ungraded (each
// clip only as its input transform brings it into ACES). The composition names the output transform the pictures were
// made for (the sequence's ACES 2.0 one, or Montage's filmic one under Montage's own name; a display-referred sequence's
// pictures are brought into ACES through the inverse of the filmic one). Target frames, display-referred 16-bit TIFF
// stills of chosen frames through that output transform, travel in the track file, with an ACES Metadata File in the
// package. Sound, timed text and supplementals are as for Application #2E.
//
// ProRes masters (Application ProRes, SMPTE RDD 45): the pictures coded as ProRes (RDD 36: 422 LT, 422 or 422 HQ as
// Y'CbCr 4:2:2; 4444 or 4444 XQ as R'G'B' 4:4:4, or as Y'CbCr 4:4:4 to 1920 x 1080; 10 bits, narrow range, or full
// range (QE.2) for R'G'B'; progressive, or 4:2:2 to 1920 x 1080 at 25, 29.97 or 30 as two fields with the top or the
// bottom first) in the colours #2E has, with RDD 45's colour codes in each frame, frame-wrapped as RDD 44 maps them
// (body partitions of about ten seconds, each with the previous one's index). Broadcasters' masters (Application DPP
// (ProRes), SMPTE RDD 59-1, which the DPP and NABA wrote over RDD 45): ProRes 422 HQ at 1920 x 1080 or 3840 x 2160,
// progressive, in Rec.709, Rec.2020 PQ or HLG, the DPP's identification and a DPP content kind. Sound, timed text and
// supplementals are as for Application #2E; FFmpeg reads the track files back (and Montage reads 12-bit 4444, which
// FFmpeg's encoder cannot make: it codes 10 bits).
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "core/Interchange.h"
#include "core/Model.h"

namespace montage {

// A sound version: a main audio virtual track and its track file.
struct ImfSound {
    std::string language = "en";  // RFC 5646
    std::string kind = "PRM";      // MCA audio content kind: "PRM" the programme (main or dubbed), "ME" music and effects, "DV" described
    // The roles heard (Clip::role; clips without one are always heard). Empty: the sequence's mix as it plays, without
    // the descriptions (ME: without Dialogue too; DV: with the descriptions).
    std::vector<std::string> roles;
};

// Where a segment of the composition starts: a sequence frame, and its name (the segment's annotation; "" none).
struct ImfSegmentStart {
    FrameTime at = 0;
    std::string name;
};

// A caption track as a timed text virtual track.
struct ImfText {
    Id track = 0;                    // Sequence::captionTracks id
    std::string kind = "subtitles";  // "subtitles", "captions" (for the deaf and hard of hearing) or "forced" (forced narrative)
    // As pictures in the track's style (IMSC 1.1 Image profile: a PNG a caption, in the track file), not text.
    bool image = false;
};

struct ImfSettings {
    std::string title;
    // ST 2067-3 content kind: feature, episode, short, trailer, teaser, advertisement, test...; Application DPP also takes
    // RDD 59-1 Table 5's (programme, commercial, sponsorship, infomercial, presentation_event, promotion, music_video),
    // written in the DPP's scope.
    std::string kind = "feature";
    std::string issuer = "Montage";
    std::string language = "en";   // the sound's and the annotations' (RFC 5646)
    std::string colour;            // "rec709", "p3d65-pq", "rec2020-pq", "rec2020-hlg"; empty: as the sequence is
    // "sequence", "hd" (1920 x 1080), "uhd" (3840 x 2160), "4k" (4096 x 2160), "8k" (7680 x 4320: Application #2E to
    // the 2026 edition)
    std::string size = "sequence";
    int bits = 0;                  // 10 or 12 (0: 10 for SDR, 12 for HDR; ProRes 10, but Application DPP's 4:4:4 12)
    bool lossless = true;          // the reversible profiles; else lossy within megabitsPerSecond
    // High-Throughput JPEG 2000 (ST 2067-21:2023): far faster to code and decode; lossless, or lossy within
    // megabitsPerSecond (each frame's quantisation searched for so it fills the frame's share of the rate)
    bool htj2k = false;
    double megabitsPerSecond = 400;
    double masteringPeak = 0;      // HDR: the mastering display's peak in cd/m^2 (0: the sequence's HDR peak, at least 1000)
    bool inOut = false;            // only In to Out (both included)
    int threads = 0;               // JPEG 2000 encoders at once (0: one per processor core)
    std::vector<ImfSound> sounds;  // empty: the mix, the programme in `language`
    bool captions = true;          // caption tracks as timed text
    std::vector<ImfText> texts;    // which, and as what; empty: every caption track (but the audio description's) as subtitles
    // A supplemental package of the earlier one in this folder (its picture's size, colour, depth and coding are kept);
    // the track files it plays are looked for there and in the packages beside it.
    std::string supplementOf;
    // The sequence that package was mastered from, kept as it was (a copy made before the changes): its cut is
    // compared with this one to find the pictures that changed. 0: the picture has not changed (new sound or text).
    Id originalSequence = 0;
    // The IMF application: 2 (#2E, JPEG 2000 in the colour above), 5 (#5, an archival master in ACES 2065-1, where the
    // colour, depth and coding above do not apply), 45 (Application ProRes, SMPTE RDD 45: ProRes pictures in the colour
    // above, in the profile below: 10 bits, or 12 with 4444 and 4444 XQ, which Montage's own encoder codes) or 59
    // (Application DPP (ProRes), SMPTE RDD 59-1:2022: 422 HQ at 10 bits, or 4444 or 4444 XQ R'G'B' at 12, at 1920 x 1080
    // or 3840 x 2160, progressive, Rec.709 (4:2:2 only), Rec.2020 PQ or HLG).
    int application = 2;
    // Application ProRes: the profile ("lt", "422", "hq" as 4:2:2 Y'CbCr; "4444", "4444xq" as 4:4:4 R'G'B'). 4:2:2
    // takes pictures to 3840 x 2160 in Rec.709, Rec.2020 PQ or HLG at up to 60 fps; 4:4:4 to 4096 x 3112 in any of the
    // colours, at up to 120.
    std::string prores = "hq";
    // Application ProRes: "" progressive, or interlaced as two fields of each picture, "tff" the top field first or "bff"
    // the bottom first (4:2:2 to 1920 x 1080 at 25, 29.97 or 30 in Rec.709, RDD 45 Table 1). Each field is rendered at
    // its own moment, the second half a frame after the first; with `segmentedFields`, both are the halves of one
    // picture (as 1080i deliveries of progressive programmes are).
    std::string fields;
    bool segmentedFields = false;
    // Application ProRes: 4444 or 4444 XQ described as Y'CbCr 4:4:4 (a CDCI descriptor) rather than R'G'B' (to 1920 x
    // 1080, progressive, Rec.709, narrow range).
    bool ycbcr444 = false;
    // Application ProRes: 4:4:4 R'G'B' over the full range (QE.2: 0 to the top code) rather than 64 to 940 (QE.1, scaled).
    bool fullRange = false;
    // Application #2E: the edition of ST 2067-21 followed, 2026 or 2021 (a supplemental keeps the earlier package's).
    int edition = 2026;
    // The sequence's markers as ST 2067-206 timed events, in every application (Application #2E to the 2026 edition:
    // its 2021 identification is made as before). `eventsJson`: the document as JSON (Annex A.4) rather than XML; a
    // supplemental keeps the form of the earlier package's.
    bool events = true;
    bool eventsJson = false;
    // Application #5: the grade in the pictures; false leaves it off.
    bool graded = true;
    // Application #5: sequence frames (within what is exported) also given as target frames.
    std::vector<FrameTime> targetFrames;
    // Immersive sound (SMPTE ST 2067-201): the programme's mix as beds and objects (render/Adm.h ImmersiveMix), an
    // IABSequence in `language` beside the main audio. Not at every rate: IAB has 23.976, 24, 25, 29.97, 30, 48, 50,
    // 59.94, 60, 96, 100 and 120.
    bool immersive = false;
    // Immersive sound as ADM, the same mix as an ADM master (render/Adm.h): S-ADM (SMPTE ST 2067-203, an
    // MGASADMSignalSequence: Metadata-Guided Audio frames, each with its S-ADM frame) and an ADM audio track file
    // (ST 2067-204, an ADMAudioSequence: the sound with its axml and chna chunks), each in `language` beside the main
    // audio (and IAB, when asked for too).
    bool sadm = false;
    bool adm = false;
    // A render farm's segments (render/RenderFarm, Application #2E only, not supplemental): with codeTo above codeFrom,
    // only composition frames [codeFrom, codeTo) are coded, as JPEG 2000 codestreams into the folder `codestreams`
    // (codestreamFile's names), and nothing else is written; with `codestreams` alone, the package is made with the
    // pictures coded there rather than coding them again.
    std::string codestreams;
    int64_t codeFrom = 0, codeTo = 0;
    // Segments (ST 2067-3): the composition in parts, reels or acts, each starting at a frame of the sequence (within
    // what is exported; the first frame always starts the first), with a name for its annotation. Every virtual track
    // has a sequence in each segment, cut where the segment starts. At 29.97 and 59.94 a segment starts a multiple of
    // five frames from the first, so the sound splits into whole samples. Empty, and not at chapters: one segment.
    std::vector<ImfSegmentStart> segments;
    bool segmentsAtChapters = false;  // each chapter marker within what is exported (after its first frame) starts one
    // A supplemental that replaces one segment of the earlier composition (1 the first) with its new version: the
    // sequence is the whole programme with the new version in that segment's place (it may be longer or shorter); the
    // segments before and after it play the earlier packages' files (each frame still checked against them), and keep
    // their places and names. Only the new segment's pictures (and the sound and text that changed) are coded.
    int replaceSegment = 0;
};

struct ImfResult {
    std::string folder, cpl;
    int64_t frames = 0;
    uint32_t rateNum = 24, rateDen = 1;
    int width = 0, height = 0, bits = 0, channels = 0;
    uint16_t rsiz = 0;  // the JPEG 2000 profile the pictures declare
    std::string colour;
    int sounds = 0, texts = 0;   // virtual tracks
    int edition = 0;             // Application #2E: the edition followed (2026 or 2021)
    int events = 0;              // the events (markers) the composition plays, 0 with no timed events track
    int newEvents = 0;           // ... those in the package's own track file (a supplemental's: those of the stretches that changed)
    // A supplemental: other makers' timed events tracks of the earlier package played again as they are, and those
    // left out because they end before the new composition does.
    int carriedEventTracks = 0, leftEventTracks = 0;
    bool supplemental = false;
    int64_t codedFrames = 0;     // pictures in the package's own track file (a supplemental's: those that changed)
    int64_t newSamples = 0;      // sample frames in its own sound track files
    std::vector<std::string> trackFiles;  // the track files written
    int application = 2;
    std::string prores;           // Application ProRes and DPP: the profile
    std::string fields;           // ... "" progressive, "tff" or "bff"
    bool ycbcr444 = false, fullRange = false;
    std::string outputTransform;  // Application #5: the output transform named (ACESAuthoringInformation)
    int targetFrames = 0;
    std::string amf;              // ... and the ACES Metadata File, when there are target frames
    bool immersive = false;       // an IABSequence: its bed channels and objects
    int iabBedChannels = 0, iabObjects = 0;
    bool sadm = false, adm = false;  // an MGASADMSignalSequence, an ADMAudioSequence: the ADM's bed channels and objects
    int admBedChannels = 0, admObjects = 0;
    std::vector<int64_t> segmentStarts;  // where each segment of the composition starts (composition frames, the first 0)
    int replacedSegment = 0;             // a supplemental's segment made anew (1 the first), 0 none
};

// A composition playlist as read back: its virtual tracks (each Resource with the track file it plays), and what the
// essence descriptors say.
struct ImfResource {
    std::string trackFile;  // the track file's id (bare UUID, lower case)
    std::string encoding;   // its essence descriptor's id
    std::string hash;
    int64_t entry = 0, duration = 0, intrinsic = 0, repeat = 1;
    uint32_t rateNum = 24, rateDen = 1;
};
struct ImfVirtualTrack {
    std::string kind;  // "MainImageSequence", "MainAudioSequence", "SubtitlesSequence", ...
    std::string id;    // TrackId
    std::vector<ImfResource> resources;  // every segment's, in order (ImfComposition::segments says which are whose)
    std::string language, contentKind;   // sound and timed text (from the descriptors)
    int channels = 0;
    int64_t length() const;  // edit units
};
// A segment of a composition (a reel or an act): its sequences, by their virtual tracks' ids, each the stretch
// [first, end) of that track's resources.
struct ImfSegment {
    std::string id, annotation;
    int64_t start = 0, duration = 0;  // in the composition's edit units, as its picture sequence plays them
    std::map<std::string, std::pair<size_t, size_t>> sequences;
    int repeated = 0;  // sequences of a virtual track that already had one in this segment
};
struct ImfComposition {
    std::string path, id, title, issued;
    uint32_t rateNum = 24, rateDen = 1;
    int width = 0, height = 0, bits = 0;
    uint16_t rsiz = 0;
    std::string colour;  // as ImfSettings::colour, or "aces2065-1" for Application #5 ("" when none of those)
    double masteringPeak = 0;
    // From its ApplicationIdentification: 2 for #2E, 5 for #5, 45 for ProRes, 59 for DPP (ProRes: RDD 59-1's, or TSP
    // 2121-1's before it), 0 for another.
    int application = 2;
    int edition = 0;            // Application #2E: 2026 (ST 2067-21:2026's identification), 2021 (an earlier edition's)
    std::string prores;         // Application ProRes and DPP: the picture's profile (as ImfSettings::prores)
    std::string fields;         // ... and its descriptor's fields, components and range (as ImfSettings has them)
    bool ycbcr444 = false, fullRange = false;
    std::string contentKind, contentKindScope;  // the CPL's ContentKind
    std::string acesAuthoring;  // Application #5: the output transform its pictures were made for
    std::vector<ImfVirtualTrack> tracks;
    std::vector<ImfSegment> segments;  // in order
    std::map<std::string, std::string> descriptors;  // id: the descriptor's RegXML, as written
    const ImfVirtualTrack* picture() const;
};
bool readImfComposition(const std::string& cpl, ImfComposition& out, std::string* error = nullptr);
// A package's composition playlist (the latest issued, when it holds several), or "".
std::string imfCompositionIn(const std::string& folder);
// The track files a package can play, by id: its own and those of the packages in the folders beside it.
std::map<std::string, std::string> imfTrackFiles(const std::string& folder);

// Opens a composition (a CPL file, or a package folder: its latest) as a new sequence: the pictures on V1, each sound
// virtual track on an audio track of its own (the first programme heard, the others muted), each timed text track as a
// caption track, the track files found in its package and those beside it.
// Timed events (ST 2067-206) come back as the sequence's markers, and each segment of several starts at a chapter marker.
// Immersive sound (ADM, else S-ADM, else IAB) comes in as its bed and objects: of the ADM programme `admProgramme` names
// (its audioProgrammeID; "" the first).
ImportResult importImf(Project& p, const std::string& path, const MediaProber& probe = {}, const std::string& admProgramme = {});
// The programmes of a composition's ADM or S-ADM sound (each one's audioProgrammeID and name), to offer when there are
// several; empty when it has no such sound.
std::vector<std::pair<std::string, std::string>> imfAdmProgrammes(const std::string& path, std::string* error = nullptr);
// Whether `path` is an IMF package to open with importImf: a folder with an asset map, an asset map, or a composition
// playlist.
bool isImfPackage(const std::string& path);

// The colour a sequence is mastered in, and whether IMF Application #2E takes its frame rate (24, 23.976, 25, 29.97,
// 30, 50, 59.94, 60, and 120 above HD). At 29.97 and 59.94 a master is padded with black and silence to a multiple of
// five frames, so the sound fills whole frames.
std::string defaultImfColour(const Sequence& s);
bool imfFrameRateAllowed(const Sequence& s);
// The same for a picture of width x height at `fps`; `canonical`, if given, receives the rate as IMF writes it
// (24000/1001 rather than 48000/2002).
bool imfFrameRateAllowed(Rational fps, int width, int height, Rational* canonical = nullptr);
// The picture size for `size` ("sequence", "hd", "uhd", "4k" or "8k", 7680 x 4320), or false (with the reason) when it
// is too large: for Application #2E to `edition` 2026, 8192 x 6224; to 2021 (or 0, another application), 4096 x 3112.
bool imfPictureSize(const Sequence& s, const std::string& size, int& width, int& height, std::string* error = nullptr, int edition = 2026);

// The frames a master of `s` made with `settings` holds (its programme, padded at 29.97 and 59.94); 0 with `error` when
// it cannot be made at that size and rate.
int64_t imfCompositionFrames(const Sequence& s, const ImfSettings& settings, std::string* error = nullptr);

// The name exportImf gives the folder of a package made today: the title and the date ("Title_IMF_20261105"; a
// supplemental package's "_IMF_SUPP_", numbered on when there is one of the day already).
std::string imfFolderName(const ImfSettings& settings);

// Writes the package into a new folder (named after the title and the date) under `parent`. `progress` (0..1) may
// return false to stop (the half-written folder is removed).
bool exportImf(const Project& p, const Sequence& s, const ImfSettings& settings, const std::string& parent, ImfResult* result = nullptr,
               const std::function<bool(double)>& progress = {}, std::string* error = nullptr);

// Checks a package: the asset map, every file at its size, the packing list's hashes, the composition's resources in
// the package (or, for a supplemental, in the packages beside it, against the composition's hashes) with durations
// within them and their essence descriptors listed, every virtual track as long as the picture, the Application #2E, #5
// or ProRes identification, the picture track files JPEG 2000 in an IMF profile (#5: every frame an ACES image container
// with the attributes ST 2065-4 requires, every target frame in its stream; ProRes: RDD 45's profiles, sizes, rates and
// descriptors, every frame's header as the descriptor and Table 3 have it, RDD 44's partitions and five-byte lengths)
// with as many frames as the composition says, the
// sound 24-bit 48 kHz with as many samples, the timed text TTML, Application #2E's pictures within its edition's
// sizes and profiles (8K only to the 2026 edition), and timed events as ST 2067-206 has them (the track files'
// descriptors, durations and rates, one encoding, MIME type and scheme along a virtual track, the Simple Scheme document as
// Annex A has it at the resources' edit rate, the virtual track's parameter set relating it to another track). An
// empty list means it passed; `progress` may return false to stop ("Stopped").
// `advice` (when given) takes what is not a fault but worth knowing: for an Application DPP package, that the DPP's own
// AS-11 metadata (Recommendation DPP003) is absent, and a 5.1 or 7.1 whose channels are not in the customary order.
std::vector<std::string> verifyImf(const std::string& folder, const std::function<bool(double)>& progress = {},
                                   std::vector<std::string>* advice = nullptr);

// Frame `index` of an IMF picture track file decoded to RGB samples: JPEG 2000 at its depth, or ProRes (Application
// ProRes and DPP) at its descriptor's (10 or 12; 4:4:4 decoded at 12), full range whatever its range (QE.1's 64 to 940
// spread to the whole).
bool readImfFrame(const std::string& mxf, int index, std::vector<uint16_t>& rgb, int& width, int& height, int& bits,
                  std::string* error = nullptr);
// Frame `index` of an Application #5 track file as straight RGBA floats (ACES 2065-1), through OpenEXR.
bool readImfAcesFrame(const std::string& mxf, int index, std::vector<float>& rgba, int& width, int& height, std::string* error = nullptr);
// Its target frame `i` decoded to 16-bit RGB, and the track file frame it shows.
bool readImfTargetFrame(const std::string& mxf, int i, std::vector<uint16_t>& rgb, int& width, int& height, int64_t* frame = nullptr,
                        std::string* error = nullptr);
// The output transform an Application #5 master of `s` is named with, and the display and peak it renders for.
std::string imfOutputTransform(const Sequence& s, std::string* display = nullptr, double* peakNits = nullptr);

}  // namespace montage
