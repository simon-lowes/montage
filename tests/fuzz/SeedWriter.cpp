// Montage fuzzing — montage_fuzz_seeds <folder>: a first input for each fuzz target, written with Montage's own writers
// where it has one (a short project exported as each interchange, caption, LUT, colour and container format), and
// small hand-made files of the formats it only reads. run-fuzz.sh starts each target from these, from what tests/data
// holds (seeds.txt) and from the inputs earlier runs found. A writer that fails leaves its target to its other seeds.
#include <QCoreApplication>
#include <QDir>
#include <QGuiApplication>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include "../PsdWriter.h"
#include "core/Ale.h"
#include "core/Captions.h"
#include "core/Cdl.h"
#include "core/DawProject.h"
#include "core/EditOps.h"
#include "core/Interchange.h"
#include "core/MarkerList.h"
#include "core/Model.h"
#include "core/ProjectIO.h"
#include "core/Xlsx.h"
#include "media/Decoder.h"
#include "media/DngOpcodes.h"
#include "media/Exr.h"
#include "media/Splats.h"
#include "render/AafExport.h"
#include "render/Adm.h"
#include "render/Amf.h"
#include "render/AvidMedia.h"
#include "render/Dmcvt.h"
#include "render/Hdr10Plus.h"
#include "render/LutExport.h"
#include "render/PaperworkOutput.h"
#include "render/Processing.h"

using namespace montage;
namespace fs = std::filesystem;

namespace {

fs::path out;
int written = 0, failed = 0;

fs::path folder(const std::string& target) {
    const fs::path f = out / target;
    fs::create_directories(f);
    return f;
}

void put(const std::string& target, const std::string& name, const std::string& bytes) {
    std::ofstream f(folder(target) / name, std::ios::binary);
    f.write(bytes.data(), std::streamsize(bytes.size()));
    ++written;
}

void note(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "montage_fuzz_seeds: %s could not be written\n", what);
    ++failed;
}

