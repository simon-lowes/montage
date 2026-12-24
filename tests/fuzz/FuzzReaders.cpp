// Montage fuzzing — every reader of files from outside, each fed a file's bytes (FuzzReaders.h). A reader that takes a
// path is given a file in a scratch folder, named afresh for each input (readers that keep what they read by its path
// would otherwise answer from what they kept). What a reader gives back is used a little (its sizes summed, a project
// written out again), so that what it built is touched too.
#include "FuzzReaders.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QTemporaryDir>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>

#include "core/AafImport.h"
#include "core/AdaptiveHdrMetadata.h"
#include "core/Adr.h"
#include "core/Ale.h"
#include "core/AvidBinImport.h"
#include "core/Captions.h"
#include "core/Cdl.h"
#include "core/Cea708.h"
#include "core/Cfb.h"
#include "core/DawProject.h"
#include "core/EffectPresets.h"
#include "core/GradeGraph.h"
#include "core/Interchange.h"
#include "core/MarkerList.h"
#include "core/Model.h"
#include "core/ProjectIO.h"
#include "core/ReviewPage.h"
#include "core/ScriptCut.h"
#include "core/Teletext.h"
#include "core/Transcript.h"
#include "core/Xlsx.h"
#include "core/Zip.h"
#include "media/DngOpcodes.h"
#include "media/DpxHeader.h"
#include "media/Exr.h"
#include "media/FieldRecorder.h"
#include "media/GainMap.h"
#include "media/JpegXs.h"
#include "media/LottieDocument.h"
#include "media/Mlv.h"
#include "media/Model3D.h"
#include "media/MotionData.h"
#include "media/Pdf.h"
#include "media/ProResRaw.h"
#include "media/Psd.h"
#include "media/SpatialAudio.h"
#include "media/Splats.h"
#include "media/Usd.h"
#include "media/VectorLayers.h"
#include "render/Adm.h"
#include "render/Amf.h"
#include "render/Av1FilmGrain.h"
#include "render/Av1Headers.h"
#include "render/AvidMedia.h"
#include "render/BroadcastMxf.h"
#include "render/Clf.h"
#include "render/DcpFacilities.h"
#include "render/DcpMxf.h"
#include "render/DcpSecurity.h"
#include "render/Dmcvt.h"
#include "render/Fdl.h"
#include "render/Hdr10Plus.h"
#include "render/HrdCheck.h"
#include "render/Iab.h"
#include "render/Iamf.h"
#include "render/Imf.h"
#include "render/ImmersiveTrackFile.h"
#include "render/ImfEvents.h"
#include "render/MonitorCalibration.h"
#include "render/OGraf.h"
#include "render/Processing.h"
#include "render/ProRes.h"
#include "render/ShapeLayers.h"
#include "render/TimeLabels.h"

