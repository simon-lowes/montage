// Engine tests: keyframes, timecode, edit operations, undo, project I/O.
#include <QtTest>
#include <QElapsedTimer>
#include <QThread>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QImage>
#include <cmath>
#include <functional>
#include <map>
#include <set>
#include <tuple>
#include <random>

#include <QDomDocument>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "core/LinearSolve.h"
#include "core/Ale.h"
#include "core/FilmCount.h"
#include "core/Paperwork.h"
#include "core/Xlsx.h"
#include <QtEndian>
#include <cstring>
#ifdef Q_OS_LINUX
#include <fcntl.h>
#endif
#include "core/Cdl.h"
#include "core/TranscriptCorrect.h"
#include "core/SpellCheck.h"
#include "core/ColorGroups.h"
#include "core/CompositeGraph.h"
#include "core/ShaderProgram.h"
#include "core/Interpretation.h"
#include "core/Ambisonics.h"
#include "core/SpokenSearch.h"
#include "core/OnScreenText.h"
#include "core/AutoTag.h"
#include "core/StoredAnalysis.h"
#include "core/StarterPack.h"
#include "core/Automation.h"
#include "core/CaptionTools.h"
#include "core/ClipAnimation.h"
#include "core/Captions.h"
#include "core/SdhCaptions.h"
#include "core/Cea708.h"
#include "CcFeed.h"
#include "core/Teletext.h"
#include "core/ColorWarp.h"
#include "core/Bleep.h"
#include "core/Cfb.h"
#include "core/Chapters.h"
#include "core/ChapterSuggest.h"
#include "core/Checkerboard.h"
#include "core/EditOps.h"
#include "core/GraphicsTemplate.h"
#include "core/Storyboard.h"
#include "core/GradeVersions.h"
#include "core/GradeGraph.h"
#include "core/EffectPresets.h"
#include "core/Effects.h"
#include "core/History.h"
#include "core/Interchange.h"
#include "render/XmlCanonical.h"
#include "core/MarkerList.h"
#include "core/ReviewPage.h"
#include "core/MergeClips.h"
#include "core/KeyframeEdit.h"
#include "core/MaskPath.h"
#include "core/MediaLog.h"
#include "core/Multicam.h"
#include "core/TimelineCompare.h"
#include "core/ProjectMerge.h"
#include "core/Reconform.h"
#include "core/Adr.h"
#include "core/Provenance.h"
#include "core/LensProfile.h"
#include "core/AudioDescription.h"
#include "core/TakeLanes.h"
#include "core/TrackGroups.h"
#include <QProcess>
#include <QDir>
#include <QTemporaryFile>
#include <QSysInfo>
#include <QCoreApplication>
#include <QRegularExpression>
#include "core/ProjectIO.h"
#include "core/ProjectLock.h"
#include "core/Production.h"
#include "core/ProjectTemplates.h"
#include "core/ProposedEdit.h"
#include "IdeaHarness.h"
#include "render/CutRecipes.h"
#include "render/Highlights.h"
#include "core/SimpleStory.h"
#include "media/Decoder.h"
#include "render/Compositor.h"
#include "render/SampleProject.h"
#include "core/FaceIndex.h"
#include "core/ScriptCut.h"
#include "core/Surround.h"
#include "core/Transcript.h"
#include "core/Slate.h"
#include "core/TranscriptEdit.h"
#include "core/Zip.h"
#include "core/G2p.h"
#include "control/Hui.h"
#include "control/Osc.h"
#include "control/SpeedEditor.h"
#include "control/Hid.h"
#include "control/MackieControl.h"
#include "control/Midi.h"
#include "control/MidiMap.h"
#include "core/MidiMaps.h"
#include "audio/Sampler.h"
#include "render/Titles.h"

using namespace montage;
using namespace montage::edit;

namespace {

const TrackRef V1{TrackKind::Video, 0};
const TrackRef V2{TrackKind::Video, 1};
const TrackRef A1{TrackKind::Audio, 0};

// Project with one 30 fps sequence and a 10 s A/V media item (no file needed).
std::string readData(const char* name) {
    QFile f(QStringLiteral(MONTAGE_TEST_DATA_DIR "/") + name);
    return f.open(QIODevice::ReadOnly) ? f.readAll().toStdString() : std::string();
}

struct Fixture {
    Project p = makeDefaultProject();
    Id media = 0;
    Fixture() {
        MediaItem m;
        m.id = p.newId();
        m.kind = MediaKind::Video;
        m.name = "clip.mov";
        m.path = "/nonexistent/clip.mov";
        m.duration = 10.0;
        m.width = 1920;
        m.height = 1080;
        m.fps = {30, 1};
        m.hasVideo = m.hasAudio = true;
        media = m.id;
        p.media.push_back(m);
    }
    Sequence& s() { return *p.active(); }
    Track& v1() { return *trackAt(s(), V1); }
    Track& a1() { return *trackAt(s(), A1); }
    // Places a video-only clip [start, start+len) with source in-point `in`.
    Id put(TrackRef t, FrameTime start, FrameTime len, double in = 0) {
        Clip c = makeClip(p, *p.findMedia(media), t.kind, s());
        c.start = start;
        c.duration = len;
        c.sourceIn = in;
        auto r = overwrite(p, s(), t, c);
        return r.created.at(0);
    }
};

}  // namespace

// Simple mode's story row (core/SimpleStory.h): a cut at 25 fps with three videos with sound (10, 8 and 6 seconds), a
// still, a song and a voice recording, none of them placed.
struct SimpleFixture {
    Project p;
    Id seq = 0, a = 0, b = 0, c = 0, still = 0, song = 0, voice = 0;
    SimpleFixture() {
        Sequence s = makeSequence(p, "Cut", 1920, 1080, Rational{25, 1});
        seq = s.id;
        p.sequences.push_back(s);
        p.activeSequence = seq;
        a = add("a.mov", MediaKind::Video, 10);
        b = add("b.mov", MediaKind::Video, 8);
        c = add("c.mov", MediaKind::Video, 6);
        still = add("still.png", MediaKind::Image, 0);
        song = add("song.wav", MediaKind::Audio, 120);
        voice = add("voice.wav", MediaKind::Audio, 20);
    }
    Id add(const char* name, MediaKind kind, double duration) {
        MediaItem m;
        m.id = p.newId();
        m.kind = kind;
        m.name = name;
        m.path = std::string("/nonexistent/") + name;
        m.duration = duration;
        m.hasVideo = kind != MediaKind::Audio;
        m.hasAudio = kind != MediaKind::Image;
        m.width = 1920;
        m.height = 1080;
        m.fps = {25, 1};
        p.media.push_back(m);
        return m.id;
    }
    Sequence& s() { return *p.findSequence(seq); }
    // The media each story clip plays, in order.
    std::vector<Id> order() {
        std::vector<Id> out;
        for (const simple::RowClip& r : simple::storyOf(p, s()).story) out.push_back(edit::clipById(s(), r.clip)->mediaId);
        return out;
    }
    // Each story clip's sound is linked to it, starts and ends with it and plays the same media from the same place;
    // no gaps between story clips.
    bool inStep() {
        FrameTime at = 0;
        for (const simple::RowClip& r : simple::storyOf(p, s()).story) {
            const Clip* v = edit::clipById(s(), r.clip);
            const Clip* snd = edit::clipById(s(), r.sound);
            if (v->start != at) return false;
            at = v->end();
            if (!snd) continue;
            if (snd->linkGroup != v->linkGroup || !v->linkGroup || snd->start != v->start || snd->duration != v->duration ||
                snd->mediaId != v->mediaId || std::fabs(snd->sourceIn - v->sourceIn) > 1e-9)
                return false;
        }
        return true;
    }
};

class TestCore : public QObject {
    Q_OBJECT
    QTemporaryDir settingsDir_;  // (this run's own settings: initTestCase)

private slots:
    void initTestCase() {
        // Settings of their own, in a file in a folder of this run's own: nothing the tests save (the dismissed ideas,
        // idea preferences) reaches the user's settings, nor do the user's settings change what the tests find. The
        // system's own store on Windows and macOS is not moved by setPath, so the default format is a file.
        QVERIFY(settingsDir_.isValid());
        QSettings::setDefaultFormat(QSettings::IniFormat);
        for (auto format : {QSettings::NativeFormat, QSettings::IniFormat})
            QSettings::setPath(format, QSettings::UserScope, settingsDir_.filePath(QStringLiteral("settings")));
    }

    void coreSettingsOwn() {
        // The settings Montage keeps (organisation and application "Montage") are read from this run's own folder.
        QSettings s(QSettings::defaultFormat(), QSettings::UserScope, QStringLiteral("Montage"), QStringLiteral("Montage"));
        QVERIFY2(s.fileName().startsWith(settingsDir_.path()), qPrintable(s.fileName()));
        s.setValue(QStringLiteral("test/own"), 1);
        s.sync();
        QVERIFY(QFileInfo::exists(s.fileName()));
        s.remove(QStringLiteral("test/own"));
    }

    void xlsxRoundTrip() {
        XlsxSheet a;
        a.name = "Music Cue Sheet";
        a.rows = {{"Cue", "Title", "Seconds"},
                  {XlsxCell::num(1), "Café, \"live\"", XlsxCell::num(12.5)},
                  {XlsxCell::num(2), "Line one\nline two", ""},
                  {XlsxCell::num(3), "<b>&amp;</b>", XlsxCell::num(-0.04)}};
        a.widths = {6, 30, 9};
        XlsxSheet b;
        b.name = "Second";
        b.header = false;
        b.rows = {{"x"}, {"", "", "far right"}};
        const std::string bytes = writeXlsx({a, b});
        std::vector<XlsxSheet> back;
        std::string err;
        QVERIFY2(readXlsx(bytes, back, &err), err.c_str());
        QCOMPARE(back.size(), size_t(2));
        QCOMPARE(QString::fromStdString(back[0].name), QString("Music Cue Sheet"));
        QCOMPARE(back[0].rows.size(), a.rows.size());
        for (size_t r = 0; r < a.rows.size(); ++r)
            for (size_t c = 0; c < a.rows[r].size(); ++c) {
                // An empty cell reads back as none (or an empty one).
                const XlsxCell got = c < back[0].rows[r].size() ? back[0].rows[r][c] : XlsxCell();
                QVERIFY2(got == a.rows[r][c], qPrintable(QStringLiteral("row %1 column %2: %3").arg(r).arg(c).arg(QString::fromStdString(got.text))));
            }
        QCOMPARE(back[0].rows[1][2].value, 12.5);
        QCOMPARE(back[1].rows.size(), size_t(2));
        QCOMPARE(QString::fromStdString(back[1].rows[1].back().text), QString("far right"));
        QCOMPARE(back[1].rows[1].size(), size_t(3));  // the cell in column C stays in column C
        QCOMPARE(xlsxColumn(0), std::string("A"));
        QCOMPARE(xlsxColumn(27), std::string("AB"));
        // Not a workbook.
        QVERIFY(!readXlsx("PK not really", back, &err));
        // What XML cannot carry is left out (a malformed byte read as a replacement character); long names are cut
        // on a character, and names differing only in case are told apart.
        XlsxSheet odd;
        odd.name = "Ünïcödé names that run on far too long for a sheet";
        odd.rows = {{std::string("a\xEF\xBF\xBF" "b\x01" "c\xC3"), "\xF0\x9F\x8E\xB5 music"}};
        XlsxSheet lower = a;
        lower.name = "music cue sheet";
        QVERIFY2(readXlsx(writeXlsx({a, lower, odd}), back, &err), err.c_str());
        QCOMPARE(back.size(), size_t(3));
        QVERIFY(back[1].name != back[0].name);
        QCOMPARE(QString::fromStdString(back[2].name).size(), qsizetype(31));
        QCOMPARE(QString::fromStdString(back[2].rows[0][0].text), QString::fromUtf8("abc\xEF\xBF\xBD"));
        QCOMPARE(QString::fromStdString(back[2].rows[0][1].text), QString::fromUtf8("\xF0\x9F\x8E\xB5 music"));
        // A row past a workbook's last is refused, not allocated.
        {
            ZipReader in;
            QVERIFY(in.open(writeXlsx({b})));
            ZipWriter out;
            for (const char* name : {"[Content_Types].xml", "_rels/.rels", "xl/workbook.xml", "xl/_rels/workbook.xml.rels", "xl/styles.xml"}) {
                std::string part;
                QVERIFY(in.read(name, part));
                out.add(name, part);
            }
            out.add("xl/worksheets/sheet1.xml", "<?xml version=\"1.0\"?><worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
                                                 "<sheetData><row r=\"2000000000\"><c r=\"A2000000000\" t=\"inlineStr\"><is><t>x</t></is></c></row>"
                                                 "</sheetData></worksheet>");
            QVERIFY(!readXlsx(out.finish(), back, &err));
            QVERIFY2(QString::fromStdString(err).contains("rows past"), err.c_str());
        }
    }

    void musicCueSheet() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        s.fps = {24, 1};
        s.audioTracks.resize(3);
        auto music = [&](const char* name) {
            MediaItem m;
            m.id = p.newId();
            m.kind = MediaKind::Audio;
            m.hasAudio = true;
            m.duration = 120;
            m.name = name;
            m.path = std::string("/music/") + name + ".flac";
            p.media.push_back(m);
            return m.id;
        };
        const Id a = music("Opening"), b = music("Chase"), c = music("Sting"), speech = music("Interview");
        auto place = [&](int track, Id media, FrameTime at, FrameTime length, double sourceIn, const char* role) {
            Clip clip;
            clip.id = p.newId();
            clip.mediaId = media;
            clip.start = at;
            clip.duration = length;
            clip.sourceIn = sourceIn;
            clip.role = role;
            s.audioTracks[size_t(track)].clips.push_back(clip);
        };
        // The opening cut into twice (a jump in the music, then a half-second gap): one cue of 300 frames.
        place(0, a, 0, 100, 0, "Music");
        place(0, a, 100, 100, 480, "Music");
        place(0, a, 212, 88, 600, "Music");
        // The chase runs on under a picture cut: one cue.
        place(0, b, 300, 240, 0, "Music");
        Clip shot1, shot2;
        shot1.id = p.newId(), shot1.start = 250, shot1.duration = 150;
        shot2.id = p.newId(), shot2.start = 400, shot2.duration = 200;
        s.videoTracks[0].clips = {shot1, shot2};
        // The sting has no role, but its tags say it is music.
        place(1, c, 700, 120, 0, "");
        // Dialogue is not music; a muted track is not heard.
        place(1, speech, 0, 600, 0, "Dialogue");
        place(2, b, 900, 100, 0, "Music");
        s.audioTracks[2].muted = true;
        for (MediaItem& m : p.media)
            if (m.id == b) m.metadata[cueMetadataKey("publisher")] = "Own Publishing";  // the panel's word over the tag
        const MusicTagReader tags = [&](const MediaItem& m) -> std::map<std::string, std::string> {
            if (m.id == a) return {{"composer", "A. Writer"}, {"publisher", "Alpha Music"}, {"isrc", "GBAAA2600001"}};
            if (m.id == b) return {{"title", "The Chase"}, {"composer", "B. Writer"}, {"publisher", "Beta Music"}};
            if (m.id == c) return {{"composer", "C. Writer"}, {"publisher", "Gamma Music"}};
            return {};
        };
        const std::vector<MusicCue> cues = musicCues(p, s, tags);
        QCOMPARE(cues.size(), size_t(3));
        QCOMPARE(cues[0].mediaId, a);
        QCOMPARE(cues[0].in, FrameTime(0));
        QCOMPARE(cues[0].duration(), FrameTime(300));
        QCOMPARE(cues[0].clips, 3);
        QCOMPARE(QString::fromStdString(cues[0].fields.at("title")), QString("Opening"));  // its file's name
        QCOMPARE(QString::fromStdString(cues[0].fields.at("composer")), QString("A. Writer"));
        QCOMPARE(QString::fromStdString(cues[0].fields.at("isrc")), QString("GBAAA2600001"));
        QCOMPARE(cues[1].mediaId, b);
        QCOMPARE(cues[1].in, FrameTime(300));
        QCOMPARE(cues[1].duration(), FrameTime(240));
        QCOMPARE(QString::fromStdString(cues[1].fields.at("title")), QString("The Chase"));
        QCOMPARE(QString::fromStdString(cues[1].fields.at("publisher")), QString("Own Publishing"));
        QCOMPARE(cues[2].mediaId, c);
        QCOMPARE(cues[2].duration(), FrameTime(120));
        QCOMPARE(QString::fromStdString(cues[2].fields.at("publisher")), QString("Gamma Music"));
        QCOMPARE(QString::fromStdString(cues[2].use), QString("background"));
        // As a table: the duration as timecode and in seconds.
        const XlsxSheet t = cueSheetTable(cues, s);
        QCOMPARE(t.rows.size(), size_t(4));
        QCOMPARE(QString::fromStdString(t.rows[2][14].text), QString("00:00:10:00"));
        QCOMPARE(t.rows[2][15].value, 10.0);
        // A wrong tag blanked by the panel stays blank.
        for (MediaItem& m : p.media)
            if (m.id == c) m.metadata[cueMetadataKey("publisher")] = "";
        QCOMPARE(QString::fromStdString(musicCues(p, s, tags)[2].fields.at("publisher")), QString());
        // Marked not music, the sting is gone; a muted role takes the rest.
        for (MediaItem& m : p.media)
            if (m.id == c) m.metadata[kCueMusic] = "no";
        QCOMPARE(musicCues(p, s, tags).size(), size_t(2));
        edit::setRoleMuted(s, "Music", true);
        QVERIFY(musicCues(p, s, tags).empty());
        // CSV quotes what needs it.
        XlsxSheet q;
        q.rows = {{"a,b", "say \"hi\"", "plain"}};
        QCOMPARE(tableCsv(q), std::string("\"a,b\",\"say \"\"hi\"\"\",plain\r\n"));
    }

    void dialogueListAndCcsl() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        s.fps = {24, 1};
        s.filmGauge = "35mm-4perf";
        auto footage = [&](const char* name, const char* scene, float faceHeight, bool looked) {
            MediaItem m;
            m.id = p.newId();
            m.kind = MediaKind::Video;
            m.hasVideo = true;
            m.duration = 60;
            m.name = name;
            m.path = std::string("/shoot/") + name + ".mov";
            if (scene) m.metadata["scene"] = scene;
            if (looked) {
                auto faces = std::make_shared<FaceIndex>();
                faces->step = 1;
                if (faceHeight > 0)
                    for (int i = 0; i < 60; ++i) {
                        FaceIndex::Face f;
                        f.time = i;
                        f.h = faceHeight;
                        faces->faces.push_back(f);
                    }
                m.faces = faces;
            }
            p.media.push_back(m);
            return m.id;
        };
        const Id close = footage("close", "12", 0.42f, true), mid = footage("mid", "12", 0.18f, true),
                 wide = footage("wide", "13", 0, true), unknown = footage("unknown", "13", 0, false);
        for (MediaItem& m : p.media)
            if (m.id == wide) m.shots.push_back({0, 60, "A street at night"});
        // Dialogue in the close-up's transcript, two speakers.
        auto t = std::make_shared<Transcript>();
        TranscriptSegment one, two;
        one.speaker = 0;
        one.words = {{0.5, 0.9, "Where", 1}, {1.0, 1.3, "were", 1}, {1.4, 1.8, "you?", 1}};
        two.speaker = 1;
        two.words = {{2.5, 2.8, "Out.", 1}};
        t->segments = {one, two};
        t->speakerNames = {"Anna", "Ben"};
        for (MediaItem& m : p.media)
            if (m.id == close) m.transcript = t;
        auto shot = [&](Id media, FrameTime at, FrameTime length) {
            Clip c;
            c.id = p.newId();
            c.mediaId = media;
            c.start = at;
            c.duration = length;
            c.name = p.findMedia(media)->name;
            s.videoTracks[0].clips.push_back(c);
        };
        shot(close, 0, 96);     // 4 s
        shot(mid, 96, 48);
        shot(wide, 144, 72);
        shot(unknown, 216, 40);
        CaptionTrack subs;
        Caption cap;
        cap.start = 12, cap.end = 44, cap.text = "Where were you?";
        subs.captions.push_back(cap);
        s.captionTracks.push_back(subs);

        const std::vector<DialogueEntry> list = dialogueList(p, s);
        // Scene 12, two lines, scene 13 (with the shot's description).
        QCOMPARE(list.size(), size_t(4));
        QCOMPARE(int(list[0].kind), int(DialogueEntry::Kind::Scene));
        QCOMPARE(QString::fromStdString(list[0].text), QString("SCENE 12"));
        QCOMPARE(list[0].out, FrameTime(144));
        QCOMPARE(QString::fromStdString(list[1].speaker), QString("Anna"));
        QCOMPARE(QString::fromStdString(list[1].text), QString("Where were you?"));
        QCOMPARE(list[1].in, FrameTime(12));
        QCOMPARE(list[1].out, FrameTime(44));  // 1.8 s, rounded up
        QCOMPARE(QString::fromStdString(list[2].speaker), QString("Ben"));
        QCOMPARE(list[2].in, FrameTime(60));
        QCOMPARE(QString::fromStdString(list[3].text), QString("SCENE 13"));
        QCOMPARE(QString::fromStdString(list[3].description), QString("A street at night"));
        const std::string script = asBroadcastScript(list, s);
        QVERIFY(script.find("00:00:00:12  ANNA\n") != std::string::npos);
        QVERIFY(script.find("SCENE 13 - A street at night") != std::string::npos);

        const std::vector<CcslShot> shots = ccsl(p, s);
        QCOMPARE(shots.size(), size_t(4));
        QCOMPARE(QString::fromStdString(shots[0].shotSize), QString("CU"));
        QCOMPARE(QString::fromStdString(shots[1].shotSize), QString("MS"));
        QCOMPARE(QString::fromStdString(shots[2].shotSize), QString("WS"));
        QCOMPARE(QString::fromStdString(shots[3].shotSize), QString());  // faces never looked for
        // 16 frames to the foot: the second shot from 6+00 to its last frame 8+15, 3 feet long.
        QCOMPARE(QString::fromStdString(shots[1].footageIn), QString("6+00"));
        QCOMPARE(QString::fromStdString(shots[1].footageOut), QString("8+15"));
        QCOMPARE(QString::fromStdString(shots[1].length), QString("3+00"));
        QCOMPARE(shots[0].dialogue.size(), size_t(2));
        QCOMPARE(shots[0].subtitles.size(), size_t(1));
        QCOMPARE(QString::fromStdString(shots[2].description), QString("A street at night"));
        // 16 mm counts 40 frames to the foot.
        QCOMPARE(QString::fromStdString(ccsl(p, s, "16mm")[1].footageIn), QString("2+16"));
        const XlsxSheet table = ccslTable(shots, s);
        QCOMPARE(table.rows.size(), size_t(5));
        QCOMPARE(QString::fromStdString(table.rows[1][8].text), QString("Anna: Where were you?\nBen: Out."));
        // A shot played on across a cut in the clip is one shot.
        Sequence& seq = *p.active();
        Clip second = seq.videoTracks[0].clips[1];
        seq.videoTracks[0].clips[1].duration = 20;
        second.id = p.newId();
        second.start = 116;
        second.duration = 28;
        second.sourceIn = 20;
        seq.videoTracks[0].clips.push_back(second);
        QCOMPARE(ccsl(p, seq).size(), size_t(4));
    }

    void numbersAndStressForSpeech() {
        QCOMPARE(numberWords(0), std::string("zero"));
        QCOMPARE(numberWords(42), std::string("forty-two"));
        QCOMPARE(numberWords(1200), std::string("one thousand, two hundred"));
        QCOMPARE(numberWords(1000001), std::string("one million and one"));
        QCOMPARE(numberWords(-7), std::string("minus seven"));
        QCOMPARE(ordinalWords(3), std::string("third"));
        QCOMPARE(ordinalWords(21), std::string("twenty-first"));
        QCOMPARE(ordinalWords(40), std::string("fortieth"));
        QCOMPARE(ordinalWords(112), std::string("one hundred and twelfth"));
        QCOMPARE(yearWords(2026), std::string("twenty twenty-six"));
        QCOMPARE(yearWords(1905), std::string("nineteen oh-five"));
        QCOMPARE(yearWords(2005), std::string("two thousand and five"));
        QCOMPARE(yearWords(1900), std::string("nineteen hundred"));
        QCOMPARE(yearWords(2000), std::string("two thousand"));
        // misaki's stress moves: marks go before their vowel.
        QCOMPARE(applyStress("hələ", 2), std::string("hˈələ"));
        QCOMPARE(applyStress("ˈhOm", -1), std::string("ˌhOm"));
        QCOMPARE(applyStress("ˈhOm", -2), std::string("hOm"));
        QCOMPARE(applyStress("bˌæk", 1), std::string("bˈæk"));
        QCOMPARE(applyStress("mm", 2), std::string("mm"));  // no vowel, nothing to stress
        // Unknown words sounded out, the first syllable stressed.
        QCOMPARE(spellingToPhonemes("zorblat"), std::string("zˈɔɹblæt"));
        QCOMPARE(spellingToPhonemes("chime"), std::string("ʧˈIm"));
    }

    void graphicsTemplates() {
        // A lower third: a title (text, colour, bold, alignment, size published), a graded logo (its picture and the
        // grade's saturation published) on the track above.
        Project p = makeDefaultProject();
        Sequence& outer = *p.active();
        Sequence g;
        g.id = p.newId();
        g.name = "Lower Third";
        g.width = outer.width, g.height = outer.height, g.fps = outer.fps;
        g.videoTracks.resize(2);
        for (Track& t : g.videoTracks) t.id = p.newId();
        Clip title;
        title.id = p.newId();
        title.duration = 90;
        title.generator = makeEffect(p, "title");
        g.videoTracks[0].clips.push_back(title);
        MediaItem logo, other, sound;
        for (MediaItem* m : {&logo, &other, &sound}) m->id = p.newId();
        logo.kind = other.kind = MediaKind::Image;
        logo.name = "logo.png", logo.path = "/nowhere/logo.png";
        other.name = "other.png", other.path = "/nowhere/other.png";
        sound.kind = MediaKind::Audio, sound.path = "/nowhere/a.wav";
        p.media.push_back(logo), p.media.push_back(other), p.media.push_back(sound);
        Clip pic;
        pic.id = p.newId();
        pic.mediaId = logo.id;
        pic.duration = 90;
        Effect grade = makeEffect(p, "color_correct");
        pic.effects.push_back(grade);
        g.videoTracks[1].clips.push_back(pic);
        // What each setting publishes as.
        QCOMPARE(fieldFor(g, title.id, 0, "text")->kind, std::string("text"));
        QCOMPARE(fieldFor(g, title.id, 0, "font")->kind, std::string("text"));
        QCOMPARE(fieldFor(g, title.id, 0, "color")->kind, std::string("color"));
        QCOMPARE(fieldFor(g, title.id, 0, "bold")->kind, std::string("toggle"));
        QCOMPARE(fieldFor(g, title.id, 0, "align")->kind, std::string("choice"));
        QCOMPARE(fieldFor(g, title.id, 0, "size")->kind, std::string("number"));
        QCOMPARE(fieldFor(g, title.id, title.generator.id, "size")->effect, Id(0));  // the generator by its id too
        QCOMPARE(fieldFor(g, pic.id, grade.id, "saturation")->effect, grade.id);
        QVERIFY(!fieldFor(g, title.id, 0, "no_such_setting"));
        QVERIFY(!fieldFor(g, 999999, 0, "text"));
        QVERIFY(!fieldFor(g, pic.id, 0, "text"));  // no generator
        QCOMPARE(mediaFieldFor(p, g, pic.id)->kind, std::string("media"));
        QVERIFY(!mediaFieldFor(p, g, title.id));
        // Published, with ids from their labels, kept apart; the same setting twice refused.
        std::string id;
        QVERIFY(publishField(g, *fieldFor(g, title.id, 0, "text", "Name"), &id).ok);
        QCOMPARE(id, std::string("name"));
        QVERIFY(publishField(g, *fieldFor(g, title.id, 0, "color", "Name Colour"), &id).ok);
        QCOMPARE(id, std::string("name_colour"));
        QVERIFY(!publishField(g, *fieldFor(g, title.id, 0, "text", "Again")).ok);
        QVERIFY(publishField(g, *fieldFor(g, title.id, 0, "bold", "Name")).ok);  // a second "Name": name_2
        QCOMPARE(g.fields.back().id, std::string("name_2"));
        QVERIFY(publishField(g, *fieldFor(g, title.id, 0, "align")).ok);
        QVERIFY(publishField(g, *fieldFor(g, title.id, 0, "size")).ok);
        QVERIFY(publishField(g, *fieldFor(g, pic.id, grade.id, "saturation")).ok);
        QVERIFY(publishField(g, *mediaFieldFor(p, g, pic.id, "Logo")).ok);
        QCOMPARE(g.fields.size(), size_t(7));
        QCOMPARE(liveFields(g).size(), size_t(7));
        // The template's own values.
        auto field = [&](const std::string& fid) { return *std::find_if(g.fields.begin(), g.fields.end(), [&](const TemplateField& f) { return f.id == fid; }); };
        QCOMPARE(fieldValue(g, field("name")), std::string("Title"));
        QCOMPARE(fieldValue(g, field("name_colour")), std::string("#ffffff"));
        QCOMPARE(fieldValue(g, field("name_2")), std::string("1"));
        QCOMPARE(fieldValue(g, field("alignment")), std::string("1"));
        QCOMPARE(fieldValue(g, field("font_size_px")), std::string("96"));
        QCOMPARE(fieldValue(g, field("logo")), std::to_string(logo.id));
        // Values checked and put in a standard form.
        std::string v, err;
        QVERIFY(normalizeFieldValue(p, g, field("name_colour"), "#F00", v) && v == "#ff0000");
        QVERIFY(normalizeFieldValue(p, g, field("name_colour"), "255, 128, 0", v) && v == "#ff8000");
        QVERIFY(!normalizeFieldValue(p, g, field("name_colour"), "red", v, &err) && err.find("colour") != std::string::npos);
        QVERIFY(normalizeFieldValue(p, g, field("name_2"), "Yes", v) && v == "1");
        QVERIFY(!normalizeFieldValue(p, g, field("name_2"), "maybe", v));
        QVERIFY(normalizeFieldValue(p, g, field("alignment"), "right", v) && v == "2");
        QVERIFY(normalizeFieldValue(p, g, field("alignment"), "0", v) && v == "0");
        QVERIFY(!normalizeFieldValue(p, g, field("alignment"), "5", v));
        QVERIFY(normalizeFieldValue(p, g, field("font_size_px"), "5000", v) && v == "1000");
        QVERIFY(!normalizeFieldValue(p, g, field("font_size_px"), "big", v));
        QVERIFY(normalizeFieldValue(p, g, field("logo"), std::to_string(other.id), v));
        QVERIFY(!normalizeFieldValue(p, g, field("logo"), std::to_string(sound.id), v));
        // Put in: what a graphic with these values shows.
        const std::map<std::string, std::string> mine = {{"name", "Jane Smith"}, {"name_colour", "#ff0000"}, {"name_2", "0"},
                                                         {"alignment", "2"}, {"font_size_px", "50"}, {"saturation", "0.25"},
                                                         {"logo", std::to_string(other.id)}, {"unknown", "x"}, {"name_colour_bad", "1"}};
        const Sequence shown = withFieldValues(p, g, mine);
        const Clip& t2 = shown.videoTracks[0].clips[0];
        QCOMPARE(t2.generator.s("text"), std::string("Jane Smith"));
        QCOMPARE(t2.generator.p("color.r", 0), 1.0);
        QCOMPARE(t2.generator.p("color.g", 0), 0.0);
        QCOMPARE(t2.generator.p("bold", 0), 0.0);
        QCOMPARE(t2.generator.p("align", 0), 2.0);
        QCOMPARE(t2.generator.p("size", 0), 50.0);
        QCOMPARE(shown.videoTracks[1].clips[0].effects[0].p("saturation", 0), 0.25);
        QCOMPARE(shown.videoTracks[1].clips[0].mediaId, other.id);
        // A bad value is left out (the template's own setting shows).
        QCOMPARE(withFieldValues(p, g, {{"name_colour", "red"}}).videoTracks[0].clips[0].generator.p("color.g", 0, 1), 1.0);
        // The graphic in a sequence: its own values where it has them.
        MediaItem gm;
        gm.id = p.newId();
        gm.kind = MediaKind::Sequence;
        gm.sequenceId = g.id;
        gm.hasVideo = true;
        p.media.push_back(gm);
        p.sequences.push_back(g);
        Sequence& o = *p.active();
        edit::Result placed = edit::placeMedia(p, o, gm.id, 0, 0, -1, {TrackKind::Video, 0}, {}, false);
        QVERIFY(placed.ok);
        const Id instId = placed.created[0];
        Clip* inst = edit::clipById(o, instId);
        inst->fields = {{"name", "Jane Smith"}};
        const Sequence& tg = *p.findSequence(g.id);
        QCOMPARE(graphicOf(p, *inst), &tg);
        QCOMPARE(fieldValue(tg, *inst, field("name")), std::string("Jane Smith"));
        QCOMPARE(fieldValue(tg, *inst, field("name_colour")), std::string("#ffffff"));
        // Saved and loaded.
        QTemporaryDir dir;
        const std::string file = (dir.path() + "/g.montage").toStdString();
        QVERIFY(saveProject(p, file));
        Project back;
        QVERIFY(loadProject(file, back));
        QCOMPARE(back.findSequence(g.id)->fields, tg.fields);
        QCOMPARE(edit::clipById(*back.active(), instId)->fields, inst->fields);
        // A copy of the template: its fields follow its clips and effects there.
        const Id copy = edit::duplicateSequence(p, g.id, "Copy");
        const Sequence& cg = *p.findSequence(copy);
        QCOMPARE(liveFields(cg).size(), size_t(7));
        QCOMPARE(withFieldValues(p, cg, mine).videoTracks[0].clips[0].generator.s("text"), std::string("Jane Smith"));
        QCOMPARE(withFieldValues(p, cg, mine).videoTracks[1].clips[0].effects[0].p("saturation", 0), 0.25);
        QVERIFY(cg.fields[0].clip != p.findSequence(g.id)->fields[0].clip);
        // Unpublished.
        QVERIFY(unpublishField(*p.findSequence(copy), "name_2").ok);
        QVERIFY(!unpublishField(*p.findSequence(copy), "name_2").ok);
        QCOMPARE(p.findSequence(copy)->fields.size(), size_t(6));

        // From a table: the first row sets the graphic, the rest go after it (on the track above where taken).
        {
            Sequence& sq = *p.active();  // (the copy above moved the sequences: found again)
            const Id first = instId;
            const FrameTime len = edit::clipById(sq, instId)->duration;
            Clip blocker;  // something on V1 where the third graphic would go
            blocker.id = p.newId();
            blocker.start = len * 2;
            blocker.duration = 10;
            blocker.generator = makeEffect(p, "title");
            QVERIFY(edit::overwrite(p, sq, {TrackKind::Video, 0}, blocker).ok);
            std::vector<Id> made;
            std::vector<std::string> unmatched;
            const std::string csv = "\xEF\xBB\xBFName,Name Colour,Notes\nJane Smith,#ff0000,x\n\"Smith, John\",#00ff00,y\nAda,\"0,0,255\",z\n";
            const edit::Result r = fillGraphicsFromTable(p, sq, first, csv, &made, &unmatched);
            QVERIFY2(r.ok, r.error.c_str());
            QCOMPARE(made.size(), size_t(3));
            QCOMPARE(made[0], first);
            QCOMPARE(unmatched, std::vector<std::string>{"Notes"});
            const Clip* c2 = edit::clipById(sq, made[1]);
            const Clip* c3 = edit::clipById(sq, made[2]);
            QCOMPARE(c2->fields.at("name"), std::string("Smith, John"));
            QCOMPARE(c2->fields.at("name_colour"), std::string("#00ff00"));
            QCOMPARE(c2->start, len);
            QCOMPARE(edit::locate(sq, made[1])->track.index, 0);
            QCOMPARE(c3->start, len * 2);
            QCOMPARE(edit::locate(sq, made[2])->track.index, 1);  // V1 is taken there
            QCOMPARE(c3->fields.at("name_colour"), std::string("#0000ff"));
            QCOMPARE(edit::clipById(sq, first)->fields.at("name"), std::string("Jane Smith"));
            // A value that cannot be one: nothing changes.
            const auto before = sq;
            QVERIFY(!fillGraphicsFromTable(p, sq, first, "Name Colour\nnot a colour\n").ok);
            QVERIFY(sq == before);
            QVERIFY(!fillGraphicsFromTable(p, sq, first, "Nothing\nx\n").ok);
            QVERIFY(!fillGraphicsFromTable(p, sq, blocker.id, csv).ok);  // not a graphic
        }

        // The library: saved with its files beside it, listed, and brought into another project.
        {
            QTemporaryDir lib;
            const QString image = lib.path() + "/source-logo.png";
            QImage(8, 8, QImage::Format_RGBA8888).save(image);
            Project q = makeDefaultProject();
            Sequence tq = *p.findSequence(g.id);
            tq.id = q.newId();
            MediaItem lm = logo;
            lm.id = q.newId();
            lm.path = image.toStdString();
            for (Track& t : tq.videoTracks)
                for (Clip& c : t.clips)
                    if (c.mediaId) c.mediaId = lm.id;
            q.media.push_back(lm);
            MediaItem qm;
            qm.id = q.newId();
            qm.kind = MediaKind::Sequence;
            qm.sequenceId = tq.id;
            q.media.push_back(qm);
            q.sequences.push_back(tq);
            std::string saved, why;
            QVERIFY2(saveGraphicsTemplate(q, tq.id, "Lower Third: Blue", lib.path().toStdString() + "/templates", &saved, &why), why.c_str());
            QVERIFY(QString::fromStdString(saved).endsWith("Lower Third_ Blue/Lower Third_ Blue.montage"));
            QVERIFY(QFile::exists(lib.path() + "/templates/Lower Third_ Blue/source-logo.png"));
            const auto list = listGraphicsTemplates(lib.path().toStdString() + "/templates");
            QCOMPARE(list.size(), size_t(1));
            QCOMPARE(list[0].name, std::string("Lower Third_ Blue"));
            QCOMPARE(list[0].fields.size(), size_t(7));
            QCOMPARE(list[0].fields[0], std::string("Name"));
            QCOMPARE(list[0].seconds, 3.0);
            Project into = makeDefaultProject();
            Sequence& is = *into.active();
            const size_t tracks = is.videoTracks.size();
            const edit::Result r = insertGraphicsTemplate(into, is, saved, 30);
            QVERIFY2(r.ok && !r.created.empty(), r.error.c_str());
            Sequence& is2 = *into.active();
            QCOMPARE(is2.videoTracks.size(), tracks + 1);
            const Clip* gc = edit::clipById(is2, r.created[0]);
            QVERIFY(gc && gc->start == 30 && gc->duration == 90);
            const Sequence* brought = graphicOf(into, *gc);
            QVERIFY(brought && liveFields(*brought).size() == 7);
            const MediaItem* broughtLogo = into.findMedia(brought->videoTracks[1].clips[0].mediaId);
            QVERIFY(broughtLogo && QString::fromStdString(broughtLogo->path).endsWith("Lower Third_ Blue/source-logo.png"));
            QVERIFY(!insertGraphicsTemplate(into, is2, lib.path().toStdString() + "/nothing.montage", 0).ok);
        }
    }

    void graphicsTemplateEdges() {
        // Names a template can be kept under: never ".", "..", hidden, or cut short by Windows.
        QCOMPARE(graphicsTemplateFolderName("."), std::string("Graphic"));
        QCOMPARE(graphicsTemplateFolderName(".."), std::string("Graphic"));
        QCOMPARE(graphicsTemplateFolderName("..x."), std::string("x"));
        QCOMPARE(graphicsTemplateFolderName(" Lower Third. "), std::string("Lower Third"));
        QCOMPARE(graphicsTemplateFolderName("A: B"), std::string("A_ B"));

        // A 30 fps graphic: a title (its name published), a graded logo whose grade is shared with the clip after it
        // (the halves of a split clip share effect ids) and published on the first, and a whoosh under it.
        QTemporaryDir lib;
        const QString image = lib.path() + "/logo.png";
        QImage(8, 8, QImage::Format_RGBA8888).save(image);
        Project q = makeDefaultProject();
        Sequence g;
        g.id = q.newId();
        g.name = "Logo";
        g.width = 1920, g.height = 1080, g.fps = {30, 1};
        g.videoTracks.resize(2);
        g.audioTracks.resize(1);
        for (auto* tracks : {&g.videoTracks, &g.audioTracks})
            for (Track& t : *tracks) t.id = q.newId();
        Clip title;
        title.id = q.newId();
        title.duration = 90;
        title.generator = makeEffect(q, "title");
        g.videoTracks[0].clips.push_back(title);
        MediaItem logo, whoosh;
        logo.id = q.newId(), whoosh.id = q.newId();
        logo.kind = MediaKind::Image, logo.path = image.toStdString(), logo.name = "logo.png";
        whoosh.kind = MediaKind::Audio, whoosh.path = "/nowhere/whoosh.wav", whoosh.hasAudio = true, whoosh.duration = 3;
        q.media.push_back(logo), q.media.push_back(whoosh);
        const Effect grade = makeEffect(q, "color_correct");
        Clip left, right;
        left.id = q.newId(), right.id = q.newId();
        left.mediaId = right.mediaId = logo.id;
        left.duration = 45, right.start = 45, right.duration = 45;
        left.effects = right.effects = {grade};  // the same id on both
        g.videoTracks[1].clips = {left, right};
        Clip sound;
        sound.id = q.newId();
        sound.mediaId = whoosh.id;
        sound.duration = 30;
        g.audioTracks[0].clips.push_back(sound);
        QVERIFY(publishField(g, *fieldFor(g, title.id, 0, "text", "Name")).ok);
        QVERIFY(publishField(g, *fieldFor(g, left.id, grade.id, "saturation", "Saturation")).ok);
        // Not publishable: an animated setting (a field would flatten it), or a setting of the graphic's sound.
        Sequence animated = g;
        animated.videoTracks[0].clips[0].generator.params["size"].addKey(0, 10);
        animated.videoTracks[0].clips[0].generator.params["size"].addKey(30, 90);
        QVERIFY(!publishField(animated, *fieldFor(animated, title.id, 0, "size")).ok);
        Effect vol = makeEffect(q, "volume");
        g.audioTracks[0].clips[0].audio = vol;
        QVERIFY(!publishField(g, *fieldFor(g, sound.id, vol.id, "gain_db")).ok);
        MediaItem gm;
        gm.id = q.newId();
        gm.kind = MediaKind::Sequence;
        gm.sequenceId = g.id;
        gm.hasVideo = true;
        q.media.push_back(gm);
        q.sequences.push_back(g);

        // Copies keep both fields, the shared grade's on the first clip's copy.
        const Id copy = edit::duplicateSequence(q, g.id, "Copy");
        QCOMPARE(liveFields(*q.findSequence(copy)).size(), size_t(2));
        QCOMPARE(withFieldValues(q, *q.findSequence(copy), {{"saturation", "0.25"}}).videoTracks[1].clips[0].effects[0].p("saturation", 0), 0.25);
        QCOMPARE(withFieldValues(q, *q.findSequence(copy), {{"saturation", "0.25"}}).videoTracks[1].clips[1].effects[0].p("saturation", 0), 1.0);

        // The library: a name made of dots stays inside it, and a folder that is not a template is left alone.
        const std::string folder = lib.path().toStdString() + "/templates";
        QFile sentinel(lib.path() + "/keep.txt");
        QVERIFY(sentinel.open(QIODevice::WriteOnly));
        sentinel.close();
        std::string saved, why;
        QVERIFY2(saveGraphicsTemplate(q, g.id, "..", folder, &saved, &why), why.c_str());
        QVERIFY(QString::fromStdString(saved).endsWith("/templates/Graphic/Graphic.montage"));
        QVERIFY(QFile::exists(lib.path() + "/keep.txt"));
        QVERIFY(QDir().mkpath(lib.path() + "/templates/Notes"));
        QFile notes(lib.path() + "/templates/Notes/mine.txt");
        QVERIFY(notes.open(QIODevice::WriteOnly));
        notes.close();
        QVERIFY(!saveGraphicsTemplate(q, g.id, "Notes", folder, &saved, &why));
        QVERIFY(QFile::exists(lib.path() + "/templates/Notes/mine.txt"));
        QVERIFY2(saveGraphicsTemplate(q, g.id, "Logo", folder, &saved, &why), why.c_str());
        QCOMPARE(QDir(lib.path() + "/templates").entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden).size(), 3);  // nothing left over

        // Inserted: its length in the sequence's frames, its whoosh on a new audio track (A1's music untouched).
        Project into = makeDefaultProject();
        Sequence& is = *into.active();
        is.fps = {60, 1};
        MediaItem song;
        song.id = into.newId();
        song.kind = MediaKind::Audio, song.path = "/nowhere/song.wav", song.hasAudio = true, song.duration = 60;
        into.media.push_back(song);
        Clip music;
        music.id = into.newId();
        music.mediaId = song.id;
        music.duration = 600;
        is.audioTracks[0].clips.push_back(music);
        const size_t audioTracks = is.audioTracks.size();
        const edit::Result r = insertGraphicsTemplate(into, is, saved, 30);
        QVERIFY2(r.ok, r.error.c_str());
        Sequence& is2 = *into.active();
        const Clip* gc = edit::clipById(is2, r.created[0]);
        QCOMPARE(gc->duration, FrameTime(180));  // 3 s at 60 fps
        QCOMPARE(is2.audioTracks.size(), audioTracks + 1);
        QCOMPARE(is2.audioTracks[0].clips.size(), size_t(1));
        QCOMPARE(is2.audioTracks[0].clips[0].duration, FrameTime(600));
        QCOMPARE(is2.audioTracks.back().clips.size(), size_t(1));
        // Saved again under its own name (it plays the template's own files): they are still there afterwards.
        const MediaItem* used = into.findMedia(graphicOf(into, *gc)->videoTracks[1].clips[0].mediaId);
        const QString usedPath = QString::fromStdString(used->path);
        QVERIFY(usedPath.endsWith("/templates/Logo/logo.png"));
        std::string again;
        QVERIFY2(saveGraphicsTemplate(into, graphicOf(into, *gc)->id, "Logo", folder, &again, &why), why.c_str());
        QCOMPARE(again, saved);
        QVERIFY(QFile::exists(usedPath));
        QCOMPARE(listGraphicsTemplates(folder).size(), size_t(2));  // Graphic and Logo

        // Filled from a table: a blank row skipped, a blank number kept, blank text emptied, a quote after a space
        // read as quoting; each copy brings its whoosh.
        std::vector<Id> made;
        const edit::Result filled =
            fillGraphicsFromTable(into, is2, r.created[0], "Name,Saturation\nJane,\n,0.5\n,,\nKim, \"0.25\"\n", &made);
        QVERIFY2(filled.ok, filled.error.c_str());
        QCOMPARE(made.size(), size_t(3));
        const Clip* c1 = edit::clipById(is2, made[0]);
        const Clip* c2 = edit::clipById(is2, made[1]);
        const Clip* c3 = edit::clipById(is2, made[2]);
        QCOMPARE(c1->fields.at("name"), std::string("Jane"));
        QVERIFY(!c1->fields.count("saturation"));
        QCOMPARE(c2->fields.at("name"), std::string());
        QCOMPARE(c2->fields.at("saturation"), std::string("0.5"));
        QCOMPARE(c3->fields.at("saturation"), std::string("0.25"));
        for (Id m : {made[1], made[2]}) {
            int sounds = 0;
            for (Id l : edit::linkedClips(is2, m))
                if (edit::locate(is2, l)->track.kind == TrackKind::Audio) ++sounds;
            QCOMPARE(sounds, 1);
        }
    }

    void storyboard() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        const double fps = s.fpsValue();
        std::vector<Id> ids;
        for (const char* name : {"A", "B", "C", "D", "E"}) {
            MediaItem m;
            m.id = p.newId();
            m.name = name;
            m.kind = MediaKind::Video;
            m.hasVideo = m.hasAudio = true;
            m.path = std::string("/nowhere/") + name + ".mov";
            m.duration = 2;
            m.fps = s.fps;
            m.width = s.width, m.height = s.height;
            p.media.push_back(m);
            ids.push_back(m.id);
        }
        const Id A = ids[0], B = ids[1], C = ids[2], D = ids[3], E = ids[4];
        // Nothing placed: the order given.
        QCOMPARE(storyboardOrder(p, ids), ids);
        // Rows top to bottom (C, a little lower, still in B's row), left to right; E, not placed, last.
        p.findMedia(A)->board = {2, 0, true};
        p.findMedia(B)->board = {0, 0, true};
        p.findMedia(C)->board = {1, 0.3, true};
        p.findMedia(D)->board = {0, 1.2, true};
        QCOMPARE(storyboardOrder(p, ids), (std::vector<Id>{B, C, A, D, E}));
        QCOMPARE(storyboardOrder(p, {E, A, B}), (std::vector<Id>{B, A, E}));
        // Laid out: the placed where they are, E in the first row clear of D (which reaches 2.2).
        const auto spots = boardLayout(p, ids, 3);
        QCOMPARE(spots.at(C).y, 0.3);
        QVERIFY(spots.at(C).placed && !spots.at(E).placed);
        QCOMPARE(spots.at(E).x, 0.0);
        QCOMPARE(spots.at(E).y, 3.0);
        QCOMPARE(boardLayout(p, {E}, 3).at(E).y, 0.0);  // alone, from the top
        // Saved and loaded (only placed media keep a spot).
        QTemporaryDir dir;
        const std::string file = (dir.path() + "/b.montage").toStdString();
        QVERIFY(saveProject(p, file));
        Project back;
        QVERIFY(loadProject(file, back));
        QCOMPARE(back.findMedia(C)->board, p.findMedia(C)->board);
        QVERIFY(!back.findMedia(E)->board.placed);
        // Arranged in a grid two wide, in storyboard order.
        arrangeStoryboard(p, storyboardOrder(p, ids), 2);
        QCOMPARE(p.findMedia(B)->board, (BoardSpot{0, 0, true}));
        QCOMPARE(p.findMedia(C)->board, (BoardSpot{1, 0, true}));
        QCOMPARE(p.findMedia(A)->board, (BoardSpot{0, 1, true}));
        QCOMPARE(p.findMedia(E)->board, (BoardSpot{0, 2, true}));
        QCOMPARE(storyboardOrder(p, ids), (std::vector<Id>{B, C, A, D, E}));

        // Assembled from frame 10: one after another, picture and sound linked, a subclip as its range.
        MediaItem sub;
        sub.id = p.newId();
        sub.name = "A middle";
        sub.kind = MediaKind::Video;
        sub.subclipOf = A;
        sub.subclipIn = 0.5, sub.subclipOut = 1.5;
        p.media.push_back(sub);
        const FrameTime two = FrameTime(std::llround(2 * fps)), one = FrameTime(std::llround(fps));
        edit::Result r = assembleStoryboard(p, s, {B, sub.id, A}, 10, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false);
        QVERIFY2(r.ok, r.error.c_str());
        QCOMPARE(r.created.size(), size_t(6));
        const Track& v1 = s.videoTracks[0];
        QCOMPARE(v1.clips.size(), size_t(3));
        QCOMPARE(v1.clips[0].mediaId, B);
        QCOMPARE(v1.clips[0].start, FrameTime(10));
        QCOMPARE(v1.clips[1].mediaId, A);  // the subclip plays A's range
        QCOMPARE(v1.clips[1].start, 10 + two);
        QCOMPARE(v1.clips[1].duration, one);
        QCOMPARE(v1.clips[1].sourceIn, std::floor(0.5 * fps + 1e-6));
        QCOMPARE(v1.clips[2].start, 10 + two + one);
        QCOMPARE(s.audioTracks[0].clips.size(), size_t(3));
        QVERIFY(v1.clips[0].linkGroup && v1.clips[0].linkGroup == s.audioTracks[0].clips[0].linkGroup);
        // Inserted: what was after the playhead moves along by their length.
        const FrameTime end = s.duration();
        r = assembleStoryboard(p, s, {C, D}, 10 + two, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, true);
        QVERIFY2(r.ok, r.error.c_str());
        QCOMPARE(s.duration(), end + 2 * two);
        QCOMPARE(edit::clipById(s, r.created[0])->start, 10 + two);
        QVERIFY(!assembleStoryboard(p, s, {}, 0, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false).ok);
        // Clips from a subclip are named after it; the sequence itself is left out; media that cannot be placed are
        // skipped (the rest still go in), and only if none can is it a failure, with the reason.
        const auto subClip = std::find_if(s.videoTracks[0].clips.begin(), s.videoTracks[0].clips.end(),
                                          [&](const Clip& c) { return c.mediaId == A && c.duration == one; });
        QVERIFY(subClip != s.videoTracks[0].clips.end() && subClip->name == "A middle");
        MediaItem self, nothing;
        self.id = p.newId(), nothing.id = p.newId();
        self.kind = MediaKind::Sequence, self.sequenceId = s.id, self.hasVideo = true, self.name = "This sequence";
        nothing.kind = MediaKind::Video, nothing.name = "Nothing";  // no picture, no sound
        p.media.push_back(self), p.media.push_back(nothing);
        const FrameTime later = s.duration() + 100;
        r = assembleStoryboard(p, s, {self.id, nothing.id, E}, later, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false);
        QVERIFY2(r.ok, r.error.c_str());
        QCOMPARE(r.created.size(), size_t(2));
        QCOMPARE(edit::clipById(s, r.created[0])->mediaId, E);
        QCOMPARE(edit::clipById(s, r.created[0])->start, later);
        r = assembleStoryboard(p, s, {self.id, nothing.id}, later, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false);
        QVERIFY(!r.ok && r.error.find("Nothing") != std::string::npos);
        // A spot belongs to a bin's board: moving media to another bin, or making a subclip, starts it afresh.
        QVERIFY(p.findMedia(B)->board.placed);
        QVERIFY(moveMediaToBin(p, {B}, "Elsewhere"));
        QVERIFY(!p.findMedia(B)->board.placed);
        const auto subOfC = makeSubclip(p, C, 0.2, 0.8, "C bit");
        QVERIFY(subOfC && !subOfC->board.placed);
    }

    void gzipAndTar() {
        // A gzipped GNU tar (as Python's tarfile writes it): a file, a folder, and a file under it with a name past
        // 100 characters.
        const std::string hex =
            "1f8b08000000000002ffd3d34fce484dce2ec8cfcc2b61a011300002331313300d04e8b48181b139820d12373430343461503060a003282d2e492c52"
            "506018a120373f2535271e9106e20b124b32ac1494c0e24a5c0ca36078033dfd94cc227ddada4130ff63b0cdcc0c4d19144c47f33f1de25f4fdfc127"
            "3f2fdd27332f9b86f18f25dee1716e64608c16ffe6e6a6060c0a3ea3f14fa7fc9f3740402f29336fb40c1eeef14fa0fc3734412fff8d8dcccd0c47db"
            "7f74018c4ccc2cac6cec1c9c5cdc3cbc7cfc028242c222a262e2129252d232b272f20a8a4aca2aaa6aea1a9a5ada3aba7afa068646c626a666e61696"
            "56d636b676f60e8e4ece2eae6eee1e9e5ede3ebe7efe018141c121a161e1119151d131b171f1098949c929a969e9199959d939b979f9058545c525a5"
            "65e5159555d535b575f50d8d4dcd2dad6ded1d9d5ddd3dbd7dfd13264e9a3c65eab4e93366ce9a3d67eebcf90b162e5abc64e9b2e52b56ae5abd66ed"
            "baf51b366edabc65ebb6ed3b76eedabd67efbefd070e1e3a7ce4e8b1e3274e9e3a7de6ecb9f3172e5eba7ce5eab5eb376edeba7de7eebdfb0f1e3e7a"
            "fce4e9b3e72f5ebe7afde6edbbf71f3e7efafce5ebb7ef3f7efefafde7efbfffa3fe1fe1fe1f05a360148c8251300a46c1281805a360148c8251300a"
            "46c1281805a360148c8251300a46c12818660000be0f7bd100280000";
        std::string gz;
        for (size_t i = 0; i + 1 < hex.size(); i += 2) gz.push_back(char(std::stoi(hex.substr(i, 2), nullptr, 16)));
        std::string tar, err;
        QVERIFY2(gunzip(gz, tar, &err), err.c_str());
        QCOMPARE(tar.size(), size_t(10240));
        const std::vector<TarEntry> entries = tarEntries(tar);
        QCOMPARE(entries.size(), size_t(2));  // the folder is not a file
        QCOMPARE(entries[0].name, std::string("checkpoint"));
        QCOMPARE(tar.substr(entries[0].offset, entries[0].size), std::string("model_checkpoint_path: \"model\"\n"));
        QCOMPARE(entries[1].name, "dir/" + std::string(120, 'n') + ".bin");
        QCOMPARE(entries[1].size, size_t(768));
        for (size_t i = 0; i < 768; ++i) QCOMPARE(uint8_t(tar[entries[1].offset + i]), uint8_t(i % 256));
        // Damaged: a changed byte fails the checksum; not gzip at all; a tar header that does not add up.
        std::string bad = gz;
        bad[bad.size() - 9] ^= 1;
        QVERIFY(!gunzip(bad, tar, &err) && tar.empty());
        QVERIFY(!gunzip("not gzip at all, not even close", tar, &err));
        QVERIFY(gunzip(gz, tar, &err));
        tar[0] = 'X';
        QVERIFY(tarEntries(tar).empty());
        QVERIFY(tarEntries(std::string(1024, '\0')).empty());
    }

    void zipReaderAndInflate() {
        // Raw DEFLATE from Qt's zlib stream: without its length prefix, header and checksum.
        auto deflate = [](const QByteArray& data, int level) {
            const QByteArray z = qCompress(data, level);
            return z.mid(6, z.size() - 10);
        };
        QByteArray text;
        for (int i = 0; i < 2000; ++i) text += QByteArray::number(i * 7919 % 1000) + (i % 3 ? " the quick brown fox " : "\n");
        QByteArray noise(70000, Qt::Uninitialized);
        std::mt19937 rng(7);
        for (char& c : noise) c = char(rng());
        // Dynamic Huffman (level 9), fixed Huffman (a short string), stored blocks (level 0, over 64 KiB).
        for (const auto& [data, level] : {std::pair{text, 9}, std::pair{QByteArray("hello hello hello"), 9}, std::pair{noise, 0}, std::pair{noise, 6}}) {
            const QByteArray raw = deflate(data, level);
            std::string out;
            QVERIFY(inflateRaw(reinterpret_cast<const uint8_t*>(raw.constData()), size_t(raw.size()), out));
            QCOMPARE(QByteArray::fromStdString(out), data);
            // Cut short, it fails rather than returning part.
            std::string part;
            QVERIFY(!inflateRaw(reinterpret_cast<const uint8_t*>(raw.constData()), size_t(raw.size() / 2), part));
        }
        QCOMPARE(crc32("123456789", 9), 0xCBF43926u);

        // A zip with a stored and a deflated entry, laid out by hand.
        struct In {
            std::string name;
            QByteArray data;
            bool deflated;
        };
        const std::vector<In> files{{"a/stored.txt", "plain bytes", false}, {"a/text.txt", text, true}};
        QByteArray zip, central;
        auto u16 = [](QByteArray& b, int v) { b.append(char(v & 0xFF)).append(char((v >> 8) & 0xFF)); };
        auto u32 = [&](QByteArray& b, uint32_t v) { u16(b, int(v & 0xFFFF)), u16(b, int(v >> 16)); };
        for (const In& f : files) {
            const QByteArray body = f.deflated ? deflate(f.data, 9) : f.data;
            const uint32_t crc = crc32(f.data.constData(), size_t(f.data.size())), offset = uint32_t(zip.size());
            for (QByteArray* b : {&zip, &central}) {
                const bool c = b == &central;
                u32(*b, c ? 0x02014b50 : 0x04034b50);
                if (c) u16(*b, 20);
                u16(*b, 20), u16(*b, 0), u16(*b, f.deflated ? 8 : 0), u16(*b, 0), u16(*b, 0);
                u32(*b, crc), u32(*b, uint32_t(body.size())), u32(*b, uint32_t(f.data.size()));
                u16(*b, int(f.name.size())), u16(*b, 0);
                if (c) u16(*b, 0), u16(*b, 0), u16(*b, 0), u32(*b, 0), u32(*b, offset);
                b->append(f.name.c_str());
            }
            zip += body;
        }
        const uint32_t cdOffset = uint32_t(zip.size());
        zip += central;
        u32(zip, 0x06054b50), u16(zip, 0), u16(zip, 0), u16(zip, 2), u16(zip, 2);
        u32(zip, uint32_t(central.size())), u32(zip, cdOffset), u16(zip, 0);
        ZipReader r;
        QVERIFY(r.open(zip.toStdString()));
        QCOMPARE(int(r.entries().size()), 2);
        std::string got, err;
        QVERIFY2(r.read("a/text.txt", got, &err), err.c_str());
        QCOMPARE(QByteArray::fromStdString(got), text);
        QVERIFY(r.read("a/stored.txt", got));
        QCOMPARE(got, std::string("plain bytes"));
        QVERIFY(!r.read("missing", got, &err));
        // A damaged byte is caught by the checksum.
        QByteArray bad = zip;
        bad[30 + 12 + 2] = char(bad[30 + 12 + 2] ^ 0x20);  // inside "plain bytes", after the local header and name
        QVERIFY(r.open(bad.toStdString()));
        QVERIFY(!r.read("a/stored.txt", got, &err));
        QVERIFY(QString::fromStdString(err).contains("checksum"));
        QVERIFY(!r.open("not a zip at all, just some text that is long enough"));
    }

    void captionTracks() {
        // Wrapping: short text stays on one line; long text splits into two balanced lines.
        QCOMPARE(QString::fromStdString(wrapCaptionText("Hello there")), QString("Hello there"));
        const QString two = QString::fromStdString(
            wrapCaptionText("And so, my fellow Americans, ask not what your country can do for you"));
        const QStringList lines = two.split('\n');
        QCOMPARE(lines.size(), 2);
        QVERIFY(lines[0].size() <= 42 && lines[1].size() <= 42);
        QVERIFY2(lines[0].endsWith(','), qPrintable(two));  // breaks after punctuation

        // Lookup and normalisation.
        CaptionTrack tr;
        tr.captions = {{30, 60, "b"}, {0, 40, "a"}, {70, 70, "empty length"}, {80, 90, "  "}};
        normalizeCaptions(tr.captions);
        QCOMPARE(tr.captions.size(), size_t(2));
        QCOMPARE(tr.captions[0].end, FrameTime(30));  // trimmed to the next caption
        QCOMPARE(captionAt(tr, 10)->text, std::string("a"));
        QCOMPARE(captionAt(tr, 30)->text, std::string("b"));
        QVERIFY(!captionAt(tr, 60));
        QCOMPARE(captionIndexAt(tr, 35), size_t(1));
        QCOMPARE(captionIndexAt(tr, 65), size_t(2));

        // SubRip and WebVTT, out and back in.
        const Rational fps{25, 1};
        std::vector<Caption> caps = {{25, 75, "First line\nsecond line"}, {100, 150, "Second caption"}};
        const std::string srt = captionsToSrt(caps, fps);
        QVERIFY(srt.find("00:00:01,000 --> 00:00:03,000\nFirst line\nsecond line") != std::string::npos);
        std::vector<Caption> back;
        QVERIFY(parseSubtitles(srt, fps, back));
        QCOMPARE(back, caps);
        QVERIFY(parseSubtitles(captionsToVtt(caps, fps), fps, back));
        QCOMPARE(back, caps);
        const std::string vtt =
            "\xEF\xBB\xBFWEBVTT - a title\r\n\r\nNOTE a comment\r\n\r\nSTYLE\r\n::cue { color: yellow }\r\n\r\n"
            "intro\r\n00:01.000 --> 00:02.500 align:start position:10%\r\n<v Roger>Hi &amp; <i>welcome</i>\r\n\r\n"
            "00:00:03.000 --> 00:00:04.000\r\n{\\an8}Top\r\n";
        QVERIFY(parseSubtitles(vtt, fps, back));
        QCOMPARE(back.size(), size_t(2));
        QCOMPARE(back[0].start, FrameTime(25));
        QCOMPARE(back[0].end, FrameTime(63));  // 2.5 s at 25 fps, rounded
        QCOMPARE(back[0].text, std::string("Hi & welcome"));
        QCOMPARE(back[1].text, std::string("Top"));
        std::string err;
        QVERIFY(!parseSubtitles("not subtitles at all", fps, back, &err));
        QVERIFY(!err.empty());

        // Scenarist SCC: pop-on loading, bottom row, parity, drop-frame timecodes.
        const std::string scc = captionsToScc({{30, 90, "HI"}, {300, 360, "Two\nlines"}}, Rational{30000, 1001});
        QVERIFY(scc.rfind("Scenarist_SCC V1.0\n", 0) == 0);
        // "HI" is the only row: preamble 9470 (row 15), tab offset to column 15, then 'H' (c8) 'I' (49).
        QVERIFY2(scc.find("9420 9420 94ae 94ae 9476 9476 9723 9723 c849 942f 942f") != std::string::npos, scc.c_str());
        // Caption 1 shows at frame 30 (its first end-of-caption code): 11 pairs loaded from frame 21; cleared at 90.
        QVERIFY2(scc.find("\n00:00:00;21\t9420") != std::string::npos, scc.c_str());
        QVERIFY2(scc.find("\n00:00:03;00\t942c 942c") != std::string::npos, scc.c_str());
        // Explicit lines go on rows 14 and 15: "Two" at column 14, "lines" at column 13.
        QVERIFY2(scc.find("94d6 94d6 97a2 97a2") != std::string::npos, scc.c_str());
        QVERIFY2(scc.find("9476 9476 97a1 97a1") != std::string::npos, scc.c_str());
        // Characters outside the basic set: é is basic (5c); Ü is extended (fallback U then 92a4).
        const std::string accents = captionsToScc({{0, 30, "\xC3\xA9\xC3\x9C"}}, Rational{30000, 1001});
        QVERIFY2(accents.find("dcd5 92a4 92a4") != std::string::npos, accents.c_str());

        // Project files keep caption tracks.
        Project p = makeDefaultProject();
        CaptionTrack ct;
        ct.id = p.newId();
        ct.name = "English";
        ct.style.size = 0.07;
        ct.style.boxOpacity = 0;
        ct.captions = caps;
        p.active()->captionTracks.push_back(ct);
        Project q;
        QVERIFY(projectFromJson(projectToJson(p), q));
        QCOMPARE(q.active()->captionTracks, p.active()->captionTracks);
    }

    void captionFormats() {
        const Rational fps{25, 1};
        const std::vector<Caption> caps = {{25, 75, "Caf\xC3\xA9 & <na\xC3\xAFve>\nsecond line"}, {100, 150, "\xE2\x99\xAA Pi\xC3\xB1" "a colada \xC2\xBD"}};
        std::vector<Caption> back;
        std::string err;
        auto same = [](const std::vector<Caption>& a, const std::vector<Caption>& b) {
            if (a.size() != b.size()) return false;
            for (size_t i = 0; i < a.size(); ++i)
                if (a[i].start != b[i].start || a[i].end != b[i].end || a[i].text != b[i].text) return false;
            return true;
        };

        // TTML (IMSC 1.1): escaped text, lines as <br/>, the style's colours; and back.
        CaptionStyle style;
        style.textR = 1, style.textG = 1, style.textB = 0;
        const std::string ttml = captionsToTtml(caps, fps, "fr", style);
        QVERIFY(ttml.find("ttp:profile=\"http://www.w3.org/ns/ttml/profile/imsc1.1/text\"") != std::string::npos);
        QVERIFY(ttml.find("xml:lang=\"fr\"") != std::string::npos);
        QVERIFY(ttml.find("tts:color=\"#ffff00\"") != std::string::npos);
        QVERIFY2(ttml.find("begin=\"00:00:01.000\" end=\"00:00:03.000\"><span style=\"caption\">Caf\xC3\xA9 &amp; &lt;na\xC3\xAFve&gt;<br/>second line</span>") !=
                     std::string::npos,
                 ttml.c_str());
        QVERIFY(parseSubtitles(ttml, fps, back, &err));
        QVERIFY(same(back, caps));
        // Others' TTML: frames at 24 fps, offsets, times nested in a div, a duration, ticks, spans.
        const std::string theirs =
            "<?xml version=\"1.0\"?>\n<tt xmlns=\"http://www.w3.org/ns/ttml\" xmlns:ttp=\"http://www.w3.org/ns/ttml#parameter\" "
            "ttp:frameRate=\"24\" ttp:tickRate=\"10000000\">\n<body><div>\n"
            "  <p begin=\"00:00:01:12\" end=\"00:00:02:00\">Half\n    a second</p>\n"
            "  <p begin=\"2.5s\" end=\"3000ms\"><span>One</span><br/><span tts:color=\"red\">two</span></p>\n"
            "  <p begin=\"40000000t\" dur=\"1s\">Ticks</p>\n"
            "</div><div begin=\"10s\"><p begin=\"1s\" end=\"2s\">Nested</p><p begin=\"3s\">No end</p></div></body></tt>\n";
        QVERIFY(parseSubtitles(theirs, fps, back, &err));
        QCOMPARE(back.size(), size_t(4));
        QCOMPARE(back[0].start, FrameTime(38));  // 1.5 s
        QCOMPARE(back[0].end, FrameTime(50));
        QCOMPARE(back[0].text, std::string("Half a second"));
        QCOMPARE(back[1].start, FrameTime(63));  // 2.5 s, rounded
        QCOMPARE(back[1].end, FrameTime(75));
        QCOMPARE(back[1].text, std::string("One\ntwo"));
        QCOMPARE(back[2].start, FrameTime(100));
        QCOMPARE(back[2].end, FrameTime(125));
        QCOMPARE(back[3].start, FrameTime(275));
        QCOMPARE(back[3].end, FrameTime(300));
        QCOMPARE(back[3].text, std::string("Nested"));
        QVERIFY(!parseTtml("<tt xmlns=\"http://www.w3.org/ns/ttml\"><body><p>oops", fps, back, &err));
        QVERIFY(!err.empty());

        // EBU STL: the GSI block, one 128-byte block a subtitle, ISO 6937 text; and back.
        const std::string stl = captionsToStl(caps, fps, "fr", "Film");
        QCOMPARE(stl.size(), size_t(1024 + 2 * 128));
        QCOMPARE(stl.substr(0, 16), std::string("850STL25.01100" "0F"));
        QCOMPARE(stl.substr(16, 4), std::string("Film"));
        QCOMPARE(stl.substr(238, 10), std::string("0000200002"));
        const auto* tti = reinterpret_cast<const uint8_t*>(stl.data() + 1024);
        QCOMPARE(int(tti[3]), 0xFF);  // the last block of its subtitle
        QVERIFY(tti[5] == 0 && tti[6] == 0 && tti[7] == 1 && tti[8] == 0);    // in at 00:00:01:00
        QVERIFY(tti[9] == 0 && tti[10] == 0 && tti[11] == 3 && tti[12] == 0);  // out at 00:00:03:00
        QCOMPARE(int(tti[13]), 20);  // two lines: from row 20
        QCOMPARE(int(tti[14]), 2);   // centred
        // é is the acute diacritic (c2) before e; & stays; lines are double height in boxes.
        const std::string tf(stl.data() + 1024 + 16, 112);
        QVERIFY(tf.find("\x0D\x0B\x0B" "Caf\xC2" "e & <na\xC8" "ive>\x0A\x0A\x8A\x8A\x0D\x0B\x0B" "second line\x0A\x0A\x8F") == 0);
        QVERIFY(parseSubtitles(stl, fps, back, &err));
        QVERIFY2(same(back, caps), back.empty() ? "" : back[0].text.c_str());
        // A long subtitle runs into an extension block; a 30 fps sequence writes STL30.01.
        const std::string longText = "Thirty five characters on line one\nthirty five characters on line two\nand a third line of thirty five ch";
        const std::string two = captionsToStl({{30, 90, longText}}, Rational{30, 1});
        QCOMPARE(two.substr(3, 8), std::string("STL30.01"));
        QCOMPARE(two.size(), size_t(1024 + 2 * 128));
        QCOMPARE(int(uint8_t(two[1024 + 3])), 0);
        QCOMPARE(int(uint8_t(two[1024 + 128 + 3])), 0xFF);
        QVERIFY(parseSubtitles(two, Rational{30, 1}, back, &err));
        QCOMPARE(back.size(), size_t(1));
        QCOMPARE(back[0].text, longText);
        QCOMPARE(back[0].start, FrameTime(30));
        // Times count from the start of programme (here 10:00:00:00).
        std::string late = stl;
        late.replace(256, 8, "10000000");
        for (size_t b = 1024; b < late.size(); b += 128) late[b + 5] = char(late[b + 5] + 10), late[b + 9] = char(late[b + 9] + 10);
        QVERIFY(parseSubtitles(late, fps, back, &err));
        QCOMPARE(back.front().start, FrameTime(25));

        // ASS: the track's style at the frame size; and back, override tags and comments ignored.
        CaptionStyle box;
        box.font = "Source Sans 3";
        box.size = 0.05;
        box.boxOpacity = 0.5;
        const std::string ass = captionsToAss(caps, fps, box, 1920, 1080);
        QVERIFY(ass.find("PlayResX: 1920\nPlayResY: 1080") != std::string::npos);
        QVERIFY2(ass.find("Style: Default,Source Sans 3,54,&H00FFFFFF,&H00FFFFFF,&H7F000000,&H7F000000,0,0,0,0,100,100,0,0,3,8,0,2,96,96,86,1") !=
                     std::string::npos,
                 ass.c_str());
        QVERIFY(ass.find("Dialogue: 0,0:00:01.00,0:00:03.00,Default,,0,0,0,,Caf\xC3\xA9 & <na\xC3\xAFve>\\Nsecond line") != std::string::npos);
        QVERIFY(parseSubtitles(ass, fps, back, &err));
        QVERIFY(same(back, caps));
        const std::string theirAss =
            "[Script Info]\nTitle: x\n\n[Events]\nFormat: Layer, Start, End, Style, Actor, MarginL, MarginR, MarginV, Effect, Text\n"
            "Comment: 0,0:00:00.00,0:00:05.00,Default,,0,0,0,,not shown\n"
            "Dialogue: 0,0:00:01.50,0:00:02.00,Default,Bob,0,0,0,,{\\i1}Well,{\\i0} yes\\Nand\\hno\n";
        QVERIFY(parseSubtitles(theirAss, fps, back, &err));
        QCOMPARE(back.size(), size_t(1));
        QCOMPARE(back[0].start, FrameTime(38));
        QCOMPARE(back[0].text, std::string("Well, yes\nand no"));

        // SCC read back: pop-on captions as written, accents and music notes included, on the same frames.
        const Rational ntsc{30000, 1001};
        const std::vector<Caption> pop = {{30, 90, "HI THERE"}, {150, 240, "Two\nlines \xC3\xA9 \xC3\x9C \xE2\x99\xAA"}};
        QVERIFY(parseSubtitles(captionsToScc(pop, ntsc), ntsc, back, &err));
        QVERIFY2(same(back, pop), back.size() == 2 ? (back[0].text + "|" + back[1].text + "|" + std::to_string(back[1].start) + "-" + std::to_string(back[1].end)).c_str() : "count");
        // Roll-up: each line stays until the next one replaces it.
        const std::string rollUp =
            "Scenarist_SCC V1.0\n\n00:00:01:00\t9425 9425 94ad 94ad 9470 9470 c845 4c4c 4f80\n\n"
            "00:00:03:00\t94ad 94ad 9470 9470 574f 524c c480\n\n00:00:05:00\t942c 942c\n";
        QVERIFY(parseSubtitles(rollUp, ntsc, back, &err));
        QCOMPARE(back.size(), size_t(2));
        QCOMPARE(back[0].text, std::string("HELLO"));
        QCOMPARE(back[0].start, FrameTime(36));
        QCOMPARE(back[0].end, FrameTime(94));
        QCOMPARE(back[1].text, std::string("WORLD"));
        QCOMPARE(back[1].end, FrameTime(150));

        // By extension.
        QVERIFY(captionFormatKnown(".XML") && captionFormatKnown("dfxp") && captionFormatKnown("ssa") && !captionFormatKnown(".docx"));
        Sequence seq;
        seq.fps = fps;
        CaptionTrack track;
        track.captions = caps;
        QCOMPARE(exportCaptions(track, seq, ".srt"), captionsToSrt(caps, fps));
        QVERIFY(exportCaptions(track, seq, ".dfxp").find("<tt ") != std::string::npos);
        QVERIFY(exportCaptions(track, seq, ".stl").substr(3, 8) == "STL25.01");
        QVERIFY(exportCaptions(track, seq, ".docx").empty());
    }

    void italicAndCinemaCaptions() {
        const Rational fps{24, 1};
        Caption song{24, 72, "\xE2\x99\xAA Far away\nand home"};
        song.italic = true;
        Caption said{96, 120, "Said <aloud> & clear"};
        said.vertical = kCaptionTop, said.align = kCaptionLeft;
        const std::vector<Caption> caps = {song, said};
        std::string err;
        // Italics travel through each format and back; a caption only partly in italics stays upright.
        CaptionStyle style;
        for (const std::string& text : {captionsToSrt(caps, fps), captionsToVtt(caps, fps), captionsToTtml(caps, fps, "en", style),
                                        captionsToAss(caps, fps, style, 1920, 1080)}) {
            std::vector<Caption> back;
            QVERIFY2(parseSubtitles(text, fps, back, &err), err.c_str());
            QCOMPARE(back.size(), size_t(2));
            QVERIFY2(back[0].italic && !back[1].italic, text.c_str());
        }
        std::vector<Caption> partly;
        QVERIFY(parseSubtitles("1\n00:00:01,000 --> 00:00:02,000\n<i>Half</i> and half\n", fps, partly, &err));
        QVERIFY(partly.size() == 1 && !partly[0].italic);
        // Digital cinema subtitles (ST 428-7): times in edit units, lines placed from the edge, italics in a Font, the
        // escapes; and back with the document's id, language and font.
        DcstInfo info;
        info.id = "8b0c4bb7-2b1e-4a2d-9f3a-0c1d2e3f4a5b";
        info.title = "Film";
        info.language = "fr";
        info.fontUuid = "1d2c3b4a-5f6e-4a7b-8c9d-0e1f2a3b4c5d";
        const std::string dcst = captionsToDcst(caps, style, info);
        QVERIFY(dcst.find("<SubtitleReel xmlns=\"http://www.smpte-ra.org/schemas/428-7/2014/DCST\"") != std::string::npos);
        QVERIFY(dcst.find("<Id>urn:uuid:8b0c4bb7-2b1e-4a2d-9f3a-0c1d2e3f4a5b</Id>") != std::string::npos);
        QVERIFY(dcst.find("<Language>fr</Language>") != std::string::npos && dcst.find("<EditRate>24 1</EditRate>") != std::string::npos);
        QVERIFY(dcst.find("urn:uuid:1d2c3b4a-5f6e-4a7b-8c9d-0e1f2a3b4c5d") != std::string::npos);
        QVERIFY2(dcst.find("Italic=\"yes\"") != std::string::npos && dcst.find("Said &lt;aloud&gt; &amp; clear") != std::string::npos, dcst.c_str());
        std::vector<Caption> back;
        DcstInfo got;
        QVERIFY2(parseDcst(dcst, fps, back, &err, &got), err.c_str());
        QCOMPARE(back.size(), size_t(2));
        QVERIFY(back[0].start == 24 && back[0].end == 72 && back[0].text == song.text && back[0].italic && back[0].vertical == kCaptionBottom);
        QVERIFY(back[1].text == said.text && !back[1].italic && back[1].vertical == kCaptionTop && back[1].align == kCaptionLeft);
        QVERIFY(got.id == info.id && got.language == "fr" && got.editRate == 24);
        // Interop's DCSubtitle counts 4 ms ticks.
        const std::string interop =
            "<DCSubtitle Version=\"1.0\"><SubtitleID>a</SubtitleID><Language>English</Language><Font Id=\"f\">"
            "<Subtitle SpotNumber=\"1\" TimeIn=\"00:00:01:125\" TimeOut=\"00:00:03:000\"><Text VAlign=\"bottom\" VPosition=\"10\">One</Text>"
            "<Text VAlign=\"bottom\" VPosition=\"4\">two</Text></Subtitle></Font></DCSubtitle>";
        QVERIFY2(parseDcst(interop, fps, back, &err), err.c_str());
        QVERIFY(back.size() == 1 && back[0].start == 36 && back[0].end == 72 && back[0].text == "One\ntwo");
    }

    void captionsAtShotChanges() {
        // The sequence's shot changes: cuts between clips, a clip leaving a gap and the next after it, a picture on
        // V2; not a through edit, a dissolve, a title, or a cut under V2's picture; shot-change markers too.
        {
            Fixture fx;
            const Id first = fx.put(V1, 0, 100, 0);
            fx.put(V1, 100, 100, 50);   // a cut at 100
            fx.put(V1, 200, 50, 150);   // a through edit at 200 (the source runs on)
            const Id d = fx.put(V1, 250, 50, 20);  // a cut at 250, dissolved into
            QVERIFY(addTransition(fx.p, fx.s(), d, Edge::In, "cross_dissolve", 10).ok);
            fx.put(V1, 320, 60, 0);     // a gap before it: cuts at 300 and 320
            fx.put(V1, 380, 100, 100);  // a cut at 380 under V2's picture
            fx.put(V2, 360, 40, 200);   // a picture on V2: cuts at 360 and 400
            Clip title = makeGeneratorClip(fx.p, "title", 20);
            title.start = 130;
            QVERIFY(overwrite(fx.p, fx.s(), V2, title).ok);
            fx.s().markers.push_back(Marker{150, 0, "Shot change", "", 0, false, true});
            QCOMPARE(captionShotChanges(fx.s()), (std::vector<FrameTime>{100, 150, 300, 320, 360, 400}));
            // One scene detection found inside a clip is on its source: it stays on that moment of the footage when the
            // clip is slipped, and goes when that moment is trimmed away.
            Clip& c0 = *edit::clipById(fx.s(), first);
            Marker found{40, 0, "Shot change"};
            found.shotChange = true;
            c0.markers.push_back(found);
            QCOMPARE(captionShotChanges(fx.s()).front(), FrameTime(40));
            c0.sourceIn = 10;
            QCOMPARE(captionShotChanges(fx.s()).front(), FrameTime(30));
            c0.sourceIn = 50;
            QCOMPARE(captionShotChanges(fx.s()).front(), FrameTime(100));
            c0.markers.clear();
            c0.sourceIn = 0;
        }
        // A shot change marked on a picture goes on its linked sound too, at the sound's own source time for that
        // frame and once only; a clip that is not linked, or not playing at that frame, gets none; and the sequence
        // counts the shot change once.
        {
            Fixture fx;
            const Id v = fx.put(V1, 0, 100, 0), a = fx.put(A1, 0, 100, 25);
            const TrackRef A2{TrackKind::Audio, 1}, A3{TrackKind::Audio, 2};
            const Id other = fx.put(A2, 0, 100, 0), late = fx.put(A3, 60, 40, 0);
            for (const Id id : {v, a, late}) edit::clipById(fx.s(), id)->linkGroup = 7;
            QVERIFY(markShotChange(fx.s(), 40));
            const Clip& sound = *edit::clipById(fx.s(), a);
            QCOMPARE(edit::clipById(fx.s(), v)->markers.size(), size_t(1));
            QCOMPARE(sound.markers.size(), size_t(1));
            QVERIFY(sound.markers[0].shotChange);
            QCOMPARE(sound.markers[0].t, FrameTime(65));
            QCOMPARE(sound.markerFrame(sound.markers[0]), FrameTime(40));
            QVERIFY(edit::clipById(fx.s(), other)->markers.empty());
            QVERIFY(edit::clipById(fx.s(), late)->markers.empty());
            QCOMPARE(captionShotChanges(fx.s()), std::vector<FrameTime>{40});
            QVERIFY(!markShotChange(fx.s(), 40));
            QCOMPARE(markShotChangeOnLinked(fx.s(), v, 40), 0);
            QCOMPARE(sound.markers.size(), size_t(1));
            // (scene detection's way in: the frame its marker shows at)
            QCOMPARE(markShotChangeOnLinked(fx.s(), v, 70), 2);
            QCOMPARE(edit::clipById(fx.s(), late)->markers.at(0).t, FrameTime(10));
            // The sound keeps it without its picture.
            QVERIFY(removeClips(fx.p, fx.s(), {v}, false).ok);
            QCOMPARE(edit::clipById(fx.s(), a)->markers.size(), size_t(2));
        }

        // The half-second rules at each rate: a caption starting just after a cut starts on it; one ending just before a
        // cut, on it, or just after it ends two frames before it; one whose speech is over well before a cut it runs
        // across ends two frames before it; one starting just before a cut, or running across one with speech that may
        // go on, is reported.
        for (const Rational fps : {Rational{24000, 1001}, Rational{24, 1}, Rational{25, 1}, Rational{30000, 1001}, Rational{60, 1}}) {
            const int zone = shotChangeZone(fps);
            QCOMPARE(zone, fps.toDouble() > 50 ? 30 : fps.toDouble() > 26 ? 15 : 12);
            const FrameTime L = FrameTime(std::lround(3 * fps.toDouble())), half = zone / 2;
            const std::vector<FrameTime> cuts = {600, 1200, 1800, 2400, 3000, 3600};
            Caption spoken{3000 - L, 3000 + L, "Hello there"};
            spoken.wordTimes = {0.0, 0.1};
            std::vector<Caption> caps = {{600 + half, 600 + half + L, "Hello there"},  // starts just after a cut
                                         {1200 - half - L, 1200 - half, "Hello there"},  // ends just before one
                                         {1800 - L, 1800 + half, "Hello there"},       // ends just after one
                                         {2400 - half, 2400 - half + L, "Hello there"},  // starts just before one
                                         spoken,
                                         {3600 - L, 3600 + L, "Hello there"},  // across one, speech unknown
                                         {3600 + L + 50, 3600 + 2 * L + 50, "Hello there"}};
            // Without shot changes the timing is right as it is.
            std::vector<Caption> plain = caps;
            QCOMPARE(fixCaptionTiming(plain, fps), 0);
            QCOMPARE(plain, caps);
            QCOMPARE(fixCaptionTiming(caps, fps, {}, cuts), 4);
            QCOMPARE(caps[0].start, FrameTime(600));
            QCOMPARE(caps[0].end, 600 + half + L);
            QCOMPARE(caps[1].end, FrameTime(1198));
            QCOMPARE(caps[2].end, FrameTime(1798));
            QCOMPARE(caps[3].start, 2400 - half);
            QCOMPARE(caps[4].end, FrameTime(2998));
            QCOMPARE(caps[5].end, 3600 + L);
            for (size_t i = 1; i < caps.size(); ++i) QVERIFY(caps[i].start - caps[i - 1].end >= 2);
            const std::vector<unsigned> issues = checkCaptions(caps, fps, {}, cuts);
            QCOMPARE(issues, (std::vector<unsigned>{0, 0, 0, kCaptionNearShotChange, 0, kCaptionCrossesShotChange, 0}));
            QVERIFY(describeCaptionIssues(issues[3], caps[3], fps).find("within " + std::to_string(zone) + " frames of a shot change") != std::string::npos);
            QCOMPARE(fixCaptionTiming(caps, fps, {}, cuts), 0);
            // Off: shot changes are not looked at.
            CaptionLimits off;
            off.shotZoneSeconds = 0;
            QCOMPARE(checkCaptions(caps, fps, off, cuts), std::vector<unsigned>(caps.size(), 0u));
        }

        // A caption starting just after a cut, the one before running on to it: that one ends the gap before it.
        std::vector<Caption> pair = {{300, 404, "One two three"}, {405, 480, "Four five six"}};
        QCOMPARE(fixCaptionTiming(pair, Rational{24, 1}, {}, {400}), 2);
        QCOMPARE(pair[0].end, FrameTime(398));
        QCOMPARE(pair[1].start, FrameTime(400));
        // Not lengthened over a shot change to be read.
        std::vector<Caption> brief = {{380, 390, "A few words to read here"}};
        QCOMPARE(fixCaptionTiming(brief, Rational{24, 1}, {}, {400}), 1);
        QCOMPARE(brief[0].end, FrameTime(398));
        // Nor over one it ends exactly on (where a caption snapped to the cut ends).
        std::vector<Caption> onCut = {{380, 400, "A few words to read here"}};
        fixCaptionTiming(onCut, Rational{24, 1}, {}, {400});
        QVERIFY2(onCut[0].end <= 400, qPrintable(QString::number(onCut[0].end)));
    }

    void ebuTtD() {
        // A track with no captions: an empty body (a div must hold a paragraph).
        QVERIFY(captionsToEbuTtD({}, Rational{25, 1}, "en", {}).find("<div") == std::string::npos);
        // Written as EBU-TT-D, read back to the same captions (timing to the frame at each rate, lines, place, italics,
        // colours).
        for (const Rational fps : {Rational{24000, 1001}, Rational{25, 1}, Rational{30000, 1001}, Rational{60, 1}}) {
            std::vector<Caption> caps = {{10, 50, "First line\nsecond line"}, {60, 100, "On top & <left>"}, {120, 3600 * 30, "Long"},
                                         {3600 * 30 + 5, 3600 * 30 + 40, "Red"}};
            caps[1].vertical = kCaptionTop, caps[1].align = kCaptionLeft;
            caps[2].italic = true;
            caps[3].colour = "#ff0000";
            CaptionStyle style;
            style.bold = true;
            const std::string doc = captionsToEbuTtD(caps, fps, "de", style);
            QVERIFY(doc.find("<ebuttm:conformsToStandard>urn:ebu:tt:distribution:2018-04</ebuttm:conformsToStandard>") != std::string::npos);
            QVERIFY(doc.find("ttp:timeBase=\"media\"") != std::string::npos && doc.find("xml:lang=\"de\"") != std::string::npos);
            QVERIFY(doc.find("tts:color=\"#ff0000\"") != std::string::npos && doc.find(" tts:color=\"#ff0000\">") == std::string::npos);
            std::vector<Caption> back;
            std::string err;
            QVERIFY2(parseTtml(doc, fps, back, &err), err.c_str());
            QCOMPARE(back, caps);
            // Most captions in a colour of their own: still theirs, the rest the track's.
            std::vector<Caption> mostlyRed = caps;
            mostlyRed[0].colour = mostlyRed[1].colour = "#ff0000";
            QVERIFY(parseTtml(captionsToEbuTtD(mostlyRed, fps, "de", style), fps, back, &err));
            QCOMPARE(back, mostlyRed);
            // By its name as the format to export in.
            CaptionTrack t;
            t.language = "de";
            t.style = style;
            t.captions = caps;
            Sequence seq;
            seq.fps = fps;
            QCOMPARE(exportCaptions(t, seq, "ebu-tt-d"), doc);
            // The EBU's schema passes it, where MONTAGE_TEST_EBUTTD_SCHEMA names it (and xmllint is at hand).
            const QString schema = qEnvironmentVariable("MONTAGE_TEST_EBUTTD_SCHEMA");
            if (schema.isEmpty()) continue;
            QTemporaryFile file(QDir::temp().filePath("ebuttd-XXXXXX.xml"));
            QVERIFY(file.open());
            file.write(doc.data(), qint64(doc.size()));
            file.close();
            QProcess lint;
            lint.setProcessChannelMode(QProcess::MergedChannels);
            lint.start("xmllint", {"--noout", "--nonet", "--schema", schema, file.fileName()});
            QVERIFY2(lint.waitForFinished(120000), "xmllint did not finish");
            QVERIFY2(lint.exitCode() == 0, lint.readAll().constData());
        }
    }

    void captionChecksAndTools() {
        const Rational fps{24, 1};
        std::vector<Caption> caps = {{0, 48, "Short and fine"},
                                     {49, 60, "Way too many characters for such a short line"},
                                     {200, 400, "One\nTwo\nThree"},
                                     {410, 440, "Last"}};
        // Netflix's limits by default: what each caption breaks.
        const std::vector<unsigned> issues = checkCaptions(caps, fps);
        QCOMPARE(issues[0], unsigned(kCaptionGapTooSmall));  // one frame before the next
        QCOMPARE(issues[1], unsigned(kCaptionTooFast | kCaptionLineTooLong | kCaptionTooShort));
        QCOMPARE(issues[2], unsigned(kCaptionTooManyLines | kCaptionTooLong));
        QCOMPARE(issues[3], 0u);
        QVERIFY(std::fabs(captionCps(caps[1], fps) - 45 / (11 / 24.0)) < 1e-9);
        const std::string why = describeCaptionIssues(issues[1], caps[1], fps);
        QVERIFY2(why.find("98.2 characters a second (20 at most)") != std::string::npos, why.c_str());
        QVERIFY2(why.find("a line of 45 characters (42 at most)") != std::string::npos, why.c_str());
        QVERIFY2(why.find("on screen 0.46 s (0.83 s at least)") != std::string::npos, why.c_str());
        // Other limits.
        CaptionLimits kids;
        kids.maxCps = 5;
        QVERIFY(checkCaptions(caps, fps, kids)[0] & kCaptionTooFast);

        // Fix Timing: the first ends two frames before the next, the fast one stays up long enough to read
        // (45 characters at 20 a second: 54 frames), a short pause before the last closes to two frames.
        QCOMPARE(fixCaptionTiming(caps, fps), 3);
        QCOMPARE(caps[0].end, FrameTime(47));
        QCOMPARE(caps[1].end, FrameTime(103));
        QCOMPARE(caps[2].end, FrameTime(408));
        QCOMPARE(caps[3].end, FrameTime(440));
        const std::vector<unsigned> after = checkCaptions(caps, fps);
        QCOMPARE(after[0], 0u);
        QCOMPARE(after[1], unsigned(kCaptionLineTooLong));  // only the text can fix that
        QCOMPARE(fixCaptionTiming(caps, fps), 0);
        // It never runs into the next caption: a slow reader's limits stop at the gap.
        std::vector<Caption> tight = {{0, 10, "Some words to read"}, {20, 40, "Next"}};
        fixCaptionTiming(tight, fps, kids);
        QCOMPARE(tight[0].end, FrameTime(18));

        // Shift: chosen captions, all of them, never before the start.
        std::vector<Caption> moved = caps;
        QVERIFY(shiftCaptions(moved, {3}, 10));
        QCOMPARE(moved[3].start, FrameTime(420));
        QCOMPARE(moved[2].start, FrameTime(200));
        QVERIFY(shiftCaptions(moved, {}, 24));
        QCOMPARE(moved[0].start, FrameTime(24));
        QVERIFY(shiftCaptions(moved, {}, -100));  // only as far as frame 0
        QCOMPARE(moved[0].start, FrameTime(0));
        QCOMPARE(moved[3].start, FrameTime(420));
        QVERIFY(!shiftCaptions(moved, {}, -5));

        // Sync to two points: 24 -> 48 and 240 -> 480 doubles the times around them.
        std::vector<Caption> synced = {{24, 48, "a"}, {120, 168, "b"}, {240, 264, "c"}};
        QVERIFY(syncCaptions(synced, 24, 48, 240, 480));
        QCOMPARE(synced[0].start, FrameTime(48));
        QCOMPARE(synced[0].end, FrameTime(96));
        QCOMPARE(synced[1].start, FrameTime(240));
        QCOMPARE(synced[2].start, FrameTime(480));
        QVERIFY(!syncCaptions(synced, 10, 0, 10, 20));

        // Find and replace: any case by default, whole words when asked, only the chosen captions.
        std::vector<Caption> words = {{0, 10, "Way too many"}, {20, 30, "Toots TOO"}};
        QCOMPARE(replaceInCaptions(words, {}, "too", "so", false, true), 2);
        QCOMPARE(words[0].text, std::string("Way so many"));
        QCOMPARE(words[1].text, std::string("Toots so"));
        QCOMPARE(replaceInCaptions(words, {1}, "o", "0", true, false), 3);
        QCOMPARE(words[0].text, std::string("Way so many"));
        QCOMPARE(words[1].text, std::string("T00ts s0"));
        QCOMPARE(replaceInCaptions(words, {}, "a.b", "x"), 0);  // literal, not a pattern
        QCOMPARE(replaceInCaptions(words, {}, "$", "\\1"), 0);
    }

    void midiAndMackieControl() {
        // ---- Splitting a MIDI stream into messages.
        std::vector<MidiMessage> got;
        auto feed = [&](std::vector<uint8_t> bytes) {
            got.clear();
            MidiParser parser;
            parser.feed(bytes.data(), bytes.size(), [&](const MidiMessage& m) { got.push_back(m); });
        };
        feed({0x90, 0x10, 0x7F, 0x10, 0x00});  // running status
        QCOMPARE(got, (std::vector<MidiMessage>{{0x90, 0x10, 0x7F}, {0x90, 0x10, 0x00}}));
        feed({0x90, 0x10, 0xF8, 0x7F});  // a clock tick inside a message
        QCOMPARE(got, (std::vector<MidiMessage>{{0xF8}, {0x90, 0x10, 0x7F}}));
        feed({0xD0, 0x25, 0x2C, 0xE8, 0x00, 0x40});  // one data byte (and running status), then pitch bend
        QCOMPARE(got, (std::vector<MidiMessage>{{0xD0, 0x25}, {0xD0, 0x2C}, {0xE8, 0x00, 0x40}}));
        feed({0xF0, 0x00, 0x00, 0x66, 0x14, 0x01, 0x05, 0xF7, 0x12, 0x90, 0x5E, 0x7F});  // exclusive, a stray byte, a note
        QCOMPARE(got, (std::vector<MidiMessage>{{0xF0, 0x00, 0x00, 0x66, 0x14, 0x01, 0x05, 0xF7}, {0x90, 0x5E, 0x7F}}));
        feed({0xF0, 0x00, 0x66, 0xB0, 0x3C, 0x01, 0xF6});  // an exclusive cut short by a status; tune request
        QCOMPARE(got, (std::vector<MidiMessage>{{0xB0, 0x3C, 0x01}, {0xF6}}));
        QCOMPARE(midiDataBytes(0xC3), 1);
        QCOMPARE(midiDataBytes(0xF2), 2);

        // ---- Mackie Control: what the surface says.
        using mcu::Event;
        auto ev = [](MidiMessage m) { return mcu::decode(m); };
        Event e = ev({0xE3, 0x00, 0x40});
        QVERIFY(e.kind == Event::Fader && e.index == 3 && e.value == 0x2000);
        e = ev({0x90, 0x68, 0x7F});
        QVERIFY(e.kind == Event::Touch && e.index == 0 && e.down);
        e = ev({0x90, 0x70, 0x00});
        QVERIFY(e.kind == Event::Touch && e.index == mcu::kMasterChannel && !e.down);
        e = ev({0xB0, 0x12, 0x41});
        QVERIFY(e.kind == Event::VPot && e.index == 2 && e.value == -1);
        QCOMPARE(ev({0xB0, 0x12, 0x03}).value, 3);
        QCOMPARE(ev({0xB0, 0x12, 0x40}).value, -1);  // a zero count is still a step
        e = ev({0xB0, 0x3C, 0x05});
        QVERIFY(e.kind == Event::Jog && e.value == 5);
        e = ev({0x90, 0x5E, 0x7F});
        QVERIFY(e.kind == Event::Button && e.index == mcu::Play && e.down);
        e = ev({0x80, 0x5E, 0x40});
        QVERIFY(e.kind == Event::Button && !e.down);
        QVERIFY(ev({0xF8}).kind == Event::None);
        int device = 0, command = 0;
        QVERIFY(mcu::surfaceSysex({0xF0, 0x00, 0x00, 0x66, 0x14, 0x01, 1, 2, 3, 0xF7}, device, command) && device == 0x14 && command == 1);
        QVERIFY(!mcu::surfaceSysex({0xF0, 0x00, 0x20, 0x32, 0x14, 0x01, 0xF7}, device, command));

        // ---- What it is told.
        QCOMPARE(mcu::fader(8, 16383), (MidiMessage{0xE8, 0x7F, 0x7F}));
        QCOMPARE(mcu::led(mcu::Mute + 1, 2), (MidiMessage{0x90, 0x11, 0x7F}));
        QCOMPARE(mcu::led(mcu::Record, 1), (MidiMessage{0x90, 0x5F, 0x01}));
        QCOMPARE(mcu::panRing(-1), 1);
        QCOMPARE(mcu::panRing(0), 6);
        QCOMPARE(mcu::panRing(1), 11);
        QCOMPARE(mcu::ring(3, 6), (MidiMessage{0xB0, 0x33, 0x06}));
        QCOMPARE(mcu::meter(2, 12), (MidiMessage{0xD0, 0x2C}));
        QCOMPARE(mcu::meterLevel(0), 0);
        QCOMPARE(mcu::meterLevel(1.0), 12);
        QCOMPARE(mcu::meterLevel(0.51), 9);  // -5.8 dB
        QCOMPARE(mcu::meterLevel(0.5), 8);   // -6.02 dB, just under
        QCOMPARE(mcu::meterLevel(2.0), 13);
        QCOMPARE(mcu::meterMode(1, 3), (MidiMessage{0xF0, 0x00, 0x00, 0x66, 0x14, 0x20, 0x01, 0x03, 0xF7}));
        const MidiMessage text = mcu::lcd(7, "Vo\xc3\xa7");
        QCOMPARE(text, (MidiMessage{0xF0, 0x00, 0x00, 0x66, 0x14, 0x12, 0x07, 'V', 'o', '?', '?', 0xF7}));
        QCOMPARE(mcu::stripText("Dialogue A"), std::string("Dialog "));
        QCOMPARE(mcu::stripText("Ça va"), std::string("?a va  "));
        // The timecode display: 3-2-2-3 digits, dots after the hours, minutes and seconds, 0x40 the rightmost.
        const std::vector<MidiMessage> tc = mcu::timecode("01:02:03:04");
        QCOMPARE(tc.size(), size_t(10));
        const uint8_t want[10] = {0x34, 0x30, 0x20, 0x73, 0x30, 0x72, 0x30, 0x71, 0x30, 0x20};
        for (int i = 0; i < 10; ++i) QCOMPARE(tc[size_t(i)], (MidiMessage{0xB0, uint8_t(0x40 + i), want[i]}));
        // Dots only after groups that are there: none for a blank display, and only after the seconds for "12:34".
        for (const MidiMessage& m : mcu::timecode("")) QCOMPARE(m[2], uint8_t(0x20));
        const std::vector<MidiMessage> short_ = mcu::timecode("12:34");
        for (int i = 0; i < 10; ++i) QCOMPARE(bool(short_[size_t(i)][2] & 0x40), i == 3);
        QCOMPARE(mcu::assignment("3"), (std::vector<MidiMessage>{{0xB0, 0x4B, 0x20}, {0xB0, 0x4A, 0x33}}));
        // The fader law, both ways; the top of a fader's ten-bit travel reads as the top.
        QCOMPARE(mcu::faderValue(-100), 0);
        QCOMPARE(mcu::faderValue(12), 16383);
        QCOMPARE(mcu::faderValue(0), int(std::lround(0.75 * 16383)));
        for (double db : {-60.0, -30.0, -12.0, -6.0, 0.0, 6.0, 11.0}) QVERIFY(std::fabs(mcu::faderDb(mcu::faderValue(db)) - db) < 0.01);
        QCOMPARE(mcu::faderDb(0x3F70), 12.0);
        QVERIFY(mcu::faderDb(mcu::faderValue(-6) + 100) > -6);
    }

    // The sound-effect sampler's engine: notes start at their sample, velocity layers switch at their boundaries,
    // round robin takes turns, a choke stops the voice before within a millisecond, a held note releases, variation
    // follows the pass's seed, a live note starts at the next block, and Split by Onsets finds hits to the millisecond.
    void samplerEngine() {
        using namespace sampler;
        const int rate = 48000;
        // Sounds of one level each, so which one played can be read off the output.
        auto level = [&](float v, int frames) {
            auto b = std::make_shared<AudioBuffer>();
            b->sampleRate = rate, b->channels = 2;
            b->samples.assign(size_t(frames) * 2, v);
            return AudioBufferPtr(b);
        };
        std::map<std::string, AudioBufferPtr> files{{"a", level(0.25f, 200)}, {"b", level(0.5f, 200)}, {"c", level(0.75f, 200)},
                                                    {"long", level(0.5f, rate)}, {"short", level(0.25f, rate)}};
        const Loader load = [&](const std::string& path, int, std::string*) {
            const auto it = files.find(path);
            return it == files.end() ? AudioBufferPtr() : it->second;
        };
        auto sound = [](const char* path, int lo = 1, int hi = 127) { return SamplerSound{path, 0, 0, lo, hi}; };
        SamplerSettings set;
        SamplerSlot layered, robin, left, right, held, varied, lost;
        layered.key = 60, layered.sounds = {sound("a", 1, 63), sound("b", 64, 127)};
        robin.key = 62, robin.sounds = {sound("a"), sound("b"), sound("c")};
        left.key = 64, left.choke = 1, left.sounds = {sound("long")};
        right.key = 65, right.choke = 1, right.sounds = {sound("short")};
        held.key = 67, held.oneShot = false, held.release = 0.01, held.sounds = {sound("long")};
        varied.key = 69, varied.pitchVariation = 2, varied.levelVariation = 3, varied.sounds = {sound("long")};
        lost.key = 71, lost.sounds = {sound("nowhere")};
        set.pads = {layered, robin, left, right, held, varied, lost};
        std::vector<std::string> missing;
        const KitPtr kit = loadKit(set, rate, &missing, load);
        QCOMPARE(missing, std::vector<std::string>{"nowhere"});
        auto first = [](const std::vector<float>& v, size_t from = 0) {
            for (size_t i = from; i < v.size() / 2; ++i)
                if (v[i * 2] != 0) return int64_t(i);
            return int64_t(-1);
        };
        auto near = [](double a, double b) { return std::fabs(a - b) < 1e-6; };

        // A note at a known sample starts there, whatever the blocks.
        {
            Engine e(rate);
            e.setKit(kit);
            e.noteOn(60, 127, 1000);
            std::vector<float> out(4096 * 2);
            for (int at = 0; at < 4096; at += 300) e.render(at, std::min(300, 4096 - at), out.data() + size_t(at) * 2);
            QCOMPARE(first(out), int64_t(1000));
            QVERIFY(near(out[1000 * 2], 0.5) && near(out[1199 * 2 + 1], 0.5));
            QCOMPARE(out[1200 * 2], 0.0f);  // (the sound is 200 samples long)
            QCOMPARE(e.activeVoices(), 0);
        }
        // Velocity layers switch at their boundary.
        QVERIFY(near(renderNotes(kit, {{60, 63, 0, 10}}, 1, 0, 100)[0], 0.25 * 63 / 127.0));
        QVERIFY(near(renderNotes(kit, {{60, 64, 0, 10}}, 1, 0, 100)[0], 0.5 * 64 / 127.0));
        // Round robin: a, b, c, a.
        {
            const auto out = renderNotes(kit, {{62, 127, 0, 10}, {62, 127, 1000, 10}, {62, 127, 2000, 10}, {62, 127, 3000, 10}}, 1, 0, 4000);
            QVERIFY(near(out[0], 0.25) && near(out[2000], 0.5) && near(out[4000], 0.75) && near(out[6000], 0.25));
        }
        // A choke: the left foot's voice is gone within a millisecond of the right foot's note.
        {
            const auto out = renderNotes(kit, {{64, 127, 0, 10}, {65, 127, 4800, 10}}, 1, 0, 9600);
            QVERIFY(near(out[4799 * 2], 0.5));
            int64_t alone = -1;
            for (int64_t i = 4800; i < 9600 && alone < 0; ++i)
                if (near(out[size_t(i) * 2], 0.25)) alone = i;
            QVERIFY2(alone >= 4800 && alone <= 4800 + rate / 1000, qPrintable(QString::number(alone)));
            for (int64_t i = alone; i < 9600; ++i) QVERIFY(near(out[size_t(i) * 2], 0.25));
        }
        // A held note plays while held, then for its release.
        {
            const auto out = renderNotes(kit, {{67, 127, 0, 2400}}, 1, 0, 4000);
            QVERIFY(near(out[2399 * 2], 0.5));
            QVERIFY(out[2600 * 2] > 0 && out[2600 * 2] < 0.5f);
            QCOMPARE(out[(2400 + 480) * 2], 0.0f);
            QCOMPARE(renderNotes(kit, {{67, 127, 0, 2400}}, 1, 0).size(), size_t(2400 + 480) * 2);
        }
        // Variation: the same seed gives the same hit, another seed another, within the slot's range.
        {
            const auto a = renderNotes(kit, {{69, 100, 0, 10}}, 7, 0), b = renderNotes(kit, {{69, 100, 0, 10}}, 7, 0);
            const auto c = renderNotes(kit, {{69, 100, 0, 10}}, 8, 0);
            QVERIFY(a == b);
            QVERIFY(a != c);
            for (const auto* v : {&a, &c}) {
                const double gain = (*v)[0] / (0.5 * 100 / 127.0);
                QVERIFY(gain >= std::pow(10.0, -3 / 20.0) - 1e-6 && gain <= std::pow(10.0, 3 / 20.0) + 1e-6);
                const double length = double(v->size() / 2) / rate;  // (a second's sound, pitched up to 2 semitones either way)
                QVERIFY(length >= std::pow(2.0, -2 / 12.0) - 1e-3 && length <= std::pow(2.0, 2 / 12.0) + 1e-3);
            }
        }
        // Played live: the note sounds at the start of the next block, and the pass, recorded at the sample the picture
        // showed (what was sent to the device but not yet heard taken off), places the hit there.
        {
            const int block = 512, latency = 3840;  // (80 ms of the device's buffer)
            const int64_t pressed = 10000;          // the sample heard when the key went down
            Engine live(rate);
            live.setKit(kit);
            std::vector<float> out(size_t(20000) * 2);
            int64_t rendered = 0;
            bool down = false;
            while (rendered + block <= 20000) {
                if (!down && rendered - latency >= pressed) {  // (the device asks for its next block)
                    live.noteOn(64, 127);
                    down = true;
                }
                live.render(rendered, block, out.data() + size_t(rendered) * 2);
                rendered += block;
            }
            const int64_t sounded = first(out);
            QVERIFY(sounded >= pressed + latency && sounded < pressed + latency + block);
            QCOMPARE(sounded % block, int64_t(0));
            QCOMPARE(first(renderNotes(kit, {{64, 127, pressed, 100}}, 1, 0, 20000)), pressed);
        }
        // Split by Onsets: 20 hits found within a millisecond.
        {
            AudioBuffer rec;
            rec.sampleRate = rate, rec.channels = 2;
            rec.samples.assign(size_t(rate) * 10 * 2, 0.0f);
            uint32_t noise = 12345;
            auto rnd = [&] {
                noise = noise * 1664525u + 1013904223u;
                return float(int32_t(noise >> 8) - (1 << 23)) / float(1 << 23);
            };
            for (auto& v : rec.samples) v = rnd() * 1e-4f;
            std::vector<double> hits;
            for (int i = 0; i < 20; ++i) {
                const double t = 0.25 + i * 0.47 + ((i * 37) % 11) * 0.003;
                hits.push_back(t);
                const int64_t at = std::llround(t * rate);
                for (int64_t k = 0; k < rate / 5 && at + k < rate * 10; ++k) {
                    const float v = rnd() * 0.5f * float(std::exp(-double(k) / (0.03 * rate)));
                    rec.samples[size_t(at + k) * 2] += v, rec.samples[size_t(at + k) * 2 + 1] += v;
                }
            }
            const auto slices = splitByOnsets(rec);
            QCOMPARE(int(slices.size()), 20);
            for (int i = 0; i < 20; ++i) {
                QVERIFY2(std::fabs(slices[size_t(i)].first - hits[size_t(i)]) <= 0.001,
                         qPrintable(QStringLiteral("hit %1 at %2, found %3").arg(i).arg(hits[size_t(i)]).arg(slices[size_t(i)].first)));
                QVERIFY(near(slices[size_t(i)].second, i < 19 ? slices[size_t(i) + 1].first : 10.0));
            }
        }
    }

    void samplerVelocityCurves() {
        using namespace sampler;
        // Every velocity 1-127 as the curve says: as played, soft (light playing louder), hard, and drawn.
        SamplerSlot sl;
        for (int v = 1; v <= 127; ++v) QCOMPARE(curveVelocity(sl, v), v);
        QCOMPARE(curveVelocity(sl, 0), 1);
        QCOMPARE(curveVelocity(sl, 200), 127);
        sl.velocityCurve = 1;
        for (int v = 1; v <= 127; ++v) {
            QCOMPARE(curveVelocity(sl, v), int(std::lround(127 * std::sqrt(v / 127.0))));
            QVERIFY(curveVelocity(sl, v) >= v);
            if (v > 1) QVERIFY(curveVelocity(sl, v) >= curveVelocity(sl, v - 1));
        }
        QCOMPARE(curveVelocity(sl, 64), 90);
        sl.velocityCurve = 2;
        for (int v = 1; v <= 127; ++v) {
            QCOMPARE(curveVelocity(sl, v), std::max(1, int(std::lround(127 * std::pow(v / 127.0, 2.0)))));
            QVERIFY(curveVelocity(sl, v) <= v);
        }
        QCOMPARE(curveVelocity(sl, 64), 32);
        sl.velocityCurve = 3;
        sl.velocityPoints = {{127, 100}, {1, 20}, {64, 64}};  // (in any order)
        QCOMPARE(curveVelocity(sl, 1), 20);
        QCOMPARE(curveVelocity(sl, 32), 42);
        QCOMPARE(curveVelocity(sl, 64), 64);
        QCOMPARE(curveVelocity(sl, 96), 82);
        QCOMPARE(curveVelocity(sl, 127), 100);
        sl.velocityPoints = {{40, 10}, {80, 120}};  // (level outside the points)
        QCOMPARE(curveVelocity(sl, 5), 10);
        QCOMPARE(curveVelocity(sl, 60), 65);
        QCOMPARE(curveVelocity(sl, 110), 120);
        sl.velocityPoints.clear();
        QCOMPARE(curveVelocity(sl, 77), 77);  // (drawn with no points: as played)

        // Through the engine: the curved velocity picks the layer and sets the level.
        const int rate = 48000;
        auto level = [&](float v) {
            auto b = std::make_shared<AudioBuffer>();
            b->sampleRate = rate, b->channels = 2;
            b->samples.assign(size_t(400) * 2, v);
            return AudioBufferPtr(b);
        };
        std::map<std::string, AudioBufferPtr> files{{"soft", level(0.5f)}, {"loud", level(1.0f)}};
        const Loader load = [&](const std::string& path, int, std::string*) { return files.at(path); };
        SamplerSettings st;
        SamplerSlot layered;
        layered.key = 40;
        layered.sounds = {{"soft", 0, 0, 1, 63}, {"loud", 0, 0, 64, 127}};
        layered.velocityCurve = 1;
        st.pads.push_back(layered);
        Engine e(rate);
        e.setKit(loadKit(st, rate, nullptr, load));
        auto hit = [&](int velocity) {
            std::vector<float> out(64 * 2, 0.0f);
            e.reset();
            e.noteOn(40, velocity, 0);
            e.render(0, 64, out.data());
            return out[10];
        };
        QVERIFY(std::fabs(hit(40) - 71 / 127.0) < 1e-6);        // (40 comes out 71: the loud layer)
        QVERIFY(std::fabs(hit(10) - 0.5 * 36 / 127.0) < 1e-6);  // (10 comes out 36: the soft one)
        st.pads[0].velocityCurve = 2;
        e.setKit(loadKit(st, rate, nullptr, load));
        QVERIFY(std::fabs(hit(100) - 79 / 127.0) < 1e-6);       // (hard: 100 comes out 79)
        QVERIFY(std::fabs(hit(80) - 0.5 * 50 / 127.0) < 1e-6);  // (80 comes out 50: the soft layer)
    }

    void samplerSendsSlotsToTheirTracks() {
        using namespace sampler;
        // A slot sent to another track is rendered into that track's block and nowhere else. One sent nowhere, or to a
        // track the render has no block for, stays in the sampler's own. A choke group still cuts across the blocks.
        const int rate = 48000;
        auto level = [&](float v) {
            auto b = std::make_shared<AudioBuffer>();
            b->sampleRate = rate, b->channels = 2;
            b->samples.assign(size_t(4800) * 2, v);
            return AudioBufferPtr(b);
        };
        std::map<std::string, AudioBufferPtr> files{{"own", level(0.25f)}, {"seven", level(0.5f)}, {"nine", level(1.0f)}};
        const Loader load = [&](const std::string& path, int, std::string*) { return files.at(path); };
        SamplerSettings st;
        auto slot = [&](int key, const char* sound, Id output, int choke) {
            SamplerSlot sl;
            sl.key = key;
            sl.sounds = {{sound, 0, 0, 1, 127}};
            sl.output = output;
            sl.choke = choke;
            st.pads.push_back(sl);
        };
        slot(40, "own", 0, 0);
        slot(41, "seven", 7, 1);
        slot(42, "nine", 9, 1);
        Engine e(rate);
        e.setKit(loadKit(st, rate, nullptr, load));
        const int frames = 256;
        std::vector<float> own(frames * 2, 0.0f), seven(frames * 2, 0.0f), nine(frames * 2, 0.0f);
        const Engine::Send sends[2] = {{7, seven.data()}, {9, nine.data()}};
        e.noteOn(40, 127, 0);
        e.noteOn(41, 127, 0);
        e.noteOn(42, 127, 100);  // (it cuts key 41, its choke group, from frame 100)
        e.render(0, frames, own.data(), sends, 2);
        for (int i = 0; i < frames * 2; ++i) QCOMPARE(own[size_t(i)], 0.25f);
        for (int i = 0; i < 100 * 2; ++i) {
            QCOMPARE(seven[size_t(i)], 0.5f);
            QCOMPARE(nine[size_t(i)], 0.0f);
        }
        for (int i = 100 * 2; i < frames * 2; ++i) QCOMPARE(nine[size_t(i)], 1.0f);
        QVERIFY(seven[100 * 2] < 0.5f);                                            // (fading from the frame it was cut at)
        for (int i = 150 * 2; i < frames * 2; ++i) QCOMPARE(seven[size_t(i)], 0.0f);  // (gone within a millisecond)
        // No block for track 9: its slot is heard with the sampler's own.
        e.reset();
        std::fill(own.begin(), own.end(), 0.0f);
        std::fill(seven.begin(), seven.end(), 0.0f);
        e.noteOn(42, 127, 0);
        e.render(0, frames, own.data(), sends, 1);
        for (int i = 0; i < frames * 2; ++i) {
            QCOMPARE(own[size_t(i)], 1.0f);
            QCOMPARE(seven[size_t(i)], 0.0f);
        }
        // Rendered without sends, everything is in the one block.
        e.reset();
        std::fill(own.begin(), own.end(), 0.0f);
        e.noteOn(41, 127, 0);
        e.render(0, frames, own.data());
        for (int i = 0; i < frames * 2; ++i) QCOMPARE(own[size_t(i)], 0.5f);
    }

    void samplerStreamsLongSounds() {
        using namespace sampler;
        // A ten-minute sound (thirty seconds under valgrind: MONTAGE_TEST_SHORT) streamed from a slow disk, its first second
        // in memory: played offline (as a pass is rendered) it is the same sound sample for sample as when it is held in
        // memory whole, and played block by block at the device's pace no frame comes late.
        const int rate = 48000;
        const int64_t frames = int64_t(rate) * (qEnvironmentVariableIsSet("MONTAGE_TEST_SHORT") ? 30 : 600);
        auto whole = std::make_shared<AudioBuffer>();
        whole->sampleRate = rate, whole->channels = 2;
        whole->samples.resize(size_t(frames) * 2);
        uint32_t x = 12345;
        for (int64_t i = 0; i < frames; ++i) {
            x = x * 1664525u + 1013904223u;  // (no two stretches alike)
            whole->samples[size_t(i) * 2] = float(0.4 * std::sin(double(i) * 0.0131)) + float(x >> 8) / float(1 << 24) * 0.1f;
            whole->samples[size_t(i) * 2 + 1] = float((i % 9973) - 4986) / 9973.0f;
        }
        const Loader load = [&](const std::string&, int, std::string*) { return AudioBufferPtr(whole); };
        SamplerSettings st;
        SamplerSlot all, stretch;
        all.key = 60;
        all.sounds = {{"long", 0, 0, 1, 127}};
        stretch.key = 61;
        stretch.sounds = {{"long", 12.5, 0, 1, 127}};  // (from 12.5 s into the file)
        st.pads = {all, stretch};
        QTemporaryDir cache;
        StreamOptions never;
        never.longerThan = 0;
        StreamOptions streamed;
        streamed.longerThan = 10;  // (the stretch from 12.5 s is streamed too in the thirty-second run)
        streamed.cacheDir = cache.path().toStdString();
        KitPtr memory = loadKit(st, rate, nullptr, load, never);
#ifdef Q_OS_LINUX
        // While the cache file is written, every handle on a file in the cache is closed in any program Montage starts
        // (nightly 27 Nov: the one written to was opened without that); looked at every millisecond or so.
        std::atomic<bool> writing{true};
        std::atomic<int> looks{0};
        std::mutex inheritedM;
        QStringList inherited;
        std::thread watch([&] {
            const QString in = QDir(cache.path()).canonicalPath() + QLatin1Char('/');
            while (writing.load()) {
                const QDir fds(QStringLiteral("/proc/self/fd"));
                for (const QString& name : fds.entryList(QDir::Files | QDir::System | QDir::NoDotAndDotDot)) {
                    const QString target = QFile::symLinkTarget(fds.filePath(name));
                    if (!target.startsWith(in)) continue;
                    const int flags = ::fcntl(name.toInt(), F_GETFD);
                    if (flags >= 0 && !(flags & FD_CLOEXEC)) {
                        std::lock_guard l(inheritedM);
                        inherited << target;
                    }
                }
                ++looks;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
#endif
        KitPtr disk = loadKit(st, rate, nullptr, load, streamed);
#ifdef Q_OS_LINUX
        writing = false;
        watch.join();
        QVERIFY(looks.load() > 0);
        QVERIFY2(inherited.isEmpty(), qPrintable(inherited.join(", ")));
#endif
        QVERIFY(!memory->pads[0].sounds[0].disk);
        const Kit::Sound& sd = disk->pads[0].sounds[0];
        QVERIFY(sd.disk && sd.head == rate && sd.buffer->frames() == rate && sd.end == frames);
        QVERIFY(disk->pads[1].sounds[0].disk && disk->pads[1].sounds[0].start == std::llround(12.5 * rate));
        const std::string cacheFile = sd.disk->file;
        QVERIFY(QFileInfo::exists(QString::fromStdString(cacheFile)));
#ifdef Q_OS_LINUX
        {
            // The cache file is held open, and closed in any program Montage starts (nightly 23 Nov: a plug-in host
            // inherited it and its lock, so the cache could not be tidied while the host ran).
            int held = 0;
            const QDir fds(QStringLiteral("/proc/self/fd"));
            for (const QString& name : fds.entryList(QDir::Files | QDir::System | QDir::NoDotAndDotDot)) {
                if (QFile::symLinkTarget(fds.filePath(name)) != QString::fromStdString(cacheFile)) continue;
                ++held;
                QVERIFY2(::fcntl(name.toInt(), F_GETFD) & FD_CLOEXEC, qPrintable(name));
            }
            QVERIFY(held >= 1);
        }
#endif
        {
            // Offline, the disk at 100 MB/s: both keys, the second a little later.
            setDiskThrottle(0.01);
            Engine a(rate), b(rate);
            a.setBlocking(true);
            b.setBlocking(true);
            a.setKit(memory);
            b.setKit(disk);
            for (Engine* e : {&a, &b}) {
                e->noteOn(60, 127, 0);
                e->noteOn(61, 90, 4801);
            }
            const int chunk = 48000;
            std::vector<float> ma(size_t(chunk) * 2), mb(size_t(chunk) * 2);
            for (int64_t at = 0; at < frames + rate; at += chunk) {
                std::fill(ma.begin(), ma.end(), 0.0f);
                std::fill(mb.begin(), mb.end(), 0.0f);
                a.render(at, chunk, ma.data());
                b.render(at, chunk, mb.data());
                if (std::memcmp(ma.data(), mb.data(), ma.size() * sizeof(float)) != 0) {
                    size_t k = 0;
                    while (ma[k] == mb[k]) ++k;
                    QFAIL(qPrintable(QStringLiteral("differs at frame %1").arg(at + int64_t(k / 2))));
                }
            }
            QCOMPARE(b.activeVoices(), 0);
#ifdef Q_OS_LINUX
            // Every handle on the cache file is closed in any program Montage starts, the disk reader's own too
            // (nightly 25 Nov: it was opened without that). The held one is always there; the disk reader's is there
            // once it has read (at full speed always, not under a slow checker such as valgrind).
            int held = 0;
            const QDir fds(QStringLiteral("/proc/self/fd"));
            for (const QString& name : fds.entryList(QDir::Files | QDir::System | QDir::NoDotAndDotDot)) {
                if (QFile::symLinkTarget(fds.filePath(name)) != QString::fromStdString(cacheFile)) continue;
                ++held;
                QVERIFY2(::fcntl(name.toInt(), F_GETFD) & FD_CLOEXEC, qPrintable(name));
            }
            QVERIFY(held >= 1);
#endif
        }
        {
            // At the device's pace (blocks of 256), the disk at 2 MB/s (five times what a voice needs): nothing late.
            setDiskThrottle(0.5);
            Engine a(rate), b(rate);
            a.setKit(memory);
            b.setKit(disk);
            a.noteOn(61, 100, 0);
            b.noteOn(61, 100, 0);
            const int64_t before = streamUnderruns();
            std::vector<float> ma(512), mb(512);
            QElapsedTimer clock;
            clock.start();
            for (int64_t at = 0; at < 3 * rate; at += 256) {
                std::fill(ma.begin(), ma.end(), 0.0f);
                std::fill(mb.begin(), mb.end(), 0.0f);
                a.render(at, 256, ma.data());
                b.render(at, 256, mb.data());
                QVERIFY2(ma == mb, qPrintable(QStringLiteral("differs in the block at %1").arg(at)));
                const qint64 due = (at + 256) * 1000000 / rate;  // (microseconds)
                const qint64 now = clock.nsecsElapsed() / 1000;
                if (due > now) QThread::usleep(unsigned(due - now));
            }
            QCOMPARE(streamUnderruns(), before);
            // Asked for far faster than the disk gives it (and not waiting, as the audio thread never does): silence
            // where it has not caught up, counted.
            Engine c(rate);
            c.setKit(disk);
            c.noteOn(60, 100, 0);
            std::vector<float> mc(size_t(rate) * 2);
            for (int64_t at = 0; at < 3 * rate; at += rate) c.render(at, rate, mc.data());
            QVERIFY(streamUnderruns() > before);
            setDiskThrottle(0);
        }
        memory.reset();
        disk.reset();
        QVERIFY(!QFileInfo::exists(QString::fromStdString(cacheFile)));  // (a loader's sound: its cache goes with the kit)
    }

    void midiLearnMapping() {
        using namespace montage::midimap;
        // ---- Decoding: synthetic byte streams through MidiParser and the decoder.
        Decoder decoder;
        auto decode = [&](const std::vector<uint8_t>& bytes) {
            std::vector<Event> events;
            MidiParser parser;
            parser.feed(bytes.data(), bytes.size(), [&](const MidiMessage& m) {
                decoder.feed(m, [&](const Event& e) { events.push_back(e); });
            });
            return events;
        };
        auto events = decode({0x99, 36, 100, 0x89, 36, 0x40, 0xC2, 5, 0xE0, 0x7F, 0x7F, 0xF8});
        QCOMPARE(events.size(), size_t(4));
        QVERIFY(events[0].key == (Key{Kind::Note, 9, 36}) && events[0].value == 100);
        QVERIFY(events[1].key == (Key{Kind::Note, 9, 36}) && events[1].value == 0);
        QVERIFY(events[2].key == (Key{Kind::Program, 2, 5}));
        QVERIFY(events[3].key == (Key{Kind::PitchBend, 0, 0}) && events[3].value == 16383 && events[3].position() == 1.0);
        // Every controller reads as 7-bit; one followed straight away by its partner (n + 32) is a 14-bit pair too,
        // reported on the fine half.
        decoder.reset();
        events = decode({0xB0, 7, 64, 0xB0, 39, 1, 0xB0, 7, 65, 0xB0, 39, 2, 0xB0, 20, 3});
        QCOMPARE(events.size(), size_t(7));
        QVERIFY(events[0].key == (Key{Kind::Cc, 0, 7}) && events[0].value == 64 && events[0].resolution == 128);
        QVERIFY(events[1].key == (Key{Kind::Cc, 0, 39}) && events[1].value == 1);
        QVERIFY(events[2].key == (Key{Kind::Cc14, 0, 7}) && events[2].value == (64 << 7 | 1) && events[2].resolution == 16384);
        QVERIFY(events[5].key == (Key{Kind::Cc14, 0, 7}) && events[5].value == (65 << 7 | 2));
        QVERIFY(events[6].key == (Key{Kind::Cc, 0, 20}) && events[6].value == 3);
        // A fader on CC 0 and a button on CC 32 (as a nanoKONTROL2 has): the button's press, even straight after the
        // fader, leaves both working as 7-bit controllers; only a fine half arriving alone after a real pair has been
        // seen a few times counts as one.
        decoder.reset();
        events = decode({0xB0, 0, 10, 0xB0, 32, 127, 0xB0, 0, 11, 0xB0, 16, 1, 0xB0, 32, 0});
        QCOMPARE(std::count_if(events.begin(), events.end(), [](const Event& e) { return e.key.kind == Kind::Cc; }), 5);
        QVERIFY(events.back().key == (Key{Kind::Cc, 0, 32}) && events.back().value == 0);
        decoder.reset();
        events = decode({0xB0, 7, 1, 0xB0, 39, 1, 0xB0, 7, 1, 0xB0, 39, 2, 0xB0, 7, 1, 0xB0, 39, 3, 0xB0, 7, 1, 0xB0, 39, 4, 0xB0, 39, 5});
        QVERIFY(events.back().key == (Key{Kind::Cc14, 0, 7}) && events.back().value == (1 << 7 | 5));
        // NRPN 3:4 sending both halves, RPN 0:0 only the coarse one, then data entry with no parameter chosen.
        decoder.reset();
        events = decode({0xB1, 99, 3, 0xB1, 98, 4, 0xB1, 6, 10, 0xB1, 38, 20, 0xB1, 6, 11, 0xB1, 38, 21, 0xB1, 101, 0,
                         0xB1, 100, 0, 0xB1, 6, 2, 0xB1, 101, 127, 0xB1, 100, 127, 0xB1, 6, 9});
        QCOMPARE(events.size(), size_t(5));
        const Key nrpn{Kind::Nrpn, 1, 3 << 7 | 4};
        QVERIFY(events[0].key == nrpn && events[0].value == 10 && events[0].resolution == 128);
        QVERIFY(events[1].key == nrpn && events[1].value == (10 << 7 | 20) && events[1].resolution == 16384);
        QVERIFY(events[2].key == nrpn && events[2].value == (11 << 7 | 21));
        QVERIFY(events[3].key == (Key{Kind::Rpn, 1, 0}) && events[3].value == 2);
        QVERIFY(events[4].key == (Key{Kind::Cc, 1, 6}) && events[4].value == 9);
        // Chosen again and moved by its fine half alone: held in case its coarse half follows, then (flush: a pair's
        // time has passed) near where it was, not near zero.
        events = decode({0xB1, 99, 3, 0xB1, 98, 4, 0xB1, 38, 22});
        QVERIFY(events.empty() && decoder.holding());
        decoder.flush([&](const Event& e) { events.push_back(e); });
        QCOMPARE(events.size(), size_t(1));
        QVERIFY(events[0].key == nrpn && events[0].value == (11 << 7 | 22));
        QVERIFY(!decoder.holding());

        // ---- Names, as maps are saved.
        QCOMPARE(keyName(nrpn), std::string("nrpn:2:388"));
        QVERIFY(keyFromName("nrpn:2:388") == nrpn);
        QVERIFY(keyFromName("cc14:1:7") == (Key{Kind::Cc14, 0, 7}));
        QVERIFY(!keyFromName("cc:17:1") && !keyFromName("cc:1:128") && !keyFromName("cc14:1:32") && !keyFromName("knob:1:1"));
        QCOMPARE(keyLabel({Kind::Note, 9, 60}), std::string("Note C4 (ch 10)"));
        QCOMPARE(encodingFromName(encodingName(Encoding::SignMagnitude)), std::optional<Encoding>(Encoding::SignMagnitude));

        // ---- Learning: which control, and how it encodes.
        auto cc = [](int n, int v) { return Event{{Kind::Cc, 0, n}, v, 128}; };
        auto learn = [&](const std::vector<int>& values) {
            Learner l;
            for (int v : values) l.add(cc(16, v));
            return l.finish()->encoding;
        };
        QCOMPARE(learn({30, 31, 32, 33, 34, 35}), Encoding::Absolute);          // a fader sweeping
        QCOMPARE(learn({1, 2, 3, 4, 5, 6}), Encoding::Absolute);                // ... even through an encoder's band
        QCOMPARE(learn({1, 1, 2, 127, 127}), Encoding::TwosComplement);
        QCOMPARE(learn({1, 1, 65, 66}), Encoding::SignMagnitude);
        QCOMPARE(learn({65, 65, 63, 62}), Encoding::Offset64);
        QCOMPARE(learn({65, 65, 66}), Encoding::Offset64);
        QCOMPARE(learn({127, 0}), Encoding::Button);
        QCOMPARE(learn({127}), Encoding::Button);                        // a button that sends no release
        QCOMPARE(learn({127, 127, 127}), Encoding::TwosComplement);      // an encoder turned down slowly
        QCOMPARE(learn({10, 64, 64}), Encoding::Absolute);
        QCOMPARE(relativeSteps(Encoding::TwosComplement, 125), -3);
        QCOMPARE(relativeSteps(Encoding::SignMagnitude, 67), -3);
        QCOMPARE(relativeSteps(Encoding::Offset64, 61), -3);
        QCOMPARE(relativeSteps(Encoding::TwosComplement, 67), -3);  // a sign-and-magnitude encoder learnt turning up
        {
            Learner l;
            l.add({{Kind::Note, 0, 40}, 0, 128});  // a note let go from before
            QVERIFY(!l.ready());
            l.add(cc(7, 64));
            QVERIFY(!l.ready());
            l.add({{Kind::Cc14, 0, 7}, 64 << 7, 16384});  // the controller is a 14-bit pair
            l.add(cc(8, 3));                               // another control: ignored
            QVERIFY(l.ready());
            const auto got = l.finish();
            QVERIFY(got && got->key == (Key{Kind::Cc14, 0, 7}) && got->encoding == Encoding::Absolute);
            QVERIFY(l.empty() && !l.finish());
            l.add({{Kind::Note, 9, 36}, 90, 128});
            QVERIFY(l.ready() && l.finish()->encoding == Encoding::Button);
        }

        // ---- Mapping: resolution. A 14-bit fader, byte by byte, gives the target 16,384 distinct values; 7-bit 128.
        std::map<std::string, double> values;
        std::vector<Change> changes;
        Targets targets{[&](const Mapping& m) { return values.count(m.target) ? values[m.target] : std::nan(""); },
                        [&](const Mapping& m, const Change& c) {
                            values[m.target] = c.value;
                            changes.push_back(c);
                        }};
        Mapper mapper;
        Mapping fader;
        fader.key = {Kind::Cc14, 0, 7};
        fader.target = "fine";
        fader.pickup = false;
        mapper.map(fader);
        values["fine"] = 0;
        decoder.reset();
        std::set<double> seen;
        for (int v = 0; v < 16384; ++v) {
            const std::vector<uint8_t> bytes{0xB0, 7, uint8_t(v >> 7), 0xB0, 39, uint8_t(v & 127)};
            for (const Event& e : decode(bytes)) mapper.handle(e, targets);
            seen.insert(values["fine"]);
        }
        QCOMPARE(seen.size(), size_t(16384));
        QCOMPARE(values["fine"], 1.0);
        Mapping coarse = fader;
        coarse.key = {Kind::Cc, 0, 1};
        coarse.target = "coarse";
        mapper.map(coarse);
        seen.clear();
        for (int v = 0; v < 128; ++v) {
            mapper.handle(cc(1, v), targets);
            seen.insert(values["coarse"]);
        }
        QCOMPARE(seen.size(), size_t(128));

        // Range, curve and inversion, and back again.
        Mapping shaped;
        shaped.low = 0.2;
        shaped.high = 0.6;
        shaped.curve = 2;
        shaped.invert = true;
        QCOMPARE(Mapper::toTarget(shaped, 0), 0.6);
        QCOMPARE(Mapper::toTarget(shaped, 1), 0.2);
        QVERIFY(std::fabs(Mapper::toTarget(shaped, 0.5) - 0.3) < 1e-12);
        QVERIFY(std::fabs(Mapper::toPosition(shaped, 0.3) - 0.5) < 1e-12);

        // Relative encoders, in each encoding, turn by ±n steps (and stop at the ends).
        for (auto [encoding, upValue, downValue] : {std::tuple{Encoding::TwosComplement, 3, 125},
                                                    std::tuple{Encoding::SignMagnitude, 3, 67},
                                                    std::tuple{Encoding::Offset64, 67, 61}}) {
            Mapper m;
            Mapping knob;
            knob.key = {Kind::Cc, 0, 21};
            knob.encoding = encoding;
            knob.target = "knob";
            m.map(knob);
            values["knob"] = 0.5;
            m.handle(cc(21, upValue), targets);
            QVERIFY(std::fabs(values["knob"] - (0.5 + 3.0 / 128)) < 1e-12);
            m.handle(cc(21, downValue), targets);
            m.handle(cc(21, downValue), targets);
            QVERIFY(std::fabs(values["knob"] - (0.5 - 3.0 / 128)) < 1e-12);
            values["knob"] = 0.99;
            m.handle(cc(21, upValue), targets);
            QCOMPARE(values["knob"], 1.0);
        }

        // Soft takeover: a fader is ignored until it reaches (or crosses) the target's value, and again after the
        // target moves some other way.
        {
            Mapper m;
            Mapping f;
            f.key = {Kind::Cc, 0, 30};
            f.target = "level";
            m.map(f);
            values["level"] = 0.5;
            m.handle(cc(30, 10), targets);
            m.handle(cc(30, 20), targets);
            QCOMPARE(values["level"], 0.5);
            QVERIFY(m.waiting(0));
            m.handle(cc(30, 70), targets);  // crossed 0.5 (63.5) on the way
            QCOMPARE(values["level"], 70 / 127.0);
            QVERIFY(!m.waiting(0));
            m.handle(cc(30, 80), targets);
            QCOMPARE(values["level"], 80 / 127.0);
            values["level"] = 0.1;  // the mouse
            m.handle(cc(30, 81), targets);
            QCOMPARE(values["level"], 0.1);
            m.handle(cc(30, 5), targets);
            QCOMPARE(values["level"], 5 / 127.0);
            Mapping jump = m.mappings()[0];
            jump.pickup = false;
            m.setMappingOptions(0, jump);
            values["level"] = 0.9;
            m.handle(cc(30, 6), targets);
            QCOMPARE(values["level"], 6 / 127.0);
        }

        // Buttons: momentary (on while held) and toggles; edges for commands.
        {
            Mapper m;
            Mapping b;
            b.key = {Kind::Note, 0, 36};
            b.encoding = Encoding::Button;
            b.target = "button";
            m.map(b);
            values["button"] = 0;
            changes.clear();
            m.handle({b.key, 100, 128}, targets);
            QVERIFY(values["button"] == 1 && changes.back().edge == Change::Press);
            m.handle({b.key, 0, 128}, targets);
            QVERIFY(values["button"] == 0 && changes.back().edge == Change::Release);
            Mapping toggle = m.mappings()[0];
            toggle.toggle = true;
            m.setMappingOptions(0, toggle);
            changes.clear();
            m.handle({b.key, 100, 128}, targets);
            m.handle({b.key, 0, 128}, targets);
            QVERIFY(values["button"] == 1 && changes.size() == 1);
            m.handle({b.key, 100, 128}, targets);
            m.handle({b.key, 0, 128}, targets);
            QVERIFY(values["button"] == 0 && changes.size() == 2);
        }

        // Feedback: what changed is sent, once; a fader's own moves are not echoed back; encoders' rings are.
        {
            Mapper m;
            Mapping f;
            f.key = {Kind::Cc, 0, 7};
            f.target = "fb";
            f.pickup = false;
            Mapping ring = f;
            ring.key = {Kind::Cc, 0, 16};
            ring.encoding = Encoding::Offset64;
            ring.target = "ring";
            Mapping light;
            light.key = {Kind::Note, 0, 36};
            light.encoding = Encoding::Button;
            light.target = "light";
            m.map(f);
            m.map(ring);
            m.map(light);
            values["fb"] = 0.5;
            values["ring"] = 0;
            values["light"] = 1;
            auto get = targets.get;
            QCOMPARE(m.refresh(get), (std::vector<MidiMessage>{{0xB0, 7, 64}, {0xB0, 16, 0}, {0x90, 36, 127}}));
            QVERIFY(m.refresh(get).empty());
            values["fb"] = 1;
            QCOMPARE(m.refresh(get), (std::vector<MidiMessage>{{0xB0, 7, 127}}));
            m.handle(cc(7, 40), targets);
            QVERIFY(m.refresh(get).empty());
            m.handle(cc(16, 66), targets);
            QCOMPARE(m.refresh(get), (std::vector<MidiMessage>{{0xB0, 16, 2}}));
            m.reshow();
            QCOMPARE(m.refresh(get).size(), size_t(3));
            Mapping wide;
            wide.key = {Kind::Cc14, 2, 1};
            QCOMPARE(Mapper::feedback(wide, 1.0), (std::vector<MidiMessage>{{0xB2, 1, 127}, {0xB2, 33, 127}}));
            wide.key = nrpn;
            QCOMPARE(Mapper::feedback(wide, 0.0),
                     (std::vector<MidiMessage>{{0xB1, 99, 3}, {0xB1, 98, 4}, {0xB1, 6, 0}, {0xB1, 38, 0}}));
            wide.key = {Kind::PitchBend, 0, 0};
            QCOMPARE(Mapper::feedback(wide, 1.0), (std::vector<MidiMessage>{{0xE0, 127, 127}}));
        }

        // Layers: a mapping for the focused panel takes over the control's mapping for every panel.
        {
            Mapper m;
            Mapping all;
            all.key = {Kind::Cc, 0, 50};
            all.target = "everywhere";
            all.pickup = false;
            Mapping colour = all;
            colour.layer = "color";
            colour.target = "colour";
            m.map(all);
            m.map(colour);
            values["everywhere"] = values["colour"] = 0;
            m.handle(cc(50, 127), targets);
            QVERIFY(values["everywhere"] == 1 && values["colour"] == 0);
            m.setLayer("color");
            m.handle(cc(50, 0), targets);
            QVERIFY(values["everywhere"] == 1 && values["colour"] == 0 && !m.active(0) && m.active(1));
            m.setLayer("timeline");
            m.handle(cc(50, 0), targets);
            QVERIFY(values["everywhere"] == 0);
            m.unmap(all.key, "");
            QCOMPARE(m.mappings().size(), size_t(1));
        }
    }
    void midiLearnPressureIncrementsAndSeveralTargets() {
        using namespace montage::midimap;
        Decoder decoder;
        auto decode = [&](const std::vector<uint8_t>& bytes) {
            std::vector<Event> events;
            MidiParser parser;
            parser.feed(bytes.data(), bytes.size(), [&](const MidiMessage& m) {
                decoder.feed(m, [&](const Event& e) { events.push_back(e); });
            });
            return events;
        };
        // ---- Channel and polyphonic aftertouch: decoded, named and labelled.
        auto events = decode({0xD3, 90, 0xA3, 60, 70, 0xA3, 61});
        QCOMPARE(events.size(), size_t(2));
        QVERIFY(events[0].key == (Key{Kind::Aftertouch, 3, 0}) && events[0].value == 90 && events[0].resolution == 128);
        QVERIFY(events[1].key == (Key{Kind::PolyAftertouch, 3, 60}) && events[1].value == 70);
        QCOMPARE(keyName({Kind::Aftertouch, 0, 0}), std::string("at:1:0"));
        QCOMPARE(keyName({Kind::PolyAftertouch, 9, 36}), std::string("pat:10:36"));
        QVERIFY(keyFromName("pat:4:60") == (Key{Kind::PolyAftertouch, 3, 60}));
        QVERIFY(keyFromName("at:16:0") == (Key{Kind::Aftertouch, 15, 0}));
        QVERIFY(!keyFromName("at:1:3") && !keyFromName("pat:1:128"));
        QCOMPARE(keyLabel({Kind::Aftertouch, 0, 0}), std::string("Aftertouch (ch 1)"));
        QCOMPARE(keyLabel({Kind::PolyAftertouch, 0, 60}), std::string("Aftertouch C4 (ch 1)"));
        // Learnt from a key pressed into: the pressure, not the note.
        {
            Learner l;
            l.add({{Kind::Note, 2, 48}, 100, 128});
            for (int v : {20, 40, 60, 80}) l.add({{Kind::Aftertouch, 2, 0}, v, 128});
            const auto got = l.finish();
            QVERIFY(got && got->key == (Key{Kind::Aftertouch, 2, 0}) && got->encoding == Encoding::Absolute);
            l.add({{Kind::Note, 2, 48}, 100, 128});
            l.add({{Kind::PolyAftertouch, 2, 50}, 64, 128});  // another key's pressure: not this one's
            QVERIFY(l.finish()->key == (Key{Kind::Note, 2, 48}));
            l.add({{Kind::Note, 2, 48}, 100, 128});
            l.add({{Kind::PolyAftertouch, 2, 48}, 64, 128});
            l.add({{Kind::PolyAftertouch, 2, 48}, 70, 128});
            QVERIFY(l.finish()->key == (Key{Kind::PolyAftertouch, 2, 48}));
        }

        std::map<std::string, double> values;
        Targets targets{[&](const Mapping& m) { return values.count(m.target) ? values[m.target] : std::nan(""); },
                        [&](const Mapping& m, const Change& c) { values[m.target] = c.value; }};
        // Aftertouch drives its target over the mapping's range, and shows it back.
        {
            Mapper m;
            Mapping pressure;
            pressure.key = {Kind::PolyAftertouch, 3, 60};
            pressure.target = "pressure";
            pressure.pickup = false;
            pressure.low = 0.25;
            pressure.high = 0.75;
            m.map(pressure);
            values["pressure"] = 0;
            m.handle(events[1], targets);
            QVERIFY(std::fabs(values["pressure"] - (0.25 + 0.5 * 70 / 127.0)) < 1e-12);
            m.handle({pressure.key, 127, 128}, targets);
            QCOMPARE(values["pressure"], 0.75);
            values["pressure"] = 0.5;
            QCOMPARE(m.refresh(targets.get), (std::vector<MidiMessage>{{0xA3, 60, 64}}));
            QCOMPARE(Mapper::feedback(Mapping{Key{Kind::Aftertouch, 1, 0}}, 1.0), (std::vector<MidiMessage>{{0xD1, 127}}));
        }

        // ---- NRPN data increment and decrement: steps of the mapping's own, from where the target is, in its range.
        decoder.reset();
        events = decode({0xB1, 99, 3, 0xB1, 98, 4, 0xB1, 96, 0, 0xB1, 96, 1, 0xB1, 96, 0, 0xB1, 97, 0});
        const Key nrpn{Kind::Nrpn, 1, 3 << 7 | 4};
        QCOMPARE(events.size(), size_t(4));
        for (size_t i = 0; i < 4; ++i) QVERIFY(events[i].key == nrpn && events[i].steps == (i < 3 ? 1 : -1));
        QVERIFY(decode({0xB2, 96, 0}).front().key == (Key{Kind::Cc, 2, 96}));  // with no parameter chosen: a controller
        {
            Mapper m;
            Mapping inc;
            inc.key = nrpn;
            inc.target = "inc";
            inc.low = 0.2;
            inc.high = 0.6;
            inc.step = 0.05;
            m.map(inc);
            values["inc"] = 0.3;
            for (const Event& e : events) m.handle(e, targets);
            QVERIFY(std::fabs(values["inc"] - (0.3 + 2 * 0.05 * 0.4)) < 1e-12);
            for (int i = 0; i < 40; ++i) m.handle(events[0], targets);
            QCOMPARE(values["inc"], 0.6);  // (stops at the range's end)
            Mapping down = m.mappings()[0];
            down.invert = true;
            m.setMappingOptions(0, down);
            m.handle(events[0], targets);
            QVERIFY(std::fabs(values["inc"] - (0.6 - 0.05 * 0.4)) < 1e-12);
            QVERIFY(m.refresh(targets.get).size() == 4);  // shown back on the control (NRPN: four messages)
            // A range written the other way round (0.6 down to 0.2): an increment goes towards its far end, down
            // (nightly 15 Nov: it went up).
            Mapper r;
            Mapping rev = inc;
            rev.target = "rev";
            rev.low = 0.6;
            rev.high = 0.2;
            r.map(rev);
            values["rev"] = 0.4;
            r.handle(events[0], targets);
            QVERIFY2(std::fabs(values["rev"] - (0.4 - 0.05 * 0.4)) < 1e-12, qPrintable(QString::number(values["rev"])));
            r.handle(events[3], targets);
            QVERIFY(std::fabs(values["rev"] - 0.4) < 1e-12);
        }
        // ---- NRPN data entry with the fine half first (nightly 15 Nov: each value came out with the coarse half
        // of the one before). The first pair shows the order, and its value comes once, whole (nightly 19 Nov: not
        // first with a coarse half of 0); from then on the value is given whole, once, when its coarse half arrives;
        // a fine half alone goes out when the parameter is next chosen.
        decoder.reset();
        events = decode({0xB1, 99, 3, 0xB1, 98, 4, 0xB1, 38, 20, 0xB1, 6, 10});
        QCOMPARE(events.size(), size_t(1));
        QVERIFY(events[0].key == nrpn && events[0].value == (10 << 7 | 20) && events[0].resolution == 16384);
        events = decode({0xB1, 99, 3, 0xB1, 98, 4, 0xB1, 38, 0, 0xB1, 6, 11});
        QCOMPARE(events.size(), size_t(1));
        QVERIFY(events[0].key == nrpn && events[0].value == (11 << 7 | 0));
        events = decode({0xB1, 99, 3, 0xB1, 98, 4, 0xB1, 38, 127, 0xB1, 6, 10, 0xB1, 99, 3, 0xB1, 98, 4, 0xB1, 38, 5});
        QCOMPARE(events.size(), size_t(1));
        QVERIFY(events[0].value == (10 << 7 | 127));
        events = decode({0xB1, 99, 3, 0xB1, 98, 4, 0xB1, 38, 6, 0xB1, 6, 10});
        QCOMPARE(events.size(), size_t(2));
        QVERIFY(events[0].value == (10 << 7 | 5) && events[1].value == (10 << 7 | 6));
        // (a parameter that sends the coarse half first is read as it was)
        events = decode({0xB1, 99, 3, 0xB1, 98, 5, 0xB1, 6, 1, 0xB1, 38, 2, 0xB1, 99, 3, 0xB1, 98, 5, 0xB1, 6, 1, 0xB1, 38, 3});
        QCOMPARE(events.size(), size_t(3));
        QVERIFY(events[1].value == (1 << 7 | 2) && events[2].value == (1 << 7 | 3));
        // The parameter chosen only once, then pair after pair with the fine half first (nightly 19 Nov: each fine
        // half went out with the coarse half before it, and the coarse halves were lost): each value once, whole.
        decoder.reset();
        events = decode({0xB1, 99, 3, 0xB1, 98, 4, 0xB1, 38, 20, 0xB1, 6, 10, 0xB1, 38, 30, 0xB1, 6, 11, 0xB1, 38, 40, 0xB1, 6, 12});
        QCOMPARE(events.size(), size_t(3));
        QVERIFY(events[0].key == nrpn && events[0].value == (10 << 7 | 20) && events[0].resolution == 16384);
        QVERIFY(events[1].key == nrpn && events[1].value == (11 << 7 | 30));
        QVERIFY(events[2].key == nrpn && events[2].value == (12 << 7 | 40));
        // (then a fine half alone, twice: each goes out with the coarse half it has, the first when the second
        // comes, the second once a pair's time has passed)
        auto rest = [&] {
            std::vector<Event> held;
            decoder.flush([&](const Event& e) { held.push_back(e); });
            return held;
        };
        events = decode({0xB1, 38, 41, 0xB1, 38, 42});
        QCOMPARE(events.size(), size_t(1));
        QVERIFY(events[0].key == nrpn && events[0].value == (12 << 7 | 41));
        events = rest();
        QCOMPARE(events.size(), size_t(1));
        QVERIFY(events[0].key == nrpn && events[0].value == (12 << 7 | 42));
        // Nightly 23 Nov: nothing is learnt about a controller's order, so nothing can be learnt wrong for good.
        // A controller that sends the coarse half first, the parameter chosen once, its first message a fine half
        // alone (no telling where the control is yet: nothing is sent): the pairs after it each come once, whole,
        // and nothing is left held.
        decoder.reset();
        events = decode({0xB1, 99, 3, 0xB1, 98, 4, 0xB1, 38, 5});
        QVERIFY(events.empty() && decoder.holding());
        QVERIFY(rest().empty() && !decoder.holding());
        events = decode({0xB1, 6, 10, 0xB1, 38, 20, 0xB1, 6, 11, 0xB1, 38, 21});
        QCOMPARE(events.size(), size_t(2));
        QVERIFY(events[0].key == nrpn && events[0].value == (10 << 7 | 20) && events[0].resolution == 16384);
        QVERIFY(events[1].value == (11 << 7 | 21));
        QVERIFY(!decoder.holding());
        // (the same with no pause after the lone half, which no order of messages can tell from pairs sent fine
        // half first: the halves are paired as they come, each fine half with the coarse half after it, and the last
        // half is held, and sent once a pair's time has passed, so the control ends where it is)
        decoder.reset();
        events = decode({0xB1, 99, 3, 0xB1, 98, 4, 0xB1, 38, 5, 0xB1, 6, 10, 0xB1, 38, 20, 0xB1, 6, 11, 0xB1, 38, 21});
        QCOMPARE(events.size(), size_t(2));
        QVERIFY(events[0].value == (10 << 7 | 5) && events[1].value == (11 << 7 | 20));
        QVERIFY(decoder.holding());
        events = rest();
        QCOMPARE(events.size(), size_t(1));
        QVERIFY(events[0].value == (11 << 7 | 21));
        // Once a pair alone (a pause before and after it: here the parameter chosen, and the caller's flush) has shown
        // that the coarse half comes first, the same run gives every value right: a fine half that comes with
        // nothing held is a value whose coarse half did not change (nightly 25 Nov).
        decoder.reset();
        events = decode({0xB1, 99, 3, 0xB1, 98, 4, 0xB1, 6, 9, 0xB1, 38, 100});
        QCOMPARE(events.size(), size_t(2));
        QVERIFY(events[0].value == 9 && events[0].resolution == 128 && events[1].value == (9 << 7 | 100));
        QVERIFY(rest().empty());
        events = decode({0xB1, 38, 5, 0xB1, 6, 10, 0xB1, 38, 20, 0xB1, 6, 11, 0xB1, 38, 21});
        QCOMPARE(events.size(), size_t(3));
        QCOMPARE(events[0].value, 9 << 7 | 5);
        QCOMPARE(events[1].value, 10 << 7 | 20);
        QCOMPARE(events[2].value, 11 << 7 | 21);
        QVERIFY(!decoder.holding());
        // A controller that sends the fine half first, the parameter chosen once: two fine halves alone, each sent
        // with the coarse half it has; the pairs after them still come once each, whole (not the fine half with the
        // coarse half before it, the coarse halves lost), and a last fine half alone is sent too.
        decoder.reset();
        events = decode({0xB1, 99, 3, 0xB1, 98, 4, 0xB1, 38, 20, 0xB1, 6, 10});
        QCOMPARE(events.size(), size_t(1));
        for (int fine : {21, 22}) {
            QVERIFY(decode({0xB1, 38, uint8_t(fine)}).empty());
            events = rest();
            QCOMPARE(events.size(), size_t(1));
            QCOMPARE(events[0].value, 10 << 7 | fine);
        }
        events = decode({0xB1, 38, 30, 0xB1, 6, 11, 0xB1, 38, 40, 0xB1, 6, 12});
        QCOMPARE(events.size(), size_t(2));
        QVERIFY(events[0].value == (11 << 7 | 30) && events[1].value == (12 << 7 | 40));
        QVERIFY(!decoder.holding());
        QVERIFY(decode({0xB1, 38, 41}).empty());
        events = rest();
        QVERIFY(events.size() == 1 && events[0].value == (12 << 7 | 41) && !decoder.holding());
        // Given when each message arrived, a lone half is told from a pair by the time between them, with no pause
        // for the caller's flush: a controller that sends the coarse half first, its first message a fine half alone,
        // then pairs 20 ms apart, each pair's halves 0.5 ms apart: every value once, whole, its own two halves.
        auto timed = [&](const std::vector<std::pair<std::vector<uint8_t>, int64_t>>& messages) {
            std::vector<Event> out;
            for (const auto& [bytes, at] : messages) decoder.feed(MidiMessage(bytes), [&](const Event& e) { out.push_back(e); }, at);
            return out;
        };
        {
            const Decoder saved = decoder;
            decoder.reset();
            events = timed({{{0xB1, 99, 3}, 0}, {{0xB1, 98, 4}, 100}, {{0xB1, 38, 5}, 200}, {{0xB1, 6, 10}, 20000}, {{0xB1, 38, 20}, 20500},
                            {{0xB1, 6, 11}, 40000}, {{0xB1, 38, 21}, 40500}, {{0xB1, 6, 12}, 60000}, {{0xB1, 38, 22}, 60500}});
            QCOMPARE(events.size(), size_t(3));
            QVERIFY(events[0].key == nrpn && events[0].value == (10 << 7 | 20) && events[0].resolution == 16384);
            QVERIFY(events[1].value == (11 << 7 | 21) && events[2].value == (12 << 7 | 22));
            // A controller that sends the fine half first: two fine halves alone, 20 ms apart, then pairs again. Each
            // lone half goes out with the coarse half the parameter has once the next half shows it came alone (the
            // last held until a pair's time has passed), and the pairs after them are whole.
            decoder.reset();
            events = timed({{{0xB1, 99, 3}, 0}, {{0xB1, 98, 4}, 100}, {{0xB1, 38, 20}, 200}, {{0xB1, 6, 10}, 600}, {{0xB1, 38, 21}, 20000},
                            {{0xB1, 38, 22}, 40000}, {{0xB1, 38, 30}, 60000}, {{0xB1, 6, 11}, 60500}, {{0xB1, 38, 40}, 80000},
                            {{0xB1, 6, 12}, 80500}});
            QCOMPARE(events.size(), size_t(5));
            QCOMPARE(events[0].value, 10 << 7 | 20);
            QCOMPARE(events[1].value, 10 << 7 | 21);
            QCOMPARE(events[2].value, 10 << 7 | 22);
            QCOMPARE(events[3].value, 11 << 7 | 30);
            QCOMPARE(events[4].value, 12 << 7 | 40);
            QVERIFY(!decoder.holding());
            // (a lone coarse half, 20 ms before a pair: 13 with a fine half of 0, then the pair)
            events = timed({{{0xB1, 6, 13}, 100000}, {{0xB1, 6, 14}, 120000}, {{0xB1, 38, 1}, 120500}});
            QCOMPARE(events.size(), size_t(2));
            QVERIFY(events[0].value == (13 << 7) && events[1].value == (14 << 7 | 1));
            // Nightly 25 Nov: a controller that sends the coarse half first and leaves out a half that did not change,
            // in a burst with half a millisecond between messages, after a pair alone (5, 126) has shown its order:
            // (5, 127) (6, 0) (6, 1) (7, 0), sent as fine 127, coarse 6, fine 0, fine 1, coarse 7, fine 0, each once,
            // not a coarse step off at each boundary.
            decoder.reset();
            events = timed({{{0xB1, 99, 3}, 0}, {{0xB1, 98, 4}, 100}, {{0xB1, 6, 5}, 200}, {{0xB1, 38, 126}, 300},
                            {{0xB1, 38, 127}, 20000}, {{0xB1, 6, 6}, 20500}, {{0xB1, 38, 0}, 21000}, {{0xB1, 38, 1}, 21500},
                            {{0xB1, 6, 7}, 22000}, {{0xB1, 38, 0}, 22500}});
            QCOMPARE(events.size(), size_t(6));
            QVERIFY(events[0].value == 5 && events[0].resolution == 128);
            QCOMPARE(events[1].value, 5 << 7 | 126);
            QCOMPARE(events[2].value, 5 << 7 | 127);
            QCOMPARE(events[3].value, 6 << 7 | 0);
            QCOMPARE(events[4].value, 6 << 7 | 1);
            QCOMPARE(events[5].value, 7 << 7 | 0);
            QVERIFY(!decoder.holding());
            // Nightly 27 Nov: a controller that sends the fine half first, its order learnt wrongly from a lone coarse
            // half and a lone fine half 1 ms apart (a pair alone, coarse half first). Its next pair, (7, 20) sent as
            // fine 20 then coarse 7, gives (6, 20) at once, as for a coarse step that did not change, and then (7, 20)
            // when the pause after it shows that the two halves were one pair, not (7, 0); the order is learnt anew
            // from that pair, so the pair after it, (8, 30), comes once, whole, and nothing is left held.
            decoder.reset();
            events = timed({{{0xB1, 99, 3}, 0}, {{0xB1, 98, 4}, 100}, {{0xB1, 6, 6}, 200}, {{0xB1, 38, 10}, 1200},
                            {{0xB1, 38, 20}, 20000}, {{0xB1, 6, 7}, 20500}, {{0xB1, 38, 30}, 40000}, {{0xB1, 6, 8}, 40500}});
            QCOMPARE(events.size(), size_t(5));
            QVERIFY(events[0].value == 6 && events[0].resolution == 128);
            QCOMPARE(events[1].value, 6 << 7 | 10);
            QCOMPARE(events[2].value, 6 << 7 | 20);
            QCOMPARE(events[3].value, 7 << 7 | 20);
            QCOMPARE(events[4].value, 8 << 7 | 30);
            QVERIFY(rest().empty() && !decoder.holding());
            // (the same pair with no time given, the caller's flush the pause after it: it ends on (7, 20) too)
            decoder.reset();
            events = decode({0xB1, 99, 3, 0xB1, 98, 4, 0xB1, 6, 6, 0xB1, 38, 10});
            QCOMPARE(events.size(), size_t(2));
            QVERIFY(rest().empty());
            events = decode({0xB1, 38, 20, 0xB1, 6, 7});
            QCOMPARE(events.size(), size_t(1));
            QCOMPARE(events[0].value, 6 << 7 | 20);
            events = rest();
            QCOMPARE(events.size(), size_t(1));
            QCOMPARE(events[0].value, 7 << 7 | 20);
            events = decode({0xB1, 38, 30, 0xB1, 6, 8});
            QVERIFY(events.size() == 1 && events[0].value == (8 << 7 | 30));
            QVERIFY(rest().empty() && !decoder.holding());
            // Nightly 2 Dec: the same controller, its order learnt wrongly the same way, then a burst of pairs half a
            // millisecond apart, (7, 8) (7, 10) (8, 3) sent fine half first. The burst ends on (8, 3), not (8, 0),
            // and the order is learnt anew from it: the next burst, (9, 5) (9, 6), comes as two whole values with
            // nothing left held.
            decoder.reset();
            events = timed({{{0xB1, 99, 3}, 0}, {{0xB1, 98, 4}, 100}, {{0xB1, 6, 6}, 200}, {{0xB1, 38, 10}, 1200},
                            {{0xB1, 38, 8}, 20000}, {{0xB1, 6, 7}, 20500}, {{0xB1, 38, 10}, 21000}, {{0xB1, 6, 7}, 21500},
                            {{0xB1, 38, 3}, 22000}, {{0xB1, 6, 8}, 22500}});
            // (within the burst each fine half goes out with the coarse half before it, as for a coarse half that
            // did not change: the order is not known yet there)
            QCOMPARE(events.size(), size_t(5));
            QCOMPARE(events[2].value, 6 << 7 | 8);
            QCOMPARE(events[4].value, 7 << 7 | 3);
            QVERIFY(decoder.holding());
            events = timed({{{0xB1, 38, 5}, 40000}});
            QCOMPARE(events.size(), size_t(1));
            QCOMPARE(events[0].value, 8 << 7 | 3);
            events = timed({{{0xB1, 6, 9}, 40500}, {{0xB1, 38, 6}, 41000}, {{0xB1, 6, 9}, 41500}});
            QCOMPARE(events.size(), size_t(2));
            QCOMPARE(events[0].value, 9 << 7 | 5);
            QCOMPARE(events[1].value, 9 << 7 | 6);
            QVERIFY(!decoder.holding());
            decoder = saved;
        }
        // A coarse half alone, from a parameter that sends fine halves: its fine half is 0 (MIDI 1.0).
        QVERIFY(decode({0xB1, 6, 13}).empty());
        events = rest();
        QVERIFY(events.size() == 1 && events[0].value == (13 << 7) && events[0].resolution == 16384);
        // A half held when another parameter is chosen goes out for its own parameter.
        events = decode({0xB1, 38, 7, 0xB1, 99, 3, 0xB1, 98, 9, 0xB1, 6, 1});
        QCOMPARE(events.size(), size_t(2));
        QVERIFY(events[0].key == nrpn && events[0].value == (13 << 7 | 7));
        QVERIFY(events[1].key == (Key{Kind::Nrpn, 1, 3 << 7 | 9}) && events[1].value == 1 && events[1].resolution == 128);

        // ---- One fader, three targets, each in its own range.
        {
            Mapper m;
            Mapping a;
            a.key = {Kind::Cc, 0, 7};
            a.pickup = false;
            a.target = "a";
            Mapping b = a, c = a;
            b.target = "b";
            b.low = 0.5;
            c.target = "c";
            c.low = 0.2;
            c.high = 0.4;
            c.invert = true;
            m.add(a);
            m.add(b);
            m.add(c);
            QCOMPARE(m.mappings().size(), size_t(3));
            values["a"] = values["b"] = values["c"] = 0;
            auto cc = [](int v) { return Event{{Kind::Cc, 0, 7}, v, 128}; };
            m.handle(cc(127), targets);
            QVERIFY(values["a"] == 1 && values["b"] == 1 && values["c"] == 0.2);
            m.handle(cc(0), targets);
            QVERIFY(values["a"] == 0 && values["b"] == 0.5 && values["c"] == 0.4);
            m.handle(cc(64), targets);
            QVERIFY(std::fabs(values["a"] - 64 / 127.0) < 1e-12);
            QVERIFY(std::fabs(values["b"] - (0.5 + 0.5 * 64 / 127.0)) < 1e-12);
            QVERIFY(std::fabs(values["c"] - (0.4 - 0.2 * 64 / 127.0)) < 1e-12);
            // Added again onto the same target: replaced, not doubled. Unmapped from one: the others stay.
            Mapping b2 = b;
            b2.high = 0.9;
            m.add(b2);
            QCOMPARE(m.mappings().size(), size_t(3));
            QCOMPARE(m.mappings()[1].high, 0.9);
            m.unmap(a.key, "", "b");
            QCOMPARE(m.mappings().size(), size_t(2));
            QVERIFY(m.mappings()[0].target == "a" && m.mappings()[1].target == "c");
            // Settings moved onto a target another of the control's mappings has: that one gives way.
            Mapping onto = m.mappings()[1];
            onto.target = "a";
            m.setMappingOptions(1, onto);
            QCOMPARE(m.mappings().size(), size_t(1));
            QVERIFY(m.mappings()[0].target == "a" && m.mappings()[0].invert);
            // map() leaves the control one target again.
            m.add(b);
            m.add(c);
            m.map(a);
            QCOMPARE(m.mappings().size(), size_t(1));
            QVERIFY(m.mappings()[0].target == "a" && !m.mappings()[0].invert);
        }

        // ---- Shown on another port: what automation does to the target is sent there, every move, in order; the
        // controller's own port shows one of the control's mappings, and its own moves are not echoed to it.
        {
            Mapper m;
            Mapping own;
            own.key = {Kind::Cc, 0, 7};
            own.pickup = false;
            own.target = "level";
            Mapping second = own;
            second.target = "pan";
            Mapping motor = own;
            motor.target = "level";
            motor.key = {Kind::Cc, 0, 8};
            motor.output = "Motors";
            m.add(own);
            m.add(second);
            m.add(motor);
            values["level"] = 0;
            values["pan"] = 0.5;
            auto all = m.refreshAll(targets.get);
            QCOMPARE(all.size(), size_t(2));
            QVERIFY(all[0].port.empty() && all[0].message == (MidiMessage{0xB0, 7, 0}));
            QVERIFY(all[1].port == "Motors" && all[1].message == (MidiMessage{0xB0, 8, 0}));
            std::vector<MidiMessage> wanted, got;
            for (int f = 1; f <= 60; ++f) {
                values["level"] = std::min(1.0, f / 50.0);  // (a lane rising, then holding)
                const auto q = uint8_t(std::lround(values["level"] * 127));
                if (wanted.empty() || wanted.back()[2] != q) wanted.push_back({0xB0, 8, q});
                for (const Mapper::Out& o : m.refreshAll(targets.get))
                    if (o.port == "Motors") got.push_back(o.message);
            }
            QCOMPARE(got, wanted);
            QCOMPARE(got.size(), size_t(50));
            // The fader moved by hand: not echoed to itself, but the other port follows.
            m.handle({own.key, 30, 128}, targets);
            all = m.refreshAll(targets.get);
            QCOMPARE(all.size(), size_t(1));
            QVERIFY(all[0].port == "Motors" && all[0].message == (MidiMessage{0xB0, 8, 30}));
            QVERIFY(m.refresh(targets.get).empty());
        }

        // ---- Saved and read again, with the output.
        Mapping saved;
        saved.key = {Kind::PolyAftertouch, 0, 60};
        saved.target = "strip:1:volume";
        saved.output = "Motors";
        Mapping back;
        QString error;
        QVERIFY2(midimaps::fromJson(midimaps::toJson(saved), back, &error), qPrintable(error));
        QVERIFY(back.key == saved.key && back.output == "Motors");
        QJsonObject wrong = midimaps::toJson(saved);
        wrong["control"] = "pressure:1";
        QVERIFY(!midimaps::fromJson(wrong, back, &error) && error.contains("pat:1:60"));
    }
    void oscMessages() {
        using osc::Message;
        // A message with no arguments: the address and an empty type tag string, each padded to four bytes.
        QCOMPARE(osc::encode(Message{"/montage/play", {}}), std::string("/montage/play\0\0\0,\0\0\0", 20));
        // Arguments both ways: int32, float32, string, true, blob, double, int64.
        osc::Value blob;
        blob.type = 'b';
        blob.s = std::string("\x01\x02\x03", 3);
        osc::Value d;
        d.type = 'd';
        d.f = 0.1;
        osc::Value h;
        h.type = 'h';
        h.i = -(int64_t(1) << 40);
        const Message m{"/montage/track/2/volume", {osc::int32(-7), osc::float32(-6.5f), osc::string("Cue A"), osc::boolean(true), blob, d, h}};
        const std::string bytes = osc::encode(m);
        QCOMPARE(bytes.size() % 4, size_t(0));
        std::vector<Message> back;
        std::string err;
        QVERIFY2(osc::parse(bytes, back, &err), err.c_str());
        QCOMPARE(back.size(), size_t(1));
        QCOMPARE(back[0].address, m.address);
        QCOMPARE(back[0].args.size(), size_t(7));
        QCOMPARE(back[0].args[0].i, int64_t(-7));
        QCOMPARE(back[0].args[1].f, -6.5);
        QCOMPARE(back[0].args[2].s, std::string("Cue A"));
        QCOMPARE(back[0].args[3].type, 'T');
        QCOMPARE(back[0].args[4].s, blob.s);
        QCOMPARE(back[0].args[5].f, 0.1);
        QCOMPARE(back[0].args[6].i, h.i);
        // Values read as numbers, text and switches.
        QCOMPARE(osc::string("2.5").number(), 2.5);
        bool ok = true;
        osc::string("go").number(&ok);
        QVERIFY(!ok);
        QCOMPARE(osc::float32(1.5f).text(), std::string("1.5"));
        QVERIFY(osc::int32(1).truthy() && !osc::int32(0).truthy() && osc::string("on").truthy() && !osc::boolean(false).truthy());
        // A message without type tags (old senders), and bundles inside bundles, opened in order.
        back.clear();
        QVERIFY(osc::parse(std::string("/montage/stop\0\0\0", 16), back) && back.size() == 1 && back[0].args.empty());
        auto u32 = [](uint32_t v) { return std::string{char(v >> 24), char(v >> 16), char(v >> 8), char(v)}; };
        const std::string a = osc::encode(Message{"/a", {osc::int32(1)}}), b = osc::encode(Message{"/b", {}});
        const std::string inner = std::string("#bundle\0", 8) + std::string(8, '\0') + u32(uint32_t(b.size())) + b;
        const std::string outer = std::string("#bundle\0", 8) + std::string(7, '\0') + "\x01" + u32(uint32_t(a.size())) + a + u32(uint32_t(inner.size())) + inner;
        back.clear();
        QVERIFY2(osc::parse(outer, back, &err), err.c_str());
        QCOMPARE(back.size(), size_t(2));
        QCOMPARE(back[0].address, std::string("/a"));
        QCOMPARE(back[1].address, std::string("/b"));
        // Malformed packets are refused whole.
        back.clear();
        QVERIFY(!osc::parse(std::string("/x\0", 3), back, &err));                 // not whole words
        QVERIFY(!osc::parse(std::string("play\0\0\0\0", 8), back, &err));       // no address
        QVERIFY(!osc::parse(std::string("/x\0\0,i\0\0", 8), back, &err));       // an int missing
        QVERIFY(!osc::parse(std::string("/x\0\0,q\0\0", 8), back, &err));       // an unknown tag
        QVERIFY(!osc::parse(std::string("/x\0\0,s\0\0abcd", 12), back, &err));  // an unterminated string
        QVERIFY(!osc::parse(std::string("#bundle\0", 8) + std::string(8, '\0') + u32(400) + a, back, &err));  // an element too long
        std::string deep = b;
        for (int i = 0; i < 10; ++i) deep = std::string("#bundle\0", 8) + std::string(8, '\0') + u32(uint32_t(deep.size())) + deep;
        QVERIFY(!osc::parse(deep, back, &err) && err.find("deeply") != std::string::npos);
        QVERIFY(back.empty());
    }

    void speedEditorProtocol() {
        using namespace speed;
        // ---- The answer to the device's challenge, against blackmagic-misc's own (Python, run on these values).
        const std::pair<uint64_t, uint64_t> answers[] = {
            {0x0, 0x3ae1206f97c10bc8},
            {0x1, 0x2b9ab32bebf244c6},
            {0x0123456789abcdef, 0xe5c7b689e9967608},
            {0xfedcba9876543210, 0xc4a7da4761c769e8},
            {0x5a5a5a5a5a5a5a5a, 0x78e6e0b28592df00},
            {0xffffffffffffffff, 0x61a3f6474ff236c6},
            {0x00000000deadbeef, 0x751bf6fddd11d83e},
            {0x7, 0x751bf623f42e0ade},
        };
        for (const auto& [challenge, answer] : answers) QCOMPARE(authResponse(challenge), answer);

        // ---- The exchange on feature report 6, with a device that checks the answer and allows 600 seconds.
        const uint64_t challenge = 0x0123456789abcdef;
        std::vector<std::vector<uint8_t>> sent;
        int state = 0;
        auto send = [&](const std::vector<uint8_t>& r) {
            sent.push_back(r);
            if (r.size() != 10 || r[0] != 6) return false;
            if (r[1] == 0) state = 1;
            else if (r[1] == 1 && state == 1) state = 2;
            else if (r[1] == 3 && state == 2) {
                uint64_t got = 0;
                for (int i = 7; i >= 0; --i) got = got << 8 | r[size_t(2 + i)];
                state = got == authResponse(challenge) ? 3 : 4;
            }
            return true;
        };
        auto get = [&](uint8_t id, std::vector<uint8_t>& out) {
            if (id != 6) return false;
            out.assign(10, 0);
            out[0] = 6;
            if (state == 1) {
                for (int i = 0; i < 8; ++i) out[size_t(2 + i)] = uint8_t(challenge >> (8 * i));
            } else if (state == 2) {
                out[1] = 2;
            } else if (state == 3) {
                out[1] = 4;
                out[2] = 600 & 0xff;
                out[3] = 600 >> 8;
            } else {
                out[1] = 4;  // refused: no time given
            }
            return true;
        };
        std::string why;
        QCOMPARE(authenticate(send, get, &why), 600);
        QCOMPARE(int(sent.size()), 3);
        QCOMPARE(sent[0], (std::vector<uint8_t>{6, 0, 0, 0, 0, 0, 0, 0, 0, 0}));
        QCOMPARE(sent[1], (std::vector<uint8_t>{6, 1, 0, 0, 0, 0, 0, 0, 0, 0}));
        QCOMPARE(sent[2][1], uint8_t(3));
        // A device that does not take the answer, and one that sends no challenge.
        sent.clear();
        auto wrong = [&](const std::vector<uint8_t>& r) {
            std::vector<uint8_t> bad = r;
            if (bad[1] == 3) bad[2] ^= 1;
            return send(bad);
        };
        QCOMPARE(authenticate(wrong, get, &why), 0);
        QVERIFY(!why.empty());
        QCOMPARE(authenticate(send, [](uint8_t, std::vector<uint8_t>&) { return false; }, &why), 0);

        // ---- Keys: the set held, every change; presses and releases from it.
        Decoder d;
        auto keys = [](std::initializer_list<uint16_t> held) {
            std::vector<uint8_t> r(13, 0);
            r[0] = 4;
            size_t i = 0;
            for (uint16_t k : held) {
                r[1 + i * 2] = uint8_t(k);
                r[2 + i * 2] = uint8_t(k >> 8);
                ++i;
            }
            return r;
        };
        auto r = keys({0x07});
        std::vector<Event> ev = d.feed(r.data(), r.size());
        QCOMPARE(int(ev.size()), 1);
        QVERIFY(ev[0].kind == Event::KeyDown && ev[0].key == Key::In);
        r = keys({0x07, 0x3c});
        ev = d.feed(r.data(), r.size());
        QCOMPARE(int(ev.size()), 1);
        QVERIFY(ev[0].kind == Event::KeyDown && ev[0].key == Key::StopPlay);
        r = keys({0x3c, 0x33});
        ev = d.feed(r.data(), r.size());
        QCOMPARE(int(ev.size()), 2);  // released first, then pressed
        QVERIFY(ev[0].kind == Event::KeyUp && ev[0].key == Key::In);
        QVERIFY(ev[1].kind == Event::KeyDown && ev[1].key == Key::Cam1);
        r = keys({0x3c, 0x33, 0x99});  // an unknown code is left out
        QVERIFY(d.feed(r.data(), r.size()).empty());
        r = keys({});
        ev = d.feed(r.data(), r.size());
        QCOMPARE(int(ev.size()), 2);
        QCOMPARE(int(d.held().size()), 0);
        // The wheel (mode, then a signed value) and the battery.
        const std::vector<uint8_t> jogReport = {3, 2, 0x98, 0xfe, 0xff, 0xff, 0};  // -360, relative
        ev = d.feed(jogReport.data(), jogReport.size());
        QVERIFY(ev.size() == 1 && ev[0].kind == Event::Jog && ev[0].mode == JogMode::Relative2 && ev[0].value == -360);
        const std::vector<uint8_t> battery = {7, 1, 85};
        ev = d.feed(battery.data(), battery.size());
        QVERIFY(ev.size() == 1 && ev[0].kind == Event::Battery && ev[0].charging && ev[0].level == 85);
        const std::vector<uint8_t> shortJog = {3, 2, 0x98};
        QVERIFY(d.feed(shortJog.data(), shortJog.size()).empty());

        // ---- What goes to the device: lights, the wheel's lights and mode.
        QCOMPARE(ledReport(ledBit(Key::Cam1) | ledBit(Key::Snap)), (std::vector<uint8_t>{2, 0x20, 0x40, 0, 0}));
        QCOMPARE(ledBit(Key::AudioOnly), 1u << 17);
        QCOMPARE(ledBit(Key::In), 0u);
        QCOMPARE(jogLedReport(jogLedBit(Key::Shuttle)), (std::vector<uint8_t>{4, 2}));
        QCOMPARE(jogModeReport(JogMode::AbsoluteDeadZero), (std::vector<uint8_t>{3, 3, 0, 0, 0, 0, 255}));
        // Names both ways, labels with their bracketed second function.
        for (Key k : allKeys()) {
            Key back = Key::None;
            QVERIFY(keyFromName(keyName(k), back) && back == k);
            QVERIFY(!keyLabel(k).empty());
        }
        QCOMPARE(keySecondLabel(Key::Escape), std::string("UNDO"));
        QVERIFY(onSpeedEditor(Key::Cam9) && !onSpeedEditor(Key::FitToFill));

        // ---- Linux: a hidraw device's uevent.
        int bus = 0;
        uint16_t vendor = 0, product = 0;
        std::string name, serial;
        QVERIFY(parseHidUevent("DRIVER=hid-generic\nHID_ID=0005:00001EDB:0000DA0E\nHID_NAME=DaVinci Resolve Speed Editor\nHID_UNIQ=ab:cd\n",
                               bus, vendor, product, name, serial));
        QCOMPARE(bus, 5);
        QCOMPARE(vendor, kVendor);
        QCOMPARE(product, kSpeedEditor);
        QCOMPARE(name, std::string("DaVinci Resolve Speed Editor"));
        QCOMPARE(serial, std::string("ab:cd"));
        QVERIFY(!parseHidUevent("DRIVER=hid-generic\n", bus, vendor, product, name, serial));
        // An interface's usage, from its report descriptor: a keyboard's ordinary keys are told from the vendor's.
        uint16_t page = 0, usage = 0;
        const uint8_t keyboard[] = {0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x05, 0x07, 0xc0};
        QVERIFY(hidPrimaryUsage(keyboard, sizeof keyboard, page, usage));
        QCOMPARE(page, uint16_t(1));
        QCOMPARE(usage, uint16_t(6));
        HidDeviceInfo info;
        info.usagePage = page;
        info.usage = usage;
        QVERIFY(info.isKeyboardOrMouse());
        const uint8_t vendorDefined[] = {0x06, 0x00, 0xff, 0x09, 0x01, 0xa1, 0x01, 0xc0};
        QVERIFY(hidPrimaryUsage(vendorDefined, sizeof vendorDefined, page, usage));
        QCOMPARE(page, uint16_t(0xff00));
        QCOMPARE(usage, uint16_t(1));
        const uint8_t extended[] = {0x0b, 0x01, 0x00, 0x0c, 0x00, 0xa1, 0x01, 0xc0};  // (a four-byte usage: its page with it)
        QVERIFY(hidPrimaryUsage(extended, sizeof extended, page, usage));
        QCOMPARE(page, uint16_t(0x0c));
        QCOMPARE(usage, uint16_t(1));
        const uint8_t cut[] = {0x05, 0x01, 0x0a, 0x06};
        QVERIFY(!hidPrimaryUsage(cut, sizeof cut, page, usage));
    }

    void huiProtocol() {
        using mcu::Event;
        // ---- What a HUI says: a switch as its zone then its port, a fader as its high then its low seven bits.
        hui::Decoder d;
        QCOMPARE(d.decode({0xB0, 0x2F, 0x43}).kind, Event::None);  // a port before any zone
        QCOMPARE(d.decode({0xB0, 0x0F, 0x04}).kind, Event::None);
        Event e = d.decode({0xB0, 0x2F, 0x43});
        QVERIFY(e.kind == Event::Button && e.index == mcu::Solo + 4 && e.down);
        e = d.decode({0xB0, 0x2F, 0x03});
        QVERIFY(e.kind == Event::Button && e.index == mcu::Solo + 4 && !e.down);
        d.decode({0xB0, 0x0F, 0x02});
        e = d.decode({0xB0, 0x2F, 0x40});
        QVERIFY(e.kind == Event::Touch && e.index == 2 && e.down);
        e = d.decode({0xB0, 0x2F, 0x45});
        QVERIFY(e.kind == Event::Button && e.index == mcu::VPotPush + 2);
        QCOMPARE(d.decode({0xB0, 0x03, 0x40}).kind, Event::None);
        e = d.decode({0xB0, 0x23, 0x20});
        QVERIFY(e.kind == Event::Fader && e.index == 3 && e.value == (0x40 << 7 | 0x20));
        e = d.decode({0xB0, 0x41, 0x45});
        QVERIFY(e.kind == Event::VPot && e.index == 1 && e.value == 5);
        QCOMPARE(d.decode({0xB0, 0x41, 0x03}).value, -3);
        e = d.decode({0xB0, 0x0D, 0x42});
        QVERIFY(e.kind == Event::Jog && e.value == 2);
        e = d.decode({0xB0, 0x4C, 0x01});  // the scroll V-Pot
        QVERIFY(e.kind == Event::Jog && e.value == -1);
        auto press = [&](int zone, int port) {
            d.decode({0xB0, 0x0F, uint8_t(zone)});
            return d.decode({0xB0, 0x2F, uint8_t(0x40 | port)});
        };
        QCOMPARE(press(0x0E, 4).index, int(mcu::Play));
        QCOMPARE(press(0x0E, 3).index, int(mcu::Stop));
        QCOMPARE(press(0x0A, 3).index, int(mcu::BankRight));
        QCOMPARE(press(0x0F, 0).index, int(hui::ReturnToZero));
        QCOMPARE(press(0x0F, 1).index, int(hui::GoToEnd));
        QCOMPARE(press(0x0F, 3).index, int(mcu::Cycle));
        QCOMPARE(press(0x18, 3).index, int(hui::AutomationOff));
        QCOMPARE(press(0x18, 5).index, int(mcu::Touch));
        QCOMPARE(press(0x14, 0).index, int(mcu::Marker));  // the keypad's Enter
        QCOMPARE(press(0x08, 3).index, int(mcu::Undo));
        QCOMPARE(press(0x0B, 0).kind, Event::None);  // nothing of Montage's
        QVERIFY(hui::isPingReply({0x90, 0x00, 0x7F}) && !hui::isPingReply({0x90, 0x00, 0x00}));
        QVERIFY(hui::isSystemReset({0xFF}));
        // Lights: the same zone and port as the button.
        QCOMPARE(hui::portOf(mcu::Mute + 5).zone, 5);
        QCOMPARE(hui::portOf(mcu::Mute + 5).port, 2);
        QCOMPARE(hui::portOf(mcu::Stop).zone, 0x0E);
        QCOMPARE(hui::portOf(mcu::SmpteLed).zone, 0x16);
        QCOMPARE(hui::portOf(mcu::Flip).zone, -1);
        QCOMPARE(hui::noteOf(0, 0), -1);  // (the fader's touch)

        // ---- What it is told.
        QCOMPARE(hui::ping(), (MidiMessage{0x90, 0x00, 0x00}));
        QCOMPARE(hui::fader(2, 0x40 << 7 | 0x20), (std::vector<MidiMessage>{{0xB0, 0x02, 0x40}, {0xB0, 0x22, 0x20}}));
        QCOMPARE(hui::led(0x0E, 4, true), (std::vector<MidiMessage>{{0xB0, 0x0C, 0x0E}, {0xB0, 0x2C, 0x44}}));
        QCOMPARE(hui::led(3, 2, false)[1], (MidiMessage{0xB0, 0x2C, 0x02}));
        QCOMPARE(hui::zoneOff(0x18).size(), size_t(9));
        QCOMPARE(hui::ring(3, 6), (MidiMessage{0xB0, 0x13, 0x06}));
        QCOMPARE(hui::meter(1, 1, 12), (MidiMessage{0xA0, 0x01, 0x1C}));
        QCOMPARE(hui::meter(1, 0, 13), (MidiMessage{0xA0, 0x01, 0x0C}));
        QCOMPARE(hui::stripText(0, "Dialogue A"), (MidiMessage{0xF0, 0x00, 0x00, 0x66, 0x05, 0x00, 0x10, 0x00, 'D', 'i', 'a', 'l', 0xF7}));
        QCOMPARE(hui::stripText(8, "1"), (MidiMessage{0xF0, 0x00, 0x00, 0x66, 0x05, 0x00, 0x10, 0x08, '1', ' ', ' ', ' ', 0xF7}));
        const MidiMessage zone = hui::display(5, "a\\b~");
        QCOMPARE(zone.size(), size_t(6 + 2 + 10 + 1));
        QCOMPARE(std::string(zone.begin() + 8, zone.end() - 1), std::string("a/b-      "));
        QCOMPARE(hui::fit("Ça va", 4), std::string("?a v"));
        QCOMPARE(hui::fit("ab", 4), std::string("ab  "));
        // Timecode: the rightmost digit first, a point after the hours, minutes and seconds.
        QCOMPARE(hui::timecode("01:02:03:04"),
                 (std::vector<MidiMessage>{{0xF0, 0x00, 0x00, 0x66, 0x05, 0x00, 0x11, 0x04, 0x00, 0x13, 0x00, 0x12, 0x00, 0x11, 0x00, 0xF7}}));
        QCOMPARE(hui::timecode("00:00:00;12")[0][7], uint8_t(0x02));
        QCOMPARE(hui::timecode("00:00:00;12")[0][9], uint8_t(0x10));
        QVERIFY(hui::timecode("").empty());
        const MidiMessage shortTc = hui::timecode("12:34")[0];
        QCOMPARE(MidiMessage(shortTc.begin() + 7, shortTc.end() - 1), (MidiMessage{0x04, 0x03, 0x12, 0x01}));
        QCOMPARE(hui::timecode("100:00:00:00")[0].size(), size_t(6 + 1 + 8 + 1));  // the last eight digits
        // Only the rightmost digits, as many as asked.
        QCOMPARE(hui::timecodeDigits("01:02:03:04"), (std::vector<int>{0x04, 0x00, 0x13, 0x00, 0x12, 0x00, 0x11, 0x00}));
        QCOMPARE(hui::timecode(hui::timecodeDigits("01:02:03:04"), 2), (MidiMessage{0xF0, 0x00, 0x00, 0x66, 0x05, 0x00, 0x11, 0x04, 0x00, 0xF7}));
    }

    void captionPlacement() {
        const Rational fps{25, 1};
        // Keypad digits, words and back.
        Caption c{0, 50, "Hello"};
        QCOMPARE(captionKeypad(c), 2);
        setCaptionKeypad(c, 7);
        QCOMPARE(c.vertical, int(kCaptionTop));
        QCOMPARE(c.align, int(kCaptionLeft));
        QCOMPARE(captionPlaceName(c), std::string("top left"));
        setCaptionKeypad(c, 6);
        QCOMPARE(captionPlaceName(c), std::string("middle right"));
        setCaptionKeypad(c, 0);
        QCOMPARE(captionKeypad(c), 2);
        QCOMPARE(keypadFromAss(6, true), 8);   // SSA: 6 is top centre
        QCOMPARE(keypadFromAss(10, true), 5);  // middle centre
        QCOMPARE(keypadFromAss(3, false), 3);
        int v = -1, a = -1;
        QVERIFY(parseCaptionPlace("Top-Right", v, a));
        QCOMPARE(v, int(kCaptionTop));
        QCOMPARE(a, int(kCaptionRight));
        QVERIFY(parseCaptionPlace("center", v, a));
        QCOMPARE(v, int(kCaptionBottom));
        QCOMPARE(a, int(kCaptionCentre));
        QVERIFY(!parseCaptionPlace("sideways", v, a));
        QVERIFY(!parseCaptionPlace("", v, a));

        // Three captions out of their usual place, and one in it.
        auto placed = [](FrameTime s, FrameTime e, const char* text, int keypad) {
            Caption x{s, e, text};
            setCaptionKeypad(x, keypad);
            return x;
        };
        const std::vector<Caption> caps = {placed(0, 50, "Top left", 7), placed(60, 110, "In the middle\non the right", 6),
                                           placed(120, 170, "Usual", 2), placed(180, 230, "Top", 8)};
        auto samePlaces = [&](const std::vector<Caption>& got, const char* format) {
            QVERIFY2(got.size() == caps.size(), format);
            for (size_t i = 0; i < caps.size(); ++i)
                QVERIFY2(captionKeypad(got[i]) == captionKeypad(caps[i]),
                         qPrintable(QString("%1 #%2: %3").arg(format).arg(i).arg(captionKeypad(got[i]))));
        };
        std::vector<Caption> back;
        // SubRip: the {\an} tag, read back and not left in the text.
        const std::string srt = captionsToSrt(caps, fps);
        QVERIFY2(srt.find("{\\an7}Top left") != std::string::npos && srt.find("{\\an2}") == std::string::npos, srt.c_str());
        QVERIFY(parseSubtitles(srt, fps, back));
        samePlaces(back, "srt");
        QCOMPARE(back[0].text, std::string("Top left"));
        // WebVTT cue settings.
        const std::string vtt = captionsToVtt(caps, fps);
        QVERIFY2(vtt.find("00:00:00.000 --> 00:00:02.000 line:10% position:10% align:left\n") != std::string::npos, vtt.c_str());
        QVERIFY(parseSubtitles(vtt, fps, back));
        samePlaces(back, "vtt");
        // Others' settings: line numbers from the top or the bottom, start and end.
        QVERIFY(parseSubtitles("WEBVTT\n\n00:01.000 --> 00:02.000 line:0 align:end\nA\n\n00:03.000 --> 00:04.000 line:-1\nB\n\n"
                               "00:05.000 --> 00:06.000 align:start\nC\n\n",
                               fps, back));
        QCOMPARE(captionKeypad(back[0]), 9);
        QCOMPARE(captionKeypad(back[1]), 2);
        QCOMPARE(captionKeypad(back[2]), 1);
        // SubStation's old numbering in SubRip.
        QVERIFY(parseSubtitles("1\n00:00:01,000 --> 00:00:02,000\n{\\a6}Up there\n\n", fps, back));
        QCOMPARE(captionKeypad(back[0]), 8);
        QCOMPARE(back[0].text, std::string("Up there"));
        // SCC: the rows and columns.
        const std::string scc = captionsToScc(caps, fps);
        QVERIFY(parseScc(scc, fps, back));
        samePlaces(back, "scc");
        // TTML regions and alignment styles, and someone else's: a region near the top, a style aligned to the end.
        const std::string ttml = captionsToTtml(caps, fps);
        QVERIFY2(ttml.find("region=\"top\" style=\"left\"") != std::string::npos, ttml.c_str());
        QVERIFY(parseTtml(ttml, fps, back));
        samePlaces(back, "ttml");
        const std::string foreign =
            "<tt xmlns=\"http://www.w3.org/ns/ttml\" xmlns:tts=\"http://www.w3.org/ns/ttml#styling\"><head>"
            "<styling><style xml:id=\"s1\" tts:textAlign=\"end\"/></styling>"
            "<layout><region xml:id=\"r1\" tts:origin=\"10% 5%\" tts:extent=\"80% 20%\"/>"
            "<region xml:id=\"r2\" tts:origin=\"10% 70%\" tts:extent=\"80% 20%\" tts:displayAlign=\"after\"/></layout></head>"
            "<body region=\"r2\"><div><p begin=\"00:00:01.000\" end=\"00:00:02.000\" region=\"r1\" style=\"s1\">Up</p>"
            "<p begin=\"00:00:03.000\" end=\"00:00:04.000\">Down</p></div></body></tt>";
        QVERIFY(parseTtml(foreign, fps, back));
        QCOMPARE(captionKeypad(back[0]), 9);
        QCOMPARE(captionKeypad(back[1]), 2);
        // EBU STL: vertical position and justification bytes.
        const std::string stl = captionsToStl(caps, fps);
        QCOMPARE(int(uint8_t(stl[1024 + 13])), 1);  // the first subtitle on the top row
        QCOMPARE(int(uint8_t(stl[1024 + 14])), 1);  // left
        QCOMPARE(int(uint8_t(stl[1024 + 128 + 14])), 3);
        QCOMPARE(int(uint8_t(stl[1024 + 256 + 13])), 22);  // the usual bottom row
        QVERIFY(parseStl(stl, fps, back));
        samePlaces(back, "stl");
        // ASS: the \an tag, and a style's own alignment (SSA's numbering in a [V4 Styles] section).
        const std::string ass = captionsToAss(caps, fps, CaptionStyle{}, 1920, 1080);
        QVERIFY2(ass.find(",,{\\an6}In the middle\\Non the right") != std::string::npos, ass.c_str());
        QVERIFY(parseAss(ass, fps, back));
        samePlaces(back, "ass");
        QVERIFY(parseAss("[Script Info]\n[V4 Styles]\nFormat: Name, Fontname, Alignment\nStyle: Sign,Arial,6\n\n[Events]\n"
                         "Format: Marked, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
                         "Dialogue: Marked=0,0:00:01.00,0:00:02.00,Sign,,0,0,0,,A sign\n"
                         "Dialogue: Marked=0,0:00:03.00,0:00:04.00,Sign,,0,0,0,,{\\an1}Moved\n",
                         fps, back));
        QCOMPARE(captionKeypad(back[0]), 8);
        QCOMPARE(captionKeypad(back[1]), 1);
        // Saved in projects.
        Project p = makeDefaultProject();
        CaptionTrack t;
        t.id = p.newId();
        t.captions = caps;
        p.active()->captionTracks.push_back(t);
        Project loaded;
        QVERIFY(projectFromJson(projectToJson(p), loaded));
        samePlaces(loaded.active()->captionTracks[0].captions, "project");

        // Placing chosen captions, one axis at a time.
        std::vector<Caption> moved = caps;
        QVERIFY(placeCaptions(moved, {2}, kCaptionTop, -1));
        QCOMPARE(captionKeypad(moved[2]), 8);
        QVERIFY(placeCaptions(moved, {0, 2}, -1, kCaptionRight));
        QCOMPARE(captionKeypad(moved[0]), 9);
        QCOMPARE(captionKeypad(moved[2]), 9);
        QVERIFY(!placeCaptions(moved, {0}, kCaptionTop, kCaptionRight));
        QVERIFY(placeCaptions(moved, {}, kCaptionBottom, kCaptionCentre));
        for (const Caption& x : moved) QCOMPARE(captionKeypad(x), 2);

        // Over titles: a lower third at 100-200 lifts the captions it overlaps; a centred title and a hidden lower
        // third do not.
        Sequence& seq = *p.active();
        Clip lower = makeGeneratorClip(p, "title_lower_third", 100);
        lower.start = 100;
        edit::overwrite(p, seq, {TrackKind::Video, 0}, lower);
        Clip centred = makeGeneratorClip(p, "title_centred", 100);
        centred.start = 300;
        edit::overwrite(p, seq, {TrackKind::Video, 0}, centred);
        Clip off = makeGeneratorClip(p, "title_lower_third", 50);
        off.start = 400;
        off.enabled = false;
        edit::overwrite(p, seq, {TrackKind::Video, 0}, off);
        std::vector<Caption> under = {placed(40, 90, "before", 2), placed(90, 120, "into it", 3), placed(150, 250, "out of it", 2),
                                      placed(320, 360, "centred title", 2), placed(410, 440, "disabled", 2)};
        QCOMPARE(raiseCaptionsOverTitles(under, seq), 2);
        QCOMPARE(captionKeypad(under[0]), 2);
        QCOMPARE(captionKeypad(under[1]), 9);  // kept to the right
        QCOMPARE(captionKeypad(under[2]), 8);
        QCOMPARE(captionKeypad(under[3]), 2);
        QCOMPARE(captionKeypad(under[4]), 2);
        QCOMPARE(raiseCaptionsOverTitles(under, seq), 0);
        // A 3D title placed low counts as well.
        Clip low3d = makeGeneratorClip(p, "title3d", 50);
        low3d.start = 500;
        low3d.generator.params["pos_y"] = Param(0.3 * seq.height);
        edit::overwrite(p, seq, {TrackKind::Video, 0}, low3d);
        under.push_back(placed(510, 540, "under the 3D title", 2));
        QCOMPARE(raiseCaptionsOverTitles(under, seq), 1);
        QCOMPARE(captionKeypad(under.back()), 8);
    }

    void mergedClipsFromSeparateSound() {
        Project p = makeDefaultProject();
        auto add = [&](const char* name, MediaKind kind, double seconds, double timecode, bool video, bool audio) {
            MediaItem m;
            m.id = p.newId();
            m.kind = kind;
            m.name = name;
            m.path = std::string("/footage/") + name;
            m.duration = seconds;
            m.timecode = timecode;
            m.hasVideo = video;
            m.hasAudio = audio;
            if (video) m.width = 1920, m.height = 1080, m.fps = Rational{25, 1};
            if (audio) m.sampleRate = 48000, m.channels = 2;
            p.media.push_back(m);
            return m.id;
        };
        const Id cam = add("A001.mov", MediaKind::Video, 10, 36000, true, true);
        const Id rec = add("T03.wav", MediaKind::Audio, 20, 35995, false, true);
        p.findMedia(rec)->metadata = {{"scene", "12A"}, {"take", "3"}};
        p.findMedia(cam)->metadata = {{"take", "4"}};
        // By timecode: the recorder rolled five seconds before the camera.
        double off = 0;
        QVERIFY(timecodeOffset(p, cam, rec, off));
        QCOMPARE(off, -5.0);
        std::string why;
        const Id merged = mergeClips(p, cam, {rec}, {off}, {}, &why);
        QVERIFY2(merged, why.c_str());
        const MediaItem& m = *p.findMedia(merged);
        QCOMPARE(m.name, std::string("A001.mov (merged)"));
        QVERIFY(m.kind == MediaKind::Sequence && m.hasVideo && m.hasAudio && isMergedClip(p, merged));
        QCOMPARE(m.duration, 10.0);
        QCOMPARE(m.timecode, 36000.0);
        QCOMPARE(m.metadata.at("scene"), std::string("12A"));  // from the recorder
        QCOMPARE(m.metadata.at("take"), std::string("4"));     // the camera's own wins
        const Sequence& seq = *p.findSequence(m.sequenceId);
        QCOMPARE(seq.fps, (Rational{25, 1}));
        QCOMPARE(seq.videoTracks[0].clips.size(), size_t(1));
        QCOMPARE(seq.audioTracks.size(), size_t(2));
        const Clip& sound = seq.audioTracks[0].clips.at(0);
        QCOMPARE(sound.mediaId, rec);
        QCOMPARE(sound.start, FrameTime(0));
        QCOMPARE(FrameTime(sound.sourceIn), FrameTime(125));  // five seconds into the recording
        QCOMPARE(sound.duration, FrameTime(250));             // cut to the picture
        QVERIFY(!seq.audioTracks[0].muted);
        QCOMPARE(seq.audioTracks[1].clips.at(0).mediaId, cam);  // the camera's sound, muted
        QVERIFY(seq.audioTracks[1].muted);
        // A sound starting after the picture, without the camera's sound.
        MergeOptions o;
        o.keepCameraAudio = false;
        o.name = "Late";
        const Id late = mergeClips(p, cam, {rec}, {2.0}, o, &why);
        QVERIFY(late);
        const Sequence& ls = *p.findSequence(p.findMedia(late)->sequenceId);
        QCOMPARE(ls.audioTracks.size(), size_t(1));
        QCOMPARE(ls.audioTracks[0].clips.at(0).start, FrameTime(50));
        QCOMPARE(ls.audioTracks[0].clips.at(0).duration, FrameTime(200));
        // Refused: no overlap, a sound as the picture, a picture as the sound, nothing to merge.
        QVERIFY(!mergeClips(p, cam, {rec}, {12.0}, o, &why));
        QCOMPARE(why, std::string("The sound does not overlap the picture"));
        QVERIFY(!mergeClips(p, rec, {rec}, {0.0}, o, &why));
        QVERIFY(!mergeClips(p, cam, {cam}, {0.0}, o, &why));
        QVERIFY(!mergeClips(p, cam, {}, {}, o, &why));
        // Across midnight, and no overlap at all.
        const Id night = add("B001.mov", MediaKind::Video, 30, 86390, true, false);
        const Id after = add("T09.wav", MediaKind::Audio, 60, 5, false, true);
        QVERIFY(timecodeOffset(p, night, after, off));
        QCOMPARE(off, 15.0);
        const Id far = add("T10.wav", MediaKind::Audio, 5, 40000, false, true);
        QVERIFY(!timecodeOffset(p, cam, far, off));
        // Each picture with the sound overlapping it most.
        const auto pairs = matchByTimecode(p, {cam, night}, {rec, after, far});
        QCOMPARE(pairs.size(), size_t(2));
        QCOMPARE(pairs[0].sound, rec);
        QCOMPARE(pairs[1].sound, after);
        QCOMPARE(pairs[1].offset, 15.0);
        // Saved and read back as a merged clip.
        Project back;
        QVERIFY(projectFromJson(projectToJson(p), back));
        QVERIFY(isMergedClip(back, merged));
    }

    void clipAnimationPresets() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        s.fps = Rational{25, 1};
        Clip c = makeGeneratorClip(p, "color", 100);
        edit::overwrite(p, s, {TrackKind::Video, 0}, c);
        const Id id = s.videoTracks[0].clips.front().id;
        auto clip = [&]() -> Clip& { return *edit::clipById(s, id); };
        auto pose = [&](double local) { return clipAnimationPose(clip(), local, 25); };
        QVERIFY(!hasClipAnimation(clip()));
        QCOMPARE(pose(0).opacity, 1.0);
        // Slide Left in over half a second: from a frame to the right, eased into place.
        QVERIFY(edit::setClipAnimation(s, id, AnimationSlot::In, "slide_left", 0.5).ok);
        QCOMPARE(pose(0).dx, 1.0);
        QVERIFY(pose(6).dx > 0 && pose(6).dx < 0.5);  // eased: most of the way by the middle
        QCOMPARE(pose(12.5).dx, 0.0);
        QCOMPARE(pose(50).dx, 0.0);
        // Out: Slide Left leaves to the left; Fade ends invisible.
        QVERIFY(edit::setClipAnimation(s, id, AnimationSlot::Out, "slide_left", 1.0).ok);
        QCOMPARE(pose(100).dx, -1.0);
        QVERIFY(pose(80).dx < 0 && pose(80).dx > -0.5);
        QCOMPARE(pose(70).dx, 0.0);
        QVERIFY(edit::setClipAnimation(s, id, AnimationSlot::Out, "fade", 1.0).ok);
        QCOMPARE(pose(100).opacity, 0.0);
        QCOMPARE(pose(75).opacity, 1.0);
        // Pop overshoots; Spin turns; Drop starts above.
        QVERIFY(edit::setClipAnimation(s, id, AnimationSlot::In, "pop", 1.0).ok);
        double most = 0;
        for (int f = 0; f <= 25; ++f) most = std::max(most, pose(f).scale);
        QVERIFY(most > 1.05 && most < 1.15);
        QCOMPARE(pose(0).scale, 0.0);
        QVERIFY(edit::setClipAnimation(s, id, AnimationSlot::In, "spin", 1.0).ok);
        QCOMPARE(pose(0).rotation, -180.0);
        QVERIFY(edit::setClipAnimation(s, id, AnimationSlot::In, "drop", 1.0).ok);
        QVERIFY(pose(0).dy < -0.5);
        // Combo: a wiggle stays within four degrees; a push in reaches 110 % at the end.
        QVERIFY(edit::setClipAnimation(s, id, AnimationSlot::Combo, "wiggle", 1.0).ok);
        double turn = 0;
        for (int f = 30; f < 70; ++f) turn = std::max(turn, std::fabs(pose(f).rotation));
        QVERIFY(turn > 3.5 && turn <= 4.0 + 1e-9);
        QVERIFY(edit::setClipAnimation(s, id, AnimationSlot::Combo, "push_in", 1.0).ok);
        QVERIFY(std::fabs(pose(100).scale - 1.1) < 1e-9);
        // In and out longer than the clip share it: 20 frames with a second each meet in the middle.
        Clip shortClip = clip();
        shortClip.duration = 20;
        shortClip.animIn = {"slide_up", 1.0};
        shortClip.animOut = {"slide_down", 1.0};
        shortClip.animLoop = {};
        QCOMPARE(clipAnimationPose(shortClip, 10, 25).dy, 0.0);
        QVERIFY(clipAnimationPose(shortClip, 5, 25).dy > 0);
        // Refusals, and the same again is no change; none removes.
        QVERIFY(!edit::setClipAnimation(s, id, AnimationSlot::Combo, "slide_left").ok);  // not a combo
        QVERIFY(!edit::setClipAnimation(s, id, AnimationSlot::In, "teleport").ok);
        QVERIFY(!edit::setClipAnimation(s, id, AnimationSlot::In, "fade", 20).ok);
        QVERIFY(!edit::setClipAnimation(s, id, AnimationSlot::In, "drop", 1.0).ok);
        QVERIFY(edit::setClipAnimation(s, id, AnimationSlot::Combo, "none").ok);
        QVERIFY(clip().animLoop.type.empty());
        // Saved in projects.
        Project back;
        QVERIFY(projectFromJson(projectToJson(p), back));
        QCOMPARE(edit::clipById(*back.active(), id)->animIn, (ClipAnimation{"drop", 1.0}));
        QCOMPARE(edit::clipById(*back.active(), id)->animOut, (ClipAnimation{"fade", 1.0}));
        // Split: the left part keeps the entrance, the right the exit.
        QVERIFY(edit::razor(p, s, {TrackKind::Video, 0}, 50).ok);
        const Clip& left = s.videoTracks[0].clips[0];
        const Clip& right = s.videoTracks[0].clips[1];
        QVERIFY(!left.animIn.type.empty() && left.animOut.type.empty());
        QVERIFY(right.animIn.type.empty() && !right.animOut.type.empty());
        // Paste Attributes carries them with the motion; Remove Attributes clears them.
        QVERIFY(edit::pasteAttributes(p, s, left, TrackKind::Video, {right.id}, edit::AttrMotion).ok);
        QCOMPARE(s.videoTracks[0].clips[1].animIn, (ClipAnimation{"drop", 1.0}));
        QVERIFY(edit::removeAttributes(p, s, {s.videoTracks[0].clips[1].id}, edit::AttrMotion).ok);
        QVERIFY(!hasClipAnimation(s.videoTracks[0].clips[1]));
        // Sound clips have no picture to move.
        MediaItem m;
        m.id = p.newId();
        m.kind = MediaKind::Audio;
        m.hasAudio = true;
        m.duration = 4;
        m.path = "/x.wav";
        p.media.push_back(m);
        QVERIFY(edit::placeMedia(p, s, m.id, 200, 0, -1, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false).ok);
        QVERIFY(!edit::setClipAnimation(s, s.audioTracks[0].clips.back().id, AnimationSlot::In, "fade").ok);
    }

    void captionLooks() {
        // Nine looks, each different, found by id; Creator Pop is bold capitals with the spoken word popping.
        QCOMPARE(montage::captionLooks().size(), size_t(9));
        for (size_t i = 0; i < montage::captionLooks().size(); ++i)
            for (size_t j = i + 1; j < montage::captionLooks().size(); ++j)
                QVERIFY(!(montage::captionLooks()[i].style == montage::captionLooks()[j].style));
        const CaptionLook* pop = findCaptionLook("creator_pop");
        QVERIFY(pop && pop->style.allCaps && pop->style.bold && pop->style.animation == 3 && pop->style.boxOpacity == 0);
        QVERIFY(findCaptionLook("classic")->style == CaptionStyle{});
        QVERIFY(!findCaptionLook("comic_sans"));
        // The new settings saved in projects and as a look of one's own.
        CaptionStyle st = findCaptionLook("neon")->style;
        st.shadow = 0.12;
        st.shadowOpacity = 0.4;
        st.allCaps = true;
        CaptionStyle back;
        QVERIFY(captionStyleFromJsonString(captionStyleToJsonString(st), back));
        QVERIFY(back == st);
        QVERIFY(!captionStyleFromJsonString("not json", back));
        // ASS: the outline's colour, the shadow's distance and opacity, capitals in the text.
        std::vector<Caption> caps = {{0, 25, "Shout it"}};
        const std::string ass = captionsToAss(caps, Rational{25, 1}, st, 1920, 1080);
        // 54 px text: an outline of 3 px (6 %), a shadow of 6 px (12 %); outline magenta, back colour 60 % transparent black.
        QVERIFY2(ass.find("&H00BF1AD9,&H99000000,-1,0,0,0,100,100,0,0,1,3,6,2,") != std::string::npos, ass.c_str());
        QVERIFY2(ass.find(",,SHOUT IT") != std::string::npos, ass.c_str());
    }

    void gradeVersionsPerClip() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        Clip c = makeGeneratorClip(p, "color", 60);
        Effect cc = makeEffect(p, "color_correct");
        cc.params["saturation"] = Param(150.0);
        Effect blur = makeEffect(p, "gaussian_blur");
        Effect curves = makeEffect(p, "curves");
        c.effects = {cc, blur, curves};
        edit::overwrite(p, s, {TrackKind::Video, 0}, c);
        const Id id = s.videoTracks[0].clips.front().id;
        auto clip = [&]() -> Clip& { return *edit::clipById(s, id); };
        QVERIFY(isGradeEffect(cc) && isGradeEffect(curves) && !isGradeEffect(blur));
        // A copy as Version 2: the same grade with fresh ids, the blur left where it is.
        QVERIFY(edit::addGradeVersion(p, s, id).ok);
        QCOMPARE(clip().gradeVersions.size(), size_t(2));
        QCOMPARE(clip().gradeVersions[0].name, std::string("Version 1"));
        QCOMPARE(clip().gradeVersions[1].name, std::string("Version 2"));
        QCOMPARE(clip().gradeVersion, 1);
        QCOMPARE(clip().effects.size(), size_t(3));
        QCOMPARE(clip().effects[0].type, std::string("color_correct"));
        QVERIFY(clip().effects[0].id != cc.id);
        QCOMPARE(clip().effects[1].type, std::string("gaussian_blur"));
        // Changing version 2 leaves version 1 alone.
        clip().effects[0].params["saturation"] = Param(20.0);
        // An empty version: only the blur remains.
        QVERIFY(edit::addGradeVersion(p, s, id, "Flat", true).ok);
        QCOMPARE(clip().effects.size(), size_t(1));
        QCOMPARE(clip().effects[0].type, std::string("gaussian_blur"));
        QCOMPARE(clip().gradeVersions[2].name, std::string("Flat"));
        // Back to version 1: its saturation, its ids, before the blur again.
        QVERIFY(edit::switchGradeVersion(s, id, 0).ok);
        QCOMPARE(clip().effects.size(), size_t(3));
        QCOMPARE(clip().effects[0].id, cc.id);
        QCOMPARE(clip().effects[0].p("saturation", 0), 150.0);
        QCOMPARE(clip().effects[1].type, std::string("gaussian_blur"));
        QVERIFY(clip().gradeVersions[0].effects.empty());  // shown, so in the stack
        QVERIFY(!edit::switchGradeVersion(s, id, 0).ok);
        QVERIFY(!edit::switchGradeVersion(s, id, 7).ok);
        QVERIFY(edit::switchGradeVersion(s, id, 1).ok);
        QCOMPARE(clip().effects[0].p("saturation", 0), 20.0);
        // Renamed, saved, removed (the shown one gives way to the one before), down to one grade.
        QVERIFY(edit::renameGradeVersion(s, id, 1, "Warm").ok);
        QVERIFY(!edit::renameGradeVersion(s, id, 1, "").ok);
        Project back;
        QVERIFY(projectFromJson(projectToJson(p), back));
        QVERIFY(*edit::clipById(*back.active(), id) == clip());
        QVERIFY(edit::removeGradeVersion(s, id, 1).ok);
        QCOMPARE(clip().gradeVersion, 0);
        QCOMPARE(clip().effects[0].p("saturation", 0), 150.0);
        QVERIFY(edit::removeGradeVersion(s, id, 1).ok);  // Flat
        QVERIFY(clip().gradeVersions.empty());
        QVERIFY(!edit::removeGradeVersion(s, id, 0).ok);
        // Sound clips have no grade.
        QVERIFY(!edit::addGradeVersion(p, s, 999999).ok);
    }

    void storedAnalysisKeptWithProject() {
        // Simple mode's analysis of a video and a music file goes out with the project and comes back as it was.
        Project p = makeDefaultProject();
        MediaItem v;
        v.id = p.newId();
        v.kind = MediaKind::Video;
        v.name = "beach.mp4";
        v.path = "/footage/beach.mp4";
        v.duration = 3;
        v.hasVideo = v.hasAudio = true;
        MediaItem music;
        music.id = p.newId();
        music.kind = MediaKind::Audio;
        music.name = "song.ogg";
        music.path = "/music/song.ogg";
        music.duration = 60;
        music.hasAudio = true;
        MediaItem still;
        still.id = p.newId();
        still.kind = MediaKind::Image;
        still.name = "card.png";
        still.path = "/footage/card.png";
        still.hasVideo = true;
        StoredAnalysis a;
        a.cuts = {1.25, 2.5};
        a.loudness = {0, 0.123456789012345, 1, 0.5, 0.25, 0};
        a.movement = {0.1, 0.2, 0.3, 0.4, 0.5, 1.0 / 3.0};
        a.lufs = -23.4;
        a.markDone(AnalysisKind::SceneCuts);
        a.markDone(AnalysisKind::Liveliness);
        a.markDone(AnalysisKind::Transcript);  // made, and nothing was said
        a.markFailed(AnalysisKind::Shots, "No model");
        v.analysis = std::make_shared<const StoredAnalysis>(a);
        StoredAnalysis b;
        b.tempo = 120;
        b.beats = {0.5, 1.0, 1.5, 2.0, 2.5};
        b.downbeats = {0.5, 2.5};
        b.beatsPerBar = 4;
        b.beatsDuration = 60;
        b.markDone(AnalysisKind::Beats);
        music.analysis = std::make_shared<const StoredAnalysis>(b);
        p.media = {v, music, still};
        Project back;
        QVERIFY(projectFromJson(projectToJson(p), back));
        QCOMPARE(back.media.size(), size_t(3));
        QVERIFY(back.media[0].analysis && back.media[1].analysis);
        QVERIFY(!back.media[2].analysis);
        QVERIFY(*back.media[0].analysis == a);  // every number exactly as it was
        QVERIFY(*back.media[1].analysis == b);
        QCOMPARE(projectToJson(back), projectToJson(p));

        // Which analyses apply to what: cuts, liveliness, shots and the visual index to videos, beats to music, the
        // transcript to anything with sound; stills have none.
        QVERIFY(analysisApplies(v, AnalysisKind::SceneCuts) && analysisApplies(v, AnalysisKind::Visual));
        QVERIFY(!analysisApplies(v, AnalysisKind::Beats));
        QVERIFY(analysisApplies(music, AnalysisKind::Beats) && analysisApplies(music, AnalysisKind::Transcript));
        QVERIFY(!analysisApplies(music, AnalysisKind::SceneCuts));
        for (AnalysisKind k : kAllAnalyses) QVERIFY(!analysisApplies(still, k));
        // An empty transcript is not written into the project file, but the analysis still counts as made once it
        // is reopened, so the file is not transcribed again; a failure counts as tried, not made.
        const MediaItem& v2 = back.media[0];
        QVERIFY(!v2.transcript);
        QVERIFY(analysisDone(v2, AnalysisKind::Transcript));
        QVERIFY(!analysisDone(v2, AnalysisKind::Shots) && analysisFailed(v2, AnalysisKind::Shots));
        QVERIFY(!analysisDone(v2, AnalysisKind::Visual) && !analysisFailed(v2, AnalysisKind::Visual));
        QVERIFY(analysesWanted(v2, true) == std::vector<AnalysisKind>{AnalysisKind::Visual});
        QVERIFY(analysesWanted(v2, false).empty());
        // A result made in Full mode counts as made.
        MediaItem described = v;
        described.analysis.reset();
        described.shots = {{0, 3, "a dog on a beach"}};
        QVERIFY(analysisDone(described, AnalysisKind::Shots));
        // Readiness over the project and over some of its items.
        AnalysisReadiness r = analysisReadiness(back, AnalysisKind::SceneCuts);
        QCOMPARE(r.total, 1);
        QVERIFY(r.ready());
        r = analysisReadiness(back, AnalysisKind::Transcript);
        QCOMPARE(r.total, 2);
        QCOMPARE(r.done, 1);
        QVERIFY(!r.ready() && r.any());
        QVERIFY(analysisReadiness(back, AnalysisKind::Beats, {music.id}).ready());
        QVERIFY(!analysisReadiness(back, AnalysisKind::Beats, {v.id}).ready());  // nothing it applies to
        QCOMPARE(analysisReadiness(back, AnalysisKind::Shots).failed, 1);
        // Names round trip; an unknown analysis a later Montage makes is kept through a save.
        for (AnalysisKind k : kAllAnalyses) {
            AnalysisKind k2{};
            QVERIFY(analysisFromName(analysisName(k), &k2) && k2 == k);
        }
        StoredAnalysis later;
        QVERIFY(storedAnalysisFromJson("{\"done\":[\"cuts\",\"faces2\"]}", later));
        QVERIFY(later.has(AnalysisKind::SceneCuts));
        QVERIFY(QString::fromStdString(storedAnalysisToJson(later)).contains("faces2"));
        QVERIFY(!storedAnalysisFromJson("[1,2]", later));

        // Liveliness as Highlights scores it: sound and movement added, smoothed over a second either side.
        const std::vector<double> curve = livelinessCurve(a);
        QCOMPARE(curve.size(), size_t(6));
        const double w0 = (3 * (0 + 0.1) + 2 * (0.123456789012345 + 0.2) + 1 * (1 + 0.3)) / 6;
        QVERIFY(std::fabs(curve[0] - w0) < 1e-12);
        QVERIFY(livelinessCurve(b).empty());

        // Projects as earlier versions wrote them open with nothing analysed, and write no analysis back.
        for (const char* name : {"five-band-eq.montage", "coloured-track-9-nov.montage", "title-in-scene-before-27-nov.montage"}) {
            Project old;
            QVERIFY(loadProject(std::string(MONTAGE_TEST_DATA_DIR) + "/projects/" + name, old));
            for (const MediaItem& m : old.media) QVERIFY(!m.analysis);
            QVERIFY(!QString::fromStdString(projectToJson(old)).contains("\"analysis\""));
        }
    }

    void storedAnalysisForCopiesAndRelinks() {
        // A video analysed over 10 s, with sound, and a music file's beats.
        StoredAnalysis v;
        for (AnalysisKind k : {AnalysisKind::SceneCuts, AnalysisKind::Liveliness, AnalysisKind::Visual, AnalysisKind::Transcript}) v.markDone(k);
        v.markFailed(AnalysisKind::Shots, "The picture description model failed");
        v.cuts = {1.0, 3.0, 5.0, 8.0};
        v.loudness = std::vector<double>(20, 0.5);
        v.movement = std::vector<double>(20, 0.25);
        v.lufs = -20;
        StoredAnalysis music;
        music.markDone(AnalysisKind::Beats);
        music.tempo = 120;
        music.beats = {0.0, 0.5, 1.0, 1.5, 2.0, 2.5, 3.0, 3.5};
        music.downbeats = {0.0, 2.0};
        music.beatsDuration = 4;

        // Copied from 2.5 s for 4 s: shot changes and beats move to the copy's time and those outside are left out; the
        // liveliness scores (each half second from the file's start) and the visual index (dropped by the copy) are made
        // again; the transcript's note and what failed stay.
        auto part = storedAnalysisForPart(v, 2.5, 4.0, true);
        QVERIFY(part);
        QCOMPARE(part->cuts, (std::vector<double>{0.5, 2.5}));
        QVERIFY(!part->has(AnalysisKind::Liveliness) && part->loudness.empty() && part->movement.empty() && part->lufs == 0);
        QVERIFY(!part->tried(AnalysisKind::Visual));
        QVERIFY(part->has(AnalysisKind::SceneCuts) && part->has(AnalysisKind::Transcript));
        QVERIFY(part->failed.count("shots"));
        auto beats = storedAnalysisForPart(music, 1.0, 2.0, true);
        QVERIFY(beats);
        QCOMPARE(beats->beats, (std::vector<double>{0.0, 0.5, 1.0, 1.5}));
        QCOMPARE(beats->downbeats, (std::vector<double>{1.0}));
        QCOMPARE(beats->beatsDuration, 2.0);
        QCOMPARE(beats->tempo, 120.0);
        // The whole file with its sound as it was keeps its scores (a shot change at the very start is no change);
        // with the sound mixed as the clips played it, they are made again.
        auto whole = storedAnalysisForPart(v, 0, 10, true);
        QVERIFY(whole && whole->has(AnalysisKind::Liveliness) && whole->loudness == v.loudness && whole->lufs == -20);
        QCOMPARE(whole->cuts, v.cuts);
        auto mixed = storedAnalysisForPart(v, 0, 10, false);
        QVERIFY(mixed && !mixed->has(AnalysisKind::Liveliness));
        // Nothing left: no analysis.
        StoredAnalysis onlyVisual;
        onlyVisual.markDone(AnalysisKind::Visual);
        QVERIFY(!storedAnalysisForPart(onlyVisual, 0, 10, true));

        // The same footage found again: what failed is tried again, and the all-zero liveliness an unreadable file left
        // is made again; real scores are kept.
        auto relinked = storedAnalysisRelinked(v);
        QVERIFY(relinked && relinked->failed.empty() && relinked->has(AnalysisKind::Liveliness) && relinked->cuts == v.cuts);
        StoredAnalysis unread;
        unread.markDone(AnalysisKind::SceneCuts);
        unread.markDone(AnalysisKind::Liveliness);
        unread.loudness = unread.movement = std::vector<double>(4, 0.0);
        auto again = storedAnalysisRelinked(unread);
        QVERIFY(again && again->has(AnalysisKind::SceneCuts) && !again->tried(AnalysisKind::Liveliness) && again->loudness.empty());
        StoredAnalysis failedOnly;
        failedOnly.markFailed(AnalysisKind::SceneCuts, "It could not be read");
        QVERIFY(!storedAnalysisRelinked(failedOnly));
    }

    void starterPackFilesAndLicences() {
        // The starter pack built in, and its source in the repository: every media file is listed with its source,
        // author, CC0 licence and SHA-256, and matches them; no file is unlisted; titles and transitions use only
        // settings Montage has.
        const QString source = QStringLiteral(MONTAGE_TEST_DATA_DIR "/../../src/resources/starter");
        const starter::Pack& built = starter::pack();
        QVERIFY(built.media.size() >= 5);
        QVERIFY(built.titles.size() >= 3 && built.transitions.size() >= 3);
        QVERIFY2(starter::problems(built, starter::packFolder()).isEmpty(), qPrintable(starter::problems(built, starter::packFolder()).join('\n')));
        QFile list(source + "/starter.json");
        QVERIFY(list.open(QIODevice::ReadOnly));
        starter::Pack fromRepo;
        QString err;
        QVERIFY2(starter::parsePack(list.readAll(), fromRepo, &err), qPrintable(err));
        QVERIFY2(starter::problems(fromRepo, source).isEmpty(), qPrintable(starter::problems(fromRepo, source).join('\n')));
        QCOMPARE(fromRepo.media.size(), built.media.size());
        int music = 0;
        for (const starter::MediaFile& f : built.media) {
            QCOMPARE(f.licence, QStringLiteral("CC0-1.0"));
            QVERIFY(f.source.startsWith("https://") && !f.author.isEmpty());
            music += f.kind == "music";
        }
        QVERIFY(music >= 3);

        // A damaged file, an unlisted one, a licence other than CC0 and an unknown setting are all caught.
        QTemporaryDir dir;
        QVERIFY(QDir().mkpath(dir.path() + "/media"));
        for (const starter::MediaFile& f : built.media) QVERIFY(QFile::copy(source + "/" + f.file, dir.path() + "/" + f.file));
        QVERIFY(starter::problems(built, dir.path()).isEmpty());
        {
            QFile f(dir.path() + "/" + built.media[0].file);
            QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner) && f.open(QIODevice::ReadWrite));
            f.seek(f.size() / 2);
            char c = 0;
            f.getChar(&c);
            f.seek(f.size() / 2);
            f.putChar(char(c ^ 1));
        }
        QFile extra(dir.path() + "/media/extra.ogg");
        QVERIFY(extra.open(QIODevice::WriteOnly));
        extra.write("x");
        extra.close();
        starter::Pack changed = built;
        changed.media[1].licence = "CC-BY-4.0";
        changed.titles[0].params["no_such_setting"] = 1;
        changed.transitions[0].type = "gaussian_blur";
        const QString found = starter::problems(changed, dir.path()).join('\n');
        QVERIFY2(found.contains(built.media[0].file + ": SHA-256"), qPrintable(found));
        QVERIFY2(found.contains("media/extra.ogg: not listed"), qPrintable(found));
        QVERIFY2(found.contains("not CC0-1.0"), qPrintable(found));
        QVERIFY2(found.contains("no setting no_such_setting"), qPrintable(found));
        QVERIFY2(found.contains("is not a transition"), qPrintable(found));
        QVERIFY(!starter::parsePack("{\"media\": []}", changed, &err));

        // Copied out for use, checked again; titles and transitions made as Montage's own.
        QTemporaryDir out;
        const QString copied = starter::copyMedia(built.media[0], out.path(), &err);
        QVERIFY2(!copied.isEmpty(), qPrintable(err));
        QCOMPARE(QFileInfo(copied).size(), built.media[0].bytes);
        QCOMPARE(starter::copyMedia(built.media[0], out.path(), &err), copied);  // already there
        const Effect title = starter::titleEffect(built.titles[0], 7);
        QCOMPARE(title.type, std::string("title"));
        QCOMPARE(title.id, Id(7));
        QCOMPARE(title.strings.at("text"), built.titles[0].strings.at("text"));
        for (const auto& [name, v] : built.titles[0].params) QCOMPARE(title.params.at(name).value, v);
        const Transition tr = starter::transition(built.transitions[0], {25, 1}, 1, 2, 3);
        QCOMPARE(tr.type, built.transitions[0].type);
        QCOMPARE(tr.duration, FrameTime(std::llround(built.transitions[0].seconds * 25)));
        QVERIFY(tr.clipA == 1 && tr.clipB == 2 && tr.id == 3);
    }

    void captionsFromClipTranscripts() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        s.fps = {25, 1};
        MediaItem m;
        m.id = p.newId();
        m.kind = MediaKind::Audio;
        m.hasAudio = true;
        m.duration = 20;
        m.name = "talk.wav";
        auto t = std::make_shared<Transcript>();
        TranscriptSegment seg;
        const char* words[] = {"One", "two", "three.", "Four", "five", "six."};
        for (int i = 0; i < 6; ++i) seg.words.push_back({2.0 + i * 0.5, 2.4 + i * 0.5, words[i], 1});
        t->segments.push_back(seg);
        m.transcript = t;
        p.media.push_back(m);
        // The clip starts 2.5 s into the media (skipping "One"), at timeline frame 100, at double speed.
        Clip c;
        c.id = p.newId();
        c.mediaId = m.id;
        c.start = 100;
        c.duration = 50;
        c.sourceIn = 2.5 * 25;
        c.speed = 2.0;
        s.audioTracks.at(0).clips.push_back(c);
        // A linked copy on A2 counts once; a muted track does not count.
        while (s.audioTracks.size() < 3) s.audioTracks.push_back(Track{p.newId(), TrackKind::Audio, "A"});
        Clip copy = c;
        copy.id = p.newId();
        s.audioTracks[1].clips.push_back(copy);
        Clip muted = c;
        muted.id = p.newId();
        muted.start = 400;
        s.audioTracks[2].clips.push_back(muted);
        s.audioTracks[2].muted = true;

        auto caps = captionsFromTranscripts(p, s);
        QCOMPARE(caps.size(), size_t(1));
        QCOMPARE(QString::fromStdString(caps[0].text), QString("two three. Four five six."));
        // "two" is at 2.5 s in the media = 0 s into the clip = frame 100; "six." ends at 4.9 s = 2.4 s
        // of source = 1.2 s of timeline = frame 130.
        QCOMPARE(caps[0].start, FrameTime(100));
        QCOMPARE(caps[0].end, FrameTime(130));
        // Each word's time comes along, as a fraction of the caption: "three." at 3.0 s of media is
        // 0.25 s into the clip's timeline (frame 106.25 of 100-130), "Four" 112.5, "five" 118.75, "six." 125.
        QCOMPARE(caps[0].wordTimes.size(), size_t(5));
        const double want[] = {0, 6.25 / 30, 12.5 / 30, 18.75 / 30, 25.0 / 30};
        for (int i = 0; i < 5; ++i) QVERIFY2(std::fabs(caps[0].wordTimes[size_t(i)] - want[i]) < 1e-3, qPrintable(QString::number(caps[0].wordTimes[size_t(i)])));
        QCOMPARE(captionWordAt(caps[0], 99), -1);
        QCOMPARE(captionWordAt(caps[0], 100), 0);
        QCOMPARE(captionWordAt(caps[0], 113), 2);
        QCOMPARE(captionWordAt(caps[0], 129), 4);
        // Without times (or with the text changed), words are spread by their length.
        Caption manual{0, 40, "ab\ncdef", {}};
        const auto spread = captionWordStarts(manual);
        QCOMPARE(spread.size(), size_t(2));
        QCOMPARE(spread[0], 0.0);
        QCOMPARE(spread[1], 3.0 / 8);
        manual.wordTimes = {0, 0.5, 0.9};  // three times for two words: not used
        QCOMPARE(captionWordStarts(manual), spread);
        // Word times and the animation style are saved with the project.
        CaptionTrack ct;
        ct.id = p.newId();
        ct.style.animation = 3;
        ct.style.hiR = 0.2;
        ct.captions = caps;
        s.captionTracks.push_back(ct);
        Project back;
        QVERIFY(projectFromJson(projectToJson(p), back));
        const CaptionTrack& bt = back.active()->captionTracks.at(0);
        QCOMPARE(bt.style.animation, 3);
        QCOMPARE(bt.style.hiR, 0.2);
        QCOMPARE(bt.captions[0].wordTimes.size(), size_t(5));
        QVERIFY(std::fabs(bt.captions[0].wordTimes[2] - want[2]) < 1e-3);
        s.captionTracks.clear();
        // Without transcripts there is nothing to caption.
        p.media[0].transcript.reset();
        QVERIFY(captionsFromTranscripts(p, s).empty());
    }

    void sdhCaptionRules() {
        // A synthetic programme at 25 fps: six lines of dialogue (who says each, the faces in frame, one sung) and the
        // sounds heard between them.
        const Rational fps{25, 1};
        auto line = [](FrameTime a, FrameTime b, const char* text, const char* who, int faces, bool sung = false) {
            SdhLine l;
            l.caption.start = a;
            l.caption.end = b;
            l.caption.text = text;
            l.speaker = who;
            l.faces = faces;
            l.sung = sung;
            return l;
        };
        std::vector<SdhLine> dialogue = {line(25, 75, "Where were you?", "Anna", 1),  line(100, 150, "Out.", "Bob", 0),
                                         line(160, 200, "All night?", "Bob", 0),       line(400, 450, "Listen.", "Anna", 2),
                                         line(700, 760, "la la la love", "Anna", -1, true), line(900, 950, "Who's there?", "", -1)};
        dialogue[1].caption.wordTimes = {0.1};
        QCOMPARE(sdhSpeakerChanges(dialogue), (std::vector<size_t>{0, 1, 3}));
        const std::vector<SdhSound> sounds = {
            {3.2, 3.5, "Phone rings"},  // between two lines with too little room: left out
            {8.4, 8.6, "Door slams"},   // a short sound: held for 5/6 s
            {10, 11, "Applause"},       // the same sound again a second later: one cue
            {12, 13, "applause"},
            {14, 14.2, "Door slams"},   // the same sound, but too long after the last to join it
            {17.5, 19, "Dog barks"},    // starts under a line: the cue waits for it to end, two frames clear
            {20, 40, "Thunder"},        // a long sound: seven seconds at most
        };
        // Text in the picture: low and central while Bob first speaks (that caption moves up), at the top during the
        // last line, and low in the left corner during the first door slam (neither is under a caption).
        const std::vector<SdhText> text = {{4.0, 6.0, 0.3, 0.86, 0.7, 0.9}, {36.0, 38.0, 0.3, 0.05, 0.7, 0.1}, {8.4, 9.0, 0.0, 0.8, 0.1, 0.9}};
        SdhSummary sum;
        std::vector<Caption> out = sdhCaptions(dialogue, sounds, text, fps, {}, &sum);
        struct Want {
            FrameTime start, end;
            const char* text;
        };
        const std::vector<Want> want = {{25, 75, "Where were you?"},  {100, 150, "[Bob] Out."},     {160, 200, "All night?"},
                                        {210, 231, "[Door slams]"},   {250, 325, "[Applause]"},     {350, 371, "[Door slams]"},
                                        {400, 450, "[Anna] Listen."}, {452, 475, "[Dog barks]"},    {500, 675, "[Thunder]"},
                                        {700, 760, "♪ la la la love ♪"}, {900, 950, "Who's there?"}};
        QCOMPARE(out.size(), want.size());
        for (size_t i = 0; i < want.size(); ++i) {
            QVERIFY2(out[i].start == want[i].start && out[i].end == want[i].end && out[i].text == want[i].text,
                     qPrintable(QStringLiteral("%1: %2-%3 %4").arg(i).arg(out[i].start).arg(out[i].end).arg(QString::fromStdString(out[i].text))));
        }
        // Bob's line over the text went to the top; the rest stayed down. The song is in italics; the speaker's name
        // took a word time of its own.
        for (size_t i = 0; i < out.size(); ++i) QCOMPARE(out[i].vertical, i == 1 ? int(kCaptionTop) : int(kCaptionBottom));
        QVERIFY(out[9].italic && !out[0].italic);
        QCOMPARE(out[1].wordTimes, (std::vector<double>{0, 0.1}));
        QCOMPARE(sum.sounds, 5);
        QCOMPARE(sum.lyrics, 1);
        QCOMPARE(sum.speakers, 2);
        QCOMPARE(sum.raised, 1);
        // A cue never comes within two frames of a caption.
        for (size_t i = 0; i + 1 < out.size(); ++i) QVERIFY2(out[i + 1].start - out[i].end >= 2, qPrintable(QString::number(i)));

        // Capitals: speakers named before a colon, sounds in capital letters.
        SdhOptions caps;
        caps.style = kSdhCapitals;
        out = sdhCaptions(dialogue, sounds, {}, fps, caps, &sum);
        QCOMPARE(out[1].text, std::string("BOB: Out."));
        QCOMPARE(out[3].text, std::string("[DOOR SLAMS]"));
        QCOMPARE(out[6].text, std::string("ANNA: Listen."));
        QCOMPARE(sum.raised, 0);
        // Colours: no names; the one who says most stays white and the next is yellow, on every line; sounds in
        // capitals without brackets.
        SdhOptions colours;
        colours.style = kSdhColours;
        out = sdhCaptions(dialogue, sounds, {}, fps, colours, &sum);
        QCOMPARE(out[1].text, std::string("Out."));
        QCOMPARE(out[1].colour, std::string("#ffff00"));
        QCOMPARE(out[2].colour, std::string("#ffff00"));
        QVERIFY(out[0].colour.empty() && out[6].colour.empty() && out[10].colour.empty());
        QCOMPARE(out[3].text, std::string("DOOR SLAMS"));
        QCOMPARE(sum.speakers, 2);
        // A fifth speaker has no colour left: named, in white.
        std::vector<SdhLine> crowd;
        const char* names[] = {"Ann", "Ben", "Cat", "Dan", "Eve"};
        for (int k = 0; k < 5; ++k)
            for (int r = 0; r < 5 - k; ++r) crowd.push_back(line(FrameTime(crowd.size()) * 50, FrameTime(crowd.size()) * 50 + 40, "Hi.", names[k], 0));
        out = sdhCaptions(crowd, {}, {}, fps, colours);
        QCOMPARE(out.back().text, std::string("EVE: Hi."));
        QVERIFY(out.back().colour.empty());
        QCOMPARE(out[5].colour, std::string("#ffff00"));  // Ben, who says the second most
        // Without speaker labels or songs.
        SdhOptions plain;
        plain.speakerLabels = false;
        plain.lyrics = false;
        out = sdhCaptions(dialogue, {}, {}, fps, plain, &sum);
        QCOMPARE(out[1].text, std::string("Out."));
        QCOMPARE(out[4].text, std::string("la la la love"));
        QVERIFY(!out[4].italic);
        QCOMPARE(sum.speakers + sum.lyrics + sum.sounds, 0);

        // The styles' words, and the sound descriptions.
        QCOMPARE(sdhSoundText("door slams", kSdhBrackets), std::string("[Door slams]"));
        QCOMPARE(sdhSpeakerPrefix("Mary Jane", kSdhCapitals), std::string("MARY JANE: "));
        SdhStyle st = kSdhBrackets;
        QVERIFY(parseSdhStyle("colours", st) && st == kSdhColours);
        QVERIFY(!parseSdhStyle("loud", st));
        QVERIFY(defaultSoundCaptions().size() >= 300);
        const SoundCaption dc = parseSoundCaption("Door slams|a door slamming shut");
        QCOMPARE(dc.caption, std::string("Door slams"));
        QCOMPARE(dc.prompt, std::string("a door slamming shut"));
        QCOMPARE(parseSoundCaption("wind chimes").prompt, std::string("the sound of wind chimes"));
        Project p = makeDefaultProject();
        QCOMPARE(soundCaptionsFor(p), defaultSoundCaptions());
        p.soundCaptions = {"Kettle whistles", "Gong|a big gong"};
        Project back;
        QVERIFY(projectFromJson(projectToJson(p), back));
        QCOMPARE(soundCaptionsFor(back), p.soundCaptions);

        // A speaker's colour goes with the caption: saved, and written and read as SubRip, WebVTT and TTML say it.
        Caption c{0, 50, "Over here!", {}};
        c.colour = "#ffff00";
        c.italic = true;
        Sequence& s = *p.active();
        CaptionTrack ct;
        ct.id = p.newId();
        ct.captions = {c};
        s.captionTracks.push_back(ct);
        QVERIFY(projectFromJson(projectToJson(p), back));
        QCOMPARE(back.active()->captionTracks.at(0).captions.at(0).colour, std::string("#ffff00"));
        const std::string srt = captionsToSrt({c}, fps), vtt = captionsToVtt({c}, fps);
        QVERIFY2(srt.find("<i><font color=\"#ffff00\">Over here!</font></i>") != std::string::npos, srt.c_str());
        QVERIFY2(vtt.find("<i><c.yellow>Over here!</c></i>") != std::string::npos, vtt.c_str());
        for (const std::string& file : {srt, vtt}) {
            std::vector<Caption> read;
            QVERIFY(parseSubtitles(file, fps, read));
            QCOMPARE(read.size(), size_t(1));
            QCOMPARE(read[0].text, std::string("Over here!"));
            QCOMPARE(read[0].colour, std::string("#ffff00"));
            QVERIFY(read[0].italic);
        }
        QVERIFY(captionsToTtml({c}, fps).find("tts:color=\"#ffff00\"") != std::string::npos);
        QVERIFY(captionsToAss({c}, fps, {}, 1920, 1080).find("{\\i1\\1c&H00FFFF&}Over here!") != std::string::npos);

        // The dialogue from a transcript: a new caption where the speaker changes, with who says it.
        MediaItem m;
        m.id = p.newId();
        m.kind = MediaKind::Audio;
        m.hasAudio = true;
        m.duration = 10;
        m.name = "two.wav";
        auto t = std::make_shared<Transcript>();
        TranscriptSegment a, b;
        a.speaker = 0, b.speaker = 1;
        a.words = {{1.0, 1.4, "Hello", 1}, {1.4, 1.8, "there", 1}};
        b.words = {{1.9, 2.3, "Hi.", 1}};
        t->segments = {a, b};
        t->speakerNames = {"Anna", "Bob"};
        m.transcript = t;
        p.media.push_back(m);
        Clip clip;
        clip.id = p.newId();
        clip.mediaId = m.id;
        clip.start = 0;
        clip.duration = FrameTime(10 * s.fpsValue());
        s.audioTracks.at(0).clips.push_back(clip);
        const std::vector<SdhLine> said = sdhDialogue(p, s);
        QCOMPARE(said.size(), size_t(2));
        QCOMPARE(said[0].caption.text, std::string("Hello there"));
        QCOMPARE(said[0].speaker, std::string("Anna"));
        QCOMPARE(said[1].caption.text, std::string("Hi."));
        QCOMPARE(said[1].speaker, std::string("Bob"));
        QVERIFY(said[0].caption.end <= said[1].caption.start);
    }

    void renderAndReplaceBookkeeping() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        Clip c;
        c.id = p.newId();
        c.mediaId = 41;
        c.start = 100;
        c.duration = 50;
        c.sourceIn = 20;
        c.speed = 2;
        c.effects.push_back(makeEffect(p, "limiter"));
        s.audioTracks[0].clips.push_back(c);
        QVERIFY(edit::replaceWithRender(s, c.id, 77).ok);
        Clip* r = edit::clipById(s, c.id);
        QCOMPARE(r->mediaId, Id(77));
        QCOMPARE(r->sourceIn, 0.0);
        QCOMPARE(r->speed, 1.0);
        QVERIFY(r->effects.empty());
        QVERIFY(!r->unrendered.empty());
        // Saved with the project.
        Project q;
        QVERIFY(projectFromJson(projectToJson(p), q));
        QCOMPARE(q.active()->audioTracks[0].clips[0].unrendered, r->unrendered);
        // Trim 10 frames off the head of the rendered clip, then restore: the
        // original source moves on by 10 frames at its speed of 2.
        r->start += 10;
        r->duration -= 10;
        r->sourceIn = 10;
        QVERIFY(edit::restoreUnrendered(s, c.id).ok);
        r = edit::clipById(s, c.id);
        QCOMPARE(r->mediaId, Id(41));
        QCOMPARE(r->sourceIn, 40.0);
        QCOMPARE(r->speed, 2.0);
        QCOMPARE(r->effects.size(), size_t(1));
        QVERIFY(r->unrendered.empty());
        QVERIFY(!edit::restoreUnrendered(s, c.id).ok);
        // Reversed clips count trims from the other end of the source.
        r->reverse = true;
        QVERIFY(edit::replaceWithRender(s, c.id, 78).ok);
        r = edit::clipById(s, c.id);
        r->duration -= 5;  // trim 5 frames off the tail
        QVERIFY(edit::restoreUnrendered(s, c.id).ok);
        r = edit::clipById(s, c.id);
        QCOMPARE(r->sourceIn, 40.0 + 5 * 2);
        QVERIFY(r->reverse);
    }

    void retakes() {
        // Words at 0.4 s each, from `at`.
        auto say = [](const char* text, double at = 0) {
            std::vector<TranscriptWord> out;
            for (const QString& w : QString(text).split(' ', Qt::SkipEmptyParts)) {
                out.push_back({at, at + 0.35, w.toStdString(), 1});
                at += 0.4;
            }
            return out;
        };
        // Broken off with a filler, then said again: the first attempt goes, up to where the kept take starts.
        std::vector<std::pair<size_t, size_t>> takes;
        auto w = say("So today we're going to, um, so today we're going to talk about the budget.");
        auto r = retakeRanges(w, 25, 3, 30, &takes);
        QCOMPARE(takes.size(), size_t(1));
        QCOMPARE(takes[0], (std::pair<size_t, size_t>{0, 6}));
        QCOMPARE(r.size(), size_t(1));
        QCOMPARE(r[0], (FrameRange{0, FrameTime(std::llround(6 * 0.4 * 25))}));
        // Three attempts: only the last stays.
        takes.clear();
        w = say("The plan is the plan is, sorry, the plan is simple.");
        r = retakeRanges(w, 25, 3, 30, &takes);
        QCOMPARE(r.size(), size_t(1));
        QCOMPARE(r[0].first, FrameTime(0));
        QCOMPARE(r[0].second, FrameTime(std::llround(7 * 0.4 * 25)));  // "the" of the third "the plan is"
        // A finished sentence said again for effect is kept, as is a repeat of little words.
        QVERIFY(retakeRanges(say("We need to act. We need to act now."), 25).empty());
        QVERIFY(retakeRanges(say("it is in it is in the box"), 25).empty());
        // Too far apart to be a retake.
        std::vector<TranscriptWord> far = say("today we're going to");
        for (int i = 0; i < 40; ++i) far.push_back({far.back().end + 0.05, far.back().end + 0.4, "word" + std::to_string(i), 1});
        const auto again = say("today we're going to", far.back().end + 0.1);
        far.insert(far.end(), again.begin(), again.end());
        QVERIFY(retakeRanges(far, 25).empty());
    }

    void cea608Schedule() {
        // Two captions close together at 30 fps: the second loads while the first is up, and the first still comes off
        // on time (the erase goes in between the second's pairs, not between a control code's two copies).
        const std::vector<Caption> caps = {{30, 75, "Hello there", {}}, {90, 150, "A second caption\non two rows", {}}};
        const std::vector<Cc608Pair> sched = captionsTo608(caps, {30, 1});
        QVERIFY(!sched.empty());
        std::vector<std::pair<double, uint16_t>> pairs;
        for (size_t i = 0; i < sched.size(); ++i) {
            if (i) QVERIFY(sched[i].frame > sched[i - 1].frame);  // one pair a frame
            pairs.push_back({double(sched[i].frame) * 1001.0 / 30000.0, sched[i].pair});
        }
        const uint16_t erase = 0x942c;  // 14 2c with parity
        auto control = [](uint16_t p) { return ((p >> 8) & 0x70) == 0x10; };
        int erases = 0;
        for (size_t i = 1; i + 2 < sched.size(); ++i)
            if (sched[i].pair == erase && sched[i - 1].pair != erase) {
                ++erases;
                QCOMPARE(sched[i + 1].pair, erase);  // sent twice
                // Not between a control code's first copy and its second.
                const bool firstCopyBefore = control(sched[i - 1].pair) && (i < 2 || sched[i - 2].pair != sched[i - 1].pair);
                QVERIFY(!(firstCopyBefore && sched[i + 2].pair == sched[i - 1].pair));
            }
        QVERIFY(erases >= 1);  // the first caption's erase, among the second's pairs
        std::vector<Caption> back;
        QVERIFY(captionsFrom608(pairs, {30, 1}, back));
        QCOMPARE(back.size(), size_t(2));
        QCOMPARE(back[0].text, caps[0].text);
        QCOMPARE(back[1].text, caps[1].text);
        for (size_t i = 0; i < 2; ++i) {
            QVERIFY2(std::llabs(back[i].start - caps[i].start) <= 2, qPrintable(QString::number(back[i].start)));
            QVERIFY2(std::llabs(back[i].end - caps[i].end) <= 2, qPrintable(QString::number(back[i].end)));
        }
        // The same through an SCC file.
        std::vector<Caption> scc;
        QVERIFY(parseScc(captionsToScc(caps, {30, 1}), {30, 1}, scc));
        QCOMPARE(scc.size(), size_t(2));
        QVERIFY(std::llabs(scc[0].end - 75) <= 2);
        // A caption that ends after the next begins is replaced by it, not erased.
        const std::vector<Caption> overlapping = {{30, 120, "First", {}}, {90, 150, "Second", {}}};
        std::vector<std::pair<double, uint16_t>> op;
        for (const Cc608Pair& c : captionsTo608(overlapping, {30, 1})) op.push_back({double(c.frame) * 1001.0 / 30000.0, c.pair});
        QVERIFY(captionsFrom608(op, {30, 1}, back));
        QCOMPARE(back.size(), size_t(2));
        QVERIFY(std::llabs(back[1].start - 90) <= 2);
        QVERIFY(std::llabs(back[1].end - 150) <= 2);
        QVERIFY(!captionsFrom608({}, {30, 1}, back));
    }

    void cea708Service() {
        // Three captions at 29.97: one placed top left, accents (Latin-1) and curly quotes (G2), back to back with the
        // next, then a gap. Every frame carries A/53's 20 entries; read back from the 708 entries alone.
        const Rational fps{30000, 1001};
        std::vector<Caption> caps = {{30, 75, "Caf\xc3\xa9 au lait", {}},
                                     {75, 150, "\xe2\x80\x9cQuoted\xe2\x80\x9d words\non two rows", {}},
                                     {200, 260, "Up here \xe2\x99\xaa", {}}};
        caps[2].vertical = kCaptionTop;
        caps[2].align = kCaptionLeft;
        const int64_t frames = 300;
        const auto data = captionCcData(caps, fps, frames, true, true);
        QCOMPARE(data.size(), size_t(frames));
        std::vector<std::pair<double, CcTriplet>> entries;
        int packets = 0;
        for (int64_t f = 0; f < frames; ++f) {
            QCOMPARE(int(data[size_t(f)].size()), 20);
            QCOMPARE(int(data[size_t(f)].size()), ccCountForRate(fps.toDouble()));
            for (const CcTriplet& t : data[size_t(f)]) {
                QVERIFY((t[0] & 0xF8) == 0xF8);  // marker bits
                if ((t[0] & 0x03) == 3) ++packets;
                entries.push_back({double(f) / fps.toDouble(), t});
            }
        }
        QVERIFY(packets >= 6);
        std::vector<Caption> back;
        std::string err;
        QVERIFY2(captionsFrom708(entries, fps, back, &err), err.c_str());
        QCOMPARE(back.size(), size_t(3));
        for (size_t i = 0; i < 3; ++i) {
            QCOMPARE(back[i].text, caps[i].text);
            QVERIFY2(std::llabs(back[i].start - caps[i].start) <= 1, qPrintable(QString::number(back[i].start)));
            QVERIFY2(std::llabs(back[i].end - caps[i].end) <= 1, qPrintable(QString::number(back[i].end)));
        }
        QCOMPARE(back[0].vertical, int(kCaptionBottom));
        QCOMPARE(back[0].align, int(kCaptionCentre));
        QCOMPARE(back[2].vertical, int(kCaptionTop));
        QCOMPARE(back[2].align, int(kCaptionLeft));
        // Without 708: just the 608 pairs, field 1's and field 2's nulls, at most one of each a frame.
        const auto only608 = captionCcData(caps, fps, frames, true, false);
        for (const auto& f : only608) QVERIFY(f.size() <= 2 && (f.empty() || (f[0][0] == 0xFC && f[1] == CcTriplet{0xFD, 0x80, 0x80})));
        // Read at another rate; no entries, nothing found.
        QVERIFY(captionsFrom708(entries, {25, 1}, back));
        QVERIFY(!captionsFrom708({}, fps, back, &err));
        QCOMPARE(ccCountForRate(25), 24);
        QCOMPARE(ccCountForRate(60000.0 / 1001), 10);

        // MCC: written and read back (its 708 service), through the caption formats too.
        const std::string mcc = captionsToMcc(caps, fps);
        QVERIFY(mcc.rfind("File Format=MacCaption_MCC V1.0", 0) == 0);
        QVERIFY(mcc.find("Time Code Rate=30DF") != std::string::npos);
        QVERIFY(mcc.find("00:00:01;00\tT") != std::string::npos);  // drop-frame timecode, then DID and SDID
        std::vector<Caption> fromMcc;
        QVERIFY2(parseSubtitles(mcc, fps, fromMcc, &err), err.c_str());
        QCOMPARE(fromMcc.size(), size_t(3));
        QCOMPARE(fromMcc[1].text, caps[1].text);
        QVERIFY(std::llabs(fromMcc[1].start - 75) <= 1 && std::llabs(fromMcc[2].end - 260) <= 1);
        QCOMPARE(fromMcc[2].vertical, int(kCaptionTop));
        // At 25 fps, the rate MCC names is 25; captions keep their frames.
        const std::vector<Caption> pal = {{25, 75, "Bonjour", {}}};
        const std::string mcc25 = captionsToMcc(pal, {25, 1});
        QVERIFY(mcc25.find("Time Code Rate=25") != std::string::npos);
        QVERIFY(parseMcc(mcc25, {25, 1}, fromMcc));
        QVERIFY(fromMcc.size() == 1 && fromMcc[0].text == "Bonjour" && std::llabs(fromMcc[0].start - 25) <= 1);
        // A 608-only MCC (as some tools write): its line-21 pairs are read.
        std::string only608Mcc = "File Format=MacCaption_MCC V1.0\n\nTime Code Rate=30DF\n\n";
        {
            const auto cc = captionCcData(pal, {30000, 1001}, 120, true, false);
            for (size_t f = 0; f < cc.size(); ++f) {
                std::string hex = "T" + QStringLiteral("%1").arg(9 + 3 * int(cc[f].size()) + 4, 2, 16, QChar('0')).toUpper().toStdString() +
                                  "S" + QStringLiteral("%1").arg(9 + 3 * int(cc[f].size()) + 4, 2, 16, QChar('0')).toUpper().toStdString() + "4F43";
                hex += "0000";
                hex += "72" + QStringLiteral("%1").arg(0xE0 | int(cc[f].size()), 2, 16, QChar('0')).toUpper().toStdString();
                for (const CcTriplet& t : cc[f])
                    for (uint8_t b : t) hex += QStringLiteral("%1").arg(b, 2, 16, QChar('0')).toUpper().toStdString();
                hex += "7400000000";
                only608Mcc += formatTimecode(FrameTime(f), {30000, 1001}, true) + "\t" + hex + "\n";
            }
        }
        QVERIFY2(parseMcc(only608Mcc, {30000, 1001}, fromMcc, &err), err.c_str());
        QVERIFY(fromMcc.size() == 1 && fromMcc[0].text == "Bonjour");
        QVERIFY(!parseMcc("Scenarist_SCC V1.0\n", fps, fromMcc, &err));
        // A caption at frame 0, the same words twice back to back, a short one before a long one, a 60-character row.
        const std::vector<Caption> tight = {{0, 20, "First", {}},
                                            {20, 40, "Yes.", {}},
                                            {40, 43, "Oh!", {}},
                                            {43, 90, "A long caption on four rows\nthat fills its window\nfrom side to side\nall the way", {}},
                                            {90, 120, "Yes.", {}},
                                            {120, 160, "This single row runs on well past the forty-two columns a window has", {}}};
        std::vector<std::pair<double, CcTriplet>> te;
        const auto tightData = captionCcData(tight, fps, 200, true, true);
        for (size_t f = 0; f < tightData.size(); ++f)
            for (const CcTriplet& t : tightData[f]) te.push_back({double(f) / fps.toDouble(), t});
        bool painted = true;
        QVERIFY2(captionsFrom708(te, fps, back, &err, &painted), err.c_str());
        QVERIFY(!painted);
        QCOMPARE(back.size(), tight.size());
        for (size_t i = 0; i + 1 < tight.size(); ++i) {
            QCOMPARE(back[i].text, tight[i].text);
            // (the first is loaded and shown in its own first frame, which holds only so much: a frame late at most)
            QVERIFY2(back[i].start - tight[i].start <= (i == 0 ? 1 : 0) && back[i].start >= tight[i].start && back[i].end == tight[i].end,
                     qPrintable(QStringLiteral("%1: %2-%3").arg(i).arg(back[i].start).arg(back[i].end)));
        }
        QCOMPARE(back.back().text, wrapCaptionText(tight.back().text, 42, 4));  // wrapped, not cut
        // Roll-up written by another tool: a two-row window on screen, typed into, scrolling. Read as the text grows,
        // and said to be painted (so Auto reads such files' 608).
        {
            std::vector<uint8_t> svc{0x98, 0x38 /* visible */, 0x80 | 90, 50, (7 << 4) | 1, 31, 0x09};
            auto typed = [&](const std::string& t) { svc.insert(svc.end(), t.begin(), t.end()); };
            std::vector<std::vector<uint8_t>> packets;
            typed("ONE");
            packets.push_back(svc);
            packets.push_back({'\x0D'});
            std::vector<uint8_t> two{'T', 'W', 'O'};
            packets.push_back(two);
            packets.push_back({'\x0D', 'T', 'H', 'R', 'E', 'E'});
            std::vector<std::pair<double, CcTriplet>> rollup;
            int sq = 0;
            for (size_t k = 0; k < packets.size(); ++k) {
                std::vector<uint8_t> pk{0, uint8_t((1 << 5) | packets[k].size())};
                pk.insert(pk.end(), packets[k].begin(), packets[k].end());
                if (pk.size() % 2) pk.push_back(0);
                pk[0] = uint8_t(((sq++ & 3) << 6) | (pk.size() / 2));
                for (size_t i = 0; i < pk.size(); i += 2) rollup.push_back({double(k), {uint8_t(i ? 0xFE : 0xFF), pk[i], pk[i + 1]}});
            }
            QVERIFY(captionsFrom708(rollup, {30, 1}, back, &err, &painted));
            QVERIFY(painted);
            QVERIFY2(back.size() == 2, qPrintable(QString::number(back.size())));
            QCOMPARE(back[0].text, std::string("ONE\nTWO"));  // typed in, one caption
            QCOMPARE(back[1].text, std::string("TWO\nTHREE"));  // scrolled up past its two rows
            // Nightly 2 Dec: a backspace after a letter outside ASCII (G1's e acute, two bytes in UTF-8) takes the
            // whole letter back, not one byte of it: what is typed after it reads as UTF-8 should.
            packets = {{0x98, 0x38, 0x80 | 90, 50, (7 << 4) | 1, 31, 0x09, 'C', 'A', 'F', 0xE9}, {0x08, 'E'}};
            rollup.clear();
            for (size_t k = 0; k < packets.size(); ++k) {
                std::vector<uint8_t> pk{0, uint8_t((1 << 5) | packets[k].size())};
                pk.insert(pk.end(), packets[k].begin(), packets[k].end());
                if (pk.size() % 2) pk.push_back(0);
                pk[0] = uint8_t(((sq++ & 3) << 6) | (pk.size() / 2));
                for (size_t i = 0; i < pk.size(); i += 2) rollup.push_back({double(k), {uint8_t(i ? 0xFE : 0xFF), pk[i], pk[i + 1]}});
            }
            QVERIFY(captionsFrom708(rollup, {30, 1}, back, &err, &painted));
            QVERIFY(!back.empty());
            QCOMPARE(back.front().text, std::string("CAF\xc3\xa9"));
            QCOMPARE(back.back().text, std::string("CAFE"));
        }
        // 23.976 is written as "24" and read back on its own frames, with no drift an hour in.
        const std::vector<Caption> late = {{86400, 86460, "An hour in", {}}};
        QVERIFY(parseMcc(captionsToMcc(late, {24000, 1001}), {24000, 1001}, fromMcc));
        QVERIFY2(fromMcc.size() == 1 && std::llabs(fromMcc[0].start - 86400) <= 1, qPrintable(QString::number(fromMcc.empty() ? -1 : fromMcc[0].start)));
        // 59.94 drop frame needs MCC V2.0.
        QVERIFY(captionsToMcc(pal, {60000, 1001}).rfind("File Format=MacCaption_MCC V2.0", 0) == 0);
        // The caption export by extension.
        Project p = makeDefaultProject();
        CaptionTrack t;
        t.captions = caps;
        QVERIFY(captionFormatKnown(".mcc"));
        QCOMPARE(exportCaptions(t, *p.active(), ".mcc").substr(0, 26), std::string("File Format=MacCaption_MCC"));
    }

    void ccEveryServiceAndChannel() {
        // A feed's four caption languages: 708 service 1 and 608 channel 1 with the same pop-on captions, 708 service 2
        // and 608 channel 3 (field 2) with roll-up lines. Each is read on its own; built as shown, a roll-up line is
        // in no caption before it is typed, and the line above it stays up.
        const Rational fps{25, 1};
        const int64_t frames = 400;
        const std::vector<Caption> popOn = {{25, 75, "Pop one", {}}, {100, 150, "Pop two", {}}, {200, 250, "Pop three", {}}};
        const std::vector<testcc::Line> two = {{30, "Dos uno"}, {90, "Dos dos"}, {150, "Dos tres"}};
        const std::vector<testcc::Line> three = {{40, "Trois un"}, {100, "Trois deux"}, {160, "Trois trois"}};
        const auto data = testcc::fourLanguages(popOn, two, three, fps, frames);
        std::vector<std::pair<double, CcTriplet>> entries;
        for (int64_t f = 0; f < frames; ++f) {
            QVERIFY(data[size_t(f)].size() <= 31);
            for (const CcTriplet& t : data[size_t(f)]) entries.push_back({double(f) / 25, t});
        }
        const std::vector<CcCaptionStream> streams = captionStreamsFromCc(entries, fps, true);
        QStringList ids;
        for (const CcCaptionStream& c : streams) ids << QString::fromStdString(c.id);
        QCOMPARE(ids.join(','), QString("SERVICE1,SERVICE2,CC1,CC3"));
        QCOMPARE(streams[0].service708, 1);
        QCOMPARE(streams[3].channel608, 3);
        for (int k : {0, 2}) {
            QCOMPARE(streams[size_t(k)].captions.size(), popOn.size());
            for (size_t i = 0; i < popOn.size(); ++i) {
                QCOMPARE(streams[size_t(k)].captions[i].text, popOn[i].text);
                QVERIFY2(std::llabs(streams[size_t(k)].captions[i].start - popOn[i].start) <= 2, qPrintable(ids[k]));
            }
        }
        // Built line by line: a caption for each line as it begins, holding the line above it.
        auto check = [&](const CcCaptionStream& c, const std::vector<testcc::Line>& lines, int64_t slack) {
            QVERIFY2(c.captions.size() == lines.size(), qPrintable(QString::number(c.captions.size())));
            for (size_t i = 0; i < lines.size(); ++i) {
                const Caption& got = c.captions[i];
                const std::string want = i == 0 ? lines[0].text : lines[i - 1].text + "\n" + lines[i].text;
                QVERIFY2(got.text == want, qPrintable(QString("%1 caption %2: %3").arg(QString::fromStdString(c.id)).arg(i).arg(QString::fromStdString(got.text))));
                QVERIFY2(got.start >= lines[i].frame && got.start <= lines[i].frame + slack,
                         qPrintable(QString("%1 line %2 at %3").arg(QString::fromStdString(c.id)).arg(i).arg(got.start)));
                if (i + 1 < lines.size()) QVERIFY(got.end == c.captions[i + 1].start);
            }
        };
        check(streams[1], two, 1);
        check(streams[3], three, 12);  // (field 2's pairs come about one a frame, after the control codes)
        // Read as the text comes to be (files): the window's text in one caption from its first line, the second
        // line already in it.
        const std::vector<CcCaptionStream> whole = captionStreamsFromCc(entries, fps, false);
        QCOMPARE(whole.size(), size_t(4));
        QCOMPARE(whole[1].captions.front().text, std::string("Dos uno\nDos dos"));
        QVERIFY(whole[1].captions.front().start <= 31);
        // What files read is still service 1's pop-on captions.
        std::vector<Caption> files;
        QVERIFY(captionsFromCc(entries, fps, files));
        QCOMPARE(files.size(), popOn.size());
        QCOMPARE(files[1].text, popOn[1].text);
        // Channel 2 on field 1: its control codes with bit 3 set, read apart from channel 1.
        std::vector<std::pair<double, uint16_t>> pairs;
        int64_t k = 0;
        for (uint16_t w : {0x1c25, 0x1c25, 0x1c2d, 0x1c2d, 0x4869, 0x2121, 0x142c, 0x142c})
            pairs.push_back({double(k++) / 30, w});
        std::vector<Caption> ch2;
        QVERIFY(captionsFrom608(pairs, {30, 1}, ch2, nullptr, 2, true));
        QVERIFY(ch2.size() == 1 && ch2[0].text == "Hi!!");
        QVERIFY(!captionsFrom608(pairs, {30, 1}, ch2, nullptr, 1, true));
        // Every frame's caption data written to an MCC file as a recording keeps it (mccHeader, mccFrame), and read
        // back whole: the same entries, and the same four languages.
        std::string mcc = mccHeader(fps);
        for (int64_t f = 0; f < frames; ++f) mcc += mccFrame(data[size_t(f)], fps, f);
        std::vector<std::pair<double, CcTriplet>> back;
        QVERIFY(mccCcData(mcc, fps, back));
        QCOMPARE(back.size(), entries.size());
        for (size_t i = 0; i < back.size(); ++i) {
            QVERIFY(back[i].second == entries[i].second);
            QVERIFY(std::fabs(back[i].first - entries[i].first) < 0.5 / 25);
        }
        const std::vector<CcCaptionStream> again = captionStreamsFromCc(back, fps, true);
        QCOMPARE(again.size(), streams.size());
        for (size_t i = 0; i < again.size(); ++i) {
            QCOMPARE(again[i].id, streams[i].id);
            QCOMPARE(again[i].captions.size(), streams[i].captions.size());
            for (size_t j = 0; j < again[i].captions.size(); ++j) QCOMPARE(again[i].captions[j].text, streams[i].captions[j].text);
        }
    }

    void cc708RowKeptToItsColumns() {
        // Nightly 27 Nov: a 708 service that never ends its row (60,000 characters into a window of 32 columns, as a
        // broken or hostile live feed might send). The row stops at the window's last column, as a viewer would see
        // it, so each change to what is on screen stays small and the feed is read in one pass, not in a time that
        // grows with the square of the row.
        const Rational fps{30, 1};
        std::vector<std::pair<double, CcTriplet>> triplets;
        int sequence = 0;
        auto packet = [&](double at, const std::vector<uint8_t>& svc) {
            std::vector<uint8_t> pk{0, uint8_t((1 << 5) | svc.size())};
            pk.insert(pk.end(), svc.begin(), svc.end());
            if (pk.size() % 2) pk.push_back(0);
            pk[0] = uint8_t(((sequence++ & 3) << 6) | (pk.size() / 2));
            for (size_t i = 0; i < pk.size(); i += 2) triplets.push_back({at, {uint8_t(i ? 0xFE : 0xFF), pk[i], pk[i + 1]}});
        };
        // (a two-row window of 32 columns, shown at once; then 30 characters a packet, a packet a frame)
        packet(0, {0x98, 0x38, 0x80 | 90, 50, (7 << 4) | 1, 31, 0x09});
        std::string sent;
        for (int f = 1; sent.size() < 60000; ++f) {
            std::vector<uint8_t> svc;
            for (int k = 0; k < 30; ++k) svc.push_back(uint8_t('a' + (sent.size() + svc.size()) % 26));
            sent.append(svc.begin(), svc.end());
            packet(f / 30.0, svc);
        }
        std::vector<Caption> out;
        std::string error;
        QElapsedTimer t;
        t.start();
        QVERIFY2(captionsFrom708(triplets, fps, out, &error, nullptr, 1, true), error.c_str());
        qInfo("%zu characters read in %lld ms", sent.size(), (long long)t.elapsed());
        QVERIFY(!out.empty());
        QCOMPARE(out.back().text, sent.substr(0, 32));
        for (const Caption& c : out) QVERIFY2(c.text.size() <= 32, c.text.c_str());
    }

    void teletextSubtitlePages() {
        const Rational pal{25, 1};
        // A caption at frame 5: the page header (magazine 8 sent as 0, page 88, erase and subtitle flags), its row, and the
        // dummy header 8FF that ends the page; the frames before carry only the dummy, after a clear at the start.
        const std::vector<Caption> one = {{5, 20, "Hello \xC2\xA3" "5 #1", {}}};
        const auto fields = teletextSubtitleFields(one, pal, 30, 888);
        QCOMPARE(fields.size(), size_t(30));
        QCOMPARE(fields[0].size(), size_t(2));  // the clear, then the dummy
        QCOMPARE(fields[1].size(), size_t(1));
        const std::vector<TeletextPacket>& at5 = fields[5];
        QCOMPARE(at5.size(), size_t(3));
        const TeletextPacket& head = at5[0];
        QCOMPARE(int(head[0]), 0x15);  // magazine 0 (8), row 0
        QCOMPARE(int(head[1]), 0x15);
        QCOMPARE(int(head[2]), 0xD0);  // page units 8
        QCOMPARE(int(head[3]), 0xD0);  // page tens 8
        QCOMPARE(int(head[5]), 0xD0);  // C4 erase
        QCOMPARE(int(head[7]), 0xD0);  // C6 subtitle
        QCOMPARE(int(at5[2][2]), 0xEA);  // the dummy's page units F
        // Row 22 (magazine 0, row bits 0 then 11), every display byte with odd parity, boxed double height.
        const TeletextPacket& row = at5[1];
        QCOMPARE(int(row[0]), 0x15);
        QCOMPARE(int(row[1]), 0x9B);  // the row's high bits, 11
        for (size_t i = 2; i < 42; ++i) {
            int ones = 0;
            for (int b = 0; b < 8; ++b) ones += (row[i] >> b) & 1;
            QVERIFY(ones & 1);
        }
        std::string cells;
        for (size_t i = 2; i < 42; ++i) cells += char(row[i] & 0x7F);
        QVERIFY(cells.find("\x07\x0D\x0B\x0BHello #5 _1\x0A\x0A") != std::string::npos);  // (£ is 23h, # is 5Fh in the English set)

        // The OP-47 subtitling distribution packet: identifier, length, format, descriptors, 45 bytes a packet, footer,
        // a checksum that makes the bytes add up to 0; read back.
        const std::vector<uint8_t> sdp = op47Sdp(at5, 7);
        QCOMPARE(sdp.size(), size_t(4 + 5 + 3 * 45 + 4));
        QCOMPARE(int(sdp[0]), 0x51);
        QCOMPARE(int(sdp[1]), 0x15);
        QCOMPARE(int(sdp[2]), int(sdp.size()));
        QCOMPARE(int(sdp[3]), 0x02);
        QCOMPARE(int(sdp[4]), 0x80 | 19);
        QCOMPARE(int(sdp[6]), 0x80 | 21);
        QCOMPARE(int(sdp[7]), 0);
        QCOMPARE(int(sdp[9]), 0x55);
        QCOMPARE(int(sdp[11]), 0x27);
        QCOMPARE(int(sdp[sdp.size() - 4]), 0x74);
        QCOMPARE(int(sdp[sdp.size() - 2]), 7);
        unsigned sum = 0;
        for (uint8_t v : sdp) sum += v;
        QCOMPARE(sum & 0xFF, 0u);
        std::vector<TeletextPacket> back;
        QVERIFY(parseOp47Sdp(sdp.data(), sdp.size(), back));
        QVERIFY(back == at5);
        std::vector<uint8_t> bad = sdp;
        bad[20] ^= 1;
        back.clear();
        QVERIFY(!parseOp47Sdp(bad.data(), bad.size(), back));
        QCOMPARE(int(op47Sdp(at5, 1, false)[4]), 19);  // the second field

        // Decoded again: the caption, on its frames.
        std::vector<Caption> out;
        QVERIFY(teletextSubtitles(fields, pal, 888, out));
        QCOMPARE(out.size(), size_t(1));
        QCOMPARE(out[0].start, FrameTime(5));
        QCOMPARE(out[0].end, FrameTime(20));
        QCOMPARE(out[0].text, std::string("Hello \xC2\xA3" "5 #1"));
        QVERIFY(!teletextSubtitles(fields, pal, 801, out));  // no such page

        // Interlaced, two captions back to back (the second at the top, four rows: five packets, the dummy a field later),
        // and a long line wrapped.
        std::vector<Caption> two = {{4, 10, "First", {}}, {10, 16, "One\nTwo\nThree\nFour", {}},
                                    {20, 30, "A rather long subtitle line that has to wrap onto two rows", {}}};
        two[1].vertical = kCaptionTop;
        two[1].align = kCaptionLeft;
        const auto both = teletextSubtitleFields(two, pal, 32, 801, true);
        QCOMPARE(both.size(), size_t(64));
        QCOMPARE(both[20].size(), size_t(5));
        QCOMPARE(both[21].size(), size_t(1));
        out.clear();
        QVERIFY(teletextSubtitles(both, pal, 801, out, true));
        QCOMPARE(out.size(), size_t(3));
        QCOMPARE(out[0].end, FrameTime(10));
        QCOMPARE(out[1].start, FrameTime(10));
        QCOMPARE(out[1].text, std::string("One\nTwo\nThree\nFour"));
        QCOMPARE(out[1].vertical, int(kCaptionTop));
        QCOMPARE(out[1].align, int(kCaptionLeft));
        QCOMPARE(out[0].vertical, int(kCaptionBottom));
        QCOMPARE(out[2].text, std::string("A rather long subtitle line that\nhas to wrap onto two rows"));
        QCOMPARE(out[2].end, FrameTime(30));

        // Progressive, a four-row caption a frame long (its page ends a frame later) and one in the middle: each on
        // its own frames, where it was placed.
        std::vector<Caption> short4 = {{6, 7, "One\nTwo\nThree\nFour", {}}, {12, 18, "Halfway", {}}};
        short4[1].vertical = kCaptionMiddle;
        out.clear();
        QVERIFY(teletextSubtitles(teletextSubtitleFields(short4, pal, 24, 888), pal, 888, out));
        QCOMPARE(out.size(), size_t(2));
        QCOMPARE(out[0].start, FrameTime(6));
        QCOMPARE(out[0].end, FrameTime(7));
        QCOMPARE(out[0].vertical, int(kCaptionBottom));
        QCOMPARE(out[1].start, FrameTime(12));
        QCOMPARE(out[1].end, FrameTime(18));
        QCOMPARE(out[1].vertical, int(kCaptionMiddle));

        // The English set: accents folded, its own characters kept.
        QCOMPARE(teletextText("caf\xC3\xA9 \xE2\x80\x9Cok\xE2\x80\x9D"), std::string("cafe \"ok\""));
        QCOMPARE(teletextToUtf8(teletextText("\xC2\xA3 \xC2\xBD # \xE2\x80\x94")), std::string("\xC2\xA3 \xC2\xBD # \xE2\x80\x94"));

        // A caption distribution packet for the same cc_data, and back.
        const auto cc = captionCcData(one, pal, 30, true, true);
        const std::vector<uint8_t> cdp = captionCdp(cc[5], pal, 5);
        QCOMPARE(int(cdp[0]), 0x96);
        QCOMPARE(int(cdp[3]) >> 4, 3);  // 25 frames a second
        std::vector<CcTriplet> ccBack;
        QVERIFY(parseCdp(cdp.data(), cdp.size(), ccBack));
        QVERIFY(ccBack == cc[5]);
        std::vector<uint8_t> broken = cdp;
        broken[12] ^= 0x10;
        ccBack.clear();
        QVERIFY(!parseCdp(broken.data(), broken.size(), ccBack));
    }

    void suggestingChapters() {
        // Three talks of ten sentences each (cooking, football, astronomy), a word every 0.4 s and 0.6 s between sentences.
        const std::vector<std::vector<std::string>> talks = {
            {"Today we start in the kitchen with a simple pasta dish.", "Boil the pasta in plenty of salted water for ten minutes.",
             "Meanwhile chop the garlic and warm the olive oil in a pan.", "Add the tomatoes to the garlic and let the sauce simmer.",
             "A tomato sauce needs patience and fresh garlic.", "Stir the sauce now and then so the tomatoes break down.",
             "Drain the pasta but keep a cup of the cooking water.", "Toss the pasta through the sauce with a splash of that water.",
             "Finish the pasta with basil, olive oil and grated cheese.", "That is the whole recipe for a quick tomato pasta sauce."},
            {"Now to the football match on Saturday afternoon.", "The team started slowly and the coach looked worried.",
             "Their striker missed two chances in the opening half.", "Our defence held firm until the goalkeeper made a mistake.",
             "The goal came from a corner just before half time.", "In the second half the coach changed the formation.",
             "The new striker scored a brilliant goal from outside the box.", "The team pressed high and the defence stayed compact.",
             "A late goal from the captain won the match for us.", "The coach praised the whole team after the match."},
            {"Finally a word about astronomy and the night sky.", "This month the planets line up just after sunset.",
             "Through a small telescope you can see the moons of Jupiter.", "Saturn and its rings look stunning in any telescope.",
             "Away from city lights the galaxy stretches across the sky.", "The moon will be dark on Friday so the stars stand out.",
             "Point the telescope at Orion to find a glowing nebula.", "The planets drift slowly against the background stars.",
             "Patience at the telescope is rewarded on a clear night.", "Keep looking up and enjoy the stars and planets this month."}};
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        s.fps = {25, 1};
        MediaItem m;
        m.id = p.newId();
        m.kind = MediaKind::Video;
        m.hasVideo = m.hasAudio = true;
        auto t = std::make_shared<Transcript>();
        double at = 0.5;
        std::vector<double> joins;  // where each talk after the first begins
        for (const auto& talk : talks) {
            if (at > 1) joins.push_back(at);
            for (const std::string& sentence : talk) {
                TranscriptSegment seg;
                for (const QString& w : QString::fromStdString(sentence).split(' ')) {
                    seg.words.push_back({at, at + 0.3, w.toStdString(), 1});
                    at += 0.4;
                }
                at += 0.6;
                t->segments.push_back(seg);
            }
        }
        m.duration = at + 1;
        m.transcript = t;
        p.media.push_back(m);
        QVERIFY(edit::placeMedia(p, s, m.id, 0, 0, -1, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false).ok);
        std::string err;
        const std::vector<SuggestedChapter> ch = suggestChapters(p, s, {}, &err);
        QVERIFY2(ch.size() == 3, qPrintable(QString::fromStdString(err) + QString::number(ch.size())));
        for (const SuggestedChapter& c : ch) qInfo("chapter at %.1f s: %s (%.2f)", c.start / 25.0, c.title.c_str(), c.depth);
        QCOMPARE(ch[0].start, FrameTime(0));
        // Each break within a sentence (about 4.6 s) of where the talk changed, and just before a word.
        for (size_t i = 0; i < joins.size(); ++i) QVERIFY2(std::fabs(ch[i + 1].start / 25.0 - joins[i]) < 4.6, qPrintable(QString::number(ch[i + 1].start / 25.0)));
        // Titled with what each talks about.
        auto titled = [&](size_t i, const QStringList& topic) {
            const QString title = QString::fromStdString(ch[i].title).toLower();
            return std::any_of(topic.begin(), topic.end(), [&](const QString& w) { return title.contains(w); });
        };
        QVERIFY2(titled(0, {"pasta", "sauce", "tomato", "garlic"}), ch[0].title.c_str());
        QVERIFY2(titled(1, {"match", "goal", "team", "coach", "striker", "defence", "football"}), ch[1].title.c_str());
        QVERIFY2(titled(2, {"telescope", "planet", "star", "sky", "galaxy", "moon", "astronomy"}), ch[2].title.c_str());
        QVERIFY(QString::fromStdString(ch[0].title).front().isUpper());
        // Written as chapter markers, replacing the chapter markers there were and keeping the others; YouTube's list is valid.
        edit::addMarker(s, Marker{100, 0, "Old chapter", {}, 0, true});
        edit::addMarker(s, Marker{120, 0, "Note", {}, 0, false});
        QVERIFY(edit::addSuggestedChapters(s, ch).ok);
        QCOMPARE(s.markers.size(), size_t(4));
        QVERIFY(std::none_of(s.markers.begin(), s.markers.end(), [](const Marker& mk) { return mk.name == "Old chapter"; }));
        QVERIFY(std::any_of(s.markers.begin(), s.markers.end(), [](const Marker& mk) { return mk.name == "Note" && !mk.chapter; }));
        std::string warning;
        const std::string list = youtubeChapters(s, 0, -1, &warning);
        QVERIFY2(warning.empty(), warning.c_str());
        QVERIFY(QString::fromStdString(list).startsWith("0:00 " + QString::fromStdString(ch[0].title)));
        // The shortest chapter holds: no chapter under a minute (or none, when no break leaves a minute either side).
        ChapterOptions longer;
        longer.minSeconds = 60;
        const std::vector<SuggestedChapter> few = suggestChapters(p, s, longer, &err);
        const double total = s.duration() / 25.0;
        for (size_t i = 0; i < few.size(); ++i) {
            const double end = i + 1 < few.size() ? few[i + 1].start / 25.0 : total;
            QVERIFY(end - few[i].start / 25.0 >= 60);
        }
        ChapterOptions two;
        two.maxChapters = 2;
        QCOMPARE(suggestChapters(p, s, two, &err).size(), size_t(2));
        // One subject throughout, or too little said.
        Project q = makeDefaultProject();
        Sequence& qs = *q.active();
        MediaItem one = m;
        auto same = std::make_shared<Transcript>();
        at = 0.5;
        for (int i = 0; i < 30; ++i) {
            TranscriptSegment seg;
            for (const char* w : {"We", "cook", "the", "pasta", "sauce", "with", "garlic", "and", "tomatoes", "again."}) {
                seg.words.push_back({at, at + 0.3, w, 1});
                at += 0.4;
            }
            at += 0.6;
            same->segments.push_back(seg);
        }
        one.transcript = same;
        q.media.push_back(one);
        QVERIFY(edit::placeMedia(q, qs, one.id, 0, 0, -1, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false).ok);
        QVERIFY(suggestChapters(q, qs, {}, &err).empty());
        QVERIFY2(QString::fromStdString(err).contains("one subject"), err.c_str());
        Project empty = makeDefaultProject();
        QVERIFY(suggestChapters(empty, *empty.active(), {}, &err).empty());
        QVERIFY(QString::fromStdString(err).contains("transcribed"));
    }

    void editingByTranscript() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        s.fps = {25, 1};
        MediaItem m;
        m.id = p.newId();
        m.kind = MediaKind::Video;
        m.hasVideo = m.hasAudio = true;
        m.duration = 20;
        auto t = std::make_shared<Transcript>();
        TranscriptSegment seg;
        // "Hello um world" then a 2.4 s pause, then "again".
        seg.words = {{1.0, 1.4, "Hello", 1}, {1.5, 1.8, "um,", 1}, {1.9, 2.3, "world.", 1}, {4.7, 5.1, "Again", 1}};
        t->segments.push_back(seg);
        m.transcript = t;
        p.media.push_back(m);
        QVERIFY(edit::placeMedia(p, s, m.id, 0, 0, 10 * 25, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false).ok);
        QCOMPARE(s.duration(), FrameTime(250));

        // Linked video and audio copies give each word once.
        auto words = sequenceTranscriptWords(p, s);
        QCOMPARE(words.size(), size_t(4));
        QCOMPARE(QString::fromStdString(words[1].text), QString("um,"));

        QVERIFY(isFillerWord("Um,"));
        QVERIFY(isFillerWord("uh"));
        QVERIFY(!isFillerWord("umbrella"));
        auto fillers = fillerWordRanges(words, 25);
        QCOMPARE(fillers.size(), size_t(1));
        QCOMPARE(fillers[0], FrameRange(38, 48));  // 1.5 s to the next word at 1.9 s

        auto pauses = pauseRanges(words, 25, 1.0, 0.4);
        QCOMPARE(pauses.size(), size_t(1));
        QCOMPARE(pauses[0], FrameRange(63, 112));  // 2.3 + 0.2 s .. 4.7 - 0.2 s, whole frames inside

        QCOMPARE(mergeRanges({{10, 20}, {5, 12}, {30, 30}, {20, 25}}), (std::vector<FrameRange>{{5, 25}}));

        // Captions follow the ripple: inside goes, across shortens, later moves up.
        CaptionTrack ct;
        ct.id = p.newId();
        ct.captions = {{20, 30, "before"}, {40, 45, "inside"}, {35, 60, "x"}, {120, 140, "after"}};
        normalizeCaptions(ct.captions);  // "inside" is cut short by the overlap rules: {20,30} {35,40} {40,45} {120,140}
        s.captionTracks.push_back(ct);
        // With Smooth Cuts, each join in the picture gets one (and the sound none).
        Project smooth = p;
        QVERIFY(rippleDeleteRanges(smooth, *smooth.active(), {pauses[0], fillers[0]}, 5).ok);
        const Track& sv = smooth.active()->videoTracks[0];
        QCOMPARE(sv.transitions.size(), size_t(2));
        QVERIFY(smooth.active()->audioTracks[0].transitions.empty());
        for (const Transition& tr : sv.transitions) {
            QCOMPARE(tr.type, std::string("smooth_cut"));
            QCOMPARE(tr.duration, FrameTime(5));
            const Clip* a = edit::clipById(*smooth.active(), tr.clipA);
            const Clip* b = edit::clipById(*smooth.active(), tr.clipB);
            QVERIFY(a && b && a->end() == b->start);
            QVERIFY(a->end() == 38 || a->end() == 63 - 10);  // the filler's place, then the pause's less the filler
        }
        auto r = rippleDeleteRanges(p, s, {pauses[0], fillers[0]});
        QVERIFY(r.ok);
        QVERIFY(s.videoTracks[0].transitions.empty());
        QCOMPARE(r.applied, FrameTime(59));
        QCOMPARE(s.duration(), FrameTime(191));
        // Both tracks were cut the same way.
        QCOMPARE(s.videoTracks[0].clips.size(), size_t(3));
        QCOMPARE(s.audioTracks[0].clips.size(), size_t(3));
        const auto& caps = s.captionTracks[0].captions;
        QCOMPARE(caps.front(), (Caption{20, 30, "before"}));
        QCOMPARE(caps.back(), (Caption{61, 81, "after"}));  // 120 - 59
        // The word after the pause now starts 59 frames earlier.
        words = sequenceTranscriptWords(p, s);
        QCOMPARE(words.size(), size_t(3));  // the filler is gone
        QVERIFY(std::fabs(words.back().start - (4.7 - 59 / 25.0)) < 0.05);
        QVERIFY(!rippleDeleteRanges(p, s, {}).ok);
    }

    void captionsFromReadText() {
        QCOMPARE(readingSimilarity("Hello there", "hello, there!"), 1.0);
        QVERIFY(readingSimilarity("Hello there", "He1lo there") > 0.85);
        QCOMPARE(readingSimilarity("", ""), 1.0);
        QCOMPARE(readingSimilarity("abc", ""), 0.0);
        QVERIFY(readingSimilarity("The first line", "Something else entirely") < 0.5);
        // Four readings a second: a line held, misread once, a gap, two lines on two rows, a flash too short to keep.
        std::vector<std::pair<double, std::string>> r;
        auto at = [&](double from, double to, const std::string& text) {
            for (double t = from; t < to - 1e-9; t += 0.25) r.push_back({t, text});
        };
        at(0, 1.0, "The first line");
        r.push_back({1.0, "The flrst line"});
        at(1.25, 2.0, "The first line");
        at(2.0, 3.0, "");
        at(3.0, 4.5, "Two rows of text\nhere at once");
        at(4.5, 4.75, "Blip");
        at(4.75, 5.0, "");
        const auto caps = captionsFromReadings(r, 0.25, Rational{25, 1});
        QCOMPARE(caps.size(), size_t(2));
        QCOMPARE(caps[0].text, std::string("The first line"));
        QCOMPARE(caps[0].start, FrameTime(0));
        QCOMPARE(caps[0].end, FrameTime(50));
        QCOMPARE(caps[1].text, std::string("Two rows of text\nhere at once"));
        QCOMPARE(caps[1].start, FrameTime(75));
        QCOMPARE(caps[1].end, FrameTime(113));  // 4.5 s at 25 fps, rounded up
        // The last reading runs to one step past it.
        const auto tail = captionsFromReadings({{0, "End"}, {0.5, "End"}}, 0.5, Rational{25, 1});
        QCOMPARE(tail.size(), size_t(1));
        QCOMPARE(tail[0].end, FrameTime(25));
        // Slates written on a board.
        auto board = slateFromText("ROLL A004\nSCENE\n14B\nTAKE\n2");
        QVERIFY(board);
        QCOMPARE(board->scene, std::string("14"));
        QCOMPARE(board->shot, std::string("B"));
        QCOMPARE(board->take, std::string("2"));
        board = slateFromText("SCENE 12 TAKE 3");
        QVERIFY(board && board->scene == "12" && board->take == "3");
        QVERIFY(!slateFromText("Hello there, how are you today?"));
        QVERIFY(!slateFromText(""));
    }

    void spokenPassagesAndRanking() {
        // Three sentences of 5, 12 and 3 words, then a 40-word ramble.
        Transcript t;
        TranscriptSegment seg;
        double at = 0;
        auto say = [&](const std::string& sentence) {
            const QStringList w = QString::fromStdString(sentence).split(' ');
            for (const QString& x : w) {
                seg.words.push_back({at, at + 0.2, x.toStdString(), 1});
                at += 0.25;
            }
        };
        say("We shot it in Iceland.");
        say("The light there lasts for hours and hours in the summer evenings.");
        say("Truly magical, honestly.");
        std::string ramble;
        for (int i = 0; i < 40; ++i) ramble += (i ? " " : "") + std::string(i == 39 ? "end." : "word");
        say(ramble);
        t.segments.push_back(seg);
        const std::vector<SpokenPassage> ps = spokenPassages(t, 15, 30);
        // Each sentence of four words or more alone, and windows of 15 words or more from each sentence start.
        auto has = [&](size_t first, size_t last) {
            return std::any_of(ps.begin(), ps.end(), [&](const SpokenPassage& p) { return p.firstWord == first && p.lastWord == last; });
        };
        QVERIFY(has(0, 4));    // "We shot it in Iceland."
        QVERIFY(has(0, 16));   // to the end of the second sentence (17 words)
        QVERIFY(has(5, 16));   // the second alone (12 words)
        QVERIFY(has(5, 19));   // with the third: 15 words
        QVERIFY(!has(17, 19));  // the three-word sentence is never alone
        QVERIFY(has(20, 49));  // the ramble, cut at 30 words
        for (const SpokenPassage& p : ps) {
            QVERIFY(p.lastWord - p.firstWord + 1 <= 30);
            QCOMPARE(p.start, seg.words[p.firstWord].start);
            QCOMPARE(p.end, seg.words[p.lastWord].end);
        }
        QCOMPARE(QString::fromStdString(ps.front().text), QString("We shot it in Iceland."));
        QVERIFY(spokenPassages(Transcript{}).empty());
        // Words in common: content words, stemmed.
        QCOMPARE(sharedWords("the budget for editing", "We edited it on a tight budget"), 1.0f);
        QCOMPARE(sharedWords("budget lighting", "the light was golden"), 0.5f);
        QCOMPARE(sharedWords("the and of", "anything"), 0.0f);
        // The best hits: overlapping ones of the same media thinned, other media kept, a floor and a limit.
        std::vector<SpokenHit> hits = {{1, 0, 10, "a", 0.5f}, {1, 2, 12, "b", 0.6f}, {2, 0, 10, "c", 0.4f},
                                       {1, 20, 30, "d", 0.3f}, {1, 40, 50, "e", 0.05f}};
        const auto best = bestSpokenHits(hits, 10, 0.12f);
        QCOMPARE(best.size(), size_t(3));
        QVERIFY(best[0].text == "b" && best[1].text == "c" && best[2].text == "d");
        QCOMPARE(bestSpokenHits(hits, 1).size(), size_t(1));
    }

    void shaderProgramLanguage() {
        // A program that inverts one input and mixes the other over it: its inputs and parameter as declared, and on a
        // 3 x 2 picture each pixel as worked out here.
        const std::string mixer = "// Invert a, mix b over it.\n"
                                  "uniform sampler2D a;\n"
                                  "uniform sampler2D b;\n"
                                  "uniform float mixAmount = 0.25; // range 0 1\n"
                                  "void main() {\n"
                                  "    vec4 x = texture(a, uv);\n"
                                  "    vec4 y = texelFetch(b, ivec2(pixel), 0);\n"
                                  "    vec4 inv = vec4(x.a - x.rgb, x.a);\n"
                                  "    fragColor = mix(inv, y, mixAmount);\n"
                                  "}\n";
        const auto c = shader::compile(mixer);
        QVERIFY2(c->ok, c->error.c_str());
        QVERIFY(shader::compile(mixer) == c);  // (kept by its text)
        QVERIFY(c->inputs == std::vector<std::string>({"a", "b"}));
        QCOMPARE(int(c->params.size()), 1);
        QVERIFY(c->params[0].name == "mixAmount" && c->params[0].type == (shader::Type{shader::Base::Float, 1}) && c->params[0].def[0] == 0.25);
        QVERIFY(c->params[0].ranged && c->params[0].min == 0 && c->params[0].max == 1);
        QVERIFY(c->glsl.find("uniform sampler2D montageIn1;") != std::string::npos && c->glsl.find("montageValues[16]") != std::string::npos);
        const int W = 3, H = 2;
        std::vector<float> pa(W * H * 4), pb(W * H * 4);
        for (size_t i = 0; i < pa.size(); ++i) pa[i] = float((i * 7) % 11) / 10.0f, pb[i] = float((i * 5) % 13) / 12.0f;
        auto runOn = [&](const shader::Compiled& prog, const std::vector<shader::Picture>& in, const std::vector<float>& values) {
            std::vector<float> out(W * H * 4, -1.0f);
            if (!shader::run(prog, in, values, W, H, 0, H, out.data())) out.clear();
            return out;
        };
        for (double t : {0.25, 0.75}) {
            const std::vector<float> got = runOn(*c, {{pa.data(), W, H}, {pb.data(), W, H}}, shader::valueBlock(*c, {{t}}, W, H, 0, 0));
            QCOMPARE(int(got.size()), W * H * 4);
            for (int i = 0; i < W * H; ++i)
                for (int k = 0; k < 4; ++k) {
                    const float x = k < 3 ? pa[i * 4 + 3] - pa[i * 4 + k] : pa[i * 4 + 3];
                    const float want = x * (1 - float(t)) + pb[i * 4 + k] * float(t);
                    QVERIFY2(std::fabs(got[i * 4 + k] - want) < 1e-6f, qPrintable(QString("%1 %2: %3 for %4").arg(i).arg(k).arg(got[i * 4 + k]).arg(want)));
                }
        }
        // One value from a small program on a 3 x 2 picture (its first pixel), with `a` and nothing linked as `b`.
        auto value = [&](const std::string& body, const std::string& head = {}) {
            const auto prog = shader::compile("uniform sampler2D a;\nuniform sampler2D b;\n" + head + "void main() {\n" + body + "\n}\n");
            if (!prog->ok) {
                qWarning("%s", prog->error.c_str());
                return std::vector<float>{};
            }
            std::vector<float> out = runOn(*prog, {{pa.data(), W, H}, {nullptr, W, H}}, shader::valueBlock(*prog, {}, W, H, 1.5, 36));
            out.resize(4);
            return out;
        };
        auto near = [](const std::vector<float>& got, std::vector<float> want) {
            if (got.size() != 4) return false;
            for (int k = 0; k < 4; ++k)
                if (std::fabs(got[k] - want[k]) > 1e-6f) return false;
            return true;
        };
        // Integer division by zero gives 0 (so a remainder by zero is the number divided); the rest as C's (toward zero).
        QVERIFY(near(value("int z = 0; fragColor = vec4(float(7 / z), float(7 % z), float(-7 / 2), float(-7 % 2));"), {0, 7, -3, -1}));
        // A loop stops after 1024 turns, and a pixel's loops after 65536 in all (each turn of either loop counted).
        QVERIFY(near(value("float n = 0.0; for (int i = 0; ; i++) n += 1.0; fragColor = vec4(n);"), {1024, 1024, 1024, 1024}));
        QVERIFY(near(value("float n = 0.0; for (int i = 0; i < 2000; i++) for (int j = 0; j < 2000; j++) n += 1.0; fragColor = vec4(n);"),
                     {65472, 65472, 65472, 65472}));
        // while, break and continue; ?:; functions, one ending without a return (zero); constants; swizzles and
        // components assigned to.
        QVERIFY(near(value("int i = 0, s = 0; while (true) { i++; if (i > 9) break; if (i % 2 == 0) continue; s += i; } fragColor = vec4(float(s), i > 5 ? 1.0 : 2.0, 0.0, 0.0);"),
                     {25, 1, 0, 0}));
        QVERIFY(near(value("fragColor = vec4(f(2.0), f(-1.0), k, g(3));", "const float k = 2.0 * 3.0;\nfloat f(float x) { if (x > 0.0) return x * k; }\nint g(int n) { int s = 0; for (int i = 1; i <= n; ++i) s += i; return s; }\n"),
                     {12, 0, 6, 6}));
        QVERIFY(near(value("vec4 c = vec4(0.0); c.zx = vec2(1.0, 2.0); c[1] = 3.0; c.w += 0.5; fragColor = c;"), {2, 3, 1, 0.5}));
        // What is not a number comes out as 0, and an int made from one is 0.
        QVERIFY(near(value("fragColor = vec4(sqrt(-1.0), 1.0 / 0.0, float(int(sqrt(-1.0))), 0.5);"), {0, 0, 0, 0.5}));
        // Built-ins: the pixel's place and size, the time and frame; mod, step, smoothstep, clamp, length, dot, cross.
        QVERIFY(near(value("fragColor = vec4(uv, pixel);"), {1.0f / 6, 0.25f, 0.5f, 0.5f}));
        QVERIFY(near(value("fragColor = vec4(resolution, time, frame);"), {3, 2, 1.5f, 36}));
        QVERIFY(near(value("fragColor = vec4(mod(-1.0, 3.0), step(0.5, 0.5), smoothstep(0.0, 2.0, 0.5), clamp(7.0, 0.0, 2.0));"),
                     {2, 1, 0.15625f, 2}));
        QVERIFY(near(value("fragColor = vec4(length(vec2(3.0, 4.0)), dot(vec3(1.0, 2.0, 3.0), vec3(4.0, 5.0, 6.0)), cross(vec3(1.0, 0.0, 0.0), vec3(0.0, 1.0, 0.0)).zx);"),
                     {5, 32, 1, 0}));
        // Textures: bilinear between pixel centres, edges held; texelFetch held to the picture; nothing linked reads
        // transparent at the frame's size.
        {
            auto px = [&](int x, int y, int k) { return pa[(size_t(y) * W + size_t(x)) * 4 + size_t(k)]; };
            const float mid = (px(0, 0, 0) + px(1, 0, 0) + px(0, 1, 0) + px(1, 1, 0)) / 4;
            QVERIFY(near(value("fragColor = vec4(texture(a, vec2(1.0 / 3.0, 0.5)).r, texture(a, vec2(-1.0, -1.0)).r, texelFetch(a, ivec2(9, 9), 0).r, 0.0);"),
                         {mid, px(0, 0, 0), px(2, 1, 0), 0}));
            QVERIFY(near(value("fragColor = vec4(vec2(textureSize(a, 0)), texture(b, uv).a + texelFetch(b, ivec2(1, 1), 0).r, 1.0);"), {3, 2, 0, 1}));
        }
        // Parameters: each kind's settings and defaults, and the values block as the GPU reads it (a vec4 each, then
        // the frame's facts).
        {
            const auto prog = shader::compile("uniform int n = 3;\nuniform bool on = true;\nuniform vec2 at = vec2(0.5, -0.5);\n"
                                              "uniform vec3 tint = vec3(0.1, 0.2, 0.3);\nuniform vec4 glow = vec4(1.0);\nuniform ivec2 cells = ivec2(4, 2);\n"
                                              "void main() { fragColor = on ? vec4(float(n), at, tint.b) : vec4(glow.rg, vec2(cells)); }\n");
            QVERIFY2(prog->ok, prog->error.c_str());
            QCOMPARE(int(prog->params.size()), 6);
            const std::vector<std::vector<std::string>> names = {
                {"u.n"}, {"u.on"}, {"u.at.x", "u.at.y"}, {"u.tint.r", "u.tint.g", "u.tint.b"}, {"u.glow.r", "u.glow.g", "u.glow.b", "u.glow.a"}, {"u.cells.x", "u.cells.y"}};
            for (size_t k = 0; k < names.size(); ++k) QVERIFY(shader::paramSettings(prog->params[k]) == names[k]);
            const std::vector<float> block = shader::valueBlock(*prog, {}, 3, 2, 0.5, 12);
            QCOMPARE(int(block.size()), 64);
            QVERIFY(block[0] == 3 && block[4] == 1 && block[8] == 0.5f && block[9] == -0.5f && block[14] == 0.3f && block[20] == 4);
            QVERIFY(block[24] == 3 && block[25] == 2 && block[26] == 0.5f && block[27] == 12);
            std::vector<float> out(W * H * 4);
            QVERIFY(shader::run(*prog, {}, block, W, H, 0, H, out.data()));
            QVERIFY(near({out[0], out[1], out[2], out[3]}, {3, 0.5f, -0.5f, 0.3f}));
            QVERIFY(shader::run(*prog, {}, shader::valueBlock(*prog, {{7.6}, {0}}, 3, 2, 0, 0), W, H, 0, H, out.data()));
            QVERIFY(near({out[0], out[1], out[2], out[3]}, {1, 1, 4, 2}));
        }
        // What does not compile says so, with the line it names.
        const std::vector<std::pair<std::string, int>> broken = {
            {"void main() {\n    float a = 1.0\n    fragColor = vec4(a);\n}\n", 2},
            {"void main() {\n    fragColor = vec4(b);\n}\n", 2},
            {"float f(float x) {\n    return f(x);\n}\nvoid main() {}\n", 2},
            {"void main() {\n\n    int i = 1.5;\n}\n", 3},
            {"uniform float a = 0.5;\n", 0},
            {"uniform float a = uv.x;\nvoid main() {}\n", 1},
            {"void main() {\n    break;\n}\n", 2},
            {"void main() {\n    fragColor = vec4(1.0);\n/* not closed\n}\n", 3},
            {"uniform float a;\nvoid main() {\n    fragColor = texture(a, uv);\n}\n", 3},
            {"uniform sampler2D s;\nvoid main() {\n    s = s;\n}\n", 3},
            {"void main() {\n    const float k = 1.0;\n    k = 2.0;\n}\n", 3},
            {"void main() {\n    fragColor = vec3(1.0);\n}\n", 2},
            {"void main() {\n    fragColor.xr = vec2(1.0);\n}\n", 2},
        };
        for (const auto& [source, line] : broken) {
            const auto b = shader::compile(source);
            QVERIFY2(!b->ok && !b->error.empty() && !b->program, source.c_str());
            QVERIFY2(b->line == line || (line == 0 && b->line >= 0), qPrintable(QString("%1 for %2: %3").arg(b->line).arg(line).arg(QString::fromStdString(b->error))));
            if (line > 0) QVERIFY(b->error.rfind("Line " + std::to_string(line) + ": ", 0) == 0);
            std::vector<float> out(4);
            QVERIFY(!shader::run(*b, {}, std::vector<float>(64), 1, 1, 0, 1, out.data()));
        }
        // At most 8 inputs and 15 parameters.
        std::string many;
        for (int k = 0; k < 9; ++k) many += "uniform sampler2D s" + std::to_string(k) + ";\n";
        QCOMPARE(shader::compile(many + "void main() {}\n")->line, 9);
        many.clear();
        for (int k = 0; k < 16; ++k) many += "uniform float p" + std::to_string(k) + ";\n";
        QCOMPARE(shader::compile(many + "void main() {}\n")->line, 16);
    }

    void compositeGraphEdits() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        QVERIFY(edit::overwrite(p, s, {TrackKind::Video, 0}, makeGeneratorClip(p, "color", 60)).ok);
        QVERIFY(edit::overwrite(p, s, {TrackKind::Video, 1}, makeGeneratorClip(p, "color", 60)).ok);
        const Id id = s.videoTracks[0].clips.front().id, other = s.videoTracks[1].clips.front().id;
        auto clip = [&]() -> Clip& { return *edit::clipById(s, id); };
        auto node = [&](int k) -> CompositeNode& { return *findCompositeNode(clip().composite, k); };
        auto linked = [&](int from, int to, int input) {
            const CompositeLink* l = compositeLinkInto(clip().composite, to, input);
            return l && l->from == from;
        };
        // Started: an input of the clip itself into the output.
        int in = 0;
        QVERIFY(edit::startComposite(p, s, id, &in).ok);
        QVERIFY(!edit::startComposite(p, s, id).ok);
        QVERIFY(!edit::startComposite(p, s, p.newId()).ok);
        QCOMPARE(clip().composite.nodes.size(), size_t(1));
        QCOMPARE(node(in).source, std::string("clip"));
        QVERIFY(linked(in, 0, 0) && validComposite(clip().composite));
        // A merge after it takes it as its background; inputs after the merge are its layers, in order.
        int merge = 0, a = 0, b = 0;
        QVERIFY(edit::addCompositeNode(p, s, id, "merge", in, &merge).ok);
        QVERIFY(linked(in, merge, 0) && linked(merge, 0, 0));
        QVERIFY(edit::addCompositeNode(p, s, id, "input", merge, &a).ok);
        QVERIFY(edit::addCompositeNode(p, s, id, "input", merge, &b).ok);
        QVERIFY(linked(a, merge, 1) && linked(b, merge, 2));
        QCOMPARE(compositeOrder(clip().composite), (std::vector<int>{in, a, b, merge}));
        QCOMPARE(compositeNodeName(node(merge)), "Merge " + std::to_string(merge));
        // An effect after the merge, between it and the output; removed, the merge feeds the output again.
        int fx = 0;
        QVERIFY(edit::addCompositeNode(p, s, id, "effect", 0, &fx).ok);
        QVERIFY(linked(merge, fx, 0) && linked(fx, 0, 0));
        // Refused: a loop, an input into an input, a merge's input past the next, an unknown kind.
        QVERIFY(!edit::connectCompositeNodes(s, id, {fx, merge, 3}).ok);
        QVERIFY(!edit::connectCompositeNodes(s, id, {merge, b, 0}).ok);
        QVERIFY(!edit::connectCompositeNodes(s, id, {fx, merge, 5}).ok);
        QVERIFY(!edit::addCompositeNode(p, s, id, "blur").ok);
        QVERIFY(validComposite(clip().composite));
        // The first layer gone: the second becomes the first.
        QVERIFY(edit::removeCompositeNode(s, id, a).ok);
        QVERIFY(linked(b, merge, 1) && !compositeLinkInto(clip().composite, merge, 2));

        // What an input brings in must be there: media with a picture, another track, a generator but not an
        // adjustment layer.
        CompositeNode n = node(b);
        n.source = "media";
        n.media = p.newId();
        QVERIFY(!edit::setCompositeNode(p, s, id, n).ok);
        n.source = "track";
        n.track = 0;
        QVERIFY(!edit::setCompositeNode(p, s, id, n).ok);
        n.track = 1;
        QVERIFY(edit::setCompositeNode(p, s, id, n).ok);
        n.source = "generator";
        n.generator = makeEffect(p, "invert");
        QVERIFY(!edit::setCompositeNode(p, s, id, n).ok);
        n.generator = makeEffect(p, "adjustment");
        QVERIFY(!edit::setCompositeNode(p, s, id, n).ok);
        n.generator = makeEffect(p, "title");
        n.label = "Name";
        QVERIFY(edit::setCompositeNode(p, s, id, n).ok);
        QCOMPARE(compositeNodeName(node(b)), std::string("Name"));
        // Settings: a merge's opacity (not an unknown one); a mask's shape; a generator input's own.
        QVERIFY(edit::setCompositeNodeParams(s, id, merge, {{"opacity", 40.0}}).ok);
        QCOMPARE(compositeSettings(node(merge))->p("opacity", 0), 40.0);
        QVERIFY(!edit::setCompositeNodeParams(s, id, merge, {{"wobble", 1.0}}).ok);
        QVERIFY(edit::setCompositeNodeParams(s, id, b, {{"size", 40.0}}).ok);
        QCOMPARE(node(b).generator.p("size", 0), 40.0);

        // A node's effects are its own: found by its id (keyed from the clip's start), its generator too.
        node(fx).effects.push_back(makeEffect(p, "invert"));
        FrameTime origin = -1;
        QVERIFY(edit::effectChain(s, node(fx).id, &origin) == &node(fx).effects);
        QCOMPARE(origin, clip().start);
        QVERIFY(edit::ownedEffect(s, node(b).id, node(b).generator.id) == &node(b).generator);
        QVERIFY(edit::ownedEffect(s, node(fx).id, node(fx).effects[0].id) == &node(fx).effects[0]);

        // Saved and read, and as JSON text: the same graph.
        const CompositeGraph g = clip().composite;
        Project back;
        QVERIFY(projectFromJson(projectToJson(p), back));
        QVERIFY(edit::clipById(*back.active(), id)->composite == g);
        CompositeGraph again;
        QVERIFY(compositeGraphFromJsonString(compositeGraphToJsonString(g), again) && again == g);
        QVERIFY(!compositeGraphFromJsonString("{\"nodes\": 3}", again));

        // Split: the right half's nodes, generator and effects get their own ids, the left keeps them; its nodes' keys
        // and a media input's frame move with its start.
        MediaItem film;
        film.id = p.newId();
        film.kind = MediaKind::Video;
        film.hasVideo = true;
        film.width = 64, film.height = 36;
        film.duration = 100;
        p.media.push_back(film);
        int mi = 0;
        QVERIFY(edit::addCompositeNode(p, s, id, "input", merge, &mi).ok);
        CompositeNode fromFilm = node(mi);
        fromFilm.source = "media";
        fromFilm.media = film.id;
        fromFilm.offset = 5;
        QVERIFY(edit::setCompositeNode(p, s, id, fromFilm).ok);
        Keyframe late;
        late.t = 40, late.v = 10;
        compositeSettings(node(merge))->params["opacity"].keys = {late};
        QVERIFY(edit::razor(p, s, {TrackKind::Video, 0}, 30).ok);
        {
            const CompositeGraph& r = s.videoTracks[0].clips[1].composite;
            QCOMPARE(compositeSettings(*findCompositeNode(r, merge))->params.at("opacity").keys.at(0).t, FrameTime(10));
            QCOMPARE(findCompositeNode(r, mi)->offset, 35.0);
        }
        QVERIFY(edit::removeCompositeNode(s, id, mi).ok);
        compositeSettings(node(merge))->params["opacity"].keys.clear();
        QVERIFY(edit::removeCompositeNode(s, s.videoTracks[0].clips[1].id, mi).ok);
        compositeSettings(*findCompositeNode(s.videoTracks[0].clips[1].composite, merge))->params["opacity"].keys.clear();
        const Clip& left = s.videoTracks[0].clips[0];
        const Clip& right = s.videoTracks[0].clips[1];
        QVERIFY(left.composite == g);
        QCOMPARE(right.composite.nodes.size(), g.nodes.size());
        for (size_t i = 0; i < g.nodes.size(); ++i) {
            QVERIFY(right.composite.nodes[i].id != g.nodes[i].id);
            QCOMPARE(right.composite.nodes[i].kind, g.nodes[i].kind);
            for (size_t k = 0; k < g.nodes[i].effects.size(); ++k) QVERIFY(right.composite.nodes[i].effects[k].id != g.nodes[i].effects[k].id);
        }
        QVERIFY(right.composite.nodes[size_t(std::find_if(g.nodes.begin(), g.nodes.end(), [&](const CompositeNode& x) { return x.key == b; }) - g.nodes.begin())]
                    .generator.id != node(b).generator.id);
        // Put down again as a copy (a close-up, a multicam piece): fresh ids.
        Clip twin = left;
        twin.id = 0;
        twin.start = 150;
        QVERIFY(edit::overwrite(p, s, {TrackKind::Video, 0}, twin).ok);
        QVERIFY(edit::clipAt(s, {TrackKind::Video, 0}, 160)->composite.nodes[0].id != g.nodes[0].id);
        // Bounds: a graph of more nodes than a graph holds, or a key past the highest, is refused.
        CompositeGraph huge = g;
        while (huge.nodes.size() <= size_t(kMaxCompositeNodes)) {
            CompositeNode extra = makeCompositeNode(p, "effect");
            extra.key = nextCompositeNodeKey(huge);
            huge.nodes.push_back(extra);
        }
        QVERIFY(!validComposite(huge));
        CompositeGraph far = g;
        far.nodes[0].key = kMaxCompositeKey + 1;
        QVERIFY(!validComposite(far));
        // Copied and pasted: fresh ids again.
        const auto copied = edit::copyClips(s, {id});
        QVERIFY(edit::pasteClips(p, s, copied, 200, false).ok);
        const Clip& pasted = s.videoTracks[0].clips.back();
        QVERIFY(pasted.composite.nodes.size() == g.nodes.size() && pasted.composite.nodes[0].id != g.nodes[0].id);
        // Read from a file whose clips share node ids: each gets its own.
        Clip& o = *edit::clipById(s, other);
        o.composite = g;
        Project shared;
        QVERIFY(projectFromJson(projectToJson(p), shared));
        QVERIFY(edit::clipById(*shared.active(), other)->composite.nodes[0].id != edit::clipById(*shared.active(), id)->composite.nodes[0].id);
        o.composite = {};
        // As a preset on another clip: fresh ids; one naming its own track (V2) refused there.
        CompositeGraph preset = g;
        for (CompositeNode& x : preset.nodes)
            if (x.key == b) x.source = "track", x.track = 1;
        QVERIFY(!edit::applyComposite(p, s, other, preset).ok);
        QVERIFY(edit::applyComposite(p, s, other, g).ok);
        QVERIFY(edit::clipById(s, other)->composite.nodes[0].id != g.nodes[0].id);
        QVERIFY(edit::effectChain(s, edit::clipById(s, other)->composite.nodes[0].id));
        // Cleared: no graph.
        QVERIFY(edit::removeComposite(s, other).ok);
        QVERIFY(edit::clipById(s, other)->composite.empty());
        QVERIFY(!edit::removeComposite(s, other).ok);

        // A media input's frame stays with the picture as the clip's head is drawn out and back: before the media's
        // first frame its offset goes below 0, and drawing the head back in restores it exactly.
        Clip head;
        CompositeNode media;
        media.key = 1;
        media.kind = "input";
        media.source = "media";
        media.offset = 2;
        head.composite.nodes.push_back(media);
        // A tracking reference likewise through the head trimmed past it and drawn back out.
        CompositeNode tracker;
        tracker.key = 2;
        tracker.kind = "track";
        tracker.effects.push_back(makeEffect("composite_track", 0));
        tracker.effects.back().params["reference"].value = 2;
        head.composite.nodes.push_back(tracker);
        edit::shiftKeyframes(head, 5);
        QCOMPARE(head.composite.nodes[0].offset, -3.0);
        QCOMPARE(compositeSettings(head.composite.nodes[1])->params["reference"].value, 7.0);
        edit::shiftKeyframes(head, -10);
        QCOMPARE(compositeSettings(head.composite.nodes[1])->params["reference"].value, -3.0);
        edit::shiftKeyframes(head, 5);
        QCOMPARE(head.composite.nodes[0].offset, 2.0);
        QCOMPARE(compositeSettings(head.composite.nodes[1])->params["reference"].value, 2.0);
        head.composite.nodes[0].offset = -3;
        Clip readBack;
        QVERIFY(clipFromJsonString(clipToJsonString(head), readBack));
        QCOMPARE(readBack.composite.nodes[0].offset, -3.0);

        // A graph that loops (1 into 2 into 1), hidden in a track version not shown, is taken out on loading as one on
        // the track would be.
        Clip looped = clip();
        looped.id = p.newId();
        looped.composite = {};
        for (int k : {1, 2}) {
            CompositeNode n;
            n.key = k;
            n.id = p.newId();
            n.kind = "merge";
            n.blend = "normal";
            looped.composite.nodes.push_back(n);
        }
        looped.composite.links = {{1, 2, 0}, {2, 1, 0}, {2, 0, 0}};
        QVERIFY(!validComposite(looped.composite));
        Project withVersion = p;
        TrackVersion hidden;
        hidden.name = "Alt";
        hidden.clips.push_back(looped);
        withVersion.active()->videoTracks[0].versions = {TrackVersion{"Main", {}, {}}, hidden};
        Project loaded;
        std::string why;
        QVERIFY2(projectFromJson(projectToJson(withVersion), loaded, &why), why.c_str());
        QCOMPARE(loaded.active()->videoTracks[0].versions.size(), size_t(2));
        QVERIFY(loaded.active()->videoTracks[0].versions[1].clips.at(0).composite.empty());
    }

    void gradeGraphEdits() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        Clip c = makeGeneratorClip(p, "color", 60);
        c.effects = {makeEffect(p, "gaussian_blur"), makeEffect(p, "color_correct"), makeEffect(p, "curves")};
        QVERIFY(edit::overwrite(p, s, {TrackKind::Video, 0}, c).ok);
        const Id id = s.videoTracks[0].clips.front().id;
        auto clip = [&]() -> Clip& { return *edit::clipById(s, id); };
        // Converted: a node for each colour effect, in series; the blur before them stays outside the graph.
        QVERIFY(edit::convertToNodes(s, id).ok);
        QVERIFY(!edit::convertToNodes(s, id).ok);
        const GradeGraph& g = clip().grade;
        QCOMPARE(g.nodes.size(), size_t(2));
        QVERIFY(validGrade(g) && serialGrade(g));
        QCOMPARE(gradeOrder(g), (std::vector<int>{1, 2}));
        QCOMPARE(clip().effects[0].node, 0);
        QCOMPARE(clip().effects[1].node, 1);
        QCOMPARE(clip().effects[2].node, 2);
        QCOMPARE(gradeNodeEffects(s, clip(), 2).at(0)->type, std::string("curves"));
        QVERIFY(isGradeEffect(clip().effects[2]));
        // A serial node after node 1: between it and node 2.
        int n3 = 0;
        QVERIFY(edit::addGradeNode(p, s, id, edit::NodeHow::Serial, 1, &n3).ok);
        QCOMPARE(n3, 3);
        QCOMPARE(gradeOrder(clip().grade), (std::vector<int>{1, 3, 2}));
        QVERIFY(serialGrade(clip().grade));
        // A parallel node beside node 3: a mixer after them both, fed from node 1.
        int n4 = 0;
        { auto rr = edit::addGradeNode(p, s, id, edit::NodeHow::Parallel, 3, &n4); QVERIFY2(rr.ok, rr.error.c_str()); }
        const GradeNode* mixer = nullptr;
        for (const GradeNode& n : clip().grade.nodes)
            if (n.kind == "parallel") mixer = &n;
        QVERIFY(mixer);
        const int m = mixer->key;
        QCOMPARE(gradeLinkInto(clip().grade, n4, 0)->from, 1);
        QCOMPARE(gradeLinkInto(clip().grade, m, 0)->from, 3);
        QCOMPARE(gradeLinkInto(clip().grade, m, 1)->from, n4);
        QCOMPARE(gradeLinkInto(clip().grade, 2, 0)->from, m);
        QVERIFY(!serialGrade(clip().grade));
        // Another beside node 3 joins the same mixer.
        int n6 = 0;
        QVERIFY(edit::addGradeNode(p, s, id, edit::NodeHow::Parallel, 3, &n6).ok);
        QCOMPARE(gradeLinkInto(clip().grade, m, 2)->from, n6);
        // Links that would not hold together are refused: a loop, a key into a picture input, the output unfed.
        QVERIFY(!edit::connectGradeNodes(s, id, {2, 1, 0, false}).ok);
        QVERIFY(!edit::connectGradeNodes(s, id, {1, 2, 0, true}).ok);
        QVERIFY(!edit::disconnectGradeNodes(s, id, 0, 0).ok);
        QVERIFY(edit::connectGradeNodes(s, id, {1, 2, 1, true}).ok);  // node 1's key into node 2's key input
        QVERIFY(validGrade(clip().grade));
        // Removing the parallel nodes: the mixer left with one picture goes too, and node 3 feeds node 2 again.
        QVERIFY(edit::removeGradeNode(p, s, id, n6).ok);
        QVERIFY(findGradeNode(clip().grade, m));
        QVERIFY(edit::removeGradeNode(p, s, id, n4).ok);
        QVERIFY(!findGradeNode(clip().grade, m));
        QCOMPARE(gradeLinkInto(clip().grade, 2, 0)->from, 3);
        // Removing node 1: node 3 takes the clip's picture, and node 1's key and effect go.
        QVERIFY(edit::removeGradeNode(p, s, id, 1).ok);
        QCOMPARE(gradeLinkInto(clip().grade, 3, 0)->from, 0);
        QVERIFY(!gradeLinkInto(clip().grade, 2, 1));
        QCOMPARE(clip().effects.size(), size_t(2));
        // An outside node: in series after node 3, taking its key inverted.
        int out = 0;
        QVERIFY(edit::addGradeNode(p, s, id, edit::NodeHow::Outside, 3, &out).ok);
        QVERIFY(gradeLinkInto(clip().grade, out, 1) && gradeLinkInto(clip().grade, out, 1)->key && gradeLinkInto(clip().grade, out, 1)->from == 3);
        QCOMPARE(gradeNodeSettings(clip(), out)->p("key_invert", 0), 1.0);
        // A layer mixer's blend modes follow its inputs.
        int layered = 0;
        QVERIFY(edit::addGradeNode(p, s, id, edit::NodeHow::Layer, 2, &layered).ok);
        for (const GradeNode& n : clip().grade.nodes)
            if (n.kind == "layer") QCOMPARE(n.blend, std::vector<std::string>{"normal"});
        // An effect moved into a node and out; a node renamed and switched off.
        const Id blur = clip().effects[0].id;
        QVERIFY(edit::moveEffectToNode(p, s, id, blur, 3).ok);
        QCOMPARE(gradeNodeEffects(s, clip(), 3).size(), size_t(1));
        QVERIFY(!edit::moveEffectToNode(p, s, id, blur, 99).ok);
        GradeNode renamed = *findGradeNode(clip().grade, 3);
        renamed.label = "Skin";
        renamed.enabled = false;
        QVERIFY(edit::setGradeNode(s, id, renamed).ok);
        QCOMPARE(gradeNodeName(*findGradeNode(clip().grade, 3)), std::string("Skin"));
        // Flattened: the nodes' effects as a stack again, the nodes' settings gone.
        QVERIFY(edit::flattenGrade(p, s, id).ok);
        QVERIFY(clip().grade.empty());
        for (const Effect& e : clip().effects) QVERIFY(e.node == 0 && e.type != "grade_node");
        QCOMPARE(clip().effects.size(), size_t(2));  // the blur and the curves
    }

    void gradeGraphCompounds() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        for (int i = 0; i < 2; ++i) {
            Clip c = makeGeneratorClip(p, "color", 30);
            c.start = i * 30;
            c.effects = i ? std::vector<Effect>{makeEffect(p, "invert")}
                          : std::vector<Effect>{makeEffect(p, "color_correct"), makeEffect(p, "curves"), makeEffect(p, "hue_sat")};
            QVERIFY(edit::overwrite(p, s, {TrackKind::Video, 0}, c).ok);
        }
        const Id id = s.videoTracks[0].clips[0].id, other = s.videoTracks[0].clips[1].id;
        auto clip = [&]() -> Clip& { return *edit::clipById(s, id); };
        QVERIFY(edit::convertToNodes(s, id).ok);
        // Refused: a key crossing the compound's edge (node 1's key into node 3), and nodes that are not joined (1 and 3,
        // with 2 between, take two pictures in).
        QVERIFY(edit::connectGradeNodes(s, id, {1, 3, 1, true}).ok);
        QVERIFY(!edit::makeCompound(s, id, {2, 3}).ok);
        QVERIFY(edit::disconnectGradeNodes(s, id, 3, 1).ok);
        QVERIFY(!edit::makeCompound(s, id, {1, 3}).ok);
        QVERIFY(!edit::makeCompound(s, id, {}).ok);
        // Nodes 2 and 3 as one: the graph holds the compound, its inside the two, keys unique through it.
        int comp = 0;
        QVERIFY(edit::makeCompound(s, id, {2, 3}, &comp).ok);
        QCOMPARE(comp, 4);
        QCOMPARE(gradeOrder(clip().grade), (std::vector<int>{1, 4}));
        QCOMPARE(gradeScopeOf(clip().grade, 3), comp);
        QCOMPARE(gradeScopeOf(clip().grade, 1), 0);
        QCOMPARE(gradeScopeOf(clip().grade, 9), -1);
        QCOMPARE(gradeOrder(*gradeScope(clip().grade, comp)), (std::vector<int>{2, 3}));
        QCOMPARE(nextGradeNodeKey(clip().grade), 5);
        QVERIFY(validGrade(clip().grade));
        QVERIFY(!serialGrade(clip().grade));
        // Edits inside it: a node after node 2 (inside), removed again.
        int inside = 0;
        QVERIFY(edit::addGradeNode(p, s, id, edit::NodeHow::Serial, 2, &inside).ok);
        QCOMPARE(inside, 5);
        QCOMPARE(gradeScopeOf(clip().grade, inside), comp);
        QCOMPARE(gradeOrder(*gradeScope(clip().grade, comp)), (std::vector<int>{2, 5, 3}));
        QVERIFY(edit::removeGradeNode(p, s, id, inside).ok);
        QCOMPARE(gradeOrder(*gradeScope(clip().grade, comp)), (std::vector<int>{2, 3}));
        // A node at the end of its inside, by the compound's scope.
        QVERIFY(edit::addGradeNode(p, s, id, edit::NodeHow::Serial, 0, &inside, comp).ok);
        QCOMPARE(gradeOrder(*gradeScope(clip().grade, comp)), (std::vector<int>{2, 3, inside}));
        QVERIFY(edit::removeGradeNode(p, s, id, inside).ok);
        // Checked inside too: an inside not feeding its output, or a key used twice, does not hold together.
        {
            GradeGraph g = clip().grade;
            std::erase_if(gradeScope(g, comp)->links, [](const GradeLink& l) { return l.to == 0; });
            QVERIFY(!validGrade(g));
            g = clip().grade;
            gradeScope(g, comp)->nodes[0].key = 1;
            QVERIFY(!validGrade(g));
            g = clip().grade;
            g.links.push_back({comp, 0, 1, true});  // the alpha from a compound's key: allowed at the top only
            QVERIFY(validGrade(g));
            gradeScope(g, comp)->links.push_back({2, 0, 1, true});
            QVERIFY(!validGrade(g));
        }
        // Flattened, its inside's effects in their order.
        {
            const std::vector<Effect> flat = flattenedEffects(s, clip());
            QCOMPARE(flat.size(), size_t(3));
            QCOMPARE(flat[0].type, std::string("color_correct"));
            QCOMPARE(flat[1].type, std::string("curves"));
            QCOMPARE(flat[2].type, std::string("hue_sat"));
        }
        // Saved and put into the other clip after its own node: fresh keys, fresh effect ids.
        const std::string saved = compoundToJson(s, clip().grade, clip().effects, comp, "Look");
        QVERIFY(compoundToJson(s, clip().grade, clip().effects, 1, "Look").empty());
        SavedCompound sc;
        QVERIFY(compoundFromJson(saved, sc));
        QVERIFY(!compoundFromJson("{\"montage\":\"something-else\"}", sc) && !compoundFromJson("not json", sc));
        QVERIFY(compoundFromJson(saved, sc));
        QCOMPARE(sc.effects.size(), size_t(2));
        int put = 0;
        QVERIFY(edit::insertCompound(p, s, other, sc, 0, &put).ok);
        const Clip& o = *edit::clipById(s, other);
        QVERIFY(validGrade(o.grade));
        QCOMPARE(put, 2);
        QCOMPARE(gradeOrder(o.grade), (std::vector<int>{1, put}));
        QCOMPARE(gradeOrder(*gradeScope(o.grade, put)), (std::vector<int>{3, 4}));
        QCOMPARE(gradeNodeEffects(s, o.grade, o.effects, 3).at(0)->type, std::string("curves"));
        QCOMPARE(gradeNodeEffects(s, o.grade, o.effects, 4).at(0)->type, std::string("hue_sat"));
        for (const Effect& e : o.effects)
            for (const Effect& f : clip().effects) QVERIFY(e.id != f.id);
        // Expanded: nodes 2 and 3 back in series where the compound was.
        QVERIFY(edit::expandCompound(s, id, comp).ok);
        QVERIFY(!edit::expandCompound(s, id, 1).ok);
        QCOMPARE(gradeOrder(clip().grade), (std::vector<int>{1, 2, 3}));
        QVERIFY(serialGrade(clip().grade));

        // A splitter and combiner after node 3: three correctors between, each taking its channel; a link from a fourth
        // channel, a mode not known, or a node added after the splitter itself are refused.
        int split = 0;
        QVERIFY(!edit::addSplitterCombiner(p, s, id, "hsv", 3).ok);
        QVERIFY(edit::addSplitterCombiner(p, s, id, "ycbcr", 3, &split).ok);
        QCOMPARE(split, 4);
        for (int i = 0; i < 3; ++i) {
            QCOMPARE(gradeLinkInto(clip().grade, split + 1 + i, 0)->from, split);
            QCOMPARE(gradeLinkInto(clip().grade, split + 1 + i, 0)->output, i);
            QCOMPARE(gradeLinkInto(clip().grade, split + 4, i)->from, split + 1 + i);
        }
        QCOMPARE(gradeLinkInto(clip().grade, 0, 0)->from, split + 4);
        QCOMPARE(gradeNodeOutputs(*findGradeNode(clip().grade, split)), 3);
        QVERIFY(!edit::connectGradeNodes(s, id, {split, split + 1, 0, false, 3}).ok);
        QVERIFY(!edit::addGradeNode(p, s, id, edit::NodeHow::Serial, split).ok);
        GradeNode wrong = *findGradeNode(clip().grade, split);
        wrong.mode = "hsv";
        QVERIFY(!edit::setGradeNode(s, id, wrong).ok);
        QVERIFY(!gpuDrawnGrade(clip().grade, clip().effects));
        // Removing the combiner leaves a graph that holds together.
        QVERIFY(edit::removeGradeNode(p, s, id, split + 4).ok);
        QVERIFY(validGrade(clip().grade));

        // A matte (a bin item's picture): its key only into a corrector's key input, refused as a picture or for
        // anything not a picture; the clip's alpha from it, and not from a node inside a compound.
        MediaItem m;
        m.id = p.newId();
        m.kind = MediaKind::Image;
        m.path = "/nowhere/matte.png";
        m.width = 64, m.height = 36;
        m.hasVideo = true;
        p.media.push_back(m);
        MediaItem sound;
        sound.id = p.newId();
        sound.kind = MediaKind::Audio;
        sound.path = "/nowhere/sound.wav";
        sound.hasAudio = true;
        p.media.push_back(sound);
        QVERIFY(edit::flattenGrade(p, s, id).ok);
        QVERIFY(edit::convertToNodes(s, id).ok);
        int matte = 0;
        QVERIFY(!edit::addMatteNode(p, s, id, 1, sound.id).ok);
        QVERIFY(!edit::addMatteNode(p, s, id, 1, m.id, "red").ok);
        QVERIFY(edit::addMatteNode(p, s, id, 1, m.id, "alpha", 12, &matte).ok);
        QVERIFY(givesKeyOnly(*findGradeNode(clip().grade, matte)));
        QVERIFY(!edit::connectGradeNodes(s, id, {matte, 2, 0, false}).ok);
        QVERIFY(!edit::connectGradeNodes(s, id, {1, matte, 0, false}).ok);
        QVERIFY(!edit::addGradeNode(p, s, id, edit::NodeHow::Serial, matte).ok);
        QVERIFY(edit::setGradeAlpha(s, id, matte).ok);
        QCOMPARE(gradeLinkInto(clip().grade, 0, 1)->from, matte);
        QVERIFY(edit::makeCompound(s, id, {2, 3}, &comp).ok);
        QVERIFY(!edit::setGradeAlpha(s, id, 2).ok);
        // The colour space a corrector works in: a known one, back to the working space.
        QVERIFY(!edit::setGradeNodeSpace(p, s, id, 1, "Nowhere").ok);
        QVERIFY(!edit::setGradeNodeSpace(p, s, id, matte, "ACEScct").ok);
        QVERIFY(edit::setGradeNodeSpace(p, s, id, 1, "ACEScct").ok);
        QCOMPARE(gradeNodeSpace(clip().effects, 1), std::string("ACEScct"));
        QVERIFY(!gpuDrawnGrade(clip().grade, clip().effects));
        // Saved and loaded: the matte, the alpha link, the compound and the space.
        Project back;
        QVERIFY(projectFromJson(projectToJson(p), back));
        const Clip* loaded = edit::clipById(*back.active(), id);
        QVERIFY(loaded && loaded->grade == clip().grade);
        const GradeNode* lm = findGradeNode(loaded->grade, matte);
        QVERIFY(lm && lm->media == m.id && lm->channel == "alpha" && lm->offset == 12);
        QCOMPARE(gradeNodeSpace(loaded->effects, 1), std::string("ACEScct"));
        QCOMPARE(edit::clipById(*back.active(), other)->grade, edit::clipById(s, other)->grade);

        // A graph as earlier versions wrote it (no link outputs, no insides, no mattes) reads as it was.
        GradeGraph old;
        QVERIFY(gradeGraphFromJsonString(
            "{\"nodes\":[{\"key\":1,\"kind\":\"corrector\",\"x\":0,\"y\":0},{\"key\":2,\"kind\":\"corrector\",\"x\":160,\"y\":0}],"
            "\"links\":[{\"from\":0,\"to\":1,\"input\":0},{\"from\":1,\"to\":2,\"input\":0},{\"from\":2,\"to\":0,\"input\":0},"
            "{\"from\":1,\"to\":2,\"input\":1,\"key\":true}]}",
            old));
        QCOMPARE(old.nodes.size(), size_t(2));
        QCOMPARE(old.links.size(), size_t(4));
        for (const GradeNode& n : old.nodes) QVERIFY(n.inner.empty() && n.mode.empty() && !n.media && n.offset == 0 && n.channel.empty());
        for (const GradeLink& l : old.links) QCOMPARE(l.output, 0);
        QVERIFY(validGrade(old) && gpuDrawnGrade(old, {}));
        QCOMPARE(gradeOrder(old), (std::vector<int>{1, 2}));
        // Written again: as it was read (nothing new written for what it does not use).
        QVERIFY(!QString::fromStdString(gradeGraphToJsonString(old)).contains("output"));
        QVERIFY(!QString::fromStdString(gradeGraphToJsonString(old)).contains("inner"));
    }

    void gradeGraphOfColorGroups() {
        // A colour group's pre- and post-clip grades as graphs, edited by the group's id and its post-clip id; a clip's id
        // edits the clip's own.
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        Clip c = makeGeneratorClip(p, "color", 30);
        QVERIFY(edit::overwrite(p, s, {TrackKind::Video, 0}, c).ok);
        const Id id = s.videoTracks[0].clips[0].id;
        Id group = 0;
        QVERIFY(edit::makeColorGroup(p, s, {id}, "Day", &group).ok);
        findColorGroup(s, group)->pre = {makeEffect(p, "color_correct"), makeEffect(p, "curves")};
        findColorGroup(s, group)->post = {makeEffect(p, "hue_sat")};
        const Id post = findColorGroup(s, group)->postId;
        QVERIFY(post && post != group);
        QVERIFY(edit::convertToNodes(s, group).ok);
        QVERIFY(edit::convertToNodes(s, post).ok);
        const ColorGroup& g = *findColorGroup(s, group);
        QCOMPARE(gradeOrder(g.preGrade), (std::vector<int>{1, 2}));
        QCOMPARE(gradeOrder(g.postGrade), (std::vector<int>{1}));
        QCOMPARE(g.pre[1].node, 2);
        QVERIFY(edit::clipById(s, id)->grade.empty());
        int n3 = 0;
        QVERIFY(edit::addGradeNode(p, s, group, edit::NodeHow::Parallel, 2, &n3).ok);
        QVERIFY(validGrade(g.preGrade) && !serialGrade(g.preGrade));
        QVERIFY(g.postGrade.nodes.size() == 1);
        int comp = 0;
        QVERIFY(edit::makeCompound(s, group, {1}, &comp).ok);
        QCOMPARE(findGradeNode(findColorGroup(s, group)->preGrade, comp)->kind, std::string("compound"));
        QVERIFY(edit::removeGradeNode(p, s, post, 1).ok);
        QVERIFY(findColorGroup(s, group)->postGrade.empty());
        // A group's graph is drawn on the CPU; flattening gives its list back in the order it runs.
        QVERIFY(edit::flattenGrade(p, s, group).ok);
        QVERIFY(findColorGroup(s, group)->preGrade.empty());
        for (const Effect& e : findColorGroup(s, group)->pre) QCOMPARE(e.node, 0);
        // Saved and loaded with its graphs; split groups keep theirs.
        QVERIFY(edit::convertToNodes(s, group).ok);
        Project back;
        QVERIFY(projectFromJson(projectToJson(p), back));
        QCOMPARE(findColorGroup(*back.active(), group)->preGrade, findColorGroup(s, group)->preGrade);
        QVERIFY(!edit::convertToNodes(s, 999999).ok);
    }

    void gradeGraphKeptWithTheClip() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        Clip c = makeGeneratorClip(p, "color", 60);
        Effect cc = makeEffect(p, "color_correct");
        cc.params["saturation"] = Param(150.0);
        c.effects = {cc, makeEffect(p, "curves")};
        QVERIFY(edit::overwrite(p, s, {TrackKind::Video, 0}, c).ok);
        const Id id = s.videoTracks[0].clips.front().id;
        QVERIFY(edit::convertToNodes(s, id).ok);
        QVERIFY(edit::addGradeNode(p, s, id, edit::NodeHow::Layer, 1).ok);
        // A shared node: node 2's curves now the shared node's, seen by another clip using it.
        Id shared = 0;
        QVERIFY(edit::shareGradeNode(p, s, id, 2, "Look", &shared).ok);
        QVERIFY(shared && findSharedNode(s, shared));
        QCOMPARE(findGradeNode(edit::clipById(s, id)->grade, 2)->shared, shared);
        QCOMPARE(gradeNodeEffects(s, *edit::clipById(s, id), 2).at(0)->type, std::string("curves"));
        QCOMPARE(edit::effectChain(s, shared), &s.sharedNodes[0].effects);  // the Inspector edits it as any chain
        Clip other = makeGeneratorClip(p, "color", 30);
        other.start = 60;
        QVERIFY(edit::overwrite(p, s, {TrackKind::Video, 0}, other).ok);
        const Id otherId = s.videoTracks[0].clips.back().id;
        int used = 0;
        QVERIFY(edit::useSharedNode(p, s, otherId, shared, &used).ok);
        QCOMPARE(gradeNodeEffects(s, *edit::clipById(s, otherId), used).size(), size_t(1));
        // Saved and loaded: the nodes, links, effects' nodes and shared nodes; a project without them loads as a stack.
        Project back;
        std::string err;
        QVERIFY2(projectFromJson(projectToJson(p), back, &err), err.c_str());
        const Sequence& bs = *back.active();
        QCOMPARE(edit::clipById(bs, id)->grade, edit::clipById(s, id)->grade);
        QCOMPARE(edit::clipById(bs, id)->effects, edit::clipById(s, id)->effects);
        QCOMPARE(bs.sharedNodes, s.sharedNodes);
        QVERIFY(back.nextId > shared);
        {
            // A project saved before Video NR and the like were kept out of nodes: in a node of the clip's own and in
            // the shared node, they come out onto the clips, as they ran (the shared one onto each clip showing it).
            Project old = p;
            Sequence& os = *old.active();
            Effect nr = makeEffect(old, "video_denoise");
            nr.node = 1;
            edit::clipById(os, id)->effects.push_back(nr);
            Effect scale = makeEffect(old, "super_scale");
            os.sharedNodes[0].effects.push_back(scale);
            Project loaded;
            QVERIFY2(projectFromJson(projectToJson(old), loaded, &err), err.c_str());
            const Sequence& ls = *loaded.active();
            QCOMPARE(ls.sharedNodes[0].effects.size(), size_t(1));
            std::set<Id> ids;
            for (Id clip : {id, otherId}) {
                int nrs = 0, scales = 0;
                for (const Effect& e : edit::clipById(ls, clip)->effects) {
                    nrs += e.type == "video_denoise", scales += e.type == "super_scale";
                    if (e.type == "video_denoise" || e.type == "super_scale") {
                        QCOMPARE(e.node, 0);
                        QVERIFY(e.enabled);
                        QVERIFY(ids.insert(e.id).second);
                    }
                }
                QCOMPARE(nrs, clip == id ? 1 : 0);
                QCOMPARE(scales, 1);
            }
            QVERIFY(edit::clipById(ls, id)->grade == edit::clipById(s, id)->grade);
        }
        auto count = [](const Clip& c, const char* type, bool* on = nullptr) {
            int n = 0;
            for (const Effect& e : c.effects)
                if (e.type == type) {
                    ++n;
                    if (on) *on = e.enabled;
                    if (e.node != 0) return -1;
                }
            return n;
        };
        {
            // In a node switched off: out, and off.
            Project old = p;
            Sequence& os = *old.active();
            Effect nr = makeEffect(old, "video_denoise");
            nr.node = 1;
            edit::clipById(os, id)->effects.push_back(nr);
            findGradeNode(edit::clipById(os, id)->grade, 1)->enabled = false;
            Project loaded;
            QVERIFY(projectFromJson(projectToJson(old), loaded, &err));
            bool on = true;
            QCOMPARE(count(*edit::clipById(*loaded.active(), id), "video_denoise", &on), 1);
            QVERIFY(!on);
            // Shared now, from a node switched off: it stays on the clip, off.
            Sequence& os2 = *old.active();
            Id look = 0;
            QVERIFY(edit::shareGradeNode(old, os2, id, 1, "Off", &look).ok);
            QCOMPARE(count(*edit::clipById(os2, id), "video_denoise", &on), 1);
            QVERIFY(!on);
            QVERIFY(findSharedNode(os2, look)->effects.size() == 1);
        }
        {
            // In a stored grade version: onto the clip once, off (the version showing has none), and switching
            // versions neither loses nor doubles it.
            Project old = p;
            Sequence& os = *old.active();
            Effect nr = makeEffect(old, "video_denoise");
            nr.node = 1;
            edit::clipById(os, id)->effects.push_back(nr);
            QVERIFY(edit::addGradeVersion(old, os, id, {}, true).ok);
            QCOMPARE(count(*edit::clipById(os, id), "video_denoise"), 0);
            Project loaded;
            QVERIFY(projectFromJson(projectToJson(old), loaded, &err));
            Sequence& ls = *loaded.active();
            bool on = true;
            QCOMPARE(count(*edit::clipById(ls, id), "video_denoise", &on), 1);
            QVERIFY(!on);
            for (int v : {0, 1, 0}) {
                QVERIFY(edit::switchGradeVersion(ls, id, v).ok);
                QCOMPARE(count(*edit::clipById(ls, id), "video_denoise"), 1);
            }
        }
        // Split: both halves keep the graph and their effects' nodes.
        QVERIFY(edit::razor(p, s, {TrackKind::Video, 0}, 30).ok);
        const Clip& right = s.videoTracks[0].clips.at(1);
        QCOMPARE(right.grade, edit::clipById(s, id)->grade);
        QCOMPARE(right.effects.at(0).node, 1);
        // A copy of the sequence: its own shared node, which its clips use.
        std::map<Id, Id> ids;
        const Id copy = edit::duplicateSequence(p, s.id, "Copy", &ids);
        const Sequence& d = *p.findSequence(copy);
        QCOMPARE(d.sharedNodes.size(), size_t(1));
        QVERIFY(d.sharedNodes[0].id != shared);
        QCOMPARE(findGradeNode(edit::clipById(d, ids[id])->grade, 2)->shared, d.sharedNodes[0].id);
        // Grade versions: each its own graph.
        Sequence& sq = *p.active();
        QVERIFY(edit::addGradeVersion(p, sq, id, {}, true).ok);
        QVERIFY(edit::clipById(sq, id)->grade.empty());
        QVERIFY(edit::switchGradeVersion(sq, id, 0).ok);
        QCOMPARE(edit::clipById(sq, id)->grade.nodes.size(), size_t(4));
        QCOMPARE(edit::clipById(sq, id)->effects.at(0).node, 1);
        // Unshared: the node holds its own copy again.
        QVERIFY(edit::unshareGradeNode(p, sq, id, 2).ok);
        QVERIFY(!findGradeNode(edit::clipById(sq, id)->grade, 2)->shared);
        QCOMPARE(gradeNodeEffects(sq, *edit::clipById(sq, id), 2).size(), size_t(1));
    }

    void gradeGraphPasted() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        for (int i = 0; i < 2; ++i) {
            Clip c = makeGeneratorClip(p, "color", 30);
            c.start = i * 30;
            c.effects = {makeEffect(p, i ? "invert" : "color_correct"), makeEffect(p, "gaussian_blur")};
            QVERIFY(edit::overwrite(p, s, {TrackKind::Video, 0}, c).ok);
        }
        const Id a = s.videoTracks[0].clips[0].id, b = s.videoTracks[0].clips[1].id;
        auto clip = [&](Id id) -> Clip& { return *edit::clipById(s, id); };
        QVERIFY(edit::convertToNodes(s, a).ok);
        int second = 0;
        QVERIFY(edit::addGradeNode(p, s, a, edit::NodeHow::Serial, 1, &second).ok);
        clip(a).effects.push_back(makeEffect(p, "curves"));
        clip(a).effects.back().node = second;
        Id shared = 0;
        QVERIFY(edit::shareGradeNode(p, s, a, second, "Look", &shared).ok);
        // A node's settings: made when first set; an unknown one refused.
        QVERIFY(edit::setGradeNodeParams(p, s, a, 1, {{"mix", 40}, {"mask.shape", 1}}).ok);
        QCOMPARE(gradeNodeSettings(clip(a), 1)->p("mix", 0), 40.0);
        QVERIFY(!edit::setGradeNodeParams(p, s, a, 1, {{"brightness", 1}}).ok);
        QVERIFY(!edit::setGradeNodeParams(p, s, a, 99, {{"mix", 1}}).ok);
        // Effects pasted: only those outside the graph; the grade pasted: the graph and its nodes' effects, in place of
        // the other clip's colour nodes (it had none, so after its own effects).
        QVERIFY(edit::pasteAttributes(p, s, clip(a), TrackKind::Video, {b}, edit::AttrEffects).ok);
        QCOMPARE(clip(b).effects.size(), size_t(3));  // invert, blur, and the pasted blur
        QVERIFY(clip(b).grade.empty() && clip(b).effects[2].type == "gaussian_blur" && clip(b).effects[2].node == 0);
        QVERIFY(edit::pasteAttributes(p, s, clip(a), TrackKind::Video, {b}, edit::AttrGrade, sharedNodesUsed(s, clip(a))).ok);
        QCOMPARE(clip(b).grade, clip(a).grade);
        QCOMPARE(gradeNodeEffects(s, clip(b), 1).at(0)->type, std::string("color_correct"));
        QVERIFY(gradeNodeEffects(s, clip(b), 1).at(0)->id != gradeNodeEffects(s, clip(a), 1).at(0)->id);
        QCOMPARE(gradeNodeEffects(s, clip(b), second).at(0), &s.sharedNodes[0].effects[0]);  // the same shared node
        QCOMPARE(gradeNodeSettings(clip(b), 1)->p("mix", 0), 40.0);
        // A shared node in use is not removed; renamed, the nodes showing its name follow.
        QVERIFY(!edit::removeSharedNode(s, shared).ok);
        QVERIFY(edit::renameSharedNode(s, shared, "Warm").ok);
        QCOMPARE(gradeNodeName(*findGradeNode(clip(b).grade, second)), std::string("Warm"));
        QCOMPARE(sharedNodeUsers(s, shared), 2);
        // Copied into another sequence: the shared node goes with the clip.
        const auto items = edit::copyClips(s, {a});
        QCOMPARE(items.at(0).sharedNodes.size(), size_t(1));
        Sequence other = makeSequence(p, "Other", 1920, 1080, Rational{30, 1});
        QVERIFY(edit::pasteClips(p, other, items, 0, false).ok);
        QCOMPARE(other.sharedNodes.size(), size_t(1));
        const Clip& pasted = other.videoTracks[0].clips.at(0);
        QCOMPARE(gradeNodeEffects(other, pasted, second).at(0)->type, std::string("curves"));
        // Pasting the grade without its shared nodes (they were not to be had): the node is left empty, not dangling.
        Clip lone = clip(a);
        lone.id = 0;
        Sequence third = makeSequence(p, "Third", 1920, 1080, Rational{30, 1});
        Clip target = makeGeneratorClip(p, "color", 30);
        QVERIFY(edit::overwrite(p, third, {TrackKind::Video, 0}, target).ok);
        QVERIFY(edit::pasteAttributes(p, third, lone, TrackKind::Video, {third.videoTracks[0].clips[0].id}, edit::AttrGrade).ok);
        QCOMPARE(findGradeNode(third.videoTracks[0].clips[0].grade, second)->shared, Id(0));
        // Removing the grade: the graph and its effects go, the effects outside stay; then the shared node can go.
        QVERIFY(edit::removeAttributes(p, s, {b}, edit::AttrGrade).ok);
        QVERIFY(clip(b).grade.empty());
        QCOMPARE(clip(b).effects.size(), size_t(3));
        QVERIFY(edit::removeAttributes(p, s, {a}, edit::AttrEffects).ok);
        QVERIFY(!clip(a).grade.empty());
        for (const Effect& e : clip(a).effects) QVERIFY(e.node != 0);
        QVERIFY(edit::removeAttributes(p, s, {a}, edit::AttrGrade).ok);
        QVERIFY(clip(a).effects.empty());
        QVERIFY(edit::removeSharedNode(s, shared).ok);
        QVERIFY(s.sharedNodes.empty());
        // A layer mixer's blend modes: known ones only, one for each input after the first.
        int layer = 0;
        QVERIFY(edit::addGradeNode(p, s, a, edit::NodeHow::Layer, 1, &layer).ok);
        GradeNode mixer;
        for (const GradeNode& n : clip(a).grade.nodes)
            if (n.kind == "layer") mixer = n;
        mixer.blend = {"glitter"};
        QVERIFY(!edit::setGradeNode(s, a, mixer).ok);
        mixer.blend = {"multiply", "screen"};
        QVERIFY(edit::setGradeNode(s, a, mixer).ok);
        QCOMPARE(findGradeNode(clip(a).grade, mixer.key)->blend, std::vector<std::string>{"multiply"});
    }

    void gradeGraphKeepsItsPlace() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        Clip c = makeGeneratorClip(p, "color", 30);
        c.effects = {makeEffect(p, "color_correct"), makeEffect(p, "posterize"), makeEffect(p, "curves"), makeEffect(p, "gaussian_blur")};
        QVERIFY(edit::overwrite(p, s, {TrackKind::Video, 0}, c).ok);
        const Id id = s.videoTracks[0].clips[0].id;
        auto clip = [&]() -> Clip& { return *edit::clipById(*p.active(), id); };
        auto types = [&](const std::vector<Effect>& fx) {
            std::string out;
            for (const Effect& e : fx) out += e.type + (e.node ? "@" + std::to_string(e.node) : std::string()) + " ";
            return out;
        };
        // Converted: what runs between two colour effects is a node too (so the graph, where the first ran, renders the
        // same); what comes after them stays outside.
        QVERIFY(edit::convertToNodes(s, id).ok);
        QCOMPARE(types(clip().effects), std::string("color_correct@1 posterize@2 curves@3 gaussian_blur "));
        // Shared, and moved out of a node: the graph still runs before the blur.
        Id shared = 0;
        QVERIFY(edit::shareGradeNode(p, s, id, 1, "Look", &shared).ok);
        QVERIFY(edit::moveEffectToNode(p, s, id, clip().effects[0].id, 0).ok);  // the posterize, out after the graph
        QCOMPARE(types(clip().effects), std::string("curves@3 posterize gaussian_blur "));
        QVERIFY(edit::moveEffectToNode(p, s, id, clip().effects[0].id, 0).ok);  // the curves: no own node effects left
        QCOMPARE(types(clip().effects), std::string("grade_node@1 curves posterize gaussian_blur "));  // held in place
        // Flattened with only a shared node's effects: they come back where the graph ran.
        QVERIFY(edit::flattenGrade(p, s, id).ok);
        QCOMPARE(types(clip().effects), std::string("color_correct curves posterize gaussian_blur "));
        // A shared node shown twice, flattened: each copy its own id, none the shared node's.
        QVERIFY(edit::convertToNodes(s, id).ok);
        QVERIFY(edit::useSharedNode(p, s, id, shared).ok);
        QVERIFY(edit::useSharedNode(p, s, id, shared).ok);
        QVERIFY(edit::flattenGrade(p, s, id).ok);
        {
            std::set<Id> ids;
            int copies = 0;
            for (const Effect& e : clip().effects) {
                QVERIFY(ids.insert(e.id).second);
                QVERIFY(e.id != findSharedNode(s, shared)->effects.at(0).id);
                copies += e.type == "color_correct";
            }
            QCOMPARE(copies, 3);  // (its own, from the earlier flatten, and the two)
        }
        clip().effects = {makeEffect(p, "color_correct"), makeEffect(p, "curves"), makeEffect(p, "posterize"), makeEffect(p, "gaussian_blur")};
        // A node's window goes onto its effects when flattened.
        QVERIFY(edit::convertToNodes(s, id).ok);
        QVERIFY(edit::setGradeNodeParams(p, s, id, 1, {{"mask.shape", 2}}).ok);
        QVERIFY(edit::flattenGrade(p, s, id).ok);
        QCOMPARE(clip().effects[0].p("mask.shape", 0), 2.0);
        // Layer mixer inputs keep their blend modes when one goes, and a mixer's input past the next is refused.
        clip().effects = {makeEffect(p, "color_correct")};
        QVERIFY(edit::convertToNodes(s, id).ok);
        int a = 0, b = 0;
        QVERIFY(edit::addGradeNode(p, s, id, edit::NodeHow::Layer, 1, &a).ok);
        QVERIFY(edit::addGradeNode(p, s, id, edit::NodeHow::Layer, 1, &b).ok);
        int mixer = 0;
        for (const GradeNode& n : clip().grade.nodes)
            if (n.kind == "layer") mixer = n.key;
        GradeNode m = *findGradeNode(clip().grade, mixer);
        m.blend = {"multiply", "screen"};
        QVERIFY(edit::setGradeNode(s, id, m).ok);
        QVERIFY(!edit::connectGradeNodes(s, id, {0, mixer, 9, false}).ok);
        QVERIFY(edit::removeGradeNode(p, s, id, a).ok);
        QCOMPARE(findGradeNode(clip().grade, mixer)->blend, std::vector<std::string>{"screen"});
        QCOMPARE(gradeLinkInto(clip().grade, mixer, 1)->from, b);
        // A key mixer left with no keys goes.
        int k = 0;
        QVERIFY(edit::addKeyMixer(s, id, {b}, 1, &k).ok);
        QVERIFY(edit::removeGradeNode(p, s, id, b).ok);
        QVERIFY(!findGradeNode(clip().grade, k));
        QVERIFY(validGrade(clip().grade));
        // Presets hold a stack: a node's settings dropped, its effects outside any node.
        EffectPreset preset;
        preset.effects = clip().effects;
        preset.effects.push_back(makeEffect(p, "grade_node"));
        preset.effects.back().node = 1;
        Clip plain = makeGeneratorClip(p, "color", 10);
        QCOMPARE(applyPreset(p, plain, preset), int(clip().effects.size()));
        for (const Effect& e : plain.effects) QVERIFY(e.node == 0 && e.type != "grade_node");
        // Nested: the shared node goes into the compound's sequence with the clip.
        QVERIFY(edit::shareGradeNode(p, s, id, 1, "Look", &shared).ok);
        QCOMPARE(sharedNodesUsed(s, clip()).size(), size_t(1));
        QVERIFY(edit::addGradeVersion(p, s, id, "Bare", true).ok);
        QCOMPARE(sharedNodesUsed(s, clip()).size(), size_t(1));  // (from the version put aside)
        QVERIFY(edit::switchGradeVersion(s, id, 0).ok);
        // Pasted from another project: a fresh id for its shared node, which the pasted clip shows.
        Project other = makeDefaultProject();
        other.nextId = 5;
        const auto items = edit::copyClips(s, {id});
        QVERIFY(edit::pasteClips(other, *other.active(), items, 0, false).ok);
        const Sequence& os = *other.active();
        QCOMPARE(os.sharedNodes.size(), size_t(1));
        QVERIFY(os.sharedNodes[0].id != shared && os.sharedNodes[0].id < other.nextId);
        QCOMPARE(findGradeNode(os.videoTracks[0].clips[0].grade, 1)->shared, os.sharedNodes[0].id);
        QVERIFY(edit::makeCompound(p, *p.active(), {id}, "Nest").ok);
        const Sequence* nest = nullptr;
        for (const Sequence& q : p.sequences)
            if (q.name == "Nest") nest = &q;
        QVERIFY(nest && nest->sharedNodes.size() == 1 && nest->sharedNodes[0].id == shared);
        // A graph that does not hold together is read as its stack.
        Project broken;
        QVERIFY(projectFromJson(projectToJson(p), broken));
        Clip* inNest = nullptr;
        for (Sequence& q : broken.sequences)
            if (q.name == "Nest") inNest = &q.videoTracks[0].clips[0];
        QVERIFY(inNest && !inNest->grade.empty());
        inNest->grade.links.clear();  // (the output unfed)
        Project again;
        QVERIFY(projectFromJson(projectToJson(broken), again));
        for (const Sequence& q : again.sequences)
            if (q.name == "Nest") {
                QVERIFY(q.videoTracks[0].clips[0].grade.empty());
                QCOMPARE(q.videoTracks[0].clips[0].effects.at(0).type, std::string("color_correct"));
                QCOMPARE(q.videoTracks[0].clips[0].effects.at(0).node, 0);
            }
    }

    void colorGroups() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        std::vector<Id> clips;
        for (int i = 0; i < 3; ++i) {
            Clip c = makeGeneratorClip(p, "color", 10);
            c.start = i * 10;
            QVERIFY(edit::overwrite(p, s, {TrackKind::Video, 0}, c).ok);
            clips.push_back(s.videoTracks[0].clips.back().id);
        }
        Clip own = *edit::clipById(s, clips[1]);
        // A group of the first two, named by itself; nothing selected refused.
        QVERIFY(!edit::makeColorGroup(p, s, {}, "").ok);
        Id g1 = 0;
        QVERIFY(edit::makeColorGroup(p, s, {clips[0], clips[1]}, "", &g1).ok);
        QVERIFY(g1);
        const ColorGroup* g = findColorGroup(s, g1);
        QVERIFY(g && g->name == "Group 1" && g->postId && g->postId != g->id);
        QCOMPARE(colorGroupMembers(s, g1), (std::vector<Id>{clips[0], clips[1]}));
        QCOMPARE(colorGroupOf(s, *edit::clipById(s, clips[2])), (const ColorGroup*)nullptr);
        // Its grades are effect chains the Inspector edits like any other; the clip's grade sits between them.
        edit::effectChain(s, g1)->push_back(makeEffect(p, "color_correct"));
        edit::effectChain(s, g->postId)->push_back(makeEffect(p, "invert"));
        edit::clipById(s, clips[1])->effects.push_back(makeEffect(p, "blur"));
        QVERIFY(edit::ownedEffect(s, g->postId, g->post[0].id));
        const auto chain = gradeChain(s, *edit::clipById(s, clips[1]));
        QCOMPARE(chain.size(), size_t(3));
        QVERIFY(chain[0]->type == "color_correct" && chain[1]->type == "blur" && chain[2]->type == "invert");
        QCOMPARE(gradeChain(s, *edit::clipById(s, clips[2])).size(), size_t(0));
        // A second group takes a clip from the first; joining, leaving, renaming.
        Id g2 = 0;
        QVERIFY(edit::makeColorGroup(p, s, {clips[1], clips[2]}, "Exteriors", &g2).ok);
        QCOMPARE(colorGroupMembers(s, g1), std::vector<Id>{clips[0]});
        QCOMPARE(colorGroupMembers(s, g2).size(), size_t(2));
        QVERIFY(edit::addToColorGroup(s, {clips[0]}, g2).ok);
        QVERIFY(!edit::addToColorGroup(s, {clips[0]}, g2).ok);  // already in it
        QVERIFY(!edit::addToColorGroup(s, {clips[0]}, 999999).ok);
        QVERIFY(edit::removeFromColorGroup(s, {clips[0]}).ok);
        QVERIFY(!edit::removeFromColorGroup(s, {clips[0]}).ok);
        QVERIFY(edit::renameColorGroup(s, g2, "Night Exteriors").ok);
        // Kept with the project, and its ids counted (new ids never clash with them).
        const std::string file = (QDir::tempPath() + "/montage-colour-groups.montage").toStdString();
        QVERIFY(saveProject(p, file));
        Project back;
        QVERIFY(loadProject(file, back));
        QFile::remove(QString::fromStdString(file));
        QCOMPARE(back.active()->colorGroups, s.colorGroups);
        QCOMPARE(edit::clipById(*back.active(), clips[1])->colorGroup, g2);
        QVERIFY(back.nextId > findColorGroup(s, g1)->post[0].id && back.nextId > findColorGroup(s, g2)->postId);
        // Deleting a group leaves its clips with their own grades.
        QVERIFY(edit::deleteColorGroup(s, g2).ok);
        QCOMPARE(s.colorGroups.size(), size_t(1));
        QCOMPARE(edit::clipById(s, clips[1])->colorGroup, Id(0));
        QCOMPARE(edit::clipById(s, clips[1])->effects.size(), own.effects.size() + 1);
        QVERIFY(!edit::deleteColorGroup(s, g2).ok);
    }

    void spellChecking() {
        QCOMPARE(SpellChecker::dictionaryFor("en_GB"), std::string("en-GB"));
        QCOMPARE(SpellChecker::dictionaryFor("en-AU"), std::string("en-GB"));
        QCOMPARE(SpellChecker::dictionaryFor("eng"), std::string("en-US"));
        QCOMPARE(SpellChecker::dictionaryFor("fr"), std::string());
        QVERIFY(!SpellChecker::forLanguage("fr"));
        const SpellChecker* us = SpellChecker::forLanguage("en");
        const SpellChecker* uk = SpellChecker::forLanguage("en-GB");
        QVERIFY(us && uk && us != uk);
        QVERIFY2(us->size() > 80000, qPrintable(QString::number(us->size())));
        QCOMPARE(SpellChecker::forLanguage("en-US"), us);  // loaded once
        // Case: as listed, capitalised (a sentence's first word) or in capitals; a name never in lower case.
        for (const char* w : {"the", "The", "THE", "Paris", "PARIS", "don't", "editor's", "editors'"}) QVERIFY2(us->correct(w), w);
        QVERIFY(us->correct("it\xe2\x80\x99s"));  // a typographic apostrophe
        for (const char* w : {"paris", "teh", "recieve", "accomodate", "Montaj"}) QVERIFY2(!us->correct(w), w);
        // American and British spellings, British with Oxford -ize too.
        QVERIFY(!us->correct("colour") && us->correct("color"));
        QVERIFY(uk->correct("colour") && !uk->correct("color"));
        QVERIFY(uk->correct("organise") && uk->correct("organize"));
        // Suggestions, best first, in the word's case.
        QCOMPARE(us->suggest("teh").at(0), std::string("the"));
        QCOMPARE(us->suggest("Teh").at(0), std::string("The"));
        QCOMPARE(us->suggest("recieve").at(0), std::string("receive"));
        QCOMPARE(us->suggest("accomodate").at(0), std::string("accommodate"));
        QCOMPARE(us->suggest("paris").at(0), std::string("Paris"));
        QCOMPARE(us->suggest("RECIEVE").at(0), std::string("RECEIVE"));
        const auto alot = us->suggest("alot");
        QVERIFY(std::find(alot.begin(), alot.end(), "a lot") != alot.end());
        QCOMPARE(uk->suggest("colur").at(0), std::string("colour"));
        // A text: positions in UTF-16 units; acronyms, numbers, addresses and hyphenated words' good parts left alone.
        const QString text = QStringLiteral("Teh editor\u2019s cut \u2014 well-knwon and NASA-approved; see https://montage.example/x, "
                                            "mail a@b.com, export mp4 files.");
        const auto found = us->check(text, {}, true);
        QCOMPARE(found.size(), size_t(2));
        QCOMPARE(found[0].word, std::string("Teh"));
        QCOMPARE(found[0].start, 0);
        QCOMPARE(found[0].length, 3);
        QCOMPARE(found[0].suggestions.at(0), std::string("The"));
        QCOMPARE(found[1].word, std::string("knwon"));
        QCOMPARE(found[1].start, int(text.indexOf("knwon")));
        QCOMPARE(found[1].suggestions.at(0), std::string("known"));
        QVERIFY(us->check(text, {}, false, false).size() == 2);  // NASA is listed anyway
        QCOMPARE(us->check(QStringLiteral("We met the ABCD team.")).size(), size_t(0));
        QCOMPARE(us->check(QStringLiteral("We met the ABCD team."), {}, false, false).size(), size_t(1));
        // The project's words are right, terms of several words word by word, in any case.
        const auto mine = us->check(std::string("Kokoro reads it to Montaj and kokoro's fans."), {"Kokoro TTS"});
        QCOMPARE(mine.size(), size_t(1));
        QCOMPARE(mine[0].word, std::string("Montaj"));
        QVERIFY(us->correct("Montaj", {"Montaj"}));
        // Learn and Forget keep the vocabulary.
        Project p;
        QVERIFY(learnWord(p, "Montaj"));
        QVERIFY(!learnWord(p, "montaj"));
        QCOMPARE(p.vocabulary.size(), size_t(1));
        QVERIFY(us->check(std::string("Montaj"), p.vocabulary).empty());
        QVERIFY(forgetWord(p, "MONTAJ"));
        QVERIFY(!forgetWord(p, "Montaj"));
        QVERIFY(p.vocabulary.empty());
    }

    void correctingTranscripts() {
        auto w = [](double a, double b, const char* t) { return TranscriptWord{a, b, t, 0.5f}; };
        Transcript t;
        t.language = "en";
        TranscriptSegment seg;
        seg.words = {w(0, 0.2, "My"), w(0.25, 0.5, "name"), w(0.55, 0.7, "is"), w(1.0, 1.4, "Jon"), w(1.5, 2.0, "Smyth."),
                     w(2.5, 2.8, "from"), w(2.9, 3.4, "Montaj.")};
        t.segments.push_back(seg);
        // "Jon Smyth." to "John Smith.": the span kept, split by length (4 : 6), what was heard kept.
        QVERIFY(correctWords(t, 3, 4, "John Smith."));
        const auto& ws = t.segments[0].words;
        QCOMPARE(ws.size(), size_t(7));
        QCOMPARE(ws[3].text, std::string("John"));
        QCOMPARE(ws[4].text, std::string("Smith."));
        QCOMPARE(ws[3].start, 1.0);
        QCOMPARE(ws[4].end, 2.0);
        QVERIFY(std::fabs(ws[3].end - 1.4) < 1e-9);  // 4 of 10 letters of the 1 s span
        QCOMPARE(ws[3].original, std::string("Jon Smyth."));
        QCOMPARE(t.segments[0].text, std::string("My name is John Smith. from Montaj."));
        QVERIFY(ws[3].probability == 1.0f);
        // Correcting part of a correction takes all of it, still remembering what was heard.
        QVERIFY(correctWords(t, 4, 4, "Jonathan"));
        QCOMPARE(t.segments[0].words.size(), size_t(6));
        QCOMPARE(t.segments[0].words[3].text, std::string("Jonathan"));
        QCOMPARE(t.segments[0].words[3].original, std::string("Jon Smyth."));
        // Saved and read back with it.
        Transcript back;
        QVERIFY(transcriptFromJson(transcriptToJson(t), back));
        QCOMPARE(back.segments[0].words[3].original, std::string("Jon Smyth."));
        // Revert: as heard, over the same span.
        QVERIFY(!revertCorrection(t, 1));
        QVERIFY(revertCorrection(t, 3));
        QCOMPARE(t.segments[0].text, std::string("My name is Jon Smyth. from Montaj."));
        QVERIFY(t.segments[0].words[3].original.empty() && t.segments[0].words[4].end == 2.0);
        QVERIFY(correctWords(t, 0, 0, "Our"));
        QVERIFY(correctWords(t, 6, 6, "Montage."));
        QCOMPARE(revertAllCorrections(t), 2);
        QVERIFY(!correctWords(t, 2, 1, "x") && !correctWords(t, 0, 9, "x") && !correctWords(t, 0, 0, "  "));
        // Replace in every transcript: whole words, punctuation kept.
        Project p = makeDefaultProject();
        for (const char* tail : {"Smyth.", "smyth,"}) {
            MediaItem m;
            m.id = p.newId();
            m.name = tail;
            auto tt = std::make_shared<Transcript>(t);
            tt->segments[0].words[4].text = tail;
            m.transcript = tt;
            p.media.push_back(m);
        }
        QCOMPARE(replaceInTranscripts(p, "smyth", "Smith"), 2);
        QCOMPARE(p.media[0].transcript->segments[0].words[4].text, std::string("Smith."));
        QCOMPARE(p.media[1].transcript->segments[0].words[4].text, std::string("Smith,"));
        QCOMPARE(p.media[1].transcript->segments[0].words[4].original, std::string("smyth,"));
        QCOMPARE(replaceInTranscripts(p, "Jon Smith", "John Smith"), 2);  // two words
        QCOMPARE(p.media[0].transcript->segments[0].words[3].text, std::string("John"));
        QCOMPARE(replaceInTranscripts(p, "Smit", "x"), 0);  // whole words only
        // The vocabulary: near misses found, exact ones not, and the prompt for speech-to-text.
        const auto near = vocabularySuggestions(p, {"Montage", "Smith", "Kokoro TTS", "TV"});
        QCOMPARE(near.size(), size_t(2));  // "Montaj." in both
        QCOMPARE(near[0].heard, std::string("Montaj."));
        QCOMPARE(near[0].term, std::string("Montage"));
        QCOMPARE(near[0].first, size_t(6));
        QCOMPARE(applyVocabularySuggestions(p, near), 2);
        QCOMPARE(p.media[0].transcript->segments[0].words[6].text, std::string("Montage."));  // its full stop kept
        QCOMPARE(p.media[0].transcript->segments[0].words[6].original, std::string("Montaj."));
        QVERIFY(vocabularySuggestions(p, {"Montage"}).empty());
        {  // a term of two words matches two words
            Project q;
            MediaItem m;
            m.id = q.newId();
            auto tt = std::make_shared<Transcript>();
            TranscriptSegment sg;
            sg.words = {w(0, 1, "using"), w(1, 2, "Kokoro"), w(2, 3, "TDS,"), w(3, 4, "today")};
            tt->segments.push_back(sg);
            m.transcript = tt;
            q.media.push_back(m);
            const auto two = vocabularySuggestions(q, {"Kokoro TTS"});
            QCOMPARE(two.size(), size_t(1));
            QCOMPARE(two[0].first, size_t(1));
            QCOMPARE(two[0].last, size_t(2));
            QCOMPARE(applyVocabularySuggestions(q, two), 1);
            QCOMPARE(q.media[0].transcript->segments[0].text, std::string("using Kokoro TTS, today"));
        }
        QCOMPARE(vocabularyPrompt({"Montage", " Kokoro  TTS ", ""}), std::string("Glossary: Montage, Kokoro TTS."));
        QCOMPARE(vocabularyPrompt({}), std::string());
        // The project keeps its vocabulary.
        p.vocabulary = {"Montage", "Kokoro TTS"};
        const std::string file = (QDir::tempPath() + "/montage-vocabulary.montage").toStdString();
        QVERIFY(saveProject(p, file));
        Project loaded;
        QVERIFY(loadProject(file, loaded));
        QCOMPARE(loaded.vocabulary, p.vocabulary);
        QFile::remove(QString::fromStdString(file));
    }

    void fillerWordsInManyLanguages() {
        // Hesitations by language; with none known, only sounds that are no word anywhere.
        QVERIFY(isFillerWord("Euh,", "fr") && isFillerWord("euh"));
        QVERIFY(isFillerWord("äh", "de") && isFillerWord("Ähm."));
        QVERIFY(isFillerWord("er", "en") && !isFillerWord("er", "de") && !isFillerWord("er"));  // German "he"
        QVERIFY(isFillerWord("ehm", "it") && isFillerWord("yyy", "pl") && isFillerWord("ээ", "ru"));
        QVERIFY(isFillerWord("えーと") && isFillerWord("嗯", "zh") && isFillerWord("으음", "ko"));
        QVERIFY(!isFillerWord("este", "es") && !isFillerWord("ну", "ru"));  // words: discourse fillers only
        QVERIFY(isFillerWord("um", "en-GB"));  // a region is fine
        auto w = [](double a, double b, const char* t) { return TranscriptWord{a, b, t, 1}; };
        // "It was, like, huge." / "I like it" / "It's good, you know." / "So [pause] like [pause] we".
        const std::vector<TranscriptWord> words = {w(0.0, 0.2, "It"),    w(0.25, 0.4, "was,"), w(0.45, 0.6, "like,"), w(0.65, 0.9, "huge."),
                                                   w(1.5, 1.6, "I"),     w(1.65, 1.8, "like"), w(1.85, 2.0, "it."),
                                                   w(3.0, 3.2, "It's"),  w(3.25, 3.5, "good,"), w(3.55, 3.7, "you"), w(3.75, 3.9, "know."),
                                                   w(5.0, 5.2, "So"),    w(5.6, 5.8, "like"), w(6.2, 6.4, "we"),
                                                   w(7.0, 7.2, "Okay"),  w(7.25, 7.4, "so"), w(7.45, 7.7, "today")};
        FillerOptions o;
        o.language = "en";
        std::vector<bool> m = fillerWordMask(words, o);
        QVERIFY(std::none_of(m.begin(), m.end(), [](bool b) { return b; }));
        o.discourse = true;
        m = fillerWordMask(words, o);
        QVERIFY(m[2]);              // "was, like, huge"
        QVERIFY(!m[5]);             // "I like it" is no filler
        QVERIFY(m[9] && m[10]);     // ", you know."
        QVERIFY(m[12]);             // pauses either side
        QVERIFY(!m[14] && !m[15]);  // "okay so" is not one of them...
        o.custom = {"okay so"};
        m = fillerWordMask(words, o);
        QVERIFY(m[14] && m[15] && !m[16]);  // ...unless the editor says so, set off or not
        // A phrase is one cut, to the next word when it follows closely.
        const auto ranges = fillerWordRanges(words, 100, o);
        QVERIFY(std::find(ranges.begin(), ranges.end(), FrameRange(355, 390)) != ranges.end());
        QVERIFY(std::find(ranges.begin(), ranges.end(), FrameRange(700, 745)) != ranges.end());
        // Another language's discourse fillers: French "genre" set off.
        const std::vector<TranscriptWord> fr = {w(0, 0.3, "C'était,"), w(0.35, 0.6, "genre,"), w(0.65, 1.0, "énorme.")};
        FillerOptions ofr;
        ofr.language = "fr";
        ofr.discourse = true;
        QVERIFY(fillerWordMask(fr, ofr)[1]);
        // The project keeps its own filler words.
        Project p = makeDefaultProject();
        p.fillerWords = {"okay so", "you see"};
        const std::string path = (QDir::tempPath() + "/montage-fillers.montage").toStdString();
        QVERIFY(saveProject(p, path));
        Project back;
        QVERIFY(loadProject(path, back));
        QCOMPARE(back.fillerWords, p.fillerWords);
        QFile::remove(QString::fromStdString(path));
    }

    void transcriptsCaptionsAndSearch() {
        Transcript t;
        t.language = "en";
        t.model = "tiny.en";
        TranscriptSegment a;
        a.start = 0.5;
        a.end = 4.0;
        a.text = "And so, my fellow Americans, ask not";
        const char* words[] = {"And", "so,", "my", "fellow", "Americans,", "ask", "not"};
        for (int i = 0; i < 7; ++i) a.words.push_back({0.5 + i * 0.5, 0.9 + i * 0.5, words[i], 0.9f});
        TranscriptSegment b;
        b.start = 6.0;  // a pause before this one
        b.end = 8.0;
        b.text = "what your country can do for you.";
        const char* words2[] = {"what", "your", "country", "can", "do", "for", "you."};
        for (int i = 0; i < 7; ++i) b.words.push_back({6.0 + i * 0.25, 6.2 + i * 0.25, words2[i], 0.8f});
        t.segments = {a, b};
        QCOMPARE(t.wordCount(), size_t(14));
        QCOMPARE(QString::fromStdString(t.text()), QString("And so, my fellow Americans, ask not what your country can do for you."));

        // JSON round trip.
        Transcript back;
        QVERIFY(transcriptFromJson(transcriptToJson(t), back));
        QCOMPARE(back, t);

        // Cues: at most 20 characters, never across the pause.
        auto cues = transcriptCues(t, 20, 6.0);
        QVERIFY(cues.size() >= 3);
        for (const Cue& c : cues) {
            QVERIFY2(c.text.size() <= 20, c.text.c_str());
            QVERIFY(c.end > c.start);
        }
        QVERIFY(std::none_of(cues.begin(), cues.end(), [](const Cue& c) { return c.start < 4.0 && c.end > 6.0; }));
        const std::string srt = cuesToSrt(cues, 3600);
        QVERIFY2(srt.rfind("1\n01:00:00,500 --> ", 0) == 0, srt.c_str());
        QVERIFY(srt.find("\n2\n") != std::string::npos);
        QVERIFY(cuesToVtt(cues).rfind("WEBVTT\n\n00:00:00.500 --> ", 0) == 0);

        // Phrase search: whole words, ignoring case and punctuation, across segments.
        auto hits = findPhrase(t, "Ask NOT what");
        QCOMPARE(hits.size(), size_t(1));
        QCOMPARE(hits[0].first, 3.0);
        QCOMPARE(hits[0].second, 6.2);
        QCOMPARE(findPhrase(t, "for you").size(), size_t(1));
        QVERIFY(findPhrase(t, "country can't").empty());
        QVERIFY(findPhrase(t, "").empty());

        // Stored on media items and saved with the project.
        Project p = makeDefaultProject();
        MediaItem m;
        m.id = p.newId();
        m.name = "interview";
        m.transcript = std::make_shared<const Transcript>(t);
        p.media.push_back(m);
        Project loaded;
        std::string err;
        QVERIFY2(projectFromJson(projectToJson(p), loaded, &err), err.c_str());
        QVERIFY(loaded.media.at(0).transcript);
        QCOMPARE(*loaded.media.at(0).transcript, t);
    }

    void keyframeInterpolation() {
        Param p(5);
        QCOMPARE(p.at(100), 5.0);
        p.addKey(0, 0);
        p.addKey(10, 10);
        QCOMPARE(p.at(-5), 0.0);
        QCOMPARE(p.at(5), 5.0);
        QCOMPARE(p.at(20), 10.0);
        p.keys[0].interp = Interp::Hold;
        QCOMPARE(p.at(9), 0.0);
        p.keys[0].interp = Interp::Smooth;
        QVERIFY(p.at(2) < 2.0);  // eases in
        QCOMPARE(p.at(5), 5.0);  // symmetric midpoint
        p.set(10, 20);           // replaces existing key
        QCOMPARE(p.keys.size(), size_t(2));
        QCOMPARE(p.at(10), 20.0);
        QVERIFY(p.removeKey(0));
        QVERIFY(p.removeKey(10));
        QCOMPARE(p.at(3), 20.0);  // last value becomes static
    }

    void easingCurves() {
        // Each easing's "in" curve, written out here, with "out" its mirror and "in and out" the two halves joined.
        const double s = 1.70158;
        auto bounceOut = [](double u) {
            if (u < 1 / 2.75) return 7.5625 * u * u;
            if (u < 2 / 2.75) return 7.5625 * (u - 1.5 / 2.75) * (u - 1.5 / 2.75) + 0.75;
            if (u < 2.5 / 2.75) return 7.5625 * (u - 2.25 / 2.75) * (u - 2.25 / 2.75) + 0.9375;
            return 7.5625 * (u - 2.625 / 2.75) * (u - 2.625 / 2.75) + 0.984375;
        };
        const std::function<double(double)> in[] = {
            [](double u) { return (std::pow(2.0, 10 * u) - 1) / 1023; },
            [](double u) { return 1 - std::log10(10 - 9 * u); },
            [](double u) { return 1 - std::cos(u * M_PI / 2); },
            [](double u) { return 1 - std::sqrt(1 - u * u); },
            [s](double u) { return u * u * ((s + 1) * u - s); },
            [](double u) { return u == 0 ? 0.0 : -std::pow(2.0, 10 * u - 10) * std::sin((10 * u - 10.75) * 2 * M_PI / 3); },
            [bounceOut](double u) { return 1 - bounceOut(1 - u); }};
        const char* families[] = {"expo", "log", "sine", "circ", "back", "elastic", "bounce"};
        for (int f = 0; f < 7; ++f)
            for (int form = 0; form < 3; ++form) {
                const Interp interp = Interp(int(Interp::ExpoIn) + 3 * f + form);
                // Its name, and the name read back.
                const std::string name = std::string(families[f]) + (form == 0 ? "_in" : form == 1 ? "_out" : "_in_out");
                QCOMPARE(std::string(interpName(interp)), name);
                Interp back = Interp::Linear;
                QVERIFY(interpFromName(name, back) && back == interp);
                QVERIFY(isEasing(interp));
                // From 0 at frame 0 to 1 at frame 10: the curve at the 11 frames, within 1e-6.
                Param p;
                p.addKey(0, 0, interp);
                p.addKey(10, 1);
                for (int j = 0; j <= 10; ++j) {
                    const double u = j / 10.0;
                    const double want = form == 0 ? in[f](u) : form == 1 ? 1 - in[f](1 - u) : u < 0.5 ? in[f](2 * u) / 2 : 1 - in[f](2 - 2 * u) / 2;
                    QVERIFY2(std::fabs(p.at(j) - want) < 1e-6, qPrintable(QString("%1 at %2: %3, not %4").arg(name.c_str()).arg(u).arg(p.at(j)).arg(want)));
                    QVERIFY(std::fabs(easeCurve(interp, u) - want) < 1e-6);
                }
            }
        for (Interp i : {Interp::Linear, Interp::Hold, Interp::Smooth, Interp::Bezier}) QVERIFY(!isEasing(i));
        Interp none = Interp::Hold;
        QVERIFY(!interpFromName("ease_sideways", none) && none == Interp::Hold);
        QCOMPARE(allInterps().size(), size_t(25));
        // Kept as itself in a saved project, and a speed curve through one integrates to its average.
        Project pr;
        Sequence& sq = pr.sequences.emplace_back();
        sq.id = pr.newId();
        pr.activeSequence = sq.id;
        sq.videoTracks.emplace_back();
        Clip c;
        c.id = pr.newId();
        c.duration = 20;
        c.motion = makeEffect(pr, "transform");
        c.motion.params["opacity"].addKey(0, 0, Interp::ElasticOut);
        c.motion.params["opacity"].addKey(10, 100, Interp::BounceInOut);
        c.motion.params["opacity"].addKey(19, 50);
        sq.videoTracks[0].clips.push_back(c);
        Project back;
        QVERIFY(projectFromJson(projectToJson(pr), back));
        const Param& op = back.active()->videoTracks.at(0).clips.at(0).motion.params.at("opacity");
        QCOMPARE(op.keys.at(0).interp, Interp::ElasticOut);
        QCOMPARE(op.keys.at(1).interp, Interp::BounceInOut);
        QCOMPARE(op.keys.at(2).interp, Interp::Linear);
    }

    void keyframeStretchCore() {
        // Keys at 10, 20 and 30 stretched to twice as long about 10: at 10, 30 and 50, their handles twice as long in
        // time and the same in value; a key outside the stretch stays.
        Param p;
        p.addKey(0, 5);
        p.addKey(10, 0, Interp::Bezier);
        p.addKey(20, 50, Interp::Bezier);
        p.addKey(30, 100);
        p.keys[1].outDt = 3, p.keys[1].outDv = 10;
        p.keys[2].inDt = -2, p.keys[2].inDv = -4, p.keys[2].outDt = 4, p.keys[2].outDv = 8;
        QVERIFY(scaleKeys(p, {10, 20, 30}, 10, 2.0, 99));
        QCOMPARE(p.keys.size(), size_t(4));
        QCOMPARE(p.keys[0].t, FrameTime(0));
        QCOMPARE(p.keys[1].t, FrameTime(10));
        QCOMPARE(p.keys[2].t, FrameTime(30));
        QCOMPARE(p.keys[3].t, FrameTime(50));
        QCOMPARE(p.keys[1].outDt, 6.0);
        QCOMPARE(p.keys[1].outDv, 10.0);
        QCOMPARE(p.keys[2].inDt, -4.0);
        QCOMPARE(p.keys[2].outDt, 8.0);
        QCOMPARE(p.keys[2].outDv, 8.0);
        QCOMPARE(p.at(50), 100.0);
        // Squeezed back to half: where they were (to the frame).
        QVERIFY(scaleKeys(p, {10, 30, 50}, 10, 0.5, 99));
        QCOMPARE(p.keys[2].t, FrameTime(20));
        QCOMPARE(p.keys[3].t, FrameTime(30));
        // Refused, nothing changed: past the end, onto a key that stays, into each other, or by nothing.
        const Param before = p;
        QVERIFY(!scaleKeys(p, {20, 30}, 10, 6.0, 99));     // 30 to 130
        QVERIFY(!scaleKeys(p, {20, 30}, 30, 4.0, 99));     // 20 to -10
        QVERIFY(!scaleKeys(p, {10, 20}, 0, 3.0, 99));     // 20 to 60, past 30 that stays
        QVERIFY(!scaleKeys(p, {10, 20, 30}, 10, 0.01, 99));  // all onto frame 10
        QVERIFY(!scaleKeys(p, {10, 20}, 10, 0.0, 99));
        QVERIFY(!scaleKeys(p, {10, 20}, 10, -1.0, 99));
        QVERIFY(!scaleKeys(p, {11}, 10, 2.0, 99));         // no key there
        QVERIFY(p == before);
    }

    void effectDefaults() {
        Project p;
        Effect cc = makeEffect(p, "color_correct");
        QCOMPARE(cc.p("saturation", 0), 1.0);
        Effect ck = makeEffect(p, "chroma_key");
        QCOMPARE(ck.p("key.g", 0), 1.0);
        Effect title = makeEffect(p, "title");
        QCOMPARE(QString::fromStdString(title.s("text")), QString("Title"));
        QVERIFY(findEffectInfo("gaussian_blur"));
        QVERIFY(!effectsInCategory(EffectCategory::VideoTransition).empty());
    }

    void timecode() {
        Rational f30{30, 1};
        QCOMPARE(QString::fromStdString(formatTimecode(0, f30)), QString("00:00:00:00"));
        QCOMPARE(QString::fromStdString(formatTimecode(30 * 3661 + 7, f30)), QString("01:01:01:07"));
        Rational df{30000, 1001};
        // Drop-frame skips ;00 and ;01 at the start of each minute except every tenth.
        QCOMPARE(QString::fromStdString(formatTimecode(1800, df)), QString("00:01:00;02"));
        QCOMPARE(QString::fromStdString(formatTimecode(17982, df)), QString("00:10:00;00"));
        FrameTime t = 0;
        QVERIFY(parseTimecode("00:01:00;02", df, t));
        QCOMPARE(t, FrameTime(1800));
        QVERIFY(parseTimecode("01:01:01:07", f30, t));
        QCOMPARE(t, FrameTime(30 * 3661 + 7));
        QVERIFY(parseTimecode("2.5s", f30, t));
        QCOMPARE(t, FrameTime(75));
        QVERIFY(parseTimecode("1:00", f30, t));  // SS:FF
        QCOMPARE(t, FrameTime(30));
        QVERIFY(parseTimecode("120", f30, t));
        QCOMPARE(t, FrameTime(120));
        QVERIFY(!parseTimecode("abc", f30, t));
        // Too long for any sequence (from OSC or an imported review): refused, not thrown or overflowed.
        QVERIFY(!parseTimecode("99999999999999999999:00", f30, t));
        QVERIFY(!parseTimecode("9999999999:00:00:00", f30, t));
        QVERIFY(!parseTimecode("1e300s", f30, t));
        QVERIFY(!parseTimecode("99999999999999999999", f30, t));
        QVERIFY(parseTimecode("999999999:00:00:00", f30, t));
        QCOMPARE(t, FrameTime(999999999LL * 3600 * 30));
        // Round trip across a range of frames.
        for (FrameTime f : {0, 1, 1799, 1800, 1801, 17981, 17982, 107892})
            QVERIFY(parseTimecode(formatTimecode(f, df), df, t) && t == f);
    }

    void overwriteSplitsAndTrims() {
        Fixture fx;
        Id a = fx.put(V1, 0, 100);
        fx.put(V1, 40, 20, 300);
        auto& clips = fx.v1().clips;
        QCOMPARE(clips.size(), size_t(3));
        QCOMPARE(clips[0].id, a);
        QCOMPARE(clips[0].duration, FrameTime(40));
        QCOMPARE(clips[1].sourceIn, 300.0);
        QCOMPARE(clips[2].start, FrameTime(60));
        QCOMPARE(clips[2].sourceIn, 60.0);  // right remainder keeps source continuity
        QVERIFY(clips[2].id != a);
    }

    void insertRipplesSyncLockedTracks() {
        Fixture fx;
        fx.put(V1, 0, 100);
        Id onV2 = fx.put(V2, 80, 40);
        Clip c = makeClip(fx.p, *fx.p.findMedia(fx.media), TrackKind::Video, fx.s());
        c.start = 50;
        c.duration = 10;
        QVERIFY(insert(fx.p, fx.s(), V1, c).ok);
        auto& v1 = fx.v1().clips;
        QCOMPARE(v1.size(), size_t(3));
        QCOMPARE(v1[0].end(), FrameTime(50));
        QCOMPARE(v1[1].start, FrameTime(50));
        QCOMPARE(v1[2].start, FrameTime(60));
        QCOMPARE(v1[2].sourceIn, 50.0);
        // The V2 clip after the insert point moves with the edit (sync lock).
        const Clip* moved = clipById(fx.s(), onV2);
        QVERIFY(moved);
        QCOMPARE(moved->start, FrameTime(90));
        QCOMPARE(fx.s().duration(), FrameTime(130));
        // Locked tracks don't move.
        Fixture fx2;
        fx2.put(V1, 0, 100);
        Id locked = fx2.put(V2, 80, 40);
        trackAt(fx2.s(), V2)->locked = true;
        QVERIFY(insert(fx2.p, fx2.s(), V1, c).ok);
        QCOMPARE(clipById(fx2.s(), locked)->start, FrameTime(80));
    }

    void placeMediaLinksAudio() {
        Fixture fx;
        auto r = placeMedia(fx.p, fx.s(), fx.media, 10, 30, 90, V1, A1, false);
        QVERIFY(r.ok);
        QCOMPARE(r.created.size(), size_t(2));
        const Clip* v = clipById(fx.s(), r.created[0]);
        const Clip* a = clipById(fx.s(), r.created[1]);
        QCOMPARE(v->duration, FrameTime(60));
        QCOMPARE(v->sourceIn, 30.0);
        QVERIFY(v->linkGroup != 0);
        QCOMPARE(v->linkGroup, a->linkGroup);
        QCOMPARE(linkedClips(fx.s(), v->id).size(), size_t(2));
        // Full-length placement uses the media duration (10 s at 30 fps).
        auto r2 = placeMedia(fx.p, fx.s(), fx.media, 200, 0, -1, V1, A1, false);
        QCOMPARE(clipById(fx.s(), r2.created[0])->duration, FrameTime(300));
    }

    void razorAndRippleDelete() {
        Fixture fx;
        auto r = placeMedia(fx.p, fx.s(), fx.media, 0, 0, 90, V1, A1, false);
        auto r2 = placeMedia(fx.p, fx.s(), fx.media, 90, 0, 60, V1, A1, false);
        QVERIFY(razorAll(fx.p, fx.s(), 30).ok);
        QCOMPARE(fx.v1().clips.size(), size_t(3));
        QCOMPARE(fx.a1().clips.size(), size_t(3));
        // The right halves share a new link group distinct from the left halves.
        const Clip& rv = fx.v1().clips[1];
        const Clip& ra = fx.a1().clips[1];
        QCOMPARE(rv.linkGroup, ra.linkGroup);
        QVERIFY(rv.linkGroup != fx.v1().clips[0].linkGroup);
        // Ripple delete the middle pair: the last clip slides left by 60.
        auto ids = expandLinks(fx.s(), {rv.id});
        QCOMPARE(ids.size(), size_t(2));
        QVERIFY(removeClips(fx.p, fx.s(), ids, true).ok);
        QCOMPARE(fx.v1().clips.size(), size_t(2));
        QCOMPARE(clipById(fx.s(), r2.created[0])->start, FrameTime(30));
        QCOMPARE(clipById(fx.s(), r2.created[1])->start, FrameTime(30));
        (void)r;
    }

    void trimClampsToSourceAndNeighbours() {
        Fixture fx;
        Id a = fx.put(V1, 0, 100, 0);
        Id b = fx.put(V1, 120, 50, 0);
        // Normal trim cannot extend into the next clip.
        auto r = trim(fx.p, fx.s(), a, Edge::Out, 50, TrimMode::Normal);
        QCOMPARE(r.applied, FrameTime(20));
        QCOMPARE(clipById(fx.s(), a)->end(), FrameTime(120));
        // In-point cannot go before source frame 0.
        r = trim(fx.p, fx.s(), b, Edge::In, -500, TrimMode::Normal);
        QCOMPARE(clipById(fx.s(), b)->start, FrameTime(120));
        QCOMPARE(r.applied, FrameTime(0));
        // Shortening the head moves the start and the source in-point.
        r = trim(fx.p, fx.s(), b, Edge::In, 10, TrimMode::Normal);
        QCOMPARE(clipById(fx.s(), b)->start, FrameTime(130));
        QCOMPARE(clipById(fx.s(), b)->sourceIn, 10.0);
        // Ripple trim of the out-point pushes the following clip.
        r = trim(fx.p, fx.s(), a, Edge::Out, -20, TrimMode::Ripple);
        QCOMPARE(clipById(fx.s(), a)->end(), FrameTime(100));
        QCOMPARE(clipById(fx.s(), b)->start, FrameTime(110));
        // Ripple trim of the in-point keeps the clip in place and pulls the rest.
        r = trim(fx.p, fx.s(), a, Edge::In, 10, TrimMode::Ripple);
        QCOMPARE(clipById(fx.s(), a)->start, FrameTime(0));
        QCOMPARE(clipById(fx.s(), a)->duration, FrameTime(90));
        QCOMPARE(clipById(fx.s(), a)->sourceIn, 10.0);
        QCOMPARE(clipById(fx.s(), b)->start, FrameTime(100));
        // Out-point limited by media length (300 frames).
        r = trim(fx.p, fx.s(), b, Edge::Out, 10000, TrimMode::Ripple);
        QCOMPARE(clipById(fx.s(), b)->sourceIn + clipById(fx.s(), b)->sourceExtent(), 300.0);
    }

    void rollSlipSlide() {
        Fixture fx;
        Id a = fx.put(V1, 0, 50, 100);
        Id b = fx.put(V1, 50, 50, 100);
        Id c = fx.put(V1, 100, 50, 100);
        QCOMPARE(roll(fx.p, fx.s(), a, b, 10).applied, FrameTime(10));
        QCOMPARE(clipById(fx.s(), a)->end(), FrameTime(60));
        QCOMPARE(clipById(fx.s(), b)->start, FrameTime(60));
        QCOMPARE(clipById(fx.s(), b)->sourceIn, 110.0);
        // Slip changes only the source.
        QCOMPARE(slip(fx.p, fx.s(), b, -20).applied, FrameTime(-20));
        QCOMPARE(clipById(fx.s(), b)->sourceIn, 90.0);
        QCOMPARE(clipById(fx.s(), b)->start, FrameTime(60));
        // Slip is clamped to the media.
        QCOMPARE(slip(fx.p, fx.s(), b, -1000).applied, FrameTime(-90));
        QCOMPARE(clipById(fx.s(), b)->sourceIn, 0.0);
        // Slide moves the clip and adjusts both neighbours.
        QCOMPARE(slide(fx.p, fx.s(), b, 5).applied, FrameTime(5));
        QCOMPARE(clipById(fx.s(), b)->start, FrameTime(65));
        QCOMPARE(clipById(fx.s(), a)->end(), FrameTime(65));
        QCOMPARE(clipById(fx.s(), c)->start, FrameTime(105));
        QCOMPARE(clipById(fx.s(), c)->sourceIn, 105.0);
        QCOMPARE(clipById(fx.s(), c)->end(), FrameTime(150));
    }

    void speedChanges() {
        Fixture fx;
        Id a = fx.put(V1, 0, 100);
        Id b = fx.put(V1, 100, 50);
        QVERIFY(setSpeed(fx.p, fx.s(), a, 2.0, true).ok);
        QCOMPARE(clipById(fx.s(), a)->duration, FrameTime(50));
        QCOMPARE(clipById(fx.s(), b)->start, FrameTime(50));  // rippled
        QCOMPARE(clipById(fx.s(), a)->sourceFrameAt(10), 20.0);
        QVERIFY(setSpeed(fx.p, fx.s(), a, 0.5, false).ok);  // non-ripple growth is clamped by the next clip
        QCOMPARE(clipById(fx.s(), a)->duration, FrameTime(50));
        QVERIFY(setSpeed(fx.p, fx.s(), a, 1.0, false, true).ok);
        const Clip* ca = clipById(fx.s(), a);
        QCOMPARE(ca->sourceFrameAt(0), ca->sourceIn + double(ca->duration - 1));  // reverse plays from the end
    }

    void moveAndTransitions() {
        Fixture fx;
        Id a = fx.put(V1, 0, 60);
        Id b = fx.put(V1, 60, 60);
        auto r = addTransition(fx.p, fx.s(), a, Edge::Out, "cross_dissolve", 20);
        QVERIFY(r.ok);
        Transition* tr = transitionById(fx.s(), r.created[0]);
        QVERIFY(tr);
        QCOMPARE(tr->clipA, a);
        QCOMPARE(tr->clipB, b);
        FrameTime from, to;
        QVERIFY(transitionRange(fx.v1(), *tr, from, to));
        QCOMPARE(from, FrameTime(50));
        QCOMPARE(to, FrameTime(70));
        // Moving both clips together keeps the transition (even to another track).
        QVERIFY(moveClips(fx.p, fx.s(), {a, b}, 30, 1, 0).ok);
        QCOMPARE(trackAt(fx.s(), V2)->transitions.size(), size_t(1));
        QCOMPARE(fx.v1().transitions.size(), size_t(0));
        // Separating them drops the transition.
        QVERIFY(moveClips(fx.p, fx.s(), {b}, 10, 0, 0).ok);
        QCOMPARE(trackAt(fx.s(), V2)->transitions.size(), size_t(0));
        // Fade-out on a lone clip; razor keeps it on the tail half.
        auto f = addTransition(fx.p, fx.s(), b, Edge::Out, "dip_to_black", 10);
        QVERIFY(f.ok);
        auto split = razor(fx.p, fx.s(), V2, clipById(fx.s(), b)->start + 20);
        QVERIFY(split.ok);
        QCOMPARE(transitionById(fx.s(), f.created[0])->clipA, split.created[0]);
        // Audio tracks get audio crossfades whatever type was asked for.
        Id au = fx.put(A1, 0, 60);
        auto af = addTransition(fx.p, fx.s(), au, Edge::In, "wipe", 10);
        QCOMPARE(QString::fromStdString(transitionById(fx.s(), af.created[0])->type), QString("crossfade"));
    }

    void extendEditToThePlayhead() {
        Fixture fx;
        // A | B butted, C after a gap; every clip starts 30 frames into its media.
        const Id a = fx.put(V1, 0, 60, 30), b = fx.put(V1, 60, 60, 30), c = fx.put(V1, 200, 60, 30);
        // Past A's end, where B meets it: the edit rolls.
        QVERIFY(extendEdit(fx.p, fx.s(), a, 80).ok);
        QCOMPARE(clipById(fx.s(), a)->end(), FrameTime(80));
        QCOMPARE(clipById(fx.s(), b)->start, FrameTime(80));
        QCOMPARE(clipById(fx.s(), b)->sourceIn, 50.0);
        // Past B's end, into the gap: B's tail is trimmed out.
        QVERIFY(extendEdit(fx.p, fx.s(), b, 150).ok);
        QCOMPARE(clipById(fx.s(), b)->end(), FrameTime(150));
        QCOMPARE(clipById(fx.s(), c)->start, FrameTime(200));
        // Before C's start: its head comes back, as far as its media goes (30 frames).
        auto r = extendEdit(fx.p, fx.s(), c, 160);
        QVERIFY(r.ok);
        QCOMPARE(clipById(fx.s(), c)->start, FrameTime(170));
        QCOMPARE(r.applied, FrameTime(-30));
        QCOMPARE(clipById(fx.s(), c)->sourceIn, 0.0);
        QVERIFY(!extendEdit(fx.p, fx.s(), c, 150).ok);  // no more media before it
        // Inside B near its head: the A|B edit rolls back to it.
        QVERIFY(extendEdit(fx.p, fx.s(), b, 100).ok);
        QCOMPARE(clipById(fx.s(), a)->end(), FrameTime(100));
        QCOMPARE(clipById(fx.s(), b)->start, FrameTime(100));
        // Already there, or a locked track: nothing.
        QVERIFY(!extendEdit(fx.p, fx.s(), b, 100).ok);
        fx.v1().locked = true;
        QVERIFY(!extendEdit(fx.p, fx.s(), b, 120).ok);
    }

    void transitionsOnSelectedClips() {
        Fixture fx;
        // A | B | C butted together, D after a gap, and a sound clip under A.
        const Id a = fx.put(V1, 0, 60, 30), b = fx.put(V1, 60, 60, 30), c = fx.put(V1, 120, 60, 30), d = fx.put(V1, 220, 60, 30);
        const Id au = fx.put(A1, 0, 60, 30);
        (void)c;
        auto r = addTransitionsToClips(fx.p, fx.s(), {a, b, d, au}, "cross_dissolve", "crossfade", 10);
        QVERIFY2(r.ok, r.error.c_str());
        // A's head (a fade), A|B once, B|C, D's head and tail (fades), and the sound's two ends.
        QCOMPARE(fx.v1().transitions.size(), size_t(5));
        QCOMPARE(fx.a1().transitions.size(), size_t(2));
        QCOMPARE(r.created.size(), size_t(7));
        std::set<std::pair<Id, Id>> points;
        for (const Transition& t : fx.v1().transitions) {
            points.insert({t.clipA, t.clipB});
            QCOMPARE(t.type, std::string("cross_dissolve"));
        }
        QVERIFY(points.count({0, a}) && points.count({a, b}) && points.count({b, c}) && points.count({0, d}) && points.count({d, 0}));
        QCOMPARE(fx.a1().transitions.front().type, std::string("crossfade"));
        // Again: the same edit points, replaced rather than doubled.
        QVERIFY(addTransitionsToClips(fx.p, fx.s(), {a, b}, "wipe", "crossfade", 10).ok);
        QCOMPARE(fx.v1().transitions.size(), size_t(5));
        // Locked tracks are left alone; nothing to do is an error.
        fx.v1().locked = true;
        QVERIFY(!addTransitionsToClips(fx.p, fx.s(), {a}, "cross_dissolve", "crossfade", 10).ok);
        QVERIFY(!addTransitionsToClips(fx.p, fx.s(), {}, "cross_dissolve", "crossfade", 10).ok);
    }

    void moveOverwritesAndClamps() {
        Fixture fx;
        Id a = fx.put(V1, 0, 50);
        Id b = fx.put(V1, 100, 50);
        QVERIFY(moveClips(fx.p, fx.s(), {b}, -70, 0, 0).ok);  // lands on top of the tail of a
        QCOMPARE(clipById(fx.s(), b)->start, FrameTime(30));
        QCOMPARE(clipById(fx.s(), a)->duration, FrameTime(30));
        auto r = moveClips(fx.p, fx.s(), {a}, -100, 0, 0);
        QCOMPARE(r.applied, FrameTime(0));  // clamped at 0
        QVERIFY(!moveClips(fx.p, fx.s(), {a}, 0, 7, 0).ok);  // no such track
    }

    void insertModeMove() {
        Fixture fx;
        Id a = fx.put(V1, 0, 50);
        Id b = fx.put(V1, 50, 50);
        Id c = fx.put(V1, 100, 50);
        // Insert-move c to the start: everything else shifts right.
        QVERIFY(moveClips(fx.p, fx.s(), {c}, -100, 0, 0, true).ok);
        QCOMPARE(clipById(fx.s(), c)->start, FrameTime(0));
        QCOMPARE(clipById(fx.s(), a)->start, FrameTime(50));
        QCOMPARE(clipById(fx.s(), b)->start, FrameTime(100));
    }

    void rangeEditsAndGaps() {
        Fixture fx;
        fx.put(V1, 0, 100);
        fx.put(A1, 0, 100);
        QVERIFY(extractRange(fx.p, fx.s(), 20, 40, {V1, A1}).ok);
        QCOMPARE(fx.s().duration(), FrameTime(80));
        QCOMPARE(fx.v1().clips.size(), size_t(2));
        QCOMPARE(fx.v1().clips[1].start, FrameTime(20));
        QCOMPARE(fx.v1().clips[1].sourceIn, 40.0);
        QVERIFY(liftRange(fx.p, fx.s(), 10, 20, {V1}).ok);
        QCOMPARE(fx.v1().clips.size(), size_t(2));
        QCOMPARE(fx.v1().clips[0].duration, FrameTime(10));
        QVERIFY(closeGap(fx.p, fx.s(), V1, 15).ok);
        QCOMPARE(fx.v1().clips[1].start, FrameTime(10));
        QVERIFY(!closeGap(fx.p, fx.s(), V1, 500).ok);
    }

    void pasteGapsAndClearSolo() {
        // A pasted gap opens empty space: the clip under it splits, what follows moves on, and so do sync-locked tracks.
        Fixture fx;
        const Id a = fx.put(V1, 0, 30), b = fx.put(V1, 30, 30);
        const Id music = fx.put(A1, 20, 60);
        QVERIFY(insertGap(fx.p, fx.s(), V1, 10, 15).ok);
        QCOMPARE(fx.v1().clips.size(), size_t(3));
        QCOMPARE(clipById(fx.s(), a)->duration, FrameTime(10));
        QCOMPARE(fx.v1().clips[1].start, FrameTime(25));
        QCOMPARE(fx.v1().clips[1].sourceIn, 10.0);
        QCOMPARE(clipById(fx.s(), b)->start, FrameTime(45));
        QCOMPARE(clipById(fx.s(), music)->start, FrameTime(35));  // sync-locked A1 moved too
        // Without sync lock A1 stays; a locked track, nothing to paste and no such track are refused.
        fx.a1().syncLock = false;
        QVERIFY(insertGap(fx.p, fx.s(), V1, 0, 5).ok);
        QCOMPARE(clipById(fx.s(), music)->start, FrameTime(35));
        QCOMPARE(clipById(fx.s(), b)->start, FrameTime(50));
        fx.v1().locked = true;
        QVERIFY(!insertGap(fx.p, fx.s(), V1, 0, 5).ok);
        fx.v1().locked = false;
        QVERIFY(!insertGap(fx.p, fx.s(), V1, 0, 0).ok);
        QVERIFY(!insertGap(fx.p, fx.s(), {TrackKind::Video, 9}, 0, 5).ok);
        // Then closing it again puts things back.
        QVERIFY(closeGap(fx.p, fx.s(), V1, 0).ok);
        QCOMPARE(clipById(fx.s(), b)->start, FrameTime(45));

        // Solo: the soloed tracks by id; cleared, and set again.
        fx.v1().solo = true;
        fx.a1().solo = true;
        const std::vector<Id> soloed = soloedTracks(fx.s());
        QCOMPARE(soloed, (std::vector<Id>{fx.v1().id, fx.a1().id}));
        QVERIFY(setSoloedTracks(fx.s(), {}).ok);
        QVERIFY(soloedTracks(fx.s()).empty());
        QVERIFY(!setSoloedTracks(fx.s(), {}).ok);  // nothing to change
        QVERIFY(setSoloedTracks(fx.s(), soloed).ok);
        QVERIFY(fx.v1().solo && fx.a1().solo);
    }

    void speedRampPresetsKeepFootage() {
        Fixture fx;
        auto placed = placeMedia(fx.p, fx.s(), fx.media, 0, 0, 100, V1, A1, false);
        QVERIFY(placed.ok && placed.created.size() == 2);
        const Id v = placed.created[0], a = placed.created[1];
        const double before = clipById(fx.s(), v)->sourceExtent();
        QVERIFY(std::fabs(before - 100) < 1e-9);
        // Hero: quick, lingering in the middle, quick; the same footage in the same length; the sound follows.
        QVERIFY(applySpeedRamp(fx.p, fx.s(), v, "hero").ok);
        const Clip* c = clipById(fx.s(), v);
        QVERIFY(c->ramped());
        QCOMPARE(c->duration, FrameTime(100));
        QVERIFY2(std::fabs(c->sourceExtent() - before) < 1e-6, qPrintable(QString::number(c->sourceExtent())));
        QVERIFY(c->speedAt(50) < 0.2 * c->speedAt(30));
        QVERIFY(c->sourceAt(99) <= 100);
        QVERIFY(clipById(fx.s(), a)->timing.params.at("speed") == c->timing.params.at("speed"));
        // Every preset keeps the footage; Flash In starts fast, Ease into Slow Motion ends slow.
        for (const SpeedRampPreset& r : speedRampPresets()) {
            QVERIFY(applySpeedRamp(fx.p, fx.s(), v, r.id).ok);
            QVERIFY2(std::fabs(clipById(fx.s(), v)->sourceExtent() - before) < 1e-6, r.id.c_str());
        }
        QVERIFY(applySpeedRamp(fx.p, fx.s(), v, "flash_in").ok);
        QVERIFY(clipById(fx.s(), v)->speedAt(0) > 3 * clipById(fx.s(), v)->speedAt(80));
        QVERIFY(applySpeedRamp(fx.p, fx.s(), v, "slow_in").ok);
        QVERIFY(clipById(fx.s(), v)->speedAt(99) < 0.3 * clipById(fx.s(), v)->speedAt(0));
        // None takes it away; unknown presets, short clips, reversed clips and generators are refused.
        QVERIFY(applySpeedRamp(fx.p, fx.s(), v, "none").ok);
        QVERIFY(!clipById(fx.s(), v)->ramped() && !clipById(fx.s(), a)->ramped());
        QVERIFY(!applySpeedRamp(fx.p, fx.s(), v, "warp").ok);
        const Id tiny = fx.put(V1, 200, 5);
        QVERIFY(!applySpeedRamp(fx.p, fx.s(), tiny, "hero").ok);
        clipById(fx.s(), v)->reverse = true;
        QVERIFY(!applySpeedRamp(fx.p, fx.s(), v, "hero").ok);
        Clip g = makeGeneratorClip(fx.p, "color", 60);
        g.start = 400;
        const Id gen = overwrite(fx.p, fx.s(), V1, g).created.at(0);
        QVERIFY(!applySpeedRamp(fx.p, fx.s(), gen, "hero").ok);
    }

    void copyPasteAndDuplicate() {
        Fixture fx;
        auto r = placeMedia(fx.p, fx.s(), fx.media, 0, 0, 30, V1, A1, false);
        auto items = copyClips(fx.s(), r.created);
        QCOMPARE(items.size(), size_t(2));
        auto p = pasteClips(fx.p, fx.s(), items, 100, false);
        QVERIFY(p.ok);
        QCOMPARE(p.created.size(), size_t(2));
        const Clip* pv = clipById(fx.s(), p.created[0]);
        QCOMPARE(pv->start, FrameTime(100));
        QVERIFY(pv->linkGroup != clipById(fx.s(), r.created[0])->linkGroup);
        QCOMPARE(pv->linkGroup, clipById(fx.s(), p.created[1])->linkGroup);
        // Insert-paste at 0 pushes everything right by 30.
        QVERIFY(pasteClips(fx.p, fx.s(), items, 0, true).ok);
        QCOMPARE(clipById(fx.s(), p.created[0])->start, FrameTime(130));
    }

    void snappingAndNavigation() {
        Fixture fx;
        fx.put(V1, 10, 20);
        fx.put(V1, 50, 10);
        fx.s().playhead = 100;
        auto pts = snapPoints(fx.s(), {});
        bool snapped = false;
        QCOMPARE(snap(pts, 32, 3, &snapped), FrameTime(30));
        QVERIFY(snapped);
        QCOMPARE(snap(pts, 40, 3, &snapped), FrameTime(40));
        QVERIFY(!snapped);
        QCOMPARE(snap(pts, 98, 3), FrameTime(100));  // playhead
        QCOMPARE(nextEdit(fx.s(), 30), FrameTime(50));
        QCOMPARE(prevEdit(fx.s(), 50), FrameTime(30));
    }

    void compoundClip() {
        Fixture fx;
        auto r1 = placeMedia(fx.p, fx.s(), fx.media, 10, 0, 30, V1, A1, false);
        fx.put(V2, 20, 10);
        Id seqId = fx.s().id;
        auto ids = r1.created;
        ids.push_back(trackAt(fx.s(), V2)->clips[0].id);
        auto r = makeCompound(fx.p, fx.s(), ids, "Nest");
        QVERIFY(r.ok);
        QCOMPARE(fx.p.sequences.size(), size_t(2));
        Sequence& outer = *fx.p.findSequence(seqId);
        QCOMPARE(trackAt(outer, V1)->clips.size(), size_t(1));
        QCOMPARE(trackAt(outer, V2)->clips.size(), size_t(0));
        const Clip& nestClip = trackAt(outer, V1)->clips[0];
        QCOMPARE(nestClip.start, FrameTime(10));
        QCOMPARE(nestClip.duration, FrameTime(30));
        const MediaItem* m = fx.p.findMedia(nestClip.mediaId);
        QVERIFY(m && m->kind == MediaKind::Sequence);
        const Sequence* nested = fx.p.findSequence(m->sequenceId);
        QCOMPARE(trackAt(*nested, V2)->clips[0].start, FrameTime(10));
        QCOMPARE(trackAt(outer, A1)->clips.size(), size_t(1));  // nested audio gets its own clip
        // A 5.1 sequence's clips nest in a 5.1 sequence, folded down to stereo as it is (nightly 19 Nov).
        Fixture surround;
        surround.s().audioLayout = "5.1";
        surround.s().downmixCentreDb = -6, surround.s().downmixSurroundDb = -99;
        const Result placed = placeMedia(surround.p, surround.s(), surround.media, 0, 0, 30, V1, A1, false);
        QVERIFY(placed.ok);
        const Result nestedSurround = makeCompound(surround.p, surround.s(), placed.created, "Nest");
        QVERIFY(nestedSurround.ok);
        const Sequence& inner = *surround.p.findSequence(surround.p.findMedia(clipById(surround.s(), nestedSurround.created[0])->mediaId)->sequenceId);
        QCOMPARE(inner.audioLayout, std::string("5.1"));
        QCOMPARE(inner.downmixCentreDb, -6.0);
        QCOMPARE(inner.downmixSurroundDb, -99.0);
    }

    void nestInToOutAcrossTracks() {
        Fixture fx;
        const TrackRef V3{TrackKind::Video, 2};
        // V1 0-60 with its sound on A1, V2 20-30 and 40-90, V3 70-80 (after Out: stays).
        const Result r1 = placeMedia(fx.p, fx.s(), fx.media, 0, 0, 60, V1, A1, false);
        QVERIFY(r1.ok && r1.created.size() == 2);
        const Id v2a = fx.put(V2, 20, 10, 5), v2b = fx.put(V2, 40, 50, 100);
        const Id v3 = fx.put(V3, 70, 10);
        const Id seqId = fx.s().id;
        const Result r = nestRange(fx.p, fx.s(), 10, 50, allTracks(fx.s()), "Range");
        QVERIFY2(r.ok, r.error.c_str());
        Sequence& outer = *fx.p.findSequence(seqId);
        // V1: 0-10 left, the compound 10-50, 50-60 right; A1 the same, the compound's sound linked to its picture.
        const Track& v1 = *trackAt(outer, V1);
        QCOMPARE(v1.clips.size(), size_t(3));
        QCOMPARE(v1.clips[0].end(), FrameTime(10));
        QCOMPARE(v1.clips[1].start, FrameTime(10));
        QCOMPARE(v1.clips[1].duration, FrameTime(40));
        QCOMPARE(v1.clips[2].start, FrameTime(50));
        QCOMPARE(v1.clips[2].sourceIn, 50.0);
        const MediaItem* m = fx.p.findMedia(v1.clips[1].mediaId);
        QVERIFY(m && m->kind == MediaKind::Sequence && m->name == "Range");
        const Track& a1 = *trackAt(outer, A1);
        QCOMPARE(a1.clips.size(), size_t(3));
        QCOMPARE(a1.clips[1].mediaId, m->id);
        QVERIFY(a1.clips[1].linkGroup && a1.clips[1].linkGroup == v1.clips[1].linkGroup);
        // The pieces left outside stay linked to each other, not to the compound.
        QVERIFY(v1.clips[0].linkGroup && v1.clips[0].linkGroup == a1.clips[0].linkGroup && v1.clips[0].linkGroup != v1.clips[1].linkGroup);
        QVERIFY(v1.clips[2].linkGroup && v1.clips[2].linkGroup == a1.clips[2].linkGroup);
        QVERIFY(v1.clips[2].linkGroup != v1.clips[0].linkGroup && v1.clips[2].linkGroup != v1.clips[1].linkGroup);
        // V2: the clip inside went, the one across Out was cut there; V3 untouched.
        const Track& v2 = *trackAt(outer, V2);
        QCOMPARE(v2.clips.size(), size_t(1));
        QCOMPARE(v2.clips[0].start, FrameTime(50));
        QCOMPARE(v2.clips[0].sourceIn, 110.0);
        QVERIFY(clipById(outer, v3));
        QVERIFY(!clipById(outer, v2a));
        // The nested sequence: the range from 0, on the same tracks, gaps kept.
        const Sequence* nested = fx.p.findSequence(m->sequenceId);
        QVERIFY(nested);
        QCOMPARE(trackAt(*nested, V1)->clips.size(), size_t(1));
        QCOMPARE(trackAt(*nested, V1)->clips[0].start, FrameTime(0));
        QCOMPARE(trackAt(*nested, V1)->clips[0].sourceIn, 10.0);
        QCOMPARE(trackAt(*nested, V2)->clips.size(), size_t(2));
        QCOMPARE(trackAt(*nested, V2)->clips[0].start, FrameTime(10));
        QCOMPARE(trackAt(*nested, V2)->clips[1].start, FrameTime(30));
        QCOMPARE(trackAt(*nested, V2)->clips[1].duration, FrameTime(10));
        QVERIFY(clipById(*nested, v2b));
        QCOMPARE(trackAt(*nested, V2)->clips[1].sourceIn, 100.0);
        QCOMPARE(trackAt(*nested, A1)->clips.size(), size_t(1));
        // A track given twice is nested once.
        Fixture fw;
        fw.put(V1, 0, 30);
        QVERIFY(nestRange(fw.p, *fw.p.active(), 5, 20, {V1, V1}, "Twice").ok);
        const MediaItem* twice = fw.p.findMedia(trackAt(*fw.p.active(), V1)->clips[1].mediaId);
        QCOMPARE(trackAt(*fw.p.findSequence(twice->sequenceId), V1)->clips.size(), size_t(1));
        // A locked track is left as it is; nothing in the range fails.
        Fixture fy;
        fy.put(V1, 0, 30);
        trackAt(fy.s(), V1)->locked = true;
        QVERIFY(!nestRange(fy.p, fy.s(), 5, 20, allTracks(fy.s()), "N").ok);
        QCOMPARE(trackAt(fy.s(), V1)->clips.size(), size_t(1));
        QVERIFY(!nestRange(fy.p, fy.s(), 20, 20, allTracks(fy.s()), "N").ok);
        // Sound alone nests as sound.
        Fixture fz;
        Clip snd = makeClip(fz.p, *fz.p.findMedia(fz.media), TrackKind::Audio, fz.s());
        snd.start = 0;
        snd.duration = 40;
        QVERIFY(overwrite(fz.p, fz.s(), A1, snd).ok);
        QVERIFY(nestRange(fz.p, fz.s(), 10, 20, allTracks(fz.s()), "Sound").ok);
        QVERIFY(trackAt(*fz.p.active(), V1)->clips.empty());
        QCOMPARE(trackAt(*fz.p.active(), A1)->clips.size(), size_t(3));
        // A range that ends in an empty stretch: the compound is as long as the range (its picture and its sound),
        // though the nested sequence ends at its last clip; and one that begins in one keeps the gap inside.
        Fixture fg;
        const Result placed = placeMedia(fg.p, fg.s(), fg.media, 0, 0, 30, V1, A1, false);
        QVERIFY(placed.ok);
        fg.put(V2, 60, 20);
        const Id outerId = fg.s().id;
        const Result gap = nestRange(fg.p, fg.s(), 10, 50, allTracks(fg.s()), "Gap");
        QVERIFY2(gap.ok, gap.error.c_str());
        {
            const Sequence& outer = *fg.p.findSequence(outerId);
            const Track& v1 = *trackAt(outer, V1);
            QCOMPARE(v1.clips.size(), size_t(2));
            QCOMPARE(v1.clips[1].start, FrameTime(10));
            QCOMPARE(v1.clips[1].duration, FrameTime(40));
            const Track& a1 = *trackAt(outer, A1);
            QCOMPARE(a1.clips.size(), size_t(2));
            QCOMPARE(a1.clips[1].start, FrameTime(10));
            QCOMPARE(a1.clips[1].duration, FrameTime(40));
            const MediaItem* m = fg.p.findMedia(v1.clips[1].mediaId);
            QVERIFY(m && m->kind == MediaKind::Sequence);
            QCOMPARE(fg.p.findSequence(m->sequenceId)->duration(), FrameTime(20));  // (10 to 30 of the range)
            QCOMPARE(trackAt(outer, V2)->clips.size(), size_t(1));                  // (after Out: as it was)
            // Saved and opened again it is as long.
            Project again;
            std::string err;
            QVERIFY2(projectFromJson(projectToJson(fg.p), again, &err), err.c_str());
            QCOMPARE(trackAt(*again.findSequence(outerId), V1)->clips[1].duration, FrameTime(40));
        }
        // An Out past the sequence's end: the compound ends where the sequence did (nightly 25 Nov: it ran on past it).
        {
            Fixture fe;
            QVERIFY(placeMedia(fe.p, fe.s(), fe.media, 0, 0, 30, V1, A1, false).ok);
            const Id eId = fe.s().id;
            QVERIFY(nestRange(fe.p, fe.s(), 10, 100, allTracks(fe.s()), "Past").ok);
            const Sequence& outer = *fe.p.findSequence(eId);
            QCOMPARE(outer.duration(), FrameTime(30));
            QCOMPARE(trackAt(outer, V1)->clips.back().duration, FrameTime(20));
            QVERIFY(!nestRange(fe.p, *fe.p.findSequence(eId), 40, 100, allTracks(*fe.p.findSequence(eId)), "After").ok);
        }
        Fixture fh;
        fh.put(V1, 20, 30);
        const Id hId = fh.s().id;
        QVERIFY(nestRange(fh.p, fh.s(), 10, 40, allTracks(fh.s()), "Lead").ok);
        {
            const Track& v1 = *trackAt(*fh.p.findSequence(hId), V1);
            QCOMPARE(v1.clips.size(), size_t(2));
            QCOMPARE(v1.clips[0].start, FrameTime(10));
            QCOMPARE(v1.clips[0].duration, FrameTime(30));
            const Sequence& nested = *fh.p.findSequence(fh.p.findMedia(v1.clips[0].mediaId)->sequenceId);
            QCOMPARE(trackAt(nested, V1)->clips[0].start, FrameTime(10));
        }
        // The locked tracks whose clips will stay are named before anything is cut: those with clips in the range.
        Fixture fl;
        fl.put(V1, 0, 60);
        fl.put(V2, 20, 10);
        fl.put(V2, 70, 10);
        fl.put(V3, 80, 10);
        trackAt(fl.s(), V2)->locked = true;
        trackAt(fl.s(), V3)->locked = true;
        QCOMPARE(nestRangeStays(fl.s(), 10, 50, allTracks(fl.s())), std::vector<TrackRef>{V2});
        QVERIFY(nestRangeStays(fl.s(), 30, 50, allTracks(fl.s())).empty());
        QCOMPARE(nestRangeStays(fl.s(), 10, 90, allTracks(fl.s())), (std::vector<TrackRef>{V2, V3}));
        QVERIFY(nestRangeStays(fl.s(), 50, 50, allTracks(fl.s())).empty());
        QVERIFY(nestRange(fl.p, fl.s(), 10, 50, allTracks(fl.s()), "Under").ok);
        QCOMPARE(trackAt(*fl.p.active(), V2)->clips.size(), size_t(2));  // (as they were, above the compound)
    }

    // Nightly 15 Nov: Nest In to Out leaves what is seen and heard as it was, or refuses before cutting anything.
    void nestInToOutKeepsWhatIsSeenAndHeard() {
        const TrackRef V3{TrackKind::Video, 2}, A2{TrackKind::Audio, 1};
        auto sound = [](Fixture& f, TrackRef t, FrameTime start, FrameTime len) {
            Clip c = makeClip(f.p, *f.p.findMedia(f.media), TrackKind::Audio, f.s());
            c.start = start;
            c.duration = len;
            return overwrite(f.p, f.s(), t, c).created.at(0);
        };
        auto compoundOn = [](const Project& p, const Track& t) -> const Sequence* {
            for (const Clip& c : t.clips)
                if (const MediaItem* m = p.findMedia(c.mediaId); m && m->kind == MediaKind::Sequence) return p.findSequence(m->sequenceId);
            return nullptr;
        };
        {
            // A muted audio track and a video track turned off take no part: their clips stay, whole and uncut.
            Fixture f;
            f.put(V1, 0, 60);
            const Id hidden = f.put(V2, 0, 60);
            sound(f, A1, 0, 60);
            const Id muted = sound(f, A2, 0, 60);
            trackAt(f.s(), V2)->muted = true;
            trackAt(f.s(), A2)->muted = true;
            const Id seq = f.s().id;
            const Result r = nestRange(f.p, f.s(), 10, 50, allTracks(f.s()), "Range");
            QVERIFY2(r.ok, r.error.c_str());
            const Sequence& outer = *f.p.findSequence(seq);
            QCOMPARE(trackAt(outer, V2)->clips.size(), size_t(1));
            QVERIFY(trackAt(outer, V2)->clips[0].id == hidden && trackAt(outer, V2)->clips[0].duration == 60);
            QCOMPARE(trackAt(outer, A2)->clips.size(), size_t(1));
            QVERIFY(trackAt(outer, A2)->clips[0].id == muted && trackAt(outer, A2)->clips[0].duration == 60);
            const Sequence* nested = compoundOn(f.p, *trackAt(outer, V1));
            QVERIFY(nested);
            QVERIFY(trackAt(*nested, V2)->clips.empty() && trackAt(*nested, A2)->clips.empty());
            QCOMPARE(trackAt(*nested, A1)->clips.size(), size_t(1));
        }
        {
            // With a track soloed, the others are not heard: only the soloed one's sound is nested.
            Fixture f;
            sound(f, A1, 0, 60);
            sound(f, A2, 0, 60);
            trackAt(f.s(), A2)->solo = true;
            const Id seq = f.s().id;
            QVERIFY(nestRange(f.p, f.s(), 10, 50, allTracks(f.s()), "Range").ok);
            const Sequence& outer = *f.p.findSequence(seq);
            QCOMPARE(trackAt(outer, A1)->clips.size(), size_t(1));
            QCOMPARE(trackAt(outer, A2)->clips.size(), size_t(3));
            QVERIFY(compoundOn(f.p, *trackAt(outer, A2)));
        }
        {
            // A track both soloed and muted is silent in the mix, and so is every other while it is soloed: neither
            // audio track is nested, and only the picture is.
            Fixture f;
            f.put(V1, 0, 60);
            sound(f, A1, 0, 60);
            sound(f, A2, 0, 60);
            trackAt(f.s(), A2)->solo = true;
            trackAt(f.s(), A2)->muted = true;
            const Id seq = f.s().id;
            const Result r = nestRange(f.p, f.s(), 10, 50, allTracks(f.s()), "Range");
            QVERIFY2(r.ok, r.error.c_str());
            const Sequence& outer = *f.p.findSequence(seq);
            QCOMPARE(trackAt(outer, A1)->clips.size(), size_t(1));
            QCOMPARE(trackAt(outer, A2)->clips.size(), size_t(1));
            const Sequence* nested = compoundOn(f.p, *trackAt(outer, V1));
            QVERIFY(nested);
            QVERIFY(trackAt(*nested, A1)->clips.empty() && trackAt(*nested, A2)->clips.empty());
        }
        {
            // Two audio tracks whose faders differ: the compound plays through the lower track's fader, and the other
            // track's difference from it is kept on its track inside the nested sequence.
            Fixture f;
            sound(f, A1, 0, 60);
            sound(f, A2, 0, 60);
            trackAt(f.s(), A1)->volumeDb = -3;
            trackAt(f.s(), A2)->volumeDb = -12;
            const Id seq = f.s().id;
            const Result r = nestRange(f.p, f.s(), 10, 50, allTracks(f.s()), "Range");
            QVERIFY2(r.ok, r.error.c_str());
            const Sequence& outer = *f.p.findSequence(seq);
            QCOMPARE(trackAt(outer, A1)->volumeDb, -3.0);
            const Sequence* nested = compoundOn(f.p, *trackAt(outer, A1));
            QVERIFY(nested);
            QCOMPARE(trackAt(*nested, A1)->volumeDb, 0.0);
            QCOMPARE(trackAt(*nested, A2)->volumeDb, -9.0);
        }
        // What cannot be kept is refused, and the sequence is left exactly as it was (no cut made).
        auto refused = [&](Fixture& f, FrameTime a, FrameTime b, const char* word) {
            const Sequence was = f.s();
            const size_t sequences = f.p.sequences.size(), media = f.p.media.size();
            const Result r = nestRange(f.p, f.s(), a, b, allTracks(f.s()), "Range");
            return !r.ok && r.error.find(word) != std::string::npos && f.s() == was && f.p.sequences.size() == sequences && f.p.media.size() == media;
        };
        {
            // Audio tracks mixed differently (another pan, an insert, automation) take their mix into the nested
            // sequence, and the compound's sound goes on a track whose mix changes nothing.
            const TrackRef A3{TrackKind::Audio, 2};
            Fixture f;
            sound(f, A1, 0, 60);
            sound(f, A2, 0, 60);
            trackAt(f.s(), A2)->pan = 0.5;
            const Id seq = f.s().id;
            {
                Fixture g = f;
                const Result r = nestRange(g.p, g.s(), 10, 50, allTracks(g.s()), "Range");
                QVERIFY2(r.ok, r.error.c_str());
                const Sequence& outer = *g.p.findSequence(seq);
                // (A1's own mix changes nothing: the compound's sound is on it)
                const Sequence* nested = compoundOn(g.p, *trackAt(outer, A1));
                QVERIFY(nested);
                QCOMPARE(trackAt(*nested, A2)->pan, 0.5);
                QCOMPARE(trackAt(*nested, A1)->pan, 0.0);
                QCOMPARE(trackAt(outer, A2)->pan, 0.5);
            }
            trackAt(f.s(), A2)->pan = 0;
            trackAt(f.s(), A2)->effects.push_back(makeEffect(f.p, "compressor"));
            trackAt(f.s(), A1)->volumeAuto.keys = {{0, -6.0}, {60, 0.0}};
            {
                // Neither A1 nor A2 is plain: the compound's sound goes on A3, empty there and plain.
                Fixture g = f;
                const Result r = nestRange(g.p, g.s(), 10, 50, allTracks(g.s()), "Range");
                QVERIFY2(r.ok, r.error.c_str());
                const Sequence& outer = *g.p.findSequence(seq);
                QCOMPARE(outer.audioTracks.size(), size_t(3));
                const Sequence* nested = compoundOn(g.p, *trackAt(outer, A3));
                QVERIFY(nested);
                QCOMPARE(trackAt(*nested, A2)->effects.size(), size_t(1));
                QCOMPARE(trackAt(*nested, A2)->effects[0].type, std::string("compressor"));
                QVERIFY(trackAt(*nested, A2)->effects[0].id != trackAt(outer, A2)->effects[0].id);
                // (A1's lane keyed from the nest's start: 0 and 60 become -10 and 50)
                QCOMPARE(trackAt(*nested, A1)->volumeAuto.keys.size(), size_t(2));
                QCOMPARE(trackAt(*nested, A1)->volumeAuto.keys[0].t, FrameTime(-10));
                QCOMPARE(trackAt(*nested, A1)->volumeAuto.keys[1].t, FrameTime(50));
                QCOMPARE(trackAt(outer, A1)->volumeAuto.keys[0].t, FrameTime(0));
            }
            {
                // With A3 in use over the range too, a new track takes the sound.
                Fixture g = f;
                sound(g, A3, 0, 60);
                trackAt(g.s(), A3)->pan = -0.5;
                const Result r = nestRange(g.p, g.s(), 10, 50, allTracks(g.s()), "Range");
                QVERIFY2(r.ok, r.error.c_str());
                const Sequence& outer = *g.p.findSequence(seq);
                QCOMPARE(outer.audioTracks.size(), size_t(4));
                QVERIFY(compoundOn(g.p, outer.audioTracks[3]));
                QCOMPARE(trackAt(*compoundOn(g.p, outer.audioTracks[3]), A3)->pan, -0.5);
            }
            // A track sending to a bus, or tracks feeding different buses, are still refused.
            Bus bus;
            bus.id = f.p.newId();
            f.s().buses.push_back(bus);
            trackAt(f.s(), A2)->sends.push_back(Send{bus.id});
            QVERIFY(refused(f, 10, 50, "sends to a bus"));
            trackAt(f.s(), A2)->sends.clear();
            trackAt(f.s(), A2)->output = bus.id;
            QVERIFY(refused(f, 10, 50, "different buses"));
            // One of them alone nests, its track's automation playing on as before.
            QVERIFY(nestRange(f.p, f.s(), 10, 50, {A1}, "Range").ok);
            QCOMPARE(trackAt(*f.p.findSequence(seq), A1)->volumeAuto.keys.size(), size_t(2));
        }
        {
            // A locked track with a picture in the range, between two that are nested, keeps its place: the tracks
            // below it and above it become a compound each.
            Fixture f;
            f.put(V1, 0, 60);
            const Id kept = f.put(V2, 0, 60);
            f.put(V3, 0, 60);
            trackAt(f.s(), V2)->locked = true;
            const Id seq = f.s().id;
            const Result r = nestRange(f.p, f.s(), 10, 50, allTracks(f.s()), "Range");
            QVERIFY2(r.ok, r.error.c_str());
            QCOMPARE(r.created.size(), size_t(2));
            const Sequence& outer = *f.p.findSequence(seq);
            QCOMPARE(trackAt(outer, V2)->clips.size(), size_t(1));
            QVERIFY(trackAt(outer, V2)->clips[0].id == kept && trackAt(outer, V2)->clips[0].duration == 60);
            const Sequence* below = compoundOn(f.p, *trackAt(outer, V1));
            const Sequence* above = compoundOn(f.p, *trackAt(outer, V3));
            QVERIFY(below && above && below != above);
            QCOMPARE(above->name, std::string("Range 2"));
            QVERIFY(trackAt(*below, V3)->clips.empty() && trackAt(*above, V1)->clips.empty());
            QCOMPARE(trackAt(*above, V3)->clips.size(), size_t(1));
            QCOMPARE(trackAt(outer, V3)->clips[1].start, FrameTime(10));
            QCOMPARE(trackAt(outer, V3)->clips[1].duration, FrameTime(40));
            // The two compounds move together.
            QVERIFY(clipById(outer, r.created[0])->linkGroup != 0);
            QCOMPARE(clipById(outer, r.created[0])->linkGroup, clipById(outer, r.created[1])->linkGroup);
        }
        {
            // A dissolve across In goes into the compound whole: the nest starts where the dissolve does, and the
            // compound is cut at In, its piece before In playing the dissolve's first frames.
            Fixture f;
            const Id first = f.put(V1, 0, 30, 20);
            f.put(V1, 30, 30, 20);
            f.put(V2, 0, 60);
            const Result tr = addTransition(f.p, f.s(), first, Edge::Out, "cross_dissolve", 10);
            QVERIFY2(tr.ok, tr.error.c_str());
            const Id seq = f.s().id;
            {
                Fixture g = f;
                const Result r = nestRange(g.p, g.s(), 30, 50, allTracks(g.s()), "Range");
                QVERIFY2(r.ok, r.error.c_str());
                const Sequence& outer = *g.p.findSequence(seq);
                const Track& v1 = *trackAt(outer, V1);
                QCOMPARE(v1.clips.size(), size_t(4));  // 0-25, the compound's piece 25-30, the compound 30-50, 50-60
                QCOMPARE(v1.clips[0].end(), FrameTime(25));
                QCOMPARE(v1.clips[1].start, FrameTime(25));
                QCOMPARE(v1.clips[2].start, FrameTime(30));
                QCOMPARE(v1.clips[2].duration, FrameTime(20));
                QCOMPARE(v1.clips[2].sourceIn, 5.0);
                QCOMPARE(v1.clips[1].mediaId, v1.clips[2].mediaId);
                QCOMPARE(r.created.at(0), v1.clips[2].id);
                QVERIFY(v1.transitions.empty());
                // (V2 too from 25, so it stays above the dissolve)
                QCOMPARE(trackAt(outer, V2)->clips[0].end(), FrameTime(25));
                const Sequence* nested = compoundOn(g.p, v1);
                QVERIFY(nested);
                QCOMPARE(trackAt(*nested, V1)->transitions.size(), size_t(1));
                QCOMPARE(trackAt(*nested, V1)->clips[0].start, FrameTime(0));
                QCOMPARE(trackAt(*nested, V1)->clips[0].end(), FrameTime(5));
                QCOMPARE(trackAt(*nested, V2)->clips.size(), size_t(1));
            }
            {
                // Across Out: the nest ends where the dissolve does, and the compound's piece after Out plays its end.
                Fixture g = f;
                const Result r = nestRange(g.p, g.s(), 5, 28, allTracks(g.s()), "Range");
                QVERIFY2(r.ok, r.error.c_str());
                const Track& v1 = *trackAt(*g.p.findSequence(seq), V1);
                QCOMPARE(v1.clips.size(), size_t(4));  // 0-5, the compound 5-28, its piece 28-35, 35-60
                QCOMPARE(v1.clips[1].start, FrameTime(5));
                QCOMPARE(v1.clips[1].end(), FrameTime(28));
                QCOMPARE(v1.clips[2].end(), FrameTime(35));
                QCOMPARE(v1.clips[3].start, FrameTime(35));
                QCOMPARE(r.created.size(), size_t(2));
            }
            // Clear of it on both sides, the dissolve goes into the compound with its two clips.
            QVERIFY(nestRange(f.p, f.s(), 20, 40, allTracks(f.s()), "Range").ok);
            const Sequence* nested = compoundOn(f.p, *trackAt(*f.p.findSequence(seq), V1));
            QVERIFY(nested);
            QCOMPARE(trackAt(*nested, V1)->transitions.size(), size_t(1));
        }
    }

    void replaceSourceOfSeveralClips() {
        Fixture fx;
        // A longer file of the same take (the online), starting two seconds earlier by timecode.
        MediaItem online = *fx.p.findMedia(fx.media);
        online.id = fx.p.newId();
        online.name = "online.mov";
        online.path = "/nonexistent/online.mov";
        online.duration = 30;
        online.timecode = 3600 - 2;
        fx.p.media.push_back(online);
        fx.p.findMedia(fx.media)->timecode = 3600;
        std::vector<Id> clips;
        for (int i = 0; i < 5; ++i) {
            const Result r = placeMedia(fx.p, fx.s(), fx.media, i * 40, i * 30, i * 30 + 30, V1, A1, false);
            QVERIFY(r.ok);
            clips.push_back(r.created[0]);  // the picture (its sound follows)
        }
        Project before = fx.p;
        Result r = replaceSources(fx.p, fx.s(), clips, online.id, false);
        QVERIFY2(r.ok, r.error.c_str());
        QCOMPARE(r.created.size(), size_t(10));
        for (int i = 0; i < 5; ++i) {
            const Clip& v = trackAt(fx.s(), V1)->clips[size_t(i)];
            const Clip& a = trackAt(fx.s(), A1)->clips[size_t(i)];
            QCOMPARE(v.mediaId, online.id);
            QCOMPARE(a.mediaId, online.id);
            QCOMPARE(v.sourceIn, double(i * 30));
            QCOMPARE(v.start, FrameTime(i * 40));
            QCOMPARE(v.duration, FrameTime(30));
        }
        // By timecode: two seconds (60 frames) later in the new file.
        fx.p = before;
        // (a marker on the second clip's picture, ten frames in: it stays on that moment, so where it was on the
        // timeline; kept on its old source frame it would have marked a moment two seconds before the clip)
        {
            Marker k;
            k.t = 30 + 10;
            k.name = "Look";
            clipById(fx.s(), clips[1])->markers.push_back(k);
            QCOMPARE(clipById(fx.s(), clips[1])->markerFrame(k), FrameTime(50));
        }
        r = replaceSources(fx.p, fx.s(), clips, online.id, true);
        QVERIFY2(r.ok, r.error.c_str());
        for (int i = 0; i < 5; ++i) {
            QCOMPARE(trackAt(fx.s(), V1)->clips[size_t(i)].sourceIn, double(i * 30 + 60));
            QCOMPARE(trackAt(fx.s(), A1)->clips[size_t(i)].sourceIn, double(i * 30 + 60));
        }
        {
            const Clip& marked = *clipById(fx.s(), clips[1]);
            QCOMPARE(marked.markers.size(), size_t(1));
            QCOMPARE(marked.markers[0].t, FrameTime(100));
            QCOMPARE(marked.markerFrame(marked.markers[0]), FrameTime(50));
        }
        // (not by timecode the source frames are the same ones, and the marker with them)
        {
            Project plain = before;
            Marker k;
            k.t = 40;
            clipById(*plain.active(), clips[1])->markers.push_back(k);
            QVERIFY(replaceSources(plain, *plain.active(), clips, online.id, false).ok);
            QCOMPARE(clipById(*plain.active(), clips[1])->markers[0].t, FrameTime(40));
        }
        // By timecode to a file that starts a second later (nightly 19 Nov): the second clip's in-point moves back a
        // second. A marker in the clip moves with it; one in the old file's handles, on a moment before the new file
        // starts, is put on its first frame, not on a frame before it.
        {
            Project later = before;
            MediaItem late = online;
            late.id = later.newId();
            late.timecode = 3600 + 1;
            later.media.push_back(late);
            Clip& second = *clipById(*later.active(), clips[1]);
            Marker in, handle;
            in.t = 40, handle.t = 5;
            second.markers = {in, handle};
            QVERIFY(replaceSources(later, *later.active(), {clips[1]}, late.id, true).ok);
            const Clip& moved = *clipById(*later.active(), clips[1]);
            const FrameTime second1 = FrameTime(std::llround(later.active()->fpsValue()));
            QCOMPARE(moved.sourceIn, double(30 - second1));
            QCOMPARE(moved.markers[0].t, FrameTime(40 - second1));
            QCOMPARE(moved.markers[1].t, FrameTime(0));
        }
        // An L-cut (the sound leading the picture by 12 frames) keeps its lead; a separate recorder's sound linked to
        // the picture is left on its own file.
        {
            Fixture fl;
            MediaItem on = online;
            on.id = fl.p.newId();
            fl.p.media.push_back(on);
            MediaItem recorder = *fl.p.findMedia(fl.media);
            recorder.id = fl.p.newId();
            recorder.name = "recorder.wav";
            recorder.hasVideo = false;
            fl.p.media.push_back(recorder);
            const Result placed = placeMedia(fl.p, fl.s(), fl.media, 40, 30, 90, V1, A1, false);
            QVERIFY(placed.ok);
            Clip* sound = clipById(fl.s(), placed.created[1]);
            sound->start = 28;
            sound->sourceIn = 18;
            sound->duration = 72;
            Clip rec = makeClip(fl.p, recorder, TrackKind::Audio, fl.s());
            rec.start = 40;
            rec.duration = 60;
            rec.sourceIn = 200;
            rec.linkGroup = clipById(fl.s(), placed.created[0])->linkGroup;
            QVERIFY(overwrite(fl.p, fl.s(), {TrackKind::Audio, 1}, rec).ok);
            QVERIFY(replaceSources(fl.p, fl.s(), {placed.created[0]}, on.id, false).ok);
            QCOMPARE(clipById(fl.s(), placed.created[0])->sourceIn, 30.0);
            QCOMPARE(clipById(fl.s(), placed.created[1])->sourceIn, 18.0);
            QCOMPARE(clipById(fl.s(), placed.created[1])->mediaId, on.id);
            QCOMPARE(trackAt(fl.s(), {TrackKind::Audio, 1})->clips[0].mediaId, recorder.id);
            QCOMPARE(trackAt(fl.s(), {TrackKind::Audio, 1})->clips[0].sourceIn, 200.0);
            // A sequence cannot be pointed at itself (or at a compound of it).
            MediaItem self;
            self.id = fl.p.newId();
            self.kind = MediaKind::Sequence;
            self.sequenceId = fl.s().id;
            self.hasVideo = true;
            fl.p.media.push_back(self);
            QVERIFY(!replaceSources(fl.p, fl.s(), {placed.created[0]}, self.id, false).ok);
        }
        // All or nothing: a file too short for the last clip changes none, and names it.
        fx.p = before;
        MediaItem shorter = online;
        shorter.id = fx.p.newId();
        shorter.name = "short.mov";
        shorter.duration = 4;  // 120 frames: the last clip (120-150) is past its end
        fx.p.media.push_back(shorter);
        const Sequence unchanged = fx.s();
        r = replaceSources(fx.p, fx.s(), clips, shorter.id, false);
        QVERIFY(!r.ok);
        QVERIFY2(r.error.find("too short") != std::string::npos, r.error.c_str());
        QVERIFY(fx.s() == unchanged);
        // A file without timecode cannot be matched by it.
        fx.p.findMedia(shorter.id)->timecode = -1;
        QVERIFY(!replaceSources(fx.p, fx.s(), clips, shorter.id, true).ok);
    }

    void undoRedo() {
        Fixture fx;
        History h;
        Project before = fx.p;
        h.push("Add", fx.p);
        fx.put(V1, 0, 100);
        Project after = fx.p;
        h.push("Razor", fx.p);
        razor(fx.p, fx.s(), V1, 50);
        QCOMPARE(fx.v1().clips.size(), size_t(2));
        QCOMPARE(QString::fromStdString(h.undoLabel()), QString("Razor"));
        QVERIFY(h.undo(fx.p));
        QVERIFY(fx.p == after);
        QVERIFY(h.undo(fx.p));
        QVERIFY(fx.p == before);
        QVERIFY(!h.undo(fx.p));
        QVERIFY(h.redo(fx.p));
        QVERIFY(fx.p == after);
        h.push("Other", fx.p);  // new edit clears redo
        QVERIFY(!h.canRedo());
    }

    void speedRamps() {
        Fixture fx;
        Clip c = makeClip(fx.p, *fx.p.findMedia(fx.media), TrackKind::Video, fx.s());
        c.duration = 60;
        c.sourceIn = 10;
        QVERIFY(!c.ramped());
        QCOMPARE(c.sourceExtent(), 60.0);
        // 100 % to 300 % over the clip: on average twice as fast.
        Param& sp = c.timing.params["speed"];
        sp.addKey(0, 100);
        sp.addKey(60, 300);
        QVERIFY(c.ramped());
        QVERIFY(std::fabs(c.sourceExtent() - 120) < 1e-9);
        QVERIFY(std::fabs(c.sourceOffset(30) - 45) < 1e-9);  // 30 * (1 + 2) / 2
        QVERIFY(std::fabs(c.speedAt(30) - 2) < 1e-4);
        QVERIFY(std::fabs(c.sourceFrameAt(30) - 55) < 1e-9);
        QVERIFY(std::fabs(c.localForSource(55) - 30) < 1e-6);
        // Hold, smooth (eased: the same total, less early on), and beyond the keys.
        sp.keys[0].interp = Interp::Hold;
        QVERIFY(std::fabs(c.sourceOffset(60) - 60) < 1e-9);
        sp.keys[0].interp = Interp::Smooth;
        QVERIFY(std::fabs(c.sourceOffset(60) - 120) < 1e-9);
        auto eased = [](double u) { return u * u * u - u * u * u * u / 2; };  // integral of smoothstep
        QVERIFY(std::fabs(c.sourceOffset(30) - 60 * (0.5 + 2 * eased(0.5))) < 1e-9);  // 41.25: slower early on
        QVERIFY(std::fabs(c.sourceOffset(15) - 60 * (0.25 + 2 * eased(0.25))) < 1e-9);
        QVERIFY(std::fabs(c.sourceOffset(70) - (120 + 30)) < 1e-9);  // 300 % after the last key
        QVERIFY(std::fabs(c.sourceOffset(-5) + 5) < 1e-9);           // 100 % before the first
        sp.keys[0].interp = Interp::Linear;
        // A constant speed multiplies the curve; reversed clips ignore it.
        c.speed = 0.5;
        QVERIFY(std::fabs(c.sourceExtent() - 60) < 1e-9);
        c.speed = 1;
        c.reverse = true;
        QVERIFY(!c.ramped());
        QCOMPARE(c.sourceExtent(), 60.0);
        c.reverse = false;

        // Splitting keeps the picture continuous; trimming the in point follows the curve.
        Id id = overwrite(fx.p, fx.s(), V1, c).created.at(0);
        const double at25 = clipById(fx.s(), id)->sourceFrameAt(25);
        QVERIFY(razor(fx.p, fx.s(), V1, 25).ok);
        const Clip& right = fx.v1().clips.at(1);
        QVERIFY(std::fabs(right.sourceFrameAt(25) - at25) < 1e-9);
        QVERIFY(std::fabs(right.sourceFrameAt(59) - (10 + 120 - c.speedAt(59.5))) < 0.05);
        const double extentBefore = fx.v1().clips[0].sourceExtent() + right.sourceExtent();
        QVERIFY(std::fabs(extentBefore - 120) < 1e-9);
        const double at35 = right.sourceFrameAt(35);
        QVERIFY(trim(fx.p, fx.s(), right.id, Edge::In, 10, TrimMode::Normal).ok);
        const Clip& trimmed = fx.v1().clips.at(1);
        QCOMPARE(trimmed.start, FrameTime(35));
        QVERIFY(std::fabs(trimmed.sourceFrameAt(35) - at35) < 1e-9);  // same picture at the same place
        // Saved with the project.
        Project back;
        QVERIFY(projectFromJson(projectToJson(fx.p), back));
        QVERIFY(back == fx.p);
    }

    void multicamClips() {
        Project p = makeDefaultProject();
        auto addMedia = [&](const char* name, bool video, bool audio, double tc) {
            MediaItem m;
            m.id = p.newId();
            m.kind = video ? MediaKind::Video : MediaKind::Audio;
            m.name = name;
            m.path = std::string("/nonexistent/") + name;
            m.duration = 10.0;
            m.width = 1920;
            m.height = 1080;
            m.fps = {30, 1};
            m.hasVideo = video;
            m.hasAudio = audio;
            m.timecode = tc;
            p.media.push_back(m);
            return m.id;
        };
        const Id camA = addMedia("CamA.mov", true, true, 3600.0);
        const Id camB = addMedia("CamB.mov", true, true, 3601.0);
        const Id lav = addMedia("Lav.wav", false, true, 3599.5);
        std::vector<double> offsets;
        QVERIFY(timecodeOffsets(p, {camA, camB, lav}, offsets));
        std::string err;
        const Id mcMedia = makeMulticam(p, {camA, camB, lav}, offsets, "Interview", &err);
        QVERIFY2(mcMedia, err.c_str());
        const MediaItem& mm = *p.findMedia(mcMedia);
        const Sequence* mc = p.findSequence(mm.sequenceId);
        QVERIFY(mc && mc->multicam);
        QCOMPARE(angleNames(*mc), (std::vector<std::string>{"CamA.mov", "CamB.mov"}));
        QCOMPARE(mc->audioTracks.size(), size_t(3));
        // Synced by timecode: the lav starts first (frame 0), A half a second later, B 1.5 s later.
        QCOMPARE(mc->videoTracks[0].clips[0].start, FrameTime(15));
        QCOMPARE(mc->videoTracks[1].clips[0].start, FrameTime(45));
        QCOMPARE(mc->audioTracks[2].clips[0].start, FrameTime(0));
        QCOMPARE(angleAudioTrack(*mc, 1), 1);
        QCOMPARE(audioTrackAngle(*mc, 2), -1);
        // Without timecode on every item there is no timecode sync.
        p.findMedia(lav)->timecode = -1;
        QVERIFY(!timecodeOffsets(p, {camA, lav}, offsets));

        // On the timeline: a video clip and its linked audio, showing angle 1 and the whole mix.
        Sequence& s = *p.active();
        QVERIFY(edit::placeMedia(p, s, mcMedia, 0, 0, -1, V1, A1, false).ok);
        const Id v = trackAt(s, V1)->clips.at(0).id;
        QCOMPARE(trackAt(s, V1)->clips[0].angle, 0);
        QCOMPARE(trackAt(s, A1)->clips[0].audioAngle, -1);
        QVERIFY(edit::switchAngle(p, s, v, 1, 0, false, false).ok);
        QCOMPARE(edit::clipById(s, v)->angle, 1);
        QVERIFY(!edit::switchAngle(p, s, v, 5, 0, false, false).ok);
        // Cutting to angle 0 at frame 100: picture and sound are cut together.
        Result r = edit::switchAngle(p, s, v, 0, 100, true, true);
        QVERIFY(r.ok);
        QCOMPARE(trackAt(s, V1)->clips.size(), size_t(2));
        QCOMPARE(trackAt(s, A1)->clips.size(), size_t(2));
        QCOMPARE(trackAt(s, V1)->clips[0].angle, 1);
        QCOMPARE(trackAt(s, V1)->clips[1].angle, 0);
        QCOMPARE(trackAt(s, V1)->clips[1].start, FrameTime(100));
        QCOMPARE(trackAt(s, A1)->clips[0].audioAngle, -1);  // audio follows only from the cut on
        QCOMPARE(trackAt(s, A1)->clips[1].audioAngle, 0);
        QCOMPARE(trackAt(s, V1)->clips[1].linkGroup, trackAt(s, A1)->clips[1].linkGroup);
        QVERIFY(trackAt(s, V1)->clips[1].linkGroup != trackAt(s, V1)->clips[0].linkGroup);
        QVERIFY(edit::setAudioAngle(p, s, trackAt(s, A1)->clips[1].id, 2).ok);
        QCOMPARE(trackAt(s, A1)->clips[1].audioAngle, 2);
        QVERIFY(!edit::setAudioAngle(p, s, trackAt(s, A1)->clips[1].id, 3).ok);

        // Automatic changes in multicam frames: the clip is cut wherever the angle changes.
        Sequence& s2 = s;
        removeClips(p, s2, expandLinks(s2, {trackAt(s2, V1)->clips[0].id, trackAt(s2, V1)->clips[1].id}), false);
        QVERIFY(trackAt(s2, V1)->clips.empty() && trackAt(s2, A1)->clips.empty());
        QVERIFY(edit::placeMedia(p, s2, mcMedia, 30, 60, 300, V1, A1, false).ok);  // shows multicam frames 60..299
        const Id mcClip = trackAt(s2, V1)->clips.at(0).id;
        r = edit::applyAngleChanges(p, s2, mcClip, {{0, 1}, {90, 0}, {150, 0}, {200, 1}, {400, 0}}, false);
        QVERIFY2(r.ok, r.error.c_str());
        const auto& vc = trackAt(s2, V1)->clips;
        QCOMPARE(vc.size(), size_t(3));
        QCOMPARE(vc[0].angle, 1);
        QCOMPARE(vc[1].start, FrameTime(60));  // multicam frame 90 = timeline 30 + (90 - 60)
        QCOMPARE(vc[1].angle, 0);
        QCOMPARE(vc[2].start, FrameTime(170));
        QCOMPARE(vc[2].angle, 1);
        QCOMPARE(trackAt(s2, A1)->clips.size(), size_t(3));

        // Flattening puts the angles' own clips in their place.
        r = edit::flattenMulticam(p, s2, {vc[0].id, vc[1].id, vc[2].id});
        QVERIFY2(r.ok, r.error.c_str());
        const auto& flat = trackAt(s2, V1)->clips;
        QCOMPARE(flat.size(), size_t(3));
        QCOMPARE(flat[0].mediaId, camB);
        QCOMPARE(flat[1].mediaId, camA);
        QCOMPARE(flat[2].mediaId, camB);
        QCOMPARE(flat[0].start, FrameTime(30));
        // Camera A starts at multicam frame 15: multicam frame 90 is its frame 75.
        QCOMPARE(flat[1].sourceIn, 75.0);
        QCOMPARE(flat[2].sourceIn, 200.0 - 45.0);
        // The whole-mix audio stays a multicam clip.
        QVERIFY(multicamSequence(p, trackAt(s2, A1)->clips.at(0)));

        // Saved with the project.
        trackAt(s2, A1)->clips[0].audioAngle = 1;
        Project back;
        QVERIFY(projectFromJson(projectToJson(p), back));
        QVERIFY(back == p);
        QVERIFY(back.findSequence(mm.sequenceId)->multicam);
    }

    void projectRoundTrip() {
        Fixture fx;
        auto r = placeMedia(fx.p, fx.s(), fx.media, 0, 15, 75, V1, A1, false);
        Clip* v = clipById(fx.s(), r.created[0]);
        v->effects.push_back(makeEffect(fx.p, "color_correct"));
        v->effects.back().params["saturation"].addKey(0, 0.5, Interp::Smooth);
        v->effects.back().params["saturation"].addKey(20, 1.5);
        v->motion.params["rotation"] = Param(12.5);
        v->blendMode = "screen";
        Clip title = makeGeneratorClip(fx.p, "title", 60);
        title.start = 100;
        title.generator.strings["text"] = "Hello\nWorld — ünïcode";
        overwrite(fx.p, fx.s(), V2, title);
        addTransition(fx.p, fx.s(), r.created[0], Edge::In, "wipe", 10);
        addMarker(fx.s(), Marker{42, 0, "Beat", "drop here", 3});
        fx.s().inPoint = 5;
        fx.s().outPoint = 50;
        trackAt(fx.s(), A1)->volumeDb = -3;
        fx.s().colorSpace = "rec2100hlg";
        fx.s().hdrPeakNits = 1600;
        fx.p.findMedia(fx.media)->colorSpace = "rec2100pq";
        fx.p.findMedia(fx.media)->colorOverride = "slog3-sgamut3cine";
        // An object mask: clicks on two frames and two segmented frames.
        {
            auto obj = std::make_shared<ObjectMask>();
            obj->fps = 29.97;
            obj->prompts[12] = {{0.25, 0.5, 1}, {0.75, 0.125, 0}};
            obj->prompts[40] = {{0.1, 0.2, 2}, {0.6, 0.7, 3}};
            std::vector<float> logits(size_t(kObjectGrid) * kObjectGrid);
            for (int y = 0; y < kObjectGrid; ++y)
                for (int x = 0; x < kObjectGrid; ++x)
                    logits[size_t(y) * kObjectGrid + size_t(x)] = float(40 - std::hypot(x - 100.0, y - 120.0)) * 0.37f;
            obj->frames[12] = packObjectLogits(logits.data());
            obj->frames[13] = packObjectLogits(logits.data());
            // A second object, named and cut out of the mask.
            ObjectMask cut;
            cut.fps = obj->fps;
            cut.name = "Mic";
            cut.subtract = true;
            cut.prompts[12] = {{0.5, 0.5, 1}};
            cut.frames[12] = packObjectLogits(logits.data());
            obj->more.push_back(cut);
            QCOMPARE(obj->count(), 2);
            QCOMPARE(obj->object(1).name, std::string("Mic"));
            QCOMPARE(&obj->object(7), &obj->more.back());  // (out of range: the last)
            v->effects.back().params["mask.shape"] = Param(3.0);
            v->effects.back().object = obj;
            // Packed to 1/8 of a logit, clamped where the sigmoid is flat; a few kB a frame.
            std::vector<float> back;
            QVERIFY(obj->logits(12, back));
            for (size_t i = 0; i < logits.size(); ++i)
                QVERIFY(std::fabs(back[i] - std::clamp(logits[i], -15.875f, 15.875f)) <= 1.0f / 16 + 1e-6f);
            QVERIFY2(obj->frames[12].size() < 8000, qPrintable(QString::number(obj->frames[12].size())));
            QVERIFY(std::fabs(objectCoverage(back) - objectCoverage(logits)) < 0.001);
            QVERIFY(obj->logitsAt(12.5 / 29.97, back) && !obj->logitsAt(14.2 / 29.97, back));
            QCOMPARE(obj->frameAt(13 / 29.97), int64_t(13));  // the frame on screen, not the nearest
            QCOMPARE(obj->frameAt(13.9 / 29.97), int64_t(13));
        }
        std::string json = projectToJson(fx.p);
        Project back;
        std::string err;
        QVERIFY2(projectFromJson(json, back, &err), err.c_str());
        QVERIFY(back == fx.p);
        QVERIFY(clipById(*back.active(), r.created[0])->effects.back().object != v->effects.back().object);  // equal by value
        // Garbage is rejected with a message.
        QVERIFY(!projectFromJson("{nope", back, &err));
        QVERIFY(!err.empty());
        QVERIFY(!projectFromJson("{\"format\":\"other\"}", back, &err));
    }

    void keyframeLines() {
        // The volume scale: silence at the bottom, +6 dB at the top, 0 dB at 71 %.
        QCOMPARE(gainToLevel(kGainLineMaxDb), 1.0);
        QCOMPARE(gainToLevel(kGainLineMinDb), 0.0);
        QCOMPARE(gainToLevel(-200), 0.0);
        QVERIFY(std::fabs(gainToLevel(0) - std::sqrt(0.5)) < 0.01);
        QVERIFY(std::fabs(gainToLevel(-6.02) - 0.5) < 0.01);
        for (double db : {-40.0, -12.0, -3.0, 0.0, 4.5}) QVERIFY(std::fabs(levelToGain(gainToLevel(db)) - db) < 1e-9);
        QCOMPARE(levelToGain(0), kGainLineMinDb);
        QCOMPARE(levelToGain(2), kGainLineMaxDb);

        // Dragging the line: the static value, or the keys around the point.
        Param flat(-3);
        offsetLine(flat, 10, -2, -60, 6);
        QCOMPARE(flat.value, -5.0);
        offsetLine(flat, 10, 100, -60, 6);
        QCOMPARE(flat.value, 6.0);
        Param keyed;
        keyed.addKey(10, 0);
        keyed.addKey(20, -6);
        keyed.addKey(30, -12);
        offsetLine(keyed, 15, -1, -60, 6);  // between the first two
        QCOMPARE(keyed.keys[0].v, -1.0);
        QCOMPARE(keyed.keys[1].v, -7.0);
        QCOMPARE(keyed.keys[2].v, -12.0);
        offsetLine(keyed, 2, 3, -60, 6);  // before the first: the first
        QCOMPARE(keyed.keys[0].v, 2.0);
        offsetLine(keyed, 99, -100, -60, 6);  // after the last: the last, clamped
        QCOMPARE(keyed.keys[2].v, -60.0);
        offsetLine(keyed, 20, 1, -60, 6);  // on a key: it and the next
        QCOMPARE(keyed.keys[1].v, -6.0);
        QCOMPARE(keyed.keys[2].v, -59.0);

        // Moving a key stays between its neighbours and inside the clip.
        QCOMPARE(moveKey(keyed, 20, 25, -4, 99), FrameTime(25));
        QCOMPARE(keyed.keys[1].t, FrameTime(25));
        QCOMPARE(keyed.keys[1].v, -4.0);
        QCOMPARE(moveKey(keyed, 25, 50, -4, 99), FrameTime(29));
        QCOMPARE(moveKey(keyed, 10, -5, 0, 99), FrameTime(0));
        QCOMPARE(moveKey(keyed, 30, 500, 0, 99), FrameTime(99));
        QCOMPARE(moveKey(keyed, 31, 40, 0, 99), FrameTime(-1));
        QCOMPARE(keyed.keys.size(), size_t(3));

        // Moving several keys together: as far as the keys that stay and the clip allow.
        Param many;
        for (FrameTime t : {10, 20, 30, 40}) many.addKey(t, double(t));
        QCOMPARE(shiftRange(many, {20, 30}, 99), (std::pair<FrameTime, FrameTime>{-9, 9}));
        QCOMPARE(shiftRange(many, {40}, 50), (std::pair<FrameTime, FrameTime>{-9, 10}));
        QCOMPARE(shiftRange(many, {10, 20, 30, 40}, 99), (std::pair<FrameTime, FrameTime>{-10, 59}));
        shiftKeys(many, {20, 30}, 5);
        QCOMPARE(many.keys[1].t, FrameTime(25));
        QCOMPARE(many.keys[1].v, 20.0);  // values travel with their keys
        QCOMPARE(many.keys[2].t, FrameTime(35));
        // Addressing a clip's parameters.
        Fixture fx;
        Clip c = makeClip(fx.p, *fx.p.findMedia(fx.media), TrackKind::Video, fx.s());
        c.effects.push_back(makeEffect(fx.p, "gaussian_blur"));
        c.effects.back().params["radius"].addKey(5, 3);
        const ParamAddress blur{ParamSlot::Effect, c.effects.back().id, "radius"};
        QVERIFY(findParam(c, blur) && findParam(c, blur)->keyAt(5));
        QVERIFY(!findParam(c, ParamAddress{ParamSlot::Effect, 999999, "radius"}));
        QCOMPARE(paramOwner(c, ParamAddress{ParamSlot::Motion, 0, "opacity"}), &c.motion);
        QVERIFY(findParam(c, ParamAddress{ParamSlot::Motion, 0, "opacity"}));
    }

    void autoTagging() {
        // Labels as orthogonal directions, and samples that mix one label from some categories.
        const auto& cats = tagCategories();
        QCOMPARE(int(cats.size()), 4);
        LabelEmbeddings labels;
        int dim = 0;
        for (const auto& c : cats) dim += int(c.labels.size());
        int axis = 0;
        for (const auto& c : cats) {
            labels.emplace_back();
            for (size_t l = 0; l < c.labels.size(); ++l) {
                std::vector<float> e(size_t(dim), 0.f);
                e[size_t(axis++)] = 1.f;
                labels.back().push_back(e);
            }
        }
        auto mix = [&](std::vector<std::pair<size_t, size_t>> parts) {
            std::vector<float> e(size_t(dim), 0.f);
            for (auto [c, l] : parts)
                for (size_t i = 0; i < e.size(); ++i) e[i] += labels[c][l][i];
            double len = 0;
            for (float x : e) len += double(x) * x;
            for (float& x : e) x = float(x / std::sqrt(len));
            return e;
        };
        // Ten samples 2 s apart: close-ups then wide shots, all interior, daylight in the first three.
        VisualIndex v;
        v.step = 2;
        for (int k = 0; k < 10; ++k) {
            std::vector<std::pair<size_t, size_t>> parts{{0, k < 6 ? 0u : 2u}, {1, 0}};
            if (k < 3) parts.push_back({2, 0});
            v.add(k * 2.0, mix(parts));
        }
        AutoTags t = autoTags(v, labels);
        QCOMPARE(t.keywords, (std::vector<std::string>{"Close-up", "Wide shot", "Interior"}));  // daylight is too little of it
        auto run = [&](const char* k) {
            for (const TagRun& r : t.runs)
                if (r.keyword == k) return std::pair{r.start, r.end};
            return std::pair{-1.0, -1.0};
        };
        QCOMPARE(run("Close-up"), (std::pair{0.0, 11.0}));
        QCOMPARE(run("Wide shot"), (std::pair{11.0, 19.0}));
        QCOMPARE(run("Interior"), (std::pair{0.0, 19.0}));
        QCOMPARE(run("Day"), (std::pair{0.0, 5.0}));  // a run, though not a keyword
        QVERIFY(std::is_sorted(t.runs.begin(), t.runs.end(), [](const TagRun& a, const TagRun& b) { return a.start < b.start; }));
        // Part of the footage, as for a subclip.
        QCOMPARE(autoTags(v, labels, 12, 18).keywords, (std::vector<std::string>{"Wide shot", "Interior"}));
        Fixture fx;
        MediaItem& m = *fx.p.findMedia(fx.media);
        m.visual = std::make_shared<const VisualIndex>(v);
        auto sub = makeSubclip(fx.p, fx.media, 0, 4.5);
        QCOMPARE(autoTagMedia(fx.p, *sub, labels).keywords, (std::vector<std::string>{"Close-up", "Interior", "Day"}));
        QCOMPARE(autoTagMedia(fx.p, m, labels).keywords, t.keywords);
        m.visual.reset();
        QVERIFY(autoTagMedia(fx.p, m, labels).keywords.empty());
        // An undecided sample takes no label; "no people" never becomes a keyword.
        VisualIndex unsure;
        unsure.add(0, mix({{0, 0}, {0, 1}}));
        unsure.add(1, mix({{3, 1}}));
        QVERIFY(autoTags(unsure, labels).keywords.empty());
    }

    void bleepWordsAndCaptions() {
        QCOMPARE(maskWord("damn,"), std::string("d***,"));
        QCOMPARE(maskWord("\"Shit!\""), std::string("\"S***!\""));
        QVERIFY(isProfanity("Fucking.") && isProfanity("BULLSHIT") && !isProfanity("duck") && !isProfanity("hello"));
        Effect e = makeEffect("bleep", 1);
        setBleepRanges(e, {{2.0, 2.5}, {1.0, 1.2}, {2.4, 3.0}});
        const auto r = bleepRanges(e);
        QCOMPARE(r.size(), size_t(2));
        QCOMPARE(r[1], (SecondsRange{2.0, 3.0}));
        // A clip playing source 10-20 s from timeline 4 s (25 fps), and a caption over the words.
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        s.fps = {25, 1};
        MediaItem m;
        m.id = p.newId();
        m.kind = MediaKind::Audio;
        m.hasAudio = true;
        m.duration = 30;
        m.transcript = std::make_shared<Transcript>();
        p.media.push_back(m);
        Clip c;
        c.id = p.newId();
        c.mediaId = m.id;
        c.start = 100;
        c.duration = 250;
        c.sourceIn = 250;
        s.audioTracks[0].clips.push_back(c);
        CaptionTrack ct;
        Caption cap;
        cap.start = 125;
        cap.end = 175;
        cap.text = "well damn it\nall";
        cap.wordTimes = {0.0, 0.3, 0.6, 0.8};
        ct.captions.push_back(cap);
        s.captionTracks.push_back(ct);
        TranscriptWord w;
        w.text = "damn";
        w.start = 5.6;  // timeline seconds: frames 140-150, source 11.6-12.0 s
        w.end = 6.0;
        const edit::Result res = bleepWords(p, s, {w});
        QVERIFY2(res.ok, res.error.c_str());
        const Clip& after = s.audioTracks[0].clips[0];
        QCOMPARE(after.effects.size(), size_t(1));
        const auto br = bleepRanges(after.effects[0]);
        QCOMPARE(br.size(), size_t(1));
        QVERIFY(std::fabs(br[0].first - 11.6) < 1e-6 && std::fabs(br[0].second - 12.0) < 1e-6);
        QCOMPARE(s.captionTracks[0].captions[0].text, std::string("well d*** it\nall"));
        // Bleeping again adds to the same effect; nothing under a word is an error.
        w.start = 8.0;
        w.end = 8.2;
        QVERIFY(bleepWords(p, s, {w}).ok);
        QCOMPARE(bleepRanges(s.audioTracks[0].clips[0].effects[0]).size(), size_t(2));
        w.start = 50;
        w.end = 51;
        QVERIFY(!bleepWords(p, s, {w}).ok);
        // In the effects list it is there to remove, but not offered to add.
        QVERIFY(findEffectInfo("bleep") && findEffectInfo("bleep")->hidden);
    }

    void checkerboardDialogue() {
        // An interview at 25 fps: the host (0), a guest (1), the host again, a second guest (2).
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        s.fps = {25, 1};
        while (s.audioTracks.size() < 2) edit::addTrack(p, s, TrackKind::Audio);
        s.audioTracks.resize(2);
        MediaItem m;
        m.id = p.newId();
        m.name = "interview.wav";
        m.kind = MediaKind::Audio;
        m.hasAudio = true;
        m.duration = 20;
        auto t = std::make_shared<Transcript>();
        auto seg = [&](double a, double b, int speaker, const char* text) {
            TranscriptSegment g;
            g.start = a;
            g.end = b;
            g.speaker = speaker;
            g.text = text;
            t->segments.push_back(g);
        };
        seg(1.0, 3.0, 0, "So tell me");
        seg(3.0, 4.0, 0, "about it.");
        seg(4.5, 6.0, 1, "Well, it began");
        seg(6.6, 8.0, 0, "Really?");
        seg(8.2, 10.0, 2, "Yes, I was there.");
        seg(10.5, 12.0, 1, "Out of range");  // after the clip
        t->speakerNames = {"Host", "Ana", "Ben"};
        m.transcript = t;
        p.media.push_back(m);
        Clip c;
        c.id = p.newId();
        c.mediaId = m.id;
        c.start = 100;
        c.duration = 225;  // source 0.5 s to 9.5 s
        c.sourceIn = 12.5;
        c.audio = makeEffect(p, "volume");
        Param gain;
        gain.addKey(0, 0.0);
        gain.addKey(200, -6.0);
        c.audio.params["gain_db"] = gain;
        s.audioTracks[0].clips.push_back(c);
        // Something already on A2 where Ana speaks, so she gets a track of her own.
        Clip busy = c;
        busy.id = p.newId();
        busy.start = 200;
        busy.duration = 10;
        s.audioTracks[1].clips.push_back(busy);
        const size_t tracksBefore = s.audioTracks.size();

        int people = 0;
        const edit::Result r = checkerboardBySpeaker(p, s, c.id, &people);
        QVERIFY2(r.ok, r.error.c_str());
        QCOMPARE(people, 3);
        QCOMPARE(r.created.size(), size_t(4));
        // Cuts in the middle of each gap: 4.25 s, 6.3 s and 8.1 s of source, at 106.25, 157.5 and 202.5 frames.
        const Track& host = s.audioTracks[0];
        QCOMPARE(host.clips.size(), size_t(2));
        QCOMPARE(host.clips[0].start, FrameTime(100));
        QCOMPARE(host.clips[0].end(), FrameTime(194));   // 100 + 4.25 * 25 - 12.5
        QCOMPARE(host.clips[1].start, FrameTime(245));
        QCOMPARE(host.clips[1].end(), FrameTime(290));
        QCOMPARE(s.audioTracks.size(), tracksBefore + 1);  // Ana could not go on A2
        const Track& ana = s.audioTracks.back();
        QCOMPARE(ana.name, std::string("Ana"));
        QCOMPARE(ana.clips.size(), size_t(1));
        QCOMPARE(ana.clips[0].start, FrameTime(194));
        QCOMPARE(ana.clips[0].sourceIn, 12.5 + 94);  // carries on in the source where the host's part stopped
        QCOMPARE(ana.clips[0].linkGroup, Id(0));
        const Track& a2 = s.audioTracks[1];  // Ben fits on A2
        QCOMPARE(a2.clips.size(), size_t(2));
        QCOMPARE(a2.clips[1].start, FrameTime(290));
        QCOMPARE(a2.clips[1].end(), FrameTime(325));
        // Together they cover the clip, gain keyframes moved with each part.
        QCOMPARE(host.clips[1].audio.p("gain_db", 0), -6.0 * 145 / 200);
        // Errors: one speaker, no labels, video.
        QVERIFY(!checkerboardBySpeaker(p, s, host.clips[0].id).ok);
        Clip plain = c;
        plain.id = p.newId();
        plain.start = 1000;
        MediaItem bare = m;
        bare.id = p.newId();
        bare.transcript.reset();
        p.media.push_back(bare);
        plain.mediaId = bare.id;
        s.audioTracks[0].clips.push_back(plain);
        QVERIFY(!checkerboardBySpeaker(p, s, plain.id).ok);
    }

    void compoundFileRoundTrip() {
        // Storages in storages, many small streams (the mini stream), a big one, and names that sort by length first.
        CfbEntry root;
        root.storage = true;
        root.clsid[0] = 0xb3;
        std::mt19937 rng(3);
        for (int i = 0; i < 40; ++i) {
            CfbEntry st;
            st.storage = true;
            st.name = "Storage " + std::to_string(i);
            st.clsid[15] = uint8_t(i);
            for (int k = 0; k < 5; ++k) {
                CfbEntry s;
                s.name = std::string(size_t(k + 1), char('a' + k)) + std::to_string(i);
                s.data.resize(size_t(rng() % 300 + k * 7), char('0' + k));
                st.children.push_back(s);
            }
            root.children.push_back(st);
        }
        CfbEntry big;
        big.name = "big";
        for (int i = 0; i < 300000; ++i) big.data += char(rng() & 0xff);
        root.children.push_back(big);
        CfbEntry empty;
        empty.name = "empty";
        root.children.push_back(empty);
        QTemporaryDir dir;
        const std::string path = (dir.path() + "/test.cfb").toStdString();
        std::string err;
        QVERIFY2(writeCompoundFile(path, root, &err), err.c_str());
        CfbEntry back;
        QVERIFY2(readCompoundFile(path, back, &err), err.c_str());
        QCOMPARE(back.clsid[0], uint8_t(0xb3));
        QCOMPARE(back.children.size(), root.children.size());
        for (const CfbEntry& want : root.children) {
            const CfbEntry* got = back.find(want.name);
            QVERIFY2(got, want.name.c_str());
            QCOMPARE(got->storage, want.storage);
            QCOMPARE(got->data, want.data);
            QCOMPARE(got->clsid, want.clsid);
            for (const CfbEntry& w : want.children) {
                const CfbEntry* g = got->find(w.name);
                QVERIFY(g && g->data == w.data);
            }
        }
        QVERIFY(back.at("Storage 7/ccc7") && back.at("Storage 7/ccc7")->data.size() > 0);
        // Version 4: 4096-byte sectors.
        QFile f(QString::fromStdString(path));
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray head = f.read(32);
        QCOMPARE(uint8_t(head[26]), uint8_t(4));
        QCOMPARE(uint8_t(head[30]), uint8_t(12));
        f.close();

        // Damaged or hostile files are refused or read as far as they make sense, never read past or looped over.
        QFile src(QString::fromStdString(path));
        QVERIFY(src.open(QIODevice::ReadOnly));
        const QByteArray good = src.readAll();
        src.close();
        auto attempt = [&](QByteArray bytes) {
            const std::string bad = (dir.path() + "/bad.cfb").toStdString();
            QFile o(QString::fromStdString(bad));
            if (!o.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
            o.write(bytes);
            o.close();
            CfbEntry r;
            std::string e;
            return readCompoundFile(bad, r, &e);
        };
        auto put32 = [](QByteArray& b, int at, uint32_t v) {
            for (int i = 0; i < 4; ++i) b[at + i] = char((v >> (8 * i)) & 0xff);
        };
        QByteArray hostile = good.left(512);
        put32(hostile, 68, 0x7FFFFF);  // a DIFAT sector far past the end
        put32(hostile, 72, 1);
        QVERIFY(!attempt(hostile));
        hostile = good;
        hostile[30] = char(40);  // an impossible sector size
        QVERIFY(!attempt(hostile));
        // A directory whose first entry under the root points back at itself on every side: read once, not forever.
        CfbEntry loop;
        loop.name = "Root Entry";
        loop.storage = true;
        CfbEntry one;
        one.name = "one";
        one.data = "x";
        loop.children.push_back(one);
        const std::string loopPath = (dir.path() + "/loop.cfb").toStdString();
        QVERIFY(writeCompoundFile(loopPath, loop, &err));
        QFile lf(QString::fromStdString(loopPath));
        QVERIFY(lf.open(QIODevice::ReadOnly));
        QByteArray looped = lf.readAll();
        lf.close();
        const int sectorSize = 1 << (uint8_t(looped[30]) | uint8_t(looped[31]) << 8);
        const uint32_t dirSector = uint32_t(uint8_t(looped[48]) | uint8_t(looped[49]) << 8 | uint8_t(looped[50]) << 16 | uint8_t(looped[51]) << 24);
        const int entry1 = (int(dirSector) + 1) * sectorSize + 128;
        put32(looped, entry1 + 68, 1);
        put32(looped, entry1 + 72, 1);
        put32(looped, entry1 + 76, 1);
        CfbEntry lr;
        std::string le;
        QFile lo(QString::fromStdString(loopPath));
        QVERIFY(lo.open(QIODevice::WriteOnly | QIODevice::Truncate));
        lo.write(looped);
        lo.close();
        QVERIFY(readCompoundFile(loopPath, lr, &le));
        QCOMPARE(lr.children.size(), size_t(1));
        // A long run of siblings (a writer's unbalanced tree) is read whole.
        CfbEntry many;
        many.name = "Root Entry";
        many.storage = true;
        for (int i = 0; i < 300; ++i) {
            CfbEntry c;
            c.name = "child" + std::to_string(i);
            c.data = std::string(8, char(i));
            many.children.push_back(c);
        }
        const std::string manyPath = (dir.path() + "/many.cfb").toStdString();
        QVERIFY(writeCompoundFile(manyPath, many, &err));
        CfbEntry mr;
        QVERIFY(readCompoundFile(manyPath, mr, &err));
        QCOMPARE(mr.children.size(), size_t(300));
    }

    void projectLocksAndProductions() {
        QTemporaryDir dir;
        const std::string proj = (dir.path() + "/Reel 1.montage").toStdString();
        Project p = makeDefaultProject();
        QVERIFY(saveProject(p, proj));
        // Free, then this process's: a hidden file beside the project.
        QCOMPARE(projectLockStatus(proj).state, LockState::Free);
        QCOMPARE(acquireProjectLock(proj), LockResult::Acquired);
        const QString lockFile = QString::fromStdString(lockPathFor(proj));
        QVERIFY(QFileInfo::exists(lockFile) && QFileInfo(lockFile).fileName().startsWith('.'));
        LockStatus st = projectLockStatus(proj);
        QCOMPARE(st.state, LockState::Mine);
        QCOMPARE(st.owner.pid, qint64(QCoreApplication::applicationPid()));
        QCOMPARE(acquireProjectLock(proj), LockResult::Acquired);  // again: still ours
        QVERIFY(refreshProjectLock(proj));
        releaseProjectLock(proj);
        QCOMPARE(projectLockStatus(proj).state, LockState::Free);
        // Someone on another machine, heard from just now: theirs, never taken or let go from here.
        auto writeLock = [&](const QString& host, qint64 pid, int secondsAgo) {
            const QString t = QDateTime::currentDateTimeUtc().addSecs(-secondsAgo).toString(Qt::ISODateWithMs);
            QFile f(lockFile);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(QJsonDocument(QJsonObject{{"user", "sam"}, {"host", host}, {"app", "Montage"}, {"pid", double(pid)}, {"since", t}, {"heartbeat", t}}).toJson());
            f.close();
            QVERIFY(f.open(QIODevice::ReadWrite));
            f.setFileTime(QDateTime::currentDateTime().addSecs(-secondsAgo), QFileDevice::FileModificationTime);
            f.close();
        };
        writeLock("edit-bay-2", 4242, 5);
        st = projectLockStatus(proj);
        QCOMPARE(st.state, LockState::Theirs);
        QCOMPARE(st.owner.describe(), std::string("sam on edit-bay-2"));
        LockOwner holder;
        QCOMPARE(acquireProjectLock(proj, &holder), LockResult::HeldByOther);
        QCOMPARE(holder.user, std::string("sam"));
        QVERIFY(!refreshProjectLock(proj));
        releaseProjectLock(proj);
        QCOMPARE(projectLockStatus(proj).state, LockState::Theirs);
        // Not heard from for longer than the stale time: taken over.
        writeLock("edit-bay-2", 4242, kLockStaleSeconds + 60);
        QCOMPARE(projectLockStatus(proj).state, LockState::Stale);
        QCOMPARE(acquireProjectLock(proj), LockResult::Acquired);
        QCOMPARE(projectLockStatus(proj).state, LockState::Mine);
        releaseProjectLock(proj);
        // On this machine with its process gone: stale at once.
        QProcess gone;
        gone.start(QCoreApplication::applicationFilePath(), {"-functions"});
        QVERIFY(gone.waitForStarted());
        const qint64 deadPid = gone.processId();
        QVERIFY(gone.waitForFinished());
        writeLock(QSysInfo::machineHostName(), deadPid, 1);
        QCOMPARE(projectLockStatus(proj).state, LockState::Stale);
        // A lock file being written just now (not yet readable) is someone's; an old damaged one is stale.
        {
            QFile f(lockFile);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write("{\"us");
            f.close();
        }
        QCOMPARE(projectLockStatus(proj).state, LockState::Theirs);
        {
            QFile f(lockFile);
            QVERIFY(f.open(QIODevice::ReadWrite));
            f.setFileTime(QDateTime::currentDateTime().addSecs(-(kLockStaleSeconds + 60)), QFileDevice::FileModificationTime);
        }
        QCOMPARE(projectLockStatus(proj).state, LockState::Stale);
        QFile::remove(lockFile);
        // A heartbeat from the future (a clock running ahead) is not believed: the file's own age decides.
        {
            const QString future = QDateTime::currentDateTimeUtc().addDays(1).toString(Qt::ISODateWithMs);
            QFile f(lockFile);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(QJsonDocument(QJsonObject{{"user", "sam"}, {"host", "edit-bay-2"}, {"pid", 4242.0}, {"since", future}, {"heartbeat", future}}).toJson());
            f.close();
            QVERIFY(f.open(QIODevice::ReadWrite));
            f.setFileTime(QDateTime::currentDateTime().addSecs(-(kLockStaleSeconds + 60)), QFileDevice::FileModificationTime);
        }
        QCOMPARE(projectLockStatus(proj).state, LockState::Stale);
        QFile::remove(lockFile);
        // Renewing: a lock file gone missing (the drive briefly away) is written again; one that cannot be read just
        // now leaves the lock held; only one naming someone else means it was taken over.
        QCOMPARE(acquireProjectLock(proj), LockResult::Acquired);
        QFile::remove(lockFile);
        QCOMPARE(refreshProjectLockState(proj), RefreshResult::Held);
        QCOMPARE(projectLockStatus(proj).state, LockState::Mine);
        {
            QFile f(lockFile);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write("{\"us");
        }
        QCOMPARE(refreshProjectLockState(proj), RefreshResult::Unknown);
        QVERIFY(refreshProjectLock(proj));
        writeLock("edit-bay-2", 4242, 5);
        QCOMPARE(refreshProjectLockState(proj), RefreshResult::Lost);
        QVERIFY(!refreshProjectLock(proj));
        QFile::remove(lockFile);
        // This process's own lock is known by its token, whatever the machine is called now.
        QCOMPARE(acquireProjectLock(proj), LockResult::Acquired);
        {
            QFile f(lockFile);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QJsonObject j = QJsonDocument::fromJson(f.readAll()).object();
            f.close();
            QVERIFY(!j.value("token").toString().isEmpty());
            j["host"] = "renamed-laptop";
            j["pid"] = 1;
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(QJsonDocument(j).toJson());
        }
        QCOMPARE(projectLockStatus(proj).state, LockState::Mine);
        releaseProjectLock(proj);
        QVERIFY(!QFileInfo::exists(lockFile));

        // A production: projects in its folder and below, who is editing each, found from a project inside it.
        const std::string prod = (dir.path() + "/Feature").toStdString();
        QVERIFY(createProduction(prod, "The Feature"));
        QVERIFY(isProduction(prod) && !isProduction(dir.path().toStdString()));
        QCOMPARE(productionName(prod), std::string("The Feature"));
        QVERIFY(QDir().mkpath(QString::fromStdString(prod) + "/Reels"));
        const std::string assembly = prod + "/Assembly.montage", reel1 = prod + "/Reels/Reel 1.montage", reel2 = prod + "/Reels/Reel 2.montage";
        for (const std::string& f : {assembly, reel1, reel2}) QVERIFY(saveProject(p, f));
        QCOMPARE(acquireProjectLock(reel1), LockResult::Acquired);
        {
            const QString t = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
            QFile f(QString::fromStdString(lockPathFor(reel2)));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QJsonDocument(QJsonObject{{"user", "alex"}, {"host", "bay-3"}, {"pid", 7}, {"since", t}, {"heartbeat", t}}).toJson());
        }
        const auto list = listProduction(prod);
        QCOMPARE(list.size(), size_t(3));  // the lock files are not projects
        QCOMPARE(list[0].relative, std::string("Assembly.montage"));
        QCOMPARE(list[1].relative, std::string("Reels/Reel 1.montage"));
        QCOMPARE(list[2].relative, std::string("Reels/Reel 2.montage"));
        QCOMPARE(list[0].lock.state, LockState::Free);
        QCOMPARE(list[1].lock.state, LockState::Mine);
        QCOMPARE(list[2].lock.state, LockState::Theirs);
        QCOMPARE(list[2].lock.owner.describe(), std::string("alex on bay-3"));
        QCOMPARE(QString::fromStdString(productionOf(reel1)), QDir(QString::fromStdString(prod)).absolutePath());
        QVERIFY(productionOf(proj).empty());
        releaseProjectLock(reel1);
    }

    void importSequencesFromAnotherProject() {
        // The source: "Main" (a picture clip and its linked sound, a subclip, a compressor keyed by A2) nesting "Nest".
        Project a = makeDefaultProject();
        MediaItem cam;
        cam.id = a.newId();
        cam.kind = MediaKind::Video;
        cam.name = "A001";
        cam.path = "/media/A001.mov";
        cam.duration = 10;
        cam.hasVideo = cam.hasAudio = true;
        cam.fps = {25, 1};
        cam.bin = "Day 1";
        a.media.push_back(cam);
        MediaItem sub = cam;
        sub.id = a.newId();
        sub.name = "A001 take 2";
        sub.subclipOf = cam.id;
        sub.subclipIn = 2, sub.subclipOut = 4;
        a.media.push_back(sub);
        Sequence& main = *a.active();
        main.name = "Main";
        edit::addTrack(a, main, TrackKind::Audio);
        edit::addTrack(a, main, TrackKind::Video);
        Clip v;
        v.id = a.newId();
        v.mediaId = cam.id;
        v.duration = 50;
        v.linkGroup = a.newId();
        Clip snd = v;
        snd.id = a.newId();
        main.videoTracks[0].clips.push_back(v);
        main.audioTracks[0].clips.push_back(snd);
        Clip take = v;
        take.id = a.newId();
        take.mediaId = sub.id;
        take.start = 60;
        take.linkGroup = 0;
        main.videoTracks[0].clips.push_back(take);
        Effect comp = makeEffect(a, "compressor");
        comp.strings["sidechain"] = std::to_string(main.audioTracks[1].id);
        main.audioTracks[0].effects = {comp};
        const Id nestId = edit::duplicateSequence(a, main.id, "Nest");
        Id nestMedia = 0;
        for (const MediaItem& m : a.media)
            if (m.kind == MediaKind::Sequence && m.sequenceId == nestId) nestMedia = m.id;
        QVERIFY(nestMedia);
        Clip nested;
        nested.id = a.newId();
        nested.mediaId = nestMedia;
        nested.start = 120;
        nested.duration = 40;
        a.findSequence(a.activeSequence)->videoTracks[1].clips.push_back(nested);
        // An audition take of the camera file, and a colour group with a grade.
        {
            Sequence& m = *a.findSequence(a.activeSequence);
            Take alt;
            alt.mediaId = sub.id;
            alt.name = "take 2";
            m.videoTracks[0].clips[0].takes.push_back(alt);
            ColorGroup g;
            g.id = a.newId();
            g.postId = a.newId();
            g.name = "Day";
            g.pre.push_back(makeEffect(a, "color_correct"));
            m.colorGroups.push_back(g);
            m.videoTracks[0].clips[0].colorGroup = g.id;
        }
        // Faces found in the camera file, named in this project.
        {
            auto faces = std::make_shared<FaceIndex>();
            FaceIndex::Face face;
            face.person = 3;
            faces->faces.push_back(face);
            for (MediaItem& m : a.media)
                if (m.id == sub.id) m.faces = faces;
        }
        const Id mainId = a.activeSequence;

        // The target already has the camera file.
        Project b = makeDefaultProject();
        MediaItem own = cam;
        own.id = b.newId();
        own.bin.clear();
        b.media.push_back(own);
        const size_t sequencesBefore = b.sequences.size();
        const std::vector<Id> made = importFromProject(b, a, {mainId});
        QCOMPARE(made.size(), size_t(1));
        QCOMPARE(b.sequences.size(), sequencesBefore + 2);  // Main and the Nest it plays
        const Sequence* im = b.findSequence(made[0]);
        QVERIFY(im && im->name == "Main");
        // The camera file is not added twice; the subclip comes, pointing at it; the nested clip plays the new Nest.
        QCOMPARE(im->videoTracks[0].clips[0].mediaId, own.id);
        const MediaItem* takeMedia = b.findMedia(im->videoTracks[0].clips[1].mediaId);
        QVERIFY(takeMedia && takeMedia->subclipOf == own.id && takeMedia->name == "A001 take 2");
        QVERIFY(std::find(b.bins.begin(), b.bins.end(), "Day 1") != b.bins.end());
        const MediaItem* nm = b.findMedia(im->videoTracks[1].clips[0].mediaId);
        QVERIFY(nm && nm->kind == MediaKind::Sequence && nm->sequenceId != nestId);
        const Sequence* nest = b.findSequence(nm->sequenceId);
        QVERIFY(nest && nest->name == "Nest" && nest->videoTracks[0].clips[0].mediaId == own.id);
        // New ids throughout, links kept, the compressor keyed by the copy's A2.
        std::set<Id> ids;
        size_t count = 0;
        for (const Sequence& s : b.sequences) {
            ids.insert(s.id), ++count;
            for (const auto* list : {&s.videoTracks, &s.audioTracks})
                for (const Track& t : *list) {
                    ids.insert(t.id), ++count;
                    for (const Clip& c : t.clips) ids.insert(c.id), ++count;
                }
        }
        for (const MediaItem& m : b.media) ids.insert(m.id), ++count;
        QCOMPARE(ids.size(), count);
        QVERIFY(*ids.rbegin() < b.nextId);
        QVERIFY(im->videoTracks[0].clips[0].linkGroup != 0 && im->videoTracks[0].clips[0].linkGroup == im->audioTracks[0].clips[0].linkGroup);
        QCOMPARE(im->audioTracks[0].effects[0].s("sidechain"), std::to_string(im->audioTracks[1].id));
        // The take plays the copied subclip; the colour group is the copy's own, the clip graded with it; faces are
        // still to be named here.
        QCOMPARE(im->videoTracks[0].clips[0].takes.size(), size_t(1));
        QCOMPARE(im->videoTracks[0].clips[0].takes[0].mediaId, takeMedia->id);
        QCOMPARE(im->colorGroups.size(), size_t(1));
        const Id gid = im->colorGroups[0].id;
        QVERIFY(gid != a.findSequence(mainId)->colorGroups[0].id && ids.count(gid) == 0 && gid < b.nextId);
        QCOMPARE(im->videoTracks[0].clips[0].colorGroup, gid);
        QVERIFY(takeMedia->faces && takeMedia->faces->faces[0].person == 0);
        // A sequence it does not have: nothing.
        QVERIFY(importFromProject(b, a, {987654}).empty());
    }

    void proposedEditsPolishedCut() {
        // A plan that polishes a cut holds that cut changed; its moments are the ones the cut plays (titles left out),
        // and its fingerprint is theirs. Used, the changed cut becomes a new version with ids of its own, the old cut
        // untouched, in one undo step; a plan for a cut that has changed since, or whose moments are not its cut's,
        // is refused.
        Fixture fx;
        Project& p = fx.p;
        const Id first = fx.put(V1, 0, 60, 30);
        fx.put(V1, 60, 45, 150);
        Clip title = makeGeneratorClip(p, "title", 30);
        title.start = 0;
        while (fx.s().videoTracks.size() < 2) edit::addTrack(p, fx.s(), TrackKind::Video);
        QVERIFY(edit::overwrite(p, fx.s(), {TrackKind::Video, 1}, title).ok);
        const Sequence seq = fx.s();  // (a copy: the project's own is replaced below)
        const std::vector<proposal::Moment> playing = proposal::momentsOf(p, seq);
        QCOMPARE(playing.size(), size_t(2));
        QCOMPARE(playing[0], (proposal::Moment{fx.media, 1, 3}));
        QCOMPARE(playing[1], (proposal::Moment{fx.media, 5, 6.5}));
        const std::string state = proposal::stateOf(seq);
        QVERIFY(state.rfind("sha256:", 0) == 0 && state.size() == 7 + 64);
        QCOMPARE(proposal::stateOf(Sequence(seq)), state);

        // The polish: the first clip's level down 6 dB and a fade from black at the start.
        Sequence cut = seq;
        cut.videoTracks[0].clips[0].audio.params["gain_db"] = Param(-6.0);
        Project work = p;
        Sequence* inWork = work.findSequence(seq.id);
        *inWork = cut;
        QVERIFY(edit::addTransition(work, *inWork, first, edit::Edge::In, "dip_to_black", 15).ok);
        cut = *inWork;
        proposal::EditPlan plan;
        plan.title = "Fade in";
        plan.moments = proposal::momentsOf(p, cut);
        plan.polished = std::make_shared<proposal::PolishedCut>(proposal::PolishedCut{cut, state});
        QCOMPARE(proposal::check(p, plan), std::string());
        proposal::EditPlan plain;
        plain.moments = playing;
        QCOMPARE(proposal::fingerprint(p, plan), proposal::fingerprint(p, plain));
        // Plans compare by the cut they hold, not by where it is kept.
        proposal::EditPlan same = plan;
        same.polished = std::make_shared<proposal::PolishedCut>(*plan.polished);
        QVERIFY(same == plan);
        proposal::PolishedCut other = *plan.polished;
        other.cut.videoTracks[0].clips[1].duration = 30;
        same.polished = std::make_shared<proposal::PolishedCut>(other);
        QVERIFY(!(same == plan));

        // Preview leaves the project as it was.
        const std::string before = projectToJson(p);
        Project shown;
        Id shownId = 0;
        std::string err;
        QVERIFY2(proposal::preview(p, plan, shown, &shownId, &err), err.c_str());
        QCOMPARE(projectToJson(p), before);
        QCOMPARE(shown.findSequence(shownId)->videoTracks[0].transitions.size(), size_t(1));

        // Used: a new version that is the changed cut, every id its own; undo gives back the same project.
        History h;
        h.push("Use proposed edit", p);
        const Sequence original = seq;
        const Id made = proposal::apply(p, plan, &err);
        QVERIFY2(made, err.c_str());
        QVERIFY(p.sequences.front() == original);
        const Sequence& v2 = *p.findSequence(made);
        QCOMPARE(v2.name, std::string("Sequence 1 v2"));
        QCOMPARE(proposal::momentsOf(p, v2), playing);
        QCOMPARE(v2.videoTracks.size(), seq.videoTracks.size());
        QCOMPARE(v2.videoTracks[1].clips.size(), size_t(1));  // the title kept
        QCOMPARE(v2.videoTracks[0].clips[0].audio.p("gain_db", 0), -6.0);
        QCOMPARE(v2.videoTracks[0].transitions.size(), size_t(1));
        QCOMPARE(v2.videoTracks[0].transitions[0].clipB, v2.videoTracks[0].clips[0].id);
        std::set<Id> ids;
        size_t count = 0;
        for (const Sequence& s : p.sequences)
            for (const auto* list : {&s.videoTracks, &s.audioTracks})
                for (const Track& t : *list) {
                    ids.insert(t.id), ++count;
                    for (const Clip& c : t.clips) ids.insert(c.id), ++count;
                }
        QCOMPARE(ids.size(), count);
        QVERIFY(*ids.rbegin() < p.nextId);
        QVERIFY(h.undo(p));
        QCOMPARE(projectToJson(p), before);

        // Onto the cut itself: its id and name kept, the change made.
        proposal::EditPlan onto = plan;
        onto.applyAs = proposal::ApplyAs::Current;
        h.push("Use proposed edit", p);
        QCOMPARE(proposal::apply(p, onto, &err), seq.id);
        QCOMPARE(p.sequences.size(), size_t(1));
        QCOMPARE(p.sequences.front().name, std::string("Sequence 1"));
        QCOMPARE(p.sequences.front().videoTracks[0].transitions.size(), size_t(1));
        QVERIFY(h.undo(p));
        QCOMPARE(projectToJson(p), before);

        // The cut changed since: refused, and the project left as it was.
        Project changed = p;
        changed.sequences.front().videoTracks[0].clips[1].duration = 30;
        const std::string changedBytes = projectToJson(changed);
        QCOMPARE(proposal::apply(changed, plan, &err), Id(0));
        QVERIFY(err.find("changed since") != std::string::npos);
        QCOMPARE(projectToJson(changed), changedBytes);
        // Moments that are not the cut's: refused.
        proposal::EditPlan wrong = plan;
        wrong.moments.pop_back();
        QVERIFY(proposal::check(p, wrong).find("not the ones its cut plays") != std::string::npos);
    }

    void proposedEditsPreviewApplyAndUndo() {
        // A plan's fingerprint is which source moments it holds, in order; previewing it changes nothing; using it as a
        // new version or onto the current cut is one step that undo takes back to the same bytes.
        QTemporaryDir dir;
        Fixture fx;
        Project& p = fx.p;
        MediaItem b = *p.findMedia(fx.media);
        b.id = p.newId();
        b.name = "b.mov";
        b.path = "/nonexistent/b.mov";
        p.media.push_back(b);
        MediaItem music;
        music.id = p.newId();
        music.kind = MediaKind::Audio;
        music.name = "music.wav";
        music.path = "/nonexistent/music.wav";
        music.duration = 20;
        music.hasAudio = true;
        p.media.push_back(music);
        fx.put(V1, 0, 60);  // the cut there now
        p.sequences.front().markers.push_back(Marker{});

        proposal::EditPlan plan;
        plan.title = "Three shots";
        plan.proposer = "test";
        plan.moments = {{fx.media, 1, 3}, {b.id, 2, 4.5}, {fx.media, 5, 6}};
        plan.polish.title = "Hello";
        plan.polish.music = music.id;
        QCOMPARE(proposal::check(p, plan), std::string());
        const std::string fp = proposal::fingerprint(p, plan);
        QVERIFY(fp.rfind("sha256:", 0) == 0 && fp.size() == 7 + 64);
        QCOMPARE(proposal::fingerprint(p, plan), fp);
        // The title, the proposer, the target, how it is used and the finishing touches leave it as it is.
        proposal::EditPlan same = plan;
        same.title = "Another name";
        same.proposer = "someone else";
        same.applyAs = proposal::ApplyAs::Current;
        same.polish = {};
        QCOMPARE(proposal::fingerprint(p, same), fp);
        // Another order, or another moment, is another plan.
        proposal::EditPlan other = plan;
        std::swap(other.moments[0], other.moments[1]);
        QVERIFY(proposal::fingerprint(p, other) != fp);
        other = plan;
        other.moments[2].out = 6.5;
        QVERIFY(proposal::fingerprint(p, other) != fp);
        // Plans that cannot be made are refused with why.
        other = plan;
        other.moments[0].out = other.moments[0].in;
        QVERIFY(!proposal::check(p, other).empty());
        other = plan;
        other.moments[1].media = 9999;
        QVERIFY(!proposal::check(p, other).empty());
        other = plan;
        other.moments[1].out = 11;
        QVERIFY(!proposal::check(p, other).empty());

        // The plan as tools and scripts give it: media by name or path, times in seconds or timecode.
        const QJsonObject json{{"title", "Three shots"},
                               {"moments", QJsonArray{QJsonObject{{"media", "clip.mov"}, {"in", 1}, {"out", "00:00:03:00"}},
                                                      QJsonObject{{"media", "/nonexistent/b.mov"}, {"in", 2}, {"out", 4.5}},
                                                      QJsonObject{{"media", double(fx.media)}, {"in", 5}, {"out", 6}}}},
                               {"title_text", "Hello"},
                               {"music", "music.wav"}};
        proposal::EditPlan read;
        QString why;
        QVERIFY2(proposal::planFromJson(json, p, read, &why), qPrintable(why));
        QCOMPARE(read.moments, plan.moments);
        QCOMPARE(read.polish.music, music.id);
        QCOMPARE(proposal::fingerprint(p, read), fp);
        proposal::EditPlan again;
        QVERIFY(proposal::planFromJson(proposal::planToJson(p, plan), p, again, &why));
        QCOMPARE(proposal::fingerprint(p, again), fp);
        QVERIFY(!proposal::planFromJson(QJsonObject{{"moments", QJsonArray{QJsonObject{{"media", "none.mov"}, {"in", 0}, {"out", 1}}}}}, p, read, &why));
        QVERIFY(why.contains("no such media"));
        // Nightly 4 Dec: ids given as numbers no id has (negative, not whole, past 2^53) name nothing; in and out past
        // about 115 days are refused (a still has no end of its own to keep them to); and an out less than a frame
        // past the media's end is read as its end, so the cut summed up is as long as the cut placed.
        for (const double bad : {-1.0, 1.5, 1e300}) {
            QVERIFY(!proposal::planFromJson(QJsonObject{{"moments", QJsonArray{QJsonObject{{"media", bad}, {"in", 0}, {"out", 1}}}}}, p, read, &why));
            QVERIFY2(why.contains("no such media"), qPrintable(why));
            QVERIFY(!proposal::planFromJson(
                QJsonObject{{"sequence", bad}, {"moments", QJsonArray{QJsonObject{{"media", "clip.mov"}, {"in", 0}, {"out", 1}}}}}, p, read, &why));
            QVERIFY2(why.contains("No sequence"), qPrintable(why));
        }
        QVERIFY(!proposal::planFromJson(QJsonObject{{"moments", QJsonArray{QJsonObject{{"media", "b.mov"}, {"in", 0}, {"out", 1e300}}}}}, p, read, &why));
        QVERIFY2(why.contains("at most"), qPrintable(why));
        QVERIFY2(proposal::planFromJson(QJsonObject{{"moments", QJsonArray{QJsonObject{{"media", "b.mov"}, {"in", 8}, {"out", 10.02}}}}}, p, read, &why),
                 qPrintable(why));
        QCOMPARE(read.moments.at(0).out, 10.0);
        QCOMPARE(proposal::cutSummary(p, read).value("duration_seconds").toDouble(), 2.0);

        // Preview: the cut made in a copy; the project's own bytes are as they were.
        const std::string before = projectToJson(p);
        Project shown;
        Id cutId = 0;
        std::string err;
        QVERIFY2(proposal::preview(p, plan, shown, &cutId, &err), err.c_str());
        QCOMPARE(projectToJson(p), before);
        const Sequence* cut = shown.findSequence(cutId);
        QVERIFY(cut && !p.findSequence(cutId));
        QCOMPARE(cut->duration(), FrameTime(165));  // 2 + 2.5 + 1 seconds at 30 fps
        auto checkCut = [&](const Project& q, const Sequence& s) {
            const Track& v = s.videoTracks[0];
            const Track& a = s.audioTracks[0];
            QCOMPARE(v.clips.size(), size_t(3));
            QCOMPARE(a.clips.size(), size_t(3));
            const FrameTime starts[] = {0, 60, 135};
            const double ins[] = {30, 60, 150};
            for (size_t i = 0; i < 3; ++i) {
                // Each moment's picture and its own sound, together and linked.
                QCOMPARE(v.clips[i].start, starts[i]);
                QCOMPARE(a.clips[i].start, starts[i]);
                QCOMPARE(v.clips[i].sourceIn, ins[i]);
                QCOMPARE(v.clips[i].mediaId, a.clips[i].mediaId);
                QVERIFY(v.clips[i].linkGroup && v.clips[i].linkGroup == a.clips[i].linkGroup);
            }
            QCOMPARE(s.videoTracks[1].clips.size(), size_t(1));
            QCOMPARE(s.videoTracks[1].clips[0].generator.s("text"), std::string("Hello"));
            QCOMPARE(s.audioTracks[1].clips.size(), size_t(1));
            QCOMPARE(s.audioTracks[1].clips[0].mediaId, music.id);
            QCOMPARE(s.audioTracks[1].clips[0].duration, FrameTime(165));
            QVERIFY(s.markers.empty());
            Q_UNUSED(q);
        };
        checkCut(shown, *cut);

        // Used as a new version: beside the cut it was made for, made active, in one undo step.
        const QString file = dir.filePath("proposal-before.montage"), after = dir.filePath("proposal-undone.montage");
        QVERIFY(saveProject(p, file.toStdString()));
        const Sequence original = p.sequences.front();
        History h;
        h.push("Use proposed edit", p);
        const Id made = proposal::apply(p, plan, &err);
        QVERIFY2(made, err.c_str());
        QCOMPARE(p.sequences.size(), size_t(2));
        QCOMPARE(p.activeSequence, made);
        QCOMPARE(p.findSequence(made)->name, std::string("Sequence 1 v2"));
        QVERIFY(p.sequences.front() == original);
        checkCut(p, *p.findSequence(made));
        QVERIFY(std::any_of(p.media.begin(), p.media.end(), [&](const MediaItem& m) { return m.kind == MediaKind::Sequence && m.sequenceId == made; }));
        // A second version is v3.
        Project twice = p;
        const Id third = proposal::apply(twice, plan, &err);
        QCOMPARE(twice.findSequence(third)->name, std::string("Sequence 1 v3"));
        QVERIFY(h.undo(p));
        QVERIFY(saveProject(p, after.toStdString()));
        auto bytes = [](const QString& path) {
            QFile f(path);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        QCOMPARE(bytes(after), bytes(file));
        QCOMPARE(projectToJson(p), before);

        // Onto the current cut: its clips replaced, the same step undone to the same bytes.
        proposal::EditPlan onto = plan;
        onto.applyAs = proposal::ApplyAs::Current;
        h.push("Use proposed edit", p);
        const Id current = p.sequences.front().id;
        QCOMPARE(proposal::apply(p, onto, &err), current);
        QCOMPARE(p.sequences.size(), size_t(1));
        QCOMPARE(p.sequences.front().videoTracks[0].clips.size(), size_t(3));
        QVERIFY(h.undo(p));
        QVERIFY(saveProject(p, after.toStdString()));
        QCOMPARE(bytes(after), bytes(file));

        // A plan that cannot be placed (the first video track locked) leaves the project as it was.
        p.sequences.front().videoTracks[0].locked = true;
        const std::string locked = projectToJson(p);
        QCOMPARE(proposal::apply(p, onto, &err), Id(0));
        QVERIFY(!err.empty());
        QCOMPARE(projectToJson(p), locked);
    }

    void proposedEditsInAnotherShape() {
        // A plan in another shape makes its version in that shape (the sequence's shorter side kept), each picture
        // filling the frame round its moment's subject, with captions from what is said; none of this changes the
        // fingerprint, and it survives the plan's JSON.
        Fixture fx;
        Project& p = fx.p;
        p.active()->width = 1920;
        p.active()->height = 1080;
        auto t = std::make_shared<Transcript>();
        t->language = "en";
        TranscriptSegment seg;
        seg.start = 1.2;
        seg.end = 2.6;
        seg.text = "hello there friend";
        seg.words = {{1.2, 1.6, "hello"}, {1.7, 2.1, "there"}, {2.2, 2.6, "friend"}};
        t->segments = {seg};
        p.findMedia(fx.media)->transcript = t;
        proposal::EditPlan plan;
        plan.moments = {{fx.media, 1, 3}, {fx.media, 5, 6}};
        const std::string fp = proposal::fingerprint(p, plan);
        plan.shapeW = 9;
        plan.shapeH = 16;
        plan.polish.captions = "creator_pop";
        plan.moments[0].subject = {{1, 0.3, 0.5}, {3, 0.7, 0.5}};
        QCOMPARE(proposal::fingerprint(p, plan), fp);
        QCOMPARE(proposal::check(p, plan), std::string());
        proposal::EditPlan back;
        QString why;
        QVERIFY2(proposal::planFromJson(proposal::planToJson(p, plan), p, back, &why), qPrintable(why));
        QCOMPARE(back.shapeW, 9);
        QCOMPARE(back.shapeH, 16);
        QCOMPARE(back.polish.captions, std::string("creator_pop"));
        QCOMPARE(back.moments, plan.moments);
        // Shapes, looks and subjects that make no sense are refused.
        proposal::EditPlan bad = plan;
        bad.shapeW = 0;
        QVERIFY(!proposal::check(p, bad).empty());
        bad = plan;
        bad.polish.captions = "no such look";
        QVERIFY(!proposal::check(p, bad).empty());
        bad = plan;
        bad.moments[0].subject[0].x = std::nan("");
        QVERIFY(!proposal::check(p, bad).empty());
        QVERIFY(!proposal::planFromJson(QJsonObject{{"moments", QJsonArray{QJsonObject{{"media", double(fx.media)}, {"in", 0}, {"out", 1}}}},
                                                    {"shape", "tall"}},
                                        p, back, &why));

        const Sequence original = *p.active();
        std::string err;
        const Id made = proposal::apply(p, plan, &err);
        QVERIFY2(made, err.c_str());
        QVERIFY(p.sequences.front() == original);
        const Sequence& s = *p.findSequence(made);
        QCOMPARE(s.width, 1080);
        QCOMPARE(s.height, 1920);
        const MediaItem* item = nullptr;
        for (const MediaItem& m : p.media)
            if (m.kind == MediaKind::Sequence && m.sequenceId == made) item = &m;
        QVERIFY(item && item->width == 1080 && item->height == 1920);
        // The first picture follows its subject from left of centre to right of it; the second, with none given, is
        // centred; both fill the frame. Their own sound stays linked to them.
        const Clip& first = s.videoTracks[0].clips.at(0);
        const Clip& second = s.videoTracks[0].clips.at(1);
        QCOMPARE(first.motion.p("fit", 0, 0), 1.0);
        QCOMPARE(second.motion.p("fit", 0, 0), 1.0);
        QCOMPARE(first.motion.params.at("pos_x").keys.size(), size_t(2));
        QCOMPARE(first.motion.params.at("pos_x").keys[0].t, FrameTime(0));
        QCOMPARE(first.motion.params.at("pos_x").keys[1].t, FrameTime(60));
        QVERIFY(first.motion.params.at("pos_x").keys[0].v > 100 && first.motion.params.at("pos_x").keys[1].v < -100);
        QCOMPARE(second.motion.p("pos_x", 0, 0), 0.0);
        QCOMPARE(s.audioTracks[0].clips.size(), size_t(2));
        QVERIFY(first.linkGroup && first.linkGroup == s.audioTracks[0].clips[0].linkGroup);
        // Captions of the words said in the cut, in the look asked for, clear of the bottom of a tall frame.
        QCOMPARE(s.captionTracks.size(), original.captionTracks.size() + 1);
        const CaptionTrack& caps = s.captionTracks.back();
        QCOMPARE(caps.language, std::string("en"));
        QVERIFY(!caps.captions.empty());
        std::string said;
        for (const Caption& c : caps.captions) said += c.text + " ";
        QVERIFY2(QString::fromStdString(said).contains("hello") && QString::fromStdString(said).contains("friend"), said.c_str());
        QVERIFY(caps.style.position <= 0.75);
    }

    void simpleStoryRowEdits() {
        // Each story row edit gives the tracks expected: pictures on V1 in order, each with its own sound on A1 beside
        // it, no gaps; music on A2 stays where it is.
        SimpleFixture fx;
        Project& p = fx.p;
        QVERIFY(simple::addToStory(p, fx.s(), fx.a, 0).ok);
        QVERIFY(simple::addToStory(p, fx.s(), fx.b, 99).ok);  // (past the end: at the end)
        QVERIFY(simple::addToStory(p, fx.s(), fx.still, 1).ok);  // between a and b
        QCOMPARE(fx.order(), (std::vector<Id>{fx.a, fx.still, fx.b}));
        QVERIFY(fx.inStep());
        simple::Story st = simple::storyOf(p, fx.s());
        QCOMPARE(int(st.story.size()), 3);
        QVERIFY(st.story[0].sound && !st.story[1].sound && st.story[2].sound);  // (a still has no sound)
        QCOMPARE(fx.s().videoTracks[0].clips[2].start, FrameTime(250 + 125));  // a is 10 s, the still 5 s
        QVERIFY(std::none_of(st.story.begin(), st.story.end(), [](const simple::RowClip& r) { return r.fullModeWork; }));
        QCOMPARE(simple::tooComplex(p, fx.s()), std::string());

        // Music under the whole cut on A2, not sync-locked, so story edits leave it be; sound alone dropped into the
        // story goes there too, after the music.
        QVERIFY(simple::addMusic(p, fx.s(), fx.song, 0).ok);
        QVERIFY(!fx.s().audioTracks[1].syncLock);
        QCOMPARE(int(simple::storyOf(p, fx.s()).music.size()), 1);
        const Clip music = fx.s().audioTracks[1].clips[0];
        QVERIFY(simple::addVoice(p, fx.s(), fx.voice, 50).ok);
        QCOMPARE(fx.s().audioTracks[2].clips[0].start, FrameTime(50));
        QVERIFY(simple::addTitle(p, fx.s(), 0, "Beach day").ok);
        QCOMPARE(fx.s().videoTracks[1].clips[0].generator.s("text"), std::string("Beach day"));
        QCOMPARE(simple::tooComplex(p, fx.s()), std::string());

        // Reorder: b to the front; its sound comes with it and the cut has no gap.
        const Id clipB = simple::storyOf(p, fx.s()).story[2].clip;
        QVERIFY(simple::moveInStory(p, fx.s(), clipB, 0).ok);
        QCOMPARE(fx.order(), (std::vector<Id>{fx.b, fx.a, fx.still}));
        QVERIFY(fx.inStep());
        QVERIFY(!simple::moveInStory(p, fx.s(), clipB, 0).ok);  // already there: no edit
        QVERIFY(simple::moveInStory(p, fx.s(), clipB, 2).ok);
        QCOMPARE(fx.order(), (std::vector<Id>{fx.a, fx.still, fx.b}));
        QVERIFY(fx.inStep());
        QCOMPARE(fx.s().audioTracks[1].clips[0], music);

        // Trim: a's end a second earlier, with its sound; what follows moves up. Its start a second later likewise.
        Id clipA = simple::storyOf(p, fx.s()).story[0].clip;
        QVERIFY(simple::trimClip(p, fx.s(), clipA, edit::Edge::Out, -25).ok);
        QCOMPARE(edit::clipById(fx.s(), clipA)->duration, FrameTime(225));
        QVERIFY(fx.inStep());
        QVERIFY(simple::trimClip(p, fx.s(), clipA, edit::Edge::In, 25).ok);
        QCOMPARE(edit::clipById(fx.s(), clipA)->duration, FrameTime(200));
        QCOMPARE(edit::clipById(fx.s(), clipA)->sourceIn, 25.0);
        QVERIFY(fx.inStep());
        // (no further than the media: a is 10 s long, 8 s of it shown from 1 s in)
        QVERIFY(simple::trimClip(p, fx.s(), clipA, edit::Edge::Out, 1000).ok);
        QCOMPARE(edit::clipById(fx.s(), clipA)->duration, FrameTime(225));
        QVERIFY(fx.inStep());
        QCOMPARE(fx.s().audioTracks[1].clips[0], music);

        // Split at a frame: picture and sound together, each half linked to its own sound.
        QVERIFY(simple::splitAt(p, fx.s(), 100).ok);
        QCOMPARE(fx.order(), (std::vector<Id>{fx.a, fx.a, fx.still, fx.b}));
        QVERIFY(fx.inStep());
        st = simple::storyOf(p, fx.s());
        QVERIFY(edit::clipById(fx.s(), st.story[0].clip)->linkGroup != edit::clipById(fx.s(), st.story[1].clip)->linkGroup);
        QCOMPARE(simple::tooComplex(p, fx.s()), std::string());
        QVERIFY(!simple::splitAt(p, fx.s(), 100).ok);  // (an edit already there)

        // Delete: the clip and its sound go and the gap closes; the music stays.
        QVERIFY(simple::removeClip(p, fx.s(), st.story[1].clip).ok);
        QCOMPARE(fx.order(), (std::vector<Id>{fx.a, fx.still, fx.b}));
        QVERIFY(fx.inStep());
        QCOMPARE(int(fx.s().audioTracks[0].clips.size()), 2);  // a's and b's sound
        QCOMPARE(fx.s().audioTracks[1].clips[0], music);
        // On the other rows clips move and go without closing gaps.
        const Id voiceClip = fx.s().audioTracks[2].clips[0].id;
        QVERIFY(simple::moveOnRow(p, fx.s(), voiceClip, 25).ok);
        QCOMPARE(fx.s().audioTracks[2].clips[0].start, FrameTime(75));
        QVERIFY(!simple::moveOnRow(p, fx.s(), st.story[0].clip, 25).ok);
        QVERIFY(simple::removeClip(p, fx.s(), voiceClip).ok);
        QVERIFY(fx.s().audioTracks[2].clips.empty());
        QCOMPARE(simple::tooComplex(p, fx.s()), std::string());
        // A sequence is not added as a nested clip from Simple.
        Sequence other = makeSequence(p, "Other", 1920, 1080, Rational{25, 1});
        p.sequences.push_back(other);
        MediaItem nestedItem;
        nestedItem.id = p.newId();
        nestedItem.kind = MediaKind::Sequence;
        nestedItem.sequenceId = other.id;
        nestedItem.hasVideo = true;
        p.media.push_back(nestedItem);
        QVERIFY(!simple::addToStory(p, fx.s(), nestedItem.id, 0).ok);
    }

    void simpleRowClipsSwap() {
        // A music, voice or title clip dropped on another of its row: the two change places, each keeping its length;
        // those between keep their order, the row its span and the gap between clips its length.
        SimpleFixture fx;
        Project& p = fx.p;
        QVERIFY(simple::addToStory(p, fx.s(), fx.a, 0).ok);
        QVERIFY(simple::addTitle(p, fx.s(), 0, "One").ok);  // (5 s each)
        QVERIFY(simple::addTitle(p, fx.s(), 150, "Two").ok);
        QVERIFY(simple::addTitle(p, fx.s(), 275, "Three").ok);
        auto titles = [&] { return simple::storyOf(p, fx.s()).titles; };
        const Id one = titles()[0].clip, two = titles()[1].clip, three = titles()[2].clip;
        QVERIFY(simple::trimClip(p, fx.s(), three, edit::Edge::Out, -50).ok);
        QVERIFY(edit::addTransition(p, fx.s(), three, edit::Edge::Out, "cross_dissolve", 10).ok);  // (a fade out)
        auto text = [&](Id id) { return edit::clipById(fx.s(), id)->generator.s("text"); };
        auto span = [&](const simple::RowClip& r) { return std::pair{r.start, r.start + r.duration}; };
        // One and Three, with Two between: Three [0, 75), the gap of 25, Two [100, 225), One [225, 350).
        QVERIFY(simple::swapOnRow(p, fx.s(), one, three).ok);
        std::vector<simple::RowClip> t = titles();
        QCOMPARE(int(t.size()), 3);
        QCOMPARE(t[0].clip, three);
        QCOMPARE(t[1].clip, two);
        QCOMPARE(t[2].clip, one);
        QCOMPARE(span(t[0]), (std::pair<FrameTime, FrameTime>{0, 75}));
        QCOMPARE(span(t[1]), (std::pair<FrameTime, FrameTime>{100, 225}));
        QCOMPARE(span(t[2]), (std::pair<FrameTime, FrameTime>{225, 350}));
        QCOMPARE(text(three), std::string("Three"));
        // Three's fade out still meets nothing (the gap follows it): kept.
        const Track& row = fx.s().videoTracks[1];
        QVERIFY(std::any_of(row.transitions.begin(), row.transitions.end(), [&](const Transition& tr) { return tr.clipA == three && !tr.clipB; }));
        // Back again (either one named first): as it was.
        QVERIFY(simple::swapOnRow(p, fx.s(), one, three).ok);
        t = titles();
        QCOMPARE(t[0].clip, one);
        QCOMPARE(t[2].clip, three);
        QCOMPARE(span(t[0]), (std::pair<FrameTime, FrameTime>{0, 125}));
        QCOMPARE(span(t[1]), (std::pair<FrameTime, FrameTime>{150, 275}));
        QCOMPARE(span(t[2]), (std::pair<FrameTime, FrameTime>{275, 350}));
        // Neighbours on the voice row.
        QVERIFY(simple::addVoice(p, fx.s(), fx.voice, 0).ok);
        QVERIFY(simple::trimClip(p, fx.s(), simple::storyOf(p, fx.s()).voice[0].clip, edit::Edge::Out, -400).ok);  // 4 s
        QVERIFY(simple::addVoice(p, fx.s(), fx.voice, 100).ok);  // 20 s
        std::vector<simple::RowClip> v = simple::storyOf(p, fx.s()).voice;
        QCOMPARE(int(v.size()), 2);
        QVERIFY(simple::swapOnRow(p, fx.s(), v[1].clip, v[0].clip).ok);
        const std::vector<simple::RowClip> w = simple::storyOf(p, fx.s()).voice;
        QCOMPARE(w[0].clip, v[1].clip);
        QCOMPARE(w[1].clip, v[0].clip);
        QCOMPARE(span(w[0]), (std::pair<FrameTime, FrameTime>{0, 500}));
        QCOMPARE(span(w[1]), (std::pair<FrameTime, FrameTime>{500, 600}));
        QCOMPARE(simple::tooComplex(p, fx.s()), std::string());
        // Not on the story row (moved by place), not across rows, not with itself.
        const Id story = simple::storyOf(p, fx.s()).story[0].clip;
        QVERIFY(!simple::swapOnRow(p, fx.s(), story, one).ok);
        QVERIFY(!simple::swapOnRow(p, fx.s(), one, w[0].clip).ok);
        QVERIFY(!simple::swapOnRow(p, fx.s(), one, one).ok);
    }

    void simpleStoryFullModeWork() {
        // Work done in Full mode gives a clip the badge; a cut too complex to show as rows says why; a simple copy is
        // a new sequence Simple can edit, and the original is left as it was.
        SimpleFixture fx;
        Project& p = fx.p;
        for (Id m : {fx.a, fx.b, fx.c}) QVERIFY(simple::addToStory(p, fx.s(), m, 99).ok);
        auto story = [&](int k) { return simple::storyOf(p, fx.s()).story[size_t(k)].clip; };
        auto picture = [&](int k) { return edit::clipById(fx.s(), story(k)); };
        auto sound = [&](int k) { return edit::clipById(fx.s(), simple::soundOf(fx.s(), story(k))); };
        QVERIFY(!simple::hasFullModeWork(p, fx.s(), story(0)));
        // Simple's own settings give no badge.
        QVERIFY(simple::setVolume(p, fx.s(), story(0), -6).ok);
        QVERIFY(simple::setFill(p, fx.s(), story(0), true).ok);
        QVERIFY(simple::setLook(p, fx.s(), story(0), "warm").ok);
        QVERIFY(simple::setSpeed(p, fx.s(), story(0), 2).ok);
        QVERIFY(simple::setDissolveAfter(p, fx.s(), story(0), true).ok);
        QVERIFY(simple::setFade(p, fx.s(), story(0), edit::Edge::In, true).ok);
        QVERIFY2(!simple::hasFullModeWork(p, fx.s(), story(0)), simple::fullModeWorkOf(p, fx.s(), story(0)).empty() ? "" : simple::fullModeWorkOf(p, fx.s(), story(0))[0].c_str());
        // Each kind of Full-mode work gives it, on the picture or on its sound.
        const Project plain = p;
        const std::vector<std::pair<const char*, std::function<void()>>> kinds = {
            {"effects", [&] { picture(1)->effects.push_back(makeEffect(p, "gaussian_blur")); }},
            {"effects", [&] { Effect e = makeEffect(p, "color_correct"); e.params["temperature"].set(0, 20); picture(1)->effects = {e}; }},
            {"effects", [&] { sound(1)->effects.push_back(makeEffect(p, "compressor")); }},
            {"a colour node graph", [&] { picture(1)->grade.nodes.push_back(GradeNode{}); }},
            {"keyframes or an expression", [&] { picture(1)->motion.params["opacity"].addKey(0, 100); picture(1)->motion.params["opacity"].addKey(10, 0); }},
            {"keyframes or an expression", [&] { sound(1)->audio.params["gain_db"].addKey(0, 0); sound(1)->audio.params["gain_db"].addKey(5, -10); }},
            {"a transform", [&] { picture(1)->motion.params["crop_left"].set(0, 10); }},
            {"a transform", [&] { picture(1)->motion.params["fit"].set(0, 2); }},
            {"pan", [&] { sound(1)->audio.params["pan"].set(0, 0.5); }},
            {"a speed change", [&] { picture(1)->speed = 1.5; }},
            {"reverse", [&] { picture(1)->reverse = true; }},
            {"a blend mode", [&] { picture(1)->blendMode = "screen"; }},
            {"an animation", [&] { picture(1)->animIn.type = "fade"; }},
            {"a transition", [&] { QVERIFY(edit::addTransition(p, fx.s(), story(1), edit::Edge::Out, "wipe", 25).ok); }},
        };
        for (const auto& [why, make] : kinds) {
            p = plain;
            QVERIFY(!simple::hasFullModeWork(p, fx.s(), story(1)));
            make();
            const std::vector<std::string> work = simple::fullModeWorkOf(p, fx.s(), story(1));
            QVERIFY2(std::find(work.begin(), work.end(), why) != work.end(), why);
            QVERIFY(!simple::hasFullModeWork(p, fx.s(), story(2)) || std::string(why) == "a transition");
            QVERIFY(simple::storyOf(p, fx.s()).story[1].fullModeWork);
            // Simple's controls leave Full-mode settings be: a look over other effects, a volume that is keyed.
            if (std::string(why) == "effects" && !picture(1)->effects.empty()) {
                const Project before = p;
                QVERIFY(!simple::setLook(p, fx.s(), story(1), "cool").ok);
                QVERIFY(p == before);
            }
        }
        p = plain;
        sound(1)->audio.params["gain_db"].addKey(0, 0);
        sound(1)->audio.params["gain_db"].addKey(5, -10);
        QVERIFY(!simple::setVolume(p, fx.s(), story(1), -3).ok);
        p = plain;

        // The complexity rule.
        QCOMPARE(simple::tooComplex(p, fx.s()), std::string());
        Project q;
        auto complexWith = [&](const std::function<void(Sequence&)>& make) {
            q = plain;
            make(*q.findSequence(fx.seq));
            return simple::tooComplex(q, *q.findSequence(fx.seq));
        };
        QVERIFY(!complexWith([&](Sequence& s) { s.multicam = true; }).empty());
        QVERIFY(!complexWith([&](Sequence& s) {
                    Clip c = s.videoTracks[0].clips[0];
                    c.id = 9999, c.linkGroup = 0;
                    s.videoTracks[2].clips.push_back(c);
                }).empty());  // a picture on V3
        QVERIFY(!complexWith([&](Sequence& s) {
                    Clip c = s.videoTracks[0].clips[0];
                    c.id = 9999, c.linkGroup = 0;
                    s.videoTracks[1].clips.push_back(c);
                }).empty());  // a picture (not a graphic) on V2
        QVERIFY(complexWith([&](Sequence& s) {
                    Clip t = makeGeneratorClip(p, "title", 50);
                    s.videoTracks[1].clips.push_back(t);
                }).empty());  // a title on V2 is fine
        QVERIFY(!complexWith([&](Sequence& s) {
                    while (s.audioTracks.size() < 4) s.audioTracks.push_back(makeTrack(p, TrackKind::Audio, "A4"));
                    Clip c = s.audioTracks[0].clips[0];
                    c.id = 9999, c.linkGroup = 0;
                    s.audioTracks[3].clips.push_back(c);
                }).empty());  // sound on A4
        QVERIFY(!complexWith([&](Sequence& s) { s.audioTracks[0].clips[0].start += 10; }).empty());  // out of step
        QVERIFY(!complexWith([&](Sequence& s) { s.audioTracks[0].clips[1].linkGroup = 0; }).empty());  // sound with no picture
        QVERIFY(!complexWith([&](Sequence& s) { s.audioTracks[2].locked = true; }).empty());
        // Tracks grouped for editing (a split on the story would cut the music too); a group that does not edit together
        // is fine.
        QVERIFY(!complexWith([&](Sequence& s) {
                    QVERIFY(edit::createTrackGroup(q, s, "Story and music", {simple::kStoryTrack, simple::kMusicTrack}).ok);
                }).empty());
        QVERIFY(complexWith([&](Sequence& s) {
                    QVERIFY(edit::createTrackGroup(q, s, "Story and music", {simple::kStoryTrack, simple::kMusicTrack}).ok);
                    s.trackGroups.back().editing = false;
                }).empty());
        QVERIFY(!complexWith([&](Sequence& s) {
                    Clip c = s.audioTracks[0].clips[0];
                    c.id = 9999;
                    s.audioTracks[1].clips.push_back(c);  // a second sound linked to the first picture, on A2
                }).empty());
        QVERIFY(!complexWith([&](Sequence& s) {
                    Sequence inner = makeSequence(p, "Inner", 1920, 1080, Rational{25, 1});
                    MediaItem m;
                    m.id = 7777;
                    m.kind = MediaKind::Sequence;
                    m.sequenceId = inner.id;
                    q.media.push_back(m);
                    s.videoTracks[0].clips[0].mediaId = 7777;  // (a nested sequence on V1)
                }).empty());

        // A graded, masked, many-track cut: too complex; the simple copy is a new sequence Simple can edit, the
        // original unchanged.
        p = plain;
        {
            Sequence& s = fx.s();
            Effect masked = makeEffect(p, "gaussian_blur");
            masked.params["mask.shape"].set(0, 1);
            s.videoTracks[0].clips[0].effects.push_back(masked);
            s.videoTracks[0].clips[1].grade.nodes.push_back(GradeNode{});
            // B-roll with its sound on V3 / A4, a title on V2, music on A2, another graphic on V2 over the title.
            while (s.audioTracks.size() < 4) s.audioTracks.push_back(makeTrack(p, TrackKind::Audio, "A4"));
            QVERIFY(edit::placeMedia(p, s, fx.c, 30, 0, 50, {TrackKind::Video, 2}, {TrackKind::Audio, 3}, false).ok);
            Clip t = makeGeneratorClip(p, "title", 100);
            t.start = 0;
            QVERIFY(edit::overwrite(p, s, {TrackKind::Video, 1}, t).ok);
            // (a second title over the first, on a fourth picture track: it cannot fit on the titles row)
            edit::addTrack(p, s, TrackKind::Video);
            Clip t2 = makeGeneratorClip(p, "title", 100);
            t2.start = 50;
            QVERIFY(edit::overwrite(p, s, {TrackKind::Video, 3}, t2).ok);
            QVERIFY(edit::placeMedia(p, s, fx.song, 0, 0, -1, {TrackKind::Video, 0}, {TrackKind::Audio, 1}, false, false, true).ok);
        }
        QVERIFY(!simple::tooComplex(p, fx.s()).empty());
        const std::string originalJson = projectToJson(p);
        const Sequence original = fx.s();
        int leftOut = -1;
        const Id copy = simple::makeSimpleCopy(p, fx.seq, &leftOut);
        QVERIFY(copy && copy != fx.seq);
        QCOMPARE(p.activeSequence, copy);
        QCOMPARE(*p.findSequence(fx.seq), original);
        const Sequence& sc = *p.findSequence(copy);
        QCOMPARE(sc.name, std::string("Cut (simple copy)"));
        QCOMPARE(simple::tooComplex(p, sc), std::string());
        QCOMPARE(int(sc.videoTracks.size()), 2);
        QCOMPARE(int(sc.audioTracks.size()), 3);
        QCOMPARE(int(sc.videoTracks[0].clips.size()), 3);
        QCOMPARE(int(sc.audioTracks[0].clips.size()), 3);
        QCOMPARE(int(sc.videoTracks[1].clips.size()), 1);  // the title
        QCOMPARE(int(sc.audioTracks[1].clips.size()), 1);  // the music
        QCOMPARE(leftOut, 3);  // the B-roll, its sound and the second title
        // The clips keep their own settings, and show the badge for them.
        QCOMPARE(sc.videoTracks[0].clips[0].effects.size(), size_t(2));  // (its look and the masked blur)
        QVERIFY(!sc.videoTracks[0].clips[1].grade.empty());
        const simple::Story copied = simple::storyOf(p, sc);
        QVERIFY(copied.story[0].fullModeWork && copied.story[1].fullModeWork && !copied.story[2].fullModeWork);
        // With fresh ids: nothing in the copy shares an id with the original.
        std::set<Id> ids;
        for (const auto* list : {&original.videoTracks, &original.audioTracks})
            for (const Track& t : *list)
                for (const Clip& c : t.clips) ids.insert(c.id);
        for (const auto* list : {&sc.videoTracks, &sc.audioTracks})
            for (const Track& t : *list)
                for (const Clip& c : t.clips) QVERIFY(!ids.count(c.id));
        // The original saves as it did, apart from the new sequence and its bin item.
        Project without = p;
        without.sequences.erase(std::remove_if(without.sequences.begin(), without.sequences.end(), [&](const Sequence& q) { return q.id == copy; }),
                                without.sequences.end());
        without.media.erase(std::remove_if(without.media.begin(), without.media.end(), [&](const MediaItem& m) { return m.sequenceId == copy; }),
                            without.media.end());
        without.activeSequence = fx.seq;
        Project origParsed;
        QVERIFY(projectFromJson(originalJson, origParsed));
        without.nextId = origParsed.nextId;
        QCOMPARE(projectToJson(without), originalJson);
    }

    void simpleStorySettingsMatchFullMode() {
        // Each Simple setting writes exactly what Full mode's own control or edit operation writes: the saved projects
        // are the same.
        SimpleFixture base;
        Project& bp = base.p;
        for (Id m : {base.a, base.b, base.c}) QVERIFY(simple::addToStory(bp, base.s(), m, 99).ok);
        QVERIFY(simple::addTitle(bp, base.s(), 0, {}).ok);
        const Project start = bp;
        auto clipAt = [](Project& p, int k) { return p.active()->videoTracks[0].clips[size_t(k)].id; };
        auto soundAt = [](Project& p, int k) { return p.active()->audioTracks[0].clips[size_t(k)].id; };
        auto compare = [&](const char* what, const std::function<edit::Result(Project&, Sequence&)>& simpleWay,
                           const std::function<void(Project&, Sequence&)>& fullWay) {
            Project s = start, f = start;
            const edit::Result r = simpleWay(s, *s.active());
            QVERIFY2(r.ok, (std::string(what) + ": " + r.error).c_str());
            fullWay(f, *f.active());
            QVERIFY2(s != start, what);
            QVERIFY2(projectToJson(s) == projectToJson(f), what);
        };
        // The Inspector's parameter rows: the parameter set at the playhead's place in the clip.
        auto inspectorSet = [](Sequence& s, Id clip, Effect Clip::*which, const std::string& name, double v) {
            Clip* c = edit::clipById(s, clip);
            (c->*which).params[name].set(0, v);
        };
        // Volume: the Inspector's Volume "Gain (dB)" on the clip's sound.
        compare("volume", [&](Project& p, Sequence& s) { return simple::setVolume(p, s, clipAt(p, 1), -9.5); },
                [&](Project& p, Sequence& s) { inspectorSet(s, soundAt(p, 1), &Clip::audio, "gain_db", -9.5); });
        // Speed: Speed/Duration (MainWindow::setSelectionSpeed with Maintain Audio Pitch).
        for (double sp : {0.5, 2.0})
            compare("speed", [&](Project& p, Sequence& s) { return simple::setSpeed(p, s, clipAt(p, 1), sp); },
                    [&](Project& p, Sequence& s) {
                        const Id id = clipAt(p, 1);
                        edit::setMaintainPitch(p, s, id, true);
                        QVERIFY(edit::setSpeed(p, s, id, sp, true, false).ok);
                    });
        // Fit or fill: the Inspector's Transform "Fit" choice (1 Fill).
        compare("fill", [&](Project& p, Sequence& s) { return simple::setFill(p, s, clipAt(p, 0), true); },
                [&](Project& p, Sequence& s) { inspectorSet(s, clipAt(p, 0), &Clip::motion, "fit", 1); });
        // Text: the title's text in the Inspector.
        compare("text", [&](Project& p, Sequence& s) { return simple::setText(p, s, p.active()->videoTracks[1].clips[0].id, "Beach day"); },
                [&](Project& p, Sequence& s) { edit::clipById(s, p.active()->videoTracks[1].clips[0].id)->generator.strings["text"] = "Beach day"; });
        // Looks: the effect from the Inspector's Add Effect menu, then each value set in its rows.
        for (const simple::Look& look : simple::looks())
            compare(look.id.c_str(), [&](Project& p, Sequence& s) { return simple::setLook(p, s, clipAt(p, 2), look.id); },
                    [&](Project& p, Sequence& s) {
                        Clip* c = edit::clipById(s, clipAt(p, 2));
                        c->effects.push_back(makeEffect(p, look.effect));
                        for (const auto& [n, v] : look.values) c->effects.back().params[n].set(0, v);
                    });
        // Fades: Add Transition on the picture's edge and Add Audio Crossfade on its sound's, a second long.
        compare("fade in", [&](Project& p, Sequence& s) { return simple::setFade(p, s, clipAt(p, 0), edit::Edge::In, true); },
                [&](Project& p, Sequence& s) {
                    QVERIFY(edit::addTransition(p, s, clipAt(p, 0), edit::Edge::In, "cross_dissolve", 25).ok);
                    QVERIFY(edit::addTransition(p, s, soundAt(p, 0), edit::Edge::In, "crossfade", 25).ok);
                });
        compare("fade out", [&](Project& p, Sequence& s) { return simple::setFade(p, s, clipAt(p, 2), edit::Edge::Out, true); },
                [&](Project& p, Sequence& s) {
                    QVERIFY(edit::addTransition(p, s, clipAt(p, 2), edit::Edge::Out, "cross_dissolve", 25).ok);
                    QVERIFY(edit::addTransition(p, s, soundAt(p, 2), edit::Edge::Out, "crossfade", 25).ok);
                });
        // A fade only where the clip meets nothing: between clips it is a cut or a dissolve.
        {
            Project p = start;
            QVERIFY(!simple::setFade(p, *p.active(), clipAt(p, 1), edit::Edge::In, true).ok);
            QVERIFY(p == start);
        }
        // Dissolve: Add Transition and Add Audio Crossfade at the edit.
        compare("dissolve", [&](Project& p, Sequence& s) { return simple::setDissolveAfter(p, s, clipAt(p, 0), true); },
                [&](Project& p, Sequence& s) {
                    QVERIFY(edit::addTransition(p, s, clipAt(p, 0), edit::Edge::Out, "cross_dissolve", 25).ok);
                    QVERIFY(edit::addTransition(p, s, soundAt(p, 0), edit::Edge::Out, "crossfade", 25).ok);
                });
        // And back to a cut: Delete Transition on each, which gives the project it started from.
        {
            Project p = start;
            QVERIFY(simple::setDissolveAfter(p, *p.active(), clipAt(p, 0), true).ok);
            QVERIFY(simple::dissolveAfter(*p.active(), clipAt(p, 0)));
            QVERIFY(simple::setDissolveAfter(p, *p.active(), clipAt(p, 0), false).ok);
            QVERIFY(!simple::dissolveAfter(*p.active(), clipAt(p, 0)));
            p.nextId = start.nextId;
            QCOMPARE(projectToJson(p), projectToJson(start));
            QVERIFY(simple::setFade(p, *p.active(), clipAt(p, 0), edit::Edge::In, true).ok);
            QVERIFY(simple::fadeOf(*p.active(), clipAt(p, 0), edit::Edge::In));
            QVERIFY(simple::setFade(p, *p.active(), clipAt(p, 0), edit::Edge::In, false).ok);
            p.nextId = start.nextId;
            QCOMPARE(projectToJson(p), projectToJson(start));
        }
        // What the controls read back.
        {
            Project p = start;
            Sequence& s = *p.active();
            QVERIFY(simple::setVolume(p, s, clipAt(p, 1), -4).ok && simple::volumeOf(s, clipAt(p, 1)) == -4);
            QVERIFY(simple::setFill(p, s, clipAt(p, 1), true).ok && simple::fillOf(s, clipAt(p, 1)));
            QVERIFY(simple::setLook(p, s, clipAt(p, 1), "vivid").ok);
            QCOMPARE(simple::lookOf(s, clipAt(p, 1)), std::string("vivid"));
            QVERIFY(simple::setLook(p, s, clipAt(p, 1), "black_white").ok);  // one look replaces another
            QCOMPARE(simple::lookOf(s, clipAt(p, 1)), std::string("black_white"));
            QCOMPARE(edit::clipById(s, clipAt(p, 1))->effects.size(), size_t(1));
            QVERIFY(simple::setLook(p, s, clipAt(p, 1), "").ok);
            QVERIFY(edit::clipById(s, clipAt(p, 1))->effects.empty());
            QVERIFY(!simple::setVolume(p, s, clipAt(p, 1), -4).ok);  // (the same again is no edit)
        }
    }

    void simpleStoryMoveKeepsTransitions() {
        // A story clip moved more than one place keeps every transition between clips still next to each other, of
        // whatever type, on the pictures and on the sound, and a fade whose edge still meets nothing; a move of one
        // place is Full mode's Swap.
        SimpleFixture fx;
        Project& p = fx.p;
        for (Id m : {fx.a, fx.b, fx.c, fx.a}) QVERIFY(simple::addToStory(p, fx.s(), m, 99).ok);
        auto story = [&](int k) { return simple::storyOf(p, fx.s()).story[size_t(k)].clip; };
        const Id A = story(0), B = story(1), C = story(2), D = story(3);
        auto sound = [&](Id c) { return simple::soundOf(fx.s(), c); };
        const TrackRef v1 = simple::kStoryTrack, a1 = simple::kSoundTrack;
        // A dissolve between A and B, a wipe (Full mode) between B and C, a dip to black between C and D; on the
        // sound an equal-power crossfade, a constant-gain one and another equal-power one.
        QVERIFY(edit::addTransition(p, fx.s(), A, edit::Edge::Out, "cross_dissolve", 25).ok);
        QVERIFY(edit::addTransition(p, fx.s(), B, edit::Edge::Out, "wipe", 20).ok);
        QVERIFY(edit::addTransition(p, fx.s(), C, edit::Edge::Out, "dip_to_black", 30).ok);
        QVERIFY(edit::addTransition(p, fx.s(), sound(A), edit::Edge::Out, "crossfade", 25).ok);
        QVERIFY(edit::addTransition(p, fx.s(), sound(B), edit::Edge::Out, "crossfade_linear", 20).ok);
        QVERIFY(edit::addTransition(p, fx.s(), sound(C), edit::Edge::Out, "crossfade", 30).ok);
        const Project start = p;
        // The transition from x to y on a track (0 for a fade's open side), as it is now.
        auto between = [&](TrackRef r, Id x, Id y) -> std::optional<Transition> {
            for (const Transition& t : trackAt(fx.s(), r)->transitions)
                if (t.clipA == x && t.clipB == y) return t;
            return std::nullopt;
        };
        const Transition ab = *between(v1, A, B), bc = *between(v1, B, C);
        const Transition sab = *between(a1, sound(A), sound(B)), sbc = *between(a1, sound(B), sound(C));

        // D to the front, three places: D A B C. A and B, B and C still meet: their transitions stay as they were,
        // pictures and sound; C and D no longer meet.
        QVERIFY(simple::moveInStory(p, fx.s(), D, 0).ok);
        QCOMPARE(simple::storyOf(p, fx.s()).story[0].clip, D);
        QVERIFY(fx.inStep());
        QVERIFY(between(v1, A, B) == std::optional<Transition>(ab));
        QVERIFY(between(v1, B, C) == std::optional<Transition>(bc));
        QVERIFY(between(a1, sound(A), sound(B)) == std::optional<Transition>(sab));
        QVERIFY(between(a1, sound(B), sound(C)) == std::optional<Transition>(sbc));
        QCOMPARE(trackAt(fx.s(), v1)->transitions.size(), size_t(2));
        QCOMPARE(trackAt(fx.s(), a1)->transitions.size(), size_t(2));

        // One place is Full mode's Swap: the transition between the two goes to their new edit.
        {
            Project full = p;
            QVERIFY(edit::swapClip(full, *full.findSequence(fx.seq), B, true).ok);
            QVERIFY(simple::moveInStory(p, fx.s(), B, 3).ok);
            QCOMPARE(projectToJson(p), projectToJson(full));
            QVERIFY(between(v1, C, B) && between(v1, C, B)->type == "wipe");
        }

        // With a gap before the last clip (made in Full mode) and fades in on the first and the last: A to the end
        // gives B C D (gap) A. A's fade comes back (nothing meets its start), D's does not (it now meets C's end); B and
        // C keep their wipe and crossfade.
        p = start;
        QVERIFY(edit::moveClips(p, fx.s(), {D, sound(D)}, 50, 0, 0, false).ok);
        QVERIFY(edit::addTransition(p, fx.s(), A, edit::Edge::In, "cross_dissolve", 25).ok);
        QVERIFY(edit::addTransition(p, fx.s(), sound(A), edit::Edge::In, "crossfade", 25).ok);
        QVERIFY(edit::addTransition(p, fx.s(), D, edit::Edge::In, "dip_to_black", 25).ok);
        const Transition fadeA = *between(v1, 0, A), soundFadeA = *between(a1, 0, sound(A));
        QVERIFY(simple::moveInStory(p, fx.s(), A, 3).ok);
        QCOMPARE(simple::storyOf(p, fx.s()).story[3].clip, A);
        QCOMPARE(edit::clipById(fx.s(), D)->start, edit::clipById(fx.s(), C)->end());
        QVERIFY(edit::clipById(fx.s(), A)->start > edit::clipById(fx.s(), D)->end());
        QVERIFY(between(v1, 0, A) == std::optional<Transition>(fadeA));
        QVERIFY(between(a1, 0, sound(A)) == std::optional<Transition>(soundFadeA));
        QVERIFY(!between(v1, 0, D));
        QVERIFY(between(v1, B, C) == std::optional<Transition>(bc));
        QVERIFY(between(a1, sound(B), sound(C)) == std::optional<Transition>(sbc));
        QVERIFY(!between(v1, A, B) && !between(v1, C, D));
        QCOMPARE(trackAt(fx.s(), v1)->transitions.size(), size_t(2));
        QCOMPARE(trackAt(fx.s(), a1)->transitions.size(), size_t(2));
    }

    void simpleStoryLeavesFullModeSettings() {
        // Simple's controls touch only what Simple shows: a fade or a transition of another type made in Full mode, a
        // keyed Fit or one under an expression, Maintain Pitch when the speed is picked again, and a music track's sync
        // lock are left as they are.
        SimpleFixture fx;
        Project& p = fx.p;
        for (Id m : {fx.a, fx.b, fx.c}) QVERIFY(simple::addToStory(p, fx.s(), m, 99).ok);
        auto story = [&](int k) { return simple::storyOf(p, fx.s()).story[size_t(k)].clip; };
        const Id A = story(0), B = story(1), C = story(2);
        auto sound = [&](Id c) { return simple::soundOf(fx.s(), c); };
        auto between = [&](TrackRef r, Id x, Id y) -> const Transition* {
            for (const Transition& t : trackAt(fx.s(), r)->transitions)
                if (t.clipA == x && t.clipB == y) return &t;
            return nullptr;
        };
        const TrackRef v1 = simple::kStoryTrack, a1 = simple::kSoundTrack;

        // A wipe fading A in (Full mode): the box is not ticked for it, and neither unticking nor ticking changes it.
        QVERIFY(edit::addTransition(p, fx.s(), A, edit::Edge::In, "wipe", 25).ok);
        QVERIFY(edit::addTransition(p, fx.s(), sound(A), edit::Edge::In, "crossfade", 25).ok);
        QVERIFY(!simple::fadeOf(fx.s(), A, edit::Edge::In));
        QVERIFY(simple::fullModeFade(fx.s(), A, edit::Edge::In));
        Project before = p;
        QVERIFY(!simple::setFade(p, fx.s(), A, edit::Edge::In, false).ok);
        QVERIFY(p == before);
        QVERIFY(!simple::setFade(p, fx.s(), A, edit::Edge::In, true).ok);
        QVERIFY(p == before);
        // C fades out with Simple's dissolve while its sound has a constant-gain fade from Full mode: unticking takes
        // the dissolve away and leaves the sound's fade; ticking again puts the dissolve back, the sound's fade kept.
        QVERIFY(edit::addTransition(p, fx.s(), C, edit::Edge::Out, "cross_dissolve", 25).ok);
        QVERIFY(edit::addTransition(p, fx.s(), sound(C), edit::Edge::Out, "crossfade_linear", 40).ok);
        QVERIFY(simple::fadeOf(fx.s(), C, edit::Edge::Out) && !simple::fullModeFade(fx.s(), C, edit::Edge::Out));
        const Transition soundFade = *between(a1, sound(C), 0);
        QVERIFY(simple::setFade(p, fx.s(), C, edit::Edge::Out, false).ok);
        QVERIFY(!between(v1, C, 0));
        QVERIFY(between(a1, sound(C), 0) && *between(a1, sound(C), 0) == soundFade);
        QVERIFY(simple::setFade(p, fx.s(), C, edit::Edge::Out, true).ok);
        QVERIFY(between(v1, C, 0) && between(v1, C, 0)->type == "cross_dissolve");
        QVERIFY(*between(a1, sound(C), 0) == soundFade);
        // A dissolve to the next clip over a constant-gain crossfade made in Full mode: the dissolve comes and goes,
        // the crossfade stays.
        QVERIFY(edit::addTransition(p, fx.s(), sound(A), edit::Edge::Out, "crossfade_linear", 40).ok);
        const Transition soundCross = *between(a1, sound(A), sound(B));
        QVERIFY(simple::setDissolveAfter(p, fx.s(), A, true).ok);
        QVERIFY(between(v1, A, B) && *between(a1, sound(A), sound(B)) == soundCross);
        QVERIFY(simple::setDissolveAfter(p, fx.s(), A, false).ok);
        QVERIFY(!between(v1, A, B));
        QVERIFY(between(a1, sound(A), sound(B)) && *between(a1, sound(A), sound(B)) == soundCross);

        // Fit keyed, or under an expression, or neither fit nor fill: refused, nothing written.
        for (int kind = 0; kind < 3; ++kind) {
            Project q = p;
            Sequence& s = *q.findSequence(fx.seq);
            Clip* c = edit::clipById(s, B);
            if (c->motion.empty()) c->motion = makeEffect(q, "transform");
            Param& fit = c->motion.params["fit"];
            if (kind == 0) fit.addKey(0, 0), fit.addKey(50, 1);
            if (kind == 1) fit.expr = "value";
            if (kind == 2) fit.set(0, 2);
            QVERIFY(!simple::fitShown(s, B));
            const Project was = q;
            QVERIFY(!simple::setFill(q, s, B, true).ok);
            QVERIFY(!simple::setFill(q, s, B, false).ok);
            QVERIFY(q == was);
        }
        QVERIFY(simple::fitShown(fx.s(), B));
        // The speed a clip has already, picked again: no edit, and Maintain Pitch (off, as Full mode left it) stays off.
        QVERIFY(edit::clipById(fx.s(), B)->timing.p("maintain_pitch", 0, 0) == 0);
        before = p;
        QVERIFY(!simple::setSpeed(p, fx.s(), B, 1).ok);
        QVERIFY(p == before);
        // Music added where the music track already has clips and is sync-locked (Full mode): it stays sync-locked. A
        // music row Simple starts on an empty track is not.
        {
            Project q = p;
            Sequence& s = *q.findSequence(fx.seq);
            QVERIFY(edit::placeMedia(q, s, fx.song, 0, 0, 50, v1, simple::kMusicTrack, false, false, true).ok);
            QVERIFY(s.audioTracks[1].syncLock);
            QVERIFY(simple::addMusic(q, s, fx.song, 500).ok);
            QVERIFY(s.audioTracks[1].syncLock);
        }
        QVERIFY(simple::addMusic(p, fx.s(), fx.song, 0).ok);
        QVERIFY(!fx.s().audioTracks[1].syncLock);
    }

    void templatesLeaveNoFilePaths() {
        // Nightly 6 Dec: a template names no file to read. A 3D model clip's model and camera files, a LUT's file, a
        // convolution reverb's impulse response (on a track and on the master), a sampler's sounds and VFX shot records
        // are gone from a template made here, and from one written by hand and read; their other settings stay.
        Fixture fx;
        Project& p = fx.p;
        Sequence& s = fx.s();
        Clip model = makeGeneratorClip(p, "model3d", 50);
        model.generator.strings["file"] = "//server/share/scene.glb";
        model.generator.strings["camera_file"] = "/elsewhere/camera.usda";
        model.generator.strings["proj_camera_file"] = "/elsewhere/projector.gltf";
        Effect lut = makeEffect(p, "lut");
        lut.strings["path"] = "/elsewhere/look.cube";
        lut.strings["space"] = "Working space";
        model.effects.push_back(lut);
        QVERIFY(overwrite(p, s, V2, model).ok);
        Effect reverb = makeEffect(p, "convolution_reverb");
        reverb.strings["ir"] = "/elsewhere/hall.wav";
        s.audioTracks[0].effects.push_back(reverb);
        reverb.id = p.newId();
        s.masterEffects.push_back(reverb);
        SamplerSlot pad;
        pad.name = "Door";
        pad.sounds.push_back({"/elsewhere/door.wav"});
        s.audioTracks[0].sampler.pads.push_back(pad);
        VfxShotRecord shot;
        shot.name = "VFX010";
        shot.folder = "/elsewhere/plates";
        s.vfxShots.push_back(shot);
        auto noPaths = [&](const Project& t) {
            const std::string json = projectToJson(t);
            for (const char* path : {"scene.glb", "camera.usda", "projector.gltf", "look.cube", "hall.wav", "door.wav", "/elsewhere/plates"})
                if (json.find(path) != std::string::npos) return QStringLiteral("%1 is in the template").arg(path);
            const Sequence& ts = *t.active();
            if (ts.videoTracks[1].clips.size() != 1 || ts.videoTracks[1].clips[0].generator.type != "model3d") return QStringLiteral("the model clip is gone");
            const Clip& c = ts.videoTracks[1].clips[0];
            if (c.effects.size() != 1 || c.effects[0].s("space") != "Working space") return QStringLiteral("the LUT's other settings are gone");
            if (ts.audioTracks[0].effects.size() != 1 || ts.masterEffects.size() != 1) return QStringLiteral("the reverbs are gone");
            if (ts.audioTracks[0].sampler.pads.size() != 1 || ts.audioTracks[0].sampler.pads[0].name != "Door") return QStringLiteral("the pad is gone");
            return QString();
        };
        const templates::Template t = templates::fromProject(p, "Shared", "");
        QVERIFY2(noPaths(t.project).isEmpty(), qPrintable(noPaths(t.project)));
        QTemporaryDir dir;
        const QString file = dir.filePath("written.montage-template");
        {
            QFile f(file);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QJsonDocument(QJsonObject{{"montage-template", 1}, {"name", "Written"},
                                              {"project", QJsonDocument::fromJson(QByteArray::fromStdString(projectToJson(p))).object()}})
                        .toJson());
        }
        templates::Template back;
        QString why;
        QVERIFY2(templates::read(file, back, &why), qPrintable(why));
        QVERIFY2(noPaths(back.project).isEmpty(), qPrintable(noPaths(back.project)));
        QVERIFY2(noPaths(templates::newProject(back)).isEmpty(), qPrintable(noPaths(templates::newProject(back))));
    }

    void projectAndSequenceTemplates() {
        // A template keeps a project's settings, tracks, titles, bins and presets and none of its media; it is saved,
        // listed and read back, and starts a new project or adds a sequence to another one. Montage ships a few.
        QTemporaryDir dir;
        Fixture fx;
        Project& p = fx.p;
        Sequence& s = fx.s();
        s.name = "Main";
        s.width = 3840;
        s.height = 2160;
        s.fps = {25, 1};
        s.videoTracks[1].name = "Titles";
        s.audioTracks[0].name = "Dialogue";
        s.audioTracks[0].effects.push_back(makeEffect(p, "compressor"));
        const Id shot = fx.put(V1, 0, 50);
        Clip title = makeGeneratorClip(p, "title", 75);
        title.generator.strings["text"] = "Opening";
        QVERIFY(overwrite(p, s, V2, title).ok);
        p.bins = {"Interviews", "Music"};
        p.media[0].bin = "Interviews";
        p.consolidatePresets["Online"] = "{\"handles\":12}";
        p.vocabulary = {"Montage"};
        p.watchFolders = {"/somewhere"};

        const templates::Template t = templates::fromProject(p, "My show", "Every episode");
        const Project& kept = t.project;
        QVERIFY(std::none_of(kept.media.begin(), kept.media.end(), [](const MediaItem& m) { return m.kind != MediaKind::Sequence; }));
        const Sequence& ks = *kept.findSequence(s.id);
        QCOMPARE(ks.width, 3840);
        QCOMPARE(ks.fps, (Rational{25, 1}));
        QVERIFY(ks.videoTracks[0].clips.empty());  // the shot is gone, leaving no slot
        QVERIFY(!edit::clipById(ks, shot));
        QCOMPARE(ks.videoTracks[1].clips.size(), size_t(1));
        QCOMPARE(ks.videoTracks[1].clips[0].generator.s("text"), std::string("Opening"));
        QCOMPARE(ks.audioTracks[0].name, std::string("Dialogue"));
        QCOMPARE(ks.audioTracks[0].effects.size(), size_t(1));
        QCOMPARE(kept.bins, p.bins);
        QCOMPARE(kept.consolidatePresets, p.consolidatePresets);
        QCOMPARE(kept.vocabulary, p.vocabulary);
        QVERIFY(kept.watchFolders.empty());

        // Saved and read back the same; listed after Montage's own; a file that is not one is passed over.
        const QString folder = dir.filePath("templates");
        templates::Template withPreset = t;
        withPreset.exportPreset = "ProRes 422 HQ";
        QString path, why;
        QVERIFY2(templates::save(withPreset, folder, &path, &why), qPrintable(why));
        QVERIFY(path.endsWith("My show.montage-template"));
        {
            QFile junk(folder + "/junk.montage-template");
            QVERIFY(junk.open(QIODevice::WriteOnly));
            junk.write("{\"not\": 1}");
        }
        templates::Template back;
        QVERIFY2(templates::read(path, back, &why), qPrintable(why));
        QCOMPARE(back.name, QString("My show"));
        QCOMPARE(back.description, QString("Every episode"));
        QCOMPARE(back.exportPreset, QString("ProRes 422 HQ"));
        QCOMPARE(projectToJson(back.project), projectToJson(t.project));
        QVERIFY(!templates::read(folder + "/junk.montage-template", back, &why));
        // A template file written by hand (or by an older or another program) with media, a clip of it, watch folders,
        // people and a script: read, it has none of them, as a template saved here never has.
        {
            QJsonObject whole = QJsonDocument::fromJson(QByteArray::fromStdString(projectToJson(p))).object();
            QJsonObject people{{"name", "Someone"}};
            whole["people"] = QJsonArray{people};
            QFile f(folder + "/written.montage-template");
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QJsonDocument(QJsonObject{{"montage-template", 1}, {"name", "Written"}, {"project", whole}}).toJson());
            f.close();
            templates::Template written;
            QVERIFY2(templates::read(f.fileName(), written, &why), qPrintable(why));
            QVERIFY(written.project.watchFolders.empty());
            QVERIFY(written.project.people.empty());
            QVERIFY(std::none_of(written.project.media.begin(), written.project.media.end(), [](const MediaItem& m) { return m.kind != MediaKind::Sequence; }));
            QVERIFY(!edit::clipById(*written.project.findSequence(s.id), shot));
            QCOMPARE(projectToJson(written.project), projectToJson(templates::stripped(p)));
            QFile::remove(f.fileName());
        }
        const std::vector<templates::Template> mine = templates::userTemplates(folder);
        QCOMPARE(mine.size(), size_t(1));
        const std::vector<templates::Template> every = templates::all(folder);
        QCOMPARE(every.size(), templates::shipped().size() + 1);
        QVERIFY(every.front().shipped && !every.back().shipped);

        // A new project from it: its sequences, bins and titles, no media.
        const Project fresh = templates::newProject(mine.front());
        QCOMPARE(fresh.name, std::string("Untitled"));
        QVERIFY(fresh.active() && fresh.active()->videoTracks[1].clips.size() == 1);
        QCOMPARE(fresh.bins, p.bins);

        // A sequence template, added to another project: new ids, its title in, the project's own sequence untouched.
        const templates::Template seqT = templates::fromSequence(p, s.id, "Main shape");
        QCOMPARE(seqT.kind, templates::Kind::Sequence);
        QCOMPARE(seqT.project.sequences.size(), size_t(1));
        Fixture other;
        const Sequence untouched = other.s();
        const size_t mediaBefore = other.p.media.size();
        const Id added = templates::addSequence(other.p, seqT);
        QVERIFY(added && added != other.s().id);
        QVERIFY(*other.p.findSequence(untouched.id) == untouched);
        const Sequence& got = *other.p.findSequence(added);
        QCOMPARE(got.name, std::string("Main"));
        QCOMPARE(got.width, 3840);
        QCOMPARE(got.videoTracks[1].clips.size(), size_t(1));
        QCOMPARE(other.p.media.size(), mediaBefore + 1);  // its own item in the bin, no media
        std::set<Id> ids;
        for (const Sequence& q : other.p.sequences)
            for (const Track& tr : q.videoTracks)
                for (const Clip& c : tr.clips) QVERIFY2(ids.insert(c.id).second, "a clip id is used twice");

        // Montage's own: each makes a project that saves and reads back; they cannot be deleted, the user's can.
        QVERIFY(templates::shipped().size() >= 3);
        for (const templates::Template& sh : templates::shipped()) {
            const Project made = templates::newProject(sh);
            QVERIFY(made.active() && made.active()->width > 0);
            QVERIFY(std::none_of(made.media.begin(), made.media.end(), [](const MediaItem& m) { return m.kind != MediaKind::Sequence; }));
            const QString f = dir.filePath("shipped.montage");
            QVERIFY(saveProject(made, f.toStdString()));
            Project read;
            QVERIFY(loadProject(f.toStdString(), read));
            QCOMPARE(read.sequences.size(), made.sequences.size());
            QVERIFY(!templates::remove(sh));
        }
        QVERIFY(templates::remove(mine.front(), &why));
        QVERIFY(templates::userTemplates(folder).empty());
    }

    void sampleProjectIsMadeHere() {
        // The sample project is made on this computer from Montage's own generators, titles and music: three shots, a
        // music bed and a cut, none of it downloaded; made again, what is there is kept and the music is the same.
        QTemporaryDir dir;
        const QString folder = dir.filePath("sample");
        QString project, why;
        QVERIFY(existingSampleProject(folder).isEmpty());
        double last = -1;
        QVERIFY2(makeSampleProject(folder, &project, [&](double f) { QVERIFY(f >= last - 1e-9 && f <= 1); last = f; }, nullptr, &why), qPrintable(why));
        QCOMPARE(last, 1.0);
        QCOMPARE(existingSampleProject(folder), project);
        Project p;
        std::string err;
        QVERIFY2(loadProject(project.toStdString(), p, &err), err.c_str());
        QCOMPARE(p.bins, (std::vector<std::string>{"Footage", "Music"}));
        qint64 bytes = 0;
        int shots = 0;
        for (const MediaItem& m : p.media) {
            if (m.kind == MediaKind::Sequence) continue;
            QVERIFY2(QFileInfo(QString::fromStdString(m.path)).absoluteFilePath().startsWith(QFileInfo(folder).absoluteFilePath()), m.path.c_str());
            bytes += QFileInfo(QString::fromStdString(m.path)).size();
            MediaItem probed;
            QVERIFY(probeMedia(m.path, probed));
            if (m.bin == "Footage") {
                ++shots;
                QCOMPARE(probed.width, 1280);
                QCOMPARE(probed.height, 720);
                QVERIFY(std::abs(probed.duration - 4) < 0.1);
            } else {
                QCOMPARE(m.bin, std::string("Music"));
                QVERIFY(probed.hasAudio && !probed.hasVideo);
                QVERIFY(std::abs(probed.duration - 20) < 0.05);
            }
        }
        QCOMPARE(shots, 3);
        QVERIFY2(bytes < 12 * 1024 * 1024, qPrintable(QString::number(bytes)));
        const Sequence& cut = *p.active();
        QCOMPARE(cut.videoTracks[0].clips.size(), size_t(3));
        QCOMPARE(cut.videoTracks[1].clips.size(), size_t(1));
        QVERIFY(!cut.videoTracks[1].clips[0].generator.s("text").empty());
        QCOMPARE(cut.audioTracks[0].clips.size(), size_t(1));
        QCOMPARE(cut.duration(), FrameTime(300));
        // The shots hold pictures (not black): the cut's middle frames have colour in them (the shots alone: a title needs
        // a font, which this test has none of).
        Sequence shotsOnly = cut;
        shotsOnly.videoTracks[1].clips.clear();
        RenderOptions ro;
        ro.scale = 0.25;
        for (FrameTime t : {FrameTime(50), FrameTime(150), FrameTime(250)}) {
            const Image img = renderProgramFrame(p, shotsOnly, t, ro);
            double sum = 0;
            for (int y = 0; y < img.height; y += 4)
                for (int x = 0; x < img.width; x += 4) sum += img.at(x, y)[0] + img.at(x, y)[1] + img.at(x, y)[2];
            QVERIFY2(sum / ((img.width / 4) * (img.height / 4)) > 0.05, qPrintable(QString::number(t)));
        }
        // Made again: the files there are kept, and the music is the same bytes as made now.
        const QString music = folder + "/Music/Music bed.wav";
        const QDateTime musicTime = QFileInfo(music).lastModified(), shotTime = QFileInfo(folder + "/Footage/Morning.mp4").lastModified();
        QVERIFY(makeSampleProject(folder, &project, {}, nullptr, &why));
        QCOMPARE(QFileInfo(music).lastModified(), musicTime);
        QCOMPARE(QFileInfo(folder + "/Footage/Morning.mp4").lastModified(), shotTime);
        const QString again = dir.filePath("music-again.wav");
        QVERIFY(writeWav16(again, sampleMusicBed(20, 48000), 48000));
        QFile a(music), b(again);
        QVERIFY(a.open(QIODevice::ReadOnly) && b.open(QIODevice::ReadOnly));
        QCOMPARE(a.readAll(), b.readAll());
        QDir(folder).removeRecursively();
        QFile::remove(again);
    }

    void ideasRecipesSeededAndHarness() {
        // Edit plans from recipes: seeded randomness is the same on every platform; a recipe's settings and seed give
        // the same plan every time; and every recipe Montage offers (and the tests' own) passes the harness over every
        // fixture project with fixed seeds: valid, within its length, music only the user's and cut on its beats,
        // pictures with their own sound, preview changing nothing, and use undone byte for byte.
        using namespace montage::ideas;
        Rng r(1);
        QCOMPARE(r.next(), 0x910a2dec89025cc1ull);
        QCOMPARE(r.next(), 0xbeeb8da1658eec67ull);
        QCOMPARE(r.next(), 0xf893a2eefb32555eull);
        QCOMPARE(hash64("abc"), 0xe71fa2190541574bull);
        Rng a(42), b(42);
        for (int i = 0; i < 1000; ++i) {
            const uint64_t x = a.below(7);
            QCOMPARE(x, b.below(7));
            QVERIFY(x < 7);
            const double u = a.unit();
            QCOMPARE(u, b.unit());
            QVERIFY(u >= 0 && u < 1);
        }
        QCOMPARE(a.weighted({0, 0, 0}), -1);
        QCOMPARE(a.weighted({0, 5, 0}), 1);
        Settings s;
        s.seconds = 45;
        s.pace = Pace::Lively;
        s.music = 12;
        s.subject = "the dog";
        QCOMPARE(settingsKey(s), std::string("seconds=45000;shape=widescreen;pace=lively;order=as-shot;music=12;subject=the dog"));
        QCOMPARE(settingsFromJson(settingsToJson(s)), s);
        QVERIFY(mixSeed("x", s, 1) == mixSeed("x", s, 1) && mixSeed("x", s, 1) != mixSeed("x", s, 2) && mixSeed("x", s, 1) != mixSeed("y", s, 1));
        QCOMPARE(templateTitle("Best moments", 45), std::string("Best moments, 45 seconds"));
        QCOMPARE(templateTitle("Best moments", 90), std::string("Best moments, 1 minute 30 seconds"));
        QCOMPARE(templateTitle("Best moments", 120.2), std::string("Best moments, 2 minutes"));
        MediaAnalysis an;
        an.liveliness = {0.1, 0.5};
        an.sceneCuts = {3.5};
        an.beats = ideatest::makeBeats(4, 120, 0.25);
        an.loudness = -16;
        an.analysed = true;
        QVERIFY(analysisFromJson(analysisToJson(an)) == an);

        // The material: footage in the order shot (unknown times last, rejected takes left out), the user's music.
        ideatest::Fixture holiday, unanalysed;
        QString err;
        QVERIFY2(ideatest::loadFixture("holiday", holiday, &err), qPrintable(err));
        QVERIFY2(ideatest::loadFixture("unanalysed", unanalysed, &err), qPrintable(err));
        QCOMPARE(holiday.material.footage().size(), size_t(12));
        QCOMPARE(holiday.material.footage().front(), holiday.byName("beach-01.mp4"));
        QCOMPARE(holiday.material.music(), std::vector<Id>{holiday.byName("song.mp3")});
        const std::vector<Id> order = unanalysed.material.footage();
        QCOMPARE(order, (std::vector<Id>{unanalysed.byName("b.mp4"), unanalysed.byName("a.mp4"), unanalysed.byName("c.mp4"), unanalysed.byName("photo.jpg")}));
        // The material of a project: what background analysis stored with its media.
        {
            Project q = *holiday.project;
            auto stored = std::make_shared<StoredAnalysis>();
            stored->loudness = {0.1, 0.9, 0.2, 0.1};
            stored->movement = {0.2, 0.3, 0.8, 0.1};
            stored->cuts = {1.5};
            stored->lufs = -18;
            stored->markDone(AnalysisKind::Liveliness);
            stored->markDone(AnalysisKind::SceneCuts);
            auto music = std::make_shared<StoredAnalysis>();
            music->tempo = 120;
            music->beats = {0.25, 0.75, 1.25};
            music->downbeats = {0.25};
            music->beatsDuration = 96;
            music->markDone(AnalysisKind::Beats);
            q.findMedia(holiday.byName("beach-01.mp4"))->analysis = stored;
            q.findMedia(holiday.byName("song.mp3"))->analysis = music;
            const Material qm = materialOf(q, q.activeSequence);
            QCOMPARE(qm.analysis.size(), size_t(2));
            const MediaAnalysis* clip = qm.analysisOf(holiday.byName("beach-01.mp4"));
            QVERIFY(clip && clip->analysed);
            QCOMPARE(clip->liveliness, livelinessCurve(*stored));
            QCOMPARE(clip->sceneCuts, std::vector<double>{1.5});
            QCOMPARE(clip->loudness, -18.0);
            const MediaAnalysis* song = qm.analysisOf(holiday.byName("song.mp3"));
            QVERIFY(song && song->beats.tempo == 120 && song->beats.beats == music->beats && song->beats.downbeats == music->downbeats);
            QVERIFY(!qm.analysisOf(holiday.byName("beach-02.mp4")));
        }

        // The same seed gives the same plan; another seed another plan; the plan's moments are the same on every
        // platform (fixture paths are too, so the fingerprint is fixed).
        const ideatest::OrderShotRecipe orderShot;
        Settings os;
        os.seconds = 30;
        const Outcome one = run(orderShot, holiday.material, os, 7);
        QVERIFY2(one.ok(), one.cannot.c_str());
        QVERIFY(run(orderShot, holiday.material, os, 7).plan == one.plan);
        QVERIFY(!(run(orderShot, holiday.material, os, 8).plan == one.plan));
        QCOMPARE(one.plan.proposer, std::string("ideas/test-order-shot"));
        QCOMPARE(one.plan.title, std::string("In the order shot, 30 seconds"));
        QCOMPARE(one.plan.moments.size(), size_t(8));  // 30 seconds at a steady pace, whatever the number of clips
        QCOMPARE(QString::fromStdString(proposal::fingerprint(*holiday.project, one.plan)), QStringLiteral("sha256:23ac59f9dd118ed328e2122bf60c0185800186ceba7ed071cc761d6c0fdcd294"));

        // A plan longer than asked for, or one that does not check, comes back as a reason, not a plan.
        struct TooLongRecipe : ideatest::OrderShotRecipe {
            std::string id() const override { return "test-too-long"; }
            Outcome make(const Material& m, const Settings& st, uint64_t seed) const override {
                Settings more = st;
                more.seconds = st.seconds * 2;
                return ideatest::OrderShotRecipe::make(m, more, seed);
            }
        } tooLong;
        QVERIFY(!run(tooLong, holiday.material, os, 1).ok());
        QVERIFY(!run(tooLong, holiday.material, os, 1).cannot.empty());

        // The harness: the tests' own recipes, then every recipe Montage offers, over every fixture.
        QVERIFY(ideatest::fixtureNames().size() >= 4);
        const QString own = ideatest::runHarness(ideatest::testRecipes());
        QVERIFY2(own.isEmpty(), qPrintable(own));
        const QString problem = ideatest::runHarness(builtinRecipes());
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
    }

    void ideasGeneratorEndless() {
        // The idea generator: ideas that suit the material, at most three at a time, each different enough from the
        // others on screen; 200 dismissals in a row never bring back a fingerprint and every plan is valid; when it
        // nears the end of what the footage allows it widens, and then says there is nothing new.
        using namespace montage::ideas;
        ideatest::DismissedGuard guard;
        ideatest::Fixture holiday;
        QString err;
        QVERIFY2(ideatest::loadFixture("holiday", holiday, &err), qPrintable(err));
        const Material& m = holiday.material;
        // The same seed gives the same ideas.
        IdeaGenerator same1(ideatest::testRecipes(), 11), same2(ideatest::testRecipes(), 11);
        const std::vector<Idea> s1 = same1.first(m), s2 = same2.first(m);
        QCOMPARE(s1.size(), size_t(3));
        QVERIFY(s1 == s2);
        IdeaGenerator gen(ideatest::testRecipes(), 11);
        QVERIFY(gen.first(m, 5).size() <= size_t(kMaxOnScreen));
        std::vector<Idea> onScreen = IdeaGenerator(ideatest::testRecipes(), 12).first(m);
        QCOMPARE(onScreen.size(), size_t(3));
        std::set<std::string> seen;
        std::map<Kind, int> kinds;
        auto valid = [&](const Idea& idea, const std::vector<Idea>& others) {
            if (!proposal::check(m.p(), idea.plan).empty()) return QStringLiteral("does not check");
            if (proposal::fingerprint(m.p(), idea.plan) != idea.fingerprint) return QStringLiteral("wrong fingerprint");
            if (idea.seconds > idea.settings.seconds * (1 + kLengthTolerance) + 0.5) return QStringLiteral("too long");
            const std::optional<Idea> again = gen.remake(m, idea.recipe, idea.settings, idea.seed);
            if (!again || !(again->plan == idea.plan)) return QStringLiteral("its recipe, settings and seed give another plan");
            for (const Idea& o : others)
                if (o.key == idea.key || IdeaGenerator::overlap(o.plan, idea.plan) > IdeaGenerator::kMaxOverlap)
                    return QStringLiteral("too like a card on screen");
            return QString();
        };
        for (const Idea& i : onScreen) {
            QVERIFY(seen.insert(i.key).second);
            ++kinds[i.kind];
        }
        for (int n = 0; n < 200; ++n) {
            const size_t slot = size_t(n) % onScreen.size();
            gen.dismiss(m, onScreen[slot], n % 7 == 0 ? Boring : ReasonNone);
            guard.keys.push_back(onScreen[slot].key);
            QVERIFY(proposal::isDismissed(onScreen[slot].key));
            std::vector<Idea> others = onScreen;
            others.erase(others.begin() + long(slot));
            const std::optional<Idea> next = gen.next(m, others);
            QVERIFY2(next, qPrintable(QStringLiteral("no idea after %1 dismissals").arg(n + 1)));
            QVERIFY2(seen.insert(next->key).second, qPrintable(QStringLiteral("a repeat after %1 dismissals").arg(n + 1)));
            const QString why = valid(*next, others);
            QVERIFY2(why.isEmpty(), qPrintable(QStringLiteral("after %1 dismissals: ").arg(n + 1) + why));
            ++kinds[next->kind];
            onScreen[slot] = *next;
        }
        // Footage with music gets cuts to the music; nothing said, so no story ideas.
        QVERIFY(kinds[Kind::Music] > 20);
        QVERIFY(kinds[Kind::Moments] > 20);
        QCOMPARE(kinds[Kind::Story], 0);

        // Talking footage gets mostly story ideas; with no music, none cut to music.
        ideatest::Fixture interview;
        QVERIFY2(ideatest::loadFixture("interview", interview, &err), qPrintable(err));
        IdeaGenerator talk(ideatest::testRecipes(), 3);
        std::map<Kind, int> talkKinds;
        for (int n = 0; n < 30; ++n) {
            const std::optional<Idea> idea = talk.next(interview.material);
            QVERIFY(idea);
            ++talkKinds[idea->kind];
        }
        QVERIFY(talkKinds[Kind::Story] > talkKinds[Kind::Moments]);
        QCOMPARE(talkKinds[Kind::Music], 0);
        QCOMPARE(traitsOf(interview.material).music, false);
        QVERIFY(traitsOf(interview.material).talking >= 0.3);
        QVERIFY(traitsOf(holiday.material).manyShort);

        // Little footage: the generator widens, asks for new themes, and in the end has nothing new rather than a
        // repeat.
        ideatest::Fixture tiny;
        QVERIFY2(ideatest::loadFixture("tiny", tiny, &err), qPrintable(err));
        IdeaGenerator few(ideatest::testRecipes(), 5);
        int themeCalls = 0;
        few.setThemeSource([&](const Material&, uint64_t, int count) {
            ++themeCalls;
            return std::vector<std::string>(size_t(count), "a theme");
        });
        bool widened = false, ended = false;
        std::set<std::string> tinySeen;
        for (int n = 0; n < 400 && !ended; ++n) {
            const std::optional<Idea> idea = few.next(tiny.material);
            widened = widened || few.widened();
            if (!idea) {
                ended = true;
                break;
            }
            QVERIFY(tinySeen.insert(idea->key).second);
            few.dismiss(tiny.material, *idea);
            guard.keys.push_back(idea->key);
        }
        QVERIFY(widened);
        QVERIFY(themeCalls > 0);
        QVERIFY(ended);

        // The recipes Montage offers, over every fixture: dismissed one after another, every idea new and valid, and
        // each new one made quickly (Not this swaps the card at once).
        for (const QString& name : ideatest::fixtureNames()) {
            ideatest::Fixture fx;
            QVERIFY2(ideatest::loadFixture(name, fx, &err), qPrintable(err));
            IdeaGenerator real(builtinRecipes(), 21);
            std::set<std::string> keys;
            qint64 slowest = 0;
            for (int n = 0; n < 40; ++n) {
                QElapsedTimer t;
                t.start();
                const std::optional<Idea> idea = real.next(fx.material);
                slowest = std::max(slowest, t.elapsed());
                if (!idea) break;
                QVERIFY2(keys.insert(idea->key).second, qPrintable(name));
                QVERIFY2(proposal::check(fx.material.p(), idea->plan).empty(), qPrintable(name + " " + QString::fromStdString(idea->recipe)));
                real.dismiss(fx.material, *idea);
                guard.keys.push_back(idea->key);
            }
            qDebug("ideas: %d from the recipes on %s, the slowest in %lld ms", int(keys.size()), qPrintable(name), slowest);
        }
    }

    void ideasPreferencesLearned() {
        // Preferences learned on this computer: three "too long" dismissals shorten the ideas that follow; boring, the
        // wrong music and the wrong people tilt what comes next without leaving any clip out; what is learned is kept
        // in the user's settings, and "Forget my preferences" clears it.
        using namespace montage::ideas;
        ideatest::DismissedGuard guard;
        QSettings settings(QSettings::defaultFormat(), QSettings::UserScope, "Montage", "Montage");
        const QVariant kept = settings.value("ideas/preferences");
        ideatest::Fixture holiday;
        QString err;
        QVERIFY2(ideatest::loadFixture("holiday", holiday, &err), qPrintable(err));
        const Material& m = holiday.material;
        auto meanLength = [&](IdeaGenerator& g, int count, std::vector<std::string>* keys = nullptr) {
            double total = 0;
            for (int n = 0; n < count; ++n) {
                const std::optional<Idea> idea = g.next(m);
                if (!idea) return -1.0;
                total += idea->seconds;
                if (keys) keys->push_back(idea->key);
            }
            return total / count;
        };
        IdeaGenerator plain(ideatest::testRecipes(), 5);
        std::vector<std::string> plainKeys;
        const double before = meanLength(plain, 30, &plainKeys);
        QVERIFY(before > 0);

        IdeaGenerator learning(ideatest::testRecipes(), 5);
        for (int n = 0; n < 3; ++n) {
            const std::optional<Idea> idea = learning.next(m);
            QVERIFY(idea);
            learning.dismiss(m, *idea, TooLong);
            guard.keys.push_back(idea->key);
        }
        const double after = meanLength(learning, 30);
        qDebug("ideas: %.1f s on average before, %.1f s after three too long", before, after);
        QVERIFY2(after > 0 && after < before * 0.85, qPrintable(QStringLiteral("%1 then %2").arg(before).arg(after)));
        const IdeaPreferences learned = learning.preferences();
        QVERIFY(!learned.empty());
        QVERIFY(learned.lengthWeight(90) < learned.lengthWeight(15));

        // Kept in the user's settings, and read back the same.
        learned.save();
        QVERIFY(IdeaPreferences::load() == learned);
        QVERIFY(IdeaPreferences::fromJson(learned.toJson()) == learned);
        // A generator that keeps what it learns writes it as it goes.
        IdeaPreferences::forget();
        IdeaGenerator kept1(ideatest::testRecipes(), 9);
        kept1.setPreferences(IdeaPreferences::load(), true);
        const std::optional<Idea> k = kept1.next(m);
        QVERIFY(k);
        kept1.dismiss(m, *k);
        guard.keys.push_back(k->key);
        kept1.learnReasons(m, *k, TooLong | WrongMusic);
        QVERIFY(!IdeaPreferences::load().empty());
        // Forget my preferences: nothing learned is left, and ideas come as they did before anything was learned.
        IdeaPreferences::forget();
        QVERIFY(IdeaPreferences::load().empty());
        for (const std::string& key : guard.keys) proposal::forget(key);
        IdeaGenerator forgot(ideatest::testRecipes(), 5);
        forgot.setPreferences(IdeaPreferences::load(), true);
        std::vector<std::string> forgotKeys;
        QCOMPARE(meanLength(forgot, 30, &forgotKeys), before);
        QCOMPARE(forgotKeys, plainKeys);
        QVERIFY(IdeaPreferences::load().empty());

        // The other reasons, and ideas used.
        IdeaPreferences prefs;
        const Id song = holiday.byName("song.mp3");
        Idea musicIdea;
        musicIdea.recipe = "test-beat-cut";
        musicIdea.kind = Kind::Music;
        musicIdea.settings.music = song;
        musicIdea.plan.polish.music = song;
        musicIdea.plan.moments = {{holiday.byName("beach-01.mp4"), 0, 4}, {holiday.byName("beach-02.mp4"), 1, 5}};
        musicIdea.seconds = 8;
        const double songBefore = prefs.musicWeight(*holiday.project, song);
        for (int n = 0; n < 3; ++n) prefs.learnDismissed(musicIdea, Boring | WrongMusic | WrongPeople, *holiday.project);
        QVERIFY(prefs.paceWeight(Pace::Lively) > 1 && prefs.paceWeight(Pace::Calm) < 1);
        QVERIFY(prefs.musicWeight(*holiday.project, song) < songBefore);
        QVERIFY(prefs.musicWeight(*holiday.project, 0) > 1);
        QVERIFY(prefs.recipeWeight("test-beat-cut") < prefs.recipeWeight("test-order-shot"));
        const double people = prefs.ideaWeight(*holiday.project, musicIdea.plan);
        QVERIFY(people < 1 && people > 0);  // (re-ranked, never ruled out)
        QCOMPARE(m.footage().size(), size_t(12));
        // Used: something that long was wanted after all, and that recipe comes up more.
        prefs.learnDismissed(musicIdea, TooLong, *holiday.project);
        QVERIFY(prefs.lengthWeight(8) < 1);
        musicIdea.seconds = 10;
        prefs.learnUsed(musicIdea, *holiday.project);
        QVERIFY(prefs.lengthWeight(8) >= 1);

        if (kept.isValid()) settings.setValue("ideas/preferences", kept);
        else settings.remove("ideas/preferences");
    }

    void ideasBeatsPerBarBounded() {
        // A beat grid read from a project file that claims a bar of 134217728 beats is held to 16: read back, the stored
        // analysis says 16, Cut to the music finds the same cut points as for a bar of 16, and a music cut is made (the
        // steps once doubled past what an int holds and the search never ended).
        using namespace montage::ideas;
        StoredAnalysis stored;
        stored.tempo = 120;
        stored.beats = {0, 0.5, 1, 1.5};
        stored.downbeats = {0};
        stored.beatsDuration = 2;
        stored.markDone(AnalysisKind::Beats);
        for (const auto& [claimed, held] : {std::pair{134217728, 16}, std::pair{-7, 1}, std::pair{3, 3}}) {
            stored.beatsPerBar = claimed;
            StoredAnalysis back;
            QVERIFY(storedAnalysisFromJson(storedAnalysisToJson(stored), back));
            QCOMPARE(back.beatsPerBar, held);
        }
        const BeatGrid sixteen = [] {
            BeatGrid g = ideatest::makeBeats(96, 120, 0.25);
            g.beatsPerBar = 16;
            g.downbeats.clear();
            for (size_t i = 0; i < g.beats.size(); i += 16) g.downbeats.push_back(g.beats[i]);
            return g;
        }();
        BeatGrid crafted = sixteen;
        crafted.beatsPerBar = 134217728;
        for (Pace pace : {Pace::Calm, Pace::Steady, Pace::Lively})
            for (double seconds : {10.0, 30.0, 90.0}) {
                const BeatCuts a = beatCutPoints(crafted, 96, seconds, pace), b = beatCutPoints(sixteen, 96, seconds, pace);
                QVERIFY(!a.points.empty());
                QCOMPARE(a.points, b.points);
                QCOMPARE(a.every, b.every);
                QCOMPARE(a.bars, b.bars);
            }
        // The holiday fixture's song with that grid still makes a music cut.
        ideatest::Fixture holiday;
        QString err;
        QVERIFY2(ideatest::loadFixture("holiday", holiday, &err), qPrintable(err));
        const Id song = holiday.byName("song.mp3");
        QVERIFY(holiday.material.analysis.count(song));
        holiday.material.analysis[song].beats.beatsPerBar = 134217728;
        Settings s;
        s.music = song;
        s.seconds = 30;
        const Outcome o = run(*std::find_if(builtinRecipes().begin(), builtinRecipes().end(),
                                            [](const auto& r) { return r->id() == "music-cut"; })->get(),
                              holiday.material, s, 1);
        QVERIFY2(o.ok(), o.cannot.c_str());
    }

    void ideasMusicCutLongFootage() {
        // Cut to the music over footage a project says is ten million seconds long: each piece is looked for in at most
        // 2000 places, so the plan comes at once (it once looked every quarter second, forty million places a piece).
        using namespace montage::ideas;
        ideatest::Fixture holiday;
        QString err;
        QVERIFY2(ideatest::loadFixture("holiday", holiday, &err), qPrintable(err));
        for (MediaItem& m : holiday.project->media)
            if (m.kind == MediaKind::Video) m.duration = 1e7;
        Settings s;
        s.music = holiday.byName("song.mp3");
        s.seconds = 30;
        for (bool lively : {true, false}) {
            if (!lively)
                for (auto& [id, a] : holiday.material.analysis) a.liveliness.clear();
            QElapsedTimer t;
            t.start();
            const Outcome o = musicCutPlan(holiday.material, s, 3);
            const qint64 ms = t.elapsed();
            QVERIFY2(o.ok(), o.cannot.c_str());
            QVERIFY(o.plan.moments.size() >= 4);
            for (const proposal::Moment& mo : o.plan.moments) QVERIFY(mo.in >= 0 && mo.out <= 1e7 && mo.out > mo.in);
            QVERIFY2(ms < 3000, qPrintable(QStringLiteral("%1 ms").arg(ms)));
        }
    }

    void ideasHighlightsWithinMedia() {
        // Best moments' cuts moved off words stay within the media: a word transcribed as running past either end of a
        // ten-second clip does not take a moment's in before 0 or its out past 10 s.
        Project p = makeDefaultProject();
        MediaItem m;
        m.id = p.newId();
        m.name = "talk.mp4";
        m.kind = MediaKind::Video;
        m.duration = 10;
        m.hasVideo = m.hasAudio = true;
        auto tr = std::make_shared<Transcript>();
        TranscriptSegment seg;
        seg.start = -0.3;
        seg.end = 10.3;
        seg.words = {{-0.3, 0.2, "Hello"}, {9.7, 10.3, "there"}};
        seg.text = "Hello there";
        tr->segments.push_back(seg);
        m.transcript = tr;
        p.media.push_back(m);
        HighlightCurve c;
        c.media = m.id;
        c.duration = 10;
        c.score.assign(20, 1.0);
        HighlightOptions o;
        o.seconds = 30;
        const std::vector<HighlightMoment> picked = pickHighlights(p, {c}, o);
        QVERIFY(picked.size() >= 2);
        bool start = false, end = false;
        for (const HighlightMoment& h : picked) {
            QVERIFY2(h.in >= 0 && h.out <= 10 && h.out > h.in, qPrintable(QStringLiteral("%1 to %2").arg(h.in).arg(h.out)));
            start = start || h.in == 0;
            end = end || h.out == 10;
        }
        QVERIFY(start && end);
    }

    void ideasGeneratorCancelAndCopies() {
        // The generator stopped from another thread tries nothing more, and a plan made while it was being stopped does
        // not count; a copy that runs an ask and is taken back (adopt) gives the ideas running in place gives; and a
        // recipe whose plan the seed does not change is run once per settings in each call, not six times.
        using namespace montage::ideas;
        ideatest::Fixture holiday;
        QString err;
        QVERIFY2(ideatest::loadFixture("holiday", holiday, &err), qPrintable(err));
        std::atomic<bool> stop{true};
        Material stopped = holiday.material;
        stopped.cancel = &stop;
        IdeaGenerator g(ideatest::testRecipes(), 7);
        QVERIFY(!g.next(stopped));
        QCOMPARE(g.lastTries(), 0);
        struct StopsRecipe : ideatest::OrderShotRecipe {
            std::atomic<bool>* flag = nullptr;
            Outcome make(const Material& m, const Settings& s, uint64_t seed) const override {
                flag->store(true);
                return OrderShotRecipe::make(m, s, seed);
            }
        };
        std::atomic<bool> late{false};
        auto stops = std::make_shared<StopsRecipe>();
        stops->flag = &late;
        Material lateMaterial = holiday.material;
        lateMaterial.cancel = &late;
        IdeaGenerator g2({stops}, 7);
        QVERIFY(!g2.next(lateMaterial));
        QCOMPARE(g2.lastTries(), 1);

        // Run on copies and taken back: the same ideas as in place. Not taken back (stopped): the window's generator is
        // as it was, and its next copy gives the same idea again.
        IdeaGenerator inPlace(ideatest::testRecipes(), 13), window(ideatest::testRecipes(), 13);
        std::vector<std::string> a, b;
        for (int n = 0; n < 12; ++n) {
            const std::optional<Idea> x = inPlace.next(holiday.material);
            IdeaGenerator dropped(window);
            const std::optional<Idea> d = dropped.next(holiday.material);
            IdeaGenerator copy(window);
            const std::optional<Idea> y = copy.next(holiday.material);
            window.adopt(copy);
            QVERIFY(x && y && d);
            QCOMPARE(d->key, y->key);
            a.push_back(x->key);
            b.push_back(y->key);
        }
        QCOMPARE(a, b);
        QCOMPARE(window.lastTries(), inPlace.lastTries());

        struct Counting : Recipe {
            bool bySeed = true, can = false;
            mutable int made = 0;
            std::string id() const override { return bySeed ? "test-counted-seeded" : "test-counted-unseeded"; }
            std::string name() const override { return "Counted"; }
            Kind kind() const override { return Kind::Moments; }
            bool seeded() const override { return bySeed; }
            Choices choices(const Material&) const override { return {}; }
            Outcome make(const Material& m, const Settings&, uint64_t) const override {
                ++made;
                Outcome o;
                if (!can) o.cannot = "It cannot";
                else o.plan.moments = {{m.footage().front(), 0, 2}};
                return o;
            }
        };
        auto seededCannot = std::make_shared<Counting>();
        IdeaGenerator s1({seededCannot}, 3);
        QVERIFY(!s1.next(holiday.material));
        QCOMPARE(seededCannot->made, 6);
        auto unseededCannot = std::make_shared<Counting>();
        unseededCannot->bySeed = false;
        IdeaGenerator s2({unseededCannot}, 3);
        QVERIFY(!s2.next(holiday.material));
        QCOMPARE(unseededCannot->made, 1);
        QVERIFY(!s2.next(holiday.material));
        QCOMPARE(unseededCannot->made, 2);
        // One that can: offered once, then run once more in the next call (already offered, it has nothing new).
        auto unseededCan = std::make_shared<Counting>();
        unseededCan->bySeed = false;
        unseededCan->can = true;
        IdeaGenerator s3({unseededCan}, 3);
        QVERIFY(s3.next(holiday.material));
        QCOMPARE(unseededCan->made, 1);
        QVERIFY(!s3.next(holiday.material));
        QCOMPARE(unseededCan->made, 2);
    }

    void ideasPreferencesBounded() {
        // What the idea preferences remember of footage is bounded and names no file: two hundred files dismissed as the
        // wrong people and the wrong music leave at most 64 of each, as hashes, never a path, and so does one idea of a
        // hundred files dismissed as the wrong people; preferences an earlier version kept by path are read and hashed. The dismissed store keeps the newest 2000. A music setting that is
        // not a whole number from 1 names no media.
        using namespace montage::ideas;
        Project p = makeDefaultProject();
        IdeaPreferences prefs;
        Id last = 0;
        for (int i = 0; i < 200; ++i) {
            MediaItem m;
            m.id = p.newId();
            m.name = "clip-" + std::to_string(i) + ".mp4";
            m.path = "/home/someone/private-footage/" + m.name;
            m.kind = MediaKind::Video;
            m.duration = 10;
            p.media.push_back(m);
            Idea idea;
            idea.recipe = "test-order-shot";
            idea.kind = Kind::Moments;
            idea.settings.music = m.id;
            idea.plan.moments = {{m.id, 0, 4}};
            idea.seconds = 4;
            prefs.learnDismissed(idea, WrongPeople | WrongMusic, p);
            last = m.id;
        }
        const QJsonObject o = prefs.toJson();
        QVERIFY(o.value("people").toObject().size() <= 64 && !o.value("people").toObject().isEmpty());
        QVERIFY(o.value("music_files").toObject().size() <= 64 && !o.value("music_files").toObject().isEmpty());
        const QString text = QString::fromUtf8(QJsonDocument(o).toJson());
        QVERIFY(!text.contains("private-footage") && !text.contains("clip-"));
        for (const QString& k : o.value("people").toObject().keys()) QVERIFY2(k.startsWith("h:") && k.size() == 34, qPrintable(k));
        // The newest is remembered.
        QVERIFY(prefs.ideaWeight(p, proposal::EditPlan{.moments = {{last, 0, 4}}}) < 1);
        QVERIFY(prefs.musicWeight(p, last) < prefs.musicWeight(p, 0));
        QVERIFY(IdeaPreferences::fromJson(o) == prefs);
        // One idea of a hundred files, the wrong people: 64 of them kept, as they are read back.
        {
            IdeaPreferences wide;
            Idea crowd;
            crowd.recipe = "test-order-shot";
            crowd.kind = Kind::Moments;
            crowd.seconds = 400;
            for (size_t i = 0; i < 100; ++i) crowd.plan.moments.push_back({p.media[i].id, 0, 4});
            wide.learnDismissed(crowd, WrongPeople, p);
            QCOMPARE(wide.toJson().value("people").toObject().size(), 64);
            QVERIFY(IdeaPreferences::fromJson(wide.toJson()) == wide);
        }
        // Kept by path, as before: read as its hash, and it still names that file.
        const std::string oldPath = p.media.front().path;
        QJsonObject older{{"people", QJsonObject{{QString::fromStdString(oldPath), 3}}}};
        const IdeaPreferences read = IdeaPreferences::fromJson(older);
        const QJsonObject people = read.toJson().value("people").toObject();
        QCOMPARE(people.size(), 1);
        QVERIFY(people.keys().front().startsWith("h:"));
        QVERIFY(read.ideaWeight(p, proposal::EditPlan{.moments = {{p.media.front().id, 0, 4}}}) < 1);

        // The dismissed store: 2100 lines in the settings read as the newest 2000, and one more dismissed keeps 2000.
        QSettings settings(QSettings::defaultFormat(), QSettings::UserScope, "Montage", "Montage");
        const QVariant kept = settings.value("proposals/dismissed");
        QStringList lines;
        for (int i = 0; i < 2100; ++i)
            lines << QStringLiteral("{\"fingerprint\":\"fp-%1\",\"title\":\"Idea %1\",\"when\":\"2026-12-01T10:00:00Z\"}").arg(i);
        settings.setValue("proposals/dismissed", lines);
        settings.sync();
        QCOMPARE(proposal::dismissed().size(), size_t(2000));
        QVERIFY(proposal::isDismissed("fp-1999") && !proposal::isDismissed("fp-2000"));
        proposal::dismiss("fp-new", "New");
        const std::vector<proposal::Dismissed> after = proposal::dismissed();
        QCOMPARE(after.size(), size_t(2000));
        QCOMPARE(after.front().fingerprint, std::string("fp-new"));
        QVERIFY(!proposal::isDismissed("fp-1999"));
        settings.sync();
        QCOMPARE(settings.value("proposals/dismissed").toStringList().size(), 2000);
        if (kept.isValid()) settings.setValue("proposals/dismissed", kept);
        else settings.remove("proposals/dismissed");

        for (const auto& [value, id] : {std::pair{-1.0, Id(0)}, std::pair{2.5, Id(0)}, std::pair{1e30, Id(0)}, std::pair{0.0, Id(0)},
                                        std::pair{7.0, Id(7)}})
            QCOMPARE(settingsFromJson(QJsonObject{{"music", value}}).music, id);
    }

    void proposedEditShapeBounded() {
        // A plan's shape is at most four times as wide as it is tall or as tall as it is wide (100:1 once made a
        // sequence a hundred times as long the other way), and a moment's subject path has at most 2000 keys.
        ideatest::Fixture holiday;
        QString err;
        QVERIFY2(ideatest::loadFixture("holiday", holiday, &err), qPrintable(err));
        const Project& p = *holiday.project;
        proposal::EditPlan plan;
        plan.moments = {{holiday.byName("beach-01.mp4"), 0, 4}};
        for (const auto& [w, h, ok] : {std::tuple{100, 1, false}, std::tuple{1, 100, false}, std::tuple{5, 1, false}, std::tuple{4, 1, true},
                                       std::tuple{1, 4, true}, std::tuple{9, 16, true}, std::tuple{16, 9, true}, std::tuple{0, 0, true}}) {
            plan.shapeW = w;
            plan.shapeH = h;
            QVERIFY2(proposal::check(p, plan).empty() == ok, qPrintable(QStringLiteral("%1:%2").arg(w).arg(h)));
        }
        plan.shapeW = 9;
        plan.shapeH = 16;
        for (int i = 0; i < 2000; ++i) plan.moments[0].subject.push_back({i * 0.002, 0.5, 0.5});
        QVERIFY(proposal::check(p, plan).empty());
        plan.moments[0].subject.push_back({4, 0.5, 0.5});
        QVERIFY(!proposal::check(p, plan).empty());
        // Read from a script's JSON too.
        proposal::EditPlan read;
        QString why;
        const QJsonObject wide{{"moments", QJsonArray{QJsonObject{{"media", "beach-01.mp4"}, {"in", 0}, {"out", 4}}}}, {"shape", "100:1"}};
        QVERIFY(!proposal::planFromJson(wide, p, read, &why));
        QVERIFY2(why.contains("four times"), qPrintable(why));
        QJsonObject tall = wide;
        tall["shape"] = "9:16";
        QVERIFY2(proposal::planFromJson(tall, p, read, &why), qPrintable(why));
    }

    void surroundPositionLanes() {
        Fixture fx;
        Track& a = fx.a1();
        a.surround.x = -0.5, a.surround.y = std::sqrt(0.75), a.surround.width = 0.4, a.surround.object = true;
        QVERIFY(!surroundAnimated(a));
        QCOMPARE(trackSurroundAt(a, 50).x, -0.5);
        // Lanes move it: x across from left to right over frames 0-60, rising overhead; y and the rest stay the track's.
        a.surroundXAuto.addKey(0, -0.5);
        a.surroundXAuto.addKey(60, 0.5);
        a.surroundZAuto.addKey(0, 0);
        a.surroundZAuto.addKey(60, 2);  // held within 0..1
        QVERIFY(surroundAnimated(a));
        SurroundPan at = trackSurroundAt(a, 30);
        QVERIFY(std::fabs(at.x) < 1e-9 && std::fabs(at.y - std::sqrt(0.75)) < 1e-9 && at.width == 0.4 && at.object);
        QVERIFY(std::fabs(at.z - 1.0) < 1e-9);
        QCOMPARE(trackSurroundAt(a, 60).z, 1.0);
        QVERIFY(std::fabs(trackSurroundAt(a, 15.5).x - (-0.5 + 15.5 / 60)) < 1e-9);  // between frames
        // Off (and Write) do not read them.
        a.automation = int(AutomationMode::Off);
        QCOMPARE(trackSurroundAt(a, 30).x, -0.5);
        a.automation = int(AutomationMode::Touch);
        QCOMPARE(trackSurroundAt(a, 60).x, 0.5);
        // Saved with the project; closing a gap moves the keys after it with the clips.
        const std::string file = (QDir::tempPath() + "/montage-surround-lanes.montage").toStdString();
        QVERIFY(saveProject(fx.p, file));
        Project back;
        QVERIFY(loadProject(file, back));
        QFile::remove(QString::fromStdString(file));
        const Track& b = back.active()->audioTracks[0];
        QCOMPARE(b.surroundXAuto, a.surroundXAuto);
        QCOMPARE(b.surroundZAuto, a.surroundZAuto);
        QVERIFY(!b.surroundYAuto.animated());
        fx.put(V1, 0, 10);
        fx.put(V1, 40, 30);
        QVERIFY(edit::deleteGaps(fx.p, fx.s()).ok);
        QCOMPARE(fx.a1().surroundXAuto.keys.back().t, FrameTime(30));
        QCOMPARE(fx.a1().surroundXAuto.keys.front().t, FrameTime(0));
    }

    void audioDescriptionGaps() {
        // Speech 1-3 s, 6-7 s and 7.5-12 s in 15 s at 30 fps: gaps of two seconds or more, kept 0.3 s clear of the lines
        // (not of the range's ends).
        const std::vector<std::pair<double, double>> speech{{1, 3}, {6, 7}, {7.5, 12}};
        const std::vector<DescriptionGap> gaps = descriptionGaps(speech, 30, 0, 450);
        QCOMPARE(gaps.size(), size_t(2));
        QCOMPARE(gaps[0], (DescriptionGap{99, 171}));
        QCOMPARE(gaps[1], (DescriptionGap{369, 450}));
        QVERIFY(descriptionGaps(speech, 30, 0, 450, 3.0).empty());
        QCOMPARE(descriptionGaps({}, 30, 30, 90).size(), size_t(1));
        QCOMPARE(descriptionGaps({}, 30, 30, 90)[0], (DescriptionGap{30, 90}));
        QVERIFY(descriptionGaps(speech, 30, 120, 300).empty());  // only 4-10 s looked at: 4 s to 5.7 s is too short
        // Words, seconds at a describer's pace, and fit.
        QCOMPARE(descriptionWords("  A man   walks in. "), 4);
        QCOMPARE(descriptionSeconds("A man walks in."), 1.5);
        const std::string eight = "She opens the door and steps outside slowly";
        DescriptionFit f = descriptionFit(eight, 2.5);
        QVERIFY(f.fits && std::fabs(f.speed - 1.2) < 1e-9 && f.overWords == 2);
        f = descriptionFit(eight, 2.0);
        QVERIFY(!f.fits && std::fabs(f.speed - 1.5) < 1e-9 && f.overWords == 3);
        f = descriptionFit("Night.", 2.0);
        QVERIFY(f.fits && f.speed == 1.0 && f.overWords == 0);
        // The description track: hidden, made once; descriptions replace what they overlap, empty text removes.
        Fixture fx;
        Sequence& s = fx.s();
        QCOMPARE(findDescriptionTrack(s), -1);
        const int t = descriptionTrack(fx.p, s, "fr");
        QCOMPARE(descriptionTrack(fx.p, s), t);
        QVERIFY(!s.captionTracks[size_t(t)].visible);
        QCOMPARE(s.captionTracks[size_t(t)].language, std::string("fr"));
        QVERIFY(setDescription(fx.p, s, 99, 171, "Rain on the window."));
        QVERIFY(setDescription(fx.p, s, 369, 450, "She leaves."));
        QVERIFY(setDescription(fx.p, s, 120, 160, "Rain streaks the glass."));  // the first now ends where it begins
        auto& caps = s.captionTracks[size_t(t)].captions;
        QCOMPARE(caps.size(), size_t(3));
        QVERIFY(caps[0].start == 99 && caps[0].end == 120 && caps[0].text == "Rain on the window.");
        QVERIFY(caps[1].start == 120 && caps[1].end == 160 && caps[1].text == "Rain streaks the glass.");
        QVERIFY(setDescription(fx.p, s, 110, 125, "Rain."));  // inside the first: it is cut short, the second replaced
        QCOMPARE(caps.size(), size_t(3));
        QVERIFY(caps[0].end == 110 && caps[1].start == 110 && caps[1].end == 125 && caps[2].start == 369);
        QVERIFY(!setDescription(fx.p, s, 200, 200, "No room."));
        QVERIFY(setDescription(fx.p, s, 115, 0, ""));  // the one there goes
        QCOMPARE(caps.size(), size_t(2));
        QVERIFY(!setDescription(fx.p, s, 10, 0, ""));
        QVERIFY(!hasDescriptionClips(s));
        const Id clip = fx.put(A1, 0, 30);
        edit::clipById(s, clip)->role = kDescriptionRole;
        QVERIFY(hasDescriptionClips(s));
    }

    void adrCueList() {
        Fixture fx;
        Sequence& s = fx.s();  // 30 fps
        // Cues from captions: a speaker label before the text is the character; a time is not a name.
        CaptionTrack ct;
        ct.id = fx.p.newId();
        auto cap = [](FrameTime a, FrameTime b, const char* t) {
            Caption c;
            c.start = a, c.end = b, c.text = t;
            return c;
        };
        ct.captions = {cap(30, 90, "ANNA: Where were you?"), cap(100, 160, "[Ben] Out.\nJust out."), cap(170, 200, "10:30 already?"),
                       cap(300, 360, "- Dr. Hale: Sit down.")};
        s.captionTracks.push_back(ct);
        std::vector<AdrCue> fromCaps = adrCuesFromCaptions(s, -1, 0, 250);
        QCOMPARE(fromCaps.size(), size_t(3));
        QCOMPARE(fromCaps[0].character, std::string("ANNA"));
        QCOMPARE(fromCaps[0].line, std::string("Where were you?"));
        QCOMPARE(fromCaps[1].character, std::string("Ben"));
        QCOMPARE(fromCaps[1].line, std::string("Out. Just out."));
        QVERIFY(fromCaps[2].character.empty());
        QCOMPARE(fromCaps[2].line, std::string("10:30 already?"));
        QCOMPARE(fromCaps[1].start, FrameTime(100));
        QCOMPARE(fromCaps[1].end, FrameTime(160));
        // Added in time order with cue numbers from the characters' initials.
        std::vector<Id> ids = addAdrCues(fx.p, s, fromCaps);
        QCOMPARE(ids.size(), size_t(3));
        const std::vector<AdrCue> late = adrCuesFromCaptions(s, 0, 250);
        QCOMPARE(late.size(), size_t(1));
        QCOMPARE(late[0].character, std::string("Dr. Hale"));
        addAdrCues(fx.p, s, late);
        QStringList names;
        for (const AdrCue& q : s.adrCues) names << QString::fromStdString(q.name);
        QCOMPARE(names.join(","), QString("A101,B101,ADR101,DH101"));
        QCOMPARE(nextAdrCueName(s, "Anna"), std::string("A102"));
        QCOMPARE(nextAdrCueName(s, ""), std::string("ADR102"));
        QVERIFY(findAdrCue(s, ids[1]) && findAdrCue(s, ids[1])->name == "B101");
        // Range markers make cues (the name is why, the comment the line); point markers do not.
        s.markers = {Marker{400, 45, "Plane overhead", "I said no.", 3, false}, Marker{500, 0, "Note", "", 0, false}};
        const std::vector<AdrCue> fromMarkers = adrCuesFromMarkers(s);
        QCOMPARE(fromMarkers.size(), size_t(1));
        QCOMPARE(fromMarkers[0].note, std::string("Plane overhead"));
        QCOMPARE(fromMarkers[0].line, std::string("I said no."));
        QCOMPARE(fromMarkers[0].end, FrameTime(445));
        QVERIFY(adrCuesFromMarkers(s, 0, -1, 5).empty());  // another label
        addAdrCues(fx.p, s, fromMarkers);
        QCOMPARE(s.adrCues.back().name, std::string("ADR102"));
        // No length, no cue.
        AdrCue empty;
        empty.start = empty.end = 10;
        QVERIFY(addAdrCues(fx.p, s, {empty}).empty());
        QCOMPARE(s.adrCues.size(), size_t(5));

        // The cue sheet, and back.
        const std::string csv = adrCueSheetCsv(s);
        QVERIFY(csv.rfind("Cue,Character,Start,End,Duration,Line,Note,Status,Takes\n", 0) == 0);
        QVERIFY(csv.find("B101,Ben,00:00:03:10,00:00:05:10,00:00:02:00,Out. Just out.,,To Record,0\n") != std::string::npos);
        std::vector<AdrCue> back;
        std::string err;
        QVERIFY2(parseAdrCueSheet(csv, s, back, &err), err.c_str());
        QCOMPARE(back.size(), s.adrCues.size());
        for (size_t i = 0; i < back.size(); ++i) {
            QCOMPARE(back[i].name, s.adrCues[i].name);
            QCOMPARE(back[i].start, s.adrCues[i].start);
            QCOMPARE(back[i].end, s.adrCues[i].end);
            QCOMPARE(back[i].character, s.adrCues[i].character);
            QCOMPARE(back[i].line, s.adrCues[i].line);
            QCOMPARE(back[i].note, s.adrCues[i].note);
        }
        // A stage's sheet: tab separated, its own column names, on a timeline from 01:00:00:00; a quoted line may run
        // over two lines. A cue named like one already there updates it.
        const std::string stage =
            "Cue #\tRole\tTC In\tTC Out\tDialogue\tReason\tStatus\n"
            "A101\tAnna\t01:00:01:15\t01:00:03:15\tWhere were you?\tperformance\tApproved\n"
            "X1\t\t01:00:20:00\t\t\"Two\nlines\"\t\tomit\n"
            "bad\t\tnot a time\t\t\t\t\n";
        QVERIFY2(parseAdrCueSheet(stage, s, back, &err), err.c_str());
        QCOMPARE(back.size(), size_t(2));
        QCOMPARE(back[0].start, FrameTime(45));
        QCOMPARE(back[0].end, FrameTime(105));
        QCOMPARE(back[0].status, int(kAdrApproved));
        QCOMPARE(back[0].note, std::string("performance"));
        QCOMPARE(back[1].start, FrameTime(600));
        QCOMPARE(back[1].end, FrameTime(660));  // no end: two seconds
        QCOMPARE(back[1].line, std::string("Two lines"));
        QCOMPARE(back[1].status, int(kAdrOmitted));
        const Id annaId = s.adrCues[0].id;
        const std::vector<Id> merged = addAdrCues(fx.p, s, back);
        QCOMPARE(merged.size(), size_t(2));
        QCOMPARE(merged[0], annaId);
        QCOMPARE(s.adrCues.size(), size_t(6));
        const AdrCue* anna = findAdrCue(s, annaId);
        QVERIFY(anna->start == 45 && anna->end == 105 && anna->status == kAdrApproved && anna->character == "Anna");
        QVERIFY(!parseAdrCueSheet("Cue,Line\nA1,Hello\n", s, back, &err));
        QVERIFY(!parseAdrCueSheet("", s, back, &err));
        QCOMPARE(adrStatusFromName("RECORDED"), int(kAdrRecorded));
        QCOMPARE(adrStatusName(kAdrOmitted), std::string("Omitted"));

        // A cycle: four seconds of pre-roll, beeps a second apart with the line where the fourth would be, the streamer
        // crossing in the two seconds before it, the punch on its first two frames.
        AdrCue hale = *std::find_if(s.adrCues.begin(), s.adrCues.end(), [](const AdrCue& q) { return q.name == "DH101"; });
        AdrCycle cy = adrCycle(s, hale);
        QVERIFY(cy.valid());
        QCOMPARE(cy.playFrom, FrameTime(180));
        QCOMPARE(cy.playTo, FrameTime(390));
        QCOMPARE(cy.beeps, (std::vector<FrameTime>{210, 240, 270}));
        QCOMPARE(cy.streamerFrom, FrameTime(240));
        QCOMPARE(cy.streamerTo, FrameTime(300));
        QCOMPARE(adrStreamerPosition(cy, 239), -1.0);
        QCOMPARE(adrStreamerPosition(cy, 270), 0.5);
        QCOMPARE(adrStreamerPosition(cy, 300), 1.0);
        QCOMPARE(adrStreamerPosition(cy, 301), -1.0);
        QVERIFY(adrPunch(cy, 300) && adrPunch(cy, 301) && !adrPunch(cy, 302) && !adrPunch(cy, 299));
        // Too little pre-roll asked for the beeps: they still fit. Near the start, the beeps before frame 0 are left out.
        AdrSettings shortPre;
        shortPre.preRoll = 1;
        shortPre.streamer = 0;
        cy = adrCycle(s, hale, shortPre);
        QCOMPARE(cy.playFrom, FrameTime(300 - 105));
        QVERIFY(cy.streamerFrom < 0 && adrStreamerPosition(cy, 290) < 0);
        AdrCue early;
        early.start = 40, early.end = 60;
        cy = adrCycle(s, early);
        QCOMPARE(cy.playFrom, FrameTime(0));
        QCOMPARE(cy.beeps, std::vector<FrameTime>{10});
        QCOMPARE(cy.streamerFrom, FrameTime(0));
        AdrSettings two;
        two.beeps = 2;
        QCOMPARE(adrCycle(s, hale, two).beeps, (std::vector<FrameTime>{240, 270}));

        // The beeps: 1 kHz at a quarter, 40 ms (longer than a frame at 30 fps), the same however the sound is cut up.
        cy = adrCycle(s, hale);
        const int64_t beep = 210 * 48000 / 30;  // 336000
        std::vector<float> whole(size_t(4000) * 2, 0.0f);
        addAdrBeeps(cy, 30, 48000, beep - 1000, whole.data(), 4000, 2);
        float before = 0, during = 0, after = 0;
        for (int i = 0; i < 4000; ++i) {
            const float v = std::fabs(whole[size_t(i) * 2]);
            QCOMPARE(whole[size_t(i) * 2], whole[size_t(i) * 2 + 1]);
            if (i < 1000) before = std::max(before, v);
            else if (i < 1000 + 1920) during = std::max(during, v);
            else after = std::max(after, v);
        }
        QCOMPARE(before, 0.0f);
        QVERIFY(during > 0.24f && during <= 0.25f);
        QCOMPARE(after, 0.0f);
        std::vector<float> parts(size_t(4000) * 2, 0.0f);
        addAdrBeeps(cy, 30, 48000, beep - 1000, parts.data(), 1500, 2);
        addAdrBeeps(cy, 30, 48000, beep + 500, parts.data() + 3000, 2500, 2);
        QCOMPARE(parts, whole);

        // Takes: the first lands over the line on the ADR track, in sync; the next joins it as the pick.
        auto audio = [&](const char* name, double seconds) {
            MediaItem m;
            m.id = fx.p.newId();
            m.kind = MediaKind::Audio;
            m.name = name;
            m.path = std::string("/nonexistent/") + name;
            m.duration = seconds;
            m.hasAudio = true;
            fx.p.media.push_back(m);
            return m.id;
        };
        const Id take1 = audio("DH101 1.wav", 7), take2 = audio("DH101 2.wav", 7), stub = audio("short.wav", 1);
        const Id haleId = hale.id;
        QVERIFY(edit::addAdrTake(fx.p, s, haleId, take1, 180, -1).ok);
        const int adr = edit::adrTrack(fx.p, s);
        QCOMPARE(s.audioTracks[size_t(adr)].name, std::string("ADR"));
        QCOMPARE(edit::adrTrack(fx.p, s), adr);  // the same track, not another
        const AdrCue* q = findAdrCue(s, haleId);
        QVERIFY(q->clip);
        QCOMPARE(q->status, int(kAdrRecorded));
        const Clip* c = edit::clipById(s, q->clip);
        QVERIFY(c && c->start == 300 && c->duration == 60 && c->mediaId == take1 && c->role == "Dialogue");
        QCOMPARE(c->sourceIn, 120.0);
        QCOMPARE(edit::locate(s, q->clip)->track, (TrackRef{TrackKind::Audio, adr}));
        QCOMPARE(adrTakeCount(s, *q), 1);
        QVERIFY(edit::addAdrTake(fx.p, s, haleId, take2, 190, -1).ok);
        c = edit::clipById(s, q->clip);
        QCOMPARE(c->takes.size(), size_t(2));
        QCOMPARE(c->take, 1);
        QCOMPARE(c->mediaId, take2);
        QCOMPARE(c->sourceIn, 110.0);
        QCOMPARE(c->start, FrameTime(300));
        QCOMPARE(adrTakeCount(s, *q), 2);
        QVERIFY(edit::cycleTake(fx.p, s, q->clip, 1).ok);
        c = edit::clipById(s, q->clip);
        QVERIFY(c->mediaId == take1 && c->sourceIn == 120.0);
        QVERIFY(adrCueSheetCsv(s).find(",Sit down.,,Recorded,2\n") != std::string::npos);
        // An approved cue stays approved; a take that ended before the line is refused.
        AdrCue* ben = findAdrCue(s, ids[1]);
        ben->status = kAdrApproved;
        QVERIFY(!edit::addAdrTake(fx.p, s, ids[1], stub, 0, -1).ok);  // one second from 0: over before 100
        QVERIFY(edit::addAdrTake(fx.p, s, ids[1], take1, 0, -1).ok);
        QCOMPARE(findAdrCue(s, ids[1])->status, int(kAdrApproved));
        // Recording that began after the line started: the clip begins with the take.
        const Id lateCue = s.adrCues.back().id;  // X1, 600..660
        QVERIFY(edit::addAdrTake(fx.p, s, lateCue, take1, 610, -1).ok);
        c = edit::clipById(s, findAdrCue(s, lateCue)->clip);
        QVERIFY(c->start == 610 && c->duration == 50 && c->sourceIn == 0);
        QVERIFY(!edit::addAdrTake(fx.p, s, 999999, take1, 0, -1).ok);
        QVERIFY(!edit::addAdrTake(fx.p, s, haleId, fx.p.newId(), 0, -1).ok);
        // A cue whose clip was deleted starts again with a new clip.
        const Id old = findAdrCue(s, lateCue)->clip;
        QVERIFY(edit::removeClips(fx.p, s, {old}, false).ok);
        QCOMPARE(adrTakeCount(s, *findAdrCue(s, lateCue)), 0);
        QVERIFY(edit::addAdrTake(fx.p, s, lateCue, take2, 600, -1).ok);
        QVERIFY(findAdrCue(s, lateCue)->clip && findAdrCue(s, lateCue)->clip != old);

        // Saved with the project (ids counted), copied with fresh ids and the copies' clips.
        const std::string file = (QDir::tempPath() + "/montage-adr.montage").toStdString();
        QVERIFY(saveProject(fx.p, file));
        Project loaded;
        QVERIFY(loadProject(file, loaded));
        QFile::remove(QString::fromStdString(file));
        QCOMPARE(loaded.active()->adrCues, s.adrCues);
        for (const AdrCue& k : s.adrCues) QVERIFY(loaded.nextId > k.id);
        std::map<Id, Id> clipIds;
        const Id copy = edit::duplicateSequence(fx.p, s.id, "Copy", &clipIds);
        const Sequence& dup = *fx.p.findSequence(copy);
        const Sequence& orig = *fx.p.active();
        QCOMPARE(dup.adrCues.size(), orig.adrCues.size());
        for (size_t i = 0; i < dup.adrCues.size(); ++i) {
            QVERIFY(dup.adrCues[i].id != orig.adrCues[i].id);
            QCOMPARE(dup.adrCues[i].name, orig.adrCues[i].name);
            QCOMPARE(dup.adrCues[i].clip, orig.adrCues[i].clip ? clipIds[orig.adrCues[i].clip] : Id(0));
        }
        QVERIFY(removeAdrCue(fx.s(), annaId));
        QVERIFY(!removeAdrCue(fx.s(), annaId));
    }

    void adrReviewFixes() {
        Fixture fx;
        Sequence& s = fx.s();  // 30 fps
        // Sheets (and marker lists) from a 01:00:00:00 timeline at 23.976 come in where their timecodes say.
        Sequence film = makeSequence(fx.p, "Film", 1920, 1080, Rational{24000, 1001});
        std::vector<AdrCue> got;
        QVERIFY(parseAdrCueSheet("Cue,Start,End\nA1,01:00:01:00,01:00:02:00\n", film, got));
        QVERIFY(got.size() == 1 && got[0].start == 24 && got[0].end == 48);
        std::vector<Marker> marks;
        QVERIFY(parseMarkerList("Marker Name,In\nM,01:00:01:00\n", film, marks));
        QCOMPARE(marks.at(0).t, FrameTime(24));
        // A quote inside a field is text: the rows after it are still read.
        QVERIFY(parseAdrCueSheet("Cue\tStart\tLine\nX1\t00:00:01:00\tHe's 6'2\" tall\nX2\t00:00:03:00\tNext\n", s, got));
        QCOMPARE(got.size(), size_t(2));
        QCOMPARE(got[0].line, std::string("He's 6'2\" tall"));
        // A cue numbered in the sheet keeps its number even after a blank one for the same character.
        AdrCue blank, named;
        blank.character = named.character = "Anna";
        blank.start = 10, blank.end = 40;
        named.name = "A101", named.start = 600, named.end = 640;
        addAdrCues(fx.p, s, {blank, named});
        QCOMPARE(s.adrCues.size(), size_t(2));
        QCOMPARE(s.adrCues[0].name, std::string("A102"));
        QCOMPARE(s.adrCues[1].name, std::string("A101"));
        s.adrCues.clear();

        auto audio = [&](const char* name, double seconds, bool picture = false) {
            MediaItem m;
            m.id = fx.p.newId();
            m.kind = picture ? MediaKind::Video : MediaKind::Audio;
            m.name = name;
            m.path = std::string("/nonexistent/") + name;
            m.duration = seconds;
            m.hasAudio = true;
            m.hasVideo = picture;
            m.width = picture ? 1920 : 0, m.height = picture ? 1080 : 0;
            fx.p.media.push_back(m);
            return m.id;
        };
        AdrCue a, b;
        a.name = "A1", a.start = 120, a.end = 150;
        b.name = "B1", b.start = 100, b.end = 200;
        const std::vector<Id> ids = addAdrCues(fx.p, s, {a, b});
        const Id cueA = ids[1], cueB = ids[0];  // added in time order: B1 first
        QCOMPARE(findAdrCue(s, cueA)->name, std::string("A1"));
        // Overlapping lines: B's first take goes to a second ADR track instead of cutting A's out.
        QVERIFY(edit::addAdrTake(fx.p, s, cueA, audio("a.wav", 10), 60, -1).ok);
        QVERIFY(edit::addAdrTake(fx.p, s, cueB, audio("b.wav", 10), 60, -1).ok);
        const Clip* ca = edit::clipById(s, findAdrCue(s, cueA)->clip);
        const Clip* cb = edit::clipById(s, findAdrCue(s, cueB)->clip);
        QVERIFY(ca && cb && ca->start == 120 && ca->duration == 30 && cb->start == 100 && cb->duration == 100);
        QCOMPARE(s.audioTracks[size_t(edit::locate(s, ca->id)->track.index)].name, std::string("ADR"));
        QCOMPARE(s.audioTracks[size_t(edit::locate(s, cb->id)->track.index)].name, std::string("ADR 2"));
        // A track asked for that is taken there falls back to a free ADR track.
        AdrCue c;
        c.name = "C1", c.start = 130, c.end = 140;
        const Id cueC = addAdrCues(fx.p, s, {c}).front();
        QVERIFY(edit::addAdrTake(fx.p, s, cueC, audio("c.wav", 10), 60, edit::locate(s, ca->id)->track.index).ok);
        QCOMPARE(s.audioTracks[size_t(edit::locate(s, findAdrCue(s, cueC)->clip)->track.index)].name, std::string("ADR 3"));
        QVERIFY(edit::clipById(s, findAdrCue(s, cueA)->clip));
        // A later take that ends before the clip starts is refused (a take stopped in the pre-roll).
        QVERIFY(!edit::addAdrTake(fx.p, s, cueA, audio("short.wav", 1), 60, -1).ok);
        QCOMPARE(edit::clipById(s, findAdrCue(s, cueA)->clip)->takes.size(), size_t(0));
        // A first take stopped mid-line gives a short clip; a later full take grows it to the line.
        AdrCue d;
        d.name = "D1", d.start = 300, d.end = 360;
        const Id cueD = addAdrCues(fx.p, s, {d}).front();
        QVERIFY(edit::addAdrTake(fx.p, s, cueD, audio("d1.wav", 4.5), 180, -1).ok);  // 135 frames: to 315
        QCOMPARE(edit::clipById(s, findAdrCue(s, cueD)->clip)->duration, FrameTime(15));
        QVERIFY(edit::addAdrTake(fx.p, s, cueD, audio("d2.wav", 7), 180, -1).ok);
        QCOMPARE(edit::clipById(s, findAdrCue(s, cueD)->clip)->duration, FrameTime(60));
        // A take with picture leaves the video tracks alone.
        AdrCue e;
        e.name = "E1", e.start = 500, e.end = 530;
        const Id cueE = addAdrCues(fx.p, s, {e}).front();
        QVERIFY(edit::addAdrTake(fx.p, s, cueE, audio("e.mov", 30, true), 480, -1).ok);
        QVERIFY(s.videoTracks[0].clips.empty());
        QCOMPARE(edit::locate(s, findAdrCue(s, cueE)->clip)->track.kind, TrackKind::Audio);

        // Cues follow what is taken out of the timeline: after it they move back, across it they keep the rest.
        Sequence r = s;
        rippleAdrCues(r, 110, 130);
        const AdrCue* rb = nullptr;
        for (const AdrCue& q : r.adrCues)
            if (q.name == "B1") rb = &q;
        QVERIFY(rb && rb->start == 100 && rb->end == 180);
        QCOMPARE(std::find_if(r.adrCues.begin(), r.adrCues.end(), [](const AdrCue& q) { return q.name == "D1"; })->start, FrameTime(280));
        rippleAdrCues(r, 0, 1000);
        QVERIFY(r.adrCues.empty());
        // Closing a gap moves them too.
        Sequence gaps = makeSequence(fx.p, "Gaps", 1920, 1080, Rational{30, 1});
        Clip k1 = makeClip(fx.p, *fx.p.findMedia(fx.media), TrackKind::Video, gaps);
        k1.start = 0, k1.duration = 30;
        QVERIFY(overwrite(fx.p, gaps, V1, k1).ok);
        Clip k2 = k1;
        k2.start = 90;
        QVERIFY(overwrite(fx.p, gaps, V1, k2).ok);
        AdrCue g;
        g.name = "G1", g.start = 95, g.end = 110;
        addAdrCues(fx.p, gaps, {g});
        QVERIFY(edit::deleteGaps(fx.p, gaps).ok);
        QVERIFY(gaps.adrCues[0].start == 35 && gaps.adrCues[0].end == 50);
    }

    void immersivePanning() {
        // The layouts: BS.2051's speakers in FFmpeg's channel order.
        QCOMPARE(layoutChannels("5.1.2"), 8);
        QCOMPARE(layoutChannels("5.1.4"), 10);
        QCOMPARE(layoutChannels("7.1.2"), 10);
        QCOMPARE(layoutChannels("7.1.4"), 12);
        QVERIFY(immersiveLayout("7.1.4") && immersiveLayout("5.1.2") && !immersiveLayout("7.1") && !immersiveLayout("stereo"));
        QCOMPARE(earLevelLayout("7.1.4"), std::string("7.1"));
        QCOMPARE(earLevelLayout("5.1.2"), std::string("5.1"));
        QCOMPARE(earLevelLayout("5.1"), std::string("5.1"));
        const auto& sp = layoutSpeakers("7.1.4");
        QCOMPARE(std::string(sp[8].label), std::string("U+045"));
        QCOMPARE(std::string(sp[4].label), std::string("M+135"));
        QVERIFY(sp[8].elevation > 0 && sp[8].angle == -45 && sp[0].elevation == 0);
        QCOMPARE(std::string(layoutSpeakers("7.1.2")[8].label), std::string("U+090"));
        auto power = [](const std::vector<float>& g) {
            double p = 0;
            for (float v : g) p += double(v) * v;
            return p;
        };
        for (const char* layout : {"5.1.2", "5.1.4", "7.1.2", "7.1.4"}) {
            const auto& spk = layoutSpeakers(layout);
            for (size_t i = 0; i < spk.size(); ++i) {
                if (spk[i].lfe) continue;
                // At a speaker's angle and height (at the ear, or overhead): that speaker alone.
                const auto g = panGains(layout, spk[i].angle, 1, spk[i].elevation > 0 ? 1.0 : 0.0);
                for (size_t j = 0; j < g.size(); ++j) QVERIFY2(std::fabs(g[j] - (i == j ? 1.0f : 0.0f)) < 1e-6, layout);
            }
            // Anywhere, at any distance and height: constant power, nothing to the LFE.
            for (double a = -180; a <= 180; a += 15)
                for (double d : {0.0, 0.5, 1.0})
                    for (double h : {0.0, 0.3, 1.0}) QVERIFY(std::fabs(power(panGains(layout, a, d, h)) - 1) < 1e-5);
        }
        // Half way up: the power shared equally between the ear-level ring and the overhead one.
        const auto half = panGains("7.1.4", -45, 1, 0.5);
        double ear = 0, top = 0;
        for (size_t j = 0; j < sp.size(); ++j) (sp[j].elevation > 0 ? top : ear) += double(half[j]) * half[j];
        QVERIFY(std::fabs(ear - 0.5) < 1e-6 && std::fabs(top - 0.5) < 1e-6);
        // Layouts without overhead speakers keep everything at the ear.
        QCOMPARE(panGains("5.1", 20, 1, 1), panGains("5.1", 20, 1, 0));
        QCOMPARE(panGains("stereo", 10, 1, 1), panGains("stereo", 10, 1, 0));
        // A panner's height lifts its sound; the fold-down puts the overhead speakers into their side at -3 dB.
        SurroundPan up;
        up.x = M_SQRT1_2, up.y = M_SQRT1_2, up.width = 0, up.z = 1;  // 45 degrees right at the speakers, overhead
        const SurroundGains g = surroundGains("7.1.4", up);
        QVERIFY(std::fabs(g.left[9] - M_SQRT1_2) < 1e-5 && std::fabs(g.right[9] - M_SQRT1_2) < 1e-5);
        float frame[12] = {};
        frame[8] = 1;  // Ltf
        float lr[2];
        downmixToStereo("7.1.4", frame, 1, lr);
        QVERIFY(std::fabs(lr[0] - 0.7071f) < 1e-4 && lr[1] == 0);
        // Height and the object flag are saved.
        Fixture fx;
        fx.s().audioLayout = "7.1.4";
        fx.s().audioTracks[0].surround.z = 0.75;
        fx.s().audioTracks[0].surround.object = true;
        Project back;
        QVERIFY(projectFromJson(projectToJson(fx.p), back));
        QCOMPARE(back.active()->audioLayout, std::string("7.1.4"));
        QCOMPARE(back.active()->audioTracks[0].surround, fx.s().audioTracks[0].surround);
        QCOMPARE(std::find(audioLayouts().begin(), audioLayouts().end(), std::string("7.1.2")) != audioLayouts().end(), true);
    }

    void surroundPanning() {
        QCOMPARE(layoutChannels("stereo"), 2);
        QCOMPARE(layoutChannels("5.1"), 6);
        QCOMPARE(layoutChannels("7.1"), 8);
        QCOMPARE(layoutChannels("quad"), 2);  // unknown: stereo
        auto power = [](const std::vector<float>& g) {
            double p = 0;
            for (float v : g) p += double(v) * v;
            return p;
        };
        for (const char* layout : {"stereo", "5.1", "7.1"}) {
            const auto& sp = layoutSpeakers(layout);
            // A sound at a speaker's angle comes out of that speaker alone.
            for (size_t i = 0; i < sp.size(); ++i) {
                if (sp[i].lfe) continue;
                const auto g = panGains(layout, sp[i].angle, 1);
                for (size_t j = 0; j < g.size(); ++j) QVERIFY2(std::fabs(g[j] - (i == j ? 1.0f : 0.0f)) < 1e-6, layout);
            }
            // Anywhere, at any distance: constant power, and nothing to the LFE.
            for (double a = -180; a <= 180; a += 7.5)
                for (double d : {0.0, 0.3, 1.0}) {
                    const auto g = panGains(layout, a, d);
                    QVERIFY(std::fabs(power(g) - 1) < 1e-5);
                    for (size_t j = 0; j < g.size(); ++j)
                        if (sp[j].lfe) QCOMPARE(g[j], 0.0f);
                }
        }
        // 5.1: L R C LFE Ls Rs. The default panner puts a stereo track on L and R, as in stereo.
        SurroundPan p;
        auto g = surroundGains("5.1", p);
        QVERIFY(std::fabs(g.left[0] - 1) < 1e-6 && std::fabs(g.right[1] - 1) < 1e-6 && g.lfe == 0);
        // Narrowed to a point: the centre, each channel at -3 dB (the same sound in both stays as loud).
        p.width = 0;
        g = surroundGains("5.1", p);
        QVERIFY(std::fabs(g.left[2] - M_SQRT1_2) < 1e-6 && std::fabs(g.right[2] - M_SQRT1_2) < 1e-6);
        // Hard right (90 degrees): between R (30) and Rs (110), three quarters of the way to Rs.
        p.x = 1, p.y = 0;
        g = surroundGains("5.1", p);
        QVERIFY(std::fabs(g.left[1] - M_SQRT1_2 * std::cos(0.75 * M_PI / 2)) < 1e-5 && std::fabs(g.left[5] - M_SQRT1_2 * std::sin(0.75 * M_PI / 2)) < 1e-5);
        // The middle of the room: evenly over the five main speakers.
        p.x = 0, p.y = 0;
        g = surroundGains("5.1", p);
        for (int c : {0, 1, 2, 4, 5}) QVERIFY(std::fabs(g.left[size_t(c)] - M_SQRT1_2 / std::sqrt(5.0)) < 1e-5);
        p.lfeDb = -6;
        QVERIFY(std::fabs(surroundGains("5.1", p).lfe - std::pow(10.0, -6.0 / 20)) < 1e-6);
        // The fold-down: centre and surrounds at -3 dB into their side, no LFE.
        const float frame[6] = {0.1f, 0.2f, 0.4f, 0.9f, 0.3f, 0.5f};
        float lr[2];
        downmixToStereo("5.1", frame, 1, lr);
        QVERIFY(std::fabs(lr[0] - (0.1f + 0.7071f * 0.4f + 0.7071f * 0.3f)) < 1e-6);
        QVERIFY(std::fabs(lr[1] - (0.2f + 0.7071f * 0.4f + 0.7071f * 0.5f)) < 1e-6);
        // Saved with the sequence and its tracks and buses.
        Fixture fx;
        fx.s().audioLayout = "7.1";
        fx.s().audioTracks[0].surround = {0.5, -0.5, 0.25, -9};
        Bus b;
        b.id = fx.p.newId();
        b.surround.x = -1;
        fx.s().buses.push_back(b);
        Project back;
        QVERIFY(projectFromJson(projectToJson(fx.p), back));
        QCOMPARE(back.active()->audioLayout, std::string("7.1"));
        QCOMPARE(back.active()->audioTracks[0].surround, fx.s().audioTracks[0].surround);
        QCOMPARE(back.active()->buses[0].surround.x, -1.0);
        QCOMPARE(back.active()->audioTracks[1].surround, SurroundPan{});
    }

    void bezierKeyframes() {
        // Automatic handles on two keys are flat at the ends: an S-curve through the middle.
        Param p;
        p.addKey(0, 0, Interp::Bezier);
        p.addKey(30, 100);
        QVERIFY(std::fabs(p.at(15) - 50) < 1e-6);
        QVERIFY(p.at(5) < 100.0 * 5 / 30 - 5);
        QVERIFY(p.at(25) > 100.0 * 25 / 30 + 5);
        for (FrameTime t = 1; t < 30; ++t) QVERIFY(p.at(t) > p.at(t - 1));  // no overshoot, always rising
        // Handles along the straight line give the straight line.
        p.keys[0].outDt = 10, p.keys[0].outDv = 100.0 / 3;
        p.keys[1].inDt = -10, p.keys[1].inDv = -100.0 / 3;
        for (FrameTime t : {3, 7, 18, 29}) QVERIFY(std::fabs(p.at(t) - 100.0 * double(t) / 30) < 1e-6);
        // Handles reaching past the segment are held inside it (the curve stays a function of time).
        p.keys[0].outDt = 500, p.keys[0].outDv = 0;
        QVERIFY(p.at(29) <= 100 + 1e-9 && p.at(1) >= 0);
        // Three keys in a row: the middle one is passed straight through; at a peak it is flat.
        Param line;
        for (FrameTime t : {0, 10, 20}) line.addKey(t, double(t), Interp::Bezier);
        QVERIFY(std::fabs((line.at(11) - line.at(9)) / 2 - 1) < 0.1);          // about the line's slope at the middle key
        QVERIFY(std::fabs(line.at(5) + line.at(15) - 20) < 1e-6);             // and the curve symmetric about it
        Param peak;
        peak.addKey(0, 0, Interp::Bezier);
        peak.addKey(10, 10, Interp::Bezier);
        peak.addKey(20, 0);
        QCOMPARE(peak.at(10), 10.0);
        QVERIFY(peak.at(9) < 10 && peak.at(9) > 9.5 && std::fabs(peak.at(9) - peak.at(11)) < 1e-9);

        // Ease In on the end of a straight move: it leaves as before and arrives slowly.
        Param move;
        move.addKey(0, 0);
        move.addKey(30, 90);
        QVERIFY(easeKey(move, 30, true, false));
        QCOMPARE(move.keys[0].interp, Interp::Bezier);
        QVERIFY(std::fabs(move.at(1) - 3) < 0.6);    // the straight start (3 a frame)
        QVERIFY(90 - move.at(29) < 1.0);             // flat at the end
        QVERIFY(!easeKey(move, 12, true, true));     // no key there
        // Ease Out of the first key of a smooth move: both ends flat now.
        Param smooth;
        smooth.addKey(0, 0, Interp::Smooth);
        smooth.addKey(30, 90);
        QVERIFY(easeKey(smooth, 0, false, true));
        QVERIFY(std::fabs(smooth.at(15) - 45) < 1e-6);
        QVERIFY(smooth.at(1) < 1.0 && 90 - smooth.at(29) < 1.0);

        // Dragging a handle: linked, the other side takes the same slope (keeping its length).
        Param three;
        for (FrameTime t : {0, 15, 30}) three.addKey(t, 0, Interp::Bezier);
        QVERIFY(setKeyHandle(three, 15, true, 5, 10, true));
        QCOMPARE(three.keys[1].outDt, 5.0);
        QCOMPARE(three.keys[1].outDv, 10.0);
        QCOMPARE(three.keys[1].inDt, -5.0);
        QCOMPARE(three.keys[1].inDv, -10.0);
        QVERIFY(three.at(20) > 0 && three.at(10) < 0);
        QVERIFY(setKeyHandle(three, 15, false, -100, 3, false));  // held within the segment, the other side kept
        QCOMPARE(three.keys[1].inDt, -15.0);
        QCOMPARE(three.keys[1].outDv, 10.0);
        QVERIFY(!setKeyHandle(three, 0, false, -1, 0, false));    // the first key has no incoming segment

        // Saved and read back with the handles; older files without them still read.
        Fixture fx;
        const Id clip = fx.put(V1, 0, 40);
        edit::clipById(fx.s(), clip)->motion.params["opacity"] = three;
        Project back;
        QVERIFY(projectFromJson(projectToJson(fx.p), back));
        QCOMPARE(edit::clipById(*back.active(), clip)->motion.params.at("opacity"), three);
        Clip old;
        QVERIFY(clipFromJsonString(R"({"id":5,"name":"x","start":0,"duration":10,"motion":{"type":"motion","params":{"opacity":{"value":1,"keys":[[0,1,"smooth"],[9,0]]}}}})", old));
        QCOMPARE(old.motion.params.at("opacity").keys[0].interp, Interp::Smooth);
        QCOMPARE(old.motion.params.at("opacity").keys[0].outDt, 0.0);
    }

    void scriptCut() {
        // A screenplay: cues above the words, "Name:" lines, and things to skip.
        const std::string script = "INT. KITCHEN - DAY\n\nJOHN\nI never thought we would make it this far.\n\n"
                                   "MARY (V.O.)\n(quietly)\nNeither did I, but here we are.\n\nCUT TO:\n\n"
                                   "Narrator: The end of a long road.\n\n[Music swells]\n\nSomething nobody said at all.\n";
        const auto lines = parseScript(script);
        QCOMPARE(lines.size(), size_t(4));
        QCOMPARE(lines[0], (ScriptLine{"John", "I never thought we would make it this far."}));
        QCOMPARE(lines[1], (ScriptLine{"Mary", "Neither did I, but here we are."}));
        QCOMPARE(lines[2], (ScriptLine{"Narrator", "The end of a long road."}));
        QCOMPARE(lines[3].speaker, std::string());
        // A long paragraph is split at sentence ends.
        std::string para;
        for (int i = 0; i < 6; ++i) para += "This is sentence number " + std::to_string(i) + " of a long speech. ";
        const auto split = parseScript(para);
        QVERIFY(split.size() >= 2);
        for (const auto& l : split) QVERIFY(QString::fromStdString(l.text).endsWith('.'));

        // Two takes: the first flubs line one ("we we") and has line two; the second is clean
        // and has line three, with "road" heard as "roads".
        auto said = [](Transcript& t, double at, const std::string& text, int speaker = -1) {
            TranscriptSegment seg;
            seg.start = at;
            seg.text = text;
            seg.speaker = speaker;
            for (const QString& w : QString::fromStdString(text).split(' ')) {
                TranscriptWord word;
                word.start = at;
                word.end = at + 0.35;
                word.text = w.toStdString();
                seg.words.push_back(word);
                at += 0.4;
            }
            seg.end = at;
            t.segments.push_back(seg);
        };
        Fixture fx;
        Project& p = fx.p;
        Transcript t1, t2;
        said(t1, 1.0, "um I never thought we we would make it this far", 0);
        said(t1, 6.0, "neither did I but here we are", 0);
        said(t2, 2.0, "I never thought we would make it this far", 0);
        said(t2, 8.0, "the end of a long roads", 0);
        p.findMedia(fx.media)->transcript = std::make_shared<const Transcript>(t1);
        MediaItem m2 = *p.findMedia(fx.media);
        m2.id = p.newId();
        m2.name = "take2.mov";
        m2.duration = 20;
        m2.transcript = std::make_shared<const Transcript>(t2);
        p.media.push_back(m2);

        auto matches = matchScript(p, lines);
        QCOMPARE(matches.size(), size_t(4));
        QCOMPARE(matches[0].takes.size(), size_t(2));
        QCOMPARE(matches[0].takes[0].mediaId, m2.id);  // the clean reading
        QCOMPARE(matches[0].takes[0].extraWords, 0);
        QCOMPARE(matches[0].takes[0].start, 2.0);
        QVERIFY(std::fabs(matches[0].takes[0].end - (2.0 + 8 * 0.4 + 0.35)) < 1e-9);
        QCOMPARE(matches[0].takes[1].mediaId, fx.media);
        QCOMPARE(matches[0].takes[1].extraWords, 1);
        QCOMPARE(matches[0].takes[1].start, 1.4);  // after the "um"
        QCOMPARE(matches[1].takes.size(), size_t(1));
        QCOMPARE(matches[1].takes[0].mediaId, fx.media);
        QCOMPARE(matches[2].takes.size(), size_t(1));
        QCOMPARE(matches[2].takes[0].coverage, 1.0);  // a near miss still counts
        QVERIFY(matches[3].takes.empty());
        // Only the media asked for is searched.
        ScriptCutOptions only;
        only.media = {fx.media};
        QCOMPARE(matchScript(p, lines, only)[0].takes.size(), size_t(1));

        // The cut: the chosen readings back to back on V1/A1, the alternate disabled above.
        const auto res = buildScriptCut(p, matches, "Script Cut");
        QVERIFY(res.sequence);
        QCOMPARE(res.placed, 3);
        QCOMPARE(res.missing, 1);
        QCOMPARE(res.alternates, 1);
        const Sequence* s = p.findSequence(res.sequence);
        QVERIFY(s);
        QCOMPARE(s->name, std::string("Script Cut"));
        QCOMPARE(s->width, p.active()->width);
        const auto& v1 = s->videoTracks[0].clips;
        QCOMPARE(v1.size(), size_t(3));
        QCOMPARE(v1[0].mediaId, m2.id);
        QCOMPARE(v1[1].mediaId, fx.media);
        QCOMPARE(v1[2].mediaId, m2.id);
        QCOMPARE(v1[0].start, FrameTime(0));
        QVERIFY(std::fabs(v1[0].sourceIn - (2.0 - 0.15) * 30) < 1e-6);
        for (size_t i = 1; i < v1.size(); ++i) QCOMPARE(v1[i].start, v1[i - 1].start + v1[i - 1].duration);
        for (const Clip& c : v1) QVERIFY(c.enabled);
        QCOMPARE(s->audioTracks[0].clips.size(), size_t(3));
        QVERIFY(s->videoTracks.size() >= 2);
        QCOMPARE(s->videoTracks[1].clips.size(), size_t(1));
        QCOMPARE(s->videoTracks[1].clips[0].mediaId, fx.media);
        QVERIFY(!s->videoTracks[1].clips[0].enabled);
        QVERIFY(!s->audioTracks[1].clips[0].enabled);
        // A marker per line; the missing line marked where it would have gone.
        QCOMPARE(s->markers.size(), size_t(4));
        QCOMPARE(s->markers[0].name, std::string("John: I never thought we would make it this far."));
        QVERIFY(QString::fromStdString(s->markers[3].name).startsWith("Missing: "));
        QCOMPARE(s->markers[3].t, s->duration());
        QVERIFY(std::any_of(p.media.begin(), p.media.end(), [&](const MediaItem& m) { return m.sequenceId == res.sequence; }));

        // Named speakers: the script's John is the first take's speaker, so his reading wins
        // despite the flub.
        t1.speakerNames = {"John"};
        t2.speakerNames = {"Mary"};
        p.findMedia(fx.media)->transcript = std::make_shared<const Transcript>(t1);
        p.findMedia(m2.id)->transcript = std::make_shared<const Transcript>(t2);
        matches = matchScript(p, lines);
        QCOMPARE(matches[0].takes[0].mediaId, fx.media);
        QCOMPARE(matches[0].takes[0].speaker, std::string("John"));
        QCOMPARE(matches[2].takes.size(), size_t(1));  // still found, just not preferred
        // Nothing found: no sequence.
        const auto none = buildScriptCut(p, matchScript(p, {ScriptLine{"", "words nobody spoke"}}), "Empty");
        QCOMPARE(none.sequence, Id(0));
        QCOMPARE(none.missing, 1);
    }

    void screenplays() {
        using K = ScriptBlock::Kind;
        auto kinds = [](const Screenplay& sp) {
            std::vector<K> out;
            for (const ScriptBlock& b : sp.blocks) out.push_back(b.kind);
            return out;
        };
        // Plain text: the lines are parseScript's, and what it leaves out stays on the page in order.
        const std::string plain = "INT. KITCHEN - DAY\n\nJOHN\nI never thought we would make it this far.\n\n"
                                  "MARY (V.O.)\n(quietly)\nNeither did I, but here we are.\n\nCUT TO:\n\n"
                                  "Narrator: The end of a long road.\n";
        const Screenplay text = plainScreenplay(plain);
        QCOMPARE(text.lines, parseScript(plain));
        QCOMPARE(kinds(text), (std::vector<K>{K::Heading, K::Character, K::Dialogue, K::Character, K::Parenthetical, K::Dialogue,
                                              K::Transition, K::Character, K::Dialogue}));
        QCOMPARE(text.blocks[5].firstLine, 1);
        QCOMPARE(text.blocks[5].lineCount, 1);
        QCOMPARE(text.blocks[4].text, std::string("(quietly)"));

        // Fountain: a title page, headings (one forced, one numbered), action over two lines, cues with an extension,
        // a dual cue and a forced one, a parenthetical between two parts of a speech, a transition, centred text, a
        // lyric, a page break, and notes, boneyard, sections and emphasis left off the page.
        const std::string fountain = "Title: **The Long Road**\nCredit: written by\nAuthor: Someone\n\n"
                                     "# Act one\n\nINT. KITCHEN - DAY #12A#\n\n"
                                     "The kettle *boils*. [[a note]]\nJohn waits.\n\n"
                                     "JOHN (V.O.)\nI never thought we would make it this far.\n(beat)\nBut here we are.\n\n"
                                     "MARY ^\nNeither did I.\n\n"
                                     "/* an old scene\n\nBOB\nCut words.\n*/\n"
                                     "@McCLANE\nYippee.\n\n"
                                     "!SHOUTING FROM OUTSIDE.\n\n"
                                     "CUT TO:\n\n.FLASHBACK\n\n> THE END <\n\n~Sing a song\n\n===\n\n= a synopsis\n\n"
                                     "EXT. ROAD - NIGHT\n\n>SMASH CUT TO:\n";
        const Screenplay fs = parseFountain(fountain);
        QCOMPARE(fs.title, std::string("The Long Road"));
        QCOMPARE(kinds(fs), (std::vector<K>{K::Heading, K::Action, K::Character, K::Dialogue, K::Parenthetical, K::Dialogue,
                                            K::Character, K::Dialogue, K::Character, K::Dialogue, K::Action, K::Transition,
                                            K::Heading, K::Centered, K::Lyric, K::PageBreak, K::Heading, K::Transition}));
        QCOMPARE(fs.blocks[0].text, std::string("INT. KITCHEN - DAY"));
        QCOMPARE(fs.blocks[1].text, std::string("The kettle boils.\nJohn waits."));
        QCOMPARE(fs.blocks[2].text, std::string("JOHN (V.O.)"));
        QCOMPARE(fs.blocks[6].text, std::string("MARY"));
        QCOMPARE(fs.blocks[8].text, std::string("McCLANE"));
        QCOMPARE(fs.blocks[10].text, std::string("SHOUTING FROM OUTSIDE."));
        QCOMPARE(fs.blocks[12].text, std::string("FLASHBACK"));
        QCOMPARE(fs.blocks[13].text, std::string("THE END"));
        QCOMPARE(fs.blocks[17].text, std::string("SMASH CUT TO:"));
        QCOMPARE(fs.lines.size(), size_t(4));
        QCOMPARE(fs.lines[0], (ScriptLine{"John", "I never thought we would make it this far."}));
        QCOMPARE(fs.lines[1], (ScriptLine{"John", "But here we are."}));
        QCOMPARE(fs.lines[2], (ScriptLine{"Mary", "Neither did I."}));
        QCOMPARE(fs.lines[3], (ScriptLine{"Mcclane", "Yippee."}));
        QCOMPARE(fs.blocks[5].firstLine, 1);
        // A note on a line of its own and Fountain's two-space line keep a speech going; a title page may open with
        // any key; a "#" line in plain text leaves the paragraph whole, as parseScript always did.
        const Screenplay kept = parseFountain("Format: short\nTitle: Kept\n\nANNA\nFirst part.\n[[a note]]\nSecond part.\n  \nThird part.\n");
        QCOMPARE(kept.title, std::string("Kept"));
        QCOMPARE(kinds(kept), (std::vector<K>{K::Character, K::Dialogue}));
        QCOMPARE(kept.lines, (std::vector<ScriptLine>{{"Anna", "First part. Second part. Third part."}}));
        QCOMPARE(parseScript("JOHN\nHi there.\n#\nBye now.\n"), (std::vector<ScriptLine>{{"John", "Hi there. Bye now."}}));
        QCOMPARE(scriptFormat("", "@ANNA\nHello.\n"), std::string("fountain"));
        // An all-capitals line with a blank line after it is action, not a cue.
        QCOMPARE(kinds(parseFountain("\nBANG!\n\nNothing.\n")), (std::vector<K>{K::Action, K::Action}));
        // A screenplay that opens on FADE IN: has no title page.
        QCOMPARE(parseFountain("FADE IN:\n\nINT. HALL - DAY\n").blocks.size(), size_t(2));

        // Final Draft, through Fountain: each paragraph as the file says it is.
        const std::string fdx = R"(<?xml version="1.0"?><FinalDraft DocumentType="Script"><Content>
            <Paragraph Type="Scene Heading"><Text>INT. HALL - NIGHT</Text></Paragraph>
            <Paragraph Type="Action"><Text>ALL CAPS ACTION.</Text></Paragraph>
            <Paragraph Type="Character"><Text>Mary</Text></Paragraph>
            <Paragraph Type="Parenthetical"><Text>whispering</Text></Paragraph>
            <Paragraph Type="Dialogue"><Text>Is anyone </Text><Text>there?</Text></Paragraph>
            <Paragraph Type="Transition"><Text>FADE OUT.</Text></Paragraph></Content></FinalDraft>)";
        const Screenplay fd = parseFountain(fdxToFountain(fdx));
        QCOMPARE(kinds(fd), (std::vector<K>{K::Heading, K::Action, K::Character, K::Parenthetical, K::Dialogue, K::Transition}));
        QCOMPARE(fd.blocks[3].text, std::string("(whispering)"));
        QCOMPARE(fd.lines, (std::vector<ScriptLine>{{"Mary", "Is anyone there?"}}));

        QCOMPARE(scriptFormat("a.fdx", "x"), std::string("fdx"));
        QCOMPARE(scriptFormat("", fdx), std::string("fdx"));
        QCOMPARE(scriptFormat("a.fountain", "x"), std::string("fountain"));
        QCOMPARE(scriptFormat("", "Title: X\n\nINT. A"), std::string("fountain"));
        QCOMPARE(scriptFormat("notes.txt", plain), std::string("text"));
    }

    void projectScript() {
        // Two takes, as in scriptCut: the first flubs line one and has line two, the second has lines one and three
        // (line three twice: its best reading is kept).
        auto said = [](Transcript& t, double at, const std::string& text) {
            TranscriptSegment seg;
            seg.start = at;
            seg.text = text;
            for (const QString& w : QString::fromStdString(text).split(' ')) {
                seg.words.push_back({at, at + 0.35, w.toStdString(), -1, {}});
                at += 0.4;
            }
            seg.end = at;
            t.segments.push_back(seg);
        };
        Fixture fx;
        Project& p = fx.p;
        Transcript t1, t2;
        said(t1, 1.0, "um I never thought we we would make it this far");
        said(t1, 6.0, "neither did I but here we are");
        said(t2, 2.0, "I never thought we would make it this far");
        said(t2, 8.0, "the end of a long road the end of a long road");
        p.findMedia(fx.media)->transcript = std::make_shared<const Transcript>(t1);
        MediaItem m2 = *p.findMedia(fx.media);
        m2.id = p.newId();
        m2.name = "take2.mov";
        m2.duration = 20;
        m2.transcript = std::make_shared<const Transcript>(t2);
        p.media.push_back(m2);
        const std::string script = "Title: Road\n\nJOHN\nI never thought we would make it this far.\n\n"
                                   "MARY\nNeither did I, but here we are.\n\nNARRATOR\nThe end of a long road.\n\n"
                                   "JOHN\nSomething nobody said at all.\n";
        QCOMPARE(setProjectScript(p, "road.fountain", "", script), 3);
        QCOMPARE(p.script.format, std::string("fountain"));
        QCOMPARE(p.script.readings.size(), size_t(4));
        QCOMPARE(p.script.readings[0].size(), size_t(2));
        QCOMPARE(p.script.readings[0][0].media, m2.id);  // the clean reading first
        QCOMPARE(p.script.readings[1].size(), size_t(1));
        QCOMPARE(p.script.readings[2].size(), size_t(2));  // the second take says it twice: both kept
        QCOMPARE(p.script.readings[2][0].media, m2.id);
        QCOMPARE(p.script.readings[2][1].media, m2.id);
        QVERIFY(p.script.readings[3].empty());
        // Saved and read back with the project.
        Project back;
        QVERIFY(projectFromJson(projectToJson(p), back));
        QCOMPARE(back.script, p.script);
        // Which lines the cut uses: a cut built from the script uses each found line's best reading; without it, the
        // other take's reading once its clip is turned on.
        const auto res = buildScriptCut(p, matchScript(p, readScreenplay(p.script).lines), "Cut");
        Sequence& cut = *p.findSequence(res.sequence);
        QCOMPARE(scriptLinesInCut(p, cut), (std::vector<int>{0, 0, 0, -1}));
        cut.videoTracks[0].clips.erase(cut.videoTracks[0].clips.begin());
        cut.audioTracks[0].clips.erase(cut.audioTracks[0].clips.begin());
        QCOMPARE(scriptLinesInCut(p, cut), (std::vector<int>{-1, 0, 0, -1}));  // (the alternate above is off)
        cut.videoTracks[1].clips[0].enabled = true;
        QCOMPARE(scriptLinesInCut(p, cut), (std::vector<int>{1, 0, 0, -1}));
        for (Track& t : cut.videoTracks)
            for (Clip& c : t.clips) c.enabled = false;
        for (Track& t : cut.audioTracks)
            for (Clip& c : t.clips) c.enabled = false;
        QCOMPARE(scriptLinesInCut(p, cut), (std::vector<int>{-1, -1, -1, -1}));
        // A reading other than a take's best counts too (its second saying of line three), and so do clips inside a
        // compound clip.
        for (Track& t : cut.videoTracks)
            for (Clip& c : t.clips) c.enabled = true;
        for (Track& t : cut.audioTracks)
            for (Clip& c : t.clips) c.enabled = true;
        const ScriptReading second = p.script.readings[2][1];
        Sequence& flat = p.sequences.front();
        for (Track& t : flat.videoTracks) t.clips.clear();
        for (Track& t : flat.audioTracks) t.clips.clear();
        QVERIFY(edit::placeMedia(p, flat, m2.id, 0, second.start * flat.fpsValue(), second.end * flat.fpsValue(),
                                 {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false).ok);
        QCOMPARE(scriptLinesInCut(p, flat)[2], 1);
        Sequence outer = makeSequence(p, "Outer", 1920, 1080, flat.fps, 1, 1);
        MediaItem compound;
        compound.id = p.newId();
        compound.kind = MediaKind::Sequence;
        compound.sequenceId = flat.id;
        compound.hasVideo = compound.hasAudio = true;
        compound.duration = 30;
        compound.name = "Compound";
        p.media.push_back(compound);
        QVERIFY(edit::placeMedia(p, outer, compound.id, 10, 0, 30 * flat.fpsValue(), {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false).ok);
        QCOMPARE(scriptLinesInCut(p, outer)[2], 1);
        // Matched again once the missing line has been transcribed.
        said(t2, 14.0, "something nobody said at all");
        p.findMedia(m2.id)->transcript = std::make_shared<const Transcript>(t2);
        QCOMPARE(matchProjectScript(p), 4);
        // Circled takes, as the field recorder notes them.
        QVERIFY(!isCircledTake(*p.findMedia(m2.id)));
        p.findMedia(m2.id)->metadata["circled"] = "Yes";
        QVERIFY(isCircledTake(*p.findMedia(m2.id)));
        // No text: no script.
        QCOMPARE(setProjectScript(p, "x", "", "  \n"), 0);
        QCOMPARE(p.script, ProjectScript{});
    }

    void subclips() {
        Fixture fx;
        Project& p = fx.p;
        MediaItem& m = *p.findMedia(fx.media);
        m.bin = "Interviews";
        m.keywords = {"interview"};
        Transcript t;
        t.segments.push_back({1, 6, "hello world", {{1, 2, "hello", 1, {}}, {5, 6, "world", 1, {}}}, -1});
        m.transcript = std::make_shared<const Transcript>(t);
        m.timecode = 3600;
        m.shots = {{0, 5, "A kettle on a stove."}, {5, 10, "Steam rises from a cup."}};

        // A range of the media, in its bin, with its keywords; nothing for an empty range or a still.
        auto sub = makeSubclip(p, fx.media, 4, 7);
        QVERIFY(sub);
        QCOMPARE(sub->subclipOf, fx.media);
        QCOMPARE(sub->subclipIn, 4.0);
        QCOMPARE(sub->subclipOut, 7.0);
        QCOMPARE(sub->duration, 3.0);
        QCOMPARE(sub->name, std::string("clip.mov Subclip 1"));
        QCOMPARE(sub->bin, std::string("Interviews"));
        QCOMPARE(sub->keywords, std::vector<std::string>{"interview"});
        QCOMPARE(sub->timecode, 3604.0);
        QVERIFY(!sub->transcript && sub->id == 0);
        QVERIFY(sub->shots.empty());  // (its media's, as the transcript is)
        sub->id = p.newId();
        p.media.push_back(*sub);
        const Id subId = sub->id;
        QVERIFY(!makeSubclip(p, fx.media, 5, 5));
        QCOMPARE(makeSubclip(p, fx.media, 8, 50)->subclipOut, 10.0);  // kept inside the media
        QCOMPARE(makeSubclip(p, fx.media, 8, 9)->name, std::string("clip.mov Subclip 2"));
        QCOMPARE(makeSubclip(p, fx.media, 8, 9, "Best line")->name, std::string("Best line"));
        // A subclip of a subclip is a range of the same media, inside the first.
        auto inner = makeSubclip(p, subId, 1, 9);
        QVERIFY(inner);
        QCOMPARE(inner->subclipOf, fx.media);
        QCOMPARE(inner->subclipIn, 5.0);
        QCOMPARE(inner->subclipOut, 7.0);
        MediaItem still;
        still.id = p.newId();
        still.kind = MediaKind::Image;
        still.name = "still.png";
        p.media.push_back(still);
        QVERIFY(!makeSubclip(p, still.id, 0, 1));

        // What is said in it: only the words in its range.
        const MediaItem& s = *p.findMedia(subId);
        QCOMPARE(spokenText(&p, s), std::string("world"));
        QCOMPARE(spokenText(nullptr, s), std::string());
        QCOMPARE(spokenText(&p, *p.findMedia(fx.media)), std::string("hello world"));
        QVERIFY(mediaMatchesSearch(s, "world", &p));
        QVERIFY(!mediaMatchesSearch(s, "hello", &p));
        // and what its shots show: its media's shots in its range (4-7 s: both).
        QVERIFY(mediaMatchesSearch(*p.findMedia(fx.media), "kettle", &p));
        QVERIFY(mediaMatchesSearch(s, "steam", &p));
        QVERIFY(!mediaMatchesSearch(*p.findMedia(fx.media), "teapot", &p));
        using Ids = std::vector<Id>;
        auto matches = [&](std::vector<SmartRule> rules) {
            std::vector<Id> ids = smartBinMedia(p, SmartBin{1, "t", true, std::move(rules)});
            std::sort(ids.begin(), ids.end());
            return ids;
        };
        QCOMPARE(matches({{"kind", "is", "subclip"}}), Ids{subId});
        QCOMPARE(matches({{"kind", "is", "video"}}), (Ids{fx.media, subId}));
        QCOMPARE(matches({{"transcript", "contains", "world"}}), (Ids{fx.media, subId}));
        QCOMPARE(matches({{"any", "contains", "hello"}}), Ids{fx.media});

        // Usage: clips of the media that play part of the range.
        fx.put(V1, 0, 90, 0);  // media 0-3 s
        std::map<Id, int> usage = mediaUsage(p);
        QCOMPARE(usage[fx.media], 1);
        QCOMPARE(usage.count(subId), size_t(0));
        fx.put(V1, 200, 30, 150);  // media 5-6 s
        usage = mediaUsage(p);
        QCOMPARE(usage[fx.media], 2);
        QCOMPARE(usage[subId], 1);

        // Saved with the project.
        Project back;
        std::string err;
        QVERIFY2(projectFromJson(projectToJson(p), back, &err), err.c_str());
        QCOMPARE(back.findMedia(subId)->subclipOf, fx.media);
        QCOMPARE(back.findMedia(subId)->subclipIn, 4.0);
        QCOMPARE(back.findMedia(subId)->subclipOut, 7.0);
        QCOMPARE(back.findMedia(fx.media)->shots, p.findMedia(fx.media)->shots);
    }

    void mediaLogging() {
        Fixture fx;
        Project& p = fx.p;
        auto addMedia = [&](const char* name, MediaKind kind, double duration) {
            MediaItem m;
            m.id = p.newId();
            m.kind = kind;
            m.name = name;
            m.path = std::string("/nonexistent/") + name;
            m.duration = duration;
            m.hasVideo = kind != MediaKind::Audio;
            m.hasAudio = kind != MediaKind::Image;
            m.width = 3840;
            m.height = 2160;
            m.fps = {25, 1};
            p.media.push_back(m);
            return m.id;
        };
        const Id clip = fx.media, wide = addMedia("wide.mov", MediaKind::Video, 4), song = addMedia("song.wav", MediaKind::Audio, 200),
                 still = addMedia("still.png", MediaKind::Image, 0);

        // Bins: paths with '/', parents implied, names unique per parent.
        QVERIFY(addBin(p, "Interviews/Day 1"));
        QVERIFY(!addBin(p, "Interviews"));  // implied by its child
        QVERIFY(addBin(p, "B-roll"));
        QCOMPARE(projectBins(p), (std::vector<std::string>{"B-roll", "Interviews", "Interviews/Day 1"}));
        QCOMPARE(uniqueBinName(p, "", "b-roll"), std::string("b-roll 2"));
        QCOMPARE(uniqueBinName(p, "Interviews", "Day 1"), std::string("Day 1 2"));
        QCOMPARE(uniqueBinName(p, "Interviews", "Day 2"), std::string("Day 2"));
        QVERIFY(binWithin("Interviews/Day 1", "Interviews") && binWithin("Interviews", "Interviews") && binWithin("x", ""));
        QVERIFY(!binWithin("Interviews 2", "Interviews") && !binWithin("Interviews", "Interviews/Day 1"));
        QCOMPARE(binParent("a/b/c"), std::string("a/b"));
        QCOMPARE(binLeaf("a/b/c"), std::string("c"));
        QVERIFY(moveMediaToBin(p, {clip}, "Interviews/Day 1"));
        QVERIFY(moveMediaToBin(p, {wide}, "Interviews"));
        QVERIFY(!moveMediaToBin(p, {wide}, "Interviews"));
        // Renaming moves what is inside; not onto another bin or into itself.
        QVERIFY(renameBin(p, "Interviews", "Talks"));
        QCOMPARE(p.findMedia(clip)->bin, std::string("Talks/Day 1"));
        QCOMPARE(p.findMedia(wide)->bin, std::string("Talks"));
        QVERIFY(!renameBin(p, "Talks", "B-roll"));
        QVERIFY(!renameBin(p, "Talks", "Talks/Inner"));
        QVERIFY(!renameBin(p, "Nope", "Other"));
        // Moving a bin keeps its name; deleting one moves its contents up.
        QVERIFY(moveBin(p, "Talks/Day 1", "B-roll"));
        QCOMPARE(p.findMedia(clip)->bin, std::string("B-roll/Day 1"));
        QVERIFY(!moveBin(p, "B-roll", "B-roll/Day 1"));
        QVERIFY(removeBin(p, "B-roll"));
        QCOMPARE(p.findMedia(clip)->bin, std::string("Day 1"));
        QCOMPARE(projectBins(p), (std::vector<std::string>{"Day 1", "Talks"}));
        QVERIFY(removeBin(p, "Day 1"));
        QCOMPARE(p.findMedia(clip)->bin, std::string());

        // Keywords: split on commas and semicolons, trimmed, no case-insensitive duplicates.
        QCOMPARE(parseKeywords(" Beach, sunset;beach ,, golden  hour "), (std::vector<std::string>{"Beach", "sunset", "golden hour"}));
        std::vector<std::string> kw{"Beach"};
        QVERIFY(addKeywords(kw, {"BEACH", "Dog"}));
        QCOMPARE(kw, (std::vector<std::string>{"Beach", "Dog"}));
        QVERIFY(!addKeywords(kw, {"dog"}));
        QVERIFY(removeKeywords(kw, {"beach"}));
        QCOMPARE(kw, std::vector<std::string>{"Dog"});
        QCOMPARE(joinKeywords({"a", "b c"}), std::string("a, b c"));

        // Fields, as the list view edits them.
        MediaItem& m = *p.findMedia(clip);
        QVERIFY(setMediaField(m, "rating", "****") && m.rating == 4);
        QVERIFY(setMediaField(m, "rating", "x") && m.rating == -1);
        QVERIFY(setMediaField(m, "rating", "5") && m.rating == 5);
        QVERIFY(!setMediaField(m, "rating", "7") && m.rating == 5);
        QVERIFY(setMediaField(m, "label", "rose") && m.label == labelFromName("Rose") && m.label > 0);
        QVERIFY(!setMediaField(m, "label", "chartreuse"));
        QVERIFY(setMediaField(m, "keywords", "interview, Anna") && m.keywords.size() == 2);
        QVERIFY(setMediaField(m, "scene", " 12A ") && m.metadata.at("scene") == "12A");
        QVERIFY(setMediaField(m, "take", "3"));
        QVERIFY(setMediaField(m, "comment", "Laughs at the end"));
        QVERIFY(setMediaField(m, "scene", "") && !m.metadata.count("scene"));
        QVERIFY(setMediaField(m, "scene", "12A"));
        QVERIFY(!setMediaField(m, "name", "  "));
        QVERIFY(!setMediaField(m, "duration", "3"));  // not editable
        QCOMPARE(mediaFieldText(m, "rating"), std::string("★★★★★"));
        QCOMPARE(mediaFieldText(m, "label"), std::string("Rose"));
        QCOMPARE(mediaFieldText(m, "duration"), std::string("00:00:10.00"));
        QCOMPARE(mediaFieldText(*p.findMedia(song), "duration"), std::string("00:03:20.00"));
        QCOMPARE(mediaFieldText(m, "resolution"), std::string("1920×1080"));
        QCOMPARE(mediaFieldText(*p.findMedia(wide), "fps"), std::string("25"));
        QCOMPARE(mediaFieldText(*p.findMedia(still), "fps"), std::string());
        QCOMPARE(mediaFieldText(m, "keywords"), std::string("interview, Anna"));
        p.findMedia(song)->rating = -1;
        QCOMPARE(mediaFieldText(*p.findMedia(song), "rating"), std::string("Rejected"));
        Transcript t;
        t.segments.push_back({0, 2, "Hello world", {{0, 1, "Hello", 0.9f, {}}, {1, 2, "world", 0.9f, {}}}, -1});
        p.findMedia(wide)->transcript = std::make_shared<const Transcript>(t);
        QCOMPARE(mediaFieldText(*p.findMedia(wide), "transcript"), std::string("2 words"));

        // Usage counts clips in every sequence.
        placeMedia(p, fx.s(), clip, 0, 0, 30, V1, A1, false);
        fx.put(V1, 100, 10);
        std::map<Id, int> usage = mediaUsage(p);
        QCOMPARE(usage[clip], 3);  // linked video and audio, and a second video clip
        QCOMPARE(usage.count(wide), size_t(0));
        QCOMPARE(mediaFieldText(m, "usage", &usage), std::string("3"));

        // Search: every word, or a "quoted phrase", in names, keywords, metadata or speech.
        QVERIFY(mediaMatchesSearch(m, "anna laughs"));
        QVERIFY(mediaMatchesSearch(m, "\"at the end\""));
        QVERIFY(!mediaMatchesSearch(m, "\"the at end\""));
        QVERIFY(mediaMatchesSearch(m, "12a"));
        QVERIFY(!mediaMatchesSearch(m, "anna beach"));
        QVERIFY(mediaMatchesSearch(*p.findMedia(wide), "hello"));
        QVERIFY(mediaMatchesSearch(m, "  "));

        // Smart bin rules.
        auto matches = [&](std::vector<SmartRule> rules, bool all = true) {
            SmartBin b{1, "test", all, std::move(rules)};
            std::vector<Id> ids = smartBinMedia(p, b);
            std::sort(ids.begin(), ids.end());
            return ids;
        };
        using Ids = std::vector<Id>;
        QCOMPARE(matches({{"rating", ">=", "3"}}), Ids{clip});
        QCOMPARE(matches({{"rating", "is", "-1"}}), Ids{song});
        QCOMPARE(matches({{"rating", "<=", "0"}}), (Ids{wide, song, still}));
        QCOMPARE(matches({{"label", "is", "Rose"}}), Ids{clip});
        QCOMPARE(matches({{"label", "!is", "rose"}}), (Ids{wide, song, still}));
        QCOMPARE(matches({{"kind", "is", "audio"}}), Ids{song});
        QCOMPARE(matches({{"keywords", "includes", "ANNA"}}), Ids{clip});
        QCOMPARE(matches({{"keywords", "includes", "ann"}}), Ids{});  // whole keywords
        QCOMPARE(matches({{"keywords", "empty", ""}}), (Ids{wide, song, still}));
        QCOMPARE(matches({{"duration", "<", "5"}}), (Ids{wide, still}));
        QCOMPARE(matches({{"duration", ">=", "3:20"}}), Ids{song});
        QCOMPARE(matches({{"duration", ">", "nonsense"}}), Ids{});
        QCOMPARE(matches({{"usage", "is", "0"}}), (Ids{wide, song, still}));
        QCOMPARE(matches({{"height", ">=", "2160"}}), (Ids{wide, still}));
        QCOMPARE(matches({{"fps", "is", "25"}}), Ids{wide});
        QCOMPARE(matches({{"scene", "starts", "12"}}), Ids{clip});
        QCOMPARE(matches({{"comment", "!empty", ""}}), Ids{clip});
        QCOMPARE(matches({{"name", "contains", ".WAV"}}), Ids{song});
        QCOMPARE(matches({{"transcript", "contains", "hello world"}}), Ids{wide});
        QCOMPARE(matches({{"any", "contains", "world"}}), Ids{wide});
        QCOMPARE(matches({{"any", "contains", "laughs"}}), Ids{clip});
        QCOMPARE(matches({{"bogus", "is", "x"}}), Ids{});
        QCOMPARE(matches({{"kind", "is", "video"}, {"duration", ">", "5"}}), Ids{clip});
        QCOMPARE(matches({{"kind", "is", "audio"}, {"kind", "is", "image"}}, false), (Ids{song, still}));
        QCOMPARE(matches({}), (Ids{clip, wide, song, still}));  // no rules: everything

        // Saved with the project.
        p.bins = {"Talks", "Empty Bin"};
        p.findMedia(still)->created = "2024-05-06T07:08:09Z";
        p.findMedia(still)->metadata["device"] = "Canon EOS R5";
        SmartBin best{p.newId(), "Best takes", false, {{"rating", ">=", "4"}, {"keywords", "includes", "hero"}}};
        p.smartBins.push_back(best);
        const std::string json = projectToJson(p);
        Project back;
        std::string err;
        QVERIFY2(projectFromJson(json, back, &err), err.c_str());
        QCOMPARE(*back.findMedia(wide)->transcript, t);
        back.findMedia(wide)->transcript = p.findMedia(wide)->transcript;  // compared by pointer below
        QVERIFY(back == p);
        QCOMPARE(back.smartBins.at(0), best);
        QVERIFY(back.nextId > best.id);
        QVERIFY(findSmartBin(back, best.id) && !findSmartBin(back, best.id + 1000));
    }

    // Regression tests for review findings.
    void rippleTrimLinkedPartnersEndingElsewhere() {
        Fixture fx;
        const TrackRef A2{TrackKind::Audio, 1}, A3{TrackKind::Audio, 2};
        Id v = fx.put(V1, 0, 150);
        Id a = fx.put(A1, 0, 100);
        linkClips(fx.p, fx.s(), {v, a});
        Id a2 = fx.put(A2, 100, 50);
        Id a3 = fx.put(A3, 150, 50);
        QVERIFY(trim(fx.p, fx.s(), v, Edge::In, 10, TrimMode::Ripple).ok);
        // A3 follows V1 (shifted from its old end, 150); A2 is not pushed into it.
        QCOMPARE(clipById(fx.s(), a3)->start, FrameTime(140));
        QCOMPARE(clipById(fx.s(), a2)->start, FrameTime(100));
        for (TrackRef r : allTracks(fx.s())) {
            const auto& cl = trackAt(fx.s(), r)->clips;
            for (size_t i = 1; i < cl.size(); ++i) QVERIFY(cl[i - 1].end() <= cl[i].start);
        }
    }

    void rippleDeleteKeepsLinkedSync() {
        Fixture fx;
        // A linked pair with audio longer than video, then a J-cut pair (audio starts 5 later).
        Id v = fx.put(V1, 0, 10);
        Id a = fx.put(A1, 0, 15);
        linkClips(fx.p, fx.s(), {v, a});
        Id v2 = fx.put(V1, 10, 30);
        Id a2 = fx.put(A1, 15, 30);
        linkClips(fx.p, fx.s(), {v2, a2});
        QVERIFY(removeClips(fx.p, fx.s(), {v, a}, true).ok);
        // Both tracks move by the same amount, preserving the 5-frame offset.
        QCOMPARE(clipById(fx.s(), a2)->start - clipById(fx.s(), v2)->start, FrameTime(5));
        QCOMPARE(clipById(fx.s(), v2)->start, FrameTime(0));
    }

    void speedChangeOnLinkedPairRipplesOnce() {
        Fixture fx;
        auto r = placeMedia(fx.p, fx.s(), fx.media, 0, 0, 100, V1, A1, false);
        auto next = placeMedia(fx.p, fx.s(), fx.media, 100, 0, 50, V1, A1, false);
        QVERIFY(setSpeed(fx.p, fx.s(), r.created[0], 0.5, true).ok);
        QCOMPARE(clipById(fx.s(), r.created[0])->duration, FrameTime(200));
        QCOMPARE(clipById(fx.s(), r.created[1])->duration, FrameTime(200));  // linked audio too
        QCOMPARE(clipById(fx.s(), next.created[0])->start, FrameTime(200));  // pushed by 100, not 200
        QCOMPARE(clipById(fx.s(), next.created[1])->start, FrameTime(200));
    }

    void oneSidedFadeClampedToClip() {
        Fixture fx;
        Id red = fx.put(V1, 0, 30);
        fx.put(V1, 30, 10);
        // Fade-out of the short blue clip can't exceed its own 10 frames.
        Id blue = fx.v1().clips[1].id;
        auto r = addTransition(fx.p, fx.s(), blue, Edge::Out, "dip_to_black", 30);
        QCOMPARE(transitionById(fx.s(), r.created[0])->duration, FrameTime(10));
        // A centred transition between red and blue may use half of each: up to 20.
        auto c = addTransition(fx.p, fx.s(), red, Edge::Out, "cross_dissolve", 30);
        QCOMPARE(transitionById(fx.s(), c.created[0])->duration, FrameTime(20));
    }

    void adjustmentLayersStayOutOfInterchange() {
        Fixture fx;
        fx.put(V1, 0, 60);
        Clip adj = makeGeneratorClip(fx.p, "adjustment", 30);
        adj.start = 10;
        QVERIFY(overwrite(fx.p, fx.s(), V2, adj).ok);
        Clip after = makeGeneratorClip(fx.p, "color", 20);
        after.start = 40;
        QVERIFY(overwrite(fx.p, fx.s(), V2, after).ok);
        QVERIFY(addTransition(fx.p, fx.s(), adj.id, Edge::Out, "cross_dissolve", 4).ok);
        const Sequence out = interchangeSequence(fx.s());
        QCOMPARE(out.videoTracks[1].clips.size(), size_t(1));
        QCOMPARE(out.videoTracks[1].clips[0].generator.type, std::string("color"));
        QVERIFY(out.videoTracks[1].transitions.empty());
        QCOMPARE(out.videoTracks[0].clips.size(), size_t(1));
        for (const std::string& xml : {exportFcp7Xml(fx.p, fx.s()), exportFcpXml(fx.p, fx.s()), exportOtio(fx.p, fx.s())})
            QVERIFY(QString::fromStdString(xml).indexOf("Adjustment") < 0);
    }

    void editingStaples() {
        // Q and W: linked clips a [0,90) and b [90,180), playhead at 30 and then 120.
        {
            Fixture fx;
            QVERIFY(placeMedia(fx.p, fx.s(), fx.media, 0, 0, 90, V1, A1, false).ok);
            QVERIFY(placeMedia(fx.p, fx.s(), fx.media, 90, 100, 190, V1, A1, false).ok);
            QCOMPARE(previousClipEdge(fx.s(), 30), FrameTime(0));
            QCOMPARE(nextClipEdge(fx.s(), 30), FrameTime(90));
            QCOMPARE(previousClipEdge(fx.s(), 0), FrameTime(-1));
            // Q at 30: frames 0-29 go from every track; the first clip now starts 30 frames into its source.
            Result r = rippleTrimToPlayhead(fx.p, fx.s(), 30, true);
            QVERIFY(r.ok);
            QCOMPARE(r.applied, FrameTime(30));
            QCOMPARE(fx.s().duration(), FrameTime(150));
            QCOMPARE(fx.v1().clips[0].sourceIn, 30.0);
            QCOMPARE(fx.a1().clips[0].sourceIn, 30.0);
            // W at 90 (30 into b): b's first 30 frames stay, the rest of b up to its end goes.
            r = rippleTrimToPlayhead(fx.p, fx.s(), 90, false);
            QVERIFY(r.ok);
            QCOMPARE(fx.s().duration(), FrameTime(90));
            QVERIFY(!rippleTrimToPlayhead(fx.p, fx.s(), 90, false).ok);  // nothing after the end
        }
        // Paste and Remove Attributes.
        {
            Fixture fx;
            QVERIFY(placeMedia(fx.p, fx.s(), fx.media, 0, 0, 30, V1, A1, false).ok);
            QVERIFY(placeMedia(fx.p, fx.s(), fx.media, 30, 0, 30, V1, A1, false).ok);
            Clip& src = fx.v1().clips[0];
            src.motion.params["scale"] = Param(150.0);
            src.motion.params["pos_x"].addKey(0, 0, Interp::Linear);
            src.motion.params["pos_x"].addKey(20, 100, Interp::Linear);
            src.motion.params["opacity"] = Param(40.0);
            src.blendMode = "screen";
            src.effects.push_back(makeEffect(fx.p, "gaussian_blur"));
            fx.a1().clips[0].audio.params["gain_db"] = Param(-6.0);
            const Clip from = src, fromAudio = fx.a1().clips[0];
            const Id v2 = fx.v1().clips[1].id, a2 = fx.a1().clips[1].id;
            // Motion only: scale and the position keys, not opacity.
            QVERIFY(pasteAttributes(fx.p, fx.s(), from, TrackKind::Video, {v2, a2}, AttrMotion).ok);
            const Clip* t = clipById(fx.s(), v2);
            QCOMPARE(t->motion.p("scale", 0), 150.0);
            QCOMPARE(t->motion.params.at("pos_x").keys.size(), size_t(2));
            QCOMPARE(t->motion.p("opacity", 0, 100), 100.0);
            QVERIFY(t->effects.empty());
            QVERIFY(t->motion.id != from.motion.id);
            // Opacity and effects; effects get fresh ids.
            QVERIFY(pasteAttributes(fx.p, fx.s(), from, TrackKind::Video, {v2}, AttrOpacity | AttrEffects).ok);
            t = clipById(fx.s(), v2);
            QCOMPARE(t->motion.p("opacity", 0, 100), 40.0);
            QCOMPARE(t->blendMode, std::string("screen"));
            QCOMPARE(t->effects.size(), size_t(1));
            QVERIFY(t->effects[0].id != from.effects[0].id);
            // Volume onto the audio clip only.
            QVERIFY(pasteAttributes(fx.p, fx.s(), fromAudio, TrackKind::Audio, {v2, a2}, AttrVolume).ok);
            QCOMPARE(clipById(fx.s(), a2)->audio.p("gain_db", 0), -6.0);
            QVERIFY(!pasteAttributes(fx.p, fx.s(), from, TrackKind::Video, {a2}, AttrMotion).ok);  // nothing applies
            // Remove: effects and motion back to defaults, opacity kept.
            QVERIFY(removeAttributes(fx.p, fx.s(), {v2}, AttrMotion | AttrEffects).ok);
            t = clipById(fx.s(), v2);
            QCOMPARE(t->motion.p("scale", 0, 100), 100.0);
            QVERIFY(!t->motion.params.at("pos_x").animated());
            QCOMPARE(t->motion.p("opacity", 0, 100), 40.0);
            QVERIFY(t->effects.empty());
            QVERIFY(removeAttributes(fx.p, fx.s(), {v2}, AttrOpacity).ok);
            QCOMPARE(clipById(fx.s(), v2)->blendMode, std::string("normal"));
        }
        // Frame Hold: the rest of the clip shows the frame at the split.
        {
            Fixture fx;
            QVERIFY(placeMedia(fx.p, fx.s(), fx.media, 0, 60, 120, V1, A1, false).ok);
            const Id v = fx.v1().clips[0].id;
            Result r = addFrameHold(fx.p, fx.s(), v, 20);
            QVERIFY2(r.ok, r.error.c_str());
            QCOMPARE(fx.v1().clips.size(), size_t(2));
            const Clip& held = fx.v1().clips[1];
            QCOMPARE(held.id, r.created.at(0));
            QCOMPARE(held.start, FrameTime(20));
            QCOMPARE(held.sourceFrameAt(20), 80.0);
            QCOMPARE(held.sourceFrameAt(55), 80.0);
            QCOMPARE(fx.a1().clips.size(), size_t(1));  // the sound plays on
            // A held clip can be trimmed out as far as wanted, and slipped frame by frame.
            QVERIFY(trim(fx.p, fx.s(), held.id, Edge::Out, 400, TrimMode::Ripple, false).ok);
            QCOMPARE(clipById(fx.s(), held.id)->duration, FrameTime(440));
            QVERIFY(slip(fx.p, fx.s(), held.id, 5).ok);
            QCOMPARE(clipById(fx.s(), held.id)->sourceFrameAt(30), 85.0);
            QVERIFY(!addFrameHold(fx.p, fx.s(), fx.a1().clips[0].id, 10).ok);  // not sound
        }
        // Replace Edit and Fit to Fill.
        {
            Fixture fx;
            MediaItem other = *fx.p.findMedia(fx.media);
            other.id = fx.p.newId();
            other.name = "other.mov";
            other.path = "/nonexistent/other.mov";
            fx.p.media.push_back(other);
            QVERIFY(placeMedia(fx.p, fx.s(), fx.media, 30, 0, 60, V1, A1, false).ok);
            Clip& c = fx.v1().clips[0];
            c.effects.push_back(makeEffect(fx.p, "invert"));
            c.motion.params["scale"] = Param(120.0);
            // Source frame 100 lands on timeline frame 45 (15 frames into the clip).
            Result r = replaceClip(fx.p, fx.s(), c.id, other.id, 100, 45);
            QVERIFY2(r.ok, r.error.c_str());
            QCOMPARE(r.created.size(), size_t(2));  // picture and sound
            const Clip& v = fx.v1().clips[0];
            QCOMPARE(v.mediaId, other.id);
            QCOMPARE(v.sourceIn, 85.0);
            QCOMPARE(v.start, FrameTime(30));
            QCOMPARE(v.duration, FrameTime(60));
            QCOMPARE(v.effects.size(), size_t(1));
            QCOMPARE(v.motion.p("scale", 0), 120.0);
            QCOMPARE(fx.a1().clips[0].mediaId, other.id);
            QVERIFY(!replaceClip(fx.p, fx.s(), v.id, other.id, 5, 45).ok);  // does not reach back to the start
            // Fit to Fill: 90 source frames into 45 timeline frames: double speed.
            r = fitToFill(fx.p, fx.s(), fx.media, 0, 89, 100, 144, V1, A1);
            QVERIFY2(r.ok, r.error.c_str());
            const Clip* f = clipAt(fx.s(), V1, 120);
            QVERIFY(f && f->start == 100 && f->duration == 45);
            QCOMPARE(f->speed, 2.0);
            QCOMPARE(f->sourceFrameAt(144), 88.0);
            // Slower: 15 source frames over 60 timeline frames, over what was there.
            r = fitToFill(fx.p, fx.s(), other.id, 0, 14, 40, 99, V1, A1);
            QVERIFY(r.ok);
            f = clipAt(fx.s(), V1, 50);
            QVERIFY(f && f->mediaId == other.id && f->start == 40 && f->duration == 60);
            QCOMPARE(f->speed, 0.25);
            QVERIFY(!fitToFill(fx.p, fx.s(), other.id, 10, 5, 0, 10, V1, A1).ok);
        }
        // Track Select Forward.
        {
            Fixture fx;
            QVERIFY(placeMedia(fx.p, fx.s(), fx.media, 0, 0, 30, V1, A1, false).ok);
            QVERIFY(placeMedia(fx.p, fx.s(), fx.media, 50, 0, 30, V1, A1, false).ok);
            fx.put(V2, 60, 10);
            QCOMPARE(clipsFrom(fx.s(), 40).size(), size_t(3));
            QCOMPARE(clipsFrom(fx.s(), 40, V1).size(), size_t(1));
            QCOMPARE(clipsFrom(fx.s(), 0).size(), size_t(5));
        }
    }

    void duplicateSequences() {
        Fixture fx;
        QVERIFY(placeMedia(fx.p, fx.s(), fx.media, 0, 30, 90, V1, A1, false).ok);  // linked picture and sound
        Id a = fx.s().videoTracks[0].clips.at(0).id;
        fx.put(V1, 60, 60, 120);
        addTransition(fx.p, fx.s(), a, Edge::Out, "cross_dissolve", 10);
        const Sequence& src = fx.s();
        const size_t mediaBefore = fx.p.media.size();
        std::map<Id, Id> ids;
        const Id copy = duplicateSequence(fx.p, src.id, {}, &ids);
        QVERIFY(copy && copy != fx.p.active()->id);
        const Sequence& orig = *fx.p.active();
        const Sequence& dup = *fx.p.findSequence(copy);
        QCOMPARE(dup.name, orig.name + " Copy");
        QCOMPARE(fx.p.media.size(), mediaBefore + 1);  // its bin item
        QCOMPARE(fx.p.media.back().sequenceId, copy);
        // Same timeline, fresh ids, references remapped.
        QCOMPARE(dup.videoTracks[0].clips.size(), orig.videoTracks[0].clips.size());
        QCOMPARE(dup.duration(), orig.duration());
        for (size_t i = 0; i < orig.videoTracks[0].clips.size(); ++i) {
            const Clip& o = orig.videoTracks[0].clips[i];
            const Clip& d = dup.videoTracks[0].clips[i];
            QVERIFY(d.id != o.id && ids.at(o.id) == d.id);
            QVERIFY(d.motion.id != o.motion.id);
            QCOMPARE(d.start, o.start);
        }
        const Transition& tr = dup.videoTracks[0].transitions.at(0);
        QCOMPARE(tr.clipA, ids.at(orig.videoTracks[0].transitions[0].clipA));
        QCOMPARE(tr.clipB, ids.at(orig.videoTracks[0].transitions[0].clipB));
        // Linked picture and sound stay linked to each other, not to the original's.
        const Clip& dv = dup.videoTracks[0].clips[0];
        const Clip& da = dup.audioTracks[0].clips[0];
        QVERIFY(dv.linkGroup != 0 && dv.linkGroup == da.linkGroup && dv.linkGroup != orig.videoTracks[0].clips[0].linkGroup);
        QCOMPARE(duplicateSequence(fx.p, 987654), Id(0));
    }

    void spokenSlates() {
        // A transcript of words said one after another, a third of a second each, from `at`.
        auto said = [](const char* text, double at = 0.5) {
            Transcript t;
            TranscriptSegment seg;
            double time = at;
            for (const QString& w : QString(text).split(' ', Qt::SkipEmptyParts)) {
                seg.words.push_back({time, time + 0.3, w.toStdString()});
                time += 0.35;
            }
            seg.start = at, seg.end = time;
            t.segments.push_back(seg);
            return t;
        };
        auto check = [&](const char* text, const char* scene, const char* shot, const char* take) {
            const auto s = slateFromTranscript(said(text));
            QVERIFY2(s, text);
            QCOMPARE(QString::fromStdString(s->scene), QString(scene));
            QCOMPARE(QString::fromStdString(s->shot), QString(shot));
            QCOMPARE(QString::fromStdString(s->take), QString(take));
        };
        check("Scene twelve apple, take three.", "12", "A", "3");
        check("Slate 42, take 1.", "42", "", "1");
        check("12B take 2", "12", "B", "2");
        check("Scene one hundred and four bravo, take twenty one.", "104", "B", "21");
        check("Shot C, take 4.", "", "C", "4");
        check("Okay. Scene 7 Charlie. Take 11. Action!", "7", "C", "11");
        check("scene thirty-five take two", "35", "", "2");
        // When it was said.
        QCOMPARE(slateFromTranscript(said("Rolling. Scene 3 take 1", 1.0))->at, 1.35);
        // No slate: ordinary speech, "take" without a number, or a slate called too late.
        QVERIFY(!slateFromTranscript(said("Hello and welcome to the show.")));
        QVERIFY(!slateFromTranscript(said("Let's take a break and come back.")));
        QVERIFY(!slateFromTranscript(said("Scene 4 take 2", 30.0)));
        QVERIFY(slateFromTranscript(said("Scene 4 take 2", 30.0), 40.0));
    }

    void trackAutomation() {
        // Playing a lane: Read follows it (between whole frames too); Off and Write use the fader.
        Track t;
        t.kind = TrackKind::Audio;
        t.volumeDb = -6;
        t.volumeAuto.addKey(0, -60);
        t.volumeAuto.addKey(30, 0);
        QCOMPARE(trackVolumeAt(t, 15), -30.0);
        QCOMPARE(trackVolumeAt(t, 15.5), -29.0);
        QCOMPARE(trackPanAt(t, 15), 0.0);
        t.automation = int(AutomationMode::Off);
        QCOMPARE(trackVolumeAt(t, 15), -6.0);
        t.automation = int(AutomationMode::Write);
        QCOMPARE(trackVolumeAt(t, 15), -6.0);
        t.automation = int(AutomationMode::Touch);
        QCOMPARE(trackVolumeAt(t, 15), -30.0);
        // Thinning keeps only the turns.
        std::vector<Keyframe> ramp;
        for (int i = 0; i <= 100; ++i) ramp.push_back({i, i <= 50 ? i * 0.1 : 10 - i * 0.1});
        thinKeys(ramp, 0.01);
        QCOMPARE(ramp.size(), size_t(3));
        QCOMPARE(ramp[1].t, FrameTime(50));
        // Nightly 4 Dec: a lane of 4,000 equal peaks (as a crafted AAF's gain gives) is thinned in about the time a
        // few dozen passes over its keys take, not one pass for each peak, and every key it had is still within the
        // tolerance of the keys kept.
        {
            std::vector<Keyframe> zigzag, flat;
            for (int p = 0; p < 4000; ++p)
                for (int k = 0; k < 200; ++k) {
                    const double g0 = p % 2 ? 186.0 : -60.0, g1 = p % 2 ? -60.0 : 186.0;
                    zigzag.push_back({FrameTime(p) * 200 + k, g0 + (g1 - g0) * std::sqrt(k / 200.0)});
                }
            zigzag.push_back({800000, -60.0});
            for (const Keyframe& k : zigzag) flat.push_back({k.t, 0.5});
            const std::vector<Keyframe> all = zigzag;
            // (twenty passes over as many keys: thinning a flat lane looks at each key once)
            QElapsedTimer clock;
            clock.start();
            for (int i = 0; i < 20; ++i) {
                std::vector<Keyframe> again = flat;
                thinKeys(again, 0.004);
                QCOMPARE(again.size(), size_t(2));
            }
            const qint64 twentyPasses = std::max<qint64>(1, clock.nsecsElapsed());
            clock.restart();
            thinKeys(zigzag, 0.004);
            const qint64 zigzagTook = clock.nsecsElapsed();
            QVERIFY2(zigzagTook < 20 * twentyPasses, qPrintable(QStringLiteral("%1 ms against %2 ms for twenty passes").arg(zigzagTook / 1e6).arg(twentyPasses / 1e6)));
            QVERIFY(zigzag.size() < all.size());
            double furthest = 0;
            size_t j = 0;
            for (const Keyframe& k : all) {
                while (j + 1 < zigzag.size() && zigzag[j + 1].t <= k.t) ++j;
                if (j + 1 >= zigzag.size()) continue;
                const double u = double(k.t - zigzag[j].t) / double(zigzag[j + 1].t - zigzag[j].t);
                furthest = std::max(furthest, std::fabs(k.v - (zigzag[j].v + (zigzag[j + 1].v - zigzag[j].v) * u)));
            }
            QVERIFY2(furthest <= 0.004, qPrintable(QString::number(furthest)));
        }

        // Write: from play to stop, with the level either side kept.
        {
            AutomationRecorder r(AutomationMode::Write, Param(), -6, 10);
            for (FrameTime f = 10; f <= 40; ++f) QCOMPARE(r.tick(f, f < 20 ? -6.0 : -12.0, false), f < 20 ? -6.0 : -12.0);
            QVERIFY(r.writing());
            Param lane = r.finish(40, 0.05);
            QVERIFY(lane.animated());
            QCOMPARE(lane.at(5), -6.0);
            QCOMPARE(lane.at(15), -6.0);
            QCOMPARE(lane.at(30), -12.0);
            QCOMPARE(lane.at(40), -12.0);
            QCOMPARE(lane.at(41), -6.0);
            QVERIFY(lane.keys.size() <= 6);  // thinned
        }
        // An untouched pan written flat adds no lane.
        {
            AutomationRecorder r(AutomationMode::Write, Param(), 0.25, 0);
            for (FrameTime f = 0; f < 20; ++f) r.tick(f, 0.25, false);
            const Param lane = r.finish(20, 0.005);
            QVERIFY(!lane.animated());
            QCOMPARE(lane.value, 0.25);
        }
        Param flat;
        flat.addKey(0, -10);
        flat.addKey(100, -10);
        // Latch: plays the lane until the fader moves, then writes to the stop.
        {
            AutomationRecorder r(AutomationMode::Latch, flat, 0, 0);
            for (FrameTime f = 0; f <= 60; ++f) {
                const bool held = f >= 20 && f <= 30;
                const double shown = r.tick(f, f < 20 ? 0.0 : -3.0, held);
                if (f < 20) QCOMPARE(shown, -10.0);
                else QCOMPARE(shown, -3.0);  // latched after letting go
            }
            const Param lane = r.finish(60, 0.05);
            QCOMPARE(lane.at(10), -10.0);
            QCOMPARE(lane.at(25), -3.0);
            QCOMPARE(lane.at(55), -3.0);
            QCOMPARE(lane.at(61), -10.0);
            QVERIFY(lane.keyAt(100));
        }
        // Touch: writes while held, then glides back to the lane over the glide time.
        {
            AutomationRecorder r(AutomationMode::Touch, flat, 0, 0, 10);
            for (FrameTime f = 0; f <= 60; ++f) {
                const bool held = f >= 20 && f <= 30;
                const double shown = r.tick(f, held ? -3.0 : 0.0, held);
                QCOMPARE(shown, held ? -3.0 : -10.0);
                QCOMPARE(r.writing(), held);
            }
            const Param lane = r.finish(60, 0.05);
            QCOMPARE(lane.at(19), -10.0);
            QCOMPARE(lane.at(25), -3.0);
            QCOMPARE(lane.at(30), -3.0);
            QVERIFY(lane.at(35) < -3.0 && lane.at(35) > -10.0);
            QCOMPARE(lane.at(40), -10.0);
            QCOMPARE(lane.at(60), -10.0);
        }
        // Read never writes.
        {
            AutomationRecorder r(AutomationMode::Read, flat, 0, 0);
            for (FrameTime f = 0; f < 30; ++f) QCOMPARE(r.tick(f, 5.0, true), -10.0);
            QVERIFY(!r.wrote());
            QCOMPARE(r.finish(30, 0.05), flat);
        }
        // Saved with the project.
        Project p = makeDefaultProject();
        Track& a1 = p.active()->audioTracks.at(0);
        a1.volumeAuto = flat;
        a1.panAuto.addKey(5, -0.5);
        a1.panAuto.addKey(10, 0.5);
        a1.automation = int(AutomationMode::Latch);
        Project back;
        QVERIFY(projectFromJson(projectToJson(p), back));
        QCOMPARE(back.active()->audioTracks.at(0), a1);
        QCOMPARE(back.active()->audioTracks.at(1).automation, int(AutomationMode::Read));
    }

    // A sparse positive definite matrix (a grid's Laplacian, a few rows held) factored in its envelope solves as the
    // dense Cholesky does, whichever index of an off-diagonal entry is given first and with repeated entries summed.
    void sparseCholeskySolves() {
        const int w = 9, h = 7, n = w * h;
        std::vector<SparseCholesky::Entry> entries;
        std::vector<double> dense(size_t(n) * n, 0.0);
        auto put = [&](int r, int c, double v) {
            entries.push_back({r, c, v});
            dense[size_t(r) * n + c] += v;
            if (r != c) dense[size_t(c) * n + r] += v;
        };
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const int i = y * w + x;
                for (int j : {x + 1 < w ? i + 1 : -1, y + 1 < h ? i + w : -1}) {
                    if (j < 0) continue;
                    put(i, i, 1);
                    put(j, j, 1);
                    if ((i + j) % 2) put(i, j, -1);
                    else put(j, i, -1);
                }
            }
        put(0, 0, 100);
        put(n - 1, n - 1, 50);
        put(5, 5, 0.5);
        put(5, 5, 0.5);
        std::vector<double> b(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) b[size_t(i)] = std::sin(i * 0.7) + 0.1 * i;
        std::vector<double> x = b, want = b;
        SparseCholesky f;
        QVERIFY(f.factor(n, entries));
        QVERIFY(f.stored() < size_t(n) * n / 2);
        f.solve(x);
        QVERIFY(choleskySolve(dense, n, want));
        for (int i = 0; i < n; ++i) QVERIFY(std::fabs(x[size_t(i)] - want[size_t(i)]) < 1e-9);
        // Not positive definite: refused.
        SparseCholesky g;
        QVERIFY(!g.factor(2, {{0, 0, 1}, {1, 1, 1}, {0, 1, 2}}));
    }

    void filmMixAutomation() {
        // Trim: a lane at -10 dB trimmed by -3 dB in a Trim Latch pass plays at -13 dB.
        Track t;
        t.kind = TrackKind::Audio;
        t.automation = int(AutomationMode::TrimLatch);
        t.volumeAuto.addKey(0, -10);
        t.volumeAuto.addKey(300, -10);
        QVERIFY(automationReads(montage::trackAutomation(t)) && automationWrites(montage::trackAutomation(t)));
        QCOMPARE(QString(automationModeName(montage::trackAutomation(t))), QString("Trim Latch"));
        {
            AutomationRecorder r(montage::trackAutomation(t), t.volumeTrim, t.volumeTrim.value, 0);
            for (FrameTime f = 0; f <= 120; ++f) r.tick(f, f < 20 ? 0.0 : -3.0, f >= 20 && f <= 25);
            t.volumeTrim = r.finish(120, 0.05);
        }
        QCOMPARE(trackVolumeAt(t, 10), -10.0);
        QCOMPARE(trackVolumeAt(t, 60), -13.0);
        QCOMPARE(trackVolumeAt(t, 200), -10.0);  // after the stop, as it was
        QVERIFY(trackVolumeAnimated(t));
        // Off ignores the trim; the volume lane itself is untouched.
        t.automation = int(AutomationMode::Off);
        QCOMPARE(trackVolumeAt(t, 60), t.volumeDb);
        t.automation = int(AutomationMode::Read);
        QCOMPARE(t.volumeAuto.at(60), -10.0);
        // Coalescing leaves -13 dB on the volume lane and the trim empty, heard the same at every frame and between.
        {
            const Track before = t;
            QVERIFY(coalesceTrim(t));
            QVERIFY(!hasTrim(t) && !t.volumeTrim.animated() && t.volumeTrim.value == 0);
            QCOMPARE(t.volumeAuto.at(60), -13.0);
            for (double f = 0; f <= 320; f += 0.25) QVERIFY2(std::fabs(trackVolumeAt(t, f) - trackVolumeAt(before, f)) < 1e-9, qPrintable(QString::number(f)));
            QVERIFY(!coalesceTrim(t));  // nothing left to fold
            // A trim on a track in Off is not heard, so it is not folded in.
            Track off = before;
            off.automation = int(AutomationMode::Off);
            QVERIFY(!coalesceTrim(off) && hasTrim(off));
        }
        // Coalescing a moving lane and a moving trim (and a still trim on a still fader, on a send).
        {
            Track m;
            m.kind = TrackKind::Audio;
            m.volumeAuto.addKey(0, -20);
            m.volumeAuto.addKey(100, 0);
            m.volumeTrim.addKey(30, 0);
            m.volumeTrim.addKey(50, -6);
            m.volumeTrim.addKey(70, 2);
            m.sends.push_back(Send{7, -12, false, false, {}, {}});
            m.sends.back().levelTrim.value = -2;
            const Track before = m;
            QVERIFY(coalesceTrim(m));
            for (double f = 0; f <= 150; f += 0.5) QVERIFY(std::fabs(trackVolumeAt(m, f) - trackVolumeAt(before, f)) < 1e-9);
            QCOMPARE(m.sends[0].levelDb, -14.0);
            QCOMPARE(sendLevelAt(m, m.sends[0], 10), sendLevelAt(before, before.sends[0], 10));
            // Saved with the project.
            Project p = makeDefaultProject();
            Track& a1 = p.active()->audioTracks.at(0);
            a1.volumeTrim = before.volumeTrim;
            a1.sends = before.sends;
            a1.automation = int(AutomationMode::TrimTouch);
            Bus bus;
            bus.id = 7;
            bus.volumeTrim.value = 1.5;
            bus.automation = int(AutomationMode::TrimWrite);
            p.active()->buses.push_back(bus);
            Project back;
            QVERIFY(projectFromJson(projectToJson(p), back));
            QCOMPARE(back.active()->audioTracks.at(0), a1);
            QCOMPARE(back.active()->buses.at(0), bus);
            QCOMPARE(busVolumeAt(back.active()->buses.at(0), 0), 1.5);
        }
        // Eased and held points hours apart fold in quickly, as a few points, held steps kept, eases within 0.01 dB.
        {
            Track m;
            m.kind = TrackKind::Audio;
            m.volumeAuto.addKey(0, -20);
            m.volumeAuto.keys.back().interp = Interp::Smooth;
            m.volumeAuto.addKey(10'000'000, 0);
            m.volumeTrim.addKey(5'000'000, 0);
            m.volumeTrim.keys.back().interp = Interp::Hold;
            m.volumeTrim.addKey(5'000'500, -6);
            m.volumeTrim.addKey(9'000'000, 0);
            const Track before = m;
            QElapsedTimer clock;
            clock.start();
            QVERIFY(coalesceTrim(m));
            QVERIFY2(clock.elapsed() < 1000, qPrintable(QString::number(clock.elapsed())));
            QVERIFY(m.volumeAuto.keys.size() < 400);
            for (double f : {5'000'499.0, 5'000'500.0})
                QVERIFY2(std::fabs(trackVolumeAt(m, f) - trackVolumeAt(before, f)) < 1e-9, qPrintable(QString::number(f)));
            for (double f = 0; f <= 10'000'000; f += 12'345.5)
                QVERIFY2(std::fabs(trackVolumeAt(m, f) - trackVolumeAt(before, f)) < 0.01, qPrintable(QString::number(f)));
        }
        // Trim modes write the trim and show it; what cannot be trimmed is written as in Write, Latch or Touch.
        QCOMPARE(untrimmed(AutomationMode::TrimTouch), AutomationMode::Touch);
        QCOMPARE(trimmed(AutomationMode::Write), AutomationMode::TrimWrite);
        QCOMPARE(trimmed(AutomationMode::Read), AutomationMode::TrimTouch);

        // Write To End from the playhead at -6 dB replaces everything after it and nothing before.
        Param lane;
        lane.addKey(0, -20);
        lane.addKey(50, -5);
        lane.addKey(100, -15);
        lane.addKey(200, -30);
        {
            Param w = lane;
            const auto [from, to] = writeToRange(WriteTo::End, w, 40, 40, -1, -1);
            QCOMPARE(from, FrameTime(40));
            QCOMPARE(to, FrameTime(-1));
            writeLaneValue(w, 0, from, to, -6);
            for (FrameTime f = 0; f < 40; ++f) QCOMPARE(w.at(f), lane.at(f));
            for (FrameTime f = 40; f <= 400; ++f) QCOMPARE(w.at(f), -6.0);
        }
        // Write To Start, All and Next.
        {
            Param w = lane;
            const auto [from, to] = writeToRange(WriteTo::Start, w, 70, 80, -1, -1);
            writeLaneValue(w, 0, from, to, -8);
            for (FrameTime f = 0; f <= 80; ++f) QCOMPARE(w.at(f), -8.0);
            for (FrameTime f = 81; f <= 300; ++f) QCOMPARE(w.at(f), lane.at(f));
            Param all = lane;
            const auto [a0, a1] = writeToRange(WriteTo::All, all, 70, 80, -1, -1);
            writeLaneValue(all, 0, a0, a1, -3);
            QCOMPARE(all.keys.size(), size_t(1));
            QCOMPARE(all.at(500), -3.0);
            // Next: to the point after the pass, which takes the value; the lane runs on from there.
            Param next = lane;
            const auto [n0, n1] = writeToRange(WriteTo::Next, next, 60, 70, -1, -1);
            QCOMPARE(n1, FrameTime(100));
            writeLaneValue(next, 0, n0, n1, -9);
            QCOMPARE(next.at(80), -9.0);
            QCOMPARE(next.at(100), -9.0);
            QCOMPARE(next.at(150), (-9.0 + -30.0) / 2);
            QCOMPARE(next.at(30), lane.at(30));
        }
        // A previewed -4 dB punched over In to Out changes only that range.
        {
            Param w = lane;
            const auto [from, to] = writeToRange(WriteTo::InOut, w, 0, 0, 120, 160);
            writeLaneValue(w, 0, from, to, -4);
            for (FrameTime f = 0; f <= 400; ++f)
                if (f >= 120 && f <= 160) QCOMPARE(w.at(f), -4.0);
                else QCOMPARE(w.at(f), lane.at(f));
            // On a lane with no points: the level either side stays.
            Param still;
            writeLaneValue(still, -12, 120, 160, -4);
            QCOMPARE(still.at(119), -12.0);
            QCOMPARE(still.at(140), -4.0);
            QCOMPARE(still.at(161), -12.0);
            // Without In and Out, nothing.
            QCOMPARE(writeToRange(WriteTo::InOut, w, 0, 0, -1, -1).first, FrameTime(-1));
            // A switch's points hold.
            Param mute;
            writeLaneValue(mute, 0, 10, 20, 1, true);
            QVERIFY(!laneMuted(mute, false, 9.5) && laneMuted(mute, false, 10) && laneMuted(mute, false, 20.5) && !laneMuted(mute, false, 21));
        }
        // A glide from -20 to 0 dB over 2 s is linear in dB, and the lane goes back after it (or holds).
        {
            Track g;
            g.kind = TrackKind::Audio;
            g.volumeDb = -20;
            glideLane(g.volumeAuto, g.volumeDb, 30, 90, 0);
            for (double f = 30; f <= 90; f += 0.25) {
                const double want = -20 + 20 * (f - 30) / 60;
                QVERIFY2(std::fabs(trackVolumeAt(g, f) - want) < 0.05, qPrintable(QString("%1: %2").arg(f).arg(trackVolumeAt(g, f))));
            }
            QCOMPARE(trackVolumeAt(g, 10), -20.0);
            QCOMPARE(trackVolumeAt(g, 91), -20.0);
            glideLane(g.volumeAuto, g.volumeDb, 30, 90, 0, true);
            QCOMPARE(trackVolumeAt(g, 300), 0.0);
        }

        // Capture: a snapshot of five tracks pasted 10 s later matches on every parameter.
        {
            Project p = makeDefaultProject();
            Sequence& s = *p.active();
            s.fps = Rational{30, 1};
            while (s.audioTracks.size() < 5) edit::addTrack(p, s, TrackKind::Audio);
            Bus fx;
            fx.id = p.newId();
            fx.name = "Reverb";
            s.buses.push_back(fx);
            for (size_t i = 0; i < 5; ++i) {
                Track& tr = s.audioTracks[i];
                tr.volumeAuto.addKey(0, -20 + double(i));
                tr.volumeAuto.addKey(60, -5 - double(i));
                tr.panAuto.addKey(10, -0.5);
                tr.panAuto.addKey(40, 0.25 * double(i));
                tr.volumeTrim.value = i == 2 ? -1.5 : 0;
                tr.sends.push_back(Send{fx.id, -10 - double(i), false, false, {}, {}});
                if (i == 3) {
                    tr.sends.back().levelAuto.addKey(0, -30);
                    tr.sends.back().levelAuto.addKey(60, -3);
                    tr.muteAuto.addKey(0, 0, Interp::Hold);
                    tr.muteAuto.addKey(15, 1, Interp::Hold);
                    tr.effects.push_back(makeEffect(p, "parametric_eq"));
                    tr.effects.back().params["b1_db"].addKey(0, -6);
                    tr.effects.back().params["b1_db"].addKey(60, 6);
                }
            }
            s.buses[0].volumeAuto.addKey(0, -3);
            s.buses[0].volumeAuto.addKey(60, 0);
            std::vector<Id> ids;
            for (const Track& tr : s.audioTracks) ids.push_back(tr.id);
            ids.push_back(fx.id);
            const MixSnapshot snap = captureMix(s, ids, 25);
            QCOMPARE(snap.strips.size(), size_t(6));
            QVERIFY(snap.strips[3].values.count("insert:0:parametric_eq:b1_db"));
            QCOMPARE(snap.strips[3].values.at("mute"), 1.0);
            {
                Sequence m = s;
                m.audioTracks[0].muted = true;  // a static mute is captured as muted
                QCOMPARE(captureMix(m, {m.audioTracks[0].id}, 25).strips[0].values.at("mute"), 1.0);
            }
            const Sequence before = s;
            QVERIFY(pasteMix(s, snap, 25 + 300, -1) > 0);
            MixSnapshot later = captureMix(s, ids, 325);
            later.at = snap.at;
            QCOMPARE(later, snap);
            // Before the paste, nothing changed.
            for (size_t i = 0; i < 5; ++i)
                for (FrameTime f = 0; f < 325; f += 7) QCOMPARE(s.audioTracks[i].volumeAuto.at(f), before.audioTracks[i].volumeAuto.at(f));
            // Over a range: the values there, the lanes either side as they were.
            Sequence r = before;
            QVERIFY(pasteMix(r, snap, 100, 130) > 0);
            for (size_t i = 0; i < 5; ++i) {
                QCOMPARE(r.audioTracks[i].volumeAuto.at(115), snap.strips[i].values.at("volume"));
                QCOMPARE(r.audioTracks[i].volumeAuto.at(99), before.audioTracks[i].volumeAuto.at(99));
                QCOMPARE(r.audioTracks[i].volumeAuto.at(131), before.audioTracks[i].volumeAuto.at(131));
            }

            // Copy and paste: frames 10-40 of A1 onto A2 at 100, as it was; and relative onto A3.
            const AutomationCopy c = copyAutomation(before, {before.audioTracks[0].id}, 10, 40);
            QCOMPARE(c.strips.size(), size_t(1));
            QVERIFY(c.strips[0].count("volume") && c.strips[0].count("pan") && !c.strips[0].count("mute"));
            Sequence q = before;
            QVERIFY(pasteAutomation(q, c, {q.audioTracks[1].id}, 100, false) == 2);
            for (FrameTime k = 0; k <= 30; ++k) {
                QCOMPARE(q.audioTracks[1].volumeAuto.at(100 + k), before.audioTracks[0].volumeAuto.at(10 + k));
                QCOMPARE(q.audioTracks[1].panAuto.at(100 + k), before.audioTracks[0].panAuto.at(10 + k));
            }
            QCOMPARE(q.audioTracks[1].volumeAuto.at(99), before.audioTracks[1].volumeAuto.at(99));
            QCOMPARE(q.audioTracks[1].volumeAuto.at(131), before.audioTracks[1].volumeAuto.at(131));
            const AutomationCopy v = copyAutomation(before, {before.audioTracks[0].id}, 10, 40, {"volume"});
            QVERIFY(pasteAutomation(q, v, {q.audioTracks[2].id}, 200, true) == 1);
            for (FrameTime k = 0; k <= 30; ++k) {
                const double moved = before.audioTracks[0].volumeAuto.at(10 + k) - before.audioTracks[0].volumeAuto.at(10);
                QVERIFY(std::fabs(q.audioTracks[2].volumeAuto.at(200 + k) - (before.audioTracks[2].volumeAuto.at(200 + k) + moved)) < 1e-9);
            }
            // A send's lane goes to a track that feeds the same bus, an insert's to the same effect in the same place.
            const AutomationCopy sends = copyAutomation(before, {before.audioTracks[3].id}, 0, 60);
            QVERIFY(sends.strips[0].count("send:" + std::to_string(fx.id)) && sends.strips[0].count("insert:0:parametric_eq:b1_db"));
            Sequence u = before;
            QCOMPARE(pasteAutomation(u, sends, {u.audioTracks[4].id}, 0, false), 4);  // volume, pan, mute and the send, not the EQ it lacks
        }
    }

    void clipMarkers() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        s.fps = Rational{30, 1};
        Clip c = makeGeneratorClip(p, "color", 100);
        c.start = 50;
        edit::overwrite(p, s, {TrackKind::Video, 0}, c);
        const Id id = s.videoTracks[0].clips.front().id;
        auto clip = [&]() -> Clip& { return *edit::clipById(s, id); };
        // On the moment of the source shown at frame 80: 30 frames into the clip.
        QVERIFY(edit::addClipMarker(s, id, 80, Marker{0, 0, "Look", "", 0}));
        QVERIFY(!edit::addClipMarker(s, id, 10, Marker{}));  // not on the clip
        QCOMPARE(clip().markers.size(), size_t(1));
        QCOMPARE(clip().markers[0].t, FrameTime(30));
        QCOMPARE(clip().markerFrame(clip().markers[0]), FrameTime(80));
        // It travels with the clip, stays on its moment through a head trim, and hides when trimmed off.
        clip().start = 200;
        QCOMPARE(clip().markerFrame(clip().markers[0]), FrameTime(230));
        clip().sourceIn = 10, clip().start = 210, clip().duration = 90;
        QCOMPARE(clip().markerFrame(clip().markers[0]), FrameTime(230));
        clip().sourceIn = 40, clip().start = 240, clip().duration = 60;
        QCOMPARE(clip().markerFrame(clip().markers[0]), FrameTime(-1));
        // Speed and reverse.
        clip().sourceIn = 0, clip().start = 0, clip().duration = 50, clip().speed = 2;
        QCOMPARE(clip().markerFrame(clip().markers[0]), FrameTime(15));
        clip().speed = 1, clip().duration = 100, clip().reverse = true;
        QCOMPARE(clip().markerFrame(clip().markers[0]), FrameTime(69));
        clip().reverse = false;
        // A split: both halves keep it, only the half showing its moment shows it.
        QVERIFY(edit::razor(p, s, {TrackKind::Video, 0}, 20).ok);
        const auto& halves = s.videoTracks[0].clips;
        QCOMPARE(halves.size(), size_t(2));
        QCOMPARE(halves[0].markerFrame(halves[0].markers.at(0)), FrameTime(-1));
        QCOMPARE(halves[1].markerFrame(halves[1].markers.at(0)), FrameTime(30));
        // Removed where it shows; a second one at the same moment replaces the first.
        const Id second = halves[1].id;
        QVERIFY(edit::addClipMarker(s, second, 30, Marker{0, 0, "Again", "", 3}));
        QCOMPARE(edit::clipById(s, second)->markers.size(), size_t(1));
        QCOMPARE(QString::fromStdString(edit::clipById(s, second)->markers[0].name), QString("Again"));
        QVERIFY(edit::addClipMarker(s, second, 40, Marker{0, 5, "Chorus", "a note", 0, true}));
        QVERIFY(!edit::removeClipMarkerAt(s, second, 41));
        // Saved with the project.
        Project back;
        QVERIFY(projectFromJson(projectToJson(p), back));
        QCOMPARE(back.active()->videoTracks[0].clips[1].markers, edit::clipById(s, second)->markers);
        // OpenTimelineIO keeps them on the clip (and chapter markers as chapters).
        s.markers.push_back(Marker{5, 0, "Part 1", "", 0, true});
        Project otio = makeDefaultProject();
        const ImportResult r = importOtio(otio, exportOtio(p, s));
        QVERIFY2(r.ok, r.error.c_str());
        const Sequence& imported = *otio.active();
        QCOMPARE(imported.videoTracks.at(0).clips.at(1).markers, edit::clipById(s, second)->markers);
        QVERIFY(imported.markers.at(0).chapter);
        // FCPXML: clip markers inside their clip, chapter markers as chapter-marker, read back as chapters.
        const std::string fcpx = exportFcpXml(p, s);
        QVERIFY(fcpx.find("<chapter-marker") != std::string::npos);
        QVERIFY(fcpx.find("value=\"Again\"") != std::string::npos);
        Project fromXml = makeDefaultProject();
        const ImportResult rx = importXmlTimeline(fromXml, fcpx);
        QVERIFY2(rx.ok, rx.error.c_str());
        const auto& xm = fromXml.active()->markers;
        QVERIFY(std::any_of(xm.begin(), xm.end(), [](const Marker& m) { return m.chapter && m.name == "Part 1" && m.t == 5; }));
        QVERIFY(edit::removeClipMarkerAt(s, second, 40));
        QCOMPARE(edit::clipById(s, second)->markers.size(), size_t(1));
    }

    void interpretationPaths() {
        // Carried after the file name, read back the same; empty when nothing is overridden.
        Interpretation i;
        QVERIFY(i.empty() && i.timeScale() == 1.0);
        QCOMPARE(interpretedPath("/f/clip.mov", i), std::string("/f/clip.mov"));
        i.fps = Rational{24000, 1001};
        i.fileFps = Rational{25, 1};
        i.par = 1.5;
        i.alpha = "premultiplied";
        i.fields = "lower";
        i.keepPitch = true;
        const std::string path = interpretedPath("/f/clip.mov", i);
        QVERIFY(path.rfind("/f/clip.mov\x1d", 0) == 0);
        QVERIFY(path.find('/', path.find('\x1d')) == std::string::npos && path.find('-') == std::string::npos);  // no "/" or "-" after the name
        Interpretation back;
        QVERIFY(parseInterpretation(path, back));
        QVERIFY(back == i);
        QVERIFY(std::fabs(back.timeScale() - 24000.0 / 1001 / 25) < 1e-12);
        QCOMPARE(uninterpretedPath(path), std::string("/f/clip.mov"));
        // Replaced, not stacked; and gone when emptied.
        Interpretation par;
        par.par = 2;
        QCOMPARE(interpretedPath(path, par), std::string("/f/clip.mov\x1dpar=2"));
        QCOMPARE(interpretedPath(path, Interpretation{}), std::string("/f/clip.mov"));
        // The same rate as the file's is no conform; "straight" alpha is the file's own.
        Interpretation same;
        same.fps = same.fileFps = Rational{30, 1};
        same.alpha = "straight";
        QVERIFY(!same.conformed());
        QCOMPARE(interpretedPath("/a.mov", same), std::string("/a.mov"));
        QVERIFY(!parseInterpretation("/a.mov", back) && back.empty());
        QVERIFY(!parseInterpretation("/a.mov\x1d" "alpha=sideways;fields=diagonal", back));  // unknown choices ignored
        QVERIFY(validAlphaMode("invert") && !validAlphaMode("sideways") && validFieldOrder("upper") && !validFieldOrder("left"));
        // On a media item, and through a project file.
        Project p = makeDefaultProject();
        MediaItem m;
        m.id = p.newId();
        m.path = interpretedPath("/footage/a.mov", par);
        p.media.push_back(m);
        QCOMPARE(interpretationOf(p.media.back()).par, 2.0);
        const QString file = QDir::temp().filePath("interpretation-test.montage");
        QVERIFY(saveProject(p, file.toStdString()));
        Project loaded;
        QVERIFY(loadProject(file.toStdString(), loaded));
        QCOMPARE(loaded.media.back().path, m.path);
        QFile::remove(file);
    }

    void ambisonicsMaths() {
        auto near = [](double a, double b, double tol = 1e-4) { return std::fabs(a - b) < tol; };
        // A sound from the left: W 1, Y 1 (Y points left); from above: Z 1; focus 0 is heard all round.
        auto g = foaEncode(-90, 0);
        QVERIFY(near(g[0], 1) && near(g[1], 1) && near(g[2], 0) && near(g[3], 0));
        g = foaEncode(0, 90);
        QVERIFY(near(g[2], 1) && near(g[3], 0));
        g = foaEncode(30, 0, 0);
        QVERIFY(near(g[0], 1) && near(g[1], 0) && near(g[3], 0));
        // The view turned right brings a sound on the right to the front; tilted up, one above; rolled clockwise, a
        // sound on the right is now above.
        auto turned = [&](double angle, double el, double yaw, double pitch, double roll) {
            auto v = foaEncode(angle, el);
            foaRotate(foaRotation(yaw, pitch, roll), v.data());
            return v;
        };
        g = turned(90, 0, 90, 0, 0);
        QVERIFY2(near(g[3], 1) && near(g[1], 0), qPrintable(QString("%1 %2").arg(g[3]).arg(g[1])));
        g = turned(0, 90, 0, 90, 0);
        QVERIFY(near(g[3], 1) && near(g[2], 0));
        g = turned(90, 0, 0, 0, 90);
        QVERIFY(near(g[2], 1) && near(g[1], 0));
        // Yaw then pitch: a sound 90° right and 45° up, looked at directly.
        g = turned(90, 45, 90, 45, 0);
        QVERIFY(near(g[3], 1, 1e-3));
        QVERIFY(foaRotation(0, 0, 0).identity && !foaRotation(1, 0, 0).identity);
        // Two virtual cardioids: louder on the side the sound comes from, equal from the front.
        float l, r;
        g = foaEncode(-90, 0);
        foaDecodeStereo(g.data(), l, r);
        QVERIFY(l > 4 * r);
        g = foaEncode(0, 0);
        foaDecodeStereo(g.data(), l, r);
        QVERIFY(near(l, r) && l > 0.5f);
        // Binaurally, a click from the left reaches the left ear first and louder.
        AmbisonicBinaural bin(1, 48000);
        std::vector<float> in(size_t(512) * 4, 0.0f), out(size_t(512) * 2);
        g = foaEncode(-90, 0);
        for (int k = 0; k < 4; ++k) in[size_t(10) * 4 + size_t(k)] = g[size_t(k)];
        bin.process(in.data(), 512, out.data());
        int peakL = 0, peakR = 0;
        double eL = 0, eR = 0;
        for (int i = 0; i < 512; ++i) {
            if (std::fabs(out[size_t(i) * 2]) > std::fabs(out[size_t(peakL) * 2])) peakL = i;
            if (std::fabs(out[size_t(i) * 2 + 1]) > std::fabs(out[size_t(peakR) * 2 + 1])) peakR = i;
            eL += out[size_t(i) * 2] * out[size_t(i) * 2];
            eR += out[size_t(i) * 2 + 1] * out[size_t(i) * 2 + 1];
        }
        QVERIFY2(peakR - peakL >= 15 && peakR - peakL <= 40 && eL > 2 * eR, qPrintable(QString("%1 %2 %3 %4").arg(peakL).arg(peakR).arg(eL).arg(eR)));
        // From the front, the ears agree.
        bin.reset();
        std::fill(in.begin(), in.end(), 0.0f);
        g = foaEncode(0, 0);
        for (int k = 0; k < 4; ++k) in[size_t(10) * 4 + size_t(k)] = g[size_t(k)];
        bin.process(in.data(), 512, out.data());
        for (int i = 0; i < 512; ++i) QVERIFY(near(out[size_t(i) * 2], out[size_t(i) * 2 + 1], 1e-5));
        // The ambisonic layout: four channels, sounds placed by direction, heard as stereo when folded.
        QVERIFY(ambisonicLayout("ambix") && !ambisonicLayout("5.1"));
        QCOMPARE(layoutChannels("ambix"), 4);
        QVERIFY(std::find(audioLayouts().begin(), audioLayouts().end(), "ambix") != audioLayouts().end());
        const auto pg = panGains("ambix", -90, 1, 0);
        QVERIFY(pg.size() == 4 && near(pg[0], 1) && near(pg[1], 1) && near(pg[3], 0));
        QVERIFY(near(panGains("ambix", 0, 1, 1)[2], 1));   // overhead
        QVERIFY(near(panGains("ambix", -90, 0, 0)[1], 0));  // in the middle: all round
        // A stereo track's two channels go into the field 3 dB down at any width (both always add in W), where the
        // speaker layouts keep them whole when wide.
        for (double width : {0.0, 1.0}) {
            const SurroundGains sg = surroundGains("ambix", SurroundPan{0, 1, width, -100, 0, false});
            QVERIFY(near(sg.left[0], float(std::sqrt(0.5))) && near(sg.right[0], float(std::sqrt(0.5))));
        }
        QVERIFY(near(surroundGains("5.1", SurroundPan{0, 1, 1, -100, 0, false}).left[0], 1));
        float field[4] = {1, 1, 0, 0}, st[2];
        downmixToStereo("ambix", field, 1, st);
        QVERIFY(st[0] > 4 * st[1]);
        QVERIFY(!immersiveLayout("ambix"));
        // Saved and loaded: the sequence's layout and a media item's ambisonic order.
        Project p = makeDefaultProject();
        p.active()->audioLayout = "ambix";
        MediaItem m;
        m.id = p.newId();
        m.kind = MediaKind::Audio;
        m.path = "/f/field.wav";
        m.ambisonic = 1;
        p.media.push_back(m);
        const QString file = QDir::temp().filePath("ambisonic-test.montage");
        QVERIFY(saveProject(p, file.toStdString()));
        Project loaded;
        QVERIFY(loadProject(file.toStdString(), loaded));
        QCOMPARE(loaded.active()->audioLayout, std::string("ambix"));
        QCOMPARE(loaded.media.back().ambisonic, 1);
        QFile::remove(file);
        // The Ambisonics effect: no turn, follows the view, heard binaurally.
        const Effect e = makeEffect(p, "ambisonics");
        QVERIFY(e.p("yaw", 0, 9) == 0 && e.p("follow_view", 0, 0) == 1 && e.p("decode", 0, 9) == 0);
    }

    void higherOrderAmbisonics() {
        auto near = [](double a, double b, double tol = 1e-4) { return std::fabs(a - b) < tol; };
        QCOMPARE(ambisonicChannels(3), 16);
        // A file is played at the order marked, no higher than its channels hold (so the sound decoded ahead is the
        // one the mixer reads), and not as a field under four channels.
        QCOMPARE(playedAmbisonicOrder(3, 9), 2);
        QCOMPARE(playedAmbisonicOrder(1, 16), 1);
        QCOMPARE(playedAmbisonicOrder(5, 16), 3);
        QCOMPARE(playedAmbisonicOrder(1, 2), 0);
        QCOMPARE(playedAmbisonicOrder(0, 4), 0);
        QCOMPARE(ambisonicOrderForChannels(3), 0);
        QCOMPARE(ambisonicOrderForChannels(8), 1);
        QCOMPARE(ambisonicOrderForChannels(9), 2);
        QCOMPARE(ambisonicOrderForChannels(16), 3);
        // The harmonics are SN3D: over the sphere each one's mean square is 1/(2l + 1), and they are orthogonal (Lebedev's
        // 50 directions integrate them exactly).
        const auto& dirs = binauralDirections();
        QCOMPARE(int(dirs.size()), 50);
        double gram[16][16] = {};
        for (size_t k = 0; k < dirs.size(); ++k) {
            const double w = k < 6 ? 0.0126984126984127 : k < 18 ? 0.02257495590828924 : k < 26 ? 0.02109375 : 0.02017333553791887;
            float h[16];
            ambisonicEncode(3, dirs[k][0], dirs[k][1], h);
            for (int a = 0; a < 16; ++a)
                for (int b = 0; b < 16; ++b) gram[a][b] += w * h[a] * h[b];
        }
        for (int a = 0; a < 16; ++a)
            for (int b = 0; b < 16; ++b) {
                const int l = int(std::sqrt(a + 0.5));
                QVERIFY2(near(gram[a][b], a == b ? 1.0 / (2 * l + 1) : 0.0, 1e-5), qPrintable(QString("%1 %2 %3").arg(a).arg(b).arg(gram[a][b])));
            }
        // First order is foaEncode; focus 0 leaves only W.
        float h[16];
        ambisonicEncode(3, 40, 20, h);
        const auto f = foaEncode(40, 20);
        for (int k = 0; k < 4; ++k) QVERIFY(near(h[k], f[size_t(k)]));
        ambisonicEncode(3, 40, 20, h, 0);
        QVERIFY(near(h[0], 1) && near(h[5], 0) && near(h[12], 0));
        // Turning a field is the same as encoding the turned direction, to every order.
        for (int order = 1; order <= 3; ++order)
            for (const auto& [yaw, pitch, roll] : std::vector<std::array<double, 3>>{{90, 0, 0}, {30, 45, 0}, {-120, -30, 60}, {170, 80, -45}}) {
                const FoaRotation turn = foaRotation(yaw, pitch, roll);
                const AmbisonicRotation r = ambisonicRotation(order, turn);
                for (const auto& [angle, el] : std::vector<std::array<double, 2>>{{0, 0}, {-90, 10}, {135, -40}, {20, 70}}) {
                    float field[16], first[4];
                    ambisonicEncode(order, angle, el, field);
                    std::copy_n(field, 4, first);
                    ambisonicRotate(r, field);
                    foaRotate(turn, first);
                    const double az = -std::atan2(first[1], first[3]) * 180 / M_PI, up = std::asin(std::clamp<double>(first[2], -1, 1)) * 180 / M_PI;
                    float want[16];
                    ambisonicEncode(order, az, up, want);
                    for (int k = 0; k < ambisonicChannels(order); ++k) QVERIFY2(near(field[k], want[k], 1e-4), qPrintable(QString("o%1 ch%2").arg(order).arg(k)));
                }
            }
        // The layouts: 9 and 16 channels, metered by W, panned by direction to their order, folded from first order.
        QCOMPARE(ambisonicOrder("ambix3"), 3);
        QCOMPARE(ambisonicOrder("ambix"), 1);
        QCOMPARE(ambisonicOrder("7.1.4"), 0);
        QCOMPARE(ambisonicLayoutFor(2), std::string("ambix2"));
        QCOMPARE(layoutChannels("ambix2"), 9);
        QCOMPARE(layoutChannels("ambix3"), 16);
        QVERIFY(ambisonicLayout("ambix3") && !immersiveLayout("ambix3"));
        QVERIFY(layoutSpeakers("ambix3")[0].loudnessWeight == 1 && layoutSpeakers("ambix3")[15].loudnessWeight == 0);
        const auto pg = panGains("ambix3", -90, 1, 0);
        ambisonicEncode(3, -90, 0, h);
        QCOMPARE(int(pg.size()), 16);
        for (int k = 0; k < 16; ++k) QVERIFY(near(pg[size_t(k)], h[k]));
        std::vector<float> field(16 * 2, 0.0f), st(4);
        ambisonicEncode(3, -90, 0, field.data());
        ambisonicEncode(3, 90, 0, field.data() + 16);
        downmixToStereo("ambix3", field.data(), 2, st.data());
        QVERIFY(st[0] > 4 * st[1] && st[3] > 4 * st[2]);
        // AllRAD onto 7.1.4: a sound at a speaker is loudest there, nothing goes to the LFE, a sound keeps about its
        // power all round, and one from below fades.
        const auto& sp = layoutSpeakers("7.1.4");
        for (int order = 1; order <= 3; ++order) {
            const std::vector<float>& dec = layoutDecoder("7.1.4", order);
            const int nch = ambisonicChannels(order);
            QCOMPARE(int(dec.size()), int(sp.size()) * nch);
            auto heard = [&](double angle, double el) {
                float x[16];
                ambisonicEncode(order, angle, el, x);
                std::vector<double> out(sp.size(), 0.0);
                for (size_t s = 0; s < sp.size(); ++s)
                    for (int k = 0; k < nch; ++k) out[s] += dec[s * size_t(nch) + size_t(k)] * x[k];
                return out;
            };
            for (size_t s = 0; s < sp.size(); ++s) {
                if (sp[s].lfe) continue;
                const auto out = heard(sp[s].angle, sp[s].elevation);
                const size_t loudest = size_t(std::max_element(out.begin(), out.end()) - out.begin());
                QVERIFY2(loudest == s, qPrintable(QString("order %1 speaker %2 loudest %3").arg(order).arg(sp[s].name).arg(sp[loudest].name)));
            }
            for (size_t s = 0; s < sp.size(); ++s)
                if (sp[s].lfe)
                    for (int k = 0; k < nch; ++k) QCOMPARE(dec[s * size_t(nch) + size_t(k)], 0.0f);
            for (const auto& [angle, el] : std::vector<std::array<double, 2>>{{0, 0}, {-90, 0}, {150, 0}, {60, 45}}) {
                double power = 0;
                for (double v : heard(angle, el)) power += v * v;
                QVERIFY2(power > 0.5 && power < 2.0, qPrintable(QString("order %1 at %2,%3: %4").arg(order).arg(angle).arg(el).arg(power)));
            }
            double below = 0;
            for (double v : heard(0, -80)) below += v * v;
            // (First order is too broad to fade much.)
            QVERIFY2(below < (order == 1 ? 0.9 : 0.5), qPrintable(QString("order %1 below %2").arg(order).arg(below)));
        }
        // Ear-level 5.1: what is overhead is spread over the ring; stereo and ambisonic layouts have no decoder.
        {
            const std::vector<float>& dec = layoutDecoder("5.1", 3);
            float x[16];
            ambisonicEncode(3, 0, 90, x);
            int heardBy = 0;
            for (size_t s = 0; s < 6; ++s) {
                double v = 0;
                for (int k = 0; k < 16; ++k) v += dec[s * 16 + size_t(k)] * x[k];
                if (v > 0.1) ++heardBy;
            }
            QCOMPARE(heardBy, 5);
            QVERIFY(layoutDecoder("stereo", 1).empty() && layoutDecoder("ambix", 1).empty());
        }
        // Binaurally to third order: from the left, the left ear first and louder; from the front, the ears agree; a
        // higher order's image is sharper (more of it in the near ear).
        double ratio[4] = {};
        for (int order = 1; order <= 3; ++order) {
            AmbisonicBinaural bin(order, 48000);
            QCOMPARE(bin.order(), order);
            QVERIFY(bin.hrirs() && bin.hrirs()->directions.size() == dirs.size());
            const int nch = ambisonicChannels(order);
            std::vector<float> in(size_t(512) * size_t(nch), 0.0f), out(size_t(512) * 2);
            ambisonicEncode(order, -90, 0, &in[size_t(10) * size_t(nch)]);
            bin.process(in.data(), 512, out.data());
            int peakL = 0, peakR = 0;
            double eL = 0, eR = 0;
            for (int i = 0; i < 512; ++i) {
                if (std::fabs(out[size_t(i) * 2]) > std::fabs(out[size_t(peakL) * 2])) peakL = i;
                if (std::fabs(out[size_t(i) * 2 + 1]) > std::fabs(out[size_t(peakR) * 2 + 1])) peakR = i;
                eL += out[size_t(i) * 2] * out[size_t(i) * 2];
                eR += out[size_t(i) * 2 + 1] * out[size_t(i) * 2 + 1];
            }
            QVERIFY2(peakR - peakL >= 10 && eL > 2 * eR, qPrintable(QString("order %1: %2 %3 %4 %5").arg(order).arg(peakL).arg(peakR).arg(eL).arg(eR)));
            ratio[order] = eL / eR;
            bin.reset();
            std::fill(in.begin(), in.end(), 0.0f);
            ambisonicEncode(order, 0, 0, &in[size_t(10) * size_t(nch)]);
            bin.process(in.data(), 512, out.data());
            for (int i = 0; i < 512; ++i) QVERIFY(near(out[size_t(i) * 2], out[size_t(i) * 2 + 1], 1e-5));
        }
        QVERIFY(ratio[3] > ratio[1]);
        // Every order as loud in a diffuse field: half its power at each ear.
        for (int order = 1; order <= 3; ++order) {
            const int nch = ambisonicChannels(order);
            double energy = 0;
            for (size_t k = 0; k < dirs.size(); ++k) {
                AmbisonicBinaural bin(order, 48000);
                std::vector<float> in(size_t(256) * size_t(nch), 0.0f), out(size_t(256) * 2);
                ambisonicEncode(order, dirs[k][0], dirs[k][1], in.data());
                bin.process(in.data(), 256, out.data());
                const double w = k < 6 ? 0.0126984126984127 : k < 18 ? 0.02257495590828924 : k < 26 ? 0.02109375 : 0.02017333553791887;
                for (float v : out) energy += w * v * v;
            }
            QVERIFY2(near(energy, 1, 1e-3), qPrintable(QString("order %1: %2").arg(order).arg(energy)));
        }
        // Processed in pieces as at once (the history carries over).
        {
            AmbisonicBinaural a(2, 48000), b(2, 48000);
            std::vector<float> in(size_t(300) * 9), whole(600), parts(600);
            for (size_t i = 0; i < in.size(); ++i) in[i] = float(std::sin(double(i) * 0.37));
            a.process(in.data(), 300, whole.data());
            b.process(in.data(), 100, parts.data());
            b.process(in.data() + 900, 200, parts.data() + 200);
            for (size_t i = 0; i < 600; ++i) QVERIFY(near(whole[i], parts[i], 1e-5));
        }
        // Responses for another rate are not used at this one (the spherical head is).
        auto other = sphericalHeadHrirs(44100);
        QCOMPARE(AmbisonicBinaural(1, 48000, other).hrirs()->sampleRate, 48000.0);
        QCOMPARE(sphericalHeadHrirs(44100).get(), other.get());  // made once
    }

    void fifthOrderAmbisonics() {
        auto near = [](double a, double b, double tol = 1e-4) { return std::fabs(a - b) < tol; };
        // 25 and 36 channels hold fourth and fifth order; a file is played no higher than fifth.
        QCOMPARE(kMaxAmbisonicOrder, 5);
        QCOMPARE(ambisonicChannels(4), 25);
        QCOMPARE(ambisonicChannels(5), 36);
        QCOMPARE(ambisonicOrderForChannels(24), 3);
        QCOMPARE(ambisonicOrderForChannels(25), 4);
        QCOMPARE(ambisonicOrderForChannels(36), 5);
        QCOMPARE(ambisonicOrderForChannels(49), 5);
        QCOMPARE(playedAmbisonicOrder(5, 36), 5);
        QCOMPARE(playedAmbisonicOrder(5, 30), 4);
        QCOMPARE(playedAmbisonicOrder(7, 64), 5);
        // The first three orders are what they were (written out), to the last bit; fourth and fifth agree with their
        // closed forms (SN3D, no Condon-Shortley phase).
        for (const auto& [angle, el] : std::vector<std::array<double, 2>>{{0, 0}, {37, 12}, {-120, -50}, {175, 81}, {0, 90}}) {
            float h5[36], h3[16];
            ambisonicEncode(5, angle, el, h5);
            ambisonicEncode(3, angle, el, h3);
            for (int k = 0; k < 16; ++k) QCOMPARE(h5[k], h3[k]);
            const double az = -angle * M_PI / 180, e = el * M_PI / 180;
            const double x = std::cos(az) * std::cos(e), y = std::sin(az) * std::cos(e), z = std::sin(e);
            // (x + iy)^4 and ^5, as real and imaginary parts.
            double re4 = 1, im4 = 0;
            for (int i = 0; i < 4; ++i) std::tie(re4, im4) = std::make_pair(re4 * x - im4 * y, im4 * x + re4 * y);
            const double re5 = re4 * x - im4 * y, im5 = im4 * x + re4 * y;
            QVERIFY(near(h5[20], (35 * std::pow(z, 4) - 30 * z * z + 3) / 8));
            QVERIFY(near(h5[16], std::sqrt(35.0 / 64) * im4));
            QVERIFY(near(h5[24], std::sqrt(35.0 / 64) * re4));
            QVERIFY(near(h5[30], (63 * std::pow(z, 5) - 70 * std::pow(z, 3) + 15 * z) / 8));
            QVERIFY(near(h5[35], std::sqrt(63.0 / 128) * re5));
            QVERIFY(near(h5[25], std::sqrt(63.0 / 128) * im5));
            QVERIFY(near(h5[31], std::sqrt(15.0) / 8 * x * (21 * std::pow(z, 4) - 14 * z * z + 1)));
        }
        // SN3D over the sphere to fifth order: each harmonic's mean square 1/(2l + 1), all orthogonal (Lebedev's 50
        // directions are exact to degree 11).
        const auto& dirs = binauralDirections();
        std::vector<double> gram(36 * 36, 0.0);
        for (size_t k = 0; k < dirs.size(); ++k) {
            const double w = k < 6 ? 0.0126984126984127 : k < 18 ? 0.02257495590828924 : k < 26 ? 0.02109375 : 0.02017333553791887;
            float h[36];
            ambisonicEncode(5, dirs[k][0], dirs[k][1], h);
            for (int a = 0; a < 36; ++a)
                for (int b = 0; b < 36; ++b) gram[size_t(a * 36 + b)] += w * h[a] * h[b];
        }
        for (int a = 0; a < 36; ++a)
            for (int b = 0; b < 36; ++b) {
                const int l = int(std::sqrt(a + 0.5));
                QVERIFY2(near(gram[size_t(a * 36 + b)], a == b ? 1.0 / (2 * l + 1) : 0.0, 1e-5),
                         qPrintable(QString("%1 %2 %3").arg(a).arg(b).arg(gram[size_t(a * 36 + b)])));
            }
        // Focus scales order l by focus^l.
        {
            float full[36], half[36];
            ambisonicEncode(5, 40, 20, full);
            ambisonicEncode(5, 40, 20, half, 0.5);
            for (int k = 0; k < 36; ++k) QVERIFY(near(half[k], full[k] * std::pow(0.5, int(std::sqrt(k + 0.5)))));
        }
        // Turning a fourth- or fifth-order field is encoding the turned direction.
        for (int order = 4; order <= 5; ++order)
            for (const auto& [yaw, pitch, roll] : std::vector<std::array<double, 3>>{{90, 0, 0}, {30, 45, 0}, {-120, -30, 60}, {170, 80, -45}}) {
                const FoaRotation turn = foaRotation(yaw, pitch, roll);
                const AmbisonicRotation r = ambisonicRotation(order, turn);
                QCOMPARE(r.order, order);
                for (const auto& [angle, el] : std::vector<std::array<double, 2>>{{0, 0}, {-90, 10}, {135, -40}, {20, 70}}) {
                    float field[36], first[4];
                    ambisonicEncode(order, angle, el, field);
                    std::copy_n(field, 4, first);
                    ambisonicRotate(r, field);
                    foaRotate(turn, first);
                    const double az = -std::atan2(first[1], first[3]) * 180 / M_PI, up = std::asin(std::clamp<double>(first[2], -1, 1)) * 180 / M_PI;
                    float want[36];
                    ambisonicEncode(order, az, up, want);
                    for (int k = 0; k < ambisonicChannels(order); ++k)
                        QVERIFY2(near(field[k], want[k], 2e-4), qPrintable(QString("o%1 ch%2 %3 %4").arg(order).arg(k).arg(field[k]).arg(want[k])));
                }
            }
        // The layouts: 25 and 36 channels named by ACN number, metered by W, panned to their order, folded from first.
        QCOMPARE(ambisonicOrder("ambix4"), 4);
        QCOMPARE(ambisonicOrder("ambix5"), 5);
        QCOMPARE(ambisonicLayoutFor(5), std::string("ambix5"));
        QCOMPARE(ambisonicLayoutFor(9), std::string("ambix5"));
        QCOMPARE(layoutChannels("ambix4"), 25);
        QCOMPARE(layoutChannels("ambix5"), 36);
        QVERIFY(std::find(audioLayouts().begin(), audioLayouts().end(), "ambix5") != audioLayouts().end());
        QCOMPARE(QString(layoutSpeakers("ambix5")[35].name), QString("ACN35"));
        QCOMPARE(QString(layoutSpeakers("ambix5")[3].name), QString("X"));
        QVERIFY(layoutSpeakers("ambix5")[0].loudnessWeight == 1 && layoutSpeakers("ambix5")[35].loudnessWeight == 0);
        QVERIFY(ambisonicLayout("ambix5") && !immersiveLayout("ambix5") && layoutDecoder("ambix5", 5).empty());
        {
            const auto pg = panGains("ambix5", 60, 1, 0);
            float h[36];
            ambisonicEncode(5, 60, 0, h);
            QCOMPARE(int(pg.size()), 36);
            for (int k = 0; k < 36; ++k) QVERIFY(near(pg[size_t(k)], h[k]));
            std::vector<float> field(36 * 2, 0.0f), st(4);
            ambisonicEncode(5, -90, 0, field.data());
            ambisonicEncode(5, 90, 0, field.data() + 36);
            downmixToStereo("ambix5", field.data(), 2, st.data());
            QVERIFY(st[0] > 4 * st[1] && st[3] > 4 * st[2]);
        }
        // A fifth-order source panned round a ring of twelve speakers (every 30°), every 5°: the loudest speaker is
        // the nearest, the energy points at the source within 2°, and at least 93 % of it (94 % measured) is within
        // the order's spread of it (max-rE: 137.9° / (N + 1.51), 21° at fifth order) and half the speakers' spacing;
        // a lower order spreads wider (third 90 %, first 69 %).
        std::vector<std::array<double, 2>> ring;
        for (int s = 0; s < 12; ++s) ring.push_back({s <= 6 ? 30.0 * s : 30.0 * s - 360, 0});
        QString wrong;  // (a lambda that returns a value cannot QVERIFY)
        auto within = [&](int order) {
            const std::vector<float> dec = allradDecoder(order, ring, std::vector<bool>(12, false));
            const int nch = ambisonicChannels(order);
            const double spread = 137.9 / (order + 1.51) + 15;
            double worst = 1;
            for (int a = -180; a < 180; a += 5) {
                float x[36];
                ambisonicEncode(order, a, 0, x);
                double total = 0, inside = 0, loudest = -1e9, ex = 0, ey = 0;
                int at = -1;
                for (int s = 0; s < 12; ++s) {
                    double v = 0;
                    for (int k = 0; k < nch; ++k) v += dec[size_t(s * nch + k)] * x[k];
                    total += v * v;
                    double d = std::fabs(ring[size_t(s)][0] - a);
                    d = std::min(d, 360 - d);
                    if (d <= spread) inside += v * v;
                    if (v > loudest) loudest = v, at = s;
                    ex += v * v * std::cos(ring[size_t(s)][0] * M_PI / 180), ey += v * v * std::sin(ring[size_t(s)][0] * M_PI / 180);
                }
                // The energy's direction is the source's.
                double off = std::fabs(std::atan2(ey, ex) * 180 / M_PI - a);
                off = std::min(off, 360 - off);
                if (order == 5 && off > 2) wrong += QString("at %1 energy towards %2; ").arg(a).arg(std::atan2(ey, ex) * 180 / M_PI);
                double d = std::fabs(ring[size_t(at)][0] - a);
                d = std::min(d, 360 - d);
                if (order == 5 && (d > 15 + 1e-9 || total < 0.5 || total > 2))
                    wrong += QString("at %1 loudest %2 power %3; ").arg(a).arg(ring[size_t(at)][0]).arg(total);
                worst = std::min(worst, inside / total);
            }
            return worst;
        };
        const double fifth = within(5), third = within(3), first = within(1);
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong));
        QVERIFY2(fifth > 0.93, qPrintable(QString::number(fifth)));
        QVERIFY2(fifth > third && third > first, qPrintable(QString("%1 %2 %3").arg(fifth).arg(third).arg(first)));
        // AllRAD onto 7.1.4 at fourth and fifth order: a sound at a speaker is loudest there, the LFE silent, the power
        // kept round the listener.
        const auto& sp = layoutSpeakers("7.1.4");
        for (int order = 4; order <= 5; ++order) {
            const std::vector<float>& dec = layoutDecoder("7.1.4", order);
            const int nch = ambisonicChannels(order);
            QCOMPARE(int(dec.size()), int(sp.size()) * nch);
            for (size_t s = 0; s < sp.size(); ++s) {
                float x[36];
                ambisonicEncode(order, sp[s].lfe ? 0 : sp[s].angle, sp[s].elevation, x);
                std::vector<double> out(sp.size(), 0.0);
                double power = 0;
                for (size_t t = 0; t < sp.size(); ++t) {
                    for (int k = 0; k < nch; ++k) out[t] += dec[t * size_t(nch) + size_t(k)] * x[k];
                    power += out[t] * out[t];
                }
                if (sp[s].lfe) {
                    for (int k = 0; k < nch; ++k) QCOMPARE(dec[s * size_t(nch) + size_t(k)], 0.0f);
                    continue;
                }
                QCOMPARE(size_t(std::max_element(out.begin(), out.end()) - out.begin()), s);
                QVERIFY2(power > 0.5 && power < 2.0, qPrintable(QString("order %1 %2: %3").arg(order).arg(sp[s].name).arg(power)));
            }
        }
        // Binaurally at fifth order: from the left the left ear first and louder, sharper than third order; from the
        // front the ears agree; a diffuse field keeps its power.
        double ratio[6] = {};
        for (int order : {3, 5}) {
            AmbisonicBinaural bin(order, 48000);
            QCOMPARE(bin.order(), order);
            const int nch = ambisonicChannels(order);
            std::vector<float> in(size_t(512) * size_t(nch), 0.0f), out(size_t(512) * 2);
            ambisonicEncode(order, -90, 0, &in[size_t(10) * size_t(nch)]);
            bin.process(in.data(), 512, out.data());
            int peakL = 0, peakR = 0;
            double eL = 0, eR = 0;
            for (int i = 0; i < 512; ++i) {
                if (std::fabs(out[size_t(i) * 2]) > std::fabs(out[size_t(peakL) * 2])) peakL = i;
                if (std::fabs(out[size_t(i) * 2 + 1]) > std::fabs(out[size_t(peakR) * 2 + 1])) peakR = i;
                eL += out[size_t(i) * 2] * out[size_t(i) * 2];
                eR += out[size_t(i) * 2 + 1] * out[size_t(i) * 2 + 1];
            }
            QVERIFY2(peakR - peakL >= 10 && eL > 2 * eR, qPrintable(QString("order %1: %2 %3 %4 %5").arg(order).arg(peakL).arg(peakR).arg(eL).arg(eR)));
            ratio[order] = eL / eR;
            bin.reset();
            std::fill(in.begin(), in.end(), 0.0f);
            ambisonicEncode(order, 0, 0, &in[size_t(10) * size_t(nch)]);
            bin.process(in.data(), 512, out.data());
            for (int i = 0; i < 512; ++i) QVERIFY(near(out[size_t(i) * 2], out[size_t(i) * 2 + 1], 1e-5));
        }
        QVERIFY2(ratio[5] > ratio[3], qPrintable(QString("%1 %2").arg(ratio[5]).arg(ratio[3])));
        for (int order = 4; order <= 5; ++order) {
            const int nch = ambisonicChannels(order);
            double energy = 0;
            for (size_t k = 0; k < dirs.size(); ++k) {
                AmbisonicBinaural bin(order, 48000);
                std::vector<float> in(size_t(256) * size_t(nch), 0.0f), out(size_t(256) * 2);
                ambisonicEncode(order, dirs[k][0], dirs[k][1], in.data());
                bin.process(in.data(), 256, out.data());
                const double w = k < 6 ? 0.0126984126984127 : k < 18 ? 0.02257495590828924 : k < 26 ? 0.02109375 : 0.02017333553791887;
                for (float v : out) energy += w * v * v;
            }
            QVERIFY2(near(energy, 1, 1e-3), qPrintable(QString("order %1: %2").arg(order).arg(energy)));
        }
    }

    void stereoInterpretation() {
        // How the eyes are packed, swapped eyes, and the eye read: carried with the path like the rest.
        Interpretation i;
        i.stereo = "tb_half";
        i.swapEyes = true;
        QVERIFY(!i.empty());
        const std::string path = interpretedPath("/f/3d.mp4", i);
        QCOMPARE(path, std::string("/f/3d.mp4\x1dstereo=tb_half;swap=1"));
        Interpretation back;
        QVERIFY(parseInterpretation(path, back));
        QVERIFY(back == i);
        // The right eye is the same file read another way; the left eye is the media's own path.
        QCOMPARE(eyePath(path, 0), path);
        const std::string right = eyePath(path, 1);
        QVERIFY(parseInterpretation(right, back));
        QVERIFY(back.eye == 1 && back.stereo == "tb_half" && back.swapEyes);
        QCOMPARE(eyePath(right, 0), path);
        QCOMPARE(eyePath("/f/flat.mp4", 1), std::string("/f/flat.mp4\x1d" "eye=1"));
        QCOMPARE(uninterpretedPath(right), std::string("/f/3d.mp4"));
        // The file's own packing unless overridden; "none" reads it flat.
        Interpretation none;
        none.stereo = "none";
        QCOMPARE(stereoLayout("sbs", Interpretation{}), std::string("sbs"));
        QCOMPARE(stereoLayout("sbs", none), std::string());
        QCOMPARE(stereoLayout("", i), std::string("tb_half"));
        QVERIFY(validStereoLayout("") && validStereoLayout("none") && validStereoLayout("sbs_half") && !validStereoLayout("diagonal"));
        QVERIFY(parseInterpretation("/a.mp4\x1dstereo=diagonal;swap=1", back) && back.stereo.empty() && back.swapEyes);
        // A sequence's stereo flags and a media item's packing through a project file.
        Project p = makeDefaultProject();
        p.active()->stereo3d = true;
        p.active()->spherical = true;
        p.active()->vr180 = true;
        MediaItem m;
        m.id = p.newId();
        m.kind = MediaKind::Video;
        m.path = path;
        m.stereo = "tb_half";
        p.media.push_back(m);
        const QString file = QDir::temp().filePath("stereo-test.montage");
        QVERIFY(saveProject(p, file.toStdString()));
        Project loaded;
        QVERIFY(loadProject(file.toStdString(), loaded));
        QVERIFY(loaded.active()->stereo3d && loaded.active()->vr180);
        QCOMPARE(loaded.media.back().stereo, std::string("tb_half"));
        QCOMPARE(interpretationOf(loaded.media.back()).stereo, std::string("tb_half"));
        p.active()->stereo3d = false;
        p.active()->vr180 = false;
        QVERIFY(saveProject(p, file.toStdString()));
        QVERIFY(loadProject(file.toStdString(), loaded));
        QVERIFY(!loaded.active()->stereo3d && !loaded.active()->vr180);
        QFile::remove(file);
        // The Stereo 3D effect: depth and which way round the eyes are.
        const Effect e = makeEffect(p, "stereo_3d");
        QCOMPARE(e.p("depth", 0, 99), 0.0);
        QCOMPARE(e.p("swap_eyes", 0, 99), 0.0);
    }

    void sendsAndLanesFollowEdits() {
        Project p = makeDefaultProject();
        const Id seq = p.active()->id;
        auto sq = [&]() -> Sequence& { return *p.findSequence(seq); };
        sq().fps = Rational{25, 1};
        auto place = [&](FrameTime start, FrameTime len) {
            Clip c = makeGeneratorClip(p, "color", len);
            c.start = start;
            QVERIFY(edit::overwrite(p, sq(), {TrackKind::Video, 0}, c).ok);
        };
        place(10, 40);
        place(80, 50);  // a gap from 50 to 80
        Bus ret, sub;
        ret.id = p.newId(), ret.name = "Reverb";
        sub.id = p.newId(), sub.name = "Dialogue";
        sq().buses = {ret, sub};
        QVERIFY(edit::setSend(sq(), 0, ret.id, -6, false).ok);
        // Not a send to the bus the track already goes to (it would be there twice).
        sq().audioTracks[0].output = sub.id;
        QVERIFY(!edit::setSend(sq(), 0, sub.id, 0, false).ok);
        QCOMPARE(sq().audioTracks[0].sends.size(), size_t(1));
        // Close Gaps moves every timeline lane after the gap up: the mute, a send's level, a bus's fader, pan and mute,
        // and the keys of bus and master effects.
        Track& a1 = sq().audioTracks[0];
        a1.muteAuto.addKey(100, 1);
        a1.sends[0].levelAuto.addKey(100, -3);
        for (Param* lane : {&sq().buses[0].volumeAuto, &sq().buses[0].panAuto, &sq().buses[0].muteAuto}) lane->addKey(100, 1);
        Effect busFx = makeEffect(p, "reverb");
        busFx.params["mix"].addKey(100, 50);
        sq().buses[0].effects.push_back(busFx);
        Effect masterFx = makeEffect(p, "limiter");
        masterFx.params["ceiling_db"].addKey(100, -3);
        sq().masterEffects.push_back(masterFx);
        // A mute turned on inside the gap still holds over what comes after it; a review drawing moves with its frame.
        a1.panAuto.addKey(60, 0.5);
        Marker drawn;
        drawn.t = 20;
        drawn.drawnAt = 90;
        sq().markers.push_back(drawn);
        QVERIFY(edit::deleteGaps(p, sq()).ok);
        QCOMPARE(sq().audioTracks[0].muteAuto.keys.at(0).t, FrameTime(70));
        QCOMPARE(sq().audioTracks[0].panAuto.keys.size(), size_t(1));
        QCOMPARE(sq().audioTracks[0].panAuto.keys.at(0).t, FrameTime(50));
        QCOMPARE(sq().audioTracks[0].panAuto.at(55), 0.5);
        QCOMPARE(sq().markers.back().drawnAt, FrameTime(60));
        QCOMPARE(sq().audioTracks[0].sends[0].levelAuto.keys.at(0).t, FrameTime(70));
        for (const Param* lane : {&sq().buses[0].volumeAuto, &sq().buses[0].panAuto, &sq().buses[0].muteAuto}) QCOMPARE(lane->keys.at(0).t, FrameTime(70));
        QCOMPARE(sq().buses[0].effects[0].params.at("mix").keys.at(0).t, FrameTime(70));
        QCOMPARE(sq().masterEffects[0].params.at("ceiling_db").keys.at(0).t, FrameTime(70));
        // A copy's sends go to its own buses.
        const Id copy = edit::duplicateSequence(p, seq, "Copy");
        const Sequence& d = *p.findSequence(copy);
        QCOMPARE(d.audioTracks[0].sends.size(), size_t(1));
        QVERIFY(d.buses.at(0).id != ret.id);
        QCOMPARE(d.audioTracks[0].sends[0].bus, d.buses[0].id);
        QCOMPARE(d.audioTracks[0].output, d.buses[1].id);
    }

    void deleteGaps() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        s.fps = Rational{25, 1};
        auto place = [&](TrackRef t, FrameTime start, FrameTime len) {
            Clip c = makeGeneratorClip(p, "color", len);
            c.start = start;
            QVERIFY(edit::overwrite(p, s, t, c).ok);
        };
        const TrackRef v1{TrackKind::Video, 0}, a1{TrackKind::Audio, 0};
        // V1: 10-50, 80-130 and 150-200; A1 carries sound under the second gap (a J-cut), so only 50-80 is empty everywhere.
        place(v1, 10, 40);
        place(v1, 80, 50);
        place(v1, 150, 50);
        place(a1, 120, 50);
        s.captionTracks.push_back(CaptionTrack{});
        s.captionTracks[0].captions = {{20, 60, "reaches into the gap"}, {90, 110, "after"}};
        s.markers = {Marker{65, 0, "in the gap", "", 0, false}, Marker{100, 0, "after", "", 0, false}};
        trackAt(s, a1)->volumeAuto.addKey(60, -6);   // inside the gap: goes, its curve keyed where the gap ends
        trackAt(s, a1)->volumeAuto.addKey(140, -3);  // after it: moves up
        s.inPoint = 90;
        s.outPoint = 160;
        int closed = 0;
        FrameTime frames = 0;
        QVERIFY(edit::deleteGaps(p, s, false, &closed, &frames).ok);
        QCOMPARE(closed, 1);
        QCOMPARE(frames, FrameTime(30));
        const Track& v = *trackAt(s, v1);
        QCOMPARE(v.clips[0].start, FrameTime(10));  // the empty start stays
        QCOMPARE(v.clips[1].start, FrameTime(50));
        QCOMPARE(v.clips[2].start, FrameTime(120));
        QCOMPARE(trackAt(s, a1)->clips[0].start, FrameTime(90));  // still under the same picture
        QCOMPARE(s.captionTracks[0].captions[0].end, FrameTime(50));
        QCOMPARE(s.captionTracks[0].captions[1].start, FrameTime(60));
        QCOMPARE(s.markers[0].t, FrameTime(50));
        QCOMPARE(s.markers[1].t, FrameTime(70));
        QCOMPARE(trackAt(s, a1)->volumeAuto.keys.size(), size_t(2));
        QCOMPARE(trackAt(s, a1)->volumeAuto.keys[0].t, FrameTime(50));
        QCOMPARE(trackAt(s, a1)->volumeAuto.keys[0].v, -6 + 3 * 20 / 80.0);  // (what it was at 80, on the way to 140)
        QCOMPARE(trackAt(s, a1)->volumeAuto.keys[1].t, FrameTime(110));
        QCOMPARE(s.inPoint, FrameTime(60));
        QCOMPARE(s.outPoint, FrameTime(130));
        // Nothing left but the start, which goes when asked.
        QVERIFY(!edit::deleteGaps(p, s).ok);
        QVERIFY(edit::deleteGaps(p, s, true, &closed, &frames).ok);
        QCOMPARE(frames, FrameTime(10));
        QCOMPARE(trackAt(s, v1)->clips[0].start, FrameTime(0));
        // A locked track's clips after a gap hold it.
        Project q = makeDefaultProject();
        Sequence& t = *q.active();
        Clip a = makeGeneratorClip(q, "color", 20), b = makeGeneratorClip(q, "color", 20);
        b.start = 50;
        QVERIFY(edit::overwrite(q, t, v1, a).ok);
        QVERIFY(edit::overwrite(q, t, v1, b).ok);
        trackAt(t, v1)->locked = true;
        const edit::Result held = edit::deleteGaps(q, t);
        QVERIFY(!held.ok);
        QCOMPARE(held.error, std::string("The gaps are held by locked tracks"));
        QCOMPARE(trackAt(t, v1)->clips[1].start, FrameTime(50));
    }

    void reviewPages() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        s.fps = Rational{25, 1};
        s.name = "Cut <A> & \"B\"";
        edit::overwrite(p, s, {TrackKind::Video, 0}, makeGeneratorClip(p, "color", 250));
        s.markers = {Marker{20, 0, "Too dark", "Lift it", 11, false}, Marker{200, 25, "End", "", 0, true}};
        // The whole cut, with its markers; a range keeps only the markers inside it.
        ReviewPageInfo info = reviewPageInfo(s, "Cut - Review.mp4");
        QCOMPARE(info.frames, FrameTime(250));
        QCOMPARE(info.offset, FrameTime(0));
        QCOMPARE(info.markers.size(), size_t(2));
        QVERIFY(!info.dropFrame);
        QVERIFY(!info.id.empty());
        const ReviewPageInfo part = reviewPageInfo(s, "x.mp4", 100, 300, true);
        QCOMPARE(part.offset, FrameTime(100));
        QCOMPARE(part.frames, FrameTime(150));  // the cut ends at 250
        QCOMPARE(part.markers.size(), size_t(1));
        QVERIFY(reviewPageInfo(s, "x.mp4", -1, -1, false).markers.empty());
        Sequence ntsc = s;
        ntsc.fps = Rational{30000, 1001};
        QVERIFY(reviewPageInfo(ntsc, "x.mp4").dropFrame);

        // The page: the title escaped, the settings readable as JSON, nothing fetched from elsewhere.
        info.note = "Notes by Friday </script><b>";
        const std::string html = reviewPageHtml(info);
        QVERIFY(html.rfind("<!doctype html>", 0) == 0);
        QVERIFY(html.find("<title>Cut &lt;A&gt; &amp; &quot;B&quot; - Review</title>") != std::string::npos);
        QVERIFY(html.find("Cut <A>") == std::string::npos);
        for (const char* outside : {"http://", "https://", "src=\"//", "@import"}) QVERIFY2(html.find(outside) == std::string::npos, outside);
        const size_t a = html.find("<script type=\"application/json\" id=\"review-config\">");
        QVERIFY(a != std::string::npos);
        const size_t from = html.find('>', a) + 1, to = html.find("</script>", from);
        QVERIFY(html.find("</script><b>") == std::string::npos);  // the message cannot end the script early
        QJsonParseError pe;
        const QJsonObject cfg = QJsonDocument::fromJson(QByteArray::fromStdString(html.substr(from, to - from)), &pe).object();
        QVERIFY2(pe.error == QJsonParseError::NoError, qPrintable(pe.errorString()));
        QCOMPARE(cfg.value("video").toString(), QStringLiteral("Cut - Review.mp4"));
        QCOMPARE(cfg.value("frames").toInt(), 250);
        QCOMPARE(cfg.value("fps").toArray().at(0).toInt(), 25);
        QCOMPARE(cfg.value("note").toString(), QStringLiteral("Notes by Friday </script><b>"));
        QCOMPARE(cfg.value("markers").toArray().size(), 2);
        QCOMPARE(cfg.value("markers").toArray().at(0).toObject().value("name").toString(), QStringLiteral("Too dark"));

        // Notes back: sorted by frame, each reviewer their own colour, resolved ones ticked.
        const std::string notesJson = R"({"montageReview":1,"title":"Cut","fps":[25,1],"notes":[
            {"frame":120,"duration":0,"author":"Sam","text":"Music too loud","done":false},
            {"frame":40,"duration":25,"author":"Ana","text":"  Shorter here  ","done":true},
            {"frame":60,"author":"Sam","text":"Typo in the title"},
            {"timecode":"00:00:08:00","author":"","text":"From a timecode"},
            {"frame":10,"author":"Ana","text":"   "}]})";
        QVERIFY(isReviewNotes(notesJson));
        QVERIFY(!isReviewNotes("Name,Comment\n"));
        std::vector<ReviewNote> notes;
        std::string title, err;
        QVERIFY2(parseReviewNotes(notesJson, s.fps, notes, &title, &err), err.c_str());
        QCOMPARE(title, std::string("Cut"));
        QCOMPARE(notes.size(), size_t(4));  // the empty note is dropped
        QCOMPARE(notes[0].frame, FrameTime(40));
        QCOMPARE(notes[0].duration, FrameTime(25));
        QCOMPARE(notes[0].text, std::string("Shorter here"));
        QVERIFY(notes[0].done);
        QCOMPARE(notes[2].frame, FrameTime(120));
        QCOMPARE(notes[3].frame, FrameTime(200));
        QCOMPARE(notes[3].author, std::string("Reviewer"));
        const std::vector<Marker> markers = reviewNotesToMarkers(notes);
        QCOMPARE(markers[0].name, std::string("\xE2\x9C\x93 Ana"));
        QCOMPARE(markers[0].comment, std::string("Shorter here"));
        QCOMPARE(markers[1].name, std::string("Sam"));
        QVERIFY(markers[0].color != markers[1].color && markers[0].color > 0 && markers[1].color > 0);
        QCOMPARE(markers[2].color, markers[1].color);
        // At another rate: a 50 fps review copy's frames halve on a 25 fps sequence.
        std::vector<ReviewNote> fast;
        QVERIFY(parseReviewNotes(R"({"montageReview":1,"fps":[50,1],"notes":[{"frame":100,"duration":10,"author":"Sam","text":"x"}]})", s.fps, fast));
        QCOMPARE(fast.at(0).frame, FrameTime(50));
        QCOMPARE(fast.at(0).duration, FrameTime(5));
        // A rate that is not a page's (too fast, a fraction, nought) is ignored: its timecodes read at the sequence's.
        for (const char* rate : {"[1e20,1]", "[24,0.5]", "[24,0]", "[0,1]", "[1,100000]"}) {
            fast.clear();
            const std::string json = std::string(R"({"montageReview":1,"fps":)") + rate +
                                     R"(,"notes":[{"timecode":"00:00:04:00","text":"x"}]})";
            QVERIFY2(parseReviewNotes(json, s.fps, fast), rate);
            QCOMPARE(fast.at(0).frame, FrameTime(4 * std::lround(s.fps.toDouble())));
        }
        // Timecode at a rate no sequence has reads at 30 rather than overflowing.
        FrameTime huge = 0;
        QVERIFY(parseTimecode("999999999:00:00:00", Rational{2000000000, 1}, huge));
        QCOMPARE(huge, FrameTime(999999999LL * 3600 * 30));
        QCOMPARE(formatTimecode(90, Rational{2000000000, 1}), std::string("00:00:03:00"));
        // Not notes, or none.
        QVERIFY(!parseReviewNotes("{\"notes\":[]}", s.fps, fast, nullptr, &err));
        QVERIFY(!parseReviewNotes(R"({"montageReview":1,"notes":[]})", s.fps, fast, nullptr, &err));
        QCOMPARE(err, std::string("The notes file has no notes"));
        // The marker import takes the notes file, replacing what it held.
        std::vector<Marker> back = {Marker{1, 0, "old", "", 0, false}};
        QVERIFY2(parseMarkerList("\xEF\xBB\xBF" + notesJson, s, back, &err), err.c_str());
        QCOMPARE(back.size(), size_t(4));
        QCOMPARE(back[3].comment, std::string("From a timecode"));

        // Drawings: kept to the tools, colours, widths and points understood, as JSON on the marker.
        const std::vector<ReviewStroke> strokes = parseReviewDrawing(
            R"([{"tool":"arrow","color":"\u0023FF0000","width":0.004,"points":[[0.1,0.2],[0.5,0.6]]},
                {"tool":"laser","points":[[0.1,0.1]]},
                {"tool":"box","color":"red","width":9,"points":[[-1,0.5],[2,0.7]]},
                {"tool":"ellipse","points":[[0.3,0.3]]},
                {"tool":"pen","points":[[0.5,0.5],["x",1],[0.6,0.5]]}])");
        QCOMPARE(strokes.size(), size_t(3));  // an unknown tool and a one-point ellipse left out
        QCOMPARE(strokes[0].color, std::string("#ff0000"));
        QCOMPARE(strokes[1].color, std::string("#ff3b30"));  // not a #rrggbb colour: the default
        QCOMPARE(strokes[1].width, 0.05);
        QCOMPARE(strokes[1].points[0][0], 0.0);  // clamped into the frame
        QCOMPARE(strokes[1].points[1][0], 1.0);
        QCOMPARE(strokes[2].points.size(), size_t(2));
        QCOMPARE(parseReviewDrawing(reviewDrawingJson(strokes)).size(), size_t(3));
        QVERIFY(reviewDrawingJson({}).empty() && parseReviewDrawing("").empty() && parseReviewDrawing("{oops").empty());
        std::string many = "[";
        for (int i = 0; i < 250; ++i) many += std::string(i ? "," : "") + R"({"tool":"pen","points":[[0.5,0.5]]})";
        QCOMPARE(parseReviewDrawing(many + "]").size(), size_t(200));

        // Notes with a status, replies, a version, an id and a drawing (a drawing alone is a note too).
        const std::string v2 = R"({"montageReview":2,"fps":[25,1],"version":2,"notes":[
            {"id":"a1","frame":20,"author":"Sam","text":"Cut here","status":"progress",
             "replies":[{"author":"Ana","text":"Yes"},{"author":"","text":"Me too"},{"author":"Bo","text":"  "}],
             "drawing":[{"tool":"box","color":"\u002334c759","points":[[0.1,0.1],[0.3,0.3]]}]},
            {"id":"a2","frame":20,"author":"Ana","text":"","drawing":[{"tool":"pen","points":[[0.5,0.5],[0.6,0.6]]}],"version":1},
            {"id":"a3","frame":90,"author":"Ana","text":"Old style","done":true},
            {"id":"a4","frame":95,"author":"Ana","text":"","drawing":[{"tool":"laser","points":[[0.5,0.5]]}]}]})";
        std::vector<ReviewNote> drawn;
        QVERIFY2(parseReviewNotes(v2, s.fps, drawn, nullptr, &err), err.c_str());
        QCOMPARE(drawn.size(), size_t(3));  // a drawing nobody can show, and no text: dropped
        QCOMPARE(drawn[0].status, std::string("progress"));
        QVERIFY(!drawn[0].done);
        QCOMPARE(drawn[0].version, 2);  // the file's
        QCOMPARE(drawn[0].replies.size(), size_t(2));
        QCOMPARE(drawn[0].replies[1].author, std::string("Reviewer"));
        QCOMPARE(drawn[1].version, 1);  // the note's own
        QVERIFY(drawn[1].text.empty() && !drawn[1].drawing.empty());
        QCOMPARE(drawn[2].status, std::string("done"));
        const std::vector<Marker> dm = reviewNotesToMarkers(drawn);
        QCOMPARE(dm[0].name, std::string("\xE2\x97\x90 Sam \xC2\xB7 v2"));
        QCOMPARE(dm[0].comment, std::string("Cut here\n\xE2\x86\xB3 Ana: Yes\n\xE2\x86\xB3 Reviewer: Me too"));
        QCOMPARE(dm[0].reviewId, std::string("a1"));
        QCOMPARE(parseReviewDrawing(dm[0].drawing)[0].tool, std::string("box"));
        QCOMPARE(dm[1].name, std::string("Ana"));  // version 1: no mark
        QCOMPARE(dm[1].comment, std::string("(a drawing)"));
        QCOMPARE(dm[2].name, std::string("\xE2\x9C\x93 Ana \xC2\xB7 v2"));

        // Into the sequence: notes never replace a marker (the editor's at 20 stays; both notes on 20 go to the nearest
        // free frames, their drawings kept to frame 20), and imported again they bring their markers up to date.
        Sequence seq = s;
        seq.markers = {Marker{20, 0, "Editor's", "", 3, false}};
        MarkerImport mi = addImportedMarkers(seq, dm);
        QCOMPARE(mi.added, 3);
        QCOMPARE(mi.updated, 0);
        QCOMPARE(seq.markers.size(), size_t(4));
        QCOMPARE(seq.markers[0].reviewId, std::string("a2"));
        QCOMPARE(seq.markers[0].t, FrameTime(19));  // (21 was taken by then: the frame before)
        QCOMPARE(seq.markers[0].drawingFrame(), FrameTime(20));
        QCOMPARE(seq.markers[1].name, std::string("Editor's"));
        QCOMPARE(seq.markers[2].reviewId, std::string("a1"));
        QCOMPARE(seq.markers[2].t, FrameTime(21));
        QCOMPARE(seq.markers[2].drawnAt, FrameTime(20));
        QCOMPARE(seq.markers[3].drawnAt, FrameTime(-1));  // at its own frame
        seq.markers[3].t = 120;  // moved by the editor
        seq.markers[3].color = 2;  // and recoloured
        std::vector<ReviewNote> later = drawn;
        later[2].status = "open", later[2].done = false;
        later[2].replies.push_back({"Sam", "Reopened", ""});
        mi = addImportedMarkers(seq, reviewNotesToMarkers(later));
        QCOMPARE(mi.added, 0);
        QCOMPARE(mi.updated, 3);
        QCOMPARE(seq.markers.size(), size_t(4));
        const auto a3 = std::find_if(seq.markers.begin(), seq.markers.end(), [](const Marker& m) { return m.reviewId == "a3"; });
        QCOMPARE(a3->t, FrameTime(120));
        QCOMPARE(a3->color, 2);
        QCOMPARE(a3->name, std::string("Ana \xC2\xB7 v2"));
        QVERIFY(a3->comment.find("Reopened") != std::string::npos);
        // Replies from two reviewers' copies both stay; a status set earlier does not undo one set later.
        {
            Sequence two = s;
            two.markers.clear();
            ReviewNote n;
            n.frame = 40, n.author = "Ana", n.text = "Tighter", n.id = "t1", n.status = "done", n.done = true, n.statusAt = "2026-10-02T10:00:00Z";
            n.replies = {{"Bo", "Agreed", ""}};
            addImportedMarkers(two, reviewNotesToMarkers({n}));
            ReviewNote old = n;
            old.status = "open", old.done = false, old.statusAt = "2026-10-01T10:00:00Z";
            old.replies = {{"Cy", "Why?", ""}};
            QCOMPARE(addImportedMarkers(two, reviewNotesToMarkers({old})).updated, 1);
            QCOMPARE(two.markers.size(), size_t(1));
            QCOMPARE(two.markers[0].name, std::string("\xE2\x9C\x93 Ana"));
            QCOMPARE(two.markers[0].comment, std::string("Tighter\n\xE2\x86\xB3 Bo: Agreed\n\xE2\x86\xB3 Cy: Why?"));
            ReviewNote newer = old;
            newer.statusAt = "2026-10-03T10:00:00Z";
            addImportedMarkers(two, reviewNotesToMarkers({newer}));
            QCOMPARE(two.markers[0].name, std::string("Ana"));  // reopened later
            QCOMPARE(two.markers[0].reviewStatusAt, std::string("2026-10-03T10:00:00Z"));
            // A marker imported before notes kept ids: the same note, not a second marker.
            Sequence before = s;
            before.markers = {Marker{90, 0, "\xE2\x9C\x93 Ana", "Old style", 7, false}};
            QCOMPARE(addImportedMarkers(before, {dm[2]}).updated, 1);
            QCOMPARE(before.markers.size(), size_t(1));
            QCOMPARE(before.markers[0].reviewId, std::string("a3"));
            // A note at the cut's last frame, taken: the frame before (not past the end).
            Sequence end = s;
            end.markers = {Marker{249, 0, "Last", "", 0, false}};
            ReviewNote last;
            last.frame = 249, last.author = "Bo", last.text = "End", last.id = "e1";
            addImportedMarkers(end, reviewNotesToMarkers({last}));
            QCOMPARE(end.markers[0].t, FrameTime(248));
        }
        // Markers without an id replace any at their frame, as before.
        mi = addImportedMarkers(seq, {Marker{20, 0, "CSV", "", 0, false}});
        QCOMPARE(mi.added, 1);
        QCOMPARE(seq.markers[1].t, FrameTime(20));
        QCOMPARE(seq.markers[1].name, std::string("CSV"));  // (the editor's marker at 20 replaced)

        // The page: its version, the version it compares with, and the editor's drawings; read back from its HTML.
        info.version = 3;
        info.previous = ReviewVersion{2, "Cut - Review v2.mp4", {25, 1}, 10, 200};
        info.markers[0].drawing = dm[0].drawing;
        const std::string page3 = reviewPageHtml(info);
        const auto read = readReviewPage(page3);
        QVERIFY(read);
        QCOMPARE(read->version, 3);
        QCOMPARE(read->videoFile, std::string("Cut - Review.mp4"));
        QCOMPARE(read->frames, FrameTime(250));
        QCOMPARE(read->fps, (Rational{25, 1}));
        QVERIFY(page3.find("\"previous\":{\"fps\":[25,1],\"frames\":200,\"offset\":10,\"version\":2,\"video\":\"Cut - Review v2.mp4\"}") != std::string::npos);
        QVERIFY(page3.find("\"drawing\":[{\"color\":\"#34c759\"") != std::string::npos);
        QVERIFY(!readReviewPage("<html><script type=\"application/json\" id=\"review-config\">{}</script></html>"));
        QVERIFY(page3.find("\"drawnAt\":20") != std::string::npos);  // (the editor's drawing at its own frame)
        // A title holding the page's own placeholders is written as it is (it once froze the export).
        ReviewPageInfo odd = info;
        odd.title = "@@TITLE@@ and @@CONFIG@@";
        const std::string oddPage = reviewPageHtml(odd);
        QVERIFY(oddPage.find("<title>@@TITLE@@ and @@CONFIG@@ - Review</title>") != std::string::npos);
        const auto oddBack = readReviewPage(oddPage);
        QVERIFY(oddBack && oddBack->title == odd.title);

        // Saved and loaded with the project.
        QTemporaryDir dir;
        Project withNotes = p;
        withNotes.active()->markers = seq.markers;
        const std::string file = (dir.path() + "/notes.montage").toStdString();
        QVERIFY(saveProject(withNotes, file));
        Project loaded;
        QVERIFY(loadProject(file, loaded));
        QCOMPARE(loaded.active()->markers, seq.markers);
    }

    void markerLists() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        s.fps = Rational{25, 1};
        edit::overwrite(p, s, {TrackKind::Video, 0}, makeGeneratorClip(p, "color", 25 * 60));
        s.markers = {Marker{50, 25, "Intro, part 1", "Say \"hi\"", 11, false}, Marker{500, 0, "Chapter two", "", 0, true}};
        // CSV with Premiere's columns, quoted where needed, and read back exactly.
        const std::string csv = markersToCsv(s);
        QVERIFY(csv.rfind("Marker Name,Description,In,Out,Duration,Marker Type,Color\n", 0) == 0);
        QVERIFY(csv.find("\"Intro, part 1\",\"Say \"\"hi\"\"\",00:00:02:00,00:00:03:00,00:00:01:00,Comment,Red") != std::string::npos);
        QVERIFY(csv.find("Chapter two,,00:00:20:00,00:00:20:00,00:00:00:00,Chapter,") != std::string::npos);
        std::vector<Marker> back;
        std::string err;
        QVERIFY2(parseMarkerList(csv, s, back, &err), err.c_str());
        QCOMPARE(back, s.markers);
        // Avid locators, and back (name and colour; the comment joins the name).
        const std::string avid = markersToAvidLocators(s);
        QVERIFY(avid.find("Montage\t00:00:02:00\tV1\tred\tIntro, part 1: Say \"hi\"\t1\n") != std::string::npos);
        QVERIFY(parseMarkerList(avid, s, back, &err));
        QCOMPARE(back.size(), size_t(2));
        QCOMPARE(back[0].t, FrameTime(50));
        QCOMPARE(back[0].color, 11);
        QCOMPARE(QString::fromStdString(back[1].name), QString("Chapter two"));
        // A marker EDL Resolve reads.
        const std::string edl = markersToResolveEdl(s);
        QVERIFY(edl.find("001  001      V     C        00:00:02:00 00:00:02:01 00:00:02:00 00:00:02:01") != std::string::npos);
        QVERIFY(edl.find(" |C:ResolveColorRed |M:Intro, part 1 |D:25") != std::string::npos);
        // A review tool's notes, on a timeline that starts at 01:00:00:00, with a byte-order mark.
        QVERIFY(parseMarkerList("\xEF\xBB\xBFTimecode,Comment,Commenter\n01:00:04:00,Fix the colour,Sam\n01:00:10:12,\"Cut, here\",Ana\n", s, back, &err));
        QCOMPARE(back.size(), size_t(2));
        QCOMPARE(back[0].t, FrameTime(100));
        QCOMPARE(QString::fromStdString(back[0].comment), QString("Fix the colour"));
        QCOMPARE(back[1].t, FrameTime(262));
        QCOMPARE(QString::fromStdString(back[1].comment), QString("Cut, here"));
        // Nothing usable.
        QVERIFY(!parseMarkerList("", s, back, &err));
        QVERIFY(!parseMarkerList("Name,In\nA,soon\n", s, back, &err));
    }

    void chapterMarkers() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        s.fps = Rational{30, 1};
        const FrameTime sec = 30;
        edit::overwrite(p, s, {TrackKind::Video, 0}, makeGeneratorClip(p, "color", 4000 * sec));  // over an hour
        // Ordinary markers are not chapters.
        edit::addMarker(s, Marker{5 * sec, 0, "Note", "", 0});
        std::string warning;
        QVERIFY(youtubeChapters(s, 0, -1, &warning).empty());
        QVERIFY(!warning.empty());
        edit::addMarker(s, Marker{65 * sec, 0, "Setup", "", 0, true});
        edit::addMarker(s, Marker{20 * sec, 0, "Hook", "", 0, true});
        edit::addMarker(s, Marker{3725 * sec, 0, "", "", 0, true});
        // In time order, each running to the next, with an intro at 0:00 (YouTube needs one) and unnamed ones numbered.
        std::vector<Chapter> ch = chaptersOf(s);
        QCOMPARE(ch.size(), size_t(4));
        QCOMPARE(QString::fromStdString(ch[0].title), QString("Intro"));
        QCOMPARE(ch[0].end, 20 * sec);
        QCOMPARE(QString::fromStdString(ch[1].title), QString("Hook"));
        QCOMPARE(ch[2].end, 3725 * sec);
        QCOMPARE(QString::fromStdString(ch[3].title), QString("Chapter 4"));
        QCOMPARE(ch[3].end, s.duration());
        QCOMPARE(QString::fromStdString(youtubeChapters(s, 0, -1, &warning)), QString("0:00 Intro\n0:20 Hook\n1:05 Setup\n1:02:05 Chapter 4\n"));
        QVERIFY2(warning.empty(), warning.c_str());
        // A range: times from its start, chapters outside it left out, and no intro when one starts it.
        ch = chaptersOf(s, 20 * sec, 3725 * sec);
        QCOMPARE(ch.size(), size_t(2));
        QCOMPARE(ch[0].start, FrameTime(0));
        QCOMPARE(QString::fromStdString(ch[0].title), QString("Hook"));
        QCOMPARE(ch[1].start, 45 * sec);
        QCOMPARE(ch[1].end, 3705 * sec);
        // YouTube's rules: at least three chapters, each at least ten seconds.
        QCOMPARE(QString::fromStdString(youtubeChapters(s, 20 * sec, 3725 * sec, &warning)), QString("0:00 Hook\n0:45 Setup\n"));
        QVERIFY(QString::fromStdString(warning).contains("three"));
        edit::addMarker(s, Marker{70 * sec, 0, "Blip", "", 0, true});
        youtubeChapters(s, 0, -1, &warning);
        QVERIFY2(QString::fromStdString(warning).contains("Setup"), warning.c_str());
        // Saved with the project.
        Project back;
        QVERIFY(projectFromJson(projectToJson(p), back));
        QCOMPARE(back.active()->markers, s.markers);
        QCOMPARE(int(std::count_if(back.active()->markers.begin(), back.active()->markers.end(), [](const Marker& m) { return m.chapter; })), 4);
    }

    void throughEditsJoin() {
        // A clip with its sound, cut in two: the cut is a through edit on both tracks.
        Fixture fx;
        QVERIFY(placeMedia(fx.p, fx.s(), fx.media, 0, 10, 110, V1, A1, false).ok);
        const Id v = fx.v1().clips[0].id, a = fx.a1().clips[0].id;
        clipById(fx.s(), v)->markers.push_back(Marker{70, 0, "late", "", 0, false});
        QVERIFY(razorAll(fx.p, fx.s(), 40).ok);
        QCOMPARE(fx.v1().clips.size(), size_t(2));
        QCOMPARE(throughEdits(fx.s()), (std::vector<Id>{v, a}));
        // Moved a frame, cut to other material, at another speed or with a dissolve: not through any more.
        {
            Fixture g = fx;
            g.v1().clips[1].start += 1;  // a frame later, with a gap
            QCOMPARE(throughEdits(g.s()), std::vector<Id>{a});
        }
        {
            Fixture g = fx;
            g.v1().clips[1].sourceIn += 3;
            g.v1().clips[1].speed = 1.0;
            QCOMPARE(throughEdits(g.s()), std::vector<Id>{a});
            g.v1().clips[1].sourceIn -= 3;
            g.v1().clips[1].speed = 2.0;
            QCOMPARE(throughEdits(g.s()), std::vector<Id>{a});
        }
        {
            Fixture g = fx;
            QVERIFY(addTransition(g.p, g.s(), v, Edge::Out, "cross_dissolve", 10).ok);
            QCOMPARE(throughEdits(g.s()), std::vector<Id>{a});
        }
        // Joined: one clip on each track again, as before the cut, the marker kept.
        QVERIFY(!joinThroughEdit(fx.p, fx.s(), fx.v1().clips[1].id).ok);  // nothing after the second half
        QVERIFY(joinThroughEdit(fx.p, fx.s(), v).ok);
        QCOMPARE(fx.v1().clips.size(), size_t(1));
        QCOMPARE(fx.a1().clips.size(), size_t(1));
        const Clip& joined = fx.v1().clips[0];
        QCOMPARE(joined.id, v);
        QCOMPARE(joined.start, FrameTime(0));
        QCOMPARE(joined.duration, FrameTime(100));
        QCOMPARE(joined.sourceIn, 10.0);
        QCOMPARE(joined.markers.size(), size_t(1));
        QCOMPARE(fx.a1().clips[0].duration, FrameTime(100));
        QVERIFY(throughEdits(fx.s()).empty());
        // Several at once.
        QVERIFY(razorAll(fx.p, fx.s(), 20).ok && razorAll(fx.p, fx.s(), 60).ok);
        QCOMPARE(joinThroughEdits(fx.p, fx.s()), 2);
        QCOMPARE(fx.v1().clips.size(), size_t(1));
        QCOMPARE(fx.v1().clips[0].duration, FrameTime(100));
    }

    void duplicateFrameMarkers() {
        // The same file used three times: frames 0-40, then 20-60 (sharing 20-40), then 100-120 (shared with nothing).
        Fixture fx;
        const Id a = fx.put(V1, 0, 40, 0), b = fx.put(V1, 50, 40, 20), c = fx.put(V1, 100, 20, 100);
        auto d = duplicateFrames(fx.s());
        QCOMPARE(d.size(), size_t(2));
        QCOMPARE(d[a], (std::vector<DuplicateSpan>{{20, 40, 0}}));
        QCOMPARE(d[b], (std::vector<DuplicateSpan>{{50, 70, 0}}));
        QVERIFY(!d.count(c));
        // At double speed, its shared source frames take half as long on the timeline.
        clipById(fx.s(), b)->speed = 2.0;
        d = duplicateFrames(fx.s());
        QCOMPARE(d[b], (std::vector<DuplicateSpan>{{50, 60, 0}}));
        // Audio and titles are not counted; other media are a group of their own.
        MediaItem other = *fx.p.findMedia(fx.media);
        other.id = fx.p.newId();
        fx.p.media.push_back(other);
        Clip o1 = makeClip(fx.p, other, TrackKind::Video, fx.s()), o2 = o1;
        o1.start = 200, o1.duration = 10, o2.start = 220, o2.duration = 10;
        o2.id = fx.p.newId();
        QVERIFY(overwrite(fx.p, fx.s(), V1, o1).ok && overwrite(fx.p, fx.s(), V1, o2).ok);
        Clip sound = makeClip(fx.p, *fx.p.findMedia(fx.media), TrackKind::Audio, fx.s());
        sound.start = 300, sound.duration = 40;
        QVERIFY(overwrite(fx.p, fx.s(), A1, sound).ok);
        d = duplicateFrames(fx.s());
        QCOMPARE(d.size(), size_t(4));
        QCOMPARE(d[fx.v1().clips[3].id].front().group, 1);
    }

    void closeUpFraming() {
        // A 1920 x 1080 clip in a 1920 x 1080 sequence, a face three quarters across.
        Fixture fx;
        fx.s().width = 1920, fx.s().height = 1080;
        const Id clip = fx.put(V1, 0, 100, 10);
        while (fx.s().videoTracks.size() > 1) fx.s().videoTracks.pop_back();
        Result r = closeUp(fx.p, fx.s(), clip, 20, 60, 1.5, 0.75, 0.5);
        QVERIFY2(r.ok, r.error.c_str());
        QCOMPARE(fx.s().videoTracks.size(), size_t(2));  // a track added above
        const Clip* c = clipById(fx.s(), r.created.at(0));
        QVERIFY(c);
        QCOMPARE(c->start, FrameTime(20));
        QCOMPARE(c->duration, FrameTime(40));
        QCOMPARE(c->sourceIn, 30.0);  // the same pictures
        QCOMPARE(c->linkGroup, Id(0));
        QCOMPARE(c->motion.p("scale", 0), 150.0);
        // Moved towards the face, but no further than the picture still covers the frame (2880 wide: 480 each way).
        QCOMPARE(c->motion.p("pos_x", 0), -480.0);
        QCOMPARE(c->motion.p("pos_y", 0), -81.0);
        // Within the clip only; titles and audio refused.
        QVERIFY(!closeUp(fx.p, fx.s(), clip, 200, 300, 1.5, 0.5, 0.5).ok);
        const Id sound = fx.put(A1, 0, 10);
        QVERIFY(!closeUp(fx.p, fx.s(), sound, 0, 10, 1.5, 0.5, 0.5).ok);
        // Again over the same stretch: V2 is taken, so another track.
        QVERIFY(closeUp(fx.p, fx.s(), clip, 20, 60, 2.0, 0.5, 0.5).ok);
        QCOMPARE(fx.s().videoTracks.size(), size_t(3));
    }

    void sourceEditsOnTopAndRipple() {
        // Two linked 60-frame clips (an edit at 60), then 20-frame source ranges edited in around them.
        Fixture fx;
        QVERIFY(placeMedia(fx.p, fx.s(), fx.media, 0, 0, 60, V1, A1, false).ok);
        const Result second = placeMedia(fx.p, fx.s(), fx.media, 60, 0, 60, V1, A1, false);
        QVERIFY(second.ok && second.created.size() == 2);
        // Place on Top over 30-50: the track above V1, and the first audio track free there (A1 is taken).
        Result top = placeOnTop(fx.p, fx.s(), fx.media, 30, 100, 120, V1, A1);
        QVERIFY2(top.ok, top.error.c_str());
        QCOMPARE(top.created.size(), size_t(2));
        for (Id id : top.created) {
            const auto loc = locate(fx.s(), id);
            QVERIFY(loc && loc->track.index == 1);
            QCOMPARE(clipById(fx.s(), id)->start, FrameTime(30));
            QCOMPARE(clipById(fx.s(), id)->duration, FrameTime(20));
        }
        QCOMPARE(fx.v1().clips.size(), size_t(2));
        QCOMPARE(fx.a1().clips.size(), size_t(2));
        QCOMPARE(fx.s().duration(), FrameTime(120));
        // Again over the same stretch: the next tracks up (made if missing).
        top = placeOnTop(fx.p, fx.s(), fx.media, 35, 100, 120, V1, A1);
        QVERIFY(top.ok);
        for (Id id : top.created) QCOMPARE(locate(fx.s(), id)->track.index, 2);
        // Ripple Overwrite of the second clip: its video and sound give way to the 20 frames and the end pulls in.
        const Result ro = rippleOverwrite(fx.p, fx.s(), second.created[0], fx.media, 200, 220, V1, A1);
        QVERIFY2(ro.ok, ro.error.c_str());
        QCOMPARE(fx.v1().clips.size(), size_t(2));
        QCOMPARE(fx.v1().clips[1].start, FrameTime(60));
        QCOMPARE(fx.v1().clips[1].duration, FrameTime(20));
        QCOMPARE(fx.v1().clips[1].sourceIn, 200.0);
        QCOMPARE(fx.a1().clips[1].duration, FrameTime(20));
        QVERIFY(fx.v1().clips[1].linkGroup && fx.v1().clips[1].linkGroup == fx.a1().clips[1].linkGroup);
        QCOMPARE(fx.s().duration(), FrameTime(80));
        QVERIFY(!rippleOverwrite(fx.p, fx.s(), 999999, fx.media, 0, 20, V1, A1).ok);
        // Smart Insert's point: the nearest clip edge, or the frame itself on an empty track.
        QCOMPARE(nearestEdit(fx.s(), V1, 55), FrameTime(60));
        QCOMPARE(nearestEdit(fx.s(), V1, 25), FrameTime(0));
        QCOMPARE(nearestEdit(fx.s(), V1, 75), FrameTime(80));
        fx.s().videoTracks.push_back(Track{});
        QCOMPARE(nearestEdit(fx.s(), {TrackKind::Video, int(fx.s().videoTracks.size()) - 1}, 42), FrameTime(42));

        // Video Only and Audio Only: one kind, unlinked; inserting still opens the sync-locked sound, leaving a gap there.
        Fixture only;
        QVERIFY(placeMedia(only.p, only.s(), only.media, 0, 0, 60, V1, A1, false).ok);
        Result r = placeMedia(only.p, only.s(), only.media, 30, 0, 10, V1, A1, true, true, false);
        QVERIFY2(r.ok, r.error.c_str());
        QCOMPARE(r.created.size(), size_t(1));
        QCOMPARE(locate(only.s(), r.created[0])->track, V1);
        QCOMPARE(clipById(only.s(), r.created[0])->linkGroup, Id(0));
        QCOMPARE(only.v1().clips.back().end(), FrameTime(70));
        QVERIFY(!clipAt(only.s(), A1, 35));
        QCOMPARE(only.a1().clips.back().end(), FrameTime(70));
        const size_t videoTracks = only.s().videoTracks.size();
        r = placeOnTop(only.p, only.s(), only.media, 0, 0, 10, V1, A1, false, true);
        QVERIFY(r.ok && r.created.size() == 1);
        QCOMPARE(locate(only.s(), r.created[0])->track.kind, TrackKind::Audio);
        QCOMPARE(only.s().videoTracks.size(), videoTracks);
        // Media without the kind asked for is refused, and says why.
        MediaItem still;
        still.id = only.p.newId();
        still.kind = MediaKind::Image;
        still.hasVideo = true;
        still.path = "still.png";
        only.p.media.push_back(still);
        r = placeMedia(only.p, only.s(), still.id, 100, 0, 10, V1, A1, false, false, true);
        QVERIFY(!r.ok && r.error.find("Audio Only") != std::string::npos);

        // Ripple Overwrite in Video Only replaces the picture and leaves the clip's sound where it was; shorter, it
        // leaves a gap (what follows stays in sync), longer it pushes both kinds after it along.
        Fixture ro2;
        QVERIFY(placeMedia(ro2.p, ro2.s(), ro2.media, 0, 0, 60, V1, A1, false).ok);
        const Result linked = placeMedia(ro2.p, ro2.s(), ro2.media, 60, 0, 60, V1, A1, false);
        QVERIFY(linked.ok && linked.created.size() == 2);
        const Result after = placeMedia(ro2.p, ro2.s(), ro2.media, 120, 0, 60, V1, A1, false);
        QVERIFY(after.ok && after.created.size() == 2);
        const Id keptSound = linked.created[1];
        r = rippleOverwrite(ro2.p, ro2.s(), linked.created[0], ro2.media, 200, 220, V1, A1, true, false);
        QVERIFY2(r.ok, r.error.c_str());
        QCOMPARE(r.created.size(), size_t(1));
        QCOMPARE(clipById(ro2.s(), r.created[0])->duration, FrameTime(20));
        QVERIFY(clipById(ro2.s(), keptSound));
        QCOMPARE(clipById(ro2.s(), keptSound)->duration, FrameTime(60));
        QCOMPARE(clipById(ro2.s(), after.created[0])->start, FrameTime(120));
        QCOMPARE(clipById(ro2.s(), after.created[1])->start, FrameTime(120));
        r = rippleOverwrite(ro2.p, ro2.s(), r.created[0], ro2.media, 200, 300, V1, A1, true, false);
        QVERIFY2(r.ok, r.error.c_str());
        QCOMPARE(clipById(ro2.s(), r.created[0])->duration, FrameTime(100));
        QCOMPARE(clipById(ro2.s(), after.created[0])->start, FrameTime(200));
        QCOMPARE(clipById(ro2.s(), after.created[1])->start, FrameTime(200));
        QCOMPARE(clipById(ro2.s(), keptSound)->start, FrameTime(60));
        // Audio Only on a clip with no sound has nothing to replace.
        const Id silent = ro2.put(V1, 200, 10);
        r = rippleOverwrite(ro2.p, ro2.s(), silent, ro2.media, 0, 10, V1, A1, false, true);
        QVERIFY(!r.ok && r.error.find("Audio Only") != std::string::npos);
        QVERIFY(clipById(ro2.s(), silent));
    }

    void audioRoles() {
        // A video clip with linked sound, and a second sound clip: roles go on the sound only.
        Fixture fx;
        const Result placed = placeMedia(fx.p, fx.s(), fx.media, 0, 0, 60, V1, A1, false);
        QVERIFY(placed.ok && placed.created.size() == 2);
        const Id video = placed.created[0], sound = placed.created[1];
        const Id music = fx.put({TrackKind::Audio, 1}, 0, 30);
        QCOMPARE(setClipRole(fx.s(), {video}, "Dialogue"), 1);
        QCOMPARE(clipById(fx.s(), sound)->role, std::string("Dialogue"));
        QVERIFY(clipById(fx.s(), video)->role.empty());
        QCOMPARE(setClipRole(fx.s(), {video}, "Dialogue"), 0);  // no change
        QCOMPARE(setClipRole(fx.s(), {music}, "Score"), 1);
        // The standard roles first, then the sequence's own.
        QCOMPARE(sequenceRoles(fx.s()), (std::vector<std::string>{"Dialogue", "Music", "Effects", "Score"}));
        QVERIFY(!roleMuted(fx.s(), "Score"));
        setRoleMuted(fx.s(), "Score", true);
        setRoleMuted(fx.s(), "Score", true);
        QCOMPARE(fx.s().mutedRoles.size(), size_t(1));
        QVERIFY(roleMuted(fx.s(), "Score") && !roleMuted(fx.s(), "") && !roleMuted(fx.s(), "Dialogue"));
        // Saved and read back.
        Project back;
        QVERIFY(projectFromJson(projectToJson(fx.p), back));
        QCOMPARE(clipById(*back.active(), music)->role, std::string("Score"));
        QCOMPARE(clipById(*back.active(), sound)->role, std::string("Dialogue"));
        QVERIFY(roleMuted(*back.active(), "Score"));
        setRoleMuted(fx.s(), "Score", false);
        QVERIFY(fx.s().mutedRoles.empty());
        QCOMPARE(setClipRole(fx.s(), {music, video}, ""), 2);  // cleared
        QCOMPARE(sequenceRoles(fx.s()).size(), size_t(3));
    }

    void effectPresets() {
        // A clip's blur and a keyframed brightness saved as a preset, read back and put on another clip.
        Fixture fx;
        const Id a = fx.put(V1, 0, 50), b = fx.put(V1, 60, 50);
        Clip* ca = clipById(fx.s(), a);
        Effect blur = makeEffect("gaussian_blur", fx.p.newId());
        blur.params["radius"] = Param(7.5);
        Effect bc = makeEffect("brightness_contrast", fx.p.newId());
        bc.params["brightness"].addKey(0, 0.0);
        bc.params["brightness"].addKey(20, 30.0);
        ca->effects = {blur, bc};
        EffectPreset preset{"Dreamy", true, ca->effects};
        const std::string json = presetToJson(preset);
        EffectPreset back;
        QVERIFY(presetFromJson(json, back));
        QCOMPARE(back.name, std::string("Dreamy"));
        QVERIFY(back.video);
        QCOMPARE(back.effects.size(), size_t(2));
        QCOMPARE(back.effects[0].params.at("radius").value, 7.5);
        QCOMPARE(back.effects[1].params.at("brightness").keys.size(), size_t(2));
        std::string why;
        QVERIFY(!presetFromJson("{}", back, &why));
        QVERIFY(!presetFromJson("not json", back, &why));
        // Applied: added after the clip's own effects, with new ids, keyframes where they were.
        Clip* cb = clipById(fx.s(), b);
        cb->effects.push_back(makeEffect("invert", fx.p.newId()));
        QCOMPARE(applyPreset(fx.p, *cb, preset), 2);
        QCOMPARE(cb->effects.size(), size_t(3));
        QCOMPARE(cb->effects[1].type, std::string("gaussian_blur"));
        QVERIFY(cb->effects[1].id != blur.id && cb->effects[2].id != bc.id);
        QCOMPARE(cb->effects[2].params.at("brightness").at(20), 30.0);
    }

    void keyframeCopyPasteCore() {
        Fixture fx;
        const Id a = fx.put(V1, 0, 100), b = fx.put(V1, 100, 100);
        Clip& ca = *clipById(fx.s(), a);
        ca.motion.params["scale"].addKey(20, 100);
        ca.motion.params["scale"].addKey(40, 150, Interp::Bezier);
        ca.motion.params["scale"].keys[1].inDt = -5;
        ca.motion.params["scale"].keys[1].inDv = 3;
        Effect blur = makeEffect("gaussian_blur", fx.p.newId());
        blur.params["radius"].addKey(30, 4);
        ca.effects.push_back(blur);
        const ParamAddress scale{ParamSlot::Motion, 0, "scale"}, radius{ParamSlot::Effect, blur.id, "radius"};
        const CopiedKeys copied = copyKeys(ca, {{scale, 20}, {scale, 40}, {radius, 30}, {scale, 99}});  // 99: no key
        QCOMPARE(copied.lanes.size(), size_t(2));
        QCOMPARE(copied.lanes[0].keys.front().t, FrameTime(0));  // from the earliest copied key
        QCOMPARE(copied.lanes[1].effectType, std::string("gaussian_blur"));
        QCOMPARE(copied.lanes[1].keys.front().t, FrameTime(10));
        // Onto b at its frame 50: scale goes in; b has no blur, so the radius lane is skipped.
        Clip& cb = *clipById(fx.s(), b);
        cb.motion.params["scale"].addKey(70, 50);  // replaced by the pasted key at 70
        QCOMPARE(pasteKeys(cb, copied, 50), 2);
        const Param& sc = cb.motion.params.at("scale");
        QCOMPARE(sc.keys.size(), size_t(2));
        QCOMPARE(sc.keys[0].t, FrameTime(50));
        QCOMPARE(sc.keys[1].t, FrameTime(70));
        QCOMPARE(sc.keys[1].v, 150.0);
        QCOMPARE(sc.keys[1].interp, Interp::Bezier);
        QCOMPARE(sc.keys[1].inDt, -5.0);
        // With a blur of its own (another id), the radius goes there.
        cb.effects.push_back(makeEffect("gaussian_blur", fx.p.newId()));
        QCOMPARE(pasteKeys(cb, copied, 0), 3);
        QCOMPARE(cb.effects[0].params.at("radius").keys.at(0).t, FrameTime(10));
        QCOMPARE(sc.keys.size(), size_t(4));
        // Into the same clip, later: a second fade.
        QCOMPARE(pasteKeys(ca, copied, 60), 3);
        QCOMPARE(ca.motion.params.at("scale").keys.size(), size_t(4));
        QCOMPARE(ca.effects[0].params.at("radius").keys.size(), size_t(2));
        QCOMPARE(pasteKeys(ca, CopiedKeys{}, 0), 0);
    }

    void reverseMatchFrameUses() {
        // Source frames 30-89 at 0; 50-69 at 100 (twice as fast: 40 frames of source in 20); a disabled clip at 200.
        Fixture fx;
        const Id a = fx.put(V1, 0, 60, 30), b = fx.put(V1, 100, 20, 50);
        clipById(fx.s(), b)->speed = 2.0;
        const Id off = fx.put(V1, 200, 60, 30);
        clipById(fx.s(), off)->enabled = false;
        const Id sound = fx.put(A1, 300, 60, 30);
        auto uses = sourceFrameUses(fx.s(), fx.media, 60);
        QCOMPARE(uses.size(), size_t(3));
        QCOMPARE(uses[0].clip, a);
        QCOMPARE(uses[0].at, FrameTime(30));
        QCOMPARE(uses[1].clip, b);
        QCOMPARE(uses[1].at, FrameTime(105));  // 50 + 2 * 5
        QCOMPARE(uses[2].clip, sound);
        QCOMPARE(uses[2].track.kind, TrackKind::Audio);
        QCOMPARE(uses[2].at, FrameTime(330));
        // Frame 61 falls between two of b's frames (60, 62): the nearest one.
        uses = sourceFrameUses(fx.s(), fx.media, 61);
        QCOMPARE(uses[1].at, FrameTime(105));
        // Outside every clip's stretch; and another media item.
        QVERIFY(sourceFrameUses(fx.s(), fx.media, 5).empty());
        QVERIFY(sourceFrameUses(fx.s(), 999, 60).empty());
        // Reversed: the stretch runs backwards.
        clipById(fx.s(), a)->reverse = true;
        uses = sourceFrameUses(fx.s(), fx.media, 88);
        QVERIFY(!uses.empty() && uses[0].clip == a && uses[0].at == 1);
    }

    void videoLayoutGeometry() {
        // 1920 x 1080 clips in a 1920 x 1080 sequence.
        Fixture fx;
        fx.s().width = 1920, fx.s().height = 1080;
        while (fx.s().videoTracks.size() < 2) addTrack(fx.p, fx.s(), TrackKind::Video);
        const Id a = fx.put(V1, 0, 100), b = fx.put(V2, 0, 100);
        clipById(fx.s(), b)->motion.params["scale"].addKey(0, 50);  // keys are replaced
        auto m = [&](Id id, const char* k) { return clipById(fx.s(), id)->motion.p(k, 0); };
        // Side by side: each covers its 960 x 1080 half at 100 %, a quarter cropped off each side, V1 on the left.
        QVERIFY(arrangeLayout(fx.p, fx.s(), {b, a}, Layout::SideBySide).ok);
        QCOMPARE(m(a, "scale"), 100.0);
        QCOMPARE(m(a, "pos_x"), -480.0);
        QCOMPARE(m(b, "pos_x"), 480.0);
        QCOMPARE(m(a, "crop_left"), 25.0);
        QCOMPARE(m(a, "crop_right"), 25.0);
        QCOMPARE(m(a, "crop_top"), 0.0);
        QVERIFY(!clipById(fx.s(), b)->motion.params.at("scale").animated());
        // Top and bottom: 1920 x 540 cells, so 100 % with a quarter off top and bottom.
        QVERIFY(arrangeLayout(fx.p, fx.s(), {a, b}, Layout::TopAndBottom).ok);
        QCOMPARE(m(a, "pos_y"), -270.0);
        QCOMPARE(m(b, "pos_y"), 270.0);
        QCOMPARE(m(a, "crop_top"), 25.0);
        QCOMPARE(m(a, "crop_left"), 0.0);
        // The grid: 960 x 540 cells, 50 %, no crop (the same shape).
        QVERIFY(arrangeLayout(fx.p, fx.s(), {a, b}, Layout::Grid).ok);
        QCOMPARE(m(a, "scale"), 50.0);
        QCOMPARE(m(b, "pos_x"), 480.0);
        QCOMPARE(m(b, "pos_y"), -270.0);
        QCOMPARE(m(b, "crop_left"), 0.0);
        // Picture in picture: V1 full frame; V2 at 30 %, bottom right, 43.2 px (4 % of 1080) in from the edges.
        QVERIFY(arrangeLayout(fx.p, fx.s(), {a, b}, Layout::PictureInPicture).ok);
        QCOMPARE(m(a, "scale"), 100.0);
        QCOMPARE(m(a, "pos_x"), 0.0);
        QVERIFY(std::fabs(m(b, "scale") - 30) < 1e-9);
        QVERIFY(std::fabs(m(b, "pos_x") - (1920 - 43.2 - 288 - 960)) < 1e-6);
        QVERIFY(std::fabs(m(b, "pos_y") - (1080 - 43.2 - 162 - 540)) < 1e-6);
        LayoutOptions topLeft;
        topLeft.corner = 0;
        QVERIFY(arrangeLayout(fx.p, fx.s(), {a, b}, Layout::PictureInPicture, topLeft).ok);
        QVERIFY(std::fabs(m(b, "pos_x") - (43.2 + 288 - 960)) < 1e-6);
        QVERIFY(std::fabs(m(b, "pos_y") - (43.2 + 162 - 540)) < 1e-6);
        // Three across: 640 x 1080 cells, a third of the width kept.
        QVERIFY(arrangeLayout(fx.p, fx.s(), {a, b}, Layout::ThreeAcross).ok);
        QVERIFY(std::fabs(m(a, "crop_left") - 100.0 / 3) < 1e-9);
        QCOMPARE(m(a, "pos_x"), -640.0);
        QCOMPARE(m(b, "pos_x"), 0.0);
        // Back to full frame; audio clips and nothing refused.
        QVERIFY(arrangeLayout(fx.p, fx.s(), {a, b}, Layout::FullFrame).ok);
        QCOMPARE(m(b, "scale"), 100.0);
        QCOMPARE(m(b, "crop_left"), 0.0);
        QCOMPARE(m(b, "pos_y"), 0.0);
        const Id sound = fx.put(A1, 0, 10);
        QVERIFY(!arrangeLayout(fx.p, fx.s(), {sound}, Layout::Grid).ok);
        QVERIFY(!arrangeLayout(fx.p, fx.s(), {}, Layout::Grid).ok);
        QCOMPARE(layoutCells(Layout::Grid, 4, 1920, 1080, {20}).at(3).x, 20 + 930 + 20.0);  // (1920 - 3 gaps) / 2 wide
    }

    void matchFrameThroughNesting() {
        // Two cameras in a multicam (B a second after A), cut in at 100; a 60 fps nested sequence of A at 300 on V2.
        Project p = makeDefaultProject();
        auto addMedia = [&](const char* name) {
            MediaItem m;
            m.id = p.newId();
            m.kind = MediaKind::Video;
            m.name = name;
            m.path = std::string("/nonexistent/") + name;
            m.duration = 30.0;
            m.width = 1920, m.height = 1080;
            m.fps = {30, 1};
            m.hasVideo = true;
            p.media.push_back(m);
            return m.id;
        };
        const Id camA = addMedia("A.mov"), camB = addMedia("B.mov");
        std::string err;
        const Id mcMedia = makeMulticam(p, {camA, camB}, {0.0, 1.0}, "Interview", &err);
        QVERIFY2(mcMedia, err.c_str());
        Sequence& s = *p.active();
        const Result mcClip = placeMedia(p, s, mcMedia, 100, 0, 200, V1, A1, false);
        QVERIFY(mcClip.ok);
        Sequence nested = makeSequence(p, "Nest", 1920, 1080, {60, 1});
        Clip inner = makeClip(p, *p.findMedia(camA), TrackKind::Video, nested);
        inner.start = 0, inner.duration = 600;
        nested.videoTracks[0].clips.push_back(inner);
        MediaItem nm;
        nm.id = p.newId();
        nm.kind = MediaKind::Sequence;
        nm.name = "Nest";
        nm.sequenceId = nested.id;
        nm.hasVideo = true;
        nm.duration = 10;
        p.sequences.push_back(nested);
        p.media.push_back(nm);
        Sequence& top = *p.active();
        QVERIFY(placeMedia(p, top, nm.id, 300, 0, 100, V2, A1, false).ok);
        // The multicam shows angle A: frame 160 is A's frame 60; switched to B, B's frame 30 (B starts a second in).
        auto m = matchSource(p, top, 160);
        QVERIFY(m && m->media == camA);
        QCOMPARE(m->frame, 60.0);
        QCOMPARE(m->clip, mcClip.created.at(0));
        clipById(top, mcClip.created.at(0))->angle = 1;
        m = matchSource(p, top, 160);
        QVERIFY(m && m->media == camB);
        QCOMPARE(m->frame, 30.0);
        // Through the 60 fps nest: 10 frames in is a third of a second, A's frame 10 in this sequence's frames.
        m = matchSource(p, top, 310);
        QVERIFY(m && m->media == camA);
        QVERIFY2(std::fabs(m->frame - 10) < 1e-9, qPrintable(QString::number(m->frame)));
        // Nothing there; and a generator on top is looked through.
        QVERIFY(!matchSource(p, top, 1000));
        Clip title = makeGeneratorClip(p, "title", 20);
        title.start = 150;
        QVERIFY(overwrite(p, top, {TrackKind::Video, 2}, title).ok);
        m = matchSource(p, top, 160);
        QVERIFY(m && m->media == camB);
    }

    // Nightly 10 Nov: a track group and a take pass made on each side since the base got the same ids, so the two
    // groups became one; their side's are given new ids, the tracks and lanes following.
    void projectMergeTrackGroupsAndPasses() {
        Project base = makeDefaultProject();
        while (base.active()->audioTracks.size() < 4) {
            Track t;
            t.id = base.newId();
            t.name = "A" + std::to_string(base.active()->audioTracks.size() + 1);
            base.active()->audioTracks.push_back(t);
        }
        MediaItem take;
        take.id = base.newId();
        take.kind = MediaKind::Audio;
        take.name = "take.wav";
        take.path = "/nonexistent/take.wav";
        take.duration = 10;
        take.hasAudio = true;
        base.media.push_back(take);
        auto side = [&](const char* name, int first) {
            Project p = base;
            Sequence& s = *p.active();
            const edit::Result made = edit::createTrackGroup(p, s, name, {{TrackKind::Audio, first}, {TrackKind::Audio, first + 1}});
            const Id pass = p.newId();
            for (int k = first; k < first + 2; ++k) {
                TakeLane l;
                l.id = p.newId();
                l.name = "Take 1";
                l.mediaId = take.id;
                l.pass = pass;
                l.number = 1;
                s.audioTracks[size_t(k)].lanes.push_back(l);
            }
            return std::make_pair(p, made.ok ? made.created.front() : Id(0));
        };
        const auto [mine, mineGroup] = side("Drums", 0);
        const auto [theirs, theirGroup] = side("Vox", 2);
        QVERIFY(mineGroup && mineGroup == theirGroup);  // (the same id made on each side)
        const MergeResult r = mergeProjects(base, mine, theirs);
        QVERIFY2(r.ok, r.error.c_str());
        const Sequence& s = *r.project.active();
        QCOMPARE(s.trackGroups.size(), size_t(2));
        QVERIFY(s.trackGroups[0].id != s.trackGroups[1].id);
        auto groupNamed = [&](const char* name) {
            for (const TrackGroup& g : s.trackGroups)
                if (g.name == name) return g.id;
            return Id(0);
        };
        QVERIFY(groupNamed("Drums") && groupNamed("Vox"));
        QCOMPARE(s.audioTracks[0].group, groupNamed("Drums"));
        QCOMPARE(s.audioTracks[1].group, groupNamed("Drums"));
        QCOMPARE(s.audioTracks[2].group, groupNamed("Vox"));
        QCOMPARE(s.audioTracks[3].group, groupNamed("Vox"));
        QVERIFY(s.audioTracks[0].lanes.size() == 1 && s.audioTracks[2].lanes.size() == 1);
        QCOMPARE(s.audioTracks[0].lanes[0].pass, s.audioTracks[1].lanes[0].pass);
        QCOMPARE(s.audioTracks[2].lanes[0].pass, s.audioTracks[3].lanes[0].pass);
        QVERIFY(s.audioTracks[0].lanes[0].pass != s.audioTracks[2].lanes[0].pass);
        QCOMPARE(groupMembers(s, groupNamed("Drums")).size(), size_t(2));
    }

    void projectMerge() {
        // The base: clips A and B on V1, C on V2, two captions and a bin.
        Fixture fx;
        const Id a = fx.put(V1, 0, 60, 0), b = fx.put(V1, 100, 60, 100), c = fx.put(V2, 0, 100, 200);
        CaptionTrack subs;
        subs.id = fx.p.newId();
        subs.captions = {{0, 30, "Hello", {}}, {40, 70, "World", {}}};
        fx.s().captionTracks.push_back(subs);
        fx.p.bins = {"Rushes"};
        const Project base = fx.p;
        auto json = [](Project p) {
            p.mergeBase.reset();
            return projectToJson(p);
        };
        auto clip = [](const Project& p, Id id) { return clipById(*p.active(), id); };

        // Mine trims A, adds a bin and grades C; theirs adds markers, moves B and changes a caption.
        Project mine = base;
        clipById(*mine.active(), a)->duration = 50;
        mine.bins.push_back("Selects");
        Effect grade = makeEffect(mine, "color_correct");
        grade.params["exposure"] = 1.5;
        clipById(*mine.active(), c)->effects.push_back(grade);
        Project theirs = base;
        theirs.active()->markers = {Marker{10, 0, "Logo", "", 1}, Marker{20, 0, "Cut here", "", 2}};
        QVERIFY(moveClips(theirs, *theirs.active(), {b}, 100, 0, 0).ok);
        theirs.active()->captionTracks[0].captions[1].text = "Everyone";

        const MergeResult r = mergeProjects(base, mine, theirs);
        QVERIFY2(r.ok, r.error.c_str());
        QVERIFY(r.conflicts.empty());
        QVERIFY(r.renumbered.empty());
        QCOMPARE(clip(r.project, a)->duration, FrameTime(50));
        QCOMPARE(clip(r.project, b)->start, FrameTime(200));
        QCOMPARE(clip(r.project, c)->effects.size(), size_t(1));
        QCOMPARE(clip(r.project, c)->effects[0].p("exposure", 0), 1.5);
        QCOMPARE(r.project.active()->markers.size(), size_t(2));
        QCOMPARE(r.project.active()->captionTracks[0].captions[1].text, std::string("Everyone"));
        QCOMPARE(r.project.bins, (std::vector<std::string>{"Rushes", "Selects"}));
        // Each change is listed with its side.
        auto changed = [&](const MergeResult& m, MergeSide side, Id clipId) {
            return std::any_of(m.changes.begin(), m.changes.end(), [&](const MergeChange& ch) { return ch.side == side && ch.clip == clipId; });
        };
        QVERIFY(changed(r, MergeSide::Mine, a));
        QVERIFY(changed(r, MergeSide::Mine, c));
        QVERIFY(changed(r, MergeSide::Theirs, b));
        QVERIFY(std::any_of(r.changes.begin(), r.changes.end(),
                            [](const MergeChange& ch) { return ch.side == MergeSide::Mine && ch.kind == MergeChange::Added && ch.field == "bins › Selects"; }));
        // The other way round gives the same project.
        const MergeResult back = mergeProjects(base, theirs, mine);
        QVERIFY(back.ok && back.conflicts.empty());
        QCOMPARE(json(back.project), json(r.project));
        // Its merge base is theirs now; saved and opened again, it is the same.
        Project kept;
        QVERIFY(mergeBaseOf(r.project, kept));
        QCOMPARE(json(kept), json(theirs));
        QTemporaryDir dir;
        const std::string file = dir.filePath("merged.montage").toStdString();
        QVERIFY(saveProject(r.project, file));
        Project reopened;
        QVERIFY(loadProject(file, reopened));
        QCOMPARE(projectToJson(reopened), projectToJson(r.project));
        // A side with no changes gives the other side exactly.
        QCOMPARE(json(mergeProjects(base, base, theirs).project), json(theirs));
        QCOMPARE(json(mergeProjects(base, mine, base).project), json(mine));
        QVERIFY(mergeProjects(base, base, theirs).changes.size() > 0 && mergeProjects(base, base, base).changes.empty());

        // Both trimming A differently: one conflict, and either choice gives that side's trim.
        Project theirTrim = base;
        clipById(*theirTrim.active(), a)->duration = 40;
        const MergeResult both = mergeProjects(base, mine, theirTrim);
        QCOMPARE(both.conflicts.size(), size_t(1));
        const MergeConflict& k = both.conflicts[0];
        QCOMPARE(k.kind, MergeConflict::Field);
        QCOMPARE(k.clip, a);
        QCOMPARE(k.field, std::string("duration"));
        QCOMPARE(k.mine, std::string("50"));
        QCOMPARE(k.theirs, std::string("40"));
        QCOMPARE(clip(both.project, a)->duration, FrameTime(50));
        QCOMPARE(clip(mergeProjects(base, mine, theirTrim, {{k.key, MergeSide::Theirs}}).project, a)->duration, FrameTime(40));
        QCOMPARE(clip(mergeProjects(base, mine, theirTrim, {{k.key, MergeSide::Mine}}).project, a)->duration, FrameTime(50));
        // The same trim on both sides is taken once.
        Project sameTrim = base;
        clipById(*sameTrim.active(), a)->duration = 50;
        const MergeResult same = mergeProjects(base, mine, sameTrim);
        QVERIFY(same.conflicts.empty());
        QCOMPARE(clip(same.project, a)->duration, FrameTime(50));
        QVERIFY(changed(same, MergeSide::Both, a));
        // Removed on one side and changed on the other.
        Project removed = base;
        QVERIFY(removeClips(removed, *removed.active(), {b}, false).ok);
        const MergeResult gone = mergeProjects(base, removed, theirs);
        QCOMPARE(gone.conflicts.size(), size_t(1));
        QCOMPARE(gone.conflicts[0].kind, MergeConflict::Removed);
        QVERIFY(!clip(gone.project, b));
        QCOMPARE(clip(mergeProjects(base, removed, theirs, {{gone.conflicts[0].key, MergeSide::Theirs}}).project, b)->start, FrameTime(200));

        // Ids both sides made: theirs are renumbered and what refers to them follows.
        Project mineNew = base, theirsNew = base;
        auto place = [](Project& p, Id media, TrackRef t, FrameTime start, FrameTime len) {
            Clip x = makeClip(p, *p.findMedia(media), t.kind, *p.active());
            x.start = start;
            x.duration = len;
            return overwrite(p, *p.active(), t, x).created.at(0);
        };
        const Id d = place(mineNew, fx.media, V2, 200, 30);
        const Id e = place(theirsNew, fx.media, V1, 300, 30);
        QCOMPARE(d, e);  // (made from the same next id)
        Transition fade;
        fade.id = theirsNew.newId();
        fade.clipB = e;
        theirsNew.active()->videoTracks[0].transitions.push_back(fade);
        // Theirs' clip has a node graph (a bin item following the clip's own motion): its nodes' ids, the media and the
        // followed clip go along with the renumbering.
        CompositeNode bin;
        bin.key = 1;
        bin.source = "media";
        bin.media = fx.media;
        CompositeNode follow;
        follow.key = 2;
        follow.id = theirsNew.newId();
        follow.kind = "track";
        follow.follow = e;
        bin.id = theirsNew.newId();
        CompositeGraph& theirGraph = clipById(*theirsNew.active(), e)->composite;
        theirGraph.nodes = {bin, follow};
        theirGraph.links = {{1, 2, 0}, {2, 0, 0}};
        QVERIFY(validComposite(theirGraph));
        // Mine made fades too, the second with the same id as theirs' node.
        for (int k = 0; k < 2; ++k) {
            Transition mineFade;
            mineFade.id = mineNew.newId();
            (k ? mineFade.clipA : mineFade.clipB) = d;  // in, then out
            mineNew.active()->videoTracks[1].transitions.push_back(mineFade);
        }
        const Id clash = mineNew.active()->videoTracks[1].transitions.back().id;
        QCOMPARE(clash, follow.id);
        const MergeResult ids = mergeProjects(base, mineNew, theirsNew);
        QVERIFY(ids.ok && ids.conflicts.empty());
        QVERIFY(ids.renumbered.count(e));
        const Id e2 = ids.renumbered.at(e);
        QVERIFY(clip(ids.project, d) && clip(ids.project, e2));
        QCOMPARE(clip(ids.project, d)->start, FrameTime(200));
        QCOMPARE(clip(ids.project, e2)->start, FrameTime(300));
        QCOMPARE(ids.project.active()->videoTracks[0].transitions.size(), size_t(1));
        QCOMPARE(ids.project.active()->videoTracks[0].transitions[0].clipB, e2);
        QVERIFY(ids.project.nextId > e2);
        QCOMPARE(clip(ids.project, e2)->composite.nodes.size(), size_t(2));
        QCOMPARE(clip(ids.project, e2)->composite.nodes[0].media, fx.media);
        const CompositeNode& followed = clip(ids.project, e2)->composite.nodes[1];
        QCOMPARE(followed.follow, e2);
        QVERIFY(followed.id != clash && ids.renumbered.count(follow.id) && ids.renumbered.at(follow.id) == followed.id);
        std::set<Id> seen;  // every id once
        bool unique = true;
        for (const Sequence& sq : ids.project.sequences)
            for (const Track& t : sq.videoTracks)
                for (const Clip& x : t.clips) unique = unique && seen.insert(x.id).second && seen.insert(x.motion.id).second;
        QVERIFY(unique);

        // Clips from both sides overlapping on a track: theirs goes on a new track until it is settled.
        Project longer = base, added = base;
        clipById(*longer.active(), a)->duration = 90;  // over 0..90, where B starts at 100
        const Id f = place(added, fx.media, V1, 70, 25);  // in the gap at 70..95 in theirs
        const MergeResult lap = mergeProjects(base, longer, added);
        QCOMPARE(lap.conflicts.size(), size_t(1));
        const MergeConflict& o = lap.conflicts[0];
        QCOMPARE(o.kind, MergeConflict::Overlap);
        QVERIFY(o.canBoth);
        QCOMPARE(o.choice, MergeSide::Both);
        QCOMPARE(lap.newTracks, 1);
        const Sequence& ls = *lap.project.active();
        QCOMPARE(ls.videoTracks.size(), base.active()->videoTracks.size() + 1);
        QCOMPARE(ls.videoTracks.back().clips.size(), size_t(1));
        QCOMPARE(ls.videoTracks.back().clips[0].id, f);
        QCOMPARE(clip(lap.project, a)->duration, FrameTime(90));
        const MergeResult keepMine = mergeProjects(base, longer, added, {{o.key, MergeSide::Mine}});
        QVERIFY(!clip(keepMine.project, f) && clip(keepMine.project, a));
        QCOMPARE(keepMine.project.active()->videoTracks.size(), base.active()->videoTracks.size());
        const MergeResult keepTheirs = mergeProjects(base, longer, added, {{o.key, MergeSide::Theirs}});
        QVERIFY(clip(keepTheirs.project, f) && !clip(keepTheirs.project, a));
        QCOMPARE(keepTheirs.project.active()->videoTracks.size(), base.active()->videoTracks.size());

        // The merge base a copy keeps.
        Project copy = base;
        QVERIFY(!mergeBaseOf(copy, kept));
        setMergeBase(copy, base);
        MergeBase found;
        QVERIFY(commonMergeBase(base, copy, found));
        QCOMPARE(json(found.base), json(base));

        // Both add an effect to C: the same order whichever side is mine.
        Project fxMine = base, fxTheirs = base;
        clipById(*fxMine.active(), c)->effects.push_back(makeEffect(fxMine, "color_correct"));
        fxTheirs.nextId += 5;  // (ids of their own, apart from mine's)
        clipById(*fxTheirs.active(), c)->effects.push_back(makeEffect(fxTheirs, "color_correct"));
        QCOMPARE(json(mergeProjects(base, fxMine, fxTheirs).project), json(mergeProjects(base, fxTheirs, fxMine).project));
        QCOMPARE(clip(mergeProjects(base, fxMine, fxTheirs).project, c)->effects.size(), size_t(2));

        // A clip each side moved to another track: one conflict, mine's place kept unless theirs is chosen.
        Project toV2 = base, toV3 = base;
        QVERIFY(moveClips(toV2, *toV2.active(), {b}, 0, 1, 0).ok);
        QVERIFY(moveClips(toV3, *toV3.active(), {b}, 0, 2, 0).ok);
        const MergeResult moved = mergeProjects(base, toV2, toV3);
        QCOMPARE(moved.conflicts.size(), size_t(1));
        QCOMPARE(moved.conflicts[0].kind, MergeConflict::Moved);
        auto tracksWith = [](const Project& p, Id id) {
            int n = 0, at = -1;
            for (size_t i = 0; i < p.active()->videoTracks.size(); ++i)
                for (const Clip& x : p.active()->videoTracks[i].clips)
                    if (x.id == id) ++n, at = int(i);
            return std::make_pair(n, at);
        };
        QCOMPARE(tracksWith(moved.project, b), std::make_pair(1, 1));
        QCOMPARE(tracksWith(mergeProjects(base, toV2, toV3, {{moved.conflicts[0].key, MergeSide::Theirs}}).project, b), std::make_pair(1, 2));

        // Theirs moves B onto a clip mine added: Mine keeps B where it was.
        Project mineAdds = base, theirsMoves = base;
        const Id g = place(mineAdds, fx.media, V1, 300, 40);
        QVERIFY(moveClips(theirsMoves, *theirsMoves.active(), {b}, 210, 0, 0).ok);  // B to 310..370
        const MergeResult onto = mergeProjects(base, mineAdds, theirsMoves);
        QCOMPARE(onto.conflicts.size(), size_t(1));
        QCOMPARE(onto.conflicts[0].kind, MergeConflict::Overlap);
        const MergeResult keepB = mergeProjects(base, mineAdds, theirsMoves, {{onto.conflicts[0].key, MergeSide::Mine}});
        QVERIFY(clip(keepB.project, g));
        QCOMPARE(clip(keepB.project, b)->start, FrameTime(100));

        // Merged twice from the same copy: the second time their earlier clip is not brought in again, and a
        // clip of theirs renumbered the first time takes their later change.
        Project editor = base, assistant = base;
        setMergeBase(assistant, base);
        const Id editorClip = place(editor, fx.media, V2, 400, 20);
        const Id assistantClip = place(assistant, fx.media, V1, 400, 20);
        QCOMPARE(editorClip, assistantClip);
        const MergeResult first = mergeProjects(base, editor, assistant);
        QVERIFY(first.ok && first.conflicts.empty());
        const Id renamed = first.renumbered.at(assistantClip);
        QCOMPARE(first.project.mergeIds.at(assistantClip), renamed);
        Project assistant2 = assistant;
        clipById(*assistant2.active(), assistantClip)->duration = 10;
        const Id later = place(assistant2, fx.media, V1, 500, 20);
        MergeBase again;
        QVERIFY(commonMergeBase(first.project, assistant2, again));
        QVERIFY(again.baseInTheirIds);
        const MergeResult second = mergeProjects(again, first.project, assistant2);
        QVERIFY2(second.ok && second.conflicts.empty(), second.conflicts.empty() ? "" : second.conflicts[0].key.c_str());
        QCOMPARE(clip(second.project, renamed)->duration, FrameTime(10));
        QCOMPARE(clip(second.project, editorClip)->start, FrameTime(400));
        QCOMPARE(clip(second.project, editorClip)->duration, FrameTime(20));
        QCOMPARE(second.project.active()->videoTracks.size(), base.active()->videoTracks.size());
        int clips = 0;
        for (const Track& t : second.project.active()->videoTracks) clips += int(t.clips.size());
        int baseClips = 0;
        for (const Track& t : base.active()->videoTracks) baseClips += int(t.clips.size());
        QCOMPARE(clips, baseClips + 3);  // the editor's, the assistant's first and later ones
        QVERIFY(std::any_of(second.project.active()->videoTracks[0].clips.begin(), second.project.active()->videoTracks[0].clips.end(),
                            [&](const Clip& x) { return x.start == 500 && x.id != editorClip && x.id != renamed; }));
        (void)later;

        // A Dialogue Alignment names its take's media as text: renumbered with it.
        Project mediaMine = base, mediaTheirs = base;
        auto addMedia = [](Project& p) {
            MediaItem m = p.media[0];
            m.id = p.newId();
            m.name = "take2.mov";
            p.media.push_back(m);
            return m.id;
        };
        addMedia(mediaMine);
        const Id take = addMedia(mediaTheirs);
        Effect align;
        align.id = mediaTheirs.newId();
        align.type = "dialogue_align";
        align.strings["media"] = std::to_string(take);
        clipById(*mediaTheirs.active(), a)->effects.push_back(align);
        const MergeResult withTake = mergeProjects(base, mediaMine, mediaTheirs);
        QVERIFY(withTake.renumbered.count(take));
        QCOMPARE(clip(withTake.project, a)->effects.back().s("media"), std::to_string(withTake.renumbered.at(take)));

        // A compressor keyed from a track both sides made: its sidechain follows the track's new id.
        Project trackMine = base, trackTheirs = base;
        auto addAudio = [](Project& p) {
            Track t;
            t.id = p.newId();
            t.name = "A9";
            p.active()->audioTracks.push_back(t);
            return t.id;
        };
        addAudio(trackMine);
        const Id voice = addAudio(trackTheirs);
        Effect duck = makeEffect(trackTheirs, "compressor");
        duck.strings["sidechain"] = std::to_string(voice);
        trackTheirs.active()->audioTracks[0].effects.push_back(duck);
        const MergeResult keyed = mergeProjects(base, trackMine, trackTheirs);
        QVERIFY(keyed.ok && keyed.renumbered.count(voice));
        QCOMPARE(keyed.project.active()->audioTracks[0].effects.back().s("sidechain"), std::to_string(keyed.renumbered.at(voice)));

        // The sequence's frame height is the work (both changing it is a conflict); a track's drawn height is not.
        Project tallMine = base, tallTheirs = base;
        tallMine.active()->height = 720, tallTheirs.active()->height = 540;
        tallMine.active()->videoTracks[0].height = 80, tallTheirs.active()->videoTracks[0].height = 120;
        const MergeResult tall = mergeProjects(base, tallMine, tallTheirs);
        QCOMPARE(tall.conflicts.size(), size_t(1));
        QCOMPARE(tall.conflicts[0].field, std::string("height"));
        QCOMPARE(mergeProjects(base, tallMine, tallTheirs, {{tall.conflicts[0].key, MergeSide::Theirs}}).project.active()->height, 540);
        QCOMPARE(tall.project.active()->videoTracks[0].height, 80);

        // Mine moves B to V2, theirs trims it where it was: taking theirs leaves it once, on V1, trimmed.
        Project bMoved = base, bTrimmed = base;
        QVERIFY(moveClips(bMoved, *bMoved.active(), {b}, 0, 1, 0).ok);
        clipById(*bTrimmed.active(), b)->duration = 30;
        const MergeResult split = mergeProjects(base, bMoved, bTrimmed);
        QCOMPARE(tracksWith(split.project, b), std::make_pair(1, 1));
        std::map<std::string, MergeSide> takeTheirs;
        for (const MergeConflict& x : split.conflicts) takeTheirs[x.key] = MergeSide::Theirs;
        const MergeResult theirsTaken = mergeProjects(base, bMoved, bTrimmed, takeTheirs);
        QCOMPARE(tracksWith(theirsTaken.project, b), std::make_pair(1, 0));
        QCOMPARE(clip(theirsTaken.project, b)->duration, FrameTime(30));
    }

    void timelineCompare() {
        // The old cut: three shots of the same file on V1 (the middle one with its sound), a title on V2 and an extra
        // shot on V2 later on.
        Fixture fx;
        Sequence& old = fx.s();
        const Id c1 = fx.put(V1, 0, 60, 0);
        const Result mid = placeMedia(fx.p, old, fx.media, 60, 100, 160, V1, A1, false);
        QVERIFY(mid.ok);
        const Id c2 = mid.created[0];
        const Id c3 = fx.put(V1, 120, 60, 200);
        Clip title = makeGeneratorClip(fx.p, "title", 30);
        title.start = 10;
        title.generator.strings["text"] = "Hello";
        const Id titleId = title.id;
        QVERIFY(overwrite(fx.p, old, V2, title).ok);
        const Id extra = fx.put(V2, 200, 20, 250);
        QVERIFY(compareSequences(fx.p, old, old).empty());  // nothing changed
        // The new cut: shot 1 trimmed 10 frames at the head and everything rippled up; shots 2 and 3 swapped; shot 3
        // blurred; the title on V3; the extra shot gone; a new shot at the end.
        Sequence cut = old;
        cut.id = fx.p.newId();
        while (cut.videoTracks.size() < 3) cut.videoTracks.push_back(makeTrack(fx.p, TrackKind::Video, "V3"));
        Clip* n1 = clipById(cut, c1);
        n1->sourceIn = 10, n1->duration = 50;
        clipById(cut, c3)->start = 50;
        clipById(cut, c2)->start = 110;
        for (Clip& a : cut.audioTracks[0].clips) a.start = 110;
        cut.videoTracks[0].clips = {*clipById(cut, c1), *clipById(cut, c3), *clipById(cut, c2)};
        cut.videoTracks[0].clips[1].effects.push_back(makeEffect("gaussian_blur", fx.p.newId()));
        Clip movedTitle = *clipById(cut, titleId);
        cut.videoTracks[1].clips.clear();
        cut.videoTracks[2].clips = {movedTitle};
        Clip added = makeClip(fx.p, *fx.p.findMedia(fx.media), TrackKind::Video, cut);
        added.start = 170, added.duration = 30, added.sourceIn = 280;
        cut.videoTracks[0].clips.push_back(added);
        const auto changes = compareSequences(fx.p, old, cut);
        auto find = [&](Id before, Id after) -> const TimelineChange* {
            for (const auto& c : changes)
                if (c.before == before && c.after == after) return &c;
            return nullptr;
        };
        const TimelineChange* t1 = find(c1, c1);
        QVERIFY(t1 && t1->kind == ChangeKind::Trimmed);
        QCOMPARE(t1->details, std::string("in +10"));
        const TimelineChange* t3 = find(c3, c3);
        QVERIFY(t3 && t3->kind == ChangeKind::Changed && t3->details == "effects");  // slid up, but kept its place
        const TimelineChange* t2 = find(c2, c2);
        QVERIFY(t2 && t2->kind == ChangeKind::Moved);
        QCOMPARE(t2->details, std::string("changed places"));
        const TimelineChange* tt = find(titleId, titleId);
        QVERIFY(tt && tt->kind == ChangeKind::Moved && tt->details == "V2 → V3");
        const TimelineChange* gone = find(extra, 0);
        QVERIFY(gone && gone->kind == ChangeKind::Removed && gone->at == 200);
        const TimelineChange* fresh = find(0, added.id);
        QVERIFY(fresh && fresh->kind == ChangeKind::Added && fresh->at == 170);
        // Shot 2's sound only slid along: nothing more. In time order.
        QCOMPARE(changes.size(), size_t(6));
        QVERIFY(std::is_sorted(changes.begin(), changes.end(), [](const auto& a, const auto& b) { return a.at < b.at; }));
        // A retitled card is a change; the linked sound of a removed shot is not listed again.
        clipById(cut, titleId)->generator.strings["text"] = "Goodbye";
        const auto retitled = compareSequences(fx.p, old, cut);
        QCOMPARE(retitled.size(), size_t(6));
        for (const auto& c : retitled)
            if (c.after == titleId) QCOMPARE(c.details, std::string("V2 → V3, title"));
        Sequence noMid = old;
        QVERIFY(removeClips(fx.p, noMid, linkedClips(noMid, c2), false).ok);
        const auto lost = compareSequences(fx.p, old, noMid);
        QCOMPARE(lost.size(), size_t(1));
        QVERIFY(lost[0].kind == ChangeKind::Removed && lost[0].before == c2);
        QCOMPARE(std::string(changeKindName(ChangeKind::Trimmed)), std::string("Trimmed"));
    }

    void picturesKeptBetweenCuts() {
        // The old cut: a 0-40 (source 0), b 40-70 (source 100), c 70-90 (source 200). The new one: a new shot at the
        // head pushes it along 10 frames, b loses 5 frames at its head, c is blurred.
        Fixture fx;
        Sequence& old = fx.s();
        fx.put(V1, 0, 40, 0);
        const Id b = fx.put(V1, 40, 30, 100);
        const Id c = fx.put(V1, 70, 20, 200);
        Sequence cut = old;
        cut.id = fx.p.newId();
        for (Clip& x : cut.videoTracks[0].clips) x.start += 10;
        Clip* nb = clipById(cut, b);
        nb->sourceIn = 105, nb->duration = 25, nb->start = 50;
        Clip* nc = clipById(cut, c);
        nc->start = 75;
        nc->effects.push_back(makeEffect("gaussian_blur", fx.p.newId()));
        Clip fresh = makeClip(fx.p, *fx.p.findMedia(fx.media), TrackKind::Video, cut);
        fresh.start = 0, fresh.duration = 10, fresh.sourceIn = 300;
        cut.videoTracks[0].clips.insert(cut.videoTracks[0].clips.begin(), fresh);
        std::vector<FrameTime> same = samePictureFrames(fx.p, old, cut, 0, 100);
        QCOMPARE(same.size(), size_t(100));
        for (FrameTime t = 0; t < 10; ++t) QCOMPARE(same[size_t(t)], FrameTime(-1));   // the new shot
        for (FrameTime t = 10; t < 50; ++t) QCOMPARE(same[size_t(t)], t - 10);         // a, slid along
        for (FrameTime t = 50; t < 75; ++t) QCOMPARE(same[size_t(t)], t - 5);          // b, trimmed: its source 105 was frame 45
        for (FrameTime t = 75; t < 95; ++t) QCOMPARE(same[size_t(t)], FrameTime(-1));  // c, blurred
        for (FrameTime t = 95; t < 100; ++t) QCOMPARE(same[size_t(t)], t);             // after both: black in both
        // From a later frame on; a trimmed clip that fades in is new (its fade falls on other frames); another size is new.
        same = samePictureFrames(fx.p, old, cut, 40, 20);
        QVERIFY(same[0] == 30 && same[10] == 45);
        clipById(cut, b)->animIn.type = "fade";
        same = samePictureFrames(fx.p, old, cut, 0, 100);
        QVERIFY(same[20] == 10 && same[50] == -1 && same[74] == -1);
        clipById(cut, b)->animIn = {};
        // A new role or label changes no picture; a graphic's text, a grade, or keyed motion on a trimmed clip does.
        Clip* na = &cut.videoTracks[0].clips[1];
        na->role = "Dialogue", na->colorLabel = 3;
        QCOMPARE(samePictureFrames(fx.p, old, cut, 0, 100)[20], FrameTime(10));
        na->fields["title"] = "Fixed typo";
        QCOMPARE(samePictureFrames(fx.p, old, cut, 0, 100)[20], FrameTime(-1));
        na->fields.clear();
        na->grade.nodes.emplace_back();
        QCOMPARE(samePictureFrames(fx.p, old, cut, 0, 100)[20], FrameTime(-1));
        na->grade = {};
        clipById(cut, b)->motion.params["opacity"].addKey(0, 1);
        clipById(cut, b)->motion.params["opacity"].addKey(10, 0.5);
        same = samePictureFrames(fx.p, old, cut, 0, 100);
        QVERIFY(same[20] == 10 && same[60] == -1);
        cut.width = 1280;
        same = samePictureFrames(fx.p, old, cut, 0, 100);
        QVERIFY(std::all_of(same.begin(), same.end(), [](FrameTime t) { return t == -1; }));
    }

    void reconformToNewCut() {
        // The old cut: A 0-60 (from 0), B 60-100 (from 0), A 100-150 (from 100), B 150-180 (from 100).
        Fixture fx;
        fx.p.sequences.reserve(8);  // `old` stays put as sequences are added
        MediaItem b = *fx.p.findMedia(fx.media);
        b.id = fx.p.newId();
        b.name = "b.mov";
        b.path = "/nonexistent/b.mov";
        fx.p.media.push_back(b);
        auto shot = [&](Sequence& s, Id media, FrameTime at, FrameTime len, double in) {
            Clip c = makeClip(fx.p, *fx.p.findMedia(media), TrackKind::Video, s);
            c.start = at, c.duration = len, c.sourceIn = in;
            c.name = fx.p.findMedia(media)->name;
            QVERIFY(overwrite(fx.p, s, V1, c).ok);
        };
        Sequence& old = fx.s();
        old.name = "Cut 1";
        shot(old, fx.media, 0, 60, 0);
        shot(old, b.id, 60, 40, 0);
        shot(old, fx.media, 100, 50, 100);
        shot(old, b.id, 150, 30, 100);
        const CutChanges none = cutChanges(fx.p, old, old);
        QCOMPARE(none.events.size(), size_t(1));  // one stretch, unchanged
        QVERIFY(none.events[0].kind == CutEventKind::Same && none.events[0].shots == 4 && none.changed() == 0);
        // The new cut: the first shot 10 frames shorter at the head, the third before the second, the second 10 frames
        // longer, the fourth gone and a new shot at the end.
        Sequence cut = makeSequence(fx.p, "Cut 2", 1920, 1080, Rational{30, 1});
        shot(cut, fx.media, 0, 50, 10);
        shot(cut, fx.media, 50, 50, 100);
        shot(cut, b.id, 100, 50, 0);
        shot(cut, fx.media, 150, 20, 250);
        fx.p.sequences.push_back(cut);
        const CutChanges ch = cutChanges(fx.p, old, cut);
        using K = CutEventKind;
        const std::vector<K> kinds{K::Trimmed, K::Same, K::Same, K::Deleted, K::Moved, K::Extended, K::Inserted};
        QCOMPARE(ch.events.size(), kinds.size());
        for (size_t i = 0; i < kinds.size(); ++i) QCOMPARE(int(ch.events[i].kind), int(kinds[i]));
        QCOMPARE(ch.changed(), 5);
        auto is = [&](size_t i, FrameTime oi, FrameTime oo, FrameTime ni, FrameTime no) {
            const CutEvent& e = ch.events[i];
            return e.oldIn == oi && e.oldOut == oo && e.newIn == ni && e.newOut == no;
        };
        QVERIFY(is(0, 0, 10, 0, 0));
        QVERIFY(is(1, 10, 60, 0, 50) && ch.events[1].shift() == -10 && ch.events[1].shot == "clip.mov");
        QVERIFY(is(2, 100, 150, 50, 100));
        QVERIFY(is(3, 150, 180, 100, 100) && ch.events[3].shot == "b.mov");
        QVERIFY(is(4, 60, 100, 100, 140) && ch.events[4].shift() == 40);
        QVERIFY(ch.events[5].newIn == 140 && ch.events[5].newOut == 150 && ch.events[5].shot == "b.mov");
        QVERIFY(ch.events[6].newIn == 150 && ch.events[6].newOut == 170 && ch.events[6].length() == 20);
        std::string error;
        Sequence fast = cut;
        fast.fps = {25, 1};
        QVERIFY(cutChanges(fx.p, old, fast, &error).events.empty() && !error.empty());

        // The lists.
        const std::string csv = changeListCsv(ch);
        QCOMPARE(int(std::count(csv.begin(), csv.end(), '\n')), 8);
        QVERIFY(csv.find("5,Moved,b.mov,1,00:00:02:00,00:00:03:10,00:00:03:10,00:00:04:20,40,+40") != std::string::npos);
        const std::string edl = changeEdl(ch);
        QVERIFY(edl.find("001  OLDCUT   V     C        00:00:00:10 00:00:02:00 00:00:00:00 00:00:01:20") != std::string::npos);
        QVERIFY(edl.find("NEWCUT   V     C        00:00:05:00 00:00:05:20 00:00:05:00 00:00:05:20") != std::string::npos);
        QVERIFY(edl.find("* DELETED: b.mov 00:00:05:00 00:00:06:00") != std::string::npos);
        QVERIFY(edl.find("* CHANGE: MOVED (+40 FRAMES)") != std::string::npos);

        // A mix laid out against the old cut: one music clip under all of it with the fader riding down, a title with
        // a fade in over the third shot, a marker and a caption.
        Sequence mix = old;
        mix.id = fx.p.newId();
        mix.name = "Mix";
        Clip music = makeClip(fx.p, *fx.p.findMedia(fx.media), TrackKind::Audio, mix);
        music.start = 0, music.duration = 180, music.sourceIn = 0;
        QVERIFY(overwrite(fx.p, mix, A1, music).ok);
        mix.audioTracks[0].volumeAuto.addKey(0, 0);
        mix.audioTracks[0].volumeAuto.addKey(180, -18);
        Clip title = makeGeneratorClip(fx.p, "title", 30);
        title.start = 110;
        QVERIFY(overwrite(fx.p, mix, V2, title).ok);
        mix.videoTracks[1].transitions.push_back(Transition{fx.p.newId(), "cross_dissolve", 0, title.id, 10, {}});
        mix.markers.push_back(Marker{120, 0, "Hit", "", 0});
        CaptionTrack subs;
        subs.id = fx.p.newId();
        subs.captions.push_back(Caption{20, 40, "Hello", {}});
        mix.captionTracks.push_back(subs);
        // ADR cues: one in the third shot (its take the title, for the sake of it), one starting in the trimmed head, one
        // in the deleted shot, one running past the end of the second shot.
        auto adr = [&](const char* name, FrameTime a0, FrameTime a1, Id clip) {
            AdrCue q;
            q.id = fx.p.newId(), q.name = name, q.start = a0, q.end = a1, q.clip = clip;
            return q;
        };
        mix.adrCues = {adr("B1", 5, 30, 0), adr("D1", 90, 110, 0), adr("A1", 120, 140, title.id), adr("C1", 160, 175, 0)};
        // A send's level, the mute lane and a bus's fader ride along with the fader's.
        Bus ret;
        ret.id = fx.p.newId();
        ret.name = "Reverb";
        mix.buses.push_back(ret);
        Send toRet;
        toRet.bus = ret.id;
        toRet.levelAuto.addKey(0, 0);
        toRet.levelAuto.addKey(180, -18);
        mix.audioTracks[0].sends.push_back(toRet);
        mix.audioTracks[0].muteAuto.keys = {Keyframe{70, 0, Interp::Hold}, Keyframe{80, 1, Interp::Hold}};
        mix.buses[0].volumeAuto.addKey(0, 0);
        mix.buses[0].volumeAuto.addKey(180, -18);
        fx.p.sequences.push_back(mix);
        QVERIFY(!reconformSequence(fx.p, mix.id, CutChanges{}, cut.id).sequence);  // nothing to conform to
        CutChanges at25 = ch;
        at25.fps = {25, 1};
        QVERIFY(!reconformSequence(fx.p, mix.id, at25, cut.id).sequence);
        const ReconformResult r = reconformSequence(fx.p, mix.id, ch, cut.id, {}, &error);
        QVERIFY2(r.sequence, error.c_str());
        QCOMPARE(r.pieces, 3);
        QCOMPARE(r.inserts, 2);
        const Sequence& out = *fx.p.findSequence(r.sequence);
        QCOMPARE(out.name, std::string("Mix (Conformed)"));
        // The picture: the kept stretches where the new cut has them, and its new material (labelled) after them.
        const auto& v = out.videoTracks[0].clips;
        QCOMPARE(v.size(), size_t(5));
        const FrameTime starts[] = {0, 50, 100, 140, 150}, lengths[] = {50, 50, 40, 10, 20};
        const double ins[] = {10, 100, 0, 40, 250};
        for (size_t i = 0; i < 5; ++i) {
            QCOMPARE(v[i].start, starts[i]);
            QCOMPARE(v[i].duration, lengths[i]);
            QCOMPARE(v[i].sourceIn, ins[i]);
            QCOMPARE(v[i].colorLabel != 0, i >= 3);
        }
        // The music cut with them, the fader's ride carried along (at 120 it is where the old cut was at 80).
        const Track& a = out.audioTracks[0];
        QCOMPARE(a.clips.size(), size_t(3));
        QCOMPARE(a.clips[2].start, FrameTime(100));
        QCOMPARE(a.clips[2].sourceIn, 60.0);
        QVERIFY(std::fabs(a.volumeAuto.at(120) - -8.0) < 1e-6);
        QVERIFY(std::fabs(a.volumeAuto.at(25) - -3.5) < 1e-6);
        QVERIFY(std::fabs(a.volumeAuto.at(70) - -12.0) < 1e-6);
        QCOMPARE(a.sends.size(), size_t(1));
        QCOMPARE(a.sends[0].bus, out.buses.at(0).id);
        QVERIFY(std::fabs(a.sends[0].levelAuto.at(120) - -8.0) < 1e-6);
        QVERIFY(std::fabs(out.buses[0].volumeAuto.at(120) - -8.0) < 1e-6);
        QVERIFY(laneMuted(a.muteAuto, false, 120) && laneMuted(a.muteAuto, false, 70) && !laneMuted(a.muteAuto, false, 25));
        // The title over the third shot, with its fade; the marker and the caption with their stretches.
        const Track& v2 = out.videoTracks[1];
        QCOMPARE(v2.clips.size(), size_t(1));
        QCOMPARE(v2.clips[0].start, FrameTime(60));
        QCOMPARE(v2.transitions.size(), size_t(1));
        QCOMPARE(v2.transitions[0].clipB, v2.clips[0].id);
        QVERIFY(v2.clips[0].id != title.id);
        const auto hit = std::find_if(out.markers.begin(), out.markers.end(), [](const Marker& m) { return m.name == "Hit"; });
        QVERIFY(hit != out.markers.end() && hit->t == 70);
        QCOMPARE(out.markers.size(), size_t(5));  // and one for each insert and each cut
        QCOMPARE(out.captionTracks[0].captions.size(), size_t(1));
        QCOMPARE(out.captionTracks[0].captions[0].start, FrameTime(10));
        QCOMPARE(out.captionTracks[0].captions[0].end, FrameTime(30));
        // The cues go with their lines: the one in the trimmed head starts where its stretch now does, the deleted one goes.
        QCOMPARE(out.adrCues.size(), size_t(3));
        QCOMPARE(out.adrCues[0].name, std::string("B1"));
        QVERIFY(out.adrCues[0].start == 0 && out.adrCues[0].end == 20);
        QCOMPARE(out.adrCues[1].name, std::string("A1"));
        QVERIFY(out.adrCues[1].start == 70 && out.adrCues[1].end == 90);
        QCOMPARE(out.adrCues[1].clip, v2.clips[0].id);  // its takes come along (here, the title's copy)
        QCOMPARE(out.adrCues[2].name, std::string("D1"));
        QVERIFY(out.adrCues[2].start == 130 && out.adrCues[2].end == 140);
        QVERIFY(out.adrCues[0].id != fx.p.findSequence(mix.id)->adrCues[0].id);
        // The source is untouched; without filling, the new material is a gap.
        QCOMPARE(fx.p.findSequence(mix.id)->videoTracks[0].clips.size(), size_t(4));
        ReconformOptions bare;
        bare.fillFromNewCut = false;
        bare.markers = false;
        bare.name = "Bare";
        const ReconformResult r2 = reconformSequence(fx.p, mix.id, ch, cut.id, bare);
        const Sequence& out2 = *fx.p.findSequence(r2.sequence);
        QCOMPARE(out2.videoTracks[0].clips.size(), size_t(3));
        QCOMPARE(out2.markers.size(), size_t(1));
        QCOMPARE(out2.duration(), FrameTime(140));
    }

    void reconformEdgeCases() {
        Fixture fx;
        fx.p.sequences.reserve(8);
        MediaItem b = *fx.p.findMedia(fx.media);
        b.id = fx.p.newId();
        b.name = "b.mov";
        b.path = "/nonexistent/b.mov";
        fx.p.media.push_back(b);
        MediaItem c = b;
        c.id = fx.p.newId();
        c.name = "c.mov";
        c.path = "/nonexistent/c.mov";
        fx.p.media.push_back(c);
        auto shot = [&](Sequence& s, Id media, FrameTime at, FrameTime len, double in) {
            Clip k = makeClip(fx.p, *fx.p.findMedia(media), TrackKind::Video, s);
            k.start = at, k.duration = len, k.sourceIn = in;
            k.name = fx.p.findMedia(media)->name;
            QVERIFY(overwrite(fx.p, s, V1, k).ok);
        };
        using K = CutEventKind;
        // Black matches nothing on its own: the old cut's gap between A and B is taken out, and the new cut's black slug
        // after B (where the old cut had none) is new, written from reel BL.
        {
            Sequence old = makeSequence(fx.p, "Old", 1920, 1080, Rational{25, 1});
            shot(old, fx.media, 0, 60, 0);
            shot(old, b.id, 108, 52, 0);
            Sequence cut = makeSequence(fx.p, "New", 1920, 1080, Rational{25, 1});
            shot(cut, fx.media, 0, 60, 0);
            shot(cut, b.id, 60, 52, 0);
            shot(cut, c.id, 160, 40, 0);
            const CutChanges ch = cutChanges(fx.p, old, cut);
            QStringList kinds;
            for (const CutEvent& e : ch.events) kinds << cutEventName(e.kind);
            QCOMPARE(kinds.join(","), QString("Same,Deleted,Same,Inserted,Inserted"));
            QVERIFY(ch.events[1].black && ch.events[3].black && !ch.events[4].black);
            QCOMPARE(ch.events[3].newIn, FrameTime(112));
            const std::string edl = changeEdl(ch);
            QVERIFY(edl.find("003  BL       V     C        00:00:00:00 00:00:01:23 00:00:04:12 00:00:06:10") != std::string::npos);
            // A gap kept between the same two shots stays where it is (it goes with its neighbours).
            Sequence same = old;
            QCOMPARE(cutChanges(fx.p, old, same).events.size(), size_t(1));
        }
        // A sequence cut to the old version: its tail past the old cut's end goes on with the last stretch, and an eased
        // fader ride keeps its shape where the stretches cut it.
        {
            Sequence old = makeSequence(fx.p, "Old", 1920, 1080, Rational{25, 1});
            shot(old, fx.media, 0, 50, 0);
            shot(old, b.id, 50, 50, 0);
            Sequence cut = makeSequence(fx.p, "New", 1920, 1080, Rational{25, 1});
            shot(cut, fx.media, 0, 40, 10);
            shot(cut, b.id, 40, 50, 0);
            fx.p.sequences.push_back(cut);
            const Id cutId = cut.id;
            Sequence mix = old;
            mix.id = fx.p.newId();
            mix.name = "Mix";
            Clip music = makeClip(fx.p, *fx.p.findMedia(fx.media), TrackKind::Audio, mix);
            music.start = 0, music.duration = 130, music.sourceIn = 0;
            QVERIFY(overwrite(fx.p, mix, A1, music).ok);
            Param& pan = mix.audioTracks[0].panAuto;
            pan.addKey(0, -1, Interp::Smooth);
            pan.addKey(100, 1);
            fx.p.sequences.push_back(mix);
            const Param original = pan;
            const CutChanges ch = cutChanges(fx.p, old, *fx.p.findSequence(cutId));
            const ReconformResult r = reconformSequence(fx.p, mix.id, ch, cutId);
            QVERIFY(r.sequence);
            const Track& a = fx.p.findSequence(r.sequence)->audioTracks[0];
            // One stretch (the head trim aside), so the music is one clip, running on to 120 with what came after 100.
            QCOMPARE(a.clips.size(), size_t(1));
            QCOMPARE(a.clips[0].sourceIn, 10.0);
            QCOMPARE(a.clips[0].end(), FrameTime(120));
            for (FrameTime t : {0, 5, 20, 39, 45, 70, 89, 110})
                QVERIFY2(std::fabs(a.panAuto.at(t) - original.at(t + 10)) < 0.01,
                         qPrintable(QString("%1: %2 vs %3").arg(t).arg(a.panAuto.at(t)).arg(original.at(t + 10))));
        }
        // CMX 3600 counts events to 999, then from 001 again.
        CutChanges many;
        many.fps = {25, 1};
        for (int i = 0; i < 1001; ++i) {
            CutEvent e;
            e.kind = K::Same;
            e.oldIn = e.newIn = i;
            e.oldOut = e.newOut = i + 1;
            e.shot = "x";
            many.events.push_back(e);
        }
        const std::string edl = changeEdl(many);
        auto count = [&](const char* what) {
            size_t n = 0;
            for (size_t at = edl.find(what); at != std::string::npos; at = edl.find(what, at + 1)) ++n;
            return n;
        };
        QCOMPARE(count("\n001  OLDCUT"), size_t(2));
        QCOMPARE(count("\n002  OLDCUT"), size_t(2));
        QCOMPARE(count("\n999  OLDCUT"), size_t(1));
        QCOMPARE(count("\n1000"), size_t(0));
    }

    void colorWarpMesh() {
        auto near = [](double a, double b) { return std::fabs(a - b) < 1e-9; };
        ColorWarp w;
        QVERIFY(parseColorWarp("0,4,30,0,0; 3,2,-15,0.1,0.5", w));
        QCOMPARE(w.points.size(), size_t(2));
        QCOMPARE(w.at(3, 2).ds, 0.1);
        QCOMPARE(colorWarpToString(w), std::string("3,2,-15,0.1,0.5;0,4,30,0,0"));
        ColorWarp back;
        QVERIFY(parseColorWarp(colorWarpToString(w), back) && back.points == w.points);
        QVERIFY(!parseColorWarp("1,9,0,0,0", back) && !parseColorWarp("0,0,5,0,0", back) && !parseColorWarp("x", back));
        QVERIFY(parseColorWarp("", back) && back.empty());
        w.set({3, 2});  // back where it was: forgotten
        QCOMPARE(w.points.size(), size_t(1));

        // Red at full saturation moves 30 degrees towards orange; half way to the next ring in, half as far;
        // half way to the next spoke, half as far; other hues, and greys, stay.
        double h = 0, s = 0, k = 0;
        warpHueSat(w, 0, 1, h, s, k);
        QVERIFY(near(h, 30.0 / 360) && near(s, 1) && near(k, 1));
        warpHueSat(w, 0, 0.875, h, s, k);
        QVERIFY(near(h, 15.0 / 360));
        warpHueSat(w, 15.0 / 360, 1, h, s, k);
        QVERIFY(near(h, 30.0 / 360));
        warpHueSat(w, 60.0 / 360, 1, h, s, k);
        QVERIFY(near(h, 60.0 / 360));
        warpHueSat(w, 0.3, 0, h, s, k);
        QVERIFY(near(h, 0.3) && near(s, 0));
        // Round the wheel the short way; saturation and brightness moves.
        w.set({0, 4, -30, -0.5, 1});
        warpHueSat(w, 0, 1, h, s, k);
        QVERIFY(near(h, 330.0 / 360) && near(s, 0.5) && near(k, 2));
        // The per-pixel table agrees.
        const WarpField field(w);
        for (double hue : {0.0, 0.02, 0.5, 0.97})
            for (double sat : {0.1, 0.6, 1.0}) {
                double h2, s2, k2;
                warpHueSat(w, hue, sat, h, s, k);
                field.apply(hue, sat, h2, s2, k2);
                QVERIFY(near(h, h2) && near(s, s2) && near(k, k2));
            }
    }

    void maskPathModel() {
        auto near = [](double a, double b, double tol = 1e-9) { return std::fabs(a - b) <= tol; };
        QVERIFY(isMaskPathParam("mask.p0.x") && isMaskPathParam("mask.p12.oy"));
        QVERIFY(!isMaskPathParam("mask.x") && !isMaskPathParam("mask.p.x") && !isMaskPathParam("mask.p0.z") && !isMaskPathParam("mask.p0"));
        // A square, then a triangle: the fourth point's parameters go.
        Effect e;
        e.type = "invert";
        const std::vector<PathPoint> sq = {{-0.5, -0.5}, {0.5, -0.5}, {0.5, 0.5}, {-0.5, 0.5}};
        setMaskPath(e, 0, sq);
        QCOMPARE(maskPathCount(e), 4);
        QVERIFY(maskPath(e, 0) == sq);
        setMaskPath(e, 0, {sq[0], sq[1], sq[2]});
        QCOMPARE(maskPathCount(e), 3);
        QVERIFY(!e.params.count("mask.p3.x"));
        QCOMPARE(maskPathParams(e).size(), size_t(18));

        // Animated as a whole: every coordinate keyed together, a change on another frame keys it there.
        setMaskPath(e, 0, sq);
        setMaskPathAnimated(e, 0, true);
        QVERIFY(maskPathAnimated(e));
        for (const std::string& n : maskPathParams(e)) QVERIFY(e.params[n].keyAt(0));
        std::vector<PathPoint> moved = sq;
        for (PathPoint& pt : moved) pt.x += 0.2;
        setMaskPath(e, 20, moved);
        QCOMPARE(maskPathKeyTimes(e), (std::vector<FrameTime>{0, 20}));
        QVERIFY(near(maskPath(e, 10)[1].x, 0.6));
        // A point added on the straight top edge: a corner on it at every key.
        QCOMPARE(insertMaskPoint(e, 10, 0, 0.5), 1);
        QCOMPARE(maskPathCount(e), 5);
        QCOMPARE(maskPathKeyTimes(e), (std::vector<FrameTime>{0, 20}));
        const auto at0 = maskPath(e, 0);
        QVERIFY(near(at0[1].y, -0.5) && at0[1].x > -0.5 && at0[1].x < 0.5 && !at0[1].smooth());
        QVERIFY(near(maskPath(e, 20)[1].x, at0[1].x + 0.2));
        QVERIFY(removeMaskPoint(e, 0, 1));
        QVERIFY(maskPath(e, 0) == sq);
        QVERIFY(maskPath(e, 20) == moved);
        // Stopping keeps the path as it is at the playhead.
        setMaskPathAnimated(e, 10, false);
        QVERIFY(!maskPathAnimated(e));
        QVERIFY(maskPathKeyTimes(e).empty());
        QVERIFY(near(maskPath(e, 0)[0].x, -0.4));

        // Smooth points; a point added on a curve keeps its shape (de Casteljau).
        Effect c;
        setMaskPath(c, 0, {{0, -0.5}, {0.5, 0.5}, {-0.5, 0.5}});
        toggleMaskPointSmooth(c, 0, 0);
        const auto before = maskPath(c, 0);
        QVERIFY(before[0].smooth() && near(before[0].oy, 0) && before[0].ox > 0 && near(before[0].ix, -before[0].ox));
        QCOMPARE(insertMaskPoint(c, 0, 0, 0.3), 1);
        const auto after = maskPath(c, 0);
        const auto split = segmentPoint(before[0], before[1], 0.3);
        QVERIFY(near(after[1].x, split.first) && near(after[1].y, split.second));
        for (double s : {0.1, 0.2}) {
            const auto o = segmentPoint(before[0], before[1], s), n = segmentPoint(after[0], after[1], s / 0.3);
            QVERIFY(near(o.first, n.first, 1e-12) && near(o.second, n.second, 1e-12));
        }
        for (double s : {0.5, 0.8}) {
            const auto o = segmentPoint(before[0], before[1], s), n = segmentPoint(after[1], after[2], (s - 0.3) / 0.7);
            QVERIFY(near(o.first, n.first, 1e-12) && near(o.second, n.second, 1e-12));
        }
        toggleMaskPointSmooth(c, 0, 0);
        QVERIFY(!maskPath(c, 0)[0].smooth());
        QVERIFY(removeMaskPoint(c, 0, 1));
        QVERIFY(!removeMaskPoint(c, 0, 0));  // a path keeps three points
        QCOMPARE(maskPathCount(c), 3);

        // Fitting the box to the path keeps it where it is in the frame (a turned box, a 16:9 frame).
        const MaskBox box{0.4, 0.6, 0.5, 0.3, 30};
        const std::vector<PathPoint> pts = {{-0.2, -0.3, 0, 0, 0.1, 0}, {0.4, -0.1}, {0.1, 0.45}};
        MaskBox fitted = box;
        std::vector<PathPoint> fp = pts;
        QVERIFY(fitMaskBox(fitted, fp, 1920, 1080));
        QCOMPARE(fitted.rotation, 30.0);
        for (size_t i = 0; i < pts.size(); ++i) {
            double u0, v0, u1, v1;
            boxToFrame(box, 1920, 1080, pts[i].x, pts[i].y, u0, v0);
            boxToFrame(fitted, 1920, 1080, fp[i].x, fp[i].y, u1, v1);
            QVERIFY(near(u0, u1, 1e-9) && near(v0, v1, 1e-9));
            double bx, by;
            frameToBox(fitted, 1920, 1080, u1, v1, bx, by);
            QVERIFY(near(bx, fp[i].x, 1e-9) && near(by, fp[i].y, 1e-9));
        }
        double hu0, hv0, hu1, hv1;
        boxToFrame(box, 1920, 1080, pts[0].x + 0.1, pts[0].y, hu0, hv0);
        boxToFrame(fitted, 1920, 1080, fp[0].x + fp[0].ox, fp[0].y + fp[0].oy, hu1, hv1);
        QVERIFY(near(hu0, hu1, 1e-9) && near(hv0, hv1, 1e-9));
        double x0 = 1, x1 = -1, y0 = 1, y1 = -1;
        for (const auto& [x, y] : flattenMaskPath(fp, true)) {
            x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
        }
        QVERIFY(near(x0, -0.5) && near(x1, 0.5) && near(y0, -0.5) && near(y1, 0.5));

        // From frame fractions: the box frames the path; each point lands where it was given.
        Effect f;
        const std::vector<PathPoint> given = {{0.2, 0.2}, {0.6, 0.25}, {0.4, 0.7}};
        setMaskPathFromFrame(f, given, 1920, 1080, false);
        QCOMPARE(f.p("mask.shape", 0), 5.0);
        const MaskBox fb = maskBox(f, 0);
        QVERIFY(near(fb.x, 0.4) && near(fb.y, 0.45) && near(fb.w, 0.4) && near(fb.h, 0.5));
        const auto got = maskPath(f, 0);
        for (size_t i = 0; i < given.size(); ++i) {
            double u, v;
            boxToFrame(fb, 1920, 1080, got[i].x, got[i].y, u, v);
            QVERIFY(near(u, given[i].x) && near(v, given[i].y));
        }
        setMaskPathFromFrame(f, given, 1920, 1080, true);
        QVERIFY(maskPath(f, 0)[0].smooth());

        // Closing a path being drawn fits the box around it.
        Effect d;
        d.params["mask.open"] = Param(1);
        setMaskPath(d, 0, {{-0.4, -0.4}, {0, -0.4}, {0, 0}});
        QVERIFY(closeMaskPath(d, 0, 1920, 1080));
        QVERIFY(!d.params.count("mask.open"));
        const MaskBox db = maskBox(d, 0);
        QVERIFY(near(db.w, 0.16) && near(db.h, 0.16) && near(db.x, 0.42) && near(db.y, 0.42));
        QVERIFY(!closeMaskPath(d, 0, 1920, 1080));
    }

    void transitionDurationLimits() {
        // A 60-frame clip cut to a 20-frame one, with a dissolve; a fade-in on a third clip later.
        Fixture fx;
        const Id a = fx.put(V1, 0, 60), b = fx.put(V1, 60, 20), c = fx.put(V1, 200, 30);
        const Result d = addTransition(fx.p, fx.s(), a, Edge::Out, "cross_dissolve", 10);
        const Result f = addTransition(fx.p, fx.s(), c, Edge::In, "cross_dissolve", 10);
        QVERIFY(d.ok && f.ok);
        // Centred on the cut, half in each clip: at most twice the shorter clip's length, 40 here.
        QCOMPARE(setTransitionDuration(fx.s(), d.created[0], 30).applied, FrameTime(30));
        QCOMPARE(setTransitionDuration(fx.s(), d.created[0], 300).applied, FrameTime(40));
        QCOMPARE(setTransitionDuration(fx.s(), d.created[0], 0).applied, FrameTime(2));
        FrameTime from = 0, to = 0;
        setTransitionDuration(fx.s(), d.created[0], 40);
        QVERIFY(transitionRange(fx.v1(), *transitionById(fx.s(), d.created[0]), from, to));
        QVERIFY(from == 40 && to == 80);  // exactly fills the short clip
        // A fade fits its clip.
        QCOMPARE(setTransitionDuration(fx.s(), f.created[0], 100).applied, FrameTime(30));
        QVERIFY(!setTransitionDuration(fx.s(), 999999, 10).ok);
        fx.v1().locked = true;
        QVERIFY(!setTransitionDuration(fx.s(), f.created[0], 10).ok);
        (void)b;
    }

    void keyframeRepeat() {
        // 0 at frame 10, 10 at frame 20.
        Param p;
        p.addKey(10, 0.0);
        p.addKey(20, 10.0);
        QCOMPARE(p.at(25), 10.0);  // held
        p.repeat = Repeat::Loop;
        QCOMPARE(p.at(25), 5.0);
        QCOMPARE(p.at(30), 0.0);
        QCOMPARE(p.at(5), 0.0);  // before the first key: still held
        p.repeat = Repeat::PingPong;
        QCOMPARE(p.at(25), 5.0);
        QCOMPARE(p.at(28), 2.0);  // on the way back
        QCOMPARE(p.at(32), 2.0);  // forwards again
        p.repeat = Repeat::Offset;
        QCOMPARE(p.at(25), 15.0);
        QCOMPARE(p.at(42), 32.0);
        // Saved and read back; one key alone holds whatever the setting.
        Fixture fx;
        const Id clip = fx.put(V1, 0, 100);
        Clip* c = clipById(fx.s(), clip);
        c->motion.params["rotation"] = p;
        Project back;
        QVERIFY(projectFromJson(projectToJson(fx.p), back));
        QCOMPARE(clipById(*back.active(), clip)->motion.params.at("rotation").repeat, Repeat::Offset);
        Param one;
        one.addKey(10, 3.0);
        one.repeat = Repeat::Loop;
        QCOMPARE(one.at(50), 3.0);
    }

    void trackFolders() {
        Fixture fx;
        for (int k = 0; k < 3; ++k) addTrack(fx.p, fx.s(), TrackKind::Audio);
        QVERIFY(fx.s().audioTracks.size() >= 4);
        // A2 and A3 in "Dialogue".
        QVERIFY(!setTrackFolder(fx.s(), {}, "Dialogue").ok);
        QVERIFY(!setTrackFolder(fx.s(), {{TrackKind::Audio, 1}}, "A/B").ok);
        QVERIFY(setTrackFolder(fx.s(), {{TrackKind::Audio, 1}, {TrackKind::Audio, 2}}, "Dialogue").ok);
        QCOMPARE(folderTracks(fx.s(), TrackKind::Audio, "Dialogue"), (std::vector<int>{1, 2}));
        QVERIFY(folderTracks(fx.s(), TrackKind::Video, "Dialogue").empty());
        // Collapsed, renamed (still collapsed), saved and read back.
        setFolderCollapsed(fx.s(), TrackKind::Audio, "Dialogue", true);
        QVERIFY(folderCollapsed(fx.s(), TrackKind::Audio, "Dialogue"));
        QVERIFY(!folderCollapsed(fx.s(), TrackKind::Video, "Dialogue"));
        QVERIFY(renameFolder(fx.s(), TrackKind::Audio, "Dialogue", "Dial").ok);
        QVERIFY(folderCollapsed(fx.s(), TrackKind::Audio, "Dial"));
        QCOMPARE(fx.s().audioTracks[1].folder, std::string("Dial"));
        QVERIFY(setTrackFolder(fx.s(), {{TrackKind::Audio, 3}}, "Music").ok);
        QVERIFY(!renameFolder(fx.s(), TrackKind::Audio, "Dial", "Music").ok);  // taken
        Project back;
        QVERIFY(projectFromJson(projectToJson(fx.p), back));
        QCOMPARE(back.active()->audioTracks[2].folder, std::string("Dial"));
        QVERIFY(folderCollapsed(*back.active(), TrackKind::Audio, "Dial"));
        // A folder fader, saved with the sequence.
        setFolderGain(fx.s(), TrackKind::Audio, "Dial", -3.5);
        Project gained;
        QVERIFY(projectFromJson(projectToJson(fx.p), gained));
        QCOMPARE(folderGain(*gained.active(), TrackKind::Audio, "Dial"), -3.5);
        QCOMPARE(folderGain(*gained.active(), TrackKind::Video, "Dial"), 0.0);
        // Emptied, the folder is forgotten.
        QVERIFY(setTrackFolder(fx.s(), {{TrackKind::Audio, 1}, {TrackKind::Audio, 2}}, "").ok);
        QVERIFY(fx.s().collapsedFolders.empty());
        QVERIFY(fx.s().folderGains.empty());
    }

    void auditions() {
        // The clip plays the fixture's media from 10; take B (picture and sound) and C (sound only) are other files.
        Fixture fx;
        auto media = [&](const char* name, bool video) {
            MediaItem m = *fx.p.findMedia(fx.media);
            m.id = fx.p.newId();
            m.name = name;
            m.path = std::string("/nonexistent/") + name;
            m.hasVideo = video;
            if (!video) m.kind = MediaKind::Audio;
            fx.p.media.push_back(m);
            return m.id;
        };
        const Id b = media("take2.mov", true), c = media("music.wav", false);
        QVERIFY(placeMedia(fx.p, fx.s(), fx.media, 20, 10, 70, V1, A1, false).ok);
        const Id clip = fx.v1().clips[0].id, sound = fx.a1().clips[0].id;
        clipById(fx.s(), clip)->effects.push_back(makeEffect("brightness_contrast", fx.p.newId()));

        // Takes need pictures on a video track; titles have none.
        QVERIFY(!addTakes(fx.p, fx.s(), clip, {{c, 0.0}}).ok);
        QVERIFY(!pickTake(fx.p, fx.s(), clip, 1).ok);  // not an audition yet
        Result r = addTakes(fx.p, fx.s(), clip, {{b, 50.0}});
        QVERIFY2(r.ok, r.error.c_str());
        Clip* a = clipById(fx.s(), clip);
        QCOMPARE(a->takes.size(), size_t(2));
        QCOMPARE(a->takes[0].mediaId, fx.media);
        QCOMPARE(a->takes[1].offset, 40.0);
        QCOMPARE(a->take, 0);

        // Picking B plays it from 50 in the same place, with the same effect; the linked sound follows.
        QVERIFY(pickTake(fx.p, fx.s(), clip, 1).ok);
        a = clipById(fx.s(), clip);
        QCOMPARE(a->mediaId, b);
        QCOMPARE(a->sourceIn, 50.0);
        QCOMPARE(a->start, FrameTime(20));
        QCOMPARE(a->duration, FrameTime(60));
        QCOMPARE(a->name, std::string("take2.mov"));
        QCOMPARE(a->effects.size(), size_t(1));
        QCOMPARE(clipById(fx.s(), sound)->mediaId, b);
        QCOMPARE(clipById(fx.s(), sound)->sourceIn, 50.0);
        QCOMPARE(a->takes[0].offset, -40.0);

        // A trimmed head carries the takes along: the first take now starts 5 frames later too.
        QVERIFY(trim(fx.p, fx.s(), clip, Edge::In, 5, TrimMode::Normal, false).ok);
        QCOMPARE(clipById(fx.s(), clip)->sourceIn, 55.0);
        QVERIFY(cycleTake(fx.p, fx.s(), clip, 1).ok);  // round to the first
        a = clipById(fx.s(), clip);
        QCOMPARE(a->mediaId, fx.media);
        QCOMPARE(a->sourceIn, 15.0);
        QCOMPARE(a->take, 0);
        QCOMPARE(a->name, std::string("clip.mov"));
        QVERIFY(cycleTake(fx.p, fx.s(), clip, -1).ok);
        QCOMPARE(clipById(fx.s(), clip)->take, 1);

        // Split, both halves stay auditions with their own place in each take.
        const Id right = splitClip(fx.p, fx.v1(), 0, 50);
        QVERIFY(right);
        QCOMPARE(clipById(fx.s(), right)->takes.size(), size_t(2));
        QVERIFY(pickTake(fx.p, fx.s(), right, 0).ok);
        QCOMPARE(clipById(fx.s(), right)->sourceIn, 15.0 + 25.0);

        // Saved and read back.
        Project back;
        QVERIFY(projectFromJson(projectToJson(fx.p), back));
        QCOMPARE(clipById(*back.active(), clip)->takes, clipById(fx.s(), clip)->takes);
        QCOMPARE(clipById(*back.active(), clip)->take, 1);

        // Finalized, the pick stays and the rest go.
        QVERIFY(finalizeAudition(fx.p, fx.s(), clip).ok);
        QVERIFY(clipById(fx.s(), clip)->takes.empty());
        QCOMPARE(clipById(fx.s(), clip)->mediaId, b);
        QVERIFY(!cycleTake(fx.p, fx.s(), clip, 1).ok);
    }

    void lensProfiles() {
        using namespace montage::lens;
        QFile file(QStringLiteral(MONTAGE_TEST_DATA_DIR "/lensfun/test-lenses.xml"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const std::string xml = file.readAll().toStdString();
        Database db;
        std::string err;
        QVERIFY2(db.addXml(xml, &err), err.c_str());
        QCOMPARE(db.cameras().size(), size_t(3));
        QCOMPARE(db.lenses().size(), size_t(3));
        QVERIFY(!Database().addXml("<lenses/>", &err));
        QVERIFY(!Database().addXml("<lensdatabase version=\"3\"></lensdatabase>", &err));
        QVERIFY(QString::fromStdString(err).contains("newer"));

        // Cameras are found from the names recordings give them, by their words; nothing for an unknown one.
        const Camera* sony = db.findCamera("Sony ILCE-7M4");
        QVERIFY(sony && sony->model == "ILCE-7M4");
        QCOMPARE(db.findCamera("SONY Alpha 7 IV"), sony);
        const Camera* gopro = db.findCamera("GoPro HERO11 Black");
        QVERIFY(gopro && gopro->mount == "goProHero11bl");
        QVERIFY(!db.findCamera("Canon EOS R5"));
        QCOMPARE(cameraName(*gopro), std::string("GoPro Hero11 Black"));
        // An unknown model of a known maker is no camera, its maker's name in another language no model name.
        Database olympus;
        QVERIFY(olympus.addXml("<lensdatabase><camera><maker>OLYMPUS IMAGING CORP.</maker><maker lang=\"en\">Olympus</maker>"
                               "<model>C8080WZ</model><mount>olympusC8080</mount><cropfactor>3.93</cropfactor></camera>"
                               "<camera><maker>AEE DV</maker><model>AEE DV</model><mount>aee</mount></camera></lensdatabase>"));
        QVERIFY(olympus.findCamera("OLYMPUS IMAGING CORP. C8080WZ"));
        QVERIFY(!olympus.findCamera("Olympus TG-99"));
        QVERIFY(!olympus.findCamera("OLYMPUS IMAGING CORP."));
        QVERIFY(olympus.findCamera("AEE DV"));  // a model named as its maker is

        // The camera's own lenses first, then those its mount takes by adapter; a fixed lens alone. Not a lens measured
        // on a smaller sensor than the camera's (the APS-C fisheye on the full-frame body).
        QCOMPARE(db.lensesFor(sony).size(), size_t(1));
        sony = db.findCamera("Sony ILCE-6400");
        QVERIFY(sony && sony->cropFactor == 1.534);
        const auto sonyLenses = db.lensesFor(sony);
        QCOMPARE(sonyLenses.size(), size_t(2));
        QCOMPARE(lensName(*sonyLenses[0]), std::string("Sony FE 24-38mm f/2.8 Test"));
        QCOMPARE(lensName(*sonyLenses[1]), std::string("Samyang 8mm f/2.8 UMC Fish-eye"));
        const auto goproLenses = db.lensesFor(gopro);
        QCOMPARE(goproLenses.size(), size_t(1));
        QCOMPARE(db.lensesFor(nullptr).size(), size_t(3));
        QCOMPARE(db.fixedLens(gopro), goproLenses[0]);
        QVERIFY(!db.fixedLens(sony));  // an interchangeable mount, however few of its lenses are known
        QCOMPARE(db.lens("fe 24-38", sony), sonyLenses[0]);
        QVERIFY(!db.lens("FE 24-38", gopro));

        // Focal lengths and the widest aperture from the name where the database leaves them out; a measured real
        // focal length (version 1's element); the fisheye's projection and the GoPro sensor's shape.
        const Lens& zoom = *sonyLenses[0];
        const Lens& samyang = *sonyLenses[1];
        const Lens& hero = *goproLenses[0];
        QCOMPARE(zoom.minFocal, 24.0);
        QCOMPARE(zoom.maxFocal, 38.0);
        QCOMPARE(zoom.minAperture, 2.8);
        QCOMPARE(samyang.minFocal, 8.0);
        QCOMPARE(samyang.type, Projection::Stereographic);
        QVERIFY(samyang.calibrations[0].distortion[0].realFocalMeasured);
        QCOMPARE(samyang.calibrations[0].distortion[0].realFocal, 8.405);
        QCOMPARE(hero.type, Projection::Fisheye);
        QVERIFY(std::fabs(hero.aspectRatio - 8.0 / 7) < 1e-12);

        // Interpolation: a calibrated focal length as it is; between them, the terms times the focal length on a
        // spline, so 27 mm lies between 24 and 30 mm's.
        Distortion d;
        QVERIFY(interpolateDistortion(zoom, 1, 24, d));
        QCOMPARE(d.terms[1], -0.07818);
        QVERIFY(interpolateDistortion(zoom, 1, 27, d));
        QVERIFY(d.terms[1] > -0.07818 && d.terms[1] < -0.03891);
        QVERIFY(interpolateDistortion(zoom, 1, 50, d));  // beyond the last: the last
        QCOMPARE(d.terms[2], -0.00168);
        QVERIFY(!interpolateDistortion(zoom, 0.5, 24, d));  // a picture from a larger sensor than it was measured on
        Vignetting v;
        QVERIFY(interpolateVignetting(zoom, 1, 24, 4, 1000, v));
        QCOMPARE(v.k[0], -0.5475);
        QVERIFY(!interpolateVignetting(zoom, 1, 24, 0, 1000, v));  // aperture not known

        // The corrections against lensfun 0.3.4's for the same file and frames (1920 x 1080; pixel centres; red,
        // green and blue's sources).
        struct Point {
            double x, y, src[6];
        };
        auto compare = [](const Lens& l, Settings s, const std::vector<Point>& want) {
            s.fit = Settings::None;
            const Correction c(l, s, 1920, 1080);
            for (const Point& p : want) {
                double got[6];
                c.source(p.x + 0.5, p.y + 0.5, got);
                for (int k = 0; k < 6; ++k)
                    if (std::fabs(got[k] - 0.5 - p.src[k]) > 0.01) return QStringLiteral("(%1, %2) [%3]: %4, lensfun %5").arg(p.x).arg(p.y).arg(k).arg(got[k] - 0.5).arg(p.src[k]);
            }
            return QString();
        };
        Settings zoomAt27;
        zoomAt27.focal = 27;
        zoomAt27.cameraCrop = 1;
        zoomAt27.vignetting = zoomAt27.rectilinear = false;
        QString bad = compare(zoom, zoomAt27, {{0, 0, {2.569, 1.444, 2.493, 1.402, 2.497, 1.404}},
                                               {1919, 0, {1916.431, 1.444, 1916.507, 1.402, 1916.503, 1.404}},
                                               {480, 270, {478.272, 269.029, 478.418, 269.111, 478.583, 269.204}},
                                               {1919, 1079, {1916.431, 1077.556, 1916.507, 1077.598, 1916.503, 1077.596}},
                                               {100, 900, {105.121, 897.852, 105.188, 897.824, 105.305, 897.775}}});
        QVERIFY2(bad.isEmpty(), qPrintable(bad));
        // The fisheye made rectilinear (stereographic; its measured focal length).
        Settings fish;
        fish.focal = 8;
        fish.cameraCrop = 1.534;
        bad = compare(samyang, fish, {{0, 0, {318.508, 179.088, 318.558, 179.116, 318.449, 179.055}},
                                      {1919, 0, {1600.492, 179.088, 1600.442, 179.116, 1600.551, 179.055}},
                                      {480, 270, {534.885, 300.848, 534.923, 300.869, 534.884, 300.847}},
                                      {1919, 1079, {1600.492, 899.912, 1600.442, 899.884, 1600.551, 899.945}},
                                      {100, 900, {334.470, 801.656, 334.521, 801.635, 334.428, 801.674}}});
        QVERIFY2(bad.isEmpty(), qPrintable(bad));
        // GoPro's 16:9 recording from its 8:7 sensor: the sensor's full width.
        Settings action;
        action.cameraCrop = 5.54;
        const Correction heroAt1080(hero, action, 1920, 1080);
        QVERIFY(std::fabs(heroAt1080.cropFactor() - 6.41662) < 1e-4);
        bad = compare(hero, action, {{0, 0, {253.727, 142.664, 253.727, 142.664, 253.727, 142.664}},
                                     {1919, 0, {1665.273, 142.664, 1665.273, 142.664, 1665.273, 142.664}},
                                     {480, 270, {454.021, 255.399, 454.021, 255.399, 454.021, 255.399}},
                                     {100, 900, {256.722, 834.266, 256.722, 834.266, 256.722, 834.266}}});
        QVERIFY2(bad.isEmpty(), qPrintable(bad));
        // Vignetting, at 30 mm and f/3.3 (between the four measurements): lensfun's gains.
        Settings vig;
        vig.focal = 30;
        vig.aperture = 3.3;
        vig.cameraCrop = 1;
        const Correction vc(zoom, vig, 1920, 1080);
        QVERIFY(vc.vignetting());
        for (const auto& [x, y, gain] : {std::tuple{0.0, 0.0, 2.231159}, {480.0, 270.0, 1.134559}, {100.0, 900.0, 1.607652}})
            QVERIFY2(std::fabs(1 / vc.falloff(x + 0.5, y + 0.5) - gain) < 1e-5, qPrintable(QString::number(1 / vc.falloff(x + 0.5, y + 0.5))));
        QCOMPARE(vc.falloff(960, 540), 1.0);

        // Filling the frame: every edge pixel of the corrected frame comes from inside the recorded one, and only
        // just (a smaller scale would not do); the whole picture: every edge pixel from outside it (or on its edge).
        auto edges = [](const Correction& c, int w, int h, bool inside) {
            for (int i = 0; i <= 64; ++i)
                for (const auto& [x, y] : {std::pair{w * i / 64.0, 0.0}, {w * i / 64.0, double(h)}, {0.0, h * i / 64.0}, {double(w), h * i / 64.0}}) {
                    double at[6];
                    c.source(x, y, at);
                    for (int k = 0; k < 6; k += 2) {
                        const bool in = at[k] >= -0.01 && at[k] <= w + 0.01 && at[k + 1] >= -0.01 && at[k + 1] <= h + 0.01;
                        const bool out = at[k] <= 0.01 || at[k] >= w - 0.01 || at[k + 1] <= 0.01 || at[k + 1] >= h - 0.01;
                        if (inside ? !in : !out) return false;
                    }
                }
            return true;
        };
        for (const auto& [l, s] : {std::pair{&zoom, zoomAt27}, {&samyang, fish}, {&hero, action}}) {
            Settings fill = s, whole = s;
            whole.fit = Settings::Whole;
            const Correction f(*l, fill, 1920, 1080), w(*l, whole, 1920, 1080);
            QVERIFY2(edges(f, 1920, 1080, true), l->model.c_str());
            Settings less = fill;
            less.fit = Settings::None;
            less.scale = f.scale() * 0.99;
            QVERIFY2(!edges(Correction(*l, less, 1920, 1080), 1920, 1080, true), l->model.c_str());
            // (A fisheye's whole picture cannot be made rectilinear: it reaches 90 degrees off the axis and beyond.)
            if (l == &zoom) QVERIFY2(edges(w, 1920, 1080, false), l->model.c_str());
            QVERIFY(w.scale() <= f.scale());
            Settings more = fill;
            more.scale = 1.5;
            QVERIFY(std::fabs(Correction(*l, more, 1920, 1080).scale() - f.scale() * 1.5) < 1e-9);
        }
        // A barrel polynomial turns back beyond its picture (and goes negative): the scale that fills the frame is
        // found where it still rises, not at the smallest scale tried.
        Database barrel;
        QVERIFY(barrel.addXml("<lensdatabase><lens><maker>Test</maker><model>Barrel 80mm f/2.8</model><mount>Test E</mount>"
                              "<cropfactor>1</cropfactor><calibration><distortion model=\"poly3\" focal=\"80\" k1=\"-0.02\"/>"
                              "</calibration></lens></lensdatabase>"));
        Settings b80;
        b80.cameraCrop = 1;
        const Correction bf(barrel.lenses()[0], b80, 1920, 1080);
        QVERIFY2(bf.scale() > 0.9 && bf.scale() < 1.1, qPrintable(QString::number(bf.scale())));
        QVERIFY(edges(bf, 1920, 1080, true));
        b80.fit = Settings::Whole;
        const Correction bw(barrel.lenses()[0], b80, 1920, 1080);
        QVERIFY2(bw.scale() > 0.9 && bw.scale() <= bf.scale(), qPrintable(QString::number(bw.scale())));
        QVERIFY(edges(bw, 1920, 1080, false));

        // Nothing to do when everything is off.
        Settings off;
        off.distortion = off.tca = off.vignetting = off.rectilinear = false;
        QVERIFY(!Correction(samyang, off, 1920, 1080).active());

        // A lens kept as a file of its own reads back the same.
        const std::shared_ptr<const Lens> back = parseLens(lensXml(samyang));
        QVERIFY(back);
        QCOMPARE(lensName(*back), lensName(samyang));
        QCOMPARE(back->type, samyang.type);
        QCOMPARE(back->minAperture, samyang.minAperture);
        const Correction a(samyang, fish, 1920, 1080), b(*back, fish, 1920, 1080);
        double pa[6], pb[6];
        a.source(10, 20, pa);
        b.source(10, 20, pb);
        for (int k = 0; k < 6; ++k) QCOMPARE(pa[k], pb[k]);
        QVERIFY(!parseLens("<lensdatabase/>"));
    }

    void lensCentreSqueezeAndOwnLenses() {
        // A lens's centre off the frame's middle and an anamorphic squeeze: kept through its database file, and the
        // correction's inverse (where a recorded point lands in the corrected frame) undoes it.
        lens::Lens l;
        l.maker = "Own";
        l.model = "Anamorphic 40mm";
        l.mounts = {"goProHero11bl"};
        l.cropFactor = 1;
        l.aspectRatio = 1919.0 / 1079;
        l.minFocal = l.maxFocal = 40;
        l.centerX = 0.04, l.centerY = -0.03;
        l.squeeze = 1.5;
        lens::Calibration cal;
        cal.cropFactor = 1, cal.aspectRatio = l.aspectRatio;
        lens::Distortion d;
        d.model = lens::Distortion::Poly5;
        d.focal = 40;
        d.terms[0] = -0.04, d.terms[1] = 0.006;
        cal.distortion.push_back(d);
        l.calibrations.push_back(cal);
        const std::string xml = lens::lensXml(l);
        QVERIFY(xml.find("<anamorphic squeeze=\"1.5\"/>") != std::string::npos);
        const auto back = lens::parseLens(xml);
        QVERIFY(back);
        QCOMPARE(back->centerX, 0.04);
        QCOMPARE(back->centerY, -0.03);
        QCOMPARE(back->squeeze, 1.5);
        lens::Settings plain;
        plain.fit = lens::Settings::None;
        plain.focal = 40;
        const lens::Correction c(*back, plain, 1920, 1080);
        QVERIFY(std::fabs(c.centerX() - (960 + 0.04 * 1079 / 2)) < 1e-9 && std::fabs(c.centerY() - (540 - 0.03 * 1079 / 2)) < 1e-9);
        QCOMPARE(c.squeeze(), 1.5);
        double worst = 0;
        for (int y = 0; y <= 1080; y += 60)
            for (int x = 0; x <= 1920; x += 80) {
                double at[6], cx, cy;
                c.source(x, y, at);
                QVERIFY(c.corrected(at[2], at[3], cx, cy));
                worst = std::max(worst, std::hypot(cx - x, cy - y));
            }
        QVERIFY2(worst < 1e-6, qPrintable(QString::number(worst)));
        // The squeeze makes the distortion radial in the widened picture: a point as far across as another is down
        // (once widened) moves as far.
        double a[6], b[6];
        c.source(c.centerX() + 300 / 1.5, c.centerY(), a);
        c.source(c.centerX(), c.centerY() + 300, b);
        QVERIFY(std::fabs((a[2] - c.centerX()) * 1.5 - (b[3] - c.centerY())) < 1e-9);

        // The user's own lenses: a fixed-lens camera's own calibration is preferred to the database's.
        QTemporaryDir own;
        QFile f(own.filePath("own.xml"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QByteArray::fromStdString(xml));
        f.close();
        lens::Database db;
        QFile shipped(QStringLiteral(MONTAGE_TEST_DATA_DIR "/lensfun/test-lenses.xml"));
        QVERIFY(shipped.open(QIODevice::ReadOnly));
        QVERIFY(db.addXml(shipped.readAll().toStdString()));
        const lens::Camera* gopro = db.findCamera("GoPro HERO11 Black");
        QVERIFY(gopro);
        QCOMPARE(lens::lensName(*db.fixedLens(gopro)), std::string("GoPro HERO11 Black & compatibles"));
        QCOMPARE(db.addDirectory(own.path().toStdString(), true), 1);
        QVERIFY(db.lenses().back().own && !db.lenses().front().own);
        QCOMPARE(db.fixedLens(gopro)->model, std::string("Anamorphic 40mm"));
        QCOMPARE(db.lensesFor(gopro).size(), size_t(2));
    }

    void provenanceForCredentials() {
        // A plain cut: its file, no AI.
        Fixture fx;
        const Id a = fx.put(V1, 0, 30), b = fx.put(V1, 30, 30);
        Provenance made = sequenceProvenance(fx.p, fx.s());
        QCOMPARE(made.sources, std::vector<std::string>{"/nonexistent/clip.mov"});
        QVERIFY(made.ai.empty() && !made.generated());

        // Object removal generates; Super Scale enhances; a people mask only assists. Each once.
        clipById(fx.s(), a)->effects.push_back(makeEffect(fx.p, "object_removal"));
        clipById(fx.s(), a)->effects.push_back(makeEffect(fx.p, "object_removal"));
        clipById(fx.s(), b)->effects.push_back(makeEffect(fx.p, "super_scale"));
        Effect masked = makeEffect(fx.p, "gaussian_blur");
        masked.params["mask.shape"] = Param(4);
        clipById(fx.s(), b)->effects.push_back(masked);
        made = sequenceProvenance(fx.p, fx.s());
        QCOMPARE(made.ai.size(), size_t(3));
        QCOMPARE(made.ai[0], (AiUse{"Object Removal", "LaMa", AiRole::Generated}));
        QCOMPARE(made.ai[1], (AiUse{"Super Scale", "Real-ESRGAN", AiRole::Enhanced}));
        QCOMPARE(made.ai[2], (AiUse{"People Matte", "MODNet", AiRole::Assisted}));
        QVERIFY(made.generated());
        QVERIFY(QString::fromStdString(iptcSourceType(AiRole::Generated)).endsWith("compositeWithTrainedAlgorithmicMedia"));
        QVERIFY(QString::fromStdString(iptcSourceType(AiRole::Enhanced)).endsWith("algorithmicallyEnhanced"));
        QVERIFY(iptcSourceType(AiRole::Assisted).empty());

        // Only what the range exports counts, and a turned-off effect or clip does not.
        made = sequenceProvenance(fx.p, fx.s(), 30, 59);
        QCOMPARE(made.ai.size(), size_t(2));
        QCOMPARE(made.ai[0].feature, std::string("Super Scale"));
        clipById(fx.s(), b)->effects[0].enabled = false;
        clipById(fx.s(), a)->enabled = false;
        made = sequenceProvenance(fx.p, fx.s());
        QCOMPARE(made.ai.size(), size_t(1));
        QCOMPARE(made.ai[0].feature, std::string("People Matte"));

        // A range ends before its out point: a clip starting there is not in it.
        QVERIFY(sequenceProvenance(fx.p, fx.s(), 0, 30).ai.empty());  // (a is off; b starts at 30)
        // A colour group's grade runs on its clips too.
        Id group = 0;
        QVERIFY(makeColorGroup(fx.p, fx.s(), {b}, "Interviews", &group).ok);
        findColorGroup(fx.s(), group)->post.push_back(makeEffect(fx.p, "relight"));
        made = sequenceProvenance(fx.p, fx.s());
        QVERIFY(std::find(made.ai.begin(), made.ai.end(), AiUse{"Relight", "Depth Anything V2", AiRole::Enhanced}) != made.ai.end());
        // A stem a model split from a mix changed what was there.
        fx.p.findMedia(fx.media)->keywords = {"Stem"};
        made = sequenceProvenance(fx.p, fx.s());
        QVERIFY(std::find(made.ai.begin(), made.ai.end(), AiUse{"Stem Separation", "Spleeter", AiRole::Enhanced}) != made.ai.end());
        fx.p.findMedia(fx.media)->metadata["comment"] = "Dialogue separated from Reel 1 (mix.wav) with Bandit v2 in Montage";
        made = sequenceProvenance(fx.p, fx.s());
        QVERIFY(std::find(made.ai.begin(), made.ai.end(), AiUse{"Stem Separation", "Bandit v2", AiRole::Enhanced}) != made.ai.end());
        fx.p.findMedia(fx.media)->metadata["comment"] = "Speaker 2 separated from Interview (talk.wav) with Conv-TasNet in Montage";
        made = sequenceProvenance(fx.p, fx.s());
        QVERIFY(std::find(made.ai.begin(), made.ai.end(), AiUse{"Stem Separation", "Conv-TasNet", AiRole::Enhanced}) != made.ai.end());
        fx.p.findMedia(fx.media)->metadata.erase("comment");
        fx.p.findMedia(fx.media)->keywords.clear();

        // AI frames for slow motion generate pictures.
        clipById(fx.s(), b)->timing = makeEffect(fx.p, "time");
        clipById(fx.s(), b)->timing.params["sampling"] = Param(3);
        made = sequenceProvenance(fx.p, fx.s());
        QVERIFY(std::find(made.ai.begin(), made.ai.end(), AiUse{"AI Frames", "RIFE", AiRole::Generated}) != made.ai.end());

        // Speech made by a model, through a nested sequence: generated, converted or cloned, from the media's note.
        Fixture n;
        Sequence inner = n.s();
        inner.id = n.p.newId();
        inner.videoTracks.assign(1, Track{}), inner.audioTracks.assign(1, Track{});
        const char* notes[] = {"Spoken by Kokoro voice af_heart", "Speech converted to a voice cloned from narrator.wav",
                               "Spoken in a voice cloned from narrator.wav"};
        for (const char* note : notes) {
            MediaItem m;
            m.id = n.p.newId();
            m.kind = MediaKind::Audio;
            m.path = std::string("/nonexistent/") + std::to_string(m.id) + ".wav";
            m.duration = 2;
            m.hasAudio = true;
            m.keywords = {"AI voice"};
            m.metadata["comment"] = note;
            n.p.media.push_back(m);
            Clip c = makeClip(n.p, m, TrackKind::Audio, inner);
            c.start = inner.audioTracks[0].clips.empty() ? 0 : inner.audioTracks[0].clips.back().end();
            inner.audioTracks[0].clips.push_back(c);
        }
        n.p.sequences.push_back(inner);
        MediaItem nest;
        nest.id = n.p.newId();
        nest.kind = MediaKind::Sequence;
        nest.sequenceId = inner.id;
        nest.hasAudio = true;
        n.p.media.push_back(nest);
        Clip c = makeClip(n.p, nest, TrackKind::Audio, n.s());
        n.a1().clips.push_back(c);
        made = sequenceProvenance(n.p, n.s());
        QCOMPARE(made.ai.size(), size_t(3));
        QCOMPARE(made.ai[0].feature, std::string("Generated Speech"));
        QCOMPARE(made.ai[1].feature, std::string("Voice Conversion"));
        QCOMPARE(made.ai[2].feature, std::string("Cloned Voice"));
        QCOMPARE(made.sources.size(), size_t(3));

        // The bin shows what a file's credentials said, read on import.
        MediaItem signedFile;
        signedFile.metadata["c2pa"] = "Signed by Sony Corporation (valid)";
        QVERIFY(mediaField("c2pa") && !mediaField("c2pa")->editable);
        QCOMPARE(mediaFieldText(signedFile, "c2pa"), std::string("Signed by Sony Corporation (valid)"));
    }

    void convertedVoiceTakes() {
        // A clip's sound (channel 4 of four) with its picture; a second sound clip linked to them plays channel 2.
        Fixture fx;
        fx.p.findMedia(fx.media)->channels = 4;
        const double fps = fx.s().fpsValue();
        QVERIFY(placeMedia(fx.p, fx.s(), fx.media, 30, FrameTime(2 * fps), FrameTime(5 * fps), V1, A1, false).ok);
        const Id picture = fx.v1().clips[0].id, sound = fx.a1().clips[0].id;
        clipById(fx.s(), sound)->channels = {3};
        Clip other = *clipById(fx.s(), sound);
        other.id = fx.p.newId();
        other.channels = {1};
        while (fx.s().audioTracks.size() < 2) addTrack(fx.p, fx.s(), TrackKind::Audio);
        fx.s().audioTracks[1].clips.push_back(other);

        // What a conversion covers: what the clip plays and a second either side, as far as the media goes.
        double from = 0, to = 0;
        QVERIFY(voiceConversionRange(fx.p, fx.s(), sound, 1, from, to));
        QVERIFY(std::abs(from - 1) < 1e-9 && std::abs(to - 6) < 1e-9);
        QVERIFY(voiceConversionRange(fx.p, fx.s(), sound, 5, from, to));
        QVERIFY(std::abs(from - 0) < 1e-9 && std::abs(to - 10) < 1e-9);
        fx.p.findMedia(fx.media)->hasAudio = false;
        QVERIFY(!voiceConversionRange(fx.p, fx.s(), sound, 1, from, to));
        fx.p.findMedia(fx.media)->hasAudio = true;

        // The converted sound (a mono file from 1 s of the media on) becomes the picked take: the same moment plays.
        MediaItem wav;
        wav.id = fx.p.newId();
        wav.kind = MediaKind::Audio;
        wav.name = "Converted Voice 1.wav";
        wav.path = "/nonexistent/converted.wav";
        wav.duration = 5;
        wav.hasAudio = true;
        wav.channels = 1;
        fx.p.media.push_back(wav);
        Result r = addConvertedTake(fx.p, fx.s(), sound, wav.id, 1);
        QVERIFY2(r.ok, r.error.c_str());
        const Clip* c = clipById(fx.s(), sound);
        QCOMPARE(c->mediaId, wav.id);
        QCOMPARE(c->take, 1);
        QVERIFY(std::abs(c->sourceIn - fps) < 1e-9);
        QVERIFY(c->channels.empty());  // the file's own sound
        QCOMPARE(c->takes[0].channels, std::vector<int>{3});
        // The picture has no part in a sound-only take, nor the clip on channel 2 in a one-channel file.
        QCOMPARE(clipById(fx.s(), picture)->mediaId, fx.media);
        QCOMPARE(clipById(fx.s(), picture)->sourceIn, 2 * fps);
        QCOMPARE(clipById(fx.s(), other.id)->mediaId, fx.media);
        // Saved and read back, with the channels each take plays.
        Project back;
        QVERIFY(projectFromJson(projectToJson(fx.p), back));
        QCOMPARE(clipById(*back.active(), sound)->takes, c->takes);
        // Back to the original: its channel too.
        QVERIFY(pickTake(fx.p, fx.s(), sound, 0).ok);
        c = clipById(fx.s(), sound);
        QCOMPARE(c->mediaId, fx.media);
        QCOMPARE(c->channels, std::vector<int>{3});
        QCOMPARE(c->sourceIn, 2 * fps);
        QVERIFY(!addConvertedTake(fx.p, fx.s(), 999999, wav.id, 1).ok);

        // Another file from the same recorder (picture and four channels) plays the same channel when it is a take.
        MediaItem camB = *fx.p.findMedia(fx.media);
        camB.id = fx.p.newId();
        camB.name = "B.mov";
        camB.path = "/nonexistent/B.mov";
        fx.p.media.push_back(camB);
        QVERIFY(addTakes(fx.p, fx.s(), sound, {{camB.id, 3 * fps}}).ok);
        QCOMPARE(clipById(fx.s(), sound)->takes.back().channels, std::vector<int>{3});
        // The picture left on B under the converted take catches up when the original is picked again.
        QVERIFY(pickTake(fx.p, fx.s(), sound, 2).ok);
        QCOMPARE(clipById(fx.s(), picture)->mediaId, camB.id);
        QCOMPARE(clipById(fx.s(), picture)->sourceIn, 3 * fps);
        QCOMPARE(clipById(fx.s(), sound)->channels, std::vector<int>{3});
        QVERIFY(pickTake(fx.p, fx.s(), sound, 1).ok);
        QCOMPARE(clipById(fx.s(), picture)->mediaId, camB.id);  // (a sound-only take)
        QVERIFY(pickTake(fx.p, fx.s(), sound, 0).ok);
        QCOMPARE(clipById(fx.s(), picture)->mediaId, fx.media);
        QCOMPARE(clipById(fx.s(), picture)->sourceIn, 2 * fps);
        QCOMPARE(clipById(fx.s(), sound)->sourceIn, 2 * fps);

        // A project from before takes had their own channels: each plays the clip's, as it did.
        QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(projectToJson(fx.p)));
        std::function<QJsonValue(const QJsonValue&)> strip = [&](const QJsonValue& v) -> QJsonValue {
            if (v.isArray()) {
                QJsonArray a;
                for (const auto& x : v.toArray()) a.append(strip(x));
                return a;
            }
            if (!v.isObject()) return v;
            QJsonObject o = v.toObject();
            if (o.contains("media") && o.contains("offset")) o.remove("channels");
            for (auto it = o.begin(); it != o.end(); ++it) it.value() = strip(it.value());
            return o;
        };
        Project old;
        QVERIFY(projectFromJson(QJsonDocument(strip(doc.object()).toObject()).toJson().toStdString(), old));
        for (const Take& t : clipById(*old.active(), sound)->takes) QCOMPARE(t.channels, std::vector<int>{3});

        // A clip at twice the speed takes its last frame's two source frames; a name with a slash still makes a file name.
        clipById(fx.s(), sound)->speed = 2;
        QVERIFY(voiceConversionRange(fx.p, fx.s(), sound, 0, from, to));
        QVERIFY2(std::abs(to - (2 * fps + 2 * (clipById(fx.s(), sound)->duration - 1) + 2) / fps) < 1e-9, qPrintable(QString::number(to)));
        QCOMPARE(convertedVoiceStem("Sc 3/Tk 2: \"Hi\""), std::string("Sc 3-Tk 2- -Hi- Converted Voice "));
    }

    void swapClips() {
        // A (picture and sound), B (picture and sound), C (picture): A and B change places.
        Fixture fx;
        QVERIFY(placeMedia(fx.p, fx.s(), fx.media, 0, 20, 50, V1, A1, false).ok);  // handles either side, for a dissolve
        QVERIFY(placeMedia(fx.p, fx.s(), fx.media, 30, 60, 110, V1, A1, false).ok);
        const Id a = fx.v1().clips[0].id, b = fx.v1().clips[1].id, aSound = fx.a1().clips[0].id, bSound = fx.a1().clips[1].id;
        const Id c = fx.put(V1, 80, 20);
        QVERIFY(addTransition(fx.p, fx.s(), a, Edge::Out, "cross_dissolve", 10).ok);
        Result r = swapClip(fx.p, fx.s(), a, true);
        QVERIFY2(r.ok, r.error.c_str());
        QCOMPARE(clipById(fx.s(), b)->start, FrameTime(0));
        QCOMPARE(clipById(fx.s(), a)->start, FrameTime(50));
        QCOMPARE(clipById(fx.s(), bSound)->start, FrameTime(0));
        QCOMPARE(clipById(fx.s(), aSound)->start, FrameTime(50));
        QCOMPARE(clipById(fx.s(), c)->start, FrameTime(80));
        QCOMPARE(clipById(fx.s(), a)->sourceIn, 20.0);  // the same pictures, only moved
        // The dissolve goes to the new edit, from B into A.
        QCOMPARE(fx.v1().transitions.size(), size_t(1));
        QCOMPARE(fx.v1().transitions[0].clipA, b);
        QCOMPARE(fx.v1().transitions[0].clipB, a);
        // And back.
        QVERIFY(swapClip(fx.p, fx.s(), a, false).ok);
        QCOMPARE(clipById(fx.s(), a)->start, FrameTime(0));
        QCOMPARE(clipById(fx.s(), b)->start, FrameTime(30));
        QCOMPARE(fx.v1().transitions[0].clipA, a);
        // A gap between two stays between them.
        const Id d = fx.put(V1, 120, 20), e = fx.put(V1, 150, 10);
        QVERIFY(swapClip(fx.p, fx.s(), e, false).ok);
        QCOMPARE(clipById(fx.s(), e)->start, FrameTime(120));
        QCOMPARE(clipById(fx.s(), d)->start, FrameTime(140));
        // Nothing beyond the ends.
        QVERIFY(!swapClip(fx.p, fx.s(), a, false).ok);
        QVERIFY(!swapClip(fx.p, fx.s(), d, true).ok);
        // A locked track refuses.
        fx.v1().locked = true;
        QVERIFY(!swapClip(fx.p, fx.s(), c, true).ok);
        fx.v1().locked = false;
        // Linked sound that would land on another clip refuses, changing nothing.
        Fixture f2;
        QVERIFY(placeMedia(f2.p, f2.s(), f2.media, 0, 0, 30, V1, A1, false).ok);
        const Id pa = f2.v1().clips[0].id;
        const Id pb = f2.put(V1, 30, 50);
        const Id x = f2.put(A1, 50, 30);
        const Sequence before = f2.s();
        QVERIFY(!swapClip(f2.p, f2.s(), pa, true).ok);
        QCOMPARE(clipById(f2.s(), pb)->start, FrameTime(30));
        QCOMPARE(clipById(f2.s(), x)->start, FrameTime(50));
        QVERIFY(f2.s().videoTracks[0].clips == before.videoTracks[0].clips);
    }

    void interchangeExports() {
        Fixture fx;
        Id a = fx.put(V1, 0, 60, 30);
        Id b = fx.put(V1, 60, 60, 120);
        fx.put(V1, 150, 30, 0);  // after a gap
        addTransition(fx.p, fx.s(), a, Edge::Out, "cross_dissolve", 20);
        setSpeed(fx.p, fx.s(), clipById(fx.s(), b)->id, 1.0, false);
        addMarker(fx.s(), Marker{10, 0, "Start", "", 0});
        std::string edl = exportEdl(fx.p, fx.s());
        QVERIFY(edl.find("TITLE: Sequence 1") != std::string::npos);
        QVERIFY(edl.find("FCM: NON-DROP FRAME") != std::string::npos);
        // First event: clip a, source 30..80 (trimmed to the dissolve start at 50), record 0..50.
        QVERIFY2(edl.find("001  AX       V     C        00:00:01:00 00:00:02:20 00:00:00:00 00:00:01:20") != std::string::npos, edl.c_str());
        QVERIFY(edl.find("D    020") != std::string::npos);
        QVERIFY(edl.find("* FROM CLIP NAME: clip.mov") != std::string::npos);
        std::string otio = exportOtio(fx.p, fx.s());
        QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(otio));
        QVERIFY(doc.isObject());
        QJsonObject root = doc.object();
        QCOMPARE(root["OTIO_SCHEMA"].toString(), QString("Timeline.1"));
        QJsonArray tracks = root["tracks"].toObject()["children"].toArray();
        QCOMPARE(tracks.size(), int(fx.s().videoTracks.size() + fx.s().audioTracks.size()));
        QJsonArray v1 = tracks[0].toObject()["children"].toArray();
        // clip, transition, clip, gap, clip
        QStringList schemas;
        for (const auto& c : v1) schemas << c.toObject()["OTIO_SCHEMA"].toString();
        QCOMPARE(schemas, QStringList({"Clip.2", "Transition.1", "Clip.2", "Gap.1", "Clip.2"}));
        QCOMPARE(v1[1].toObject()["in_offset"].toObject()["value"].toDouble(), 10.0);
        QCOMPARE(v1[3].toObject()["source_range"].toObject()["duration"].toObject()["value"].toDouble(), 30.0);
        QCOMPARE(v1[0].toObject()["source_range"].toObject()["start_time"].toObject()["value"].toDouble(), 30.0);
        QVERIFY(v1[0].toObject()["media_references"].toObject()["DEFAULT_MEDIA"].toObject()["target_url"].toString().startsWith("file://"));
        QCOMPARE(root["tracks"].toObject()["markers"].toArray().size(), 1);
    }

    // A timeline with linked picture and sound, a dissolve, a gap, a title on
    // V2, a speed change and a marker: what interchange must carry.
    static Id interchangeFixture(Fixture& fx) {
        placeMedia(fx.p, fx.s(), fx.media, 0, 30, 90, V1, A1, false);          // record 0..60
        placeMedia(fx.p, fx.s(), fx.media, 60, 120, 180, V1, A1, false);       // record 60..120
        placeMedia(fx.p, fx.s(), fx.media, 150, 0, 30, V1, A1, false);         // after a gap
        const Id a = fx.v1().clips[0].id;
        addTransition(fx.p, fx.s(), a, Edge::Out, "cross_dissolve", 20);
        addTransition(fx.p, fx.s(), fx.a1().clips[0].id, Edge::Out, "crossfade", 20);
        setSpeed(fx.p, fx.s(), fx.v1().clips[2].id, 0.5, false);
        Clip title = makeGeneratorClip(fx.p, "title", 40);
        title.start = 20;
        title.generator.strings["text"] = "Hello";
        overwrite(fx.p, fx.s(), V2, title);
        addMarker(fx.s(), Marker{10, 0, "Start", "first beat", 0});
        return a;
    }

    static void compareTimelines(const Sequence& a, const Sequence& b, bool generators, size_t videoTracks) {
        for (size_t ti = 0; ti < videoTracks + a.audioTracks.size(); ++ti) {
            const bool video = ti < videoTracks;
            const Track& ta = video ? a.videoTracks[ti] : a.audioTracks[ti - videoTracks];
            const auto& list = video ? b.videoTracks : b.audioTracks;
            const size_t bi = video ? ti : ti - videoTracks;
            if (ta.clips.empty() && bi >= list.size()) continue;  // empty tracks need not come back
            QVERIFY(bi < list.size());
            const Track& tb = list[bi];
            std::vector<const Clip*> ca, cb;
            for (const Clip& c : ta.clips)
                if (generators || !c.isGenerator()) ca.push_back(&c);
            for (const Clip& c : tb.clips)
                if (generators || !c.isGenerator()) cb.push_back(&c);
            QCOMPARE(cb.size(), ca.size());
            for (size_t i = 0; i < ca.size(); ++i) {
                QCOMPARE(cb[i]->start, ca[i]->start);
                QCOMPARE(cb[i]->duration, ca[i]->duration);
                QCOMPARE(cb[i]->isGenerator(), ca[i]->isGenerator());
                if (!ca[i]->isGenerator()) {
                    QVERIFY2(std::fabs(cb[i]->sourceIn - ca[i]->sourceIn) < 0.51,
                             qPrintable(QString("%1 vs %2").arg(cb[i]->sourceIn).arg(ca[i]->sourceIn)));
                    QCOMPARE(cb[i]->speed, ca[i]->speed);
                    QCOMPARE(cb[i]->mediaId, ca[i]->mediaId);
                }
            }
            QCOMPARE(tb.transitions.size(), ta.transitions.size());
            for (size_t i = 0; i < ta.transitions.size(); ++i) QCOMPARE(tb.transitions[i].duration, ta.transitions[i].duration);
        }
    }

    void interchangeImports() {
        // OpenTimelineIO: everything comes back.
        {
            Fixture fx;
            interchangeFixture(fx);
            const Sequence original = fx.s();
            const std::string otio = exportOtio(fx.p, original);
            ImportResult r = importOtio(fx.p, otio);
            QVERIFY2(r.ok, r.error.c_str());
            const Sequence& back = *fx.p.findSequence(r.sequence);
            QCOMPARE(fx.p.activeSequence, r.sequence);
            QCOMPARE(back.fps, original.fps);
            QCOMPARE(fx.p.media.size(), size_t(1));  // the same file is not added twice
            QVERIFY(r.offline.empty());
            compareTimelines(original, back, true, 2);
            // Picture and sound are linked again, the title kept its text, the marker came back.
            QVERIFY(back.videoTracks[0].clips[0].linkGroup != 0);
            QCOMPARE(back.videoTracks[0].clips[0].linkGroup, back.audioTracks[0].clips[0].linkGroup);
            QCOMPARE(back.videoTracks[1].clips.at(0).generator.s("text"), std::string("Hello"));
            QCOMPARE(back.markers.size(), size_t(1));
            QCOMPARE(back.markers[0].comment, std::string("first beat"));
            // Our own transition types come back as themselves; unknown custom ones as dissolves.
            Sequence typed = original;
            QVERIFY(!typed.videoTracks[0].transitions.empty());
            typed.videoTracks[0].transitions[0].type = "smooth_cut";
            ImportResult r2 = importOtio(fx.p, exportOtio(fx.p, typed));
            QVERIFY2(r2.ok, r2.error.c_str());
            QCOMPARE(fx.p.findSequence(r2.sequence)->videoTracks[0].transitions.at(0).type, std::string("smooth_cut"));
            typed.videoTracks[0].transitions[0].type = "page_curl";
            ImportResult r3 = importOtio(fx.p, exportOtio(fx.p, typed));
            QCOMPARE(fx.p.findSequence(r3.sequence)->videoTracks[0].transitions.at(0).type, std::string("cross_dissolve"));
        }
        // EDL: one video track and the audio, cuts and dissolves.
        {
            Fixture fx;
            interchangeFixture(fx);
            const Sequence original = fx.s();
            const std::string edl = exportEdl(fx.p, original);
            ImportResult r = importEdl(fx.p, edl, original.fps);
            QVERIFY2(r.ok, r.error.c_str());
            const Sequence& back = *fx.p.findSequence(r.sequence);
            QCOMPARE(fx.p.media.size(), size_t(1));  // found by its SOURCE FILE comment
            compareTimelines(original, back, false, 1);
        }
        // An OTIO file in the older style (media_reference, 24 fps) from another tool.
        {
            Project p = makeDefaultProject();
            const char* otio = R"({"OTIO_SCHEMA":"Timeline.1","name":"From Resolve","tracks":{"OTIO_SCHEMA":"Stack.1","children":[
              {"OTIO_SCHEMA":"Track.1","kind":"Video","name":"Video 1","children":[
                {"OTIO_SCHEMA":"Gap.1","source_range":{"OTIO_SCHEMA":"TimeRange.1","start_time":{"OTIO_SCHEMA":"RationalTime.1","rate":24,"value":0},"duration":{"OTIO_SCHEMA":"RationalTime.1","rate":24,"value":24}}},
                {"OTIO_SCHEMA":"Clip.1","name":"A001_C002","source_range":{"OTIO_SCHEMA":"TimeRange.1","start_time":{"OTIO_SCHEMA":"RationalTime.1","rate":24,"value":48},"duration":{"OTIO_SCHEMA":"RationalTime.1","rate":24,"value":72}},
                 "media_reference":{"OTIO_SCHEMA":"ExternalReference.1","target_url":"file:///nowhere/A001_C002.mov","available_range":{"OTIO_SCHEMA":"TimeRange.1","start_time":{"OTIO_SCHEMA":"RationalTime.1","rate":24,"value":0},"duration":{"OTIO_SCHEMA":"RationalTime.1","rate":24,"value":240}}}}]}]}})";
            ImportResult r = importOtio(p, otio);
            QVERIFY2(r.ok, r.error.c_str());
            const Sequence& s = *p.findSequence(r.sequence);
            QCOMPARE(s.fps, (Rational{24, 1}));
            QCOMPARE(s.name, std::string("From Resolve"));
            const Clip& c = s.videoTracks.at(0).clips.at(0);
            QCOMPARE(c.start, FrameTime(24));
            QCOMPARE(c.duration, FrameTime(72));
            QCOMPARE(c.sourceIn, 48.0);
            QCOMPARE(r.offline.size(), size_t(1));  // the file is not here: offline, ten seconds long
            QCOMPARE(p.findMedia(c.mediaId)->duration, 10.0);
            QCOMPARE(p.findMedia(c.mediaId)->path, std::string("/nowhere/A001_C002.mov"));
        }
        // A Premiere-style EDL: A/V events, a dissolve, clip names without paths.
        {
            Project p = makeDefaultProject();
            const char* edl =
                "TITLE: Rough Cut\nFCM: NON-DROP FRAME\n\n"
                "001  AX       AA/V  C        00:00:00:00 00:00:04:00 01:00:00:00 01:00:04:00\n"
                "* FROM CLIP NAME: interview.mov\n\n"
                "002  AX       V     C        00:00:10:00 00:00:10:00 01:00:04:00 01:00:04:00\n"
                "002  AX       V     D    012 00:00:20:00 00:00:24:00 01:00:04:00 01:00:08:00\n"
                "* FROM CLIP NAME: interview.mov\n* TO CLIP NAME: broll.mov\n";
            ImportResult r = importEdl(p, edl, {25, 1});
            QVERIFY2(r.ok, r.error.c_str());
            const Sequence& s = *p.findSequence(r.sequence);
            QCOMPARE(s.name, std::string("Rough Cut"));
            QCOMPARE(s.videoTracks.at(0).clips.size(), size_t(2));
            const Clip& a = s.videoTracks[0].clips[0];
            const Clip& b = s.videoTracks[0].clips[1];
            // Record timecode 01:00:00:00 is where the EDL's timeline starts.
            QCOMPARE(a.start, FrameTime(25 * 3600));
            QCOMPARE(b.start - a.start, FrameTime(100 + 6));  // the dissolve is centred on the cut
            QCOMPARE(a.end(), b.start);
            QCOMPARE(s.videoTracks[0].transitions.size(), size_t(1));
            QCOMPARE(s.videoTracks[0].transitions[0].duration, FrameTime(12));
            QCOMPARE(s.audioTracks.at(0).clips.size(), size_t(1));
            QCOMPARE(s.audioTracks.at(1).clips.size(), size_t(1));  // AA: both channels
            QCOMPARE(r.offline.size(), size_t(2));
            QCOMPARE(p.findMedia(b.mediaId)->name, std::string("broll.mov"));
            QCOMPARE(b.sourceIn, 500.0 + 6);
        }
        // Final Cut Pro 7 XML and FCPXML: our exports read back to the same timeline.
        for (int flavour = 0; flavour < 2; ++flavour) {
            Fixture fx;
            interchangeFixture(fx);
            const Sequence original = fx.s();
            const std::string xml = flavour == 0 ? exportFcp7Xml(fx.p, original) : exportFcpXml(fx.p, original);
            QVERIFY(xml.find(flavour == 0 ? "<xmeml version=\"5\">" : "<fcpxml version=\"1.15\">") != std::string::npos);
            ImportResult r = importXmlTimeline(fx.p, xml);
            QVERIFY2(r.ok, r.error.c_str());
            const Sequence& back = *fx.p.findSequence(r.sequence);
            QCOMPARE(back.fps, original.fps);
            QCOMPARE(back.width, original.width);
            QCOMPARE(fx.p.media.size(), size_t(1));
            compareTimelines(original, back, true, 2);
            QVERIFY(back.videoTracks[0].clips[0].linkGroup != 0);
            QCOMPARE(back.videoTracks[0].clips[0].linkGroup, back.audioTracks[0].clips[0].linkGroup);
            QCOMPARE(back.videoTracks[1].clips.at(0).generator.type, std::string("title"));
            QCOMPARE(back.videoTracks[1].clips.at(0).generator.s("text"), std::string("Hello"));
            QCOMPARE(back.markers.size(), size_t(1));
            QCOMPARE(back.markers[0].t, FrameTime(10));
        }
        // FCPXML as Final Cut writes it: 29.97, a timecode start, a connected title and audio.
        {
            Project p = makeDefaultProject();
            const std::string fcpxml = readData("interchange/final-cut.fcpxml");
            ImportResult r = importXmlTimeline(p, fcpxml);
            QVERIFY2(r.ok, r.error.c_str());
            const Sequence& s = *p.findSequence(r.sequence);
            QCOMPARE(s.name, std::string("Edit 3"));
            QCOMPARE(s.fps, (Rational{30000, 1001}));
            const Clip& v = s.videoTracks.at(0).clips.at(0);
            QCOMPARE(v.start, FrameTime(0));
            QCOMPARE(v.duration, FrameTime(150));
            // The asset starts at timecode 01:00:00:00; 3603.6 s into it is 3.6 s into the file.
            QVERIFY(std::fabs(v.sourceIn - 108) < 0.01);
            QCOMPARE(s.audioTracks.at(0).clips.size(), size_t(1));  // the interview's own sound, linked
            QCOMPARE(s.audioTracks[0].clips[0].linkGroup, v.linkGroup);
            const Clip& title = s.videoTracks.at(1).clips.at(0);
            QCOMPARE(title.start, FrameTime(3));  // 111111 - 108108 = 3003/30000 s = 3 frames into the clip
            QCOMPARE(title.generator.s("text"), std::string("Jane Doe"));
            const Clip& music = s.audioTracks.at(1).clips.at(0);
            QCOMPARE(music.start, FrameTime(0));
            QCOMPARE(s.markers.size(), size_t(1));
            QCOMPARE(s.markers[0].t, FrameTime(12));
            QCOMPARE(s.markers[0].name, std::string("Good line"));
            QCOMPARE(r.offline.size(), size_t(2));
        }
        // FCP 7 XML as Premiere writes it: -1 edges around a dissolve, links, file references.
        {
            Project p = makeDefaultProject();
            const std::string xmeml = readData("interchange/premiere.xml");
            ImportResult r = importXmlTimeline(p, xmeml);
            QVERIFY2(r.ok, r.error.c_str());
            const Sequence& s = *p.findSequence(r.sequence);
            QCOMPARE(s.fps, (Rational{25, 1}));
            QCOMPARE(s.width, 1280);
            const auto& v = s.videoTracks.at(0).clips;
            QCOMPARE(v.size(), size_t(2));
            QCOMPARE(v[0].start, FrameTime(0));
            QCOMPARE(v[0].end(), FrameTime(110));  // cut in the middle of the dissolve
            QCOMPARE(v[1].start, FrameTime(110));
            QCOMPARE(v[1].sourceIn, 60.0);
            QCOMPARE(s.videoTracks[0].transitions.size(), size_t(1));
            QCOMPARE(s.videoTracks[0].transitions[0].duration, FrameTime(20));
            QCOMPARE(v[0].mediaId, v[1].mediaId);  // one file, referenced twice
            QVERIFY(v[0].linkGroup != 0);
            QCOMPARE(s.audioTracks.at(0).clips.at(0).linkGroup, v[0].linkGroup);
        }
        // Not a timeline.
        Project p = makeDefaultProject();
        QVERIFY(!importXmlTimeline(p, "<html/>").ok);
        QVERIFY(!importXmlTimeline(p, "not xml").ok);
        QVERIFY(!importOtio(p, "{}").ok);
        QVERIFY(!importEdl(p, "nothing here", {25, 1}).ok);
    }

    void editingFromASequence() {
        Fixture f;
        Project& p = f.p;
        const Id main = f.s().id;
        // A selects reel at the same rate: a linked clip (0-60), a picture-only clip after it (60-120) with a dissolve
        // between them, and a clip on V2 (20-50).
        Sequence sel = makeSequence(p, "Selects", f.s().width, f.s().height, f.s().fps);
        const Id selId = sel.id;
        p.sequences.push_back(sel);
        Sequence* selects = p.findSequence(selId);
        QVERIFY(placeMedia(p, *selects, f.media, 0, 0, 60, V1, A1, false).ok);
        {
            Clip c = makeClip(p, *p.findMedia(f.media), TrackKind::Video, *selects);
            c.start = 60, c.duration = 60, c.sourceIn = 100;
            QVERIFY(overwrite(p, *selects, V1, c).ok);
            addTrack(p, *selects, TrackKind::Video);
            Clip top = makeClip(p, *p.findMedia(f.media), TrackKind::Video, *selects);
            top.start = 20, top.duration = 30, top.sourceIn = 200;
            QVERIFY(overwrite(p, *selects, TrackRef{TrackKind::Video, 1}, top).ok);
        }
        const Id first = selects->videoTracks[0].clips[0].id;
        QVERIFY(addTransition(p, *selects, first, Edge::Out, "cross_dissolve", 10).ok);
        const Id selGroup = selects->videoTracks[0].clips[0].linkGroup;
        QVERIFY(selGroup);

        // From 30 to 90 into the main sequence at 100, overwriting V1/A1: the pieces, cut where the range is, as clips.
        Sequence& s = *p.findSequence(main);
        edit::Result r = placeSequenceClips(p, s, selId, 30, 90, 100, 0, 0, false);
        QVERIFY2(r.ok, r.error.c_str());
        const Track& v1 = s.videoTracks[0];
        QCOMPARE(v1.clips.size(), size_t(2));
        QCOMPARE(v1.clips[0].start, FrameTime(100));
        QCOMPARE(v1.clips[0].duration, FrameTime(30));
        QCOMPARE(v1.clips[0].sourceIn, 30.0);
        QCOMPARE(v1.clips[1].start, FrameTime(130));
        QCOMPARE(v1.clips[1].sourceIn, 100.0);
        // Linked to its sound still, as a new group; the dissolve between the pieces came along.
        QCOMPARE(s.audioTracks[0].clips.size(), size_t(1));
        QCOMPARE(s.audioTracks[0].clips[0].linkGroup, v1.clips[0].linkGroup);
        QVERIFY(v1.clips[0].linkGroup && v1.clips[0].linkGroup != selGroup);
        QCOMPARE(v1.transitions.size(), size_t(1));
        QCOMPARE(v1.transitions[0].clipA, v1.clips[0].id);
        QCOMPARE(v1.transitions[0].clipB, v1.clips[1].id);
        // V2's clip, cut at 30 too, on a V2 made for it.
        QVERIFY(s.videoTracks.size() >= 2);
        QCOMPARE(s.videoTracks[1].clips.size(), size_t(1));
        QCOMPARE(s.videoTracks[1].clips[0].start, FrameTime(100));
        QCOMPARE(s.videoTracks[1].clips[0].duration, FrameTime(20));
        QCOMPARE(s.videoTracks[1].clips[0].sourceIn, 210.0);
        // The selects reel itself is untouched.
        QCOMPARE(p.findSequence(selId)->videoTracks[0].clips.size(), size_t(2));

        // Insert: what was there moves on by the range's length; to other tracks: the lowest lands on the one asked for.
        {
            Fixture g;
            Sequence& t = g.s();
            g.put(V1, 0, 200);
            Sequence src = makeSequence(g.p, "Selects", t.width, t.height, t.fps);
            QVERIFY(placeMedia(g.p, src, g.media, 0, 0, 60, V1, A1, false).ok);
            const Id srcId = src.id;
            g.p.sequences.push_back(src);
            Sequence& t2 = g.s();
            QVERIFY(placeSequenceClips(g.p, t2, srcId, -1, -1, 50, 0, 0, true).ok);
            QCOMPARE(t2.videoTracks[0].clips.size(), size_t(3));
            QCOMPARE(t2.videoTracks[0].clips[1].start, FrameTime(50));
            QCOMPARE(t2.videoTracks[0].clips[2].start, FrameTime(110));
            QCOMPARE(t2.videoTracks[0].clips[2].end(), FrameTime(260));
            const size_t videoTracks = t2.videoTracks.size();
            QVERIFY(placeSequenceClips(g.p, t2, srcId, 0, 30, 300, int(videoTracks), 0, false).ok);
            QCOMPARE(t2.videoTracks.size(), videoTracks + 1);
            QCOMPARE(t2.videoTracks.back().clips.size(), size_t(1));
        }
        // Chosen clips (with their links) instead of a range.
        {
            const Sequence& sq = *p.findSequence(selId);
            const SequenceRange chosen = copySequenceClips(sq, {sq.videoTracks[0].clips[0].id});
            QCOMPARE(chosen.clips.size(), size_t(2));  // its picture and its sound
            QCOMPARE(chosen.length, FrameTime(60));
            QVERIFY(chosen.transitions.empty());  // (the dissolve needs the next clip too)
            const SequenceRange both = copySequenceClips(sq, {sq.videoTracks[0].clips[0].id, sq.videoTracks[0].clips[1].id});
            QCOMPARE(both.transitions.size(), size_t(1));
        }
        // A clip id the cut on a copy would hand out again (1, after one cut): the pieces are still told apart.
        {
            Project q;
            Sequence low = makeSequence(q, "Low", 640, 360, Rational{30, 1});
            Clip a, b;
            a.id = 5;
            a.mediaId = f.media;
            a.duration = 60;
            b.id = 1;
            b.mediaId = f.media;
            b.start = 60;
            b.duration = 60;
            b.sourceIn = 200;
            low.videoTracks[0].clips = {a, b};
            const SequenceRange r = copySequenceRange(low, 30, 90);
            QCOMPARE(r.clips.size(), size_t(2));
            QCOMPARE(r.clips[0].clip.start, FrameTime(0));
            QCOMPARE(r.clips[0].clip.duration, FrameTime(30));
            QCOMPARE(r.clips[0].clip.sourceIn, 30.0);
            QCOMPARE(r.clips[1].clip.start, FrameTime(30));
            QCOMPARE(r.clips[1].clip.duration, FrameTime(30));
            QCOMPARE(r.clips[1].clip.sourceIn, 200.0);
            QVERIFY(r.clips[0].clip.id != r.clips[1].clip.id);
        }
        // A J-cut (its sound starting before its picture) cut at In between the two stays linked; an Out past the end is the end.
        {
            Project q;
            Sequence j = makeSequence(q, "J", 640, 360, Rational{30, 1});
            QVERIFY(!j.videoTracks.empty() && !j.audioTracks.empty());
            Clip v;
            v.id = q.newId();
            v.mediaId = f.media;
            v.start = 100;
            v.duration = 100;
            v.linkGroup = q.newId();
            Clip a = v;
            a.id = q.newId();
            a.start = 90;
            a.duration = 110;
            j.videoTracks[0].clips = {v};
            j.audioTracks[0].clips = {a};
            const SequenceRange r = copySequenceRange(j, 95, 999);
            QCOMPARE(r.length, FrameTime(105));
            QCOMPARE(r.clips.size(), size_t(2));
            QVERIFY(r.clips[0].clip.linkGroup != 0);
            QCOMPARE(r.clips[0].clip.linkGroup, r.clips[1].clip.linkGroup);
        }
        // Not into itself, nor into a sequence it nests; not at another rate; nothing in an empty stretch.
        QVERIFY(!placeSequenceClips(p, s, main, 0, 10, 0, 0, 0, false).ok);
        {
            MediaItem nest;
            nest.id = p.newId();
            nest.kind = MediaKind::Sequence;
            nest.sequenceId = main;
            nest.hasVideo = true;
            p.media.push_back(nest);
            QVERIFY(placeMedia(p, *p.findSequence(selId), nest.id, 300, 0, 10, V1, A1, false).ok);
            QVERIFY(sequenceUses(p, selId, main));
            QVERIFY(!sequenceUses(p, main, selId));
            const edit::Result cycle = placeSequenceClips(p, *p.findSequence(main), selId, 0, -1, 0, 0, 0, false);
            QVERIFY(!cycle.ok && cycle.error.find("itself") != std::string::npos);
        }
        Sequence other = makeSequence(p, "25p", 1920, 1080, Rational{25, 1});
        QVERIFY(placeMedia(p, other, f.media, 0, 0, 30, V1, A1, false).ok);
        const Id otherId = other.id;
        p.sequences.push_back(other);
        QVERIFY(!placeSequenceClips(p, *p.findSequence(main), otherId, 0, -1, 0, 0, 0, false).ok);
        QVERIFY(!placeSequenceClips(p, *p.findSequence(main), selId, 500, 600, 0, 0, 0, false).ok);
    }

    void fcpxmlTitleStyles() {
        // A title with styled runs (a font, a size, a colour, bold and italic, an outline, tracking and a baseline shift)
        // keeps each character's style through FCPXML and back.
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        Clip title = makeGeneratorClip(p, "title", 50);
        Effect& g = title.generator;
        g.strings["text"] = "Plain BOLD red\nand under";
        g.strings["font"] = "DejaVu Sans";
        g.params["size"] = 80.0;
        g.params["color.g"] = 0.8;
        TextRun bold, red, low;
        bold.from = 6, bold.len = 4, bold.font = "DejaVu Serif", bold.size = 120, bold.bold = 1, bold.italic = 1;
        bold.outline = 3, bold.outlineColor = std::array<double, 3>{0, 0, 0.5}, bold.tracking = 6;
        red.from = 11, red.len = 3, red.color = std::array<double, 3>{1, 0.1, 0.2}, red.bold = 0;
        low.from = 15, low.len = 3, low.baseline = -12;
        g.strings["runs"] = textRunsJson({bold, red, low});
        QVERIFY(edit::overwrite(p, s, {TrackKind::Video, 0}, title).ok);
        const std::string xml = exportFcpXml(p, s);
        const Effect original = s.videoTracks[0].clips[0].generator;  // (importing adds a sequence)
        QVERIFY(xml.find("<text-style-def id=\"ts") != std::string::npos);
        QVERIFY(xml.find("font=\"DejaVu Serif\"") != std::string::npos);
        ImportResult r = importXmlTimeline(p, xml);
        QVERIFY2(r.ok, r.error.c_str());
        const Clip& back = p.findSequence(r.sequence)->videoTracks.at(0).clips.at(0);
        QCOMPARE(back.generator.type, std::string("title"));
        // Each letter's style (spaces go with the stretch before them).
        auto perChar = [](const Effect& g) {
            std::vector<std::pair<QChar, TextRun>> out;
            for (const TitleStyleSpan& sp : titleStyleSpans(g))
                for (QChar ch : sp.text) out.emplace_back(ch, sp.style);
            return out;
        };
        const auto want = perChar(original), got = perChar(back.generator);
        QCOMPARE(got.size(), want.size());
        QCOMPARE(back.generator.s("text"), original.s("text"));
        QVERIFY(titleStyleSpans(back.generator).size() >= 4);
        for (size_t i = 0; i < want.size(); ++i) {
            if (want[i].first.isSpace()) continue;
            TextRun a = want[i].second, b = got[i].second;
            QVERIFY2(std::abs(a.size - b.size) < 1e-9, qPrintable(QString("%1 %2").arg(a.size).arg(b.size)));
            b.size = a.size;
            QVERIFY2(a == b, qPrintable(QString("letter %1").arg(i)));
        }
        // The plain title's own style is the title's again; Final Cut's own titles (no bold attribute) read too.
        QCOMPARE(back.generator.s("font"), std::string("DejaVu Sans"));
        QCOMPARE(back.generator.p("color.g", 0), 0.8);
        Project fc;
        ImportResult rf = importXmlTimeline(fc, readData("interchange/final-cut.fcpxml"));
        QVERIFY(rf.ok);
    }

    void fcpxmlWhatEachClipDoes() {
        // A sequence's keyed transforms, trims, fades, blend mode, volume and pan, a 50 % optical-flow clip, roles and SRT
        // captions go to FCPXML 1.15 and back with every value within 1e-6 and every key within a frame.
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        auto addMedia = [&](const char* name, bool video, bool audio) {
            MediaItem m;
            m.id = p.newId();
            m.kind = video ? MediaKind::Video : MediaKind::Audio;
            m.name = name;
            m.path = std::string("/nonexistent/") + name;
            m.duration = 60.0;
            m.width = video ? 1280 : 0;
            m.height = video ? 720 : 0;
            m.fps = {30, 1};
            m.hasVideo = video;
            m.hasAudio = audio;
            p.media.push_back(m);
            return p.media.back();
        };
        const MediaItem interview = addMedia("interview.mov", true, true), broll = addMedia("broll.mov", true, false),
                        music = addMedia("music.wav", false, true);
        auto place = [&](const MediaItem& m, TrackKind kind, int track, FrameTime at, FrameTime len, double in) -> Clip& {
            Clip c = makeClip(p, m, kind, s);
            c.start = at, c.duration = len, c.sourceIn = in;
            Track& t = kind == TrackKind::Video ? s.videoTracks.at(size_t(track)) : s.audioTracks.at(size_t(track));
            t.clips.push_back(c);
            return t.clips.back();
        };
        while (s.videoTracks.size() < 2) s.videoTracks.push_back(makeTrack(p, TrackKind::Video, "V" + std::to_string(s.videoTracks.size() + 1)));
        while (s.audioTracks.size() < 2) s.audioTracks.push_back(makeTrack(p, TrackKind::Audio, "A" + std::to_string(s.audioTracks.size() + 1)));
        {
            Clip& v = place(interview, TrackKind::Video, 0, 0, 90, 30);
            Clip& a = place(interview, TrackKind::Audio, 0, 0, 90, 30);
            v.linkGroup = a.linkGroup = p.newId();
            a.role = "Dialogue";
            a.audio.params["gain_db"] = Param(-3.5);
        }
        {
            Clip& slow = place(broll, TrackKind::Video, 0, 90, 60, 100);
            slow.speed = 0.5;
            slow.timing.params["sampling"] = Param(2);
        }
        {
            Clip& c = place(broll, TrackKind::Video, 1, 20, 60, 300);
            Effect& m = c.motion;
            m.params["pos_x"].addKey(0, 0);
            m.params["pos_x"].addKey(30, 240.5, Interp::Smooth);
            m.params["pos_x"].addKey(59, -120);
            m.params["pos_y"].addKey(0, 10);
            m.params["pos_y"].addKey(30, -54, Interp::Smooth);
            m.params["pos_y"].addKey(59, 0);
            m.params["scale"].addKey(0, 100, Interp::Hold);
            m.params["scale"].addKey(20, 150, Interp::Bezier);
            m.params["scale"].addKey(50, 75);
            m.params["rotation"] = Param(15);
            m.params["anchor_x"] = Param(32);
            m.params["anchor_y"] = Param(-18);
            m.params["crop_left"] = Param(10);
            m.params["crop_top"] = Param(5);
            m.params["crop_right"].addKey(0, 0);
            m.params["crop_right"].addKey(40, 20);
            m.params["opacity"].addKey(0, 0);
            m.params["opacity"].addKey(15, 100);
            c.blendMode = "multiply";
        }
        {
            Clip& a = place(music, TrackKind::Audio, 1, 10, 120, 0);
            a.role = "Music";
            a.audio.params["gain_db"].addKey(0, -60);
            a.audio.params["gain_db"].addKeyAt(12.5, -6);
            a.audio.params["gain_db"].addKey(100, -6, Interp::Smooth);
            a.audio.params["gain_db"].addKey(119, -20);
            a.audio.params["pan"].addKey(0, -0.5);
            a.audio.params["pan"].addKey(60, 0.5);
        }
        {
            CaptionTrack t;
            t.id = p.newId();
            t.name = "English";
            t.format = "SRT";
            t.language = "en";
            t.captions.push_back(Caption{15, 45, "Hello there", {}});
            Caption second{60, 100, "Somewhere off screen\nanother line", {}};
            second.italic = true;
            t.captions.push_back(second);
            s.captionTracks.push_back(t);
        }
        const Sequence original = s;
        const std::string xml = exportFcpXml(p, s);
        QVERIFY(xml.find("<fcpxml version=\"1.15\">") != std::string::npos);
        QVERIFY(xml.find("interp=\"hold\"") != std::string::npos);
        QVERIFY(xml.find("frameSampling=\"optical-flow\"") != std::string::npos);
        QVERIFY(xml.find("audioRole=\"dialogue\"") != std::string::npos);
        QVERIFY(xml.find("captionFormat=SRT.en") != std::string::npos);
        ImportResult r = importXmlTimeline(p, xml);
        QVERIFY2(r.ok, r.error.c_str());
        const Sequence& back = *p.findSequence(r.sequence);
        auto sameParam = [](const Param& a, const Param& b, const char* what) {
            if (a.keys.empty()) {
                QVERIFY2(b.keys.empty(), what);
                QVERIFY2(std::fabs(a.value - b.value) < 1e-6, qPrintable(QString("%1: %2 %3").arg(what).arg(a.value).arg(b.value)));
                return;
            }
            for (const Keyframe& k : a.keys) {
                const auto it = std::find_if(b.keys.begin(), b.keys.end(), [&](const Keyframe& x) { return std::fabs(x.time() - k.time()) < 1; });
                QVERIFY2(it != b.keys.end(), qPrintable(QString("%1: no key near %2").arg(what).arg(k.time())));
                QVERIFY2(std::fabs(it->v - k.v) < 1e-6, qPrintable(QString("%1 at %2: %3 %4").arg(what).arg(k.time()).arg(k.v).arg(it->v)));
                QVERIFY2(it->interp == k.interp, what);
            }
        };
        auto sameEffect = [&](const Effect& a, const Effect& b, const std::vector<const char*>& names) {
            for (const char* n : names) {
                const Param none;
                const Param& pa = a.params.count(n) ? a.params.at(n) : none;
                const Param& pb = b.params.count(n) ? b.params.at(n) : none;
                sameParam(pa, pb, n);
            }
        };
        const std::vector<const char*> motion = {"pos_x", "pos_y", "scale", "rotation", "anchor_x", "anchor_y", "crop_left",
                                                 "crop_top", "crop_right", "crop_bottom", "opacity"};
        const Clip& keyed = back.videoTracks.at(1).clips.at(0);
        QCOMPARE(keyed.start, FrameTime(20));
        sameEffect(original.videoTracks[1].clips[0].motion, keyed.motion, motion);
        QCOMPARE(keyed.blendMode, std::string("multiply"));
        const Clip& slow = back.videoTracks.at(0).clips.at(1);
        QVERIFY(std::fabs(slow.speed - 0.5) < 1e-6);
        QCOMPARE(int(slow.timing.p("sampling", 0)), 2);
        const Clip& dialogue = back.audioTracks.at(0).clips.at(0);
        QCOMPARE(dialogue.role, std::string("Dialogue"));
        sameEffect(original.audioTracks[0].clips[0].audio, dialogue.audio, {"gain_db", "pan"});
        const Clip& song = back.audioTracks.at(1).clips.at(0);
        QCOMPARE(song.role, std::string("Music"));
        QCOMPARE(song.start, FrameTime(10));
        sameEffect(original.audioTracks[1].clips[0].audio, song.audio, {"gain_db", "pan"});
        QVERIFY(std::fabs(song.audio.params.at("gain_db").keys.at(1).time() - 12.5) < 1e-3);  // the key between frames, to the sample
        QCOMPARE(back.captionTracks.size(), size_t(1));
        const CaptionTrack& ct = back.captionTracks[0];
        QCOMPARE(ct.name, std::string("English"));
        QCOMPARE(ct.format, std::string("SRT"));
        QCOMPARE(ct.language, std::string("en"));
        QCOMPARE(ct.captions.size(), size_t(2));
        for (size_t i = 0; i < 2; ++i) {
            QCOMPARE(ct.captions[i].start, original.captionTracks[0].captions[i].start);
            QCOMPARE(ct.captions[i].end, original.captionTracks[0].captions[i].end);
            QCOMPARE(ct.captions[i].text, original.captionTracks[0].captions[i].text);
            QCOMPARE(ct.captions[i].italic, original.captionTracks[0].captions[i].italic);
        }
        // 1.10 on request: no interpolation 1.10 lacks (a hold becomes a key a frame before the next).
        const std::string old = exportFcpXml(p, original, "1.10");  // (`s` may have moved: the import added a sequence)
        QVERIFY(old.find("<fcpxml version=\"1.10\">") != std::string::npos);
        QVERIFY(old.find("interp=\"hold\"") == std::string::npos && old.find("interp=\"bezier\"") == std::string::npos);
        ImportResult r10 = importXmlTimeline(p, old);
        QVERIFY2(r10.ok, r10.error.c_str());
        const Param& held = p.findSequence(r10.sequence)->videoTracks.at(1).clips.at(0).motion.params.at("scale");
        QVERIFY(std::fabs(held.at(19) - 100) < 1e-6);
        QVERIFY(std::fabs(held.at(20) - 150) < 1e-6);
    }

    // Nightly 27 Nov: FCPXML's split edits and long caption files. A clip whose sound runs on past its picture (an L
    // cut, audioDuration) and one whose sound starts before it (a J cut, audioStart) import with their sound where it
    // is heard; written out and read back, the sound stays there, and a trim of the sound is kept rather than the
    // file's split values written back. Twenty thousand captions, given out of order, are read in order and trimmed
    // to the next one's start, in time that grows with their number, not with its square.
    void fcpxmlSplitEditsAndManyCaptions() {
        auto t = [](int frames) { return QStringLiteral("%1/25s").arg(frames); };
        auto fileWith = [&](int count) {
            QString captions;
            for (int i = count - 1; i >= 0; --i)
                captions += QStringLiteral("<caption lane=\"1\" offset=\"%1\" duration=\"%2\" role=\"iTT?captionFormat=ITT.en\"><text>Line %3</text></caption>\n")
                                .arg(t(i * 4), t(6))
                                .arg(i);
            const QString xml =
                QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<fcpxml version=\"1.11\"><resources>"
                               "<format id=\"r1\" name=\"FFVideoFormat1080p25\" frameDuration=\"1/25s\" width=\"1920\" height=\"1080\"/>"
                               "<asset id=\"r2\" name=\"talk\" start=\"0s\" duration=\"120s\" hasVideo=\"1\" hasAudio=\"1\" format=\"r1\" audioSources=\"1\" "
                               "audioChannels=\"2\" audioRate=\"48000\"><media-rep kind=\"original-media\" src=\"file:///nonexistent/talk.mov\"/></asset>"
                               "</resources><library><event name=\"Tests\"><project name=\"Split\">"
                               "<sequence format=\"r1\" duration=\"%1\" tcStart=\"0s\" tcFormat=\"NDF\" audioLayout=\"stereo\" audioRate=\"48k\"><spine>"
                               "<asset-clip ref=\"r2\" offset=\"0s\" name=\"Leaves\" start=\"0s\" duration=\"10s\" audioDuration=\"12s\"/>"
                               "<gap name=\"Gap\" offset=\"10s\" start=\"0s\" duration=\"5s\"/>"
                               "<asset-clip ref=\"r2\" offset=\"15s\" name=\"Arrives\" start=\"20s\" duration=\"10s\" audioStart=\"18s\" audioDuration=\"12s\"/>"
                               "<gap name=\"Gap\" offset=\"25s\" start=\"0s\" duration=\"%2\">%3</gap>"
                               "</spine></sequence></project></event></library></fcpxml>")
                    .arg(t(625 + count * 4 + 25), t(count * 4 + 25), captions);
            return xml.toStdString();
        };
        // (read in time that grows with the captions, not with their square: ten times the captions take well under
        // thirty times as long, where the square would take a hundred times)
        const int count = 20000;
        const std::string fewer = fileWith(count / 10), xml = fileWith(count);
        Project few = makeDefaultProject();
        QElapsedTimer took;
        took.start();
        QVERIFY(importXmlTimeline(few, fewer).ok);
        const qint64 fewMs = took.elapsed();
        Project p = makeDefaultProject();
        took.restart();
        ImportResult r = importXmlTimeline(p, xml);
        const qint64 ms = took.elapsed();
        QVERIFY2(r.ok, r.error.c_str());
        Sequence* s = p.findSequence(r.sequence);
        QVERIFY(s);
        QVERIFY2(ms < 30 * fewMs + 500, qPrintable(QStringLiteral("%1 ms for %2 captions, %3 ms for %4").arg(ms).arg(count).arg(fewMs).arg(count / 10)));
        // The captions: all of them, in order, each ending where the next starts.
        QCOMPARE(s->captionTracks.size(), size_t(1));
        const std::vector<Caption>& caps = s->captionTracks[0].captions;
        QCOMPARE(int(caps.size()), count);
        for (int i = 0; i < count; ++i) {
            QCOMPARE(caps[size_t(i)].start, FrameTime(625 + i * 4));
            QCOMPARE(caps[size_t(i)].end, FrameTime(625 + i * 4 + (i + 1 < count ? 4 : 6)));
        }
        QCOMPARE(caps.front().text, std::string("Line 0"));
        // The sound where it is heard: the L cut's for two seconds after its picture, the J cut's from two before.
        auto clipNamed = [](const Track& track, const std::string& name) -> const Clip* {
            for (const Clip& c : track.clips)
                if (c.name == name) return &c;
            return nullptr;
        };
        auto check = [&](const Sequence& seq, FrameTime leavesSound) {
            const Clip* lv = clipNamed(seq.videoTracks.at(0), "Leaves");
            const Clip* av = clipNamed(seq.videoTracks.at(0), "Arrives");
            // (read back, the sound may be a clip connected below the storyline's: on any audio track)
            const Clip *la = nullptr, *aa = nullptr;
            for (const Track& track : seq.audioTracks) {
                if (!la) la = clipNamed(track, "Leaves");
                if (!aa) aa = clipNamed(track, "Arrives");
            }
            if (!lv || !av || !la || !aa) return QStringLiteral("a clip is missing");
            if (lv->start != 0 || lv->duration != 250) return QStringLiteral("the L cut's picture at %1 for %2").arg(lv->start).arg(lv->duration);
            if (la->start != 0 || la->duration != leavesSound || std::fabs(la->sourceIn) > 1e-6)
                return QStringLiteral("the L cut's sound at %1 for %2").arg(la->start).arg(la->duration);
            if (av->start != 375 || av->duration != 250 || std::fabs(av->sourceIn - 500) > 1e-6)
                return QStringLiteral("the J cut's picture at %1 for %2").arg(av->start).arg(av->duration);
            if (aa->start != 325 || aa->duration != 300 || std::fabs(aa->sourceIn - 450) > 1e-6)
                return QStringLiteral("the J cut's sound at %1 for %2 from %3").arg(aa->start).arg(aa->duration).arg(aa->sourceIn);
            return QString();
        };
        QString why = check(*s, 300);
        QVERIFY2(why.isEmpty(), qPrintable(why));
        // The L cut's sound trimmed by a second, then written out and read back: the trim kept, the split edit written
        // with the sound as it is now (11 s), not the file's split values.
        for (Clip& c : s->audioTracks.at(0).clips)
            if (c.name == "Leaves") c.duration = 275;
        const std::string out = exportFcpXml(p, *s);
        const QRegularExpressionMatch leaves = QRegularExpression("<asset-clip [^>]*name=\"Leaves\"[^>]*>").match(QString::fromStdString(out));
        QVERIFY2(leaves.hasMatch() && leaves.captured(0).contains("audioDuration=\"11s\""), qPrintable(QString::fromStdString(out)));
        Project back = makeDefaultProject();
        ImportResult again = importXmlTimeline(back, out);
        QVERIFY2(again.ok, again.error.c_str());
        why = check(*back.findSequence(again.sequence), 275);
        QVERIFY2(why.isEmpty(), qPrintable(why));
    }

    // Nightly 2 Dec: split edits between clips side by side in the storyline. An L cut's sound running on under the next
    // clip's and a J cut's sound starting under the last clip's both play whole (FCPXML plays the two together), each
    // on a track of its own where they meet, with no "overlapping clips" trim; and a split edit's volume and pan keys,
    // in the clip's own time, land where its sound is at that time, not shifted by where its picture starts. Written
    // out, each is a split edit again (audioStart and audioDuration on its clip), and read back it is as it was.
    void fcpxmlSplitEditsBesideEachOther() {
        const std::string xml =
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<fcpxml version=\"1.11\"><resources>"
            "<format id=\"r1\" name=\"FFVideoFormat1080p25\" frameDuration=\"1/25s\" width=\"1920\" height=\"1080\"/>"
            "<asset id=\"r2\" name=\"talk\" start=\"0s\" duration=\"120s\" hasVideo=\"1\" hasAudio=\"1\" format=\"r1\" audioSources=\"1\" "
            "audioChannels=\"2\" audioRate=\"48000\"><media-rep kind=\"original-media\" src=\"file:///nonexistent/talk.mov\"/></asset>"
            "</resources><library><event name=\"Tests\"><project name=\"Split\">"
            "<sequence format=\"r1\" duration=\"30s\" tcStart=\"0s\" tcFormat=\"NDF\" audioLayout=\"stereo\" audioRate=\"48k\"><spine>"
            "<asset-clip ref=\"r2\" offset=\"0s\" name=\"Leaves\" start=\"0s\" duration=\"10s\" audioDuration=\"12s\"/>"
            "<asset-clip ref=\"r2\" offset=\"10s\" name=\"Stays\" start=\"20s\" duration=\"10s\"/>"
            "<asset-clip ref=\"r2\" offset=\"20s\" name=\"Arrives\" start=\"40s\" duration=\"10s\" audioStart=\"38s\" audioDuration=\"12s\">"
            "<adjust-volume><param name=\"amount\"><keyframeAnimation><keyframe time=\"38s\" value=\"-12dB\"/><keyframe time=\"40s\" value=\"0dB\"/>"
            "</keyframeAnimation></param></adjust-volume>"
            "<adjust-panner><param name=\"amount\"><keyframeAnimation><keyframe time=\"39s\" value=\"-50\"/><keyframe time=\"41s\" value=\"50\"/>"
            "</keyframeAnimation></param></adjust-panner></asset-clip>"
            "</spine></sequence></project></event></library></fcpxml>";
        auto soundNamed = [](const Sequence& seq, const std::string& name) -> const Clip* {
            for (const Track& track : seq.audioTracks)
                for (const Clip& c : track.clips)
                    if (c.name == name) return &c;
            return nullptr;
        };
        auto check = [&](const Sequence& seq) {
            const Clip* l = soundNamed(seq, "Leaves");
            const Clip* s = soundNamed(seq, "Stays");
            const Clip* a = soundNamed(seq, "Arrives");
            if (!l || !s || !a) return QStringLiteral("a sound is missing");
            // The L cut's sound for two seconds past its picture, under the start of the next clip's.
            if (l->start != 0 || l->duration != 300 || std::fabs(l->sourceIn) > 1e-6) return QStringLiteral("the L cut's sound at %1 for %2").arg(l->start).arg(l->duration);
            // The clip between, whole: neither cut into.
            if (s->start != 250 || s->duration != 250 || std::fabs(s->sourceIn - 500) > 1e-6)
                return QStringLiteral("the middle clip's sound at %1 for %2 from %3").arg(s->start).arg(s->duration).arg(s->sourceIn);
            // The J cut's sound from two seconds before its picture, under the end of the clip before.
            if (a->start != 450 || a->duration != 300 || std::fabs(a->sourceIn - 950) > 1e-6)
                return QStringLiteral("the J cut's sound at %1 for %2 from %3").arg(a->start).arg(a->duration).arg(a->sourceIn);
            // Its keys at 38 s and 40 s of its own time: frames 0 and 50 of its sound (not -50 and 0); the pan's at 25 and 75.
            if (!a->audio.params.count("gain_db") || !a->audio.params.count("pan")) return QStringLiteral("the J cut's keys are missing");
            const Param& g = a->audio.params.at("gain_db");
            const Param& pn = a->audio.params.at("pan");
            if (g.keys.size() != 2 || g.keys[0].time() != 0 || g.keys[1].time() != 50 || std::fabs(g.keys[0].v + 12) > 1e-6 || std::fabs(g.keys[1].v) > 1e-6)
                return QStringLiteral("the J cut's volume keys at %1 and %2").arg(g.keys.empty() ? -1 : g.keys[0].time()).arg(g.keys.size() < 2 ? -1 : g.keys[1].time());
            if (pn.keys.size() != 2 || pn.keys[0].time() != 25 || pn.keys[1].time() != 75 || std::fabs(pn.keys[0].v + 0.5) > 1e-6 || std::fabs(pn.keys[1].v - 0.5) > 1e-6)
                return QStringLiteral("the J cut's pan keys at %1 and %2").arg(pn.keys.empty() ? -1 : pn.keys[0].time()).arg(pn.keys.size() < 2 ? -1 : pn.keys[1].time());
            // Where two sounds meet they are on different tracks.
            for (const Track& track : seq.audioTracks)
                for (size_t i = 1; i < track.clips.size(); ++i)
                    if (track.clips[i - 1].end() > track.clips[i].start) return QStringLiteral("sounds overlap on %1").arg(QString::fromStdString(track.name));
            return QString();
        };
        Project p = makeDefaultProject();
        ImportResult r = importXmlTimeline(p, xml);
        QVERIFY2(r.ok, r.error.c_str());
        for (const std::string& w : r.warnings) QVERIFY2(w.find("Overlapping") == std::string::npos, w.c_str());
        Sequence* s = p.findSequence(r.sequence);
        QVERIFY(s);
        QString why = check(*s);
        QVERIFY2(why.isEmpty(), qPrintable(why));
        // The pictures meet as cuts on the first track.
        QCOMPARE(s->videoTracks.at(0).clips.size(), size_t(3));
        // Written out, each split edit is one element of the storyline again, its sound's stretch as audioStart and
        // audioDuration in the clip's own time (not a sound connected below), with its keys in that time.
        const std::string out = exportFcpXml(p, *s);
        const QString text = QString::fromStdString(out);
        const auto element = [&](const char* name) {
            const QRegularExpression re(QStringLiteral("<asset-clip [^>]*name=\"%1\"[^>]*>").arg(QLatin1String(name)));
            QStringList all;
            for (auto it = re.globalMatch(text); it.hasNext();) all << it.next().captured(0);
            return all;
        };
        QCOMPARE(text.count(QStringLiteral("name=\"Leaves\"")), 1);
        QCOMPARE(text.count(QStringLiteral("name=\"Arrives\"")), 1);
        QCOMPARE(text.count(QStringLiteral("name=\"Stays\"")), 1);
        const QStringList l = element("Leaves"), st = element("Stays"), a = element("Arrives");
        QVERIFY2(l.size() == 1 && !l[0].contains("lane=") && l[0].contains("audioStart=\"0s\"") && l[0].contains("audioDuration=\"12s\""), qPrintable(text));
        QVERIFY2(st.size() == 1 && !st[0].contains("audioStart") && !st[0].contains("audioDuration"), qPrintable(text));
        QVERIFY2(a.size() == 1 && !a[0].contains("lane=") && a[0].contains("audioStart=\"38s\"") && a[0].contains("audioDuration=\"12s\""), qPrintable(text));
        QVERIFY2(text.contains("<keyframe time=\"38s\" value=\"-12dB\"/>") && text.contains("<keyframe time=\"40s\" value=\"0dB\"/>"), qPrintable(text));
        // Read back, every sound on the track it had and as it was, and written out again, the same file.
        Project back = makeDefaultProject();
        ImportResult again = importXmlTimeline(back, out);
        QVERIFY2(again.ok, again.error.c_str());
        for (const std::string& w : again.warnings) QVERIFY2(w.find("Overlapping") == std::string::npos, w.c_str());
        const Sequence& bs = *back.findSequence(again.sequence);
        why = check(bs);
        QVERIFY2(why.isEmpty(), qPrintable(why + "\n" + text));
        QCOMPARE(bs.audioTracks.size(), s->audioTracks.size());
        for (size_t i = 0; i < s->audioTracks.size(); ++i) {
            QCOMPARE(bs.audioTracks[i].clips.size(), s->audioTracks[i].clips.size());
            for (size_t k = 0; k < s->audioTracks[i].clips.size(); ++k) {
                const Clip &x = s->audioTracks[i].clips[k], &y = bs.audioTracks[i].clips[k];
                QVERIFY(x.name == y.name && x.start == y.start && x.duration == y.duration && x.sourceIn == y.sourceIn);
                QVERIFY(x.audio.params == y.audio.params);
                QVERIFY(x.linkGroup && y.linkGroup);  // (still tied to its picture)
            }
        }
        QCOMPARE(exportFcpXml(back, bs), out);
    }

    void fcpxml115CarriedThrough() {
        // A 1.15 file with natural motion blur, a semantic mask and the flags attribute reads with motion blur on, and
        // writes back the mask and the flags equal in canonical XML; the report names the filter Montage did not use, by
        // clip; a connected clip keeps its parent through a round trip.
        Project p = makeDefaultProject();
        const std::string fixture = readData("interchange/final-cut-115.fcpxml");
        ImportResult r = importXmlTimeline(p, fixture);
        QVERIFY2(r.ok, r.error.c_str());
        auto said = [&](const char* a, const char* b) {
            return std::any_of(r.warnings.begin(), r.warnings.end(), [&](const std::string& w) { return w.find(a) != std::string::npos && w.find(b) != std::string::npos; });
        };
        std::string report;
        for (const std::string& w : r.warnings) report += w + "\n";
        QVERIFY2(said("Gaussian Blur", "Street"), report.c_str());
        QVERIFY2(said("passthrough", "Interview"), report.c_str());
        const Sequence& s = *p.findSequence(r.sequence);
        QCOMPARE(s.fps, (Rational{25, 1}));
        const Clip& street = s.videoTracks.at(0).clips.at(0);
        QCOMPARE(street.name, std::string("Street"));
        const auto blur = std::find_if(street.effects.begin(), street.effects.end(), [](const Effect& e) { return e.type == "motion_blur"; });
        QVERIFY(blur != street.effects.end() && blur->enabled);
        QVERIFY(std::fabs(blur->p("shutter", 0) - 270) < 1e-9);
        const Clip& slow = s.videoTracks.at(0).clips.at(2);
        QCOMPARE(int(slow.timing.p("sampling", 0)), 2);
        QVERIFY(std::any_of(slow.effects.begin(), slow.effects.end(), [](const Effect& e) { return e.type == "motion_blur"; }));
        QVERIFY(std::fabs(slow.speed - 0.5) < 1e-6);
        const Clip& interview = s.videoTracks.at(0).clips.at(1);
        const Param& pos = interview.motion.params.at("pos_x");
        QCOMPARE(pos.keys.size(), size_t(4));
        QVERIFY(pos.keys[0].interp == Interp::Hold && pos.keys[1].interp == Interp::Linear && pos.keys[2].interp == Interp::Bezier);
        QVERIFY(std::fabs(pos.keys[2].v - 20 * 1080 / 100.0) < 1e-6);
        QCOMPARE(s.audioTracks.at(0).clips.at(0).role, std::string("Dialogue.boom"));
        const Clip& cutaway = s.videoTracks.at(1).clips.at(0);
        QCOMPARE(cutaway.start, FrameTime(9 * 25));  // under Street, connected to Interview

        // Written back: the same mask and flags, the filter's effect named again, the cutaway inside Interview.
        auto canon = [](QDomElement e, const QDomDocument& doc) {
            std::map<QString, QString> uid;
            for (QDomElement x = doc.documentElement().firstChildElement("resources").firstChildElement("effect"); !x.isNull(); x = x.nextSiblingElement("effect"))
                uid[x.attribute("id")] = x.attribute("uid");
            QDomDocument d;
            d.appendChild(d.importNode(e, true));
            QList<QDomElement> all{d.documentElement()};
            for (qsizetype i = 0; i < all.size(); ++i)
                for (QDomElement x = all[i].firstChildElement(); !x.isNull(); x = x.nextSiblingElement()) all << x;
            for (QDomElement& x : all)
                if (x.hasAttribute("ref")) x.setAttribute("ref", uid[x.attribute("ref")]);
            return canonicalXml(d.toString(-1).toStdString());
        };
        auto find = [](const QDomDocument& d, const char* tag, const char* name) {
            const QDomNodeList all = d.elementsByTagName(tag);
            for (int i = 0; i < all.size(); ++i)
                if (all.at(i).toElement().attribute("name") == name) return all.at(i).toElement();
            return QDomElement();
        };
        QDomDocument in, out;
        QVERIFY(in.setContent(QByteArray::fromStdString(fixture)));
        const std::string xml = exportFcpXml(p, s);
        QVERIFY(out.setContent(QByteArray::fromStdString(xml)));
        const QDomElement a = find(in, "video", "Street"), b = find(out, "video", "Street");
        QVERIFY(!b.isNull());
        QCOMPARE(b.attribute("flags"), QString("1"));
        const std::string maskIn = canon(a.firstChildElement("filter-video-mask"), in), maskOut = canon(b.firstChildElement("filter-video-mask"), out);
        QVERIFY(!maskIn.empty());
        QCOMPARE(maskOut, maskIn);
        QCOMPARE(canon(b.firstChildElement("adjust-natural-motion-blur"), out), canon(a.firstChildElement("adjust-natural-motion-blur"), in));
        const QDomElement iv = find(out, "asset-clip", "Interview");
        QCOMPARE(iv.attribute("flags"), QString("1"));
        QCOMPARE(iv.attribute("audioRole"), QString("dialogue.boom"));
        QVERIFY(!find(out, "asset-clip", "Cutaway").isNull() || !find(out, "video", "Cutaway").isNull());
        QDomElement cut = find(out, "video", "Cutaway");
        if (cut.isNull()) cut = find(out, "asset-clip", "Cutaway");
        QCOMPARE(cut.parentNode().toElement().attribute("name"), QString("Interview"));
        QCOMPARE(cut.attribute("flags"), QString("1"));
        QCOMPARE(find(out, "video", "Slow").firstChildElement("timeMap").attribute("frameSampling"), QString("vsa-motion-blur"));
        // Read again, written again: the cutaway still in Interview.
        ImportResult again = importXmlTimeline(p, xml);
        QVERIFY2(again.ok, again.error.c_str());
        QDomDocument twice;
        QVERIFY(twice.setContent(QByteArray::fromStdString(exportFcpXml(p, *p.findSequence(again.sequence)))));
        cut = find(twice, "video", "Cutaway");
        QCOMPARE(cut.parentNode().toElement().attribute("name"), QString("Interview"));
        // As 1.10: none of 1.15's own (flags, the semantic mask, natural motion blur).
        const std::string old = exportFcpXml(p, *p.findSequence(r.sequence), "1.10");  // (`s` may have moved since)
        QVERIFY(old.find("flags=") == std::string::npos);
        QVERIFY(old.find("mask-semantic") == std::string::npos);
        QVERIFY(old.find("adjust-natural-motion-blur") == std::string::npos);
        QVERIFY(old.find("vsa-motion-blur") == std::string::npos);

        // Every FCPXML fixture already in the tests reads as before: no element carried, no transform, level or role.
        for (const char* name : {"interchange/final-cut.fcpxml", "interchange/final-cut-angles.fcpxml", "interchange/final-cut-multicam.fcpxml"}) {
            Project q = makeDefaultProject();
            ImportResult rq = importXmlTimeline(q, readData(name));
            QVERIFY2(rq.ok, name);
            for (const std::string& w : rq.warnings) QVERIFY2(w.find("not used") == std::string::npos, w.c_str());
            const Effect transform = makeEffect("transform", 0), volume = makeEffect("volume", 0);
            for (const Sequence& sq : q.sequences)
                for (const auto* list : {&sq.videoTracks, &sq.audioTracks})
                    for (const Track& t : *list)
                        for (const Clip& c : t.clips) {
                            // (only a connected clip's parent, and attributes such as tcFormat written back as they were)
                            for (const auto& [k, v] : c.foreign) {
                                QVERIFY2(k == "fcpxml-parent" || k == "fcpxml", k.c_str());
                                if (k == "fcpxml") QVERIFY2(v.find("<res/><el/>") != std::string::npos, v.c_str());
                            }
                            QVERIFY2(c.role.empty() && c.blendMode == "normal" && c.effects.empty(), name);
                            for (const auto& [k, v] : transform.params) QVERIFY2(!c.motion.params.count(k) || c.motion.params.at(k) == v, k.c_str());
                            for (const auto& [k, v] : volume.params) QVERIFY2(!c.audio.params.count(k) || c.audio.params.at(k) == v, k.c_str());
                        }
        }
    }

    void interchangeReviewFixes() {
        Project p = makeDefaultProject();
        auto addMedia = [&](const char* name, bool video, bool audio) {
            MediaItem m;
            m.id = p.newId();
            m.kind = video ? MediaKind::Video : MediaKind::Audio;
            m.name = name;
            m.path = std::string("/nonexistent/") + name;
            m.duration = 20.0;
            m.width = 1920;
            m.height = 1080;
            m.fps = {30, 1};
            m.hasVideo = video;
            m.hasAudio = audio;
            p.media.push_back(m);
            return m.id;
        };
        const Id camA = addMedia("CamA.mov", true, true), camB = addMedia("CamB.mov", true, true);
        std::string err;
        const Id mcMedia = makeMulticam(p, {camA, camB}, {0.0, 0.0}, "Pair", &err);
        QVERIFY2(mcMedia, err.c_str());
        Sequence& s = *p.active();
        QVERIFY(edit::placeMedia(p, s, mcMedia, 0, 0, 120, V1, A1, false).ok);
        QVERIFY(edit::switchAngle(p, s, trackAt(s, V1)->clips.at(0).id, 1, 60, true, true).ok);
        // A dissolve at the angle switch, picture and sound.
        for (TrackRef ref : {V1, A1}) {
            Track& t = *trackAt(s, ref);
            Transition tr;
            tr.id = p.newId();
            tr.type = ref.kind == TrackKind::Video ? "cross_dissolve" : "crossfade";
            tr.clipA = t.clips.at(0).id;
            tr.clipB = t.clips.at(1).id;
            tr.duration = 10;
            t.transitions.push_back(tr);
        }
        // Flattening keeps the dissolves (between the pieces now) and works on locked tracks too.
        trackAt(s, V1)->locked = true;
        Sequence flat = flattenedMulticam(p, s);
        QCOMPARE(trackAt(flat, V1)->clips.size(), size_t(2));
        QCOMPARE(trackAt(flat, A1)->clips.size(), size_t(2));
        QCOMPARE(trackAt(flat, V1)->clips[0].mediaId, camA);
        QCOMPARE(trackAt(flat, A1)->clips[1].mediaId, camB);
        QVERIFY(trackAt(flat, V1)->locked);
        for (TrackRef ref : {V1, A1}) {
            const Track& t = *trackAt(flat, ref);
            QCOMPARE(t.transitions.size(), size_t(1));
            QCOMPARE(t.transitions[0].clipA, t.clips[0].id);
            QCOMPARE(t.transitions[0].clipB, t.clips[1].id);
        }
        QVERIFY(exportEdl(p, s).find("D    010") != std::string::npos);
        trackAt(s, V1)->locked = false;

        // A multicam clip at twice the speed stays one; FCPXML writes its timeMap before the mc-source, OTIO and FCP 7
        // XML nest only the angle it shows.
        Clip& fast = trackAt(s, V1)->clips[0];
        fast.speed = 2;
        for (Id other : edit::linkedClips(s, fast.id)) edit::clipById(s, other)->speed = 2;
        const std::string fcpx = exportFcpXml(p, s);
        const size_t mc = fcpx.find("<mc-clip ");
        QVERIFY(mc != std::string::npos);
        const size_t tm = fcpx.find("<timeMap", mc), src = fcpx.find("<mc-source", mc);
        QVERIFY(tm != std::string::npos && src != std::string::npos && tm < src);
        const QJsonObject otio = QJsonDocument::fromJson(QByteArray::fromStdString(exportOtio(p, s))).object();
        const QJsonObject stack = otio["tracks"].toObject()["children"].toArray()[0].toObject()["children"].toArray()[0].toObject();
        QCOMPARE(stack["OTIO_SCHEMA"].toString(), QString("Stack.1"));
        QCOMPARE(stack["children"].toArray().size(), 1);  // angle A alone, not both cameras stacked
        QCOMPARE(stack["children"].toArray()[0].toObject()["children"].toArray()[0].toObject()["name"].toString(), QString("CamA.mov"));
        const std::string fcp7 = exportFcp7Xml(p, s);
        QVERIFY(fcp7.find("CamA.mov") != std::string::npos);
        fast.speed = 1;
        for (Id other : edit::linkedClips(s, fast.id)) edit::clipById(s, other)->speed = 1;

        // Sound on its own (a J-cut: not carried with the picture) playing the mix takes the angle its picture shows.
        Clip& late = trackAt(s, A1)->clips[1];
        late.audioAngle = -1;
        late.start += 3;
        late.duration -= 3;
        late.sourceIn += 3;
        std::string again = exportFcpXml(p, s);
        const size_t lane = again.find("lane=\"-1\"");
        QVERIFY(lane != std::string::npos);
        const size_t heard = again.find("<mc-source", lane);
        QVERIFY(heard != std::string::npos && heard - lane < 400);
        QVERIFY2(again.substr(heard, 60).find("angleID=\"angle-2\" srcEnable=\"audio\"") != std::string::npos, again.substr(heard, 60).c_str());

        // A compound clip cut in two reads back from OTIO with its tracks once, not twice.
        Sequence inner = makeSequence(p, "Inner", 1920, 1080, {30, 1}, 1, 1);
        {
            Clip v = makeClip(p, *p.findMedia(camA), TrackKind::Video, inner), a = makeClip(p, *p.findMedia(camA), TrackKind::Audio, inner);
            v.duration = a.duration = 90;
            inner.videoTracks[0].clips.push_back(v);
            inner.audioTracks[0].clips.push_back(a);
        }
        MediaItem cm;
        cm.id = p.newId();
        cm.kind = MediaKind::Sequence;
        cm.name = "Inner";
        cm.sequenceId = inner.id;
        cm.hasVideo = cm.hasAudio = true;
        cm.fps = {30, 1};
        cm.duration = 3;
        p.sequences.push_back(inner);
        p.media.push_back(cm);
        Sequence& s2 = *p.active();
        removeClips(p, s2, expandLinks(s2, {trackAt(s2, V1)->clips[0].id, trackAt(s2, V1)->clips[1].id}), false);
        QVERIFY(edit::placeMedia(p, s2, cm.id, 0, 0, 90, V1, A1, false).ok);
        QVERIFY(edit::razorAll(p, s2, 45).ok);
        QCOMPARE(trackAt(s2, V1)->clips.size(), size_t(2));
        Project q = makeDefaultProject();
        ImportResult r = importOtio(q, exportOtio(p, s2));
        QVERIFY2(r.ok, r.error.c_str());
        const Sequence& back = *q.findSequence(r.sequence);
        const MediaItem* nm = q.findMedia(trackAt(back, V1)->clips.at(0).mediaId);
        QVERIFY(nm && nm->kind == MediaKind::Sequence);
        const Sequence* ns = q.findSequence(nm->sequenceId);
        QCOMPARE(ns->videoTracks.size(), size_t(1));
        QCOMPARE(ns->audioTracks.size(), size_t(1));
        // An OTIO Stack with no range (OTIO's default) shows all of its timeline.
        const char* bare =
            "{\"OTIO_SCHEMA\":\"Timeline.1\",\"name\":\"T\",\"global_start_time\":{\"OTIO_SCHEMA\":\"RationalTime.1\",\"rate\":25,\"value\":0},"
            "\"tracks\":{\"OTIO_SCHEMA\":\"Stack.1\",\"children\":[{\"OTIO_SCHEMA\":\"Track.1\",\"kind\":\"Video\",\"name\":\"V1\",\"children\":["
            "{\"OTIO_SCHEMA\":\"Stack.1\",\"name\":\"Nest\",\"source_range\":null,\"children\":[{\"OTIO_SCHEMA\":\"Track.1\",\"kind\":\"Video\",\"children\":["
            "{\"OTIO_SCHEMA\":\"Clip.2\",\"name\":\"a\",\"source_range\":{\"OTIO_SCHEMA\":\"TimeRange.1\",\"start_time\":{\"OTIO_SCHEMA\":\"RationalTime.1\",\"rate\":25,\"value\":0},"
            "\"duration\":{\"OTIO_SCHEMA\":\"RationalTime.1\",\"rate\":25,\"value\":50}},\"media_reference\":{\"OTIO_SCHEMA\":\"ExternalReference.1\",\"target_url\":\"file:///x/a.mov\"}}]}]},"
            "{\"OTIO_SCHEMA\":\"Clip.2\",\"name\":\"b\",\"source_range\":{\"OTIO_SCHEMA\":\"TimeRange.1\",\"start_time\":{\"OTIO_SCHEMA\":\"RationalTime.1\",\"rate\":25,\"value\":0},"
            "\"duration\":{\"OTIO_SCHEMA\":\"RationalTime.1\",\"rate\":25,\"value\":10}},\"media_reference\":{\"OTIO_SCHEMA\":\"ExternalReference.1\",\"target_url\":\"file:///x/b.mov\"}}"
            "]}]}}";
        Project q2 = makeDefaultProject();
        ImportResult r2 = importOtio(q2, bare);
        QVERIFY2(r2.ok, r2.error.c_str());
        const auto& vc = trackAt(*q2.findSequence(r2.sequence), V1)->clips;
        QCOMPARE(vc.size(), size_t(2));
        QCOMPARE(vc[0].duration, FrameTime(50));
        QCOMPARE(vc[1].start, FrameTime(50));

        // Final Cut angles: a recorder connected inside an angle gets a track of its own, a dissolve inside the second
        // angle stays on its track, a picture-only angle chosen for sound gives no sound, an unknown angle is reported.
        Project f = makeDefaultProject();
        ImportResult rf = importXmlTimeline(f, readData("interchange/final-cut-angles.fcpxml"));
        QVERIFY2(rf.ok, rf.error.c_str());
        bool warnedAngle = false;
        for (const std::string& w : rf.warnings) {
            QVERIFY2(w.find("Overlapping") == std::string::npos, w.c_str());
            warnedAngle |= w.find("angles its multicam does not have") != std::string::npos;
        }
        QVERIFY(warnedAngle);
        const Sequence& fs = *f.findSequence(rf.sequence);
        const Sequence* fm = f.findSequence(f.findMedia(trackAt(fs, V1)->clips.at(0).mediaId)->sequenceId);
        QVERIFY(fm && fm->multicam);
        QCOMPARE(angleNames(*fm), (std::vector<std::string>{"Cam A", "Cam B", "GoPro"}));
        QCOMPARE(fm->audioTracks.size(), size_t(3));
        QCOMPARE(fm->audioTracks[2].name, std::string("Cam A (connected)"));
        QCOMPARE(f.findMedia(fm->audioTracks[2].clips.at(0).mediaId)->name, std::string("ZOOM_A"));
        QCOMPARE(fm->audioTracks[0].clips.at(0).duration, FrameTime(1000));
        QCOMPARE(fm->videoTracks[1].transitions.size(), size_t(1));
        QCOMPARE(trackAt(fs, V1)->clips[0].angle, 2);
        QCOMPARE(trackAt(fs, V1)->clips[1].angle, 0);
        const auto& fa = trackAt(fs, A1)->clips;
        QCOMPARE(fa.size(), size_t(1));  // the GoPro part is silent
        QCOMPARE(fa[0].start, FrameTime(100));
        QCOMPARE(fa[0].audioAngle, -1);
    }

    void ascCdlAndAle() {
        // The CDL maths, v1.2: slope, offset, clamp, power; saturation about Rec. 709 luma, clamped.
        Cdl g;
        g.slope[0] = 1.2;
        g.offset[1] = -0.05;
        g.power[2] = 1.5;
        g.saturation = 0.8;
        float r = 0.5f, gr = 0.4f, b = 0.3f;
        applyCdl(g, r, gr, b);
        const double R = 0.6, G = 0.35, B = std::pow(0.3, 1.5);
        const double Y = 0.2126 * R + 0.7152 * G + 0.0722 * B;
        QVERIFY(std::fabs(r - (Y + 0.8 * (R - Y))) < 1e-5 && std::fabs(gr - (Y + 0.8 * (G - Y))) < 1e-5 && std::fabs(b - (Y + 0.8 * (B - Y))) < 1e-5);
        Cdl hot;
        hot.slope[0] = 3;
        hot.offset[1] = -0.5;
        hot.power[1] = 0.5;  // a negative base would be NaN without the clamp
        r = 0.5f, gr = 0.2f, b = 0.25f;
        applyCdl(hot, r, gr, b);
        QCOMPARE(r, 1.0f);
        QCOMPARE(gr, 0.0f);
        QCOMPARE(b, 0.25f);
        QVERIFY(Cdl{}.identity() && !g.identity());
        // As EDLs and ALEs carry it.
        QCOMPARE(cdlSopText(g), std::string("(1.200000 1.000000 1.000000)(0.000000 -0.050000 0.000000)(1.000000 1.000000 1.500000)"));
        Cdl back;
        QVERIFY(parseCdlSop(cdlSopText(g), back));
        back.saturation = 0.8;
        QVERIFY(back.sameGrade(g));
        QVERIFY(parseCdlSop(" ( 0.9 1 1.1 ) (0 0 0)(1 1 1) ", back) && back.slope[0] == 0.9 && back.slope[2] == 1.1);
        QVERIFY(!parseCdlSop("(1 1)(0 0 0)(1 1 1)", back) && !parseCdlSop("hello", back));
        // .cc, .ccc and .cdl files; CDL 1.0's SATNode; a description; one value for three.
        const std::string cc = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<ColorCorrection id=\"A001C003\" xmlns=\"urn:ASC:CDL:v1.01\"><Description>day ext</Description>\n"
            "<SOPNode><Slope>1.1 1.0 0.9</Slope><Offset>0.01 0 -0.01</Offset><Power>1 1 1</Power></SOPNode>\n"
            "<SatNode><Saturation>1.2</Saturation></SatNode></ColorCorrection>";
        std::vector<Cdl> got = parseCdlXml(cc);
        QCOMPARE(got.size(), size_t(1));
        QCOMPARE(got[0].id, std::string("A001C003"));
        QCOMPARE(got[0].description, std::string("day ext"));
        QCOMPARE(got[0].slope[2], 0.9);
        QCOMPARE(got[0].offset[0], 0.01);
        QCOMPARE(got[0].saturation, 1.2);
        const std::string ccc = "<ColorCorrectionCollection xmlns=\"urn:ASC:CDL:v1.01\">\n"
            "<ColorCorrection id=\"one\"><SOPNode><Slope>2</Slope><Offset>0 0 0</Offset><Power>1 1 1</Power></SOPNode></ColorCorrection>\n"
            "<ColorCorrection id=\"two\"><SOPNode><Slope>1 1 1</Slope><Offset>0 0 0</Offset><Power>1 1 1</Power></SOPNode><SATNode><Saturation>0</Saturation></SATNode></ColorCorrection>\n"
            "</ColorCorrectionCollection>";
        got = parseCdlXml(ccc);
        QCOMPARE(got.size(), size_t(2));
        QCOMPARE(got[0].slope[1], 2.0);
        QCOMPARE(got[1].id, std::string("two"));
        QCOMPARE(got[1].saturation, 0.0);
        std::string err;
        QVERIFY(parseCdlXml("<ColorDecisionList/>", &err).empty() && !err.empty());
        QVERIFY(parseCdlXml("not xml", &err).empty());
        QVERIFY(parseCdlXml("<ColorCorrection><SOPNode><Slope>a b c</Slope></SOPNode></ColorCorrection>", &err).empty());
        // Written and read back, in each form.
        g.id = "A001C001";
        Cdl h = got[0];
        for (CdlFormat f : {CdlFormat::Cc, CdlFormat::Ccc, CdlFormat::Cdl}) {
            const std::string xml = writeCdlXml(f == CdlFormat::Cc ? std::vector<Cdl>{g} : std::vector<Cdl>{g, h}, f);
            QVERIFY(xml.find("urn:ASC:CDL:v1.01") != std::string::npos);
            const std::vector<Cdl> again = parseCdlXml(xml);
            QCOMPARE(again.size(), f == CdlFormat::Cc ? size_t(1) : size_t(2));
            QVERIFY(again[0].sameGrade(g) && again[0].id == "A001C001");
        }
        QVERIFY(writeCdlXml({g}, CdlFormat::Cdl).find("<ColorDecision>") != std::string::npos);
        QCOMPARE(cdlFormatFor("/x/look.CC"), CdlFormat::Cc);
        QCOMPARE(cdlFormatFor("/x/all.ccc"), CdlFormat::Ccc);

        // An ALE as the lab sends it: CRLF, trailing tabs, a column left off one row.
        const std::string ale =
            "Heading\r\nFIELD_DELIM\tTABS\r\nVIDEO_FORMAT\t1080\r\nAUDIO_FORMAT\t48khz\r\nFPS\t23.976\r\n\r\n"
            "Column\r\nName\tTracks\tStart\tEnd\tTape\tSource File\tScene\tTake\tComments\tASC_SOP\tASC_SAT\t\r\n\r\n"
            "Data\r\n"
            "A001C001_250101_R1AB\tVA1A2\t10:00:00:00\t10:00:10:00\t\tA001C001_250101_R1AB.mov\t12A\t3\tcircled\t(1.1 1.0 0.9)(0.0 0.0 0.01)(1.0 1.0 1.0)\t0.9\t\r\n"
            "B-cam\tV\t01:00:00:00\t01:00:05:00\tB001\t\t12A\t4\r\n"
            "Mystery\tV\t02:00:00:00\t02:00:01:00\tX\tnothing.mov\t1\t1\t\t\t\r\n";
        AleTable t;
        QVERIFY(parseAle(ale, t, &err));
        QCOMPARE(t.fps(), (Rational{24000, 1001}));
        QCOMPARE(t.rows.size(), size_t(3));
        QCOMPARE(t.value(0, "source file"), std::string("A001C001_250101_R1AB.mov"));
        QCOMPARE(t.value(1, "ASC_SOP"), std::string());
        QVERIFY(!parseAle("Name\tTracks\nfoo\tV\n", t, &err));
        QVERIFY(parseAle(ale, t));
        // Onto a project: by file, by tape and start timecode; a row with no media reported.
        Project p = makeDefaultProject();
        auto addMedia = [&](const char* name, const char* path, double tc) {
            MediaItem m;
            m.id = p.newId();
            m.kind = MediaKind::Video;
            m.name = name;
            m.path = path;
            m.duration = 10;
            m.width = 1920;
            m.height = 1080;
            m.fps = {24000, 1001};
            m.hasVideo = m.hasAudio = true;
            m.channels = 2;
            m.timecode = tc;
            p.media.push_back(m);
            return m.id;
        };
        const Id a = addMedia("A001C001_250101_R1AB.mov", "/cards/A001/A001C001_250101_R1AB.mov", 36036.0);
        const Id bc = addMedia("Interview B", "/cards/B001/B001C007.mov", 3603.6);
        p.findMedia(bc)->metadata["tape"] = "B001";
        Sequence& s = *p.active();
        QVERIFY(edit::placeMedia(p, s, a, 0, 0, 48, V1, A1, false).ok);
        QVERIFY(edit::placeMedia(p, s, a, 48, 100, 148, V1, A1, false).ok);
        const AleImport ar = applyAle(p, t, true);
        QCOMPARE(ar.rows, 3);
        QCOMPARE(ar.matched.size(), size_t(2));
        QCOMPARE(ar.unmatched, std::vector<std::string>{"Mystery"});
        QCOMPARE(ar.cdls, 1);
        QCOMPARE(ar.clips, 2);  // both clips of A, picture only
        const MediaItem& ma = *p.findMedia(a);
        QCOMPARE(ma.metadata.at("scene"), std::string("12A"));
        QCOMPARE(ma.metadata.at("take"), std::string("3"));
        QCOMPARE(ma.metadata.at("comment"), std::string("circled"));
        QVERIFY(!ma.metadata.count("tape"));  // empty cells change nothing
        QCOMPARE(p.findMedia(bc)->metadata.at("take"), std::string("4"));
        Cdl mc, cc0;
        QVERIFY(mediaCdl(ma, mc) && mc.slope[0] == 1.1 && mc.offset[2] == 0.01 && mc.saturation == 0.9);
        QVERIFY(!mediaCdl(*p.findMedia(bc), mc));
        QVERIFY(clipCdl(trackAt(s, V1)->clips.at(1), 50, cc0) && cc0.sameGrade(mc));
        QVERIFY(!clipCdl(trackAt(s, A1)->clips.at(0), 0, cc0));
        // An ALE of the media, read back into a fresh copy: the same log and CDL.
        const AleTable out = aleFromMedia(p, {a, bc}, {24000, 1001});
        const std::string text = writeAle(out);
        QVERIFY(text.find("FPS\t23.976") != std::string::npos);
        AleTable in;
        QVERIFY(parseAle(text, in));
        QCOMPARE(in.value(0, "Start"), std::string("10:00:00:00"));
        QCOMPARE(in.value(0, "End"), std::string("10:00:10:00"));  // 10 s, the frame after the last
        QCOMPARE(in.value(0, "Tracks"), std::string("VA1A2"));
        QCOMPARE(in.value(1, "Tape"), std::string("B001"));
        QCOMPARE(in.value(1, "Start"), std::string("01:00:00:00"));
        QCOMPARE(in.value(0, "ASC_SOP"), cdlSopText(mc));
        QCOMPARE(in.value(1, "ASC_SOP"), std::string());
        Project fresh = p;
        for (MediaItem& m : fresh.media) m.metadata.clear();
        fresh.findMedia(bc)->metadata["tape"] = "B001";
        const AleImport r2 = applyAle(fresh, in, false);
        QCOMPARE(r2.matched.size(), size_t(2));
        QCOMPARE(r2.clips, 0);
        QCOMPARE(fresh.findMedia(a)->metadata.at("scene"), std::string("12A"));
        QVERIFY(mediaCdl(*fresh.findMedia(a), cc0) && cc0.sameGrade(mc));

        // EDLs carry a clip's CDL as *ASC_SOP and *ASC_SAT and read it back.
        const std::string edl = exportEdl(p, s);
        QVERIFY(edl.find("*ASC_SOP (1.100000 1.000000 0.900000)(0.000000 0.000000 0.010000)(1.000000 1.000000 1.000000)\n*ASC_SAT 0.900000") != std::string::npos);
        Project q = makeDefaultProject();
        ImportResult ir = importEdl(q, edl, s.fps);
        QVERIFY2(ir.ok, ir.error.c_str());
        Cdl fromEdl;
        QVERIFY(clipCdl(trackAt(*q.findSequence(ir.sequence), V1)->clips.at(1), 0, fromEdl) && fromEdl.sameGrade(mc));
        QVERIFY(!clipCdl(trackAt(*q.findSequence(ir.sequence), A1)->clips.at(0), 0, fromEdl));
        // Setting a CDL replaces the clip's, put first (before a transform out of the camera's log).
        Clip& c0 = trackAt(s, V1)->clips[0];
        c0.effects.clear();
        c0.effects.push_back(makeEffect(p, "color_space_transform"));
        c0.effects.push_back(makeEffect(p, "lut"));
        setClipCdl(p, c0, g);
        setClipCdl(p, c0, h);
        QCOMPARE(c0.effects.size(), size_t(3));
        QCOMPARE(c0.effects[0].type, std::string("cdl"));
        QVERIFY(clipCdl(c0, 0, cc0) && cc0.sameGrade(h));
    }

    void filmCounts() {
        // Feet and frames: 16 frames a foot of 35 mm 4-perf, 64 frames in 3 feet of 3-perf, 40 a foot of 16 mm.
        const FilmGauge& four = filmGauge("35mm-4perf");
        const FilmGauge& three = filmGauge("35mm-3perf");
        const FilmGauge& sixteen = filmGauge("16mm");
        QCOMPARE(formatFeetFrames(0, four), std::string("0+00"));
        QCOMPARE(formatFeetFrames(16, four), std::string("1+00"));
        QCOMPARE(formatFeetFrames(1447, four), std::string("90+07"));
        QCOMPARE(formatFeetFrames(-3, four), std::string("-0+03"));
        QCOMPARE(formatFeetFrames(40, sixteen), std::string("1+00"));
        QCOMPARE(formatFeetFrames(65, filmGauge("65mm-5perf")), std::string("5+01.0"));
        // 3-perf frames start on another perforation of each foot, the pattern coming round every 64 frames.
        QCOMPARE(formatFeetFrames(21, three), std::string("0+21.0"));
        QCOMPARE(formatFeetFrames(22, three), std::string("1+00.2"));
        QCOMPARE(formatFeetFrames(43, three), std::string("2+00.1"));
        QCOMPARE(formatFeetFrames(64, three), std::string("3+00.0"));
        QCOMPARE(formatFeetFrames(64 * 7 + 22, three), std::string("22+00.2"));
        for (const FilmGauge& g : filmGauges())
            for (int64_t f = -70; f < 400; ++f) {
                int64_t back = 0;
                QVERIFY2(parseFeetFrames(formatFeetFrames(f, g), g, back) && back == f, g.id);
            }
        int64_t f = 0;
        QVERIFY(parseFeetFrames("12", four, f) && f == 192);
        QVERIFY(!parseFeetFrames("1+16", four, f));    // past the foot
        QVERIFY(!parseFeetFrames("1+00.1", three, f));  // between frames
        QVERIFY(!parseFeetFrames("1+05x", four, f) && !parseFeetFrames("", four, f) && !parseFeetFrames("+3", four, f));

        // Key numbers: a count every foot of 35 mm (64 perforations), every half foot of 16 mm (20 frames).
        FilmNumber k;
        QVERIFY(parseFilmNumber("KJ 23 1234 5678+05", four, k));
        QCOMPARE(k.prefix, std::string("KJ 23 1234"));
        QCOMPARE(k.count, int64_t(5678));
        QCOMPARE(k.perfs, 20);
        QCOMPARE(formatFilmNumber(advanceFilmNumber(k, 11, four), four), std::string("KJ 23 1234 5679+00"));
        QCOMPARE(formatFilmNumber(advanceFilmNumber(k, -6, four), four), std::string("KJ 23 1234 5677+15"));
        QCOMPARE(filmNumberFrames(k, advanceFilmNumber(k, 1000, four), four), std::optional<int64_t>(1000));
        FilmNumber written;
        QVERIFY(parseFilmNumber("KJ231234 5678+05", four, written) && written.count == 5678 && written.perfs == 20);
        QVERIFY(!filmNumberFrames(k, written, four));  // another roll (as written)
        // 3-perf: each count is 21 frames and a perforation on.
        FilmNumber k3;
        QVERIFY(parseFilmNumber("0223 12 3456 0100+00.0", three, k3));
        QCOMPARE(formatFilmNumber(advanceFilmNumber(k3, 22, three), three), std::string("0223 12 3456 0101+00.2"));
        QCOMPARE(formatFilmNumber(advanceFilmNumber(k3, 64, three), three), std::string("0223 12 3456 0103+00.0"));
        QVERIFY(!parseFilmNumber("0223 12 3456 0100+21.2", three, k3));  // the next count's
        FilmNumber k16;
        QVERIFY(parseFilmNumber("EK 12 3456 0010+19", sixteen, k16));
        QCOMPARE(formatFilmNumber(advanceFilmNumber(k16, 1, sixteen), sixteen), std::string("EK 12 3456 0011+00"));
        // Ink numbers: a count a foot whatever the gauge.
        FilmNumber ink;
        QVERIFY(parseFilmNumber("123A 4567+39", sixteen, ink, true));
        QCOMPARE(formatFilmNumber(advanceFilmNumber(ink, 1, sixteen), sixteen), std::string("123A 4568+00"));

        // A DPX film header (big-endian) and a Cineon one.
        QTemporaryDir dir;
        {
            QByteArray d(2048, '\0');
            std::memcpy(d.data(), "SDPX", 4);
            std::memset(d.data() + 1664, 0xff, 384);
            auto put = [&](int at, const char* text) { std::memcpy(d.data() + at, text, std::strlen(text)); };
            put(1664, "02");
            put(1666, "23");
            put(1668, "07");  // 7 perforations past the count: a 3-perf frame
            put(1670, "123456");
            put(1676, "0042");
            put(1680, "Super 35");
            d[1680 + 8] = 0;
            const float rate = 24;
            quint32 bits;
            std::memcpy(&bits, &rate, 4);
            qToBigEndian<quint32>(bits, d.data() + 1724);
            qToBigEndian<quint32>(1001, d.data() + 1712);
            QFile f(dir.path() + "/a.dpx");
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write(d) == d.size());
        }
        FilmScanHeader h;
        QVERIFY(readFilmScanHeader((dir.path() + "/a.dpx").toStdString(), h));
        QVERIFY(h.hasKeyKode);
        QCOMPARE(h.key.prefix, std::string("0223 12 3456"));
        QCOMPARE(h.key.count, int64_t(42));
        QCOMPARE(h.key.perfs, 7);
        QCOMPARE(h.format, std::string("Super 35"));
        QCOMPARE(h.frameRate, 24.0);
        QCOMPARE(h.framePosition, int64_t(1001));
        QCOMPARE(std::string(filmScanGauge(h).id), std::string("35mm-3perf"));
        QCOMPARE(filmScanKeyNumber(h, three), std::string("0223 12 3456 0042+02.1"));
        QCOMPARE(filmScanKeyNumber(h, four), std::string("0223 12 3456 0042+01.3"));  // (frames starting off the mark)
        // The gauge from the next frame's key number: 4 perforations on is 4-perf whatever the offset, 1 is 16 mm
        // (counts 20 apart), 5 is 65 mm (120 apart).
        FilmScanHeader next = h;
        next.key.perfs = 11;
        QCOMPARE(std::string(filmScanGauge(h, &next).id), std::string("35mm-4perf"));
        next.key.perfs = 8;
        QCOMPARE(std::string(filmScanGauge(h, &next).id), std::string("16mm"));
        FilmScanHeader at119 = h, at4 = h;
        at119.key.perfs = 119;
        at4.key.count = 43, at4.key.perfs = 4;
        QCOMPARE(std::string(filmScanGauge(at119, &at4).id), std::string("65mm-5perf"));
        FilmScanHeader wide = h;
        wide.format = "Super 35 16:9";
        QCOMPARE(std::string(filmScanGauge(wide).id), std::string("35mm-3perf"));  // not 16 mm
        wide.format = "Super 16";
        QCOMPARE(std::string(filmScanGauge(wide).id), std::string("16mm"));
        {
            QByteArray d(2048, '\xff');
            qToBigEndian<quint32>(0x802a5fd7, d.data());
            d[1024] = 2, d[1025] = 23, d[1026] = 8;
            qToBigEndian<quint32>(123456, d.data() + 1028);
            qToBigEndian<quint32>(42, d.data() + 1032);
            QFile f(dir.path() + "/a.cin");
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write(d) == d.size());
        }
        QVERIFY(readFilmScanHeader((dir.path() + "/a.cin").toStdString(), h));
        QVERIFY(h.hasKeyKode && h.key.prefix == "0223 12 3456" && h.key.count == 42 && h.key.perfs == 8);
        QCOMPARE(filmScanKeyNumber(h, filmScanGauge(h)), std::string("0223 12 3456 0042+02"));
        QVERIFY(h.format.empty() && h.framePosition == -1);
        {
            QFile f(dir.path() + "/no.dpx");
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write(QByteArray(2048, 'x')) == 2048);
        }
        QVERIFY(!readFilmScanHeader((dir.path() + "/no.dpx").toStdString(), h));

        // A log's KN Start and Ink Number columns onto media, and out again only when some media has them.
        Project p = makeDefaultProject();
        for (const char* name : {"A001", "A002"}) {
            MediaItem m;
            m.id = p.newId();
            m.kind = MediaKind::Video;
            m.name = name;
            m.path = std::string("/scans/") + name + ".mov";
            m.duration = 4;
            m.fps = {24, 1};
            m.hasVideo = true;
            p.media.push_back(m);
        }
        AleTable t;
        QVERIFY(parseAle("Heading\nFIELD_DELIM\tTABS\nFPS\t24\n\nColumn\nName\tKN Start\tInk Number\n\nData\n"
                         "A001\tKJ 23 1234 5678+05\t123A 4567+00\n", t));
        QCOMPARE(applyAle(p, t, false).matched.size(), size_t(1));
        QCOMPARE(p.media[0].metadata.at("key_number"), std::string("KJ 23 1234 5678+05"));
        QCOMPARE(formatFilmNumber(*mediaFilmNumber(p.media[0], false, 11, four), four), std::string("KJ 23 1234 5679+00"));
        QCOMPARE(formatFilmNumber(*mediaFilmNumber(p.media[0], true, 16, four), four), std::string("123A 4568+00"));
        QVERIFY(!mediaFilmNumber(p.media[1], false, 0, four));
        const AleTable out = aleFromMedia(p, {p.media[0].id, p.media[1].id}, {24, 1});
        QCOMPARE(out.value(0, "KN Start"), std::string("KJ 23 1234 5678+05"));
        QCOMPARE(out.value(0, "Ink Number"), std::string("123A 4567+00"));
        const AleTable plain = aleFromMedia(p, {p.media[1].id}, {24, 1});
        QVERIFY(std::find(plain.columns.begin(), plain.columns.end(), "KN Start") == plain.columns.end());

        // The sequence's gauge is saved with it.
        p.active()->filmGauge = "16mm";
        const std::string file = (dir.path() + "/film.montage").toStdString();
        QVERIFY(saveProject(p, file));
        Project back;
        QVERIFY(loadProject(file, back));
        QCOMPARE(back.active()->filmGauge, std::string("16mm"));
    }

    void aleAmfColumns() {
        // ACES dailies' AMF_NAME and AMF_UUID columns onto media, and out again only when some media has them.
        Project p = makeDefaultProject();
        for (const char* name : {"A001C001.mov", "A001C002.mov"}) {
            MediaItem m;
            m.id = p.newId();
            m.kind = MediaKind::Video;
            m.name = name;
            m.path = std::string("/cards/") + name;
            m.duration = 4;
            m.fps = {25, 1};
            m.hasVideo = true;
            p.media.push_back(m);
        }
        AleTable t;
        QVERIFY(parseAle("Heading\nFIELD_DELIM\tTABS\nFPS\t25\n\nColumn\nName\tAMF_NAME\tAMF_UUID\n\nData\n"
                         "A001C001\tA001C001_graded\turn:uuid:797c7cd8-4eb1-4f67-afce-af2b0a1d0285\n", t));
        QCOMPARE(applyAle(p, t, false).matched.size(), size_t(1));
        QCOMPARE(p.media[0].metadata.at("amf_uuid"), std::string("urn:uuid:797c7cd8-4eb1-4f67-afce-af2b0a1d0285"));
        QCOMPARE(p.media[0].metadata.at("amf_name"), std::string("A001C001_graded"));
        const AleTable out = aleFromMedia(p, {p.media[0].id, p.media[1].id}, {25, 1});
        QCOMPARE(out.value(0, "AMF_UUID"), std::string("urn:uuid:797c7cd8-4eb1-4f67-afce-af2b0a1d0285"));
        QCOMPARE(out.value(1, "AMF_NAME"), std::string());
        const AleTable plain = aleFromMedia(p, {p.media[1].id}, {25, 1});
        QVERIFY(std::find(plain.columns.begin(), plain.columns.end(), "AMF_NAME") == plain.columns.end());
    }

    void cdlAleReviewFixes() {
        Project p = makeDefaultProject();
        auto addMedia = [&](const char* name, std::string path, Rational fps, double tc) {
            MediaItem m;
            m.id = p.newId();
            m.kind = MediaKind::Video;
            m.name = name;
            m.path = std::move(path);
            m.duration = 10;
            m.width = 1920;
            m.height = 1080;
            m.fps = fps;
            m.hasVideo = true;
            m.timecode = tc;
            p.media.push_back(m);
            return m.id;
        };
        // Timecodes at each media item's own rate, drop-frame only when its own timecode was.
        const Id film = addMedia("A001.mov", "/c/A001.mov", {24000, 1001}, 3603.6);  // 01:00:00:00 at 23.976
        const Id ndf = addMedia("B001.mov", "/c/B001.mov", {30000, 1001}, 36036.0);  // 10:00:00:00 non-drop at 29.97
        const Id df = addMedia("C001.mov", "/c/C001.mov", {30000, 1001}, 1078920.0 * 1001 / 30000);  // 10:00:00;00 drop
        p.findMedia(df)->metadata["timecode_drop"] = "1";
        AleTable out = aleFromMedia(p, {film}, {24, 1});
        QCOMPARE(out.headingValue("FPS"), std::string("23.976"));
        QCOMPARE(out.value(0, "Start"), std::string("01:00:00:00"));
        out = aleFromMedia(p, {ndf, df}, {25, 1});
        QCOMPARE(out.headingValue("FPS"), std::string("29.97"));
        QCOMPARE(out.value(0, "Start"), std::string("10:00:00:00"));
        QCOMPARE(out.value(1, "Start"), std::string("10:00:00;00"));
        // Matched by tape and a non-drop timecode at 29.97; a malformed timecode is just no match.
        p.findMedia(ndf)->metadata["tape"] = "B001";
        AleTable t;
        QVERIFY(parseAle("Heading\nFPS\t29.97\n\nColumn\nName\tTape\tStart\tScene\n\nData\n"
                         "B-cam roll\tB001\t10:00:00:00\t7\n"
                         "Junk\tB001\t01:00:00:99999999999999999999\t8\n", t));
        AleImport r = applyAle(p, t, false);
        QCOMPARE(r.matched, std::vector<Id>{ndf});
        QCOMPARE(r.unmatched, std::vector<std::string>{"Junk"});
        QCOMPARE(p.findMedia(ndf)->metadata.at("scene"), std::string("7"));
        // Names: an extension is only a media file's ("Sc12.1" is not "Sc12.2"); a file name read through Interpret
        // Footage's settings and from a Windows path.
        const Id sc1 = addMedia("Sc12.1", "/c/Sc12.1.mov", {25, 1}, 0);
        Interpretation conform;
        conform.fps = {24, 1};
        const Id conformed = addMedia("D001", interpretedPath("/c/D001.mov", conform), {24, 1}, 0);
        QVERIFY(parseAle("Heading\nFPS\t25\n\nColumn\nName\tSource File\tTake\n\nData\n"
                         "Sc12.2\t\t9\n"
                         "Whatever\tC:\\Media\\D001.mov\t3\n", t));
        r = applyAle(p, t, false);
        QCOMPARE(r.matched, std::vector<Id>{conformed});
        QVERIFY(!p.findMedia(sc1)->metadata.count("take"));
        const AleTable written = aleFromMedia(p, {conformed}, {24, 1});
        QCOMPARE(written.value(0, "Source File"), std::string("D001.mov"));
        // A collection: the exact name first ("Sc12.2" gets its own grade, not "Sc12.1"'s), then without the extension.
        Cdl one, two;
        one.id = "Sc12.1";
        one.slope[0] = 1.1;
        two.id = "Sc12.2";
        two.slope[0] = 1.2;
        QCOMPARE(matchCdl({one, two}, {"Sc12.2"})->id, std::string("Sc12.2"));
        QCOMPARE(matchCdl({one, two}, {"Sc12.2.mov"})->id, std::string("Sc12.2"));
        QVERIFY(!matchCdl({one, two}, {"Sc12.3"}));
        // A subclip's clips get their parent's CDL, and the subclip its log.
        const Id parent = addMedia("E001.mov", "/c/E001.mov", {25, 1}, 0);
        std::optional<MediaItem> sub = makeSubclip(p, parent, 2, 6);
        QVERIFY(sub);
        sub->id = p.newId();
        p.media.push_back(*sub);
        Sequence& s = *p.active();
        QVERIFY(edit::placeMedia(p, s, sub->id, 100, 0, 25, V1, {}, false).ok);
        QVERIFY(parseAle("Heading\nFPS\t25\n\nColumn\nName\tScene\tASC_SOP\tASC_SAT\n\nData\nE001\t4\t(1.3 1 1)(0 0 0)(1 1 1)\t1\n", t));
        r = applyAle(p, t, true);
        QCOMPARE(r.clips, 1);
        QCOMPARE(p.findMedia(sub->id)->metadata.at("scene"), std::string("4"));
        Cdl got;
        QVERIFY(clipCdl(trackAt(s, V1)->clips.at(0), 0, got) && got.slope[0] == 1.3);
        // A keyframed CDL is read at the clip's own start, not at its place in the sequence.
        Clip& c = trackAt(s, V1)->clips[0];
        for (Effect& e : c.effects)
            if (e.type == "cdl") {
                e.params["slope.r"] = Param(1.5);
                e.params["slope.r"].keys = {Keyframe{0, 1.5}, Keyframe{20, 2.0}};
            }
        QVERIFY(exportEdl(p, s).find("*ASC_SOP (1.500000") != std::string::npos);
        // Corrections left out are reported even when others are read.
        std::string err;
        const std::vector<Cdl> some = parseCdlXml(
            "<ColorCorrectionCollection><ColorCorrection id=\"ok\"><SOPNode><Slope>1 1 1</Slope></SOPNode></ColorCorrection>"
            "<ColorCorrection id=\"bad\"><SatNode><Saturation>lots</Saturation></SatNode></ColorCorrection></ColorCorrectionCollection>",
            &err);
        QCOMPARE(some.size(), size_t(1));
        QVERIFY(err.find("bad") != std::string::npos);
        QVERIFY(parseCdlXml("<ColorDecisionList><ColorDecision><ColorCorrectionRef ref=\"x\"/></ColorDecision></ColorDecisionList>", &err).empty());
        QVERIFY(err.find("ColorCorrectionRef") != std::string::npos);
    }

    void takesOnLanes() {
        // Three takes of a 6 s line recorded in a loop from 1 s (30 fps), as lanes on A1.
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        std::vector<Id> media;
        for (int k = 1; k <= 3; ++k) {
            MediaItem m;
            m.id = p.newId();
            m.kind = MediaKind::Audio;
            m.name = "Take " + std::to_string(k) + ".wav";
            m.path = "/nonexistent/take" + std::to_string(k) + ".wav";
            m.duration = 6.0;
            m.hasAudio = true;
            p.media.push_back(m);
            media.push_back(m.id);
        }
        // The passes of a loop recording: whole ones, a short last one kept only from a second, none drifting at 29.97.
        {
            const auto passes = loopPasses(48000 + 3 * 288000 + 30000, 48000, 288000.0, 48000);
            QCOMPARE(passes.size(), size_t(3));
            QCOMPARE(passes[2].first, int64_t(48000 + 2 * 288000));
            QVERIFY(passes[2].complete);
            QCOMPARE(loopPasses(48000 + 3 * 288000 + 50000, 48000, 288000.0, 48000).back().complete, false);
            const double ntsc = 180 * 48000 * 1001.0 / 30000;  // 180 frames at 29.97
            const auto drift = loopPasses(int64_t(10 * ntsc) + 10, 0, ntsc);
            QCOMPARE(drift.size(), size_t(10));
            QCOMPARE(drift[9].first, std::llround(9 * ntsc));
        }
        const TrackRef a1{TrackKind::Audio, 0};
        const edit::Result added = edit::addLoopTakes(p, s, a1, media, {true, true, true}, 30, 210);
        QVERIFY2(added.ok, added.error.c_str());
        QCOMPARE(added.created.size(), size_t(4));  // three lanes and the comp of the last
        const Track& t = s.audioTracks[0];
        QCOMPARE(t.lanes.size(), size_t(3));
        QCOMPARE(t.lanes[1].name, std::string("Take 2"));
        QCOMPARE(t.lanes[2].start, FrameTime(30));
        QCOMPARE(t.clips.size(), size_t(1));
        QCOMPARE(compLaneOf(t, t.clips[0]), t.lanes[2].id);
        const Id take1 = t.lanes[0].id, take2 = t.lanes[1].id, take3 = t.lanes[2].id;
        // The comp: take 1 for 0-2 s of the line, take 3 for 2-4 s, take 2 for 4-6 s; a crossfade at each join.
        QVERIFY(edit::compTake(p, s, a1, take1, 30, 90).ok);
        QVERIFY(edit::compTake(p, s, a1, take2, 150, 210).ok);
        auto comp = [&] {
            std::vector<std::tuple<FrameTime, FrameTime, Id, double>> out;
            const Track& at = p.active()->audioTracks[0];  // (undo replaces the sequence)
            for (const Clip& c : at.clips) out.push_back({c.start, c.end(), compLaneOf(at, c), c.sourceIn});
            return out;
        };
        using Seg = std::tuple<FrameTime, FrameTime, Id, double>;
        QCOMPARE(comp(), (std::vector<Seg>{{30, 90, take1, 0.0}, {90, 150, take3, 60.0}, {150, 210, take2, 120.0}}));
        QCOMPARE(s.audioTracks[0].transitions.size(), size_t(2));
        for (const Transition& tr : s.audioTracks[0].transitions) {
            QCOMPARE(tr.type, std::string("crossfade"));
            QCOMPARE(tr.params.p("seconds", 0, 0), kCompCrossfadeSeconds);
            QVERIFY(tr.clipA && tr.clipB);
        }
        QVERIFY(!edit::compTake(p, s, a1, take1, 10, 40).ok);   // before the take
        QVERIFY(!edit::compTake(p, s, a1, take1, 200, 220).ok);  // past it
        // The join at 2 s moved half a second later: both sides go, take 3 starting further in; the crossfade stays.
        QVERIFY(edit::moveCompJoin(p, s, a1, 90, 15).ok);
        QCOMPARE(comp(), (std::vector<Seg>{{30, 105, take1, 0.0}, {105, 150, take3, 75.0}, {150, 210, take2, 120.0}}));
        QCOMPARE(s.audioTracks[0].transitions.size(), size_t(2));
        QVERIFY(!edit::moveCompJoin(p, s, a1, 100, 5).ok);  // no join there
        QVERIFY(edit::setCompCrossfade(p, s, a1, 150, 0.05).ok);
        const auto joinAt150 = std::find_if(s.audioTracks[0].transitions.begin(), s.audioTracks[0].transitions.end(),
                                            [&](const Transition& tr) { return edit::clipById(s, tr.clipB)->start == 150; });
        QVERIFY(joinAt150 != s.audioTracks[0].transitions.end() && std::fabs(joinAt150->params.p("seconds", 0, 0) - 0.05) < 1e-12);
        {
            // Centred on the cut, a crossfade is at most twice the shorter clip (45 frames here); comping a stretch of
            // the take already there puts none inside it; dragged on the timeline it is as long as drawn.
            Project q = p;
            Sequence& qs = *q.active();
            auto fadeAt = [&](FrameTime at) -> const Transition* {
                for (const Transition& tr : qs.audioTracks[0].transitions)
                    if (edit::clipById(qs, tr.clipB)->start == at) return &tr;
                return nullptr;
            };
            QVERIFY(edit::setCompCrossfade(q, qs, a1, 150, 9.0).ok);
            QCOMPARE(fadeAt(150)->params.p("seconds", 0, 0), 3.0);
            QVERIFY(edit::compTake(q, qs, a1, take1, 60, 90).ok);
            QCOMPARE(qs.audioTracks[0].clips.size(), size_t(5));
            QCOMPARE(qs.audioTracks[0].transitions.size(), size_t(2));
            QVERIFY(!edit::compTake(q, qs, a1, take1, 60, 90, -1).ok);
            QVERIFY(edit::setTransitionDuration(qs, fadeAt(150)->id, 6).ok);
            QVERIFY(!fadeAt(150)->params.params.count("seconds"));
        }
        // Named and rated; the lanes and the comp saved and read back, and undone.
        QVERIFY(edit::renameTakeLane(s, a1, take3, "Best").ok);
        QVERIFY(edit::rateTakeLane(s, a1, take3, 4).ok);
        History h;
        h.push("Comp", p);
        QVERIFY(edit::compTake(p, s, a1, take1, 150, 210).ok);
        QVERIFY(h.undo(p));
        QCOMPARE(comp(), (std::vector<Seg>{{30, 105, take1, 0.0}, {105, 150, take3, 75.0}, {150, 210, take2, 120.0}}));
        QTemporaryDir dir;
        const std::string file = (dir.path() + "/takes.montage").toStdString();
        QVERIFY(saveProject(p, file));
        Project back;
        QVERIFY(loadProject(file, back));
        QCOMPARE(back.active()->audioTracks[0].lanes, p.active()->audioTracks[0].lanes);
        QCOMPARE(back.active()->audioTracks[0].clips, p.active()->audioTracks[0].clips);
        QCOMPARE(back.active()->audioTracks[0].transitions, p.active()->audioTracks[0].transitions);
        QCOMPARE(back.active()->audioTracks[0].lanes[2].rating, 4);
        // Versions: the comp kept as version 1, a copy changed as version 2; switching back restores it exactly.
        Sequence& sv = *p.active();
        const Track before = sv.audioTracks[0];
        QVERIFY(edit::newTrackVersion(p, sv, a1, "Alt").ok);
        QCOMPARE(sv.audioTracks[0].versions.size(), size_t(2));
        QCOMPARE(sv.audioTracks[0].version, 1);
        QCOMPARE(sv.audioTracks[0].clips.size(), size_t(3));
        QVERIFY(sv.audioTracks[0].clips[0].id != before.clips[0].id);
        QVERIFY(edit::compTake(p, sv, a1, take1, 30, 210).ok);
        QCOMPARE(sv.audioTracks[0].clips.size(), size_t(1));
        QVERIFY(edit::switchTrackVersion(sv, a1, 0).ok);
        QCOMPARE(sv.audioTracks[0].clips, before.clips);
        QCOMPARE(sv.audioTracks[0].transitions, before.transitions);
        QVERIFY(!edit::deleteTrackVersion(sv, a1, 0).ok);  // the one shown
        {
            // Saved with both versions; a copy of the sequence renews every id, the other version's too.
            QVERIFY(saveProject(p, file));
            Project again;
            QVERIFY(loadProject(file, again));
            QCOMPARE(again.active()->audioTracks[0].versions, sv.audioTracks[0].versions);
            // New ids after loading clash with none in the version not shown (its clips' parameter sets included).
            {
                Project hidden = p;
                Clip& kept = hidden.active()->audioTracks[0].versions[1].clips[0];
                kept.audio.id = hidden.nextId + 50;
                kept.timing.id = hidden.nextId + 60;
                QVERIFY(saveProject(hidden, file));
                Project reloaded;
                QVERIFY(loadProject(file, reloaded));
                QVERIFY(reloaded.nextId > kept.timing.id);
                QVERIFY(saveProject(p, file));
            }
            const Id copy = edit::duplicateSequence(again, again.activeSequence, "Copy");
            const Track& ct = again.findSequence(copy)->audioTracks[0];
            QCOMPARE(ct.versions.size(), size_t(2));
            QVERIFY(ct.versions[1].clips.size() == 1 && ct.versions[1].clips[0].id != sv.audioTracks[0].versions[1].clips[0].id);
            QVERIFY(ct.lanes[0].id != take1);
            QCOMPARE(compLaneOf(ct, ct.clips[0]), ct.lanes[0].id);
        }
        QVERIFY(edit::switchTrackVersion(sv, a1, 1).ok);
        QCOMPARE(sv.audioTracks[0].clips.size(), size_t(1));
        QVERIFY(edit::switchTrackVersion(sv, a1, 0).ok);
        QVERIFY(edit::deleteTrackVersion(sv, a1, 1).ok);
        QVERIFY(sv.audioTracks[0].versions.empty());
        QCOMPARE(sv.audioTracks[0].clips, before.clips);
        // The lanes as shown: the three takes, then an audition's other takes at its place.
        {
            Project q = p;
            Sequence& qs = *q.active();
            Clip v = makeClip(q, *q.findMedia(media[0]), TrackKind::Audio, qs);
            v.start = 300;
            v.duration = 30;
            QVERIFY(edit::overwrite(q, qs, a1, v).ok);
            QVERIFY(edit::addTakes(q, qs, v.id, {{media[1], 0.0}}).ok);
            const std::vector<LaneView> views = laneViews(q, qs, a1);
            QCOMPARE(views.size(), size_t(4));
            QCOMPARE(views[3].clip, v.id);
            QCOMPARE(views[3].start, FrameTime(300));
        }
        // The take that says the line, and among those that do equally, one that does not clip.
        {
            std::vector<TakeCandidate> c(3);
            for (auto& x : c) x.transcribed = true, x.rmsDb = -20;
            c[0].name = "Take 1", c[0].said = "Ask not what your country can do";
            c[1].name = "Take 2", c[1].said = "Ask not what your country can do for you.";
            c[2].name = "Take 3", c[2].said = "ask not what you're country can do for you";
            const std::string line = "Ask not what your country can do for you";
            QCOMPARE(lineWordErrors(c[1].said, line), 0);
            QCOMPARE(lineWordErrors(c[0].said, line), 2);
            QCOMPARE(lineWordErrors(c[2].said, line), 1);
            std::string why;
            QCOMPARE(suggestTake(c, line, &why), 1);
            QVERIFY2(why.find("Take 2") != std::string::npos, why.c_str());
            c[2].said = c[1].said;
            c[1].clippedSeconds = 0.2;
            QCOMPARE(suggestTake(c, line), 2);
            QCOMPARE(suggestTake({}, line), -1);
        }
        // A lane's media must have sound; a locked track takes no lanes.
        QVERIFY(!edit::addTakeLane(p, sv, {TrackKind::Video, 0}, media[0], 0).ok);
        sv.audioTracks[0].locked = true;
        QVERIFY(!edit::compTake(p, sv, a1, take1, 30, 60).ok);
    }

    void interchangeCompoundAndMulticam() {
        Project p = makeDefaultProject();
        auto addMedia = [&](const char* name, bool video, bool audio) {
            MediaItem m;
            m.id = p.newId();
            m.kind = video ? MediaKind::Video : MediaKind::Audio;
            m.name = name;
            m.path = std::string("/nonexistent/") + name;
            m.duration = 20.0;
            m.width = 1920;
            m.height = 1080;
            m.fps = {30, 1};
            m.hasVideo = video;
            m.hasAudio = audio;
            p.media.push_back(m);
            return m.id;
        };
        const Id camA = addMedia("CamA.mov", true, true), camB = addMedia("CamB.mov", true, true);
        const Id lav = addMedia("Lav.wav", false, true), broll = addMedia("Broll.mov", true, true);
        // A multicam clip: the lav first, A half a second later, B 1.5 s later.
        std::string err;
        const Id mcMedia = makeMulticam(p, {camA, camB, lav}, {0.5, 1.5, 0.0}, "Interview", &err);
        QVERIFY2(mcMedia, err.c_str());
        // A compound clip: b-roll with its sound, a title over it.
        Sequence inner = makeSequence(p, "Inner", 1920, 1080, {30, 1}, 2, 1);
        {
            Clip v = makeClip(p, *p.findMedia(broll), TrackKind::Video, inner), a = makeClip(p, *p.findMedia(broll), TrackKind::Audio, inner);
            v.start = a.start = 0;
            v.duration = a.duration = 60;
            v.sourceIn = a.sourceIn = 30;
            v.linkGroup = a.linkGroup = p.newId();
            inner.videoTracks[0].clips.push_back(v);
            inner.audioTracks[0].clips.push_back(a);
            Clip t = makeGeneratorClip(p, "title", 30);
            t.start = 15;
            t.generator.strings["text"] = "Inside";
            inner.videoTracks[1].clips.push_back(t);
        }
        MediaItem cm;
        cm.id = p.newId();
        cm.kind = MediaKind::Sequence;
        cm.name = "Inner";
        cm.sequenceId = inner.id;
        cm.hasVideo = cm.hasAudio = true;
        cm.width = 1920;
        cm.height = 1080;
        cm.fps = {30, 1};
        cm.duration = 2.0;
        p.sequences.push_back(inner);
        p.media.push_back(cm);
        // The cut: the multicam clip from its frame 60, angle A then B from frame 45 (sound following), then the
        // compound clip from its frame 10.
        Sequence& s = *p.active();
        QVERIFY(edit::placeMedia(p, s, mcMedia, 0, 60, 150, V1, A1, false).ok);
        QVERIFY(edit::switchAngle(p, s, trackAt(s, V1)->clips.at(0).id, 1, 45, true, true).ok);
        QVERIFY(edit::placeMedia(p, s, cm.id, 90, 10, 50, V1, A1, false).ok);
        QCOMPARE(trackAt(s, V1)->clips.size(), size_t(3));
        QCOMPARE(trackAt(s, A1)->clips.at(0).audioAngle, -1);  // the whole mix
        QCOMPARE(trackAt(s, A1)->clips.at(1).audioAngle, 1);

        // FCPXML: a multicam (an mc-angle per source) and a compound sequence among the resources.
        const std::string xml = exportFcpXml(p, s);
        for (const char* want : {"<multicam ", "<mc-angle name=\"CamA.mov\" angleID=\"angle-1\"", "<mc-angle name=\"Lav.wav\" angleID=\"angle-3\"",
                                 "<mc-clip ", "angleID=\"angle-2\" srcEnable=\"all\"", "<ref-clip ", "Inside"})
            QVERIFY2(xml.find(want) != std::string::npos, want);
        // Read back (into a project without the media): the same cut, the same nested sequences.
        Project q = makeDefaultProject();
        ImportResult r = importXmlTimeline(q, xml);
        QVERIFY2(r.ok, r.error.c_str());
        QVERIFY(r.warnings.empty());
        const Sequence& back = *q.findSequence(r.sequence);
        QCOMPARE(q.activeSequence, back.id);
        const auto& vc = trackAt(back, V1)->clips;
        const auto& ac = trackAt(back, A1)->clips;
        QCOMPARE(vc.size(), size_t(3));
        QCOMPARE(ac.size(), size_t(3));
        const MediaItem* mcBack = q.findMedia(vc[0].mediaId);
        QVERIFY(mcBack && mcBack->kind == MediaKind::Sequence);
        QCOMPARE(vc[1].mediaId, vc[0].mediaId);  // one multicam, used twice
        const Sequence* mc = q.findSequence(mcBack->sequenceId);
        QVERIFY(mc && mc->multicam);
        QCOMPARE(angleNames(*mc), (std::vector<std::string>{"CamA.mov", "CamB.mov"}));
        QCOMPARE(mc->audioTracks.size(), size_t(3));
        QCOMPARE(mc->videoTracks[0].clips.at(0).start, FrameTime(15));
        QCOMPARE(mc->videoTracks[1].clips.at(0).start, FrameTime(45));
        QCOMPARE(mc->audioTracks[2].clips.at(0).start, FrameTime(0));
        QCOMPARE(angleAudioTrack(*mc, 1), 1);
        QCOMPARE(audioTrackAngle(*mc, 2), -1);
        QCOMPARE(vc[0].start, FrameTime(0));
        QCOMPARE(vc[0].duration, FrameTime(45));
        QCOMPARE(vc[0].sourceIn, 60.0);
        QCOMPARE(vc[0].angle, 0);
        QCOMPARE(ac[0].audioAngle, 0);  // the mix arrives as the seen angle's own sound
        QCOMPARE(vc[1].angle, 1);
        QCOMPARE(vc[1].sourceIn, 105.0);
        QCOMPARE(ac[1].audioAngle, 1);
        QVERIFY(vc[1].linkGroup && vc[1].linkGroup == ac[1].linkGroup);
        // The compound clip and its sequence.
        const MediaItem* inBack = q.findMedia(vc[2].mediaId);
        QVERIFY(inBack && inBack->kind == MediaKind::Sequence && inBack->name == "Inner");
        QCOMPARE(vc[2].start, FrameTime(90));
        QCOMPARE(vc[2].duration, FrameTime(40));
        QCOMPARE(vc[2].sourceIn, 10.0);
        QCOMPARE(ac[2].mediaId, vc[2].mediaId);
        QVERIFY(vc[2].linkGroup && vc[2].linkGroup == ac[2].linkGroup);
        const Sequence* nested = q.findSequence(inBack->sequenceId);
        QVERIFY(nested && !nested->multicam);
        QCOMPARE(nested->videoTracks.at(0).clips.size(), size_t(1));
        QCOMPARE(nested->videoTracks[0].clips[0].sourceIn, 30.0);
        QCOMPARE(nested->videoTracks[0].clips[0].duration, FrameTime(60));
        QCOMPARE(nested->videoTracks[0].clips[0].linkGroup, nested->audioTracks.at(0).clips.at(0).linkGroup);
        QCOMPARE(nested->videoTracks.at(1).clips.at(0).generator.s("text"), std::string("Inside"));
        QCOMPARE(nested->videoTracks[1].clips[0].start, FrameTime(15));
        // Each file once, though the multicam, the compound clip and the cut all reach them.
        int files = 0;
        for (const MediaItem& m : q.media) files += m.kind != MediaKind::Sequence;
        QCOMPARE(files, 4);
        // The project's sequence is found even with compound sequences written before it.
        QCOMPARE(back.duration(), FrameTime(130));
        // The lav's angle placed to the sample (a head and a tail): its times in samples, read back the same.
        {
            Project ps = p;
            Sequence& msq = *ps.findSequence(ps.findMedia(mcMedia)->sequenceId);
            Clip& lavClip = msq.audioTracks.at(2).clips.at(0);
            lavClip.start = 3;
            lavClip.head = 0.25;
            lavClip.tail = 0.5;
            const std::string sx = exportFcpXml(ps, *ps.active());
            Project qs = makeDefaultProject();
            ImportResult rs = importXmlTimeline(qs, sx);
            QVERIFY2(rs.ok, rs.error.c_str());
            const Sequence* mcs = qs.findSequence(qs.findMedia(trackAt(*qs.findSequence(rs.sequence), V1)->clips.at(0).mediaId)->sequenceId);
            const Clip& got = mcs->audioTracks.at(2).clips.at(0);
            QVERIFY2(got.start == 3 && got.duration == lavClip.duration && std::fabs(got.head - 0.25) < 1e-3 &&
                         std::fabs(got.tail - 0.5) < 1e-3 && std::fabs(got.sourceIn - lavClip.sourceIn) < 1e-3,
                     qPrintable(QString("start %1 duration %2 head %3 tail %4 in %5").arg(got.start).arg(got.duration).arg(got.head).arg(got.tail).arg(got.sourceIn)));
        }

        // As Final Cut writes them: random angle ids, an hour's timecode start, picture from one angle and sound from
        // another, a compound clip of sound alone.
        {
            const std::string fcp = readData("interchange/final-cut-multicam.fcpxml");
            Project f = makeDefaultProject();
            ImportResult rf = importXmlTimeline(f, fcp);
            QVERIFY2(rf.ok, rf.error.c_str());
            const Sequence& sf = *f.findSequence(rf.sequence);
            QCOMPARE(sf.name, std::string("Scene 4"));
            const Clip& mv = trackAt(sf, V1)->clips.at(0);
            QCOMPARE(mv.angle, 1);  // Cam B's picture
            QCOMPARE(mv.sourceIn, 250.0);  // 10 s into the multicam
            QCOMPARE(mv.duration, FrameTime(200));
            const Clip& ma = trackAt(sf, A1)->clips.at(0);
            QCOMPARE(ma.audioAngle, 0);  // Cam A's sound
            QCOMPARE(ma.mediaId, mv.mediaId);
            const Sequence* fm = f.findSequence(f.findMedia(mv.mediaId)->sequenceId);
            QVERIFY(fm && fm->multicam);
            QCOMPARE(angleNames(*fm), (std::vector<std::string>{"Cam A", "Cam B"}));
            QCOMPARE(fm->videoTracks[1].clips.at(0).start, FrameTime(50));
            // The connected compound clip of sound alone: on A2, a second into the multicam clip, its picture absent.
            const Clip& tone = trackAt(sf, TrackRef{TrackKind::Audio, 1})->clips.at(0);
            QCOMPARE(tone.start, FrameTime(25));
            QCOMPARE(tone.sourceIn, 25.0);
            const MediaItem* tm = f.findMedia(tone.mediaId);
            QVERIFY(tm && tm->kind == MediaKind::Sequence && !tm->hasVideo && tm->hasAudio);
            QCOMPARE(trackAt(sf, V1)->clips.size(), size_t(1));
            QCOMPARE(rf.offline.size(), size_t(3));
        }

        // The other formats have no multicam clips: the angles' own clips, linked, in their place.
        const Sequence flat = flattenedMulticam(p, s);
        const auto& fv = trackAt(flat, V1)->clips;
        const auto& fa = trackAt(flat, A1)->clips;
        QCOMPARE(fv.size(), size_t(3));
        QCOMPARE(fv[0].mediaId, camA);
        QCOMPARE(fv[0].sourceIn, 45.0);  // multicam frame 60, 45 frames into A
        QCOMPARE(fv[1].mediaId, camB);
        QCOMPARE(fv[1].sourceIn, 60.0);
        QCOMPARE(fa.at(0).mediaId, camA);  // the mix: angle A's own sound
        QCOMPARE(fa.at(1).mediaId, camB);
        QVERIFY(fv[0].linkGroup && fv[0].linkGroup == fa[0].linkGroup && fv[1].linkGroup == fa[1].linkGroup);
        QCOMPARE(fv[2].mediaId, cm.id);  // a compound clip stays
        const std::string otio = exportOtio(p, s), fcp7 = exportFcp7Xml(p, s), edl = exportEdl(p, s);
        for (const std::string& out : {otio, fcp7, edl}) {
            QVERIFY(out.find("CamB.mov") != std::string::npos);
            QVERIFY(out.find("Interview") == std::string::npos);
        }
        // OTIO nests the compound clip as Stacks (its picture in V1's, its sound in A1's), FCP 7 XML as a sequence
        // inside the clip item: both read back as one compound clip with its own sequence.
        for (int flavour = 0; flavour < 2; ++flavour) {
            Project q2 = makeDefaultProject();
            ImportResult r2 = flavour == 0 ? importOtio(q2, otio) : importXmlTimeline(q2, fcp7);
            QVERIFY2(r2.ok, r2.error.c_str());
            QVERIFY(r2.warnings.empty());
            const Sequence& b2 = *q2.findSequence(r2.sequence);
            QCOMPARE(q2.activeSequence, b2.id);
            const auto& v2 = trackAt(b2, V1)->clips;
            const auto& a2 = trackAt(b2, A1)->clips;
            QCOMPARE(v2.size(), size_t(3));
            QCOMPARE(q2.findMedia(v2[1].mediaId)->name, std::string("CamB.mov"));
            QCOMPARE(v2[1].sourceIn, 60.0);
            const MediaItem* c2 = q2.findMedia(v2[2].mediaId);
            QVERIFY(c2 && c2->kind == MediaKind::Sequence);
            QCOMPARE(c2->name, std::string("Inner"));
            QCOMPARE(v2[2].start, FrameTime(90));
            QCOMPARE(v2[2].duration, FrameTime(40));
            QCOMPARE(v2[2].sourceIn, 10.0);
            QCOMPARE(a2.at(2).mediaId, v2[2].mediaId);  // one sequence for its picture and its sound
            QVERIFY(v2[2].linkGroup && v2[2].linkGroup == a2[2].linkGroup);
            const Sequence* n2 = q2.findSequence(c2->sequenceId);
            QVERIFY(n2);
            QCOMPARE(n2->name, std::string("Inner"));
            QCOMPARE(n2->videoTracks.at(0).clips.at(0).sourceIn, 30.0);
            QCOMPARE(n2->videoTracks[0].clips[0].duration, FrameTime(60));
            QCOMPARE(n2->audioTracks.at(0).clips.size(), size_t(1));
            QCOMPARE(n2->videoTracks.at(1).clips.at(0).generator.s("text"), std::string("Inside"));
            int seqs = 0;
            for (const Sequence& sq : q2.sequences) seqs += sq.name == "Inner";
            QCOMPARE(seqs, 1);
        }
    }

    void syncOffsetsAndRepair() {
        Fixture fx;
        auto r = placeMedia(fx.p, fx.s(), fx.media, 30, 30, 90, V1, A1, false);
        QVERIFY(r.ok);
        const Id v = r.created[0], a = r.created[1];
        QVERIFY(syncOffsets(fx.s()).empty());
        // Moving the sound alone puts it 5 frames late; the picture is the anchor.
        QVERIFY(moveClips(fx.p, fx.s(), {a}, 5, 0, 0, false).ok);
        auto offs = syncOffsets(fx.s());
        QCOMPARE(offs.size(), size_t(1));
        QCOMPARE(offs[0].clip, a);
        QCOMPARE(offs[0].anchor, v);
        QCOMPARE(offs[0].frames, 5.0);
        QCOMPARE(syncOffset(fx.s(), v), 0.0);
        QVERIFY(moveIntoSync(fx.p, fx.s(), a).ok);
        QCOMPARE(clipById(fx.s(), a)->start, FrameTime(30));
        QVERIFY(syncOffsets(fx.s()).empty());
        QVERIFY(!moveIntoSync(fx.p, fx.s(), a).ok);  // already in sync
        // Slipping the sound 8 frames early: slipping it back puts its source in where the picture's is.
        clipById(fx.s(), a)->sourceIn = 22;
        QCOMPARE(syncOffset(fx.s(), a), 8.0);
        QVERIFY(slipIntoSync(fx.p, fx.s(), a).ok);
        QCOMPARE(clipById(fx.s(), a)->sourceIn, 30.0);
        QCOMPARE(clipById(fx.s(), a)->start, FrameTime(30));
        // Trimming the sound's head in step stays in sync (the source moves with the start).
        QVERIFY(trim(fx.p, fx.s(), a, Edge::In, 10, TrimMode::Normal, false).ok);
        QCOMPARE(syncOffset(fx.s(), a), 0.0);
        // Sound earlier than the picture's media can slip to: refused, moving works.
        Fixture fx2;
        auto r2 = placeMedia(fx2.p, fx2.s(), fx2.media, 30, 0, 90, V1, A1, false);
        const Id a2 = r2.created[1];
        QVERIFY(moveClips(fx2.p, fx2.s(), {a2}, -10, 0, 0, false).ok);
        QCOMPARE(syncOffset(fx2.s(), a2), -10.0);
        QVERIFY(!slipIntoSync(fx2.p, fx2.s(), a2).ok);
        QVERIFY(moveIntoSync(fx2.p, fx2.s(), a2).ok);
        QCOMPARE(clipById(fx2.s(), a2)->start, FrameTime(30));
        // Different speeds, or other media in the group, are not compared.
        QVERIFY(moveClips(fx2.p, fx2.s(), {a2}, 3, 0, 0, false).ok);
        clipById(fx2.s(), a2)->speed = 2;
        QVERIFY(syncOffsets(fx2.s()).empty());
        clipById(fx2.s(), a2)->speed = 1;
        clipById(fx2.s(), a2)->mediaId = 9999;
        QVERIFY(syncOffsets(fx2.s()).empty());
        // Both reversed, the sound's source 5 frames off: slipped back exactly.
        Fixture fx3;
        auto r3 = placeMedia(fx3.p, fx3.s(), fx3.media, 30, 30, 100, V1, A1, false);
        Clip* v3 = clipById(fx3.s(), r3.created[0]);
        Clip* a3 = clipById(fx3.s(), r3.created[1]);
        v3->reverse = a3->reverse = true;
        a3->sourceIn += 5;
        QVERIFY(std::fabs(syncOffset(fx3.s(), a3->id)) > 0.5);
        QVERIFY(slipIntoSync(fx3.p, fx3.s(), a3->id).ok);
        QCOMPARE(syncOffset(fx3.s(), a3->id), 0.0);
        QCOMPARE(clipById(fx3.s(), a3->id)->sourceIn, v3->sourceIn);
        // Half a frame (both at 200 %, one frame apart in source) is not flagged: moving cannot fix it.
        a3->reverse = v3->reverse = false;
        a3->speed = v3->speed = 2;
        a3->sourceIn = v3->sourceIn + 1;
        QCOMPARE(syncOffset(fx3.s(), a3->id), 0.0);
        // The reference is the group's clip of the same media, not a linked cutaway that happens to come first.
        MediaItem other = *fx3.p.findMedia(fx3.media);
        other.id = fx3.p.newId();
        other.name = "cutaway.mov";
        fx3.p.media.push_back(other);
        a3->speed = v3->speed = 1;
        a3->sourceIn = v3->sourceIn;
        Clip cut = makeClip(fx3.p, other, TrackKind::Video, fx3.s());
        cut.start = 0, cut.duration = 20, cut.linkGroup = a3->linkGroup;
        Track* top = trackAt(fx3.s(), V1);
        top->clips.insert(top->clips.begin(), cut);  // first in the group
        a3 = clipById(fx3.s(), r3.created[1]);
        a3->start += 4;
        QCOMPARE(syncOffset(fx3.s(), a3->id), 4.0);
    }

    void trackGroupsEditTogether() {
        // Three audio tracks, each with a 10 s clip of its own microphone at the same place, grouped.
        Project p = makeDefaultProject();
        Sequence& s0 = *p.active();
        const TrackRef a1{TrackKind::Audio, 0}, a2{TrackKind::Audio, 1}, a3{TrackKind::Audio, 2};
        for (int k = 0; k < 3; ++k) {
            MediaItem m;
            m.id = p.newId();
            m.kind = MediaKind::Audio;
            m.name = "mic" + std::to_string(k) + ".wav";
            m.path = "/nonexistent/mic" + std::to_string(k) + ".wav";
            m.duration = 10.0;
            m.hasAudio = true;
            p.media.push_back(m);
            Clip c = makeClip(p, p.media.back(), TrackKind::Audio, s0);
            c.start = 30;
            c.duration = 240;
            QVERIFY(edit::overwrite(p, s0, {TrackKind::Audio, k}, c).ok);
        }
        const edit::Result made = edit::createTrackGroup(p, s0, "Dialogue", {a1, a2, a3});
        QVERIFY2(made.ok, made.error.c_str());
        const Id group = made.created.front();
        QVERIFY(!edit::createTrackGroup(p, s0, "dialogue", {a1}).ok);  // the name is taken
        QCOMPARE(groupTracks(s0, a2, GroupSwitch::Editing), (std::vector<TrackRef>{a2, a1, a3}));
        // What each track holds: its clips' place and source, and its fades.
        auto shape = [&](int k) {
            std::vector<std::tuple<FrameTime, FrameTime, double>> out;
            for (const Clip& c : p.active()->audioTracks[size_t(k)].clips) out.push_back({c.start, c.duration, c.sourceIn});
            return out;
        };
        auto same = [&] { return shape(0) == shape(1) && shape(1) == shape(2); };
        auto clipOn = [&](int k, size_t i) { return p.active()->audioTracks[size_t(k)].clips.at(i).id; };
        History h;
        // A cut on one track cuts all three at the same frame; one undo puts all three back.
        h.push("Add Edit", p);
        QVERIFY(edit::razorTogether(p, *p.active(), {a1}, 120).ok);
        QCOMPARE(p.active()->audioTracks[2].clips.size(), size_t(2));
        QVERIFY(same());
        QVERIFY(h.undo(p));
        QCOMPARE(p.active()->audioTracks[1].clips.size(), size_t(1));
        QVERIFY(edit::razorTogether(p, *p.active(), {a2}, 120).ok);
        QVERIFY(same());
        // A trim of the out edge of A2's second clip trims the others' (their edges are at the same frame).
        h.push("Trim", p);
        QCOMPARE(edit::trim(p, *p.active(), clipOn(1, 1), edit::Edge::Out, -30, edit::TrimMode::Normal).applied, FrameTime(-30));
        QVERIFY(same());
        QCOMPARE(p.active()->audioTracks[0].clips[1].end(), FrameTime(240));
        QVERIFY(h.undo(p));
        QCOMPARE(p.active()->audioTracks[2].clips[1].end(), FrameTime(270));
        QVERIFY(edit::trim(p, *p.active(), clipOn(1, 1), edit::Edge::Out, -30, edit::TrimMode::Normal).ok);
        // Selecting a clip selects its group mates; moving the selection moves all three.
        const std::vector<Id> picked = edit::expandGroups(*p.active(), {clipOn(2, 1)});
        QCOMPARE(picked.size(), size_t(3));
        h.push("Move", p);
        QVERIFY(edit::moveClips(p, *p.active(), picked, 15, 0, 0).ok);
        QVERIFY(same());
        QCOMPARE(p.active()->audioTracks[1].clips[1].start, FrameTime(135));
        // A fade on one gets the same fade on the others.
        QVERIFY(edit::addTransition(p, *p.active(), clipOn(0, 1), edit::Edge::Out, "crossfade", 12).ok);
        for (int k = 0; k < 3; ++k) QCOMPARE(p.active()->audioTracks[size_t(k)].transitions.size(), size_t(1));
        QVERIFY(edit::setTransitionDuration(*p.active(), p.active()->audioTracks[2].transitions[0].id, 20).ok);
        for (int k = 0; k < 3; ++k) QCOMPARE(p.active()->audioTracks[size_t(k)].transitions[0].duration, FrameTime(20));
        QVERIFY(edit::removeTransition(*p.active(), p.active()->audioTracks[1].transitions[0].id).ok);
        for (int k = 0; k < 3; ++k) QVERIFY(p.active()->audioTracks[size_t(k)].transitions.empty());
        // A delete of the first clip on one takes the first on all three.
        h.push("Delete", p);
        QVERIFY(edit::removeClips(p, *p.active(), edit::expandGroups(*p.active(), {clipOn(0, 0)}), false).ok);
        QVERIFY(same());
        QCOMPARE(p.active()->audioTracks[1].clips.size(), size_t(1));
        // Undone step by step: each of the move and the delete was one step for all three tracks.
        QVERIFY(h.undo(p));
        QCOMPARE(p.active()->audioTracks[2].clips.size(), size_t(2));
        QVERIFY(same());
        QVERIFY(h.undo(p));
        QCOMPARE(p.active()->audioTracks[0].clips[1].start, FrameTime(120));
        QVERIFY(same());
        // Mute and solo go to the group; with the mute switch off, to the one track.
        Sequence& s = *p.active();
        QVERIFY(edit::setTrackMuted(s, a3, true).ok);
        QVERIFY(s.audioTracks[0].muted && s.audioTracks[1].muted);
        QVERIFY(edit::setTrackSoloed(s, a1, true).ok);
        QVERIFY(s.audioTracks[2].solo);
        TrackGroup sw = *findTrackGroup(s, group);
        sw.mute = false;
        QVERIFY(edit::setTrackGroupSwitches(s, group, sw).ok);
        QVERIFY(edit::setTrackMuted(s, a3, false).ok);
        QVERIFY(!s.audioTracks[2].muted && s.audioTracks[0].muted);
        QVERIFY(edit::setTrackAutomationMode(s, a2, int(AutomationMode::Touch)).ok);
        for (int k = 0; k < 3; ++k) QCOMPARE(s.audioTracks[size_t(k)].automation, int(AutomationMode::Touch));
        // Suspended (the group, or every group at once), each track acts alone.
        s.groupsSuspended = true;
        QVERIFY(edit::razorTogether(p, s, {a1}, 200).ok);
        QCOMPARE(s.audioTracks[0].clips.size(), size_t(3));
        QCOMPARE(s.audioTracks[1].clips.size(), size_t(2));
        QCOMPARE(edit::expandGroups(s, {s.audioTracks[1].clips[1].id}).size(), size_t(1));
        s.groupsSuspended = false;
        QVERIFY(edit::suspendTrackGroup(s, group, true).ok);
        QCOMPARE(groupTracks(s, a1, GroupSwitch::Editing), (std::vector<TrackRef>{a1}));
        QVERIFY(edit::suspendTrackGroup(s, group, false).ok);
        // The group goes; its tracks stay.
        QVERIFY(edit::removeTrackGroup(s, group).ok);
        QVERIFY(s.trackGroups.empty() && s.audioTracks[1].group == 0);
    }

    // A track group holds whole track folders, and a track keeps its own setting of a group switch.
    void trackGroupsHoldFoldersAndPerTrackSwitches() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        const TrackRef v1{TrackKind::Video, 0}, a1{TrackKind::Audio, 0}, a2{TrackKind::Audio, 1}, a3{TrackKind::Audio, 2};
        MediaItem m;
        m.id = p.newId();
        m.kind = MediaKind::Audio;
        m.name = "mic.wav";
        m.path = "/nonexistent/mic.wav";
        m.duration = 10.0;
        m.hasAudio = true;
        p.media.push_back(m);
        for (int k = 0; k < 3; ++k) {
            Clip c = makeClip(p, p.media.back(), TrackKind::Audio, s);
            c.start = 30;
            c.duration = 240;
            QVERIFY(edit::overwrite(p, s, {TrackKind::Audio, k}, c).ok);
        }
        // A1 and A2 in the folder Dialogue; a group of the folder and V1.
        QVERIFY(edit::setTrackFolder(s, {a1, a2}, "Dialogue").ok);
        QVERIFY(!edit::createTrackGroup(p, s, "None", {}, {{TrackKind::Audio, "Nothing"}}).ok);  // (no such folder)
        const edit::Result made = edit::createTrackGroup(p, s, "Scene", {v1}, {{TrackKind::Audio, "Dialogue"}});
        QVERIFY2(made.ok, made.error.c_str());
        const Id group = made.created.front();
        QCOMPARE(groupMembers(s, group), (std::vector<TrackRef>{v1, a1, a2}));
        QVERIFY(trackAt(s, a1)->group == 0 && trackGroupOf(s, *trackAt(s, a1)) == group);
        // The group acts on every track in the folder: a cut on A1 cuts A2 (and not A3, outside it).
        QVERIFY(edit::razorTogether(p, s, {a1}, 120).ok);
        QCOMPARE(trackAt(s, a2)->clips.size(), size_t(2));
        QCOMPARE(trackAt(s, a3)->clips.size(), size_t(1));
        // A track put in the folder later is in the group too; taken out, it is not.
        QVERIFY(edit::setTrackFolder(s, {a3}, "Dialogue").ok);
        QCOMPARE(groupTracks(s, a1, GroupSwitch::Mute), (std::vector<TrackRef>{a1, v1, a2, a3}));
        QVERIFY(edit::setTrackMuted(s, a1, true).ok);
        QVERIFY(trackAt(s, a2)->muted && trackAt(s, a3)->muted && trackAt(s, v1)->muted);
        QVERIFY(edit::setTrackMuted(s, a1, false).ok);
        QVERIFY(edit::setTrackFolder(s, {a3}, "").ok);
        QCOMPARE(groupMembers(s, group), (std::vector<TrackRef>{v1, a1, a2}));
        // A track in a group of its own stays there though its folder is in another.
        const edit::Result other = edit::createTrackGroup(p, s, "Other", {a2});
        QVERIFY(other.ok);
        QCOMPARE(groupMembers(s, group), (std::vector<TrackRef>{v1, a1}));
        QVERIFY(edit::setTrackGroup(s, {a2}, 0).ok);
        QCOMPARE(groupMembers(s, group), (std::vector<TrackRef>{v1, a1, a2}));
        // Lock, solo and show are switches of their own.
        QVERIFY(edit::setTrackLocked(s, a2, true).ok);
        QVERIFY(trackAt(s, a1)->locked && trackAt(s, v1)->locked && !trackAt(s, a3)->locked);
        QVERIFY(edit::setTrackLocked(s, a1, false).ok);
        QVERIFY(!trackAt(s, a2)->locked && !trackAt(s, v1)->locked);
        TrackGroup sw = *findTrackGroup(s, group);
        sw.solo = false;
        sw.show = false;
        QVERIFY(edit::setTrackGroupSwitches(s, group, sw).ok);
        QCOMPARE(findTrackGroup(s, group)->folders, std::vector<std::string>{"A/Dialogue"});  // (kept)
        QVERIFY(edit::setTrackSoloed(s, a1, true).ok);
        QVERIFY(!trackAt(s, a2)->solo);
        QVERIFY(edit::setTrackSoloed(s, a1, false).ok);
        QVERIFY(edit::setTrackMuted(s, a1, true).ok);  // (mute on: A2 too; show off: not V1's picture)
        QVERIFY(trackAt(s, a2)->muted && !trackAt(s, v1)->muted);
        QVERIFY(edit::setTrackMuted(s, a1, false).ok);
        // A track whose switch differs from the group keeps it when the group's switch changes.
        QVERIFY(edit::setTrackGroupSwitch(s, a2, GroupSwitch::Mute, false).ok);
        QVERIFY(!edit::setTrackGroupSwitch(s, a2, GroupSwitch::Mute, false).ok);  // (no change)
        QVERIFY(edit::setTrackMuted(s, a1, true).ok);
        QVERIFY(!trackAt(s, a2)->muted);
        QVERIFY(edit::setTrackMuted(s, a1, false).ok);
        QVERIFY(edit::setTrackMuted(s, a2, true).ok);  // (its own mute reaches no one)
        QVERIFY(!trackAt(s, a1)->muted);
        QVERIFY(edit::setTrackMuted(s, a2, false).ok);
        sw = *findTrackGroup(s, group);
        sw.mute = false;
        QVERIFY(edit::setTrackGroupSwitches(s, group, sw).ok);
        sw.mute = true;
        QVERIFY(edit::setTrackGroupSwitches(s, group, sw).ok);
        QCOMPARE(trackAt(s, a2)->groupSwitches.at("mute"), false);
        QVERIFY(edit::setTrackMuted(s, a1, true).ok);
        QVERIFY(!trackAt(s, a2)->muted);
        QVERIFY(edit::setTrackMuted(s, a1, false).ok);
        // On while the group's is off, it acts with the other tracks that have it on.
        sw.editing = false;
        QVERIFY(edit::setTrackGroupSwitches(s, group, sw).ok);
        QVERIFY(edit::setTrackGroupSwitch(s, a1, GroupSwitch::Editing, true).ok);
        QCOMPARE(groupTracks(s, a1, GroupSwitch::Editing), std::vector<TrackRef>{a1});
        QVERIFY(edit::setTrackGroupSwitch(s, v1, GroupSwitch::Editing, true).ok);
        QCOMPARE(groupTracks(s, a1, GroupSwitch::Editing), (std::vector<TrackRef>{a1, v1}));
        QCOMPARE(groupTracks(s, a2, GroupSwitch::Editing), std::vector<TrackRef>{a2});
        // Following the group again.
        QVERIFY(edit::setTrackGroupSwitch(s, v1, GroupSwitch::Editing, std::nullopt).ok);
        QVERIFY(trackAt(s, v1)->groupSwitches.empty());
        // Saved and opened again: the folders and the tracks' own switches are kept.
        {
            Project again;
            std::string err;
            QVERIFY2(projectFromJson(projectToJson(p), again, &err), err.c_str());
            const Sequence& t = *again.active();
            QVERIFY(t.trackGroups == s.trackGroups);
            QCOMPARE(groupMembers(t, group), (std::vector<TrackRef>{v1, a1, a2}));
            QCOMPARE(trackAt(t, a2)->groupSwitches, (std::map<std::string, bool>{{"mute", false}}));
            QCOMPARE(trackAt(t, a1)->groupSwitches, (std::map<std::string, bool>{{"editing", true}}));
        }
        // A folder renamed stays in the group; one moved to another group leaves this one; the group removed, its
        // tracks' own switches go with it.
        QVERIFY(edit::renameFolder(s, TrackKind::Audio, "Dialogue", "Lines").ok);
        QCOMPARE(findTrackGroup(s, group)->folders, std::vector<std::string>{"A/Lines"});
        QVERIFY(edit::setGroupFolder(s, other.created.front(), TrackKind::Audio, "Lines", true).ok);
        QVERIFY(findTrackGroup(s, group)->folders.empty());
        QCOMPARE(groupMembers(s, other.created.front()), (std::vector<TrackRef>{a1, a2}));
        QVERIFY(edit::removeTrackGroup(s, other.created.front()).ok);
        QVERIFY(trackAt(s, a1)->groupSwitches.empty() && trackAt(s, a2)->groupSwitches.empty());
        QCOMPARE(groupMembers(s, group), std::vector<TrackRef>{v1});

        // A project saved before opens with the same groups: solo and a picture's output as its mute switch, lock
        // off, no folders, and saved again with none of the new keys.
        Project old;
        QVERIFY(loadProject(std::string(MONTAGE_TEST_DATA_DIR) + "/projects/track-groups-before-13-dec.montage", old));
        const Sequence& o = *old.active();
        QCOMPARE(o.trackGroups.size(), size_t(2));
        const TrackGroup& dialogue = o.trackGroups[0];
        QVERIFY(!dialogue.mute && !dialogue.solo && !dialogue.show && !dialogue.lock && !dialogue.volume && dialogue.editing);
        QVERIFY(dialogue.folders.empty());
        const TrackGroup& music = o.trackGroups[1];
        QVERIFY(music.mute && music.solo && music.show && !music.lock && !music.comp && music.suspended);
        QCOMPARE(groupMembers(o, dialogue.id), (std::vector<TrackRef>{v1, a1}));  // (A2 shares A1's folder only)
        QCOMPARE(groupMembers(o, music.id), std::vector<TrackRef>{a3});
        Project oldEdited = old;
        QVERIFY(!edit::setTrackMuted(*oldEdited.active(), a1, false).ok);
        QVERIFY(edit::setTrackMuted(*oldEdited.active(), a1, true).ok);
        QVERIFY(!trackAt(*oldEdited.active(), v1)->muted);
        QVERIFY(edit::setTrackLocked(*oldEdited.active(), a1, true).ok);
        QVERIFY(!trackAt(*oldEdited.active(), v1)->locked);
        const QString written = QString::fromStdString(projectToJson(old));
        for (const char* key : {"\"solo\"", "\"lock\"", "\"show\"", "\"folders\"", "\"groupSwitches\""}) QVERIFY2(!written.contains(QLatin1String(key)), key);
        Project reread;
        QVERIFY(projectFromJson(projectToJson(old), reread));
        QVERIFY(reread.active()->trackGroups == o.trackGroups);
    }

    void groupCompingAcrossTracks() {
        // A loop recording of three passes onto three grouped tracks (a boom and two radio mics): 6 s from 1 s at 30 fps.
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        const std::vector<TrackRef> tracks{{TrackKind::Audio, 0}, {TrackKind::Audio, 1}, {TrackKind::Audio, 2}};
        QVERIFY(edit::createTrackGroup(p, s, "Scene 4", tracks).ok);
        std::vector<std::vector<Id>> media(3);
        for (int t = 0; t < 3; ++t)
            for (int k = 0; k < 3; ++k) {
                MediaItem m;
                m.id = p.newId();
                m.kind = MediaKind::Audio;
                m.name = "mic" + std::to_string(t) + " pass " + std::to_string(k + 1) + ".wav";
                m.path = "/nonexistent/" + m.name;
                m.duration = 6.0;
                m.hasAudio = true;
                p.media.push_back(m);
                media[size_t(t)].push_back(m.id);
            }
        // A take already on A2 alone: the new passes are numbered after it on every track.
        QVERIFY(edit::addTakeLane(p, s, tracks[1], media[1][0], 30, "Take 1").ok);
        const edit::Result r = edit::addGroupLoopTakes(p, s, tracks, media, {true, true, true}, 30, 210);
        QVERIFY2(r.ok, r.error.c_str());
        QCOMPARE(r.created.size(), size_t(9 + 3));
        // Pass k shares a pass id, a take number and a colour on all three tracks.
        auto lane = [&](int t, int k) -> const TakeLane& {
            const auto& lanes = s.audioTracks[size_t(t)].lanes;
            return lanes[lanes.size() - 3 + size_t(k)];
        };
        for (int k = 0; k < 3; ++k) {
            QVERIFY(lane(0, k).pass != 0);
            QCOMPARE(lane(1, k).pass, lane(0, k).pass);
            QCOMPARE(lane(2, k).pass, lane(0, k).pass);
            QCOMPARE(takeNumber(lane(0, k)), k + 2);
            QCOMPARE(takeNumber(lane(2, k)), k + 2);
            QCOMPARE(lane(1, k).name, "Take " + std::to_string(k + 2));
            QCOMPARE(takeColor(lane(0, k)), takeColor(lane(2, k)));
            QVERIFY(!takeColor(lane(0, k)).empty());
            if (k) QVERIFY(lane(0, k).pass != lane(0, k - 1).pass && takeColor(lane(0, k)) != takeColor(lane(0, k - 1)));
        }
        QCOMPARE(edit::passLanes(s, tracks[2], lane(2, 0).id).size(), size_t(3));
        // Comping take 3 (the second pass) from 4 s to 7 s on A2 comps it on all three at the same frames, with its
        // joins' crossfades where they fall on the others.
        const edit::Result c = edit::compGroup(p, s, tracks[1], lane(1, 1).id, 120, 210);
        QVERIFY2(c.ok, c.error.c_str());
        QCOMPARE(c.created.size(), size_t(3));
        for (int t = 0; t < 3; ++t) {
            const Track& tr = s.audioTracks[size_t(t)];
            QCOMPARE(tr.clips.size(), size_t(2));
            QCOMPARE(tr.clips[1].start, FrameTime(120));
            QCOMPARE(tr.clips[1].end(), FrameTime(210));
            QCOMPARE(compLaneOf(tr, tr.clips[1]), lane(t, 1).id);
            QCOMPARE(tr.transitions.size(), size_t(1));
            QCOMPARE(edit::clipById(s, tr.transitions[0].clipB)->start, FrameTime(120));
        }
        // Rated on one, rated on all; with the comp switch off, one track at a time.
        QVERIFY(edit::rateGroupLane(s, tracks[0], lane(0, 2).id, 5).ok);
        QCOMPARE(lane(2, 2).rating, 5);
        TrackGroup g = s.trackGroups[0];
        g.comp = false;
        QVERIFY(edit::setTrackGroupSwitches(s, g.id, g).ok);
        QVERIFY(edit::compGroup(p, s, tracks[0], lane(0, 0).id, 60, 90).ok);
        QCOMPARE(s.audioTracks[0].clips.size(), size_t(4));
        QCOMPARE(s.audioTracks[1].clips.size(), size_t(2));
        // Pass ids and take numbers are saved and read back.
        QTemporaryDir dir;
        const std::string file = (dir.path() + "/groups.montage").toStdString();
        QVERIFY(saveProject(p, file));
        Project back;
        QVERIFY(loadProject(file, back));
        QCOMPARE(back.active()->audioTracks, p.active()->audioTracks);
        QCOMPARE(back.active()->trackGroups, p.active()->trackGroups);
    }

    void trackColoursInInterchange() {
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        const TrackRef v1{TrackKind::Video, 0}, a1{TrackKind::Audio, 0}, a2{TrackKind::Audio, 1};
        QVERIFY(edit::setTrackColor(s, {a1, a2}, "#C84646").ok);
        QCOMPARE(s.audioTracks[1].color, std::string("#c84646"));
        QVERIFY(edit::setTrackColor(s, {v1}, "3d8aff").ok);
        QVERIFY(!edit::setTrackColor(s, {v1}, "blue-ish").ok);
        QVERIFY(edit::setTrackColorClips(s, {a2}, true).ok);
        QVERIFY(edit::createTrackGroup(p, s, "Boom and radios", {a1, a2}).ok);
        TrackGroup g = s.trackGroups[0];
        g.pan = false;
        QVERIFY(edit::setTrackGroupSwitches(s, g.id, g).ok);
        double r = 0, gr = 0, b = 0;
        QVERIFY(trackColorRgb("#c84646", r, gr, b) && std::fabs(r - 200 / 255.0) < 1e-12);
        QCOMPARE(trackColorFromRgb(r, gr, b), std::string("#c84646"));
        // Saved and reopened.
        QTemporaryDir dir;
        const std::string file = (dir.path() + "/colours.montage").toStdString();
        QVERIFY(saveProject(p, file));
        Project back;
        QVERIFY(loadProject(file, back));
        QCOMPARE(back.active()->videoTracks[0].color, std::string("#3d8aff"));
        QCOMPARE(back.active()->audioTracks, s.audioTracks);
        QCOMPARE(back.active()->trackGroups, s.trackGroups);
        // A project from before groups and colours (none of their keys) reads as it did: no groups, no colours.
        {
            Project plain = makeDefaultProject();
            const std::string old = (dir.path() + "/plain.montage").toStdString();
            QVERIFY(saveProject(plain, old));
            QFile f(QString::fromStdString(old));
            QVERIFY(f.open(QIODevice::ReadOnly));
            const QByteArray text = f.readAll();
            QVERIFY(!text.contains("trackGroups") && !text.contains("\"color\"") && !text.contains("\"group\""));
            Project read;
            QVERIFY(loadProject(old, read));
            QVERIFY(read.active()->trackGroups.empty() && read.active()->audioTracks[0].color.empty() && !read.active()->audioTracks[0].group);
        }
        // OpenTimelineIO 0.18: each track's Color (red, green, blue, alpha), and the group in Montage's metadata.
        const std::string otio = exportOtio(p, s);
        const QJsonObject root = QJsonDocument::fromJson(QByteArray::fromStdString(otio)).object();
        const QJsonArray tracks = root.value("tracks").toObject().value("children").toArray();
        const QJsonObject a1Json = tracks.at(int(s.videoTracks.size())).toObject();
        const QJsonObject color = a1Json.value("color").toObject();
        QCOMPARE(color.value("OTIO_SCHEMA").toString(), QString("Color.1"));
        QVERIFY(std::fabs(color.value("r").toDouble() - 200 / 255.0) < 1e-9 && std::fabs(color.value("g").toDouble() - 70 / 255.0) < 1e-9);
        QCOMPARE(color.value("a").toDouble(), 1.0);
        QVERIFY(!tracks.at(1).toObject().contains("color"));  // V2 has none
        Project q;
        const ImportResult in = importOtio(q, otio);
        QVERIFY2(in.ok, in.error.c_str());
        const Sequence& qs = *q.findSequence(in.sequence);
        QCOMPARE(qs.videoTracks[0].color, std::string("#3d8aff"));
        QCOMPARE(qs.audioTracks[0].color, std::string("#c84646"));
        QVERIFY(qs.audioTracks[1].colorClips && !qs.audioTracks[0].colorClips);
        QCOMPARE(qs.trackGroups.size(), size_t(1));
        QCOMPARE(qs.trackGroups[0].name, std::string("Boom and radios"));
        QVERIFY(!qs.trackGroups[0].pan && qs.trackGroups[0].volume);
        QVERIFY(qs.audioTracks[0].group == qs.trackGroups[0].id && qs.audioTracks[1].group == qs.trackGroups[0].id && !qs.audioTracks[2].group);
        // A colour another tool wrote as a string reads too.
        QJsonObject other = root;
        QJsonObject stack = other.value("tracks").toObject();
        QJsonArray children = stack.value("children").toArray();
        QJsonObject v2 = children.at(1).toObject();
        v2["color"] = "#00FF80";
        children[1] = v2;
        stack["children"] = children;
        other["tracks"] = stack;
        Project q2;
        const ImportResult in2 = importOtio(q2, QJsonDocument(other).toJson().toStdString());
        QVERIFY(in2.ok);
        QCOMPARE(q2.findSequence(in2.sequence)->videoTracks[1].color, std::string("#00ff80"));
    }

    void projectFileRelinksRelativePaths() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QDir(dir.path()).mkpath("proj/media");
        QString mediaPath = dir.path() + "/proj/media/a.mov";
        QFile f(mediaPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("x");
        f.close();
        Fixture fx;
        fx.p.media[0].path = mediaPath.toStdString();
        std::string projPath = (dir.path() + "/proj/p.montage").toStdString();
        QVERIFY(saveProject(fx.p, projPath));
        // Move the whole folder; the absolute path breaks, the relative one still resolves.
        QVERIFY(QDir().rename(dir.path() + "/proj", dir.path() + "/moved"));
        Project back;
        QVERIFY(loadProject((dir.path() + "/moved/p.montage").toStdString(), back));
        QCOMPARE(QString::fromStdString(back.media[0].path), dir.path() + "/moved/media/a.mov");
    }
};

QTEST_GUILESS_MAIN(TestCore)
#include "test_core.moc"
