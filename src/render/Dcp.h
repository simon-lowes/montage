// Montage — Digital Cinema Packages (DaVinci Resolve Studio's DCP export; Premiere, Final Cut and Avid send films to
// DCP-o-matic or easyDCP): a sequence as the SMPTE DCP a cinema server plays and a festival asks for.
//
// The picture is rendered at 2K or 4K in the chosen container (Flat 1998 x 1080, Scope 2048 x 858 or the full
// 2048 x 1080, each twice the size at 4K), both eyes of a stereoscopic sequence for 3D (ST 429-10), the sequence's
// frame fitted inside it on black; turned from the sequence's colour space into DCI X'Y'Z' (CIE XYZ of
// the display light with its white kept, scaled for 48 cd/m^2 at 52.37 and encoded with a 2.6 power, 12 bits); and
// compressed to JPEG 2000 codestreams in the DCI 2K or 4K profile (OpenJPEG's cinema mode, which keeps every frame under
// the 250 Mbit/s limit), several frames at a time. The sound is the sequence's mix at 48 kHz in 24 bits: 5.1, or
// 7.1 DS from a 7.1 sequence, a stereo mix on the left and right channels. Both go into SMPTE track files
// (render/DcpMxf.h), described by a Composition Playlist (ST 429-7, with the ST 429-16 metadata the SMPTE Bv2.1
// profile asks for), a Packing List with each file's SHA-1 (ST 429-8), an Asset Map and a Volume Index (ST 429-9), in
// a folder named by the Digital Cinema Naming Convention. 23.976 and 29.97 sequences play at 24 and 30, the sound
// following, as cinema servers need whole frame rates; 50 and 59.94/60 ones at 25 and 30 from every other frame.
//
// The older Interop packaging can be made instead of SMPTE's, for servers and festivals that still ask for it: MXF
// Interop track files (Interop's operational pattern and descriptor labels, the essence in the header partition, a 3D
// file known by its codestreams' rate), the Interop composition, packing list and asset map (ASSETMAP and VOLINDEX),
// "IOP" in the name, at 24, 25 or 48 frames a second; its subtitles are Interop subtitle XML with the font beside it.
// Interop packages are not encrypted or signed here (an Interop KDM is not made).
//
// A caption track can go with it as subtitles shown on screen or closed captions for viewers' own devices: ST 428-7
// XML with an embedded font in an ST 429-5 track file (render/DcpMxf.h), or burned into the picture. The package can
// be encrypted (ST 429-6) for a release: each track file under a content key of its own, the composition and packing
// list signed by Montage's certificate chain, and the keys kept in a DKDM (a KDM to Montage itself) from which the KDMs
// for cinemas' servers are made (render/DcpSecurity.h). The Bv2.1 rules for subtitles and codestreams are kept, and
// verifyDcp checks them as libdcp's and ClairMeta's checks do.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/Model.h"