std::string readAll(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// A small project: a colour clip and a title on V1, a cut between them, the test speech on A1, markers and captions.
Project sampleProject(const std::string& dataDir) {
    Project p = makeDefaultProject();
    Sequence& s = *p.active();
    s.fps = Rational{25, 1};
    edit::overwrite(p, s, {TrackKind::Video, 0}, makeGeneratorClip(p, "color", 50));
    Clip second = makeGeneratorClip(p, "color", 25);
    second.start = 50;
    edit::overwrite(p, s, {TrackKind::Video, 0}, second);
    MediaItem speech;
    if (probeMedia(dataDir + "/jfk.wav", speech)) {
        speech.id = p.newId();
        p.media.push_back(speech);
        edit::overwrite(p, s, {TrackKind::Audio, 0}, makeClip(p, speech, TrackKind::Audio, s));
    }
    auto marker = [](FrameTime t, FrameTime d, const char* name) {
        Marker m;
        m.t = t, m.duration = d, m.name = name;
        return m;
    };
    s.markers = {marker(10, 5, "Intro, part 1"), marker(60, 0, "Chapter two")};
    auto caption = [](FrameTime a, FrameTime b, const char* text) {
        Caption c;
        c.start = a, c.end = b, c.text = text;
        return c;
    };
    CaptionTrack captions;
    captions.captions = {caption(0, 25, "Ask not what your country\ncan do for you"), caption(30, 60, "but what you can do")};
    captions.captions[1].italic = true;
    s.captionTracks.push_back(captions);
    return p;
}

// A Magic Lantern recording of two 16 x 8 frames (14-bit, packed) and a little sound, as test_media's writer makes them.
std::string magicLantern() {
    std::string b;
    auto u8 = [&](int v) { b.push_back(char(v)); };
    auto u16 = [&](int v) { u8(v & 0xFF), u8((v >> 8) & 0xFF); };
    auto u32 = [&](uint32_t v) { u16(int(v & 0xFFFF)), u16(int(v >> 16)); };
    auto u64 = [&](uint64_t v) { u32(uint32_t(v)), u32(uint32_t(v >> 32)); };
    auto str = [&](const std::string& s, size_t n) { std::string t = s; t.resize(n, '\0'); b += t; };
    auto block = [&](const char* type, size_t payload, uint64_t ts) {
        b.append(type, 4);
        u32(uint32_t(16 + payload));
        u64(ts);
    };
    const int W = 16, H = 8, bpp = 14;
    b += "MLVI";
    u32(52), str("v2.0", 8), u64(0xC0FFEE), u16(0), u16(1), u32(0), u16(1), u16(1), u32(2), u32(0), u32(25000), u32(1000);
    block("RAWI", 164, 0);
    u16(W), u16(H), u32(1), u32(0), u32(H), u32(W), u32(W * bpp / 8), u32(W * H * bpp / 8), u32(bpp), u32(2048), u32(15000);
    for (int i = 0; i < 4; ++i) u32(0);
    u32(0), u32(0), u32(H), u32(W), u32(0), u32(0), u32(0x02010100), u32(21);
    for (int v : {6722, -635, -963, -4287, 12460, 2028, -908, 2162, 5668}) u32(uint32_t(v)), u32(10000);
    u32(1100);
    block("IDNT", 68, 0);
    str("Canon EOS 5D Mark III", 32), u32(0x80000285), str("012345", 32);
    block("WAVI", 16, 0);
    u16(1), u16(2), u32(48000), u32(48000 * 4), u16(4), u16(16);
    const size_t frameBytes = size_t(W) * H * bpp / 8;
    for (int f = 0; f < 2; ++f) {
        block("VIDF", 20 + frameBytes, uint64_t(f) * 40000);
        u32(uint32_t(f)), u16(0), u16(0), u16(0), u16(0), u32(8), str("", 8);
        for (size_t i = 0; i < frameBytes; ++i) u8(int((i * 37 + f) & 0xFF));
        block("AUDF", 8 + 64, uint64_t(f) * 40000);
        u32(uint32_t(f)), u32(0);
        for (int i = 0; i < 64; ++i) u8(i * 3);
    }
    return b;
}

// A DPX file's 2048-byte header (big-endian, 10-bit RGB) and a few pixels.
std::string dpxFile() {
    std::string b(2048 + 64, '\0');
    auto be32 = [&](size_t at, uint32_t v) {
        for (int i = 0; i < 4; ++i) b[at + size_t(i)] = char((v >> (24 - 8 * i)) & 0xFF);
    };
    auto be16 = [&](size_t at, int v) { b[at] = char((v >> 8) & 0xFF), b[at + 1] = char(v & 0xFF); };
    b.replace(0, 4, "SDPX");
    be32(4, 2048);
    b.replace(8, 4, "V2.0");
    be32(16, uint32_t(b.size()));
    be32(24, 1664), be32(28, 384);
    be16(768, 0), be16(770, 1);
    be32(772, 4), be32(776, 4);
    b[800] = char(50), b[801] = char(6), b[802] = char(6), b[803] = char(10);  // RGB, the transfer and colorimetry, 10-bit
    be16(804, 1), be16(806, 0);
    be32(808, 2048);
    b.replace(1620, 24, std::string("01:00:00:00\0", 12) + std::string(12, '\0'));
    be32(1920, 0x01000000);
    return b;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "montage_fuzz_seeds <folder>\n");
        return 2;
    }
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    out = argv[1];
    fs::create_directories(out);
    const std::string data = MONTAGE_TEST_DATA_DIR;
    const fs::path tmp = out / "tmp";
    fs::create_directories(tmp);

    Project p = sampleProject(data);
    const Sequence& s = *p.active();

    // The project file and interchange.
    put("project", "sample.montage", projectToJson(p, (tmp / "sample.montage").string()));
    put("presets", "sample.montage", projectToJson(p));
    put("otio", "sample.otio", exportOtio(p, s));
    put("edl", "sample.edl", exportEdl(p, s));
    put("edl", "markers.edl", markersToResolveEdl(s));
    put("xml_timeline", "fcp7.xml", exportFcp7Xml(p, s));
    put("xml_timeline", "fcpx-115.fcpxml", exportFcpXml(p, s));
    put("xml_timeline", "fcpx-110.fcpxml", exportFcpXml(p, s, "1.10"));
    put("marker_list", "markers.csv", markersToCsv(s));
    put("marker_list", "locators.txt", markersToAvidLocators(s));
    put("marker_list", "cues.csv", "Cue,Start,End,Character,Line\nA1,01:00:01:00,01:00:02:00,Sam,\"Hello, there\"\n");
    {
        std::string why;
        const fs::path aaf = tmp / "sample.aaf";
        const bool ok = exportAaf(p, s, aaf.string(), nullptr, {}, nullptr, &why);
        note(ok, "AAF");
        if (ok) {
            put("aaf", "sample.aaf", readAll(aaf));
            put("cfb", "sample.aaf", readAll(aaf));
        }
        const fs::path daw = tmp / "sample.dawproject";
        const bool dawOk = exportDawProject(p, s, daw.string(), nullptr, &why);
        note(dawOk, "DAWproject");
        if (dawOk) {
            put("dawproject", "sample.dawproject", readAll(daw));
            put("zip", "sample.dawproject", readAll(daw));
        }
    }
    {
        AleTable ale;
        ale.heading = {{"FIELD_DELIM", "TABS"}, {"VIDEO_FORMAT", "1080"}, {"FPS", "25"}};
        ale.columns = {"Name", "Start", "End", "Tape", "ASC_SOP", "ASC_SAT"};
        ale.rows = {{"A001C001", "01:00:00:00", "01:00:10:00", "A001", "(1.1 1 0.9)(0 0 0.01)(1 1 1)", "0.9"}};
        put("ale", "sample.ale", writeAle(ale));
    }
    {
        XlsxSheet sheet;
        sheet.name = "Cues";
        sheet.rows = {{XlsxCell{"Cue"}, XlsxCell{"Start"}}, {XlsxCell{"A1"}, XlsxCell::num(2.5)}};
        const std::string xlsx = writeXlsx({sheet});
        put("xlsx", "sample.xlsx", xlsx);
        put("zip", "sample.xlsx", xlsx);
        const fs::path pdf = tmp / "table.pdf";
        note(writeTablePdf(sheet, "Cues", pdf.string()), "PDF");
        if (fs::exists(pdf)) put("pdf", "table.pdf", readAll(pdf));
    }
    put("screenplay", "scene.fountain",
        "Title: Seeds\n\nINT. KITCHEN - DAY\n\nSAM enters.\n\nSAM\n(quietly)\nAsk not.\n\n> CUT TO:\n\nEXT. GARDEN - NIGHT\n\n"
        "ANA ^\nWhat?\n\n[[a note]]\n");
    put("review_notes", "notes.json",
        R"({"title":"Cut 3","notes":[{"time":"01:00:01:00","author":"Sam","text":"Fix the colour","replies":[{"author":"Ana","text":"Done"}],)"
        R"("drawing":[{"colour":"#ff0000","width":3,"points":[[0.1,0.2],[0.3,0.4]]}]}]})");

    // Captions in every format Montage writes, and a DCP subtitle document.
    for (const char* ext : {"srt", "vtt"}) put("subtitles", std::string("sample.") + ext, exportCaptions(s.captionTracks[0], s, ext));
    put("scc", "sample.scc", exportCaptions(s.captionTracks[0], s, "scc"));
    put("mcc", "sample.mcc", exportCaptions(s.captionTracks[0], s, "mcc"));
    for (const char* ext : {"ttml", "ebu-tt-d", "imsc-1.3"}) put("ttml", std::string("sample.") + ext, exportCaptions(s.captionTracks[0], s, ext));
    put("stl", "sample.stl", exportCaptions(s.captionTracks[0], s, "stl"));
    put("ass", "sample.ass", exportCaptions(s.captionTracks[0], s, "ass"));
    put("dcst", "sample.xml",
        R"(<?xml version="1.0" encoding="UTF-8"?>)"
        R"(<SubtitleReel xmlns="http://www.smpte-ra.org/schemas/428-7/2014/DCST"><Id>urn:uuid:0b8e6e5a-1b8a-4a8e-9b1d-2f3a4b5c6d7e</Id>)"
        R"(<ContentTitleText>Seeds</ContentTitleText><IssueDate>2026-12-01T00:00:00Z</IssueDate><ReelNumber>1</ReelNumber>)"
        R"(<Language>en</Language><EditRate>24 1</EditRate><TimeCodeRate>24</TimeCodeRate><StartTime>00:00:00:00</StartTime>)"
        R"(<SubtitleList><Font ID="f" Size="42"><Subtitle SpotNumber="1" TimeIn="00:00:01:00" TimeOut="00:00:02:12" FadeUpTime="00:00:00:00" )"
        R"(FadeDownTime="00:00:00:00"><Text Valign="bottom" Vposition="10" Halign="center">Ask not</Text></Subtitle></Font>)"
        R"(</SubtitleList></SubtitleReel>)");

    // LUTs and colour.
    {
        Lut3D lut;
        lut.size = 3;
        for (int b = 0; b < 3; ++b)
            for (int g = 0; g < 3; ++g)
                for (int r = 0; r < 3; ++r) lut.data.insert(lut.data.end(), {r / 2.0f, g / 2.0f * 0.9f, b / 2.0f});
        const fs::path cube = tmp / "sample.cube";
        note(writeCubeLut(lut, cube.string(), "Seeds"), "cube");
        if (fs::exists(cube)) put("cube", "sample.cube", readAll(cube));
        put("cube", "1d.cube", "TITLE \"ramp\"\nLUT_1D_SIZE 3\nDOMAIN_MIN 0 0 0\nDOMAIN_MAX 1 1 1\n0 0 0\n0.5 0.4 0.5\n1 1 1\n");
    }
    {
        std::string text = "3DMESH\nMesh 1 12\n0 4095\n";
        for (int r = 0; r < 2; ++r)
            for (int g = 0; g < 2; ++g)
                for (int b = 0; b < 2; ++b) text += std::to_string(r * 4095) + " " + std::to_string(g * 4000) + " " + std::to_string(b * 4095) + "\n";
        put("3dl", "sample.3dl", text);
    }
    {
        Cdl c;
        c.id = "A001C001";
        c.slope[0] = 1.1, c.offset[2] = 0.01, c.power[1] = 0.95, c.saturation = 0.9;
        put("cdl", "sample.cdl", writeCdlXml({c}, CdlFormat::Cdl));
        put("cdl", "sample.ccc", writeCdlXml({c, c}, CdlFormat::Ccc));
        put("cdl", "sample.cc", writeCdlXml({c}, CdlFormat::Cc));
    }
    {
        AmfDocument amf;
        amf.description = "Seeds";
        amf.clipName = "A001C001";
        put("amf", "sample.amf", writeAmf(amf));
    }
    put("film_grain_table", "sample.tbl",
        "filmgrn1\nE 0 9223372036854775807 1 7391 1\n\tp 0 6 0 8 0 1 128 192 256 128 192 256\n\tsY 2 0 20 255 20\n\tsCb 0\n\tsCr 0\n"
        "\tcY 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n\tcCb 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n"
        "\tcCr 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n");
    {
        Hdr10PlusScene scene;
        scene.end = 50;
        scene.maxScl[0] = scene.maxScl[1] = scene.maxScl[2] = 800;
        scene.average = 120;
        for (int i = 0; i < 7; ++i) scene.percentiles[i] = 10.0 * (i + 1);
        const fs::path json = tmp / "hdr10plus.json";
        note(writeHdr10PlusJson(json.string(), {scene}, 0, 50), "HDR10+ JSON");
        if (fs::exists(json)) put("hdr10plus", "sample.json", readAll(json));
    }

    // Containers.
    put("mlv", "sample.mlv", magicLantern());
    {
        HdrSdrLevels levels;
        levels.duration = 4;
        const fs::path mxf = tmp / "dmcvt.mxf";
        note(writeDmcvtMxf(mxf.string(), {24, 1}, 4, {levels}, {}), "DMCVT MXF");
        if (fs::exists(mxf)) put("mxf", "dmcvt.mxf", readAll(mxf));
        AudioBuffer sound;
        sound.sampleRate = 48000;
        sound.channels = 2;
        sound.samples.resize(2 * 4800);
        for (size_t i = 0; i < sound.samples.size(); ++i) sound.samples[i] = float((i % 97) / 97.0 - 0.5);
        const fs::path atom = tmp / "atom.mxf";
        note(writeOpAtomSound(atom.string(), sound, 0, {25, 1}, "01:00:00:00", "Clip", "Tape"), "OP-Atom");
        if (fs::exists(atom)) {
            put("mxf", "atom.mxf", readAll(atom));
            put("broadcast_mxf", "atom.mxf", readAll(atom));
        }
        const fs::path bwf = tmp / "adm.wav";
        AdmSettings adm;
        adm.title = "Seeds";
        note(exportAdmBwf(p, s, adm, bwf.string()), "ADM BWF");
        if (fs::exists(bwf)) put("bwf", "adm.wav", readAll(bwf));
    }
    put("adm", "sample.xml",
        R"(<?xml version="1.0"?><ebuCoreMain xmlns="urn:ebu:metadata-schema:ebucore"><coreMetadata><format><audioFormatExtended>)"
        R"(<audioProgramme audioProgrammeID="APR_1001" audioProgrammeName="Main"><audioContentIDRef>ACO_1001</audioContentIDRef></audioProgramme>)"
        R"(<audioContent audioContentID="ACO_1001" audioContentName="Bed"><audioObjectIDRef>AO_1001</audioObjectIDRef></audioContent>)"
        R"(<audioObject audioObjectID="AO_1001" audioObjectName="Bed"><audioPackFormatIDRef>AP_00010002</audioPackFormatIDRef>)"
        R"(<audioTrackUIDRef>ATU_00000001</audioTrackUIDRef><audioTrackUIDRef>ATU_00000002</audioTrackUIDRef></audioObject>)"
        R"(<audioObject audioObjectID="AO_1002" audioObjectName="Bird"><audioPackFormatIDRef>AP_00031001</audioPackFormatIDRef>)"
        R"(<audioTrackUIDRef>ATU_00000003</audioTrackUIDRef></audioObject><audioPackFormat audioPackFormatID="AP_00031001" typeDefinition="Objects">)"
        R"(<audioChannelFormatIDRef>AC_00031001</audioChannelFormatIDRef></audioPackFormat><audioChannelFormat audioChannelFormatID="AC_00031001" )"
        R"(audioChannelFormatName="Bird" typeDefinition="Objects"><audioBlockFormat audioBlockFormatID="AB_00031001_00000001" rtime="00:00:00.00000" )"
        R"(duration="00:00:05.00000"><position coordinate="azimuth">30</position><position coordinate="elevation">10</position>)"
        R"(<position coordinate="distance">1</position></audioBlockFormat></audioChannelFormat></audioFormatExtended></format></coreMetadata></ebuCoreMain>)");
    {
        // An MP4 whose movie holds a video track with an spatial audio box ("SA3D") after it, as cameras write one.
        auto box = [](const char* type, const std::string& body) {
            const uint32_t n = uint32_t(8 + body.size());
            std::string b{char(n >> 24), char(n >> 16), char(n >> 8), char(n)};
            return b + std::string(type, 4) + body;
        };
        const std::string sa3d = box("SA3D", std::string("\0\0\0\0\x04", 5) + std::string("\0\0\0\0", 4) + std::string("\0\0\0\x04\0\0\0\0\0\0\0\x01\0\0\0\x02\0\0\0\x03", 20));
        const std::string mp4a = box("mp4a", std::string(28, '\0') + sa3d);
        const std::string stsd = box("stsd", std::string("\0\0\0\0\0\0\0\x01", 8) + mp4a);
        const std::string trak = box("trak", box("mdia", box("hdlr", std::string(8, '\0') + "soun" + std::string(12, '\0')) +
                                                          box("minf", box("stbl", stsd))));
        put("mp4_boxes", "spatial.mp4", box("ftyp", "isom\0\0\0\0isom") + box("moov", trak));
    }
    put("imf", "events.xml",
        R"(<?xml version="1.0"?><TimedEvents xmlns="http://www.smpte-ra.org/ns/2067-xx"><EditRate>24 1</EditRate>)"
        R"(<Event id="M1" begin="0" duration="24" type="marker">FFOC</Event></TimedEvents>)");

    // Stills.
    put("dpx", "sample.dpx", dpxFile());
    {
        TestPsdLayer layer;
        layer.name = "Layer 1";
        layer.right = 8, layer.bottom = 4;
        layer.compression = 1;
        layer.pixel = [](int x, int y) { return std::array<uint16_t, 4>{uint16_t(x * 8000), uint16_t(y * 9000), 30000, 65535}; };
        const fs::path psd = tmp / "sample.psd";
        note(testpsd::write(QString::fromStdString(psd.string()), 8, 4, 8, false, {layer},
                            [](int x, int y) { return std::array<uint16_t, 4>{uint16_t(x * 8000), uint16_t(y * 9000), 30000, 65535}; }),
             "PSD");
        if (fs::exists(psd)) put("psd", "sample.psd", readAll(psd));
    }
    {
        DngOpcodeList list;
        DngOpcode warp;
        warp.id = 1;  // WarpRectilinear: one plane, six coefficients and the centre
        warp.version = 0x01030000;
        warp.params.assign(4 + 6 * 8 + 16, 0);
        warp.params[3] = 1;
        list.push_back(warp);
        const std::vector<uint8_t> bytes = dngOpcodeListBytes(list);
        put("dng_opcodes", "warp.bin", std::string(bytes.begin(), bytes.end()));
        put("payloads", "dng.bin", std::string(1, char(18)) + std::string(bytes.begin(), bytes.end()));
    }
    {
        const int w = 4, h = 2;
        ExrOutLayer rgba;
        rgba.channels = {"R", "G", "B", "A"};
        for (int i = 0; i < w * h; ++i) rgba.data.insert(rgba.data.end(), {i / 8.0f, 0.5f, 1.0f - i / 8.0f, 1.0f});
        ExrOutLayer depth;
        depth.name = "depth";
        depth.channels = {"Z"};
        depth.fullFloat = true;
        depth.data.assign(size_t(w * h), 2.5f);
        for (const char* compression : {"none", "zip", "piz"}) {
            const fs::path exr = tmp / (std::string("sample-") + compression + ".exr");
            note(writeExr(exr.string(), w, h, {rgba, depth}, compression, {{"framesPerSecond", "25"}}), "EXR");
            if (fs::exists(exr)) put("exr", exr.filename().string(), readAll(exr));
        }
        std::vector<uint8_t> aces;
        note(writeAcesContainer(w, h, rgba.data.data(), true, aces), "ACES container");
        put("aces_container", "sample.exr", std::string(aces.begin(), aces.end()));
    }

    // 3D.
    put("obj", "square.obj", "# a square\nmtllib none.mtl\no square\nv 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
                             "vn 0 0 1\nusemtl red\nf 1/1/1 2/2/1 3/3/1\nf 1/1/1 3/3/1 4/4/1\n");
    {
        SplatCloud cloud;
        cloud.count = 3;
        cloud.shDegree = 1;
        cloud.positions = {0, 0, 0, 1, 0, 0, 0, 1, 0};
        cloud.scales = {0.1f, 0.1f, 0.1f, 0.2f, 0.1f, 0.1f, 0.1f, 0.3f, 0.1f};
        cloud.rotations = {0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1};
        cloud.opacities = {1, 0.5f, 0.25f};
        cloud.colors = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        cloud.sh.assign(3 * 3 * 3, 0.01f);
        for (const char* name : {"sample.ply", "sample.spz", "sample.glb"}) {
            const fs::path f = tmp / name;
            note(saveSplats(cloud, f.string()), name);
            if (!fs::exists(f)) continue;
            const std::string ext = f.extension().string().substr(1);
            put(ext == "glb" ? "glb" : ext, name, readAll(f));
        }
    }

    // Documents and graphics.
    put("lottie", "sample.json",
        R"({"v":"5.7.4","fr":25,"ip":0,"op":50,"w":64,"h":64,"nm":"Seeds","layers":[{"ty":4,"nm":"Box","ip":0,"op":50,"st":0,)"
        R"("ks":{"o":{"a":0,"k":100},"p":{"a":1,"k":[{"t":0,"s":[10,10,0]},{"t":50,"s":[50,50,0]}]}},)"
        R"("shapes":[{"ty":"rc","p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[10,10]},"r":{"a":0,"k":0}},{"ty":"fl","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100}}]},)"
        R"({"ty":5,"nm":"Title","ip":0,"op":50,"st":0,"ks":{},"t":{"d":{"k":[{"s":{"t":"Hello","s":24,"f":"Sans","fc":[1,1,1]},"t":0}]}}}]})");
    {
        // (GPMF: a device holding a stream holding one gyro sample, three 16-bit numbers; the first byte picks the reader)
        auto bytes = [](std::initializer_list<int> b) { std::string o; for (int c : b) o += char(c); return o; };
        std::string gpmf = bytes({0});
        gpmf += "DEVC" + bytes({0, 1, 0, 24}) + "STRM" + bytes({0, 1, 0, 16}) + "GYRO" + bytes({0x73, 6, 0, 1});
        gpmf += bytes({0, 1, 0, 2, 0, 3, 0, 0});
        put("payloads", "gpmf.bin", gpmf);
    }

    fs::remove_all(tmp);
    std::fprintf(stderr, "montage_fuzz_seeds: %d seeds written in %s; %d writers failed\n", written, out.string().c_str(), failed);
    return 0;
}