namespace montage::fuzz {
namespace {

std::string text(const uint8_t* d, size_t n) { return std::string(reinterpret_cast<const char*>(d), n); }

// The scratch folder: in memory where the system has one (/dev/shm), as a fuzzer writes a file for each input.
std::unique_ptr<QTemporaryDir>& scratch() {
    static std::unique_ptr<QTemporaryDir> dir;
    return dir;
}
std::atomic<uint64_t> serial{0};

// The input as a file named "<n>.<ext>" in the scratch folder, removed when this goes.
struct ScratchFile {
    std::string path;
    ScratchFile(const char* ext, const uint8_t* d, size_t n) {
        if (!scratch()) initialize();
        path = scratch()->filePath(QStringLiteral("%1.%2").arg(serial++).arg(QLatin1String(ext))).toStdString();
        std::ofstream f(path, std::ios::binary);
        f.write(reinterpret_cast<const char*>(d), std::streamsize(n));
    }
    ~ScratchFile() { std::remove(path.c_str()); }
    ScratchFile(const ScratchFile&) = delete;
    ScratchFile& operator=(const ScratchFile&) = delete;
};

// What a reader built, touched (and so read by the sanitizers) without being optimised away.
volatile size_t sink = 0;
void touch(size_t v) { sink = sink + v; }

const Rational kFps{25, 1};

// ---- The project file --------------------------------------------------------------------------------------------

void project(const uint8_t* d, size_t n) {
    Project p;
    std::string error;
    if (projectFromJson(text(d, n), p, &error, "/fuzz/in.montage")) {
        // What was read is written out again, as a save after opening would.
        touch(projectToJson(p, "/fuzz/in.montage").size());
    }
}

// ---- Interchange -------------------------------------------------------------------------------------------------

void otio(const uint8_t* d, size_t n) {
    Project p = makeDefaultProject();
    touch(size_t(importOtio(p, text(d, n)).clips));
}
void edl(const uint8_t* d, size_t n) {
    Project p = makeDefaultProject();
    touch(size_t(importEdl(p, text(d, n), kFps).clips));
}
void xmlTimeline(const uint8_t* d, size_t n) {
    Project p = makeDefaultProject();
    touch(size_t(importXmlTimeline(p, text(d, n)).clips));
}
void aaf(const uint8_t* d, size_t n) {
    ScratchFile f("aaf", d, n);
    Project p = makeDefaultProject();
    touch(size_t(importAaf(p, f.path).clips));
}
void avidBin(const uint8_t* d, size_t n) {
    ScratchFile f("avb", d, n);
    Project p = makeDefaultProject();
    touch(importAvidBin(p, f.path).media.size());
}
void ale(const uint8_t* d, size_t n) {
    AleTable t;
    touch(parseAle(text(d, n), t) ? t.rows.size() : 0);
}
void dawProject(const uint8_t* d, size_t n) {
    ScratchFile f("dawproject", d, n);
    Project p = makeDefaultProject();
    touch(size_t(importDawProject(p, f.path).clips));
    DawSession s;
    touch(readDawProjectXml(text(d, n), s) ? s.tracks.size() : 0);
}
void markerList(const uint8_t* d, size_t n) {
    Project p = makeDefaultProject();
    std::vector<Marker> marks;
    touch(parseMarkerList(text(d, n), *p.active(), marks) ? marks.size() : 0);
    std::vector<AdrCue> cues;
    touch(parseAdrCueSheet(text(d, n), *p.active(), cues) ? cues.size() : 0);
}
void screenplay(const uint8_t* d, size_t n) {
    touch(parseFountain(text(d, n)).blocks.size());
    touch(parseScript(text(d, n)).size());
}
void cfb(const uint8_t* d, size_t n) {
    ScratchFile f("cfb", d, n);
    CfbEntry root;
    touch(readCompoundFile(f.path, root) ? root.children.size() : 0);
}
void zip(const uint8_t* d, size_t n) {
    ZipReader z;
    if (!z.open(text(d, n))) return;
    for (const auto& e : z.entries()) {
        std::string out;
        if (z.read(e, out)) touch(out.size());
    }
}
void xlsx(const uint8_t* d, size_t n) {
    std::vector<XlsxSheet> sheets;
    touch(readXlsx(text(d, n), sheets) ? sheets.size() : 0);
}
void presets(const uint8_t* d, size_t n) {
    EffectPreset preset;
    touch(presetFromJson(text(d, n), preset) ? preset.effects.size() : 0);
    SavedCompound compound;
    touch(compoundFromJson(text(d, n), compound) ? 1 : 0);
    Transcript t;
    touch(transcriptFromJson(text(d, n), t) ? t.wordCount() : 0);
}
void reviewNotes(const uint8_t* d, size_t n) {
    std::vector<ReviewNote> notes;
    touch(parseReviewNotes(text(d, n), kFps, notes) ? notes.size() : 0);
    touch(parseReviewDrawing(text(d, n)).size());
    touch(readReviewPage(text(d, n)) ? 1 : 0);
}

// ---- Subtitles and captions --------------------------------------------------------------------------------------

void subtitles(const uint8_t* d, size_t n) {
    std::vector<Caption> out;
    touch(parseSubtitles(text(d, n), kFps, out) ? out.size() : 0);
}
void scc(const uint8_t* d, size_t n) {
    std::vector<Caption> out;
    touch(parseScc(text(d, n), {30000, 1001}, out) ? out.size() : 0);
}
void mcc(const uint8_t* d, size_t n) {
    std::vector<Caption> out;
    touch(parseMcc(text(d, n), {30000, 1001}, out) ? out.size() : 0);
}
void ttml(const uint8_t* d, size_t n) {
    std::vector<Caption> out;
    touch(parseTtml(text(d, n), kFps, out) ? out.size() : 0);
    EbuTtDMetadata meta;
    touch(readEbuTtDMetadata(text(d, n), meta) ? 1 : 0);
}
void stl(const uint8_t* d, size_t n) {
    std::vector<Caption> out;
    touch(parseStl(text(d, n), kFps, out) ? out.size() : 0);
}
void ass(const uint8_t* d, size_t n) {
    std::vector<Caption> out;
    touch(parseAss(text(d, n), kFps, out) ? out.size() : 0);
}
void dcst(const uint8_t* d, size_t n) {
    std::vector<Caption> out;
    DcstInfo info;
    touch(parseDcst(text(d, n), {24, 1}, out, nullptr, &info) ? out.size() : 0);
}

// ---- LUTs and colour ---------------------------------------------------------------------------------------------

void cube(const uint8_t* d, size_t n) {
    ScratchFile f("cube", d, n);
    if (auto lut = loadCubeLut(f.path)) {
        float r = 0.25f, g = 0.5f, b = 0.75f;
        lut->apply(r, g, b);
        touch(lut->data.size());
    }
    forgetCubeLut(f.path);
}
void threeDl(const uint8_t* d, size_t n) {
    if (auto lut = parse3dl(text(d, n))) {
        float r = 0.25f, g = 0.5f, b = 0.75f;
        lut->apply(r, g, b);
        touch(lut->data.size());
    }
}
void clf(const uint8_t* d, size_t n) {
    if (auto t = parseClf(text(d, n))) {
        ScratchFile f("clf", d, n);
        if (auto apply = lutTransform(f.path)) {
            float rgb[3] = {0.25f, 0.5f, 0.75f};
            apply(rgb);
        }
    }
}
void cdl(const uint8_t* d, size_t n) {
    touch(parseCdlXml(text(d, n)).size());
    Cdl c;
    touch(parseCdlSop(text(d, n), c) ? 1 : 0);
}
void amf(const uint8_t* d, size_t n) {
    AmfDocument doc;
    touch(parseAmf(text(d, n), "/fuzz", doc) ? doc.looks.size() : 0);
}
void fdl(const uint8_t* d, size_t n) {
    FdlDocument doc;
    touch(parseFdl(text(d, n), doc) ? doc.contexts.size() : 0);
}
void filmGrainTable(const uint8_t* d, size_t n) {
    std::vector<Av1GrainTableEntry> out;
    touch(parseAv1FilmGrainTable(text(d, n), out) ? out.size() : 0);
}
void hdr10Plus(const uint8_t* d, size_t n) {
    ScratchFile f("json", d, n);
    std::vector<Hdr10PlusScene> scenes;
    touch(readHdr10PlusJson(f.path, scenes) ? scenes.size() : 0);
}

// ---- Containers --------------------------------------------------------------------------------------------------

void mlv(const uint8_t* d, size_t n) {
    ScratchFile f("mlv", d, n);
    MlvInfo info;
    if (!readMlvInfo(f.path, info)) return;
    MlvReader r;
    if (!r.open(f.path)) return;
    std::vector<uint16_t> mosaic;
    for (int i = 0; i < 2; ++i) touch(r.readMosaic(i, mosaic) ? mosaic.size() : 0);
    int pieces = 0;
    r.readSound(0, [&](const int32_t*, size_t frames) {
        touch(frames);
        return ++pieces < 4;
    });
}
void mxf(const uint8_t* d, size_t n) {
    ScratchFile f("mxf", d, n);
    {
        dcp::TrackFileReader r;
        if (r.open(f.path)) {
            std::vector<uint8_t> out;
            for (int64_t i = 0; i < std::min<int64_t>(r.editUnits(), 2); ++i) touch(r.read(i, 0, out) ? out.size() : 0);
            for (uint32_t s : r.streams()) touch(r.readStream(s, out) ? out.size() : 0);
        }
    }
    {
        dcp::ImfTrackReader r;
        touch(r.open(f.path) ? size_t(r.frames()) : 0);
        dcp::ImfTrackReader h;
        touch(h.openHeader(f.path) ? 1 : 0);
    }
    DmcvtTrackFile dmcvt;
    touch(readDmcvtMxf(f.path, dmcvt) ? 1 : 0);
    std::vector<TimeLabel> labels;
    touch(readMxfTimeLabels(f.path, labels) ? labels.size() : 0);
    OpAtomFile atom;
    touch(readOpAtom(f.path, atom) ? 1 : 0);
    AdmScene scene;
    touch(immersiveTrackScene(f.path, scene) ? 1 : 0);
}
void broadcastMxf(const uint8_t* d, size_t n) {
    ScratchFile f("mxf", d, n);
    BroadcastMxfInfo info;
    touch(readBroadcastMxf(f.path, info) ? 1 : 0);
}
void iamf(const uint8_t* d, size_t n) {
    ScratchFile f("iamf", d, n);
    IamfInfo info;
    touch(readIamfInfo(f.path, info) ? 1 : 0);
}
void bwf(const uint8_t* d, size_t n) {
    ScratchFile f("wav", d, n);
    BwfInfo info;
    touch(readBwfInfo(f.path, info) ? 1 : 0);
    FieldRecording rec;
    touch(readFieldRecording(f.path, rec) ? 1 : 0);
}
void adm(const uint8_t* d, size_t n) {
    AdmScene scene;
    touch(parseAdm(text(d, n), scene) ? 1 : 0);
}
void mp4Boxes(const uint8_t* d, size_t n) {
    ScratchFile f("mp4", d, n);
    std::vector<int> map, headLocked;
    bool present = false, n3d = false;
    touch(size_t(readSpatialAudioBox(f.path, &map, &present, &n3d, &headLocked)));
}
void imf(const uint8_t* d, size_t n) {
    ImfComposition c;
    touch(readImfComposition(text(d, n), c) ? 1 : 0);
    std::vector<ImfEvent> events;
    uint32_t num = 0, den = 0;
    touch(parseImfEventsDocument(text(d, n), events, num, den) ? events.size() : 0);
}
void dcpSecurity(const uint8_t* d, size_t n) {
    dcp::CertificateInfo cert;
    touch(dcp::readCertificate(text(d, n), cert) ? 1 : 0);
    dcp::KdmContents kdm;
    touch(dcp::readKdm(text(d, n), {}, kdm) ? 1 : 0);
    Facility facility;
    touch(readFlm(text(d, n), facility) ? 1 : 0);
}

// ---- Stills ------------------------------------------------------------------------------------------------------

void dpx(const uint8_t* d, size_t n) {
    ScratchFile f("dpx", d, n);
    DpxHeader h;
    touch(readDpxHeader(f.path, h) ? 1 : 0);
}
void psd(const uint8_t* d, size_t n) {
    ScratchFile f("psd", d, n);
    PsdInfo info;
    if (!readPsdInfo(f.path, info)) return;
    std::vector<uint16_t> rgba;
    touch(readPsdPixels(f.path, -1, info, rgba) ? rgba.size() : 0);
    if (!info.layers.empty()) touch(readPsdPixels(f.path, 0, info, rgba) ? rgba.size() : 0);
}
void dngOpcodes(const uint8_t* d, size_t n) {
    DngOpcodeList list;
    touch(parseDngOpcodeList(d, n, list) ? list.size() : 0);
    ScratchFile f("dng", d, n);
    DngOpcodeLists lists;
    touch(readDngOpcodeLists(f.path, lists) ? 1 : 0);
}
void exr(const uint8_t* d, size_t n) {
    ScratchFile f("exr", d, n);
    ExrInfo info;
    if (!readExrInfo(f.path, info)) return;
    std::map<std::string, ExrAttribute> attributes;
    touch(readExrAttributes(f.path, attributes) ? attributes.size() : 0);
    // (A display window is a picture's true size however little of it the file holds, a few pixels in an 8K frame, so
    // one of more than 16 million pixels honestly takes a great deal of memory: nothing to find there.)
    if (int64_t(info.width) * info.height > (int64_t(1) << 24)) return;
    int w = 0, h = 0;
    std::vector<ExrCopiedLayer> layers;
    touch(readExrChannels(f.path, w, h, layers) ? layers.size() : 0);
    std::vector<float> rgba;
    touch(readExrLayer(f.path, "", w, h, rgba) ? rgba.size() : 0);
}
void gainMap(const uint8_t* d, size_t n) {
    {
        ScratchFile f("jpg", d, n);
        GainMapJpeg g;
        touch(readGainMapJpeg(f.path, g) ? 1 : 0);
    }
    ScratchFile f("heic", d, n);
    HeifStillInfo info;
    touch(readHeifStill(f.path, info) ? 1 : 0);
    GainMapMetadata meta;
    touch(readGainMapHeif(f.path, &meta) ? 1 : 0);
    AvifCodedItem item;
    touch(readHeifCodedItem(f.path, item) ? 1 : 0);
}
void jxs(const uint8_t* d, size_t n) {
    JxsHeader h;
    touch(readJxsHeader(d, n, h) ? 1 : 0);
}
void acesContainer(const uint8_t* d, size_t n) {
    AcesContainerInfo info;
    std::vector<float> rgba;
    touch(readAcesContainer(d, n, info, &rgba) ? rgba.size() : 0);
}

// ---- 3D ----------------------------------------------------------------------------------------------------------

void model(const char* ext, const uint8_t* d, size_t n) {
    ScratchFile f(ext, d, n);
    Model m;
    if (!loadModel(f.path, m)) return;
    const ModelPose pose = poseModel(m, m.animations.empty() ? -1 : 0, 0.5);
    touch(posedTriangles(m, pose).positions.size());
}
void gltf(const uint8_t* d, size_t n) { model("gltf", d, n); }
void glb(const uint8_t* d, size_t n) { model("glb", d, n); }
void obj(const uint8_t* d, size_t n) { model("obj", d, n); }
void usd(const uint8_t* d, size_t n) {
    usd::Layer layer;
    touch(usd::parseLayer(text(d, n), layer) ? 1 : 0);
}
void splats(const char* ext, const uint8_t* d, size_t n) {
    ScratchFile f(ext, d, n);
    SplatCloud cloud;
    touch(loadSplats(f.path, cloud) ? cloud.count : 0);
}
void ply(const uint8_t* d, size_t n) { splats("ply", d, n); }
void spz(const uint8_t* d, size_t n) { splats("spz", d, n); }

// ---- Documents and graphics --------------------------------------------------------------------------------------

void pdf(const uint8_t* d, size_t n) {
    ScratchFile f("pdf", d, n);
    std::string svg;
    touch(pdfToSvg(f.path, svg) ? svg.size() : 0);
    std::vector<VectorArtLayer> layers;
    touch(readVectorLayers(f.path, layers) ? layers.size() : 0);
}
void svg(const uint8_t* d, size_t n) {
    ScratchFile f("svg", d, n);
    Effect g;
    double w = 0, h = 0;
    std::vector<std::string> notes;
    touch(importSvgShapes(f.path, g, w, h, &notes) ? notes.size() : 0);
    std::vector<VectorArtLayer> layers;
    touch(readVectorLayers(f.path, layers) ? layers.size() : 0);
}
void lottie(const uint8_t* d, size_t n) {
    ScratchFile f("json", d, n);
    std::string json;
    touch(readLottieJson(f.path, json) ? json.size() : 0);
    ScratchFile z("lottie", d, n);
    touch(readLottieJson(z.path, json) ? json.size() : 0);
}
void ograf(const uint8_t* d, size_t n) {
    ScratchFile f("ograf.json", d, n);
    OGrafGraphic g;
    touch(readOGraf(f.path, g) ? 1 : 0);
}

// ---- Coded payloads inside files (camera metadata, codec headers) ------------------------------------------------
// The first byte picks the reader; the rest is its payload.

void payloads(const uint8_t* d, size_t n) {
    if (n < 1) return;
    const uint8_t pick = d[0];
    ++d;
    --n;
    MotionData motion;
    switch (pick % 20) {
    case 0: touch(parseGpmf(d, n, 0, 1, motion)); break;
    case 1: touch(parseCamm(d, n, 0, motion)); break;
    case 2: touch(parseRtmd(d, n, 0, 1, motion)); break;
    case 3: touch(parseDjmd(d, n, 0, 1, 1920, motion)); break;
    case 4: touch(parseCndm(d, n, 0, 1, motion)); break;
    case 5: touch(parseBrawImu(d, n, 0, motion)); break;
    case 6: touch(parseInsta360(d, n, motion)); break;
    case 7: {
        prores::FrameHeader h;
        touch(prores::parseFrameHeader(d, n, h));
        break;
    }
    case 8: {
        ProResRawInfo info;
        touch(parseProResRawFrame(d, n, info));
        break;
    }
    case 9: {
        Av1HeaderReader r;
        const size_t half = n / 2;
        r.configure(d, half);
        std::vector<Av1FrameHeader> frames;
        touch(r.read(d + half, n - half, frames) ? frames.size() : 0);
        break;
    }
    case 10: {
        std::map<int, hrd::Sps> sps;
        sps[0] = hrd::parseH264Sps(d, n);
        touch(size_t(hrd::parseH264Pps(d, n, sps).numSliceGroups));
        break;
    }
    case 11: {
        hrd::Sps s = hrd::parseHevcSps(d, n);
        hrd::parseHevcVpsHrd(d, n, s);
        touch(size_t(hrd::parseHevcPps(d, n).numExtraSliceHeaderBits));
        break;
    }
    case 12: {
        iab::Frame f;
        touch(iab::readFrame(d, n, f));
        break;
    }
    case 13: {
        std::vector<CcTriplet> out;
        touch(parseCdp(d, n, out, false) ? out.size() : 0);
        break;
    }
    case 14: {
        std::vector<TeletextPacket> out;
        touch(parseOp47Sdp(d, n, out) ? out.size() : 0);
        break;
    }
    case 15: {
        AdaptiveHdr md;
        touch(parseAdaptiveHdrT35(d, n, md));
        AdaptiveHdr md2;
        touch(parseAdaptiveHdrPayload(d, n, md2));
        break;
    }
    case 16: {
        HdrSdrLevels l;
        touch(parseHdrSdrLevelsSet(d, n, l));
        break;
    }
    case 17: {
        dcp::J2kHeader h;
        touch(dcp::parseJ2kHeader(d, n, h));
        break;
    }
    case 18: {
        DngOpcodeList list;
        touch(parseDngOpcodeList(d, n, list));
        break;
    }
    default: {
        JxsHeader h;
        touch(readJxsHeader(d, n, h));
        break;
    }
    }
}

const std::vector<Target> kTargets = {
    {"project", "core", "the project file (.montage)", project},
    {"otio", "core", "OpenTimelineIO", otio},
    {"edl", "core", "CMX 3600 EDLs", edl},
    {"xml_timeline", "core", "Final Cut Pro 7 XML and FCPXML", xmlTimeline},
    {"aaf", "core", "AAF", aaf},
    {"avid_bin", "core", "Media Composer bins", avidBin},
    {"ale", "core", "Avid Log Exchange", ale},
    {"dawproject", "core", "DAWproject", dawProject},
    {"marker_list", "core", "marker lists and ADR cue sheets", markerList},
    {"screenplay", "core", "Fountain screenplays and scripts", screenplay},
    {"cfb", "core", "compound files (AAF's container)", cfb},
    {"zip", "core", "ZIP archives", zip},
    {"xlsx", "core", "Excel workbooks", xlsx},
    {"presets", "core", "effect presets, saved compounds and transcripts", presets},
    {"review_notes", "core", "review notes, drawings and pages", reviewNotes},
    {"subtitles", "core", "SRT and WebVTT", subtitles},
    {"scc", "core", "Scenarist captions", scc},
    {"mcc", "core", "MacCaption", mcc},
    {"ttml", "core", "TTML, IMSC and EBU-TT-D", ttml},
    {"stl", "core", "EBU STL", stl},
    {"ass", "core", "ASS and SSA", ass},
    {"dcst", "core", "DCP subtitles", dcst},
    {"cube", "core", ".cube LUTs", cube},
    {"3dl", "core", ".3dl LUTs", threeDl},
    {"clf", "core", "Common LUT Format", clf},
    {"cdl", "core", "ASC CDL (.cdl, .ccc, .cc)", cdl},
    {"amf", "core", "ACES Metadata Files", amf},
    {"fdl", "core", "Framing Decision Lists", fdl},
    {"film_grain_table", "core", "AV1 film grain tables", filmGrainTable},
    {"hdr10plus", "core", "HDR10+ metadata (JSON)", hdr10Plus},
    {"mlv", "media", "Magic Lantern raw video", mlv},
    {"mxf", "media", "MXF track files (DCP, IMF, OP-Atom)", mxf},
    {"broadcast_mxf", "media", "broadcast MXF (AS-11, RDD 9)", broadcastMxf},
    {"iamf", "media", "IAMF", iamf},
    {"bwf", "media", "Broadcast Wave and field recordings", bwf},
    {"adm", "media", "ADM XML", adm},
    {"mp4_boxes", "media", "MP4 spatial audio boxes", mp4Boxes},
    {"imf", "media", "IMF compositions and events", imf},
    {"dcp_security", "media", "certificates, KDMs and facility lists", dcpSecurity},
    {"dpx", "media", "DPX headers", dpx},
    {"psd", "media", "Photoshop documents", psd},
    {"dng_opcodes", "media", "DNG opcode lists", dngOpcodes},
    {"exr", "media", "OpenEXR", exr},
    {"gain_map", "media", "gain-map JPEG and HEIF", gainMap},
    {"jxs", "media", "JPEG XS headers", jxs},
    {"aces_container", "media", "ACES containers", acesContainer},
    {"gltf", "media", "glTF", gltf},
    {"glb", "media", "binary glTF", glb},
    {"obj", "media", "Wavefront OBJ", obj},
    {"usd", "media", "USD layers (usda, usdc)", usd},
    {"ply", "media", "splats in PLY", ply},
    {"spz", "media", "splats in SPZ", spz},
    {"pdf", "media", "PDF", pdf},
    {"svg", "media", "SVG", svg},
    {"lottie", "media", "Lottie", lottie},
    {"ograf", "media", "OGraf manifests", ograf},
    {"payloads", "media", "camera metadata and codec headers inside files", payloads},
};

}  // namespace

const std::vector<Target>& targets() { return kTargets; }

const Target* target(const std::string& name) {
    for (const Target& t : kTargets)
        if (name == t.name) return &t;
    return nullptr;
}

void initialize() {
    static std::once_flag once;
    std::call_once(once, [] {
        if (!QCoreApplication::instance()) {
            // Readers that draw (SVG text, PDF fonts) need a GUI application; offscreen, with no display.
            qputenv("QT_QPA_PLATFORM", "offscreen");
            static int argc = 1;
            static char name[] = "montage-fuzz";
            static char* argv[] = {name, nullptr};
            new QGuiApplication(argc, argv);
        }
        const QString shm = QStringLiteral("/dev/shm");
        const QString base = QDir(shm).exists() ? shm + QStringLiteral("/montage-fuzz-XXXXXX") : QString();
        scratch() = base.isEmpty() ? std::make_unique<QTemporaryDir>() : std::make_unique<QTemporaryDir>(base);
        std::atexit(cleanUp);
    });
}

void cleanUp() { scratch().reset(); }

Replayed replayFound(const std::string& suite, const std::string& dataDir) {
    initialize();
    Replayed r;
    const QDir found(QString::fromStdString(dataDir) + QStringLiteral("/fuzz"));
    for (const QString& name : found.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        const Target* t = target(name.toStdString());
        if (!t) {
            r.error = "tests/data/fuzz/" + name.toStdString() + " is named for no fuzz target";
            return r;
        }
        if (suite != t->suite) continue;
        const QDir dir(found.filePath(name));
        for (const QString& file : dir.entryList(QDir::Files | QDir::Hidden, QDir::Name)) {
            if (file.startsWith(QLatin1Char('.'))) continue;  // (.gitattributes)
            QFile f(dir.filePath(file));
            if (!f.open(QIODevice::ReadOnly)) {
                r.error = "Cannot read " + f.fileName().toStdString();
                return r;
            }
            const QByteArray bytes = f.readAll();
            // (copied to a block of exactly its size, so a read past its end is one a sanitizer sees)
            std::vector<uint8_t> input(bytes.begin(), bytes.end());
            QElapsedTimer clock;
            clock.start();
            t->read(input.data(), input.size());
            if (clock.elapsed() >= r.slowestMs) r.slowestMs = clock.elapsed(), r.slowest = (name + QLatin1Char('/') + file).toStdString();
            ++r.inputs;
        }
    }
    return r;
}

}  // namespace montage::fuzz