namespace montage {

struct ColorSpace;
struct Image;

struct DcpSettings {
    std::string title;                // what the film is called (the folder and the CPL take their name from it)
    std::string kind = "feature";     // feature, short, trailer, teaser, advertisement, test, transitional, rating, psa
    std::string container = "flat";   // "flat" (1998 x 1080), "scope" (2048 x 858), "full" (2048 x 1080)
    std::string resolution = "2k";    // "2k", or "4k" (twice the size each way: 3996 x 2160, 4096 x 1716, 4096 x 2160)
    std::string language = "en";      // the audio's (RFC 5646)
    std::string territory = "XX";     // where it will be shown (ISO 3166; XX: international)
    std::string issuer = "Montage";   // who made the package
    std::string studio, facility;     // short codes for the name (ISDCF: e.g. "DI", "MTG"); left out when empty
    int fps = 0;                      // 24, 25, 30 or 48; 0: the sequence's, to the nearest
    bool inOut = false;               // only In to Out
    int threads = 0;                  // JPEG 2000 encoders at once (0: one per processor core)
    bool stereo = false;              // stereoscopic 3D: both eyes of a stereoscopic sequence (at 2K, as DCI defines it)
    // 4K stereoscopic, outside DCI: DCI defines 3D at 2K only and cinema servers commonly refuse 4K 3D, so `stereo` at
    // 4K is refused unless this is asked for too. Each eye is then held to half the DCI 250 Mbit/s (OpenJPEG only).
    bool stereo4kOutsideDci = false;
    std::string standard = "smpte";   // "smpte", or "interop" (the older packaging: see above)
    Id subtitles = 0;                 // a caption track's id: its captions go with the picture (0: none)
    bool closedCaptions = false;      // as closed captions (for viewers' own devices) instead of subtitles on screen
    bool burnIn = false;              // the subtitles drawn into the picture instead of a track of their own
    std::string subtitleLanguage;     // RFC 5646; empty: the caption track's
    bool encrypt = false;             // encrypted track files that KDMs open (needs a build with OpenSSL)
    bool sign = true;                 // the composition and packing list signed (when the build has OpenSSL)
    std::string certificates;         // the signer's chain folder; empty: Montage's own (dcp::signerFolder)
    std::string dkdms;                // where an encrypted package's DKDM goes; empty: Montage's (dcp::dkdmFolder)
    // Immersive sound beside the 5.1 or 7.1: the mix's beds and objects (render/Adm.h ImmersiveMix) as an IAB track
    // (SMPTE ST 429-18, Application Profile 1), the main sound then in ST 429-19's 16 channels with the FSK sync signal
    // that keeps the immersive sound in step in channel 14.
    bool immersive = false;
    // A render farm's segments (render/RenderFarm): with codeTo above codeFrom, only DCP frames [codeFrom, codeTo) are
    // coded, as JPEG 2000 codestreams into the folder `codestreams` (codestreamFile's names, a 3D frame's right eye
    // "-R"), and nothing else is written; with `codestreams` alone, the package is made with the pictures coded there.
    // An encrypted package's codestreams are sealed (dcp::seal) for `codestreamCertificate`, the PEM certificate of the
    // signer's leaf as the sender has it, and opened by the joining node with that leaf's private key: they are never in
    // the clear in the farm's folder. Each is bound to the farm job `codestreamJob` (the join's id), its segment of
    // `codestreamSegments` (the frames split evenly), its frame and eye, so none can be swapped for another's. Every
    // codestream must be in the DCI profile: a segment coded by FFmpeg's own encoder (no OpenJPEG) fails, and so does a
    // package made from a codestream that is not.
    std::string codestreams;
    int64_t codeFrom = 0, codeTo = 0;
    std::string codestreamCertificate;
    std::string codestreamJob;
    int codestreamSegments = 0;
};

struct DcpResult {
    std::string folder;        // the DCP
    std::string name;          // its Digital Cinema Naming Convention name (the folder's and the CPL title)
    std::string cpl;           // the Composition Playlist's file
    int64_t frames = 0;
    int fps = 24;
    int width = 0, height = 0;  // the picture container
    int channels = 6;           // the main sound's soundfield (5.1 or 7.1; in 16 channels with an immersive track)
    bool immersive = false;     // an IAB track: its bed channels and objects
    int iabBedChannels = 0, iabObjects = 0;
    // In the DCI profile (false: coded by FFmpeg without OpenJPEG, or 4K 3D, which DCI does not define: each eye coded as
    // a 4K picture, but the package outside the profile; most servers will refuse either).
    bool cinemaProfile = true;
    bool stereo = false, encrypted = false, signedPackage = false;
    bool interop = false;       // an Interop package
    int subtitleCount = 0;      // subtitles (or closed captions) in the track, burned in or not
    std::string cplId;          // the composition's UUID (what KDMs name)
    std::string dkdm;           // an encrypted package's DKDM file
    // The sound's Leq(M) (ISO 21727, surrounds 3 dB down), and the limit its kind is held to: 85 for a trailer or
    // teaser (TASA), 82 for an advertisement (SAWA), else 0.
    double leqm = 0;
    double leqmLimit = 0;
    bool overLoudnessLimit() const { return leqmLimit > 0 && leqm > leqmLimit + 0.05; }
};

// The Leq(M) limit for a DCP's content kind: 85 for trailers and teasers, 82 for advertisements, else 0.
double dcpLeqmLimit(const std::string& kind);

// The container sizes (at 2K or 4K), the one that suits a sequence's shape (Scope from 2:1, else Flat), and the DCP
// rate for it.
bool dcpContainer(const std::string& container, int& width, int& height, bool fourK = false);
std::string defaultDcpContainer(const Sequence& s);
int dcpFrameRate(const Sequence& s, int requested);
// How many sequence frames make a DCP frame at `rate`: 2 for 50 and 60 (59.94) at 25 and 30, else 1.
int dcpFrameStep(const Sequence& s, int rate);
// The DCP frames a package of `s` made with `settings` holds (0 when the range is empty).
int64_t dcpPackageFrames(const Sequence& s, const DcpSettings& settings);
// "Title_FTR_F_EN-XX_XX_51_2K_DI_20261009_MTG_SMPTE_OV": title in camel case (14 characters at most), content kind,
// aspect, language and subtitles, territory, audio ("51-IAB" with an immersive track), resolution, studio, date,
// facility, standard ("SMPTE" or "IOP"), package type (the ISDCF Digital Cinema Naming Convention; studio and facility
// only when given).
std::string dcpName(const DcpSettings& settings, int channels, const std::string& date);
// The name exportDcp gives the folder of a package of `s` made today (dcpName with the sequence's channels and its
// subtitles' language).
std::string dcpFolderName(const Sequence& s, const DcpSettings& settings);

// A picture (the sequence's colour, `space`) as DCI X'Y'Z' codes, three per pixel, as a DCP's frames take them: rows
// across the cores (`threads` 0, the shared pool; 1, the calling thread; more, threads of their own). `direct` works
// each code out with the 2.6 power itself rather than its table (for tests: they give the same codes).
void dcpXyzCodes(const Image& img, const ColorSpace& space, std::vector<uint16_t>& out, int threads = 0, bool direct = false);

// Writes the DCP into a new folder named dcpName() under `parent`. `progress` (0..1) may return false to stop (the
// half-written folder is removed).
bool exportDcp(const Project& p, const Sequence& s, const DcpSettings& settings, const std::string& parent, DcpResult* result = nullptr,
               const std::function<bool(double)>& progress = {}, std::string* error = nullptr);

// Checks a DCP as a server or festival would: the asset map and volume index, every file present at its size, the
// packing list's hashes, each composition's assets in the packing list with durations within them, the picture
// track files readable as JPEG 2000 X'Y'Z' at a DCI size with as many frames as the composition says and within
// 250 Mbit/s, the sound 24-bit 48 kHz. An empty list means it passed.
// `progress` (0..1) may return false to stop (the list then ends with "Stopped"). Also: signatures, encrypted track
// files against the keys the composition names, every codestream against the Bv2.1 rules (checkDciCodestream), 3D
// pictures' two eyes, subtitles read back (their own id, the font, the language, closed captions' 3 lines of 32
// characters). `advice` gets what Bv2.1 recommends but servers play anyway (subtitles from 4 seconds in, at least 15
// frames each and 2 apart, lines of 52 characters at most).
std::vector<std::string> verifyDcp(const std::string& folder, const std::function<bool(double)>& progress = {},
                                   std::vector<std::string>* advice = nullptr);

// Frame `index` of a DCP picture track file decoded to 12-bit X'Y'Z' (three per pixel), for checks and tests: the
// right eye's with `eye` 1, decrypted with `key` (16 bytes) when the file is encrypted.
bool readDcpFrame(const std::string& mxf, int index, std::vector<uint16_t>& xyz, int& width, int& height, std::string* error = nullptr,
                  const uint8_t* key = nullptr, int eye = 0);

// The Bv2.1 rules for a DCI codestream (libdcp's checks): the 2K or 4K profile, one tile, 12-bit X'Y'Z', CPRL with
// one layer, 32 x 32 code-blocks and the profile's precincts, guard bits (1 at 2K, 2 at 4K), the tile parts, a TLM
// marker, and 4K's one POC marker. Empty when it keeps them.
std::vector<std::string> checkDciCodestream(const uint8_t* data, size_t size);

// A screen KDMs are made for (render/DcpFacilities: a cinema's screen from its FLM, or one added by hand): the
// server's (security manager's) leaf certificate the keys are encrypted to, and the thumbprints of the suite's other
// devices (its projector, link decryptors and so on), which go into the KDM's AuthorizedDeviceInfo (ST 430-1).
struct KdmScreen {
    std::string cinema, screen;
    std::string certificate;                  // the server's chain or leaf, PEM (a chain's leaf: the one not a certificate authority)
    std::vector<std::string> trustedDevices;  // base64 SHA-1 thumbprints (ST 430-2); empty: any device
    std::string timeZone;                     // IANA ("Europe/Paris"): the window is written in it; empty: offsetMinutes
};

// KDMs for an encrypted DCP, made from its DKDM: one for each cinema server certificate (PEM text, or a file of it),
// and one for each screen, the keys valid from `notBefore` to `notAfter` (seconds since the epoch). Server
// certificates' KDMs go into `folder`; screens' into a folder of their cinema's in it, each cinema's also zipped beside
// that folder ("KDM_<title>_<cinema>_<date>.zip"), as distributors send them. The window must sit inside the DKDM's
// and that of each certificate of each server's chain given, and each server's key must be allowed to encipher keys, or
// nothing is made.
struct KdmRequest {
    std::string dkdm;                     // the DKDM file (exportDcp's DcpResult::dkdm)
    std::vector<std::string> recipients;  // the servers' leaf certificates
    std::vector<KdmScreen> screens;
    int64_t notBefore = 0, notAfter = 0;
    int offsetMinutes = 0;                // the time zone the window is written in
    std::string folder;
    std::string annotation;
    std::string certificates;             // the signer's chain folder (as for exportDcp)
};
// `files`: every KDM made (recipients' first, then the screens' in order); `zips`: one for each cinema, in order.
bool makeKdms(const KdmRequest& request, std::vector<std::string>* files = nullptr, std::string* error = nullptr,
              std::vector<std::string>* zips = nullptr);

}  // namespace montage
