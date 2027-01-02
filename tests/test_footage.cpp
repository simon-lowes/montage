// Montage — footage as people bring it: phone clips whose frame rate wanders and that are held sideways, HDR from phones
// and drones, files in fragments, sound that starts before or after the picture, telemetry tracks, recordings a camera
// split into chapters, screen recordings that stand still for seconds. For each, that the timeline shows the right frame
// of the file at every frame (forwards, backwards, sought at random and through a proxy), and that picture and sound are
// together in the export from first to last, and in one that copies the footage instead of encoding it again. The files
// are made here (Footage.h).
#include <QtEndian>
#include <QtTest>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <random>
#include <set>
#include <thread>
#include <tuple>

#include "Footage.h"
#include "audio/ElasticAudio.h"
#include "audio/SpeechCleanup.h"
#include "audio/TimeStretch.h"
#include "automation/McpServer.h"
#include "core/EditOps.h"
#include "core/Effects.h"
#include "core/GraphicsTemplate.h"
#include "core/Interchange.h"
#include "core/Interpretation.h"
#include "core/Model.h"
#include "core/Production.h"
#include "core/ProjectIO.h"
#include "core/ProjectMerge.h"
#include "core/VersionCompare.h"
#include "media/Decoder.h"
#include "media/MediaReader.h"
#include "media/Loudness.h"
#include "render/Highlights.h"
#include "render/Liveliness.h"
#include "media/FrameTiming.h"
#include "media/HwAccel.h"
#include "media/ImageSequence.h"
#include "media/MediaPool.h"
#include "media/PacketUse.h"
#include "media/Proxy.h"
#include "media/Relink.h"
#include "render/AafExport.h"
#include "render/Adm.h"
#include "render/Compositor.h"
#include "render/Dcp.h"
#include "render/Exporter.h"
#include "render/Fdl.h"
#include "render/FrameRepair.h"
#include "render/FrameSpread.h"
#include "render/Iamf.h"
#include "render/Imf.h"
#include "render/Jpeg2000.h"
#include "render/ProjectManager.h"
#include "render/RenderFarm.h"
#include "render/TimeLabels.h"

using namespace montage;
using footage::seconds;
using footage::Spec;
using footage::steady;

namespace {

constexpr Rational k2997{30000, 1001}, k5994{60000, 1001}, k11988{120000, 1001};

// Frame times from the time each frame is shown for, in seconds.
std::vector<int64_t> timesOf(const std::vector<double>& each) {
    std::vector<int64_t> t;
    double at = 0;
    for (double d : each) t.push_back(std::llround(at * footage::kTicks)), at += d;
    return t;
}

struct Wander {
    std::mt19937 rng{7};
    double operator()(double a, double b) { return a + (b - a) * double(rng() % 100000) / 1e5; }
};

// What Montage should make of a file.
struct Wanted {
    Rational fps{0, 1};       // the clip's rate
    Rational sequence{0, 1};  // the sequence's that takes it as its first clip (the clip's, when none is given)
    bool variable = false;
    int width = 0, height = 0;  // as shown (the file's own, when 0)
    std::string space = "rec709";
    bool copies = false;      // an export of the same kind copies its frames
    double tick = 0.0001;     // how exactly the file says its times
    bool heldBack = false;    // its pictures start late by the ones the encoder held back
};

// Frame numbers written short: "0-21 21-25 59*18".
std::vector<int> numbersOf(const QString& text) {
    std::vector<int> out;
    for (const QString& part : text.split(' ', Qt::SkipEmptyParts)) {
        const QStringList run = part.split('-'), same = part.split('*');
        if (same.size() == 2) out.insert(out.end(), size_t(same[1].toInt()), same[0].toInt());
        else for (int n = run.front().toInt(); n <= run.back().toInt(); ++n) out.push_back(n);
    }
    return out;
}

// A project file as an earlier Montage saved one of these clips in it, and what that Montage showed and played of it.
struct Old {
    Spec spec;
    Rational fps{0, 1};       // as the header says
    double duration = 0;      // as the container says
    Rational conformed{0, 1}, sequence{30, 1};
    QString shows;            // the file's frame at each frame of the timeline
    bool upsideDown = false;  // a clip filmed mirrored was turned over instead
    std::vector<double> clicks;
};

struct Made {
    Project project;
    Sequence& seq() { return *project.active(); }
    MediaItem& media() { return project.media.back(); }
};

}  // namespace

class TestFootage : public QObject {
    Q_OBJECT

    QTemporaryDir dir_;
    std::string path(const std::string& name) { return dir_.filePath(QString::fromStdString(name)).toStdString(); }

    // The file on the timeline as the first clip of a new project.
    void place(const std::string& file, Made& out) {
        std::string err;
        out.project = makeDefaultProject();
        MediaItem m;
        QVERIFY2(probeMedia(file, m, &err), err.c_str());
        m.id = out.project.newId();
        out.project.media.push_back(m);
        edit::matchSequenceToMedia(out.seq(), out.media());
        const auto r = edit::placeMedia(out.project, out.seq(), m.id, 0, 0, -1, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false);
        QVERIFY2(r.ok, r.error.c_str());
    }

    static footage::Read shown(Made& made, FrameTime t, bool proxies = false) {
        RenderOptions ro;
        ro.useProxies = proxies;
        return footage::read(renderProgramFrame(made.project, made.seq(), t, ro));
    }

    // An export of the sequence: how many frames later than its click each flash comes up, in frames of the sequence.
    void flashesAndClicks(const std::string& file, double fps, std::vector<double>& apart, size_t& flashes, std::vector<int>* numbers = nullptr,
                          const std::vector<bool>* seen = nullptr) {
        std::vector<double> flash;
        bool was = false;
        for (const auto& [at, r] : footage::readAll(file)) {
            if (numbers) numbers->push_back(r.number);
            if (r.flash && !was) flash.push_back(at);
            was = r.flash;
        }
        std::string err;
        const auto sound = decodeAudio(file, 48000, &err);
        QVERIFY2(sound, err.c_str());
        std::vector<double> click = footage::clicks(*sound);
        if (seen) {
            QCOMPARE(click.size(), seen->size());
            for (size_t i = click.size(); i-- > 0;)
                if (!(*seen)[i]) click.erase(click.begin() + int64_t(i));
        }
        QCOMPARE(click.size(), flash.size());
        apart.clear();
        for (size_t i = 0; i < flash.size(); ++i) apart.push_back((flash[i] - click[i]) * fps);
        flashes = flash.size();
    }

    // Everything the head of this file says, of one file.
    void check(const Spec& s, const Wanted& want) {
        std::string err;
        QVERIFY2(footage::make(s, &err), err.c_str());
        Made made;
        place(s.path, made);
        if (QTest::currentTestFailed()) return;
        const MediaItem m = made.media();
        // What the clip is said to be.
        QCOMPARE(QString("%1/%2").arg(m.fps.num).arg(m.fps.den), QString("%1/%2").arg(want.fps.num).arg(want.fps.den));
        QCOMPARE(m.fastestFps > 0, want.variable);
        const int w = want.width ? want.width : s.width, h = want.height ? want.height : s.height;
        QCOMPARE(QSize(m.width, m.height), QSize(w, h));
        // The file starts at its first picture or its first sound, and is as long as the longer of them. (A file in
        // fragments has no edit list: its pictures come later than they were given by those its encoder held back.)
        double first = std::min(seconds(s.times.front()), s.sound.empty() ? 1e9 : s.soundFrom);
        const auto stored = footage::readAll(s.path);
        QCOMPARE(stored.size(), s.times.size());
        const double held = stored.front().first - (seconds(s.times.front()) - first);
        // (Matroska's starts with the sound the encoder puts before the first of its own)
        const bool matroska = s.path.find(".mkv") != std::string::npos || s.path.find(".webm") != std::string::npos;
        QVERIFY2(std::fabs(held) < (want.heldBack ? 0.1 : matroska ? 0.022 : 0.002), qPrintable(QString::number(held)));
        first -= held;
        const double length = seconds(s.times.back() + s.last) - first;
        QVERIFY2(m.duration > length - 0.02 && m.duration < length + 0.09, qPrintable(QString("%1 s, not %2").arg(m.duration).arg(length)));
        // The sequence it is the first clip of.
        const Rational rate = want.sequence.valid() ? want.sequence : want.fps;
        QCOMPARE(QString("%1/%2").arg(made.seq().fps.num).arg(made.seq().fps.den), QString("%1/%2").arg(rate.num).arg(rate.den));
        QCOMPARE(QSize(made.seq().width, made.seq().height), QSize(w + (w & 1), h + (h & 1)));
        QCOMPARE(made.seq().colorSpace, want.space);
        const double fps = rate.toDouble();
        const int frames = int(made.seq().duration());
        QVERIFY2(std::abs(frames - length * fps) < 3.1, qPrintable(QString("%1 frames of %2 s").arg(frames).arg(length)));

        // Forwards: every frame of the timeline shows a frame of the file within half a frame of its own time.
        std::vector<int> forwards;
        for (int k = 0; k < frames; ++k) {
            const footage::Read r = shown(made, k);
            QVERIFY2(r.number >= 0 && r.number < int(s.times.size()), qPrintable(QString("frame %1 shows no frame of the file").arg(k)));
            const double now = k / fps, room = 0.5 / fps + want.tick;
            const double from = seconds(s.times[size_t(r.number)]) - first;
            const double to = r.number + 1 < int(s.times.size()) ? seconds(s.times[size_t(r.number) + 1]) - first : 1e9;
            QVERIFY2(r.number == 0 || from - now <= room,
                     qPrintable(QString("frame %1 shows the file's %2, %3 of a frame early").arg(k).arg(r.number).arg((from - now) * fps)));
            QVERIFY2(now - to <= room, qPrintable(QString("frame %1 still shows the file's %2, %3 of a frame late").arg(k).arg(r.number).arg((now - to) * fps)));
            forwards.push_back(r.number);
        }
        QCOMPARE(forwards.front(), 0);
        // Backwards, and sought at random: the same frames.
        MediaPool::instance().clear();
        for (int k = frames - 1; k >= 0; --k) QVERIFY2(shown(made, k).number == forwards[size_t(k)], qPrintable(QString("frame %1, played backwards").arg(k)));
        MediaPool::instance().clear();
        std::mt19937 rng(1);
        for (int i = 0; i < 40; ++i) {
            const int k = int(rng() % unsigned(frames));
            QVERIFY2(shown(made, k).number == forwards[size_t(k)], qPrintable(QString("frame %1, sought").arg(k)));
        }
        // Through a proxy.
        const std::string proxy = s.path + ".proxy.mp4";
        QVERIFY2(createProxy(s.path, proxy, {}, {}, nullptr, &err), err.c_str());
        made.media().proxyPath = proxy;
        int differ = 0;
        for (int k = 0; k < frames; ++k) differ += shown(made, k, true).number != forwards[size_t(k)];
        QCOMPARE(differ, 0);
        made.media().proxyPath.clear();

        // Exported: each frame the one the timeline shows, and every flash within half a frame of its click.
        const bool hevc = s.encoder == "libx265";
        for (const bool copying : {false, true}) {
            if (copying && !want.copies) continue;
            ExportSettings e;
            e.path = s.path + (copying ? ".copied.mp4" : ".export.mov");
            e.preset = copying ? "veryfast" : "ultrafast";
            e.crf = 14;
            e.smartRender = copying;
            if (!copying) e.audioCodec = "pcm_s16le";
            if (copying && hevc) e.videoCodec = "libx265";
            int copied = 0;
            QVERIFY2(exportSequence(made.project, made.seq(), e, {}, nullptr, &err, nullptr, &copied), err.c_str());
            if (copying) QVERIFY2(copied > frames / 2, qPrintable(QString("%1 of %2 frames copied").arg(copied).arg(frames)));
            std::vector<int> numbers;
            std::vector<double> apart;
            size_t flashes = 0;
            if (s.sound.empty()) {
                for (const auto& [at, r] : footage::readAll(e.path)) numbers.push_back(r.number);
            } else {
                // (at a steady rate a clip whose frames wander has one now and then with no frame of the timeline's nearest
                // to it: a flash there is not seen, though its click is heard)
                std::vector<bool> seen;
                for (int f : s.flashes) seen.push_back(std::find(forwards.begin(), forwards.end(), f) != forwards.end());
                QVERIFY(std::count(seen.begin(), seen.end(), false) <= (want.variable ? 1 : 0));
                flashesAndClicks(e.path, fps, apart, flashes, &numbers, &seen);
                if (QTest::currentTestFailed()) return;
                for (size_t i = 0; i < apart.size(); ++i)
                    QVERIFY2(std::fabs(apart[i]) <= 0.5 + want.tick * fps + 0.01,
                             qPrintable(QString("%1 flash %2 is %3 frames after its click").arg(copying ? "copied:" : "exported:").arg(i).arg(apart[i])));
            }
            QCOMPARE(numbers, forwards);
        }
        MediaPool::instance().clear();
        for (const char* end : {"", ".proxy.mp4", ".export.mov", ".copied.mp4"}) QFile::remove(QString::fromStdString(s.path + end));
    }

    bool needs(const Spec& s) {
        for (const std::string& e : {s.encoder, s.sound.empty() ? s.encoder : s.sound})
            if (!footage::haveEncoder(e)) return false;
        const std::vector<int> takes = footage::formatsOf(avcodec_find_encoder_by_name(s.encoder.c_str()), false);
        return takes.empty() || std::find(takes.begin(), takes.end(), int(s.format)) != takes.end();
    }

private slots:
    void init() { QVERIFY(dir_.isValid()); }

    // The rate a clip is counted in and whether it varies, from the times between its frames.
    void ratesFromFrameTimes_data() {
        QTest::addColumn<std::vector<double>>("between");
        QTest::addColumn<double>("stated");
        QTest::addColumn<QString>("rate");  // "" when the header's is right
        QTest::addColumn<QString>("varies");
        auto n = [](int count, double fps) { return std::vector<double>(size_t(count), 1 / fps); };
        auto join = [](std::vector<double> a, const std::vector<double>& b) { return a.insert(a.end(), b.begin(), b.end()), a; };
        QTest::newRow("steady at what its header says") << n(300, 30000 / 1001.) << 30000 / 1001. << "" << "";
        QTest::newRow("a rate that is not a standard one, kept to") << n(300, 14.5) << 14.5 << "" << "";
        // A phone at 60 that fell to 24 for a moment in the dark: 58.73 on average, 59.94 when it can.
        QTest::newRow("58.73 on average") << join(n(585, 60000 / 1001.), n(6, 24)) << 58.73 << "60000/1001" << "24 to 60";
        QTest::newRow("120 guessed of 119.88") << n(600, 120000 / 1001.) << 120. << "120000/1001" << "";
        QTest::newRow("a clock of milliseconds taken for a rate") << n(300, 30) << 1000. << "30/1" << "";
        QTest::newRow("24 in the dark, 30 in the light") << join(n(60, 24), n(200, 30)) << 28.4 << "30/1" << "24 to 30";
        // A screen that stands still for eight seconds and is then moved about.
        QTest::newRow("a screen recording") << join(std::vector<double>{8, 0.5, 6}, n(100, 30)) << 5.9 << "30/1" << "0.3 to 30";
        // One frame in two hundred lost: still a steady clip.
        // A clock of 30 exactly whose ticks a phone's frames miss by up to 3 ms either way: 30, not 29.97.
        for (const int seed : {1, 2, 3, 4}) {
            std::vector<double> between;
            Wander wander{std::mt19937(unsigned(seed))};
            double was = 0;
            for (int i = 1; i <= 900; ++i) {
                const double now = i / 30. + wander(-0.003, 0.003);
                between.push_back(now - was), was = now;
            }
            QTest::addRow("a phone about an exact 30, %d", seed) << between << 30. << "30/1" << "29 to 31";
        }
        QTest::newRow("a frame lost") << join(join(n(150, 60), n(1, 30)), n(150, 60)) << 60. << "" << "";
    }
    void ratesFromFrameTimes() {
        QFETCH(std::vector<double>, between);
        QFETCH(double, stated);
        QFETCH(QString, rate);
        QFETCH(QString, varies);
        const AVRational q = av_d2q(stated, 100000);
        const FrameTiming t = frameTimingFrom(between, Rational{q.num, q.den}, 1.0 / 90000);
        QCOMPARE(t.rate.valid() ? QString("%1/%2").arg(t.rate.num).arg(t.rate.den) : QString(), rate);
        MediaItem m;
        if (t.variable) m.slowestFps = t.slowest, m.fastestFps = t.fastest;
        std::string slow, fast;
        QCOMPARE(variableRateText(m, slow, fast) ? QString::fromStdString(slow + " to " + fast) : QString(), varies);
    }

    void everydayFootage_data() {
        QTest::addColumn<Spec>("spec");
        QTest::addColumn<Wanted>("wanted");
        Wander wander;
        const std::set<int> flashes{10, 45, 80, 110, 140};
        auto add = [](const char* name, const Spec& s, const Wanted& w) { QTest::newRow(name) << s << w; };
        Spec base;
        base.width = 320, base.height = 180;
        base.flashes = flashes;

        {  // The usual file, to hold the others against: copied as it is by an export of the same kind.
            Spec s = base;
            s.path = "steady.mp4", s.rate = {30000, 1001}, s.times = steady(150, {30000, 1001}), s.last = 3003;
            Wanted w;
            w.fps = k2997, w.copies = true;
            add("steady", s, w);
        }
        {  // A phone's 30 frames a second: each a little long or a little short.
            Spec s = base;
            std::vector<double> each;
            for (int i = 0; i < 170; ++i) each.push_back(1 / 30. + wander(-0.003, 0.003));
            s.path = "phone.mp4", s.times = timesOf(each), s.soundRate = 44100;
            Wanted w;
            w.fps = k2997, w.variable = true;
            add("a phone's wandering 30", s, w);
        }
        {  // A phone at 60 that falls to 24 in the dark, back and forth.
            Spec s = base;
            std::vector<double> each;
            for (int i = 0; i < 180; ++i) each.push_back((i / 45) % 2 ? 1 / 24. : 1 / 60.);
            s.path = "dark.mp4", s.rate = {60, 1}, s.times = timesOf(each), s.last = 1500;
            Wanted w;
            w.fps = {60, 1}, w.variable = true;
            add("60 and 24 by turns", s, w);
        }
        {  // Anything from 24 to 60, sliding from one to the other, in a MOV with 44.1 kHz sound.
            Spec s = base;
            std::vector<double> each;
            for (int i = 0; i < 200; ++i) each.push_back(1 / (42 + 18 * std::sin(i / 20.)) + wander(-0.001, 0.001));
            s.path = "slide.mov", s.rate = {60, 1}, s.times = timesOf(each), s.last = 1500, s.soundRate = 44100;
            Wanted w;
            w.fps = k5994, w.variable = true;
            add("24 to 60, sliding", s, w);
        }
        {  // A camera that loses a frame now and then.
            Spec s = base;
            std::vector<double> each;
            for (int i = 0; i < 200; ++i) each.push_back(i % 47 == 46 ? 2 / 59.94 : 1 / 59.94);
            s.path = "lost.mp4", s.rate = {60000, 1001}, s.times = timesOf(each), s.last = 1500;
            Wanted w;
            w.fps = k5994, w.variable = true;
            add("frames lost at 59.94", s, w);
        }
        // Sound that starts after the picture, and before it, as edit lists and offsets have it.
        for (const auto& [name, file, sound, picture] : {std::tuple<const char*, const char*, double, double>{"sound late", "late.mp4", 0.5, 0},
                                                         {"sound early", "early.mov", 0, 0.43},
                                                         {"sound a hundredth late", "hair.mp4", 0.013, 0}}) {
            Spec s = base;
            s.path = file, s.times = steady(150, {30, 1}, std::llround(picture * footage::kTicks)), s.soundFrom = sound;
            s.flashes = {20, 45, 80, 110, 140};
            Wanted w;
            w.fps = {30, 1}, w.copies = true;
            add(name, s, w);
        }
        for (const char* file : {"fragments.mp4", "fragments.mov"}) {  // Written in fragments, with no edit list: the picture starts two frames in.
            Spec s = base;
            s.path = file, s.rate = {25, 1}, s.times = steady(150, {25, 1}), s.last = 3600;
            s.muxer = {{"movflags", "frag_keyframe+empty_moov+default_base_moof"}};
            Wanted w;
            w.fps = {25, 1}, w.heldBack = true, w.copies = true;
            add(file, s, w);
        }
        {  // Sound with pieces missing (a recorder that writes none while nothing is heard).
            Spec s = base;
            s.path = "gaps.mkv", s.times = steady(240, {30, 1}), s.sound = "libopus", s.flashes = {10, 45, 80, 130, 200, 230};
            s.soundGaps = {{3, 4}, {5, 5.5}};
            Wanted w;
            w.fps = {30, 1}, w.tick = 0.001;
            add("sound with gaps", s, w);
        }
        {  // A drone: 119.88 frames a second of 10-bit HLG, telemetry beside it.
            Spec s = base;
            s.path = "drone.mov", s.encoder = "libx265", s.format = AV_PIX_FMT_YUV420P10LE, s.rate = {120000, 1001};
            s.times = steady(240, {120000, 1001}), s.last = 751, s.flashes = {20, 100, 200}, s.dataTracks = 2;
            s.primaries = AVCOL_PRI_BT2020, s.transfer = AVCOL_TRC_ARIB_STD_B67, s.matrix = AVCOL_SPC_BT2020_NCL;
            Wanted w;
            w.fps = k11988, w.sequence = k5994, w.space = "rec2100hlg";
            add("a drone's 119.88 in HLG", s, w);
        }
        {  // A phone's 10-bit HDR, in PQ, copied as it is into an export of the same kind.
            Spec s = base;
            s.path = "pq.mov", s.encoder = "libx265", s.format = AV_PIX_FMT_YUV420P10LE, s.rate = {30, 1}, s.times = steady(150, {30, 1});
            s.primaries = AVCOL_PRI_BT2020, s.transfer = AVCOL_TRC_SMPTE2084, s.matrix = AVCOL_SPC_BT2020_NCL;
            Wanted w;
            w.fps = {30, 1}, w.space = "rec2100pq", w.copies = true;
            add("10-bit HEVC in PQ", s, w);
        }
        {  // An action camera's slow motion.
            Spec s = base;
            s.path = "slow.mp4", s.rate = {240000, 1001}, s.times = steady(360, {240000, 1001}), s.last = 375, s.flashes = {40, 200, 320}, s.dataTracks = 1;
            Wanted w;
            w.fps = {240000, 1001}, w.sequence = k5994;
            add("an action camera's 239.76", s, w);
        }
        const std::vector<double> still = [] {  // one frame for seconds on end, then a window dragged about
            std::vector<double> each{1 / 30., 1 / 30., 1 / 30., 2, 1 / 30., 1 / 30., 1.5, 1 / 30., .2, 1 / 30., 1};
            each.insert(each.end(), 30, 1 / 30.);
            each.push_back(1);
            return each;
        }();
        for (const auto& [name, file, encoder, format] :
             {std::tuple<const char*, const char*, const char*, AVPixelFormat>{"a screen, 4:4:4 in MP4", "screen.mp4", "libx264", AV_PIX_FMT_YUV444P},
              {"a screen, RGB in Matroska", "screen.mkv", "libx264rgb", AV_PIX_FMT_BGR24}}) {
            Spec s = base;
            s.path = file, s.encoder = encoder, s.format = format, s.width = 486, s.height = 267, s.times = timesOf(still), s.last = 90000;
            s.bFrames = 0, s.gop = 250, s.flashes = {4, 7, 9, 20, 41};
            if (std::string(encoder) == "libx264rgb") s.matrix = AVCOL_SPC_RGB;
            Wanted w;
            w.fps = {30, 1}, w.variable = true, w.tick = 0.001;
            add(name, s, w);
        }
        for (const char* file : {"sudden.mkv", "sudden.mp4"}) {
            // Moving from its first frame, then hardly: the header has the average, a seventh of what it starts with.
            Spec s = base;
            std::vector<double> each(12, 1 / 60.);
            for (int burst = 0; burst < 5; ++burst) {
                each.insert(each.end(), {.7, .9, .6});
                each.insert(each.end(), 12, 1 / 60.);
            }
            s.path = file, s.rate = {60, 1}, s.times = timesOf(each), s.last = 1500, s.bFrames = 0, s.flashes = {13, 28, 43, 58};
            if (std::string(file) == "sudden.mkv") s.muxer = {{"live", "1"}};
            Wanted w;
            w.fps = {60, 1}, w.variable = true, w.tick = 0.0011;
            add(file, s, w);
        }
        for (const auto& [name, file, sound] : {std::tuple<const char*, const char*, const char*>{"a browser's recording", "browser.webm", "libopus"},
                                                {"a recording cut off", "cut.mkv", "aac"}}) {
            // No length in the header and no rate: frames when something moved.
            Spec s = base;
            const bool webm = std::string(file) == "browser.webm";
            std::vector<double> each;
            for (int i = 0; i < 130; ++i) each.push_back(wander(0, 1) < .06 ? wander(.1, .7) : wander(.016, .034));
            s.path = file, s.encoder = webm ? "libvpx-vp9" : "libx264", s.sound = sound, s.times = timesOf(each), s.bFrames = 0, s.gop = 60;
            s.flashes = {10, 45, 80, 120}, s.muxer = {{"live", "1"}};
            Wanted w;
            w.fps = k5994, w.variable = true, w.tick = 0.0011;
            add(name, s, w);
        }
    }
    void everydayFootage() {
        QFETCH(Spec, spec);
        QFETCH(Wanted, wanted);
        if (!needs(spec)) QSKIP("This FFmpeg lacks the encoder for it");
        spec.path = path(spec.path);
        check(spec, wanted);
    }

    // Held sideways or upside down, and mirrored: eight ways a phone's file can say it is to be shown, all of them the
    // right way round on the timeline and in a proxy, and the sequence upright with them.
    void heldAnyWay() {
        for (const bool mirrored : {false, true})
            for (const int turn : {0, 90, 180, 270}) {
                Spec s;
                s.path = path("held.mov"), s.width = 320, s.height = 180, s.times = steady(12, {30, 1}), s.flashes = {5}, s.turned = true;
                av_display_rotation_set(s.display, turn);
                if (mirrored) av_display_matrix_flip(s.display, 1, 0);
                std::string err;
                QVERIFY2(footage::make(s, &err), err.c_str());
                const QByteArray how = QString("%1 degrees%2").arg(turn).arg(mirrored ? ", mirrored" : "").toUtf8();
                Made made;
                place(s.path, made);
                if (QTest::currentTestFailed()) return;
                const bool upright = turn % 180 != 0;
                QVERIFY2(QSize(made.seq().width, made.seq().height) == (upright ? QSize(180, 320) : QSize(320, 180)), how);
                for (int k = 0; k < 12; ++k) QVERIFY2(shown(made, k).number == k, how);
                const std::string proxy = path("held-proxy.mp4");
                QVERIFY2(createProxy(s.path, proxy, {}, {}, nullptr, &err), err.c_str());
                made.media().proxyPath = proxy;
                for (int k = 0; k < 12; ++k) QVERIFY2(shown(made, k, true).number == k, how + " through a proxy");
                made.media().proxyPath.clear();
                // An export of the same kind does not copy pictures that are shown turned.
                ExportSettings e;
                e.path = path("held-export.mp4"), e.preset = "ultrafast";
                int copied = 0;
                QVERIFY2(exportSequence(made.project, made.seq(), e, {}, nullptr, &err, nullptr, &copied), err.c_str());
                if (turn != 0 || mirrored) QCOMPARE(copied, 0);
                int k = 0;
                for (const auto& [at, r] : footage::readAll(e.path)) QVERIFY2(r.number == k++, how + " exported");
                QCOMPARE(k, 12);
                MediaPool::instance().clear();
            }
    }

    // A recording an action camera split at 4 GB: the chapters placed one after another play as one, every frame once and
    // the sound going on across the join.
    void chaptersJoin() {
        const std::vector<int64_t> all = steady(180, {60000, 1001});
        Made made;
        std::set<int> everyFlash;
        for (int chapter = 0; chapter < 3; ++chapter) {
            Spec s;
            s.path = path("GX01000" + std::to_string(chapter) + ".mp4"), s.rate = {60000, 1001}, s.last = 1501;
            s.times = steady(60, {60000, 1001}), s.flashes = {7, 55}, s.dataTracks = 1;
            s.soundTo = seconds(all[60]) + 0.015;  // (a packet that ends after the last picture does)
            s.firstNumber = chapter * 60;
            std::string err;
            QVERIFY2(footage::make(s, &err), err.c_str());
            if (chapter == 0) {
                place(s.path, made);
                if (QTest::currentTestFailed()) return;
                continue;
            }
            MediaItem m;
            QVERIFY2(probeMedia(s.path, m, &err), err.c_str());
            m.id = made.project.newId();
            made.project.media.push_back(m);
            const auto r = edit::placeMedia(made.project, made.seq(), m.id, made.seq().duration(), 0, -1, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false);
            QVERIFY2(r.ok, r.error.c_str());
        }
        QCOMPARE(made.seq().duration(), FrameTime(180));
        for (int k = 0; k < 180; ++k) QCOMPARE(shown(made, k).number, k);
        ExportSettings e;
        e.path = path("chapters.mov"), e.preset = "ultrafast", e.crf = 14, e.audioCodec = "pcm_s16le";
        std::string err;
        QVERIFY2(exportSequence(made.project, made.seq(), e, {}, nullptr, &err), err.c_str());
        std::vector<double> apart;
        size_t flashes = 0;
        flashesAndClicks(e.path, 60000 / 1001., apart, flashes);
        if (QTest::currentTestFailed()) return;
        QCOMPARE(flashes, size_t(6));
        for (double d : apart) QVERIFY2(std::fabs(d) < 0.1, qPrintable(QString::number(d)));
    }

    // The first clip sets an empty sequence up, and what was marked on it stays at its moment; one that has been set up for
    // scene-referred or HDR work keeps its colour space.
    void firstClipSetsTheSequence() {
        MediaItem m;
        m.kind = MediaKind::Video, m.hasVideo = true, m.width = 1080, m.height = 1920, m.fps = k5994, m.colorSpace = "rec2100hlg", m.duration = 10;
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        s.fps = {24, 1};
        s.playhead = 48, s.inPoint = 24, s.outPoint = 71;
        Marker mk;
        mk.t = 36, mk.duration = 12;
        s.markers.push_back(mk);
        QVERIFY(edit::matchSequenceToMedia(s, m));
        QCOMPARE(QSize(s.width, s.height), QSize(1080, 1920));
        QCOMPARE(s.colorSpace, std::string("rec2100hlg"));
        QVERIFY(s.fps == k5994);
        QCOMPARE(s.playhead, FrameTime(120));
        QCOMPARE(s.inPoint, FrameTime(60));
        QCOMPARE(s.outPoint, FrameTime(179));
        QCOMPARE(s.markers[0].t, FrameTime(90));
        QCOMPARE(s.markers[0].duration, FrameTime(30));
        for (const auto& [file, sequence] : std::vector<std::pair<Rational, Rational>>{
                 {{24000, 1001}, {24000, 1001}}, {{25, 1}, {25, 1}}, {{50, 1}, {50, 1}}, {{100, 1}, {50, 1}}, {k11988, k5994}, {{120, 1}, {60, 1}}, {{240, 1}, {60, 1}}, {{15, 1}, {30, 1}}}) {
            Sequence empty = *makeDefaultProject().active();
            m.fps = file;
            edit::matchSequenceToMedia(empty, m);
            QVERIFY2(empty.fps == sequence, qPrintable(QString("%1 gives %2").arg(file.toDouble()).arg(empty.fps.toDouble())));
        }
        Sequence chosen = *makeDefaultProject().active();
        chosen.colorSpace = "rec2100pq";
        edit::matchSequenceToMedia(chosen, m);
        QCOMPARE(chosen.colorSpace, std::string("rec2100pq"));
        Sequence scene = *makeDefaultProject().active();
        scene.workingSpace = "acescct";
        edit::matchSequenceToMedia(scene, m);
        QCOMPARE(scene.colorSpace, std::string("rec709"));
        // Rec.709 that was asked for is kept too, and still is once saved. In a project that cannot say it was asked for (an
        // older one), it counts as having been.
        Project asked = makeDefaultProject();
        QVERIFY(!asked.active()->colorSpaceChosen);
        asked.active()->colorSpaceChosen = true;
        std::string err;
        Project back;
        QVERIFY2(projectFromJson(projectToJson(asked), back, &err), err.c_str());
        edit::matchSequenceToMedia(*back.active(), m);
        QCOMPARE(back.active()->colorSpace, std::string("rec709"));
        Project fresh;
        QVERIFY2(projectFromJson(projectToJson(makeDefaultProject()), fresh, &err), err.c_str());
        edit::matchSequenceToMedia(*fresh.active(), m);
        QCOMPARE(fresh.active()->colorSpace, std::string("rec2100hlg"));
        QJsonObject old = QJsonDocument::fromJson(QByteArray::fromStdString(projectToJson(makeDefaultProject()))).object();
        old.remove("footageReading");
        Project older;
        QVERIFY2(projectFromJson(QJsonDocument(old).toJson().toStdString(), older, &err), err.c_str());
        edit::matchSequenceToMedia(*older.active(), m);
        QCOMPARE(older.active()->colorSpace, std::string("rec709"));
    }

    // What was read of a clip's frame times is kept in the project; a project saved before any was read shows its clips as
    // it did.
    void keptInTheProject() {
        Project p = makeDefaultProject();
        MediaItem m;
        m.id = p.newId(), m.kind = MediaKind::Video, m.hasVideo = true, m.path = "clip.mp4", m.fps = k5994, m.duration = 4;
        p.media.push_back(m);
        QVERIFY(projectToJson(p).find("variableFps") == std::string::npos && projectToJson(p).find("frameLead") == std::string::npos);
        p.media[0].slowestFps = 24, p.media[0].fastestFps = 60.2, p.media[0].frameLead = 0.0042;
        Project q;
        std::string err;
        QVERIFY2(projectFromJson(projectToJson(p), q, &err), err.c_str());
        QCOMPARE(q.media.at(0).slowestFps, 24.0);
        QCOMPARE(q.media.at(0).fastestFps, 60.2);
        QCOMPARE(q.media.at(0).frameLead, 0.0042);
        QCOMPARE(pictureMoment(m, "clip.mp4", 1.5), 1.5);
    }

    // A screen recording's odd height is made even by one line of the sequence, not by moving every line half a pixel: text
    // one pixel fine stays as sharp as it is in the file.
    void oddSizesStaySharp() {
        Spec s;
        s.path = path("odd.mkv"), s.encoder = "libx264rgb", s.format = AV_PIX_FMT_BGR24, s.matrix = AVCOL_SPC_RGB, s.width = 486, s.height = 267;
        s.times = steady(3, {30, 1}), s.sound.clear(), s.bFrames = 0, s.picture = Spec::Lines, s.coder = {{"crf", "0"}};
        if (!needs(s)) QSKIP("This FFmpeg lacks x264's RGB");
        std::string err;
        QVERIFY2(footage::make(s, &err), err.c_str());
        Made made;
        place(s.path, made);
        if (QTest::currentTestFailed()) return;
        const Image img = renderProgramFrame(made.project, made.seq(), 1, {});
        QCOMPARE(QSize(img.width, img.height), QSize(486, 268));
        // (every other line white: the brightest and darkest of the middle of the picture)
        float least = 1, most = 0;
        for (int y = 100; y < 160; ++y) least = std::min(least, img.at(200, y)[1]), most = std::max(most, img.at(200, y)[1]);
        QVERIFY2(least < 0.02f && most > 0.98f, qPrintable(QString("%1 to %2").arg(least).arg(most)));
    }

    // A drive that does not answer once: every frame after it is still the right one, played and exported. One that never
    // answers again leaves the last frame standing, and the export says that it is not whole.
    void aReadThatFailsIsNotTheEnd() {
        Spec s;
        s.path = path("unread.mp4"), s.times = steady(240, {30, 1}), s.sound.clear();
        std::string err;
        QVERIFY2(footage::make(s, &err), err.c_str());
        Made made;
        place(s.path, made);
        if (QTest::currentTestFailed()) return;
        struct Reset {
            ~Reset() { failReadsForTesting(0, 0), MediaPool::instance().clear(); }
        } reset;
        MediaPool::instance().clear();
        failReadsForTesting(70, 1);
        for (int k = 0; k < 240; ++k) QCOMPARE(shown(made, k).number, k);
        ExportSettings e;
        e.path = path("unread-export.mp4"), e.preset = "ultrafast", e.crf = 14, e.smartRender = false;
        MediaPool::instance().clear();
        failReadsForTesting(100, 1);
        QVERIFY2(exportSequence(made.project, made.seq(), e, {}, nullptr, &err), err.c_str());
        int k = 0;
        for (const auto& [at, r] : footage::readAll(e.path)) QCOMPARE(r.number, k++);
        QCOMPARE(k, 240);
        MediaPool::instance().clear();
        failReadsForTesting(100, 1 << 30);
        err.clear();
        QVERIFY(!exportSequence(made.project, made.seq(), e, {}, nullptr, &err));
        QVERIFY2(err.find(s.path) != std::string::npos, err.c_str());
        // Back again: what stood in for the frames that could not be read was not kept.
        failReadsForTesting(0, 0);
        for (int i : {60, 150, 239}) QTRY_COMPARE_WITH_TIMEOUT(shown(made, i).number, i, 10000);
    }

    // Every kind of delivery says so when a picture or the sound could not be read, not only a movie: packages for cinemas
    // and broadcasters, immersive sound, stills. What is not whole is not left to be taken for one that is, and the same
    // delivery is whole once the drive is back.
    void deliveriesAreWholeOrSaySo() {
        Spec s;
        s.path = path("delivered.mp4"), s.rate = {24, 1}, s.times = steady(48, {24, 1}), s.last = 3750, s.flashes = {10, 30};
        std::string err;
        QVERIFY2(footage::make(s, &err), err.c_str());
        Made made;
        place(s.path, made);
        if (QTest::currentTestFailed()) return;
        const Project& p = made.project;
        const Sequence& seq = made.seq();
        struct Reset {
            ~Reset() { failReadsForTesting(0, 0), MediaPool::instance().clear(); }
        } reset;
        DcpSettings dcp;
        dcp.title = "Delivered", dcp.sign = false;
        ImfSettings imf;
        imf.title = "Delivered";
        struct Delivery {
            const char* name;
            bool pictures, sound;
            std::function<bool(const std::string& to)> make;
        };
        std::vector<Delivery> all = {
            {"DCP", true, true, [&](const std::string& to) { return exportDcp(p, seq, dcp, to, nullptr, {}, &err); }},
            {"ADM", false, true, [&](const std::string& to) { return exportAdmBwf(p, seq, {}, to + "/adm.wav", nullptr, {}, &err); }},
            {"IAMF", false, true, [&](const std::string& to) { return exportIamf(p, seq, {}, to + "/iamf.mp4", nullptr, {}, &err); }},
            {"still", true, false, [&](const std::string& to) { return exportStill(p, seq, 40, to + "/still.png", &err); }},
        };
        if (openJpegAvailable())
            all.push_back({"IMF", true, true, [&](const std::string& to) { return exportImf(p, seq, imf, to, nullptr, {}, &err); }});
        for (const Delivery& d : all) {
            const std::string to = path(std::string("delivery-") + d.name);
            QVERIFY(QDir().mkpath(QString::fromStdString(to)));
            auto left = [&] { return QDir(QString::fromStdString(to)).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot); };
            for (const bool sound : {false, true}) {
                if (!(sound ? d.sound : d.pictures)) continue;
                MediaPool::instance().clear();
                failReadsForTesting(sound || !d.sound ? 8 : 30, 1 << 30, s.path, sound);
                err.clear();
                QVERIFY2(!d.make(to), qPrintable(QString("%1 without its %2").arg(d.name, sound ? "sound" : "pictures")));
                QVERIFY2(err.find(s.path) != std::string::npos, qPrintable(QString("%1: %2").arg(d.name, err.c_str())));
                QVERIFY2(left().isEmpty(), qPrintable(QString("%1 left %2").arg(d.name, left().join(", "))));
                failReadsForTesting(0, 0);
            }
            // (its sound as it was read in part still remembered: an export reads it again)
            if (!d.sound) MediaPool::instance().clear();
            QVERIFY2(d.make(to), qPrintable(QString("%1: %2").arg(d.name, err.c_str())));
            QVERIFY2(!left().isEmpty(), d.name);
        }
        // A render farm's share of a package: the frames after the one that could not be read are not coded.
        dcp.codestreams = path("dcp-share"), dcp.codeTo = 48;
        imf.codestreams = path("imf-share"), imf.codeTo = 48;
        for (const Delivery& d : all) {
            if (!d.pictures || !d.sound) continue;
            MediaPool::instance().clear();
            failReadsForTesting(30, 1 << 30, s.path);
            err.clear();
            QVERIFY2(!d.make(path("shares")), d.name);
            QVERIFY2(err.find(s.path) != std::string::npos, qPrintable(QString("%1: %2").arg(d.name, err.c_str())));
        }
        for (const std::string& codes : {dcp.codestreams, imf.codestreams})
            QVERIFY(QDir(QString::fromStdString(codes)).entryList(QDir::Files).size() < 48);
    }

    // While a drive is away whoever asks for a frame is given the last there was, and is held up once, not each time the
    // file is tried again. Back again, the right frames come.
    void aDriveThatIsAwayIsWaitedForOnce() {
        Spec s;
        s.path = path("away.mp4"), s.times = steady(120, {30, 1}), s.sound.clear(), s.bFrames = 0;
        std::string err;
        QVERIFY2(footage::make(s, &err), err.c_str());
        struct Reset {
            ~Reset() { failReadsForTesting(0, 0); }
        } reset;
        VideoDecoder dec;
        QVERIFY2(dec.open(s.path, &err), err.c_str());
        failReadsForTesting(20, 1 << 30, s.path);
        for (int k = 0; k < 120 && !dec.stoodIn(); ++k) QVERIFY(dec.frameAt(k / 30.0 + 0.01));
        QVERIFY(dec.stoodIn());
        // (tried again a second after the last time; the quickest of three, as the machine can be busy with other things)
        qint64 quickest = 1 << 30;
        for (int i = 0; i < 3; ++i) {
            QTest::qSleep(1100);
            QElapsedTimer asked;
            asked.start();
            QVERIFY(dec.frameAt(40 / 30.0 + 0.01));
            quickest = std::min(quickest, asked.elapsed());
            QVERIFY(dec.stoodIn());
        }
        QVERIFY2(quickest < 300, qPrintable(QString("%1 ms").arg(quickest)));
        failReadsForTesting(0, 0);
        QTest::qSleep(1100);
        const Frame16Ptr f = dec.frameAt(40 / 30.0 + 0.01);
        QVERIFY(f && !dec.stoodIn());
        QVERIFY2(std::fabs(f->pts - 40 / 30.0) < 0.001, qPrintable(QString::number(f->pts)));
    }

    // Frames made from later ones are not decoded when they are shown, and a recorder can space the one evenly while the
    // other varies: a clip's rate is the one it is shown at, whether the file has a table of its frames or is in fragments
    // (the first of which can stand where the table would). Frames a trim hides are none of it.
    void frameTimesAreThoseShown() {
        std::vector<double> each;
        for (int i = 0; i < 180; ++i) each.push_back((i / 45) % 2 ? 1 / 24. : 1 / 30.);
        for (const char* name : {"decoded-evenly.mp4", "decoded-evenly.mov", "decoded-in-fragments.mp4", "first-fragment-in-head.mp4"}) {
            Spec s;
            s.path = path(name), s.times = timesOf(each), s.last = 3750, s.evenDecode = true, s.sound.clear();
            if (std::strstr(name, "fragments")) s.muxer = {{"movflags", "frag_keyframe+empty_moov+default_base_moof"}};
            if (std::strstr(name, "first-fragment")) s.muxer = {{"movflags", "frag_keyframe"}};
            std::string err;
            QVERIFY2(footage::make(s, &err), err.c_str());
            MediaItem m;
            QVERIFY2(probeMedia(s.path, m, &err), err.c_str());
            QVERIFY2(std::fabs(m.fastestFps - 30) < 0.1 && std::fabs(m.slowestFps - 24) < 0.1,
                     qPrintable(QString("%1: %2 to %3").arg(name).arg(m.slowestFps).arg(m.fastestFps)));
            QCOMPARE(QString("%1/%2").arg(m.fps.num).arg(m.fps.den), QString("30/1"));
        }
        // Two seconds at 30 and the rest at 24, all from one key frame: trimmed without being encoded again to what was
        // filmed at 24, by the list of what is shown (from when in the track, by its own clock, and for how long by the
        // file's, which runs at a thousand a second or, as newer FFmpegs write it, at what suits its tracks).
        each.clear();
        for (int i = 0; i < 180; ++i) each.push_back(i < 60 ? 1 / 30. : 1 / 24.);
        Spec s;
        s.path = path("whole.mp4"), s.times = timesOf(each), s.last = 3750, s.gop = 300, s.sound.clear();
        std::string err;
        QVERIFY2(footage::make(s, &err), err.c_str());
        QFile whole(QString::fromStdString(s.path));
        QVERIFY(whole.open(QIODevice::ReadOnly));
        QByteArray bytes = whole.readAll();
        const qsizetype head = std::max<qsizetype>(0, bytes.lastIndexOf("moov")), clock = bytes.indexOf("mvhd", head) + 4;
        QVERIFY(clock > 4 && clock + 16 <= bytes.size() && bytes[clock] == 0);  // (its times of four bytes)
        const quint32 second = qFromBigEndian<quint32>(bytes.constData() + clock + 12);
        const qsizetype list = bytes.indexOf("elst", head) + 4;
        QVERIFY(list > 4 && list + 20 <= bytes.size());
        QCOMPARE(bytes.mid(list, 8), QByteArray("\0\0\0\0\0\0\0\1", 8));  // (one stretch, its numbers of four bytes)
        char* const stretch = bytes.data() + list + 8;
        QVERIFY(second > 0);
        QCOMPARE(std::lround(10.0 * qFromBigEndian<quint32>(stretch) / second), 70L);
        qToBigEndian<quint32>(qFromBigEndian<quint32>(stretch) - 2 * second, stretch);
        qToBigEndian<quint32>(qFromBigEndian<quint32>(stretch + 4) + 2 * footage::kTicks, stretch + 4);
        QFile trimmed(QString::fromStdString(path("trimmed.mp4")));
        QVERIFY(trimmed.open(QIODevice::WriteOnly) && trimmed.write(bytes) == bytes.size());
        trimmed.close();
        MediaItem before, after;
        QVERIFY2(probeMedia(s.path, before, &err), err.c_str());
        QVERIFY(before.fastestFps > 29 && before.slowestFps < 25);
        QVERIFY2(probeMedia(path("trimmed.mp4"), after, &err), err.c_str());
        QCOMPARE(QString("%1/%2").arg(after.fps.num).arg(after.fps.den), QString("24/1"));
        QVERIFY2(after.fastestFps == 0 && after.slowestFps == 0, qPrintable(QString("%1 to %2").arg(after.slowestFps).arg(after.fastestFps)));
    }

    // Sound that pauses for long, or starts long after its picture, is heard at its time, however large the file is and
    // whichever of its channels are chosen: a microphone switched on after 75 minutes, a camera that waits forty minutes
    // for something to move. After more silence than is ever kept (three hours of it, or two recordings joined that are a
    // day apart) the rest is not played early, and the sound is said not to be whole. That is how the file is and no
    // failure to read it: exports are made of what there is, and say what they leave out where they would play it.
    void longPausesKeepTheSoundAtItsTime() {
        std::string err;
        auto recording = [&](const char* name, int channels, int again) {
            Spec s;
            s.path = path(name), s.sound = "pcm_s16le", s.soundRate = 8000, s.soundChannels = channels;
            s.times = steady(31, {30, 1}), s.flashes = {15, 46};
            for (int64_t t : steady(46, {30, 1}, int64_t(again) * footage::kTicks)) s.times.push_back(t);
            s.soundGaps = {{1, again}};
            return footage::make(s, &err) ? s.path : std::string();
        };
        {
            Spec s;
            s.path = path("microphone-on-late.mov"), s.sound = "pcm_s16le", s.soundRate = 8000, s.soundFrom = 4500;
            s.times = steady(31, {30, 1}), s.flashes = {15, 46};
            for (int64_t t : steady(46, {30, 1}, int64_t(4500) * footage::kTicks)) s.times.push_back(t);
            QVERIFY2(footage::make(s, &err), err.c_str());
            const auto heard = decodeAudio(s.path, 48000, &err);
            QVERIFY2(heard, err.c_str());
            QVERIFY(!heard->cutShort && !heard->goesOnAt);
            const std::vector<double> clicks = footage::clicks(*heard);
            QCOMPARE(clicks.size(), size_t(1));
            QVERIFY2(std::fabs(clicks[0] - 4500.5) < 0.02, qPrintable(QString::number(clicks[0])));
        }
        for (const int channels : {2, 16}) {
            Spec s;
            s.path = path("waits-for-movement-" + std::to_string(channels) + ".mkv"), s.sound = "pcm_s16le", s.soundRate = 8000, s.soundChannels = channels;
            s.times = steady(31, {30, 1}), s.flashes = {15, 46, 92}, s.soundGaps = {{1, 2400}, {2401, 4800}};
            for (const int64_t at : {2400, 4800})
                for (int64_t t : steady(46, {30, 1}, at * footage::kTicks)) s.times.push_back(t);
            QVERIFY2(footage::make(s, &err), err.c_str());
            // (one channel of sixteen, at a rate at which all of them would hardly fit)
            const auto heard = channels == 2 ? decodeAudio(s.path, 48000, &err) : decodeAudio(s.path, 16000, &err, nullptr, {15});
            QVERIFY2(heard, err.c_str());
            QVERIFY(!heard->cutShort && !heard->goesOnAt);
            const std::vector<double> clicks = footage::clicks(*heard);
            QCOMPARE(clicks.size(), size_t(3));
            for (size_t i = 0; i < 3; ++i) QVERIFY2(std::fabs(clicks[i] - (2400 * double(i) + 0.5)) < 0.02, qPrintable(QString::number(clicks[i])));
        }
        // (a gibibyte is under six minutes of sixteen channels)
        const std::string sixteen = recording("pause-sixteen.mkv", 16, 400);
        QVERIFY2(!sixteen.empty(), err.c_str());
        {
            const auto heard = decodeAudio(sixteen, 48000, &err, nullptr, {0});
            QVERIFY2(heard, err.c_str());
            const std::vector<double> clicks = footage::clicks(*heard);
            QCOMPARE(clicks.size(), size_t(2));
            QVERIFY2(std::fabs(clicks[0] - 0.5) < 0.02 && std::fabs(clicks[1] - 400.5) < 0.02,
                     qPrintable(QString("%1 and %2").arg(clicks[0]).arg(clicks[1])));
        }
        constexpr int kLong = 12000;
        const std::string claims = recording("pause-claimed.mkv", 2, kLong);
        QVERIFY2(!claims.empty(), err.c_str());
        for (const bool takeShort : {false, true}) {
            const auto part = decodeAudio(claims, 48000, &err, nullptr, {}, takeShort);
            QVERIFY2(part, err.c_str());
            QVERIFY(part->cutShort && part->forGood && !part->unread());
            QVERIFY2(std::fabs(double(part->goesOnAt) / 48000 - kLong) < 0.02, qPrintable(QString::number(part->goesOnAt)));
            QVERIFY2(part->frames() > 40000 && part->frames() < 96000, qPrintable(QString::number(part->frames())));
            QCOMPARE(footage::clicks(*part).size(), size_t(1));
        }
        {
            Made made;
            place(claims, made);
            if (QTest::currentTestFailed()) return;
            for (std::vector<Track>* tracks : {&made.seq().videoTracks, &made.seq().audioTracks})
                for (Track& t : *tracks)
                    for (Clip& c : t.clips) c.duration = 60;
            const UnreadFootage unread;
            const AudioBufferPtr kept = MediaPool::instance().audio(claims, 48000);
            QVERIFY(kept && kept->cutShort && unread.file().empty());
            ExportSettings e;
            e.path = path("pause-claimed.wav"), e.videoCodec = "none", e.audioCodec = "pcm_s24le";
            QVERIFY2(exportSequence(made.project, made.seq(), e, {}, nullptr, &err), err.c_str());
            const auto heard = decodeAudio(e.path, 48000, &err);
            QVERIFY2(heard, err.c_str());
            QCOMPARE(footage::clicks(*heard).size(), size_t(1));
            QVERIFY(soundLeftOut(unread).empty());  // (what is left out is not in the sequence)
            // (its files hold each clip's whole sound)
            AafExportResult aaf;
            QVERIFY2(exportAaf(made.project, made.seq(), path("pause-claimed.aaf"), &aaf, {}, nullptr, &err), err.c_str());
            QVERIFY(!aaf.warnings.empty() && aaf.warnings.back().find("pause-claimed.mkv is left out from 3:20:00 on") != std::string::npos);
            // The sound after the pause in the sequence: a good export, silent there, and the file and the time are told.
            const UnreadFootage watch;
            for (Track& t : made.seq().audioTracks)
                for (Clip& c : t.clips) c.sourceIn = kLong * made.seq().fpsValue();
            e.path = path("pause-claimed-after.wav");
            QVERIFY2(exportSequence(made.project, made.seq(), e, {}, nullptr, &err), err.c_str());
            QCOMPARE(watch.leftOut().size(), size_t(1));
            const std::vector<std::string> told = soundLeftOut(watch);
            QCOMPARE(told.size(), size_t(1));
            QVERIFY2(told[0].find("pause-claimed.mkv is left out from 3:20:00 on") != std::string::npos, told[0].c_str());
        }
        // Two recordings joined, the second a day later by its clock, in a file of more than 100 MB (whose size could be
        // that long): 34 GB of silence are not made, before the sound or in it.
        for (const bool late : {false, true}) {
            constexpr int kDay = 90000;
            Spec s;
            s.path = path(late ? "sound-a-day-late.mkv" : "joined-a-day-apart.mkv"), s.sound = "pcm_s16le", s.soundRate = 8000;
            s.times = steady(31, {30, 1}), s.flashes = {15, 46};
            for (int64_t t : steady(46, {30, 1}, int64_t(kDay) * footage::kTicks)) s.times.push_back(t);
            if (late) s.soundFrom = kDay;
            else s.soundGaps = {{1, kDay}};
            QVERIFY2(footage::make(s, &err), err.c_str());
            QVERIFY(QFile::resize(QString::fromStdString(s.path), 110000000));
            const auto part = decodeAudio(s.path, 48000, &err);
            QVERIFY2(part, err.c_str());
            QVERIFY(part->cutShort && part->forGood);
            QVERIFY2(part->frames() > 40000 && part->frames() < 96000, qPrintable(QString::number(part->frames())));
            QCOMPARE(footage::clicks(*part).size(), size_t(late ? 0 : 1));
        }
        // (read as sound that was joined, all of it is there)
        Interpretation in;
        in.sound = "joined";
        const auto joined = decodeAudio(interpretedPath(claims, in), 48000, &err);
        QVERIFY2(joined, err.c_str());
        QCOMPARE(footage::clicks(*joined).size(), size_t(2));
    }

    // What another part of the program cannot read meanwhile (a thumbnail, the monitor, another render), of a file that is
    // not in the export, does not make a good export fail. What the export itself could not read does, on whichever of its
    // threads the frame was made.
    void whatOthersCannotReadIsNotTheExports() {
        std::string err;
        for (const char* name : {"export-good.mp4", "export-bad.mp4"}) {
            Spec s;
            s.path = path(name), s.times = steady(120, {30, 1}), s.sound.clear(), s.bFrames = 0;
            QVERIFY2(footage::make(s, &err), err.c_str());
        }
        Made made;
        place(path("export-good.mp4"), made);
        if (QTest::currentTestFailed()) return;
        const std::string bad = path("export-bad.mp4");
        struct Reset {
            ~Reset() { failReadsForTesting(0, 0), MediaPool::instance().clear(); }
        } reset;
        MediaPool::instance().clear();
        failReadsForTesting(20, 1 << 30, bad);
        std::atomic<bool> done{false};
        std::atomic<int> unread{0};
        std::thread other([&] {
            const UnreadFootage watch;
            for (int k = 0; !done; ++k) {
                MediaPool::instance().videoFrame(bad, 0.01 + 0.03 * (k % 120));
                if (watch.file() == bad) ++unread;
            }
        });
        ExportSettings e;
        e.path = path("good-export.mp4"), e.preset = "ultrafast", e.crf = 14, e.smartRender = false;
        // (sure to be while the export runs)
        int before = -1;
        const bool ok = exportSequence(made.project, made.seq(), e, [&](double, FrameTime) {
            if (before < 0)
                for (before = unread; unread < before + 3;) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }, nullptr, &err);
        done = true;
        other.join();
        QVERIFY2(ok, err.c_str());
        QVERIFY(before >= 0);
        int k = 0;
        for (const auto& [at, r] : footage::readAll(e.path)) QCOMPARE(r.number, k++);
        QCOMPARE(k, 120);

        // Frames made on threads of the export's own (several GPUs).
        MediaPool::instance().clear();
        const UnreadFootage outer;
        {
            const UnreadFootage watch;
            FrameSpread spread(0, 60, 2, [&](FrameTime f) {
                MediaPool::instance().videoFrame(path("export-good.mp4"), 0.01 + double(f) / 30);
                return Image(2, 2);
            });
            for (FrameTime f = 0; f < 60; ++f) spread.take(f);
            QCOMPARE(watch.file(), std::string());
        }
        {
            const UnreadFootage watch;
            FrameSpread spread(0, 60, 2, [&](FrameTime f) {
                MediaPool::instance().videoFrame(bad, 0.01 + double(f) / 30);
                return Image(2, 2);
            });
            for (FrameTime f = 0; f < 60; ++f) spread.take(f);
            QCOMPARE(watch.file(), bad);
        }
        QCOMPARE(outer.file(), bad);
    }

    // A file cut off in the middle (a copy that stopped) shows what is there and then its last frame, and that is no error.
    void aFileCutOffEndsThere() {
        Spec s;
        s.path = path("whole.mp4"), s.times = steady(240, {30, 1}), s.sound.clear(), s.bFrames = 0, s.muxer = {{"movflags", "faststart"}};
        std::string err;
        QVERIFY2(footage::make(s, &err), err.c_str());
        Made made;
        place(s.path, made);
        if (QTest::currentTestFailed()) return;
        MediaPool::instance().clear();
        QVERIFY(QFile::resize(QString::fromStdString(s.path), QFileInfo(QString::fromStdString(s.path)).size() * 2 / 3));
        int last = 0;
        for (int k = 0; k < 240; ++k) {
            const int n = shown(made, k).number;
            QVERIFY2(n == k || (k > 90 && n == last), qPrintable(QString("frame %1 shows %2").arg(k).arg(n)));
            last = n;
        }
        QVERIFY(last > 90 && last < 239);
        ExportSettings e;
        e.path = path("cut-export.mp4"), e.preset = "ultrafast", e.crf = 14, e.smartRender = false;
        QVERIFY2(exportSequence(made.project, made.seq(), e, {}, nullptr, &err), err.c_str());
        QCOMPARE(footage::readAll(e.path).back().second.number, last);
        MediaPool::instance().clear();
    }

    // Slow motion of a clip whose header says far less than its frames come at: what is made between two frames is between
    // them, never a step back.
    void slowMotionGoesForwards() {
        std::vector<double> each;
        for (int burst = 0; burst < 6; ++burst) each.push_back(.5), each.insert(each.end(), 12, 1 / 60.);
        for (const char* file : {"bursts.mp4", "bursts.mkv"}) {
            Spec s;
            s.path = path(file), s.rate = {60, 1}, s.times = timesOf(each), s.last = 1500, s.sound.clear(), s.bFrames = 0, s.picture = Spec::Greys;
            std::string err;
            QVERIFY2(footage::make(s, &err), err.c_str());
            Made made;
            place(s.path, made);
            if (QTest::currentTestFailed()) return;
            QVERIFY(made.media().frameLead != 0);
            QVERIFY(made.seq().fps == (Rational{60, 1}));
            Clip& c = made.seq().videoTracks[0].clips[0];
            QVERIFY(edit::setSpeed(made.project, made.seq(), c.id, 0.5, true).ok);
            for (const int sampling : {0, 1, 2}) {
                Clip& slow = made.seq().videoTracks[0].clips[0];
                if (slow.timing.empty()) slow.timing = makeEffect("time", made.project.newId());
                slow.timing.params["sampling"].value = sampling;
                float was = 0, first = 0;
                for (int k = 0; k < 300; ++k) {
                    const Image img = renderProgramFrame(made.project, made.seq(), k, {});
                    const float now = img.at(img.width / 2, img.height / 2)[1];
                    if (k == 0) first = now;
                    QVERIFY2(now > was - 0.002f, qPrintable(QString("%1, sampling %2: frame %3 is %4 after %5").arg(file).arg(sampling).arg(k).arg(now).arg(was)));
                    was = now;
                }
                QVERIFY(was > first + 0.08f);
            }
            MediaPool::instance().clear();
        }
    }

    // What is measured frame by frame is looked up by the frame the picture shows: black frames are found at the numbers
    // the timeline shows them at, and an analyser reads the frames the timeline does.
    void analysersReadTheFramesShown() {
        Spec s;
        std::vector<double> each;
        for (int i = 0; i < 150; ++i) each.push_back(1 / (45 + 15 * std::sin(i / 12.)));
        s.path = path("analysed.mp4"), s.rate = {60, 1}, s.times = timesOf(each), s.last = 1500, s.sound.clear();
        std::string err;
        QVERIFY2(footage::make(s, &err), err.c_str());
        Made made;
        place(s.path, made);
        if (QTest::currentTestFailed()) return;
        const MediaItem m = made.media();
        QVERIFY(m.frameLead != 0);
        const FramesOf frames(m);
        VideoDecoder dec;
        QVERIFY2(dec.open(frames.path, &err), err.c_str());
        const double rate = frames.rate(dec.fps());
        QCOMPARE(rate, m.fps.toDouble());
        const double fps = made.seq().fpsValue();
        for (int k = 0; k < int(made.seq().duration()) - 1; ++k) {
            const int n = shown(made, k).number;
            const auto one = dec.frameAt(frames.frame(std::floor(k / fps * rate + 1e-6), rate)), other = dec.frameAt(frames.at(k / fps));
            QVERIFY(one && other);
            QCOMPARE(footage::read(toImage(*one)).number, n);
            QCOMPARE(footage::read(toImage(*other)).number, n);
        }
        s.path = path("damaged.mp4"), s.picture = Spec::Lines, s.black = {31, 77, 120};
        QVERIFY2(footage::make(s, &err), err.c_str());
        Made broken;
        place(s.path, broken);
        if (QTest::currentTestFailed()) return;
        std::set<int64_t> dark, found;  // (a black frame held for a second one of the timeline is found once)
        int64_t last = -2;
        for (int k = 0; k < int(broken.seq().duration()); ++k) {
            const Image img = renderProgramFrame(broken.project, broken.seq(), k, {});
            float most = 0;
            for (int y = 60; y < 70; ++y) most = std::max(most, img.at(160, y)[1]);
            if (most > 0.1f) continue;
            const int64_t n = int64_t(std::floor(k / broken.seq().fpsValue() * broken.media().fps.toDouble() + 1e-6));
            if (n > last + 1) dark.insert(n);
            last = n;
        }
        QCOMPARE(dark.size(), size_t(3));
        for (const DamagedFrame& d : findDamagedFrames(broken.media(), 0, -1, {}, nullptr, &err))
            if (d.kind == FrameDamage::Black) found.insert(d.frame);
        QCOMPARE(QString::fromStdString([&] { std::string t; for (int64_t f : found) t += std::to_string(f) + ' '; return t; }()),
                 QString::fromStdString([&] { std::string t; for (int64_t f : dark) t += std::to_string(f) + ' '; return t; }()));
        MediaPool::instance().clear();
    }

    // A recorder whose sound clock is off: over a minute and a half the sound stays with the picture.
    void aClockThatIsOff() {
        for (const double clock : {1.001, 1.003, 0.997, 1.006}) {
            Spec s;
            s.path = path("clock.mkv"), s.width = 64, s.height = 64, s.rate = {1, 1}, s.times = steady(90, {1, 1}), s.last = 90000, s.bFrames = 0;
            s.soundClock = clock;
            for (int i = 1; i < 89; ++i) s.flashes.insert(i);
            std::string err;
            QVERIFY2(footage::make(s, &err), err.c_str());
            const auto sound = decodeAudio(s.path, 48000, &err);
            QVERIFY2(sound, err.c_str());
            const std::vector<double> clicks = footage::clicks(*sound);
            QCOMPARE(clicks.size(), size_t(88));
            const double start = footage::readAll(s.path).front().first;  // (the picture's, after the sound its encoder starts with)
            double worst = 0;
            for (size_t i = 0; i < clicks.size(); ++i) worst = std::max(worst, std::fabs(clicks[i] - start - double(i + 1)));
            QVERIFY2(worst < 0.025, qPrintable(QString("a clock %1 off: a click is %2 ms from its flash").arg(clock - 1).arg(1000 * worst)));
        }
    }

    // A steady file whose picture is so heavy that only its start is read for its frame times is still steady (the last
    // frames read have others, stored after them, missing between them), and its length is found from its end.
    void heavyFilesAreSteady() {
        Spec s;
        s.path = path("heavy.mkv"), s.width = 1280, s.height = 720, s.rate = {24000, 1001}, s.times = steady(90, {24000, 1001}), s.last = 3754;
        s.sound.clear(), s.picture = Spec::Noise, s.bFrames = 3, s.muxer = {{"live", "1"}}, s.coder = {{"crf", "1"}, {"b-pyramid", "normal"}};
        std::string err;
        QVERIFY2(footage::make(s, &err), err.c_str());
        const qint64 size = QFileInfo(QString::fromStdString(s.path)).size();
        QVERIFY2(size > (qint64(66) << 20), qPrintable(QString::number(size)));
        MediaItem m;
        const bool read = probeMedia(s.path, m, &err);
        QFile::remove(QString::fromStdString(s.path));
        QVERIFY2(read, err.c_str());
        QCOMPARE(QString("%1/%2").arg(m.fps.num).arg(m.fps.den), QString("24000/1001"));
        QCOMPARE(m.fastestFps, 0.0);
        QVERIFY2(std::fabs(m.duration - 90 * 1001 / 24000.) < 0.05, qPrintable(QString::number(m.duration)));
    }

    // How long before its time a frame may be shown is counted from what the decoder allows by the header's rate: a header
    // that has the clock of the file for a rate allows next to nothing, one that is right all there is to allow.
    void leadsMakeUpForTheHeader() {
        QCOMPARE(frameLeadFor({30, 1}, {30, 1}, false, 0), 0.0);
        QVERIFY(std::fabs(frameLeadFor({30, 1}, {1000, 1}, false, 0) - (0.25 / 30 - 0.25 / 1000)) < 1e-9);
        QVERIFY(std::fabs(frameLeadFor({60, 1}, {8, 1}, true, 0) - (0.5 / 60 - 0.25 / 8)) < 1e-9);
        MediaItem m;
        m.kind = MediaKind::Video, m.fps = {60, 1}, m.frameLead = -0.02;
        QCOMPARE(pictureMoment(m, "clip.mkv", 0), -0.02);  // (before the start, for the decoder to allow its own from)
        QCOMPARE(frameMoment(m, "clip.mkv", 3), 0.05 - 0.02);
        m.frameLead = 0;
        QCOMPARE(frameMoment(m, "clip.mkv", 3), 3.25 / 60);
    }

    // Projects saved before Montage read footage as it does now open and render as they did: the frames, the way up and the
    // clicks are what the Montage before these changes gave of the same files (its numbers are written out here). Their
    // clips are found again when their files move, and nothing about files that never changed is taken for a change.
    void olderProjectsStayAsTheyWere_data() {
        QTest::addColumn<Old>("old");
        auto add = [](const char* name, const Old& o) { QTest::newRow(name) << o; };
        Spec base;
        base.width = 320, base.height = 180;
        {
            Old o;
            o.spec = base, o.spec.path = "mirrored.mov", o.spec.times = steady(12, {30, 1}), o.spec.sound.clear(), o.spec.turned = true;
            av_display_rotation_set(o.spec.display, 0);
            av_display_matrix_flip(o.spec.display, 1, 0);
            o.fps = {30, 1}, o.duration = 0.4, o.shows = "0-11", o.upsideDown = true;
            add("filmed mirrored", o);
        }
        Wander wander;
        std::vector<double> each;
        for (int i = 0; i < 60; ++i) each.push_back(i >= 20 && i < 30 ? 1 / 24. : 1 / 30. + wander(-.003, .003));
        for (const bool conformed : {false, true}) {
            Old o;
            o.spec = base, o.spec.path = "varying.mp4", o.spec.times = timesOf(each), o.spec.sound.clear();
            o.fps = {360000, 12553}, o.duration = 2.092033;
            o.shows = conformed ? "0-9 11-21 21-26 26-54 56-58" : "0-21 21-25 25-29 29-58";
            if (conformed) o.conformed = o.sequence = {24, 1};
            add(conformed ? "varying, played at 24" : "varying", o);
        }
        {
            Old o;
            o.spec = base, o.spec.path = "slow.mp4", o.spec.rate = {120, 1}, o.spec.times = steady(48, {120, 1}), o.spec.last = 750, o.spec.sound.clear();
            o.fps = {120, 1}, o.duration = 0.4, o.conformed = o.sequence = {24, 1}, o.shows = "0-47";
            add("120 played at 24", o);
        }
        {
            Old o;
            o.spec = base, o.spec.path = "tail.mp4", o.spec.times = steady(60, {30, 1}), o.spec.dataTracks = 1, o.spec.dataTo = 2.6;
            o.fps = {30, 1}, o.duration = 2.6, o.shows = "0-59 59*18";
            add("telemetry past the picture", o);
        }
        {
            Old o;
            o.spec = base, o.spec.path = "gap.mp4", o.spec.times = steady(120, {30, 1}), o.spec.soundGaps = {{1.5, 2.5}}, o.spec.flashes = {15, 90};
            o.fps = {30, 1}, o.duration = 4, o.shows = "0-119", o.clicks = {0.5, 1.9973};
            add("a gap in the sound", o);
        }
        {
            Old o;
            o.spec = base, o.spec.path = "still.mkv", o.spec.times = timesOf({1.0, 1.99, 1 / 30., 1 / 30., 2.01, 1 / 30., 1 / 30., 1.5}), o.spec.last = 135000;
            o.spec.sound.clear(), o.spec.bFrames = 0;
            o.fps = {1000, 1}, o.duration = 6.633, o.shows = "0*30 1*60 2-4 4*60 6-7 7*43";
            add("a header that has the clock for a rate", o);
        }
    }
    void olderProjectsStayAsTheyWere() {
        QFETCH(Old, old);
        const std::string folder = path(QString("older-%1").arg(QTest::currentDataTag()).replace(' ', '-').toStdString());
        QVERIFY(QDir().mkpath(QString::fromStdString(folder + "/moved")));
        const std::string name = old.spec.path, file = folder + "/" + name;
        old.spec.path = file;
        std::string err;
        QVERIFY2(footage::make(old.spec, &err), err.c_str());
        // The project, as it was written then.
        Project p = makeDefaultProject();
        MediaItem m;
        m.id = p.newId(), m.kind = MediaKind::Video, m.name = name, m.path = file, m.hasVideo = true, m.hasAudio = !old.spec.sound.empty();
        m.width = 320, m.height = 180, m.fps = old.fps, m.duration = old.duration, m.videoCodec = "h264", m.colorSpace = "rec709";
        if (m.hasAudio) m.sampleRate = 48000, m.channels = 2, m.audioCodec = "aac";
        if (old.conformed.valid()) {
            Interpretation in;
            in.fps = old.conformed, in.fileFps = old.fps;
            m.path = interpretedPath(file, in), m.fps = old.conformed, m.duration = old.duration * old.fps.toDouble() / old.conformed.toDouble();
        }
        const double duration = m.duration;
        p.media.push_back(m);
        Sequence& s = *p.active();
        s.fps = old.sequence, s.width = 320, s.height = 180;
        const auto placed = edit::placeMedia(p, s, m.id, 0, 0, -1, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false);
        QVERIFY2(placed.ok, placed.error.c_str());
        QJsonObject root = QJsonDocument::fromJson(QByteArray::fromStdString(projectToJson(p))).object();
        QVERIFY(root.contains("footageReading"));
        root.remove("footageReading");
        const QString project = QString::fromStdString(folder + "/old.montage");
        QFile saved(project);
        QVERIFY(saved.open(QIODevice::WriteOnly));
        saved.write(QJsonDocument(root).toJson());
        saved.close();

        const std::vector<int> frames = numbersOf(old.shows);
        auto same = [&](Made& made, const char* when) {
            for (int k = 0; k < int(frames.size()); ++k) {
                const Image img = renderProgramFrame(made.project, made.seq(), k, {});
                const footage::Read r = old.upsideDown ? footage::readCells([&](double x, double y) {
                    return double(img.at(int(x * img.width), int((1 - y) * img.height))[1]);
                }) : footage::read(img);
                QVERIFY2(r.number == frames[size_t(k)], qPrintable(QString("%1: frame %2 shows %3, not %4").arg(when).arg(k).arg(r.number).arg(frames[size_t(k)])));
            }
            if (!old.clicks.empty()) {
                ExportSettings e;
                e.path = folder + "/export.mov", e.preset = "ultrafast", e.audioCodec = "pcm_s16le";
                QVERIFY2(exportSequence(made.project, made.seq(), e, {}, nullptr, &err), err.c_str());
                const auto sound = decodeAudio(e.path, 48000, &err);
                QVERIFY2(sound, err.c_str());
                const std::vector<double> clicks = footage::clicks(*sound);
                QCOMPARE(clicks.size(), old.clicks.size());
                for (size_t i = 0; i < clicks.size(); ++i) QVERIFY2(std::fabs(clicks[i] - old.clicks[i]) < 0.001, qPrintable(QString::number(clicks[i])));
            }
            QVERIFY(std::fabs(made.media().duration - duration) < 1e-6);
            MediaPool::instance().clear();
        };
        Made made;
        QVERIFY2(loadProject(project.toStdString(), made.project, &err), err.c_str());
        QVERIFY(!made.project.footageChecked);
        checkStereoMedia(made.project);
        QVERIFY(made.project.footageChecked);
        same(made, "opened");
        if (QTest::currentTestFailed()) return;
        // Marked only where it makes a difference, and Interpret Footage takes the mark back.
        const Interpretation in = interpretationOf(made.media());
        QCOMPARE(in.orientation, std::string(old.upsideDown ? "turned" : ""));
        QCOMPARE(in.sound, std::string(old.clicks.empty() ? "" : "joined"));
        // Saved, and opened again.
        Made again;
        QVERIFY2(projectFromJson(projectToJson(made.project), again.project, &err), err.c_str());
        QVERIFY(again.project.footageChecked);
        QCOMPARE(again.media().path, made.media().path);

        // Files read again from disk that never changed.
        McpServer server;
        auto refreshed = [&] {
            const QJsonObject ask{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
                                  {"params", QJsonObject{{"name", "montage_refresh_media"}, {"arguments", QJsonObject{{"project", project}}}}}};
            const auto lines = server.handle(QJsonDocument(ask).toJson(QJsonDocument::Compact).toStdString());
            return QJsonDocument::fromJson(QByteArray::fromStdString(lines.back())).object().value("result").toObject();
        };
        QVERIFY(saved.open(QIODevice::ReadOnly));
        const QByteArray before = saved.readAll();
        saved.close();
        QJsonObject r = refreshed();
        QVERIFY2(!r.value("isError").toBool() && r.value("structuredContent").toObject().value("changed").toArray().isEmpty(), QJsonDocument(r).toJson().constData());
        QVERIFY(saved.open(QIODevice::ReadOnly));
        QCOMPARE(saved.readAll(), before);
        saved.close();

        // The files moved, and found again.
        QVERIFY(QFile::rename(QString::fromStdString(file), QString::fromStdString(folder + "/moved/" + name)));
        QCOMPARE(relinkFromFolder(made.project, folder + "/moved").size(), size_t(1));
        QCOMPARE(uninterpretedPath(made.media().path), folder + "/moved/" + name);
        QVERIFY(interpretationOf(made.media()) == in);
        QVERIFY(made.media().fps == m.fps);
        same(made, "relinked");
        if (QTest::currentTestFailed()) return;
        QVERIFY(QFile::rename(QString::fromStdString(folder + "/moved/" + name), QString::fromStdString(file)));
        if (!old.upsideDown && old.clicks.empty()) return;

        // Read as the file asks after all.
        Interpretation asked = in;
        asked.orientation.clear(), asked.sound.clear();
        made.project.media.back().path = interpretedPath(file, asked);
        if (old.upsideDown) QCOMPARE(shown(made, 5).number, 5);
        else {
            const auto sound = decodeAudio(made.media().path, 48000, &err);
            QVERIFY2(sound, err.c_str());
            const std::vector<double> clicks = footage::clicks(*sound);
            QCOMPARE(clicks.size(), size_t(2));
            QVERIFY2(std::fabs(clicks[1] - 3) < 0.002, qPrintable(QString::number(clicks[1])));
        }
        MediaPool::instance().clear();
    }

    // A drive that does not answer while the sound is read: once, or for half a second, and not one sample is missing. When
    // it stays away the sound there is plays, an export says that it is not whole, and nothing takes what there is for all
    // of it; back again, the rest is read.
    void soundReadsThatFailAreNotTheEnd() {
        struct Reset {
            ~Reset() { failReadsForTesting(0, 0), MediaPool::instance().clear(); }
        } reset;
        std::string err;
        // (how many packets are read of a file for its sound)
        auto packets = [](const std::string& file) {
            AVFormatContext* f = nullptr;
            int n = 0;
            if (avformat_open_input(&f, file.c_str(), nullptr, nullptr) < 0) return n;
            AVPacket* p = av_packet_alloc();
            if (avformat_find_stream_info(f, nullptr) >= 0) {
                for (unsigned i = 0; i < f->nb_streams; ++i)
                    if (f->streams[i]->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) f->streams[i]->discard = AVDISCARD_ALL;
                for (; av_read_frame(f, p) >= 0; av_packet_unref(p)) ++n;
            }
            av_packet_free(&p);
            avformat_close_input(&f);
            return n;
        };
        const std::vector<std::pair<const char*, const char*>> files = {{"mp4", "aac"}, {"mkv", "aac"}, {"mov", "pcm_s16le"}, {"ts", "aac"}, {"mkv", "flac"}};
        for (const auto& [container, codec] : files) {
            Spec s;
            s.path = path(std::string("sound-") + codec + "." + container), s.sound = codec;
            s.times = steady(300, {30, 1}), s.flashes = {45, 90, 135, 180, 225, 270};
            QVERIFY2(footage::make(s, &err), err.c_str());
            const auto whole = decodeAudio(s.path, 48000, &err);
            QVERIFY2(whole && whole->frames() > 9 * 48000, err.c_str());
            const int n = packets(s.path), third = n / 3;
            QVERIFY(n > 30);
            for (const auto& [after, count] : {std::pair{0, 1}, {1, 1}, {third, 1}, {third, 3}, {n - 1, 2}}) {
                failReadsForTesting(after, count, s.path, true);
                const auto again = decodeAudio(s.path, 48000, &err);
                QVERIFY2(again, qPrintable(QString("%1 %2: %3").arg(container, codec, err.c_str())));
                QVERIFY(!again->cutShort);
                QVERIFY2(again->samples == whole->samples, qPrintable(QString("%1 %2 after %3").arg(container, codec).arg(after)));
            }
            // Read for good only so far.
            failReadsForTesting(third, 1 << 30, s.path, true);
            err.clear();
            QVERIFY(!decodeAudio(s.path, 48000, &err));
            QVERIFY(!err.empty());
            failReadsForTesting(third, 1 << 30, s.path, true);
            const auto part = decodeAudio(s.path, 48000, &err, nullptr, {}, true);
            QVERIFY(part && part->cutShort);
            QVERIFY2(part->frames() > 48000 && part->frames() < whole->frames() - 48000,
                     qPrintable(QString("%1 %2: %3 of %4 after %5 of %6 packets").arg(container, codec).arg(part->frames()).arg(whole->frames()).arg(third).arg(n)));
            QVERIFY(std::equal(part->samples.begin(), part->samples.end() - 2 * 2048, whole->samples.begin()));
            failReadsForTesting(third, 1 << 30, s.path, true);
            QVERIFY(!decodeSourceChannels(s.path, 48000, 60, [](int, int, const float*, size_t) {}, nullptr, &err));
            failReadsForTesting(third, 1 << 30, s.path, true);
            QVERIFY(!decodeAudioStereoBlocks(s.path, 48000, 4096, [](const std::vector<float>&) { return true; }, &err));
            failReadsForTesting(0, 0);
        }

        const std::string file = path("sound-aac.mp4");
        Made made;
        place(file, made);
        if (QTest::currentTestFailed()) return;
        const auto whole = decodeAudio(file, 48000, &err);
        const int third = packets(file) / 3;
        MediaPool& pool = MediaPool::instance();
        pool.clear();
        failReadsForTesting(third, 1 << 30, file, true);
        {
            const UnreadFootage watch;
            const auto heard = pool.audio(file, 48000);
            QVERIFY(heard && heard->cutShort && heard->frames() > 48000);
            QCOMPARE(watch.file(), file);
        }
        {
            // (from the cache, where another part of the program had it read)
            const UnreadFootage watch;
            QVERIFY(pool.audio(file, 48000)->cutShort);
            QCOMPARE(watch.file(), file);
        }
        ExportSettings e;
        e.path = path("sound-export.mov"), e.preset = "ultrafast", e.audioCodec = "pcm_s16le";
        failReadsForTesting(third, 1 << 30, file, true);
        err.clear();
        QVERIFY(!exportSequence(made.project, made.seq(), e, {}, nullptr, &err));
        QVERIFY2(err.find(file) != std::string::npos, err.c_str());
        // Back again: an export has all of it at once, and what plays has it after a while.
        failReadsForTesting(0, 0);
        QVERIFY2(exportSequence(made.project, made.seq(), e, {}, nullptr, &err), err.c_str());
        const auto out = decodeAudio(e.path, 48000, &err);
        QVERIFY(out);
        QCOMPARE(footage::clicks(*out).size(), footage::clicks(*whole).size());
        QCOMPARE(footage::clicks(*whole).size(), size_t(6));
        pool.clear();
        failReadsForTesting(third, 1 << 30, file, true);
        QVERIFY(pool.audio(file, 48000)->cutShort);
        failReadsForTesting(0, 0);
        QTRY_VERIFY_WITH_TIMEOUT(!pool.audioIfReady(file, 48000)->cutShort, 30000);
        QCOMPARE(pool.audio(file, 48000)->frames(), whole->frames());
        // A file read again while it grows keeps the sound it had when that read fails.
        failReadsForTesting(third, 1 << 30, file, true);
        QVERIFY(pool.refreshAudio(file));
        QCOMPARE(pool.audio(file, 48000)->frames(), whole->frames());
    }

    // Cleaned sound that needs other files than its own (the other sounds of a group warped together, a file's own tracks):
    // made while one of those could not be read whole, it is heard, but an export makes it again, and says so when it
    // still cannot be; what plays is made again after a while.
    void cleanedSoundWaitsForWhatItNeeds() {
        struct Reset {
            ~Reset() { failReadsForTesting(0, 0), MediaPool::instance().clear(); }
        } reset;
        std::string err;
        constexpr int kRate = 48000;
        auto write = [&](const std::string& file, int channels, const std::vector<float>& samples) {
            QByteArray data;
            for (float v : samples) {
                const auto q = uint16_t(int16_t(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767)));
                data.append(char(q & 255)).append(char(q >> 8));
            }
            auto number = [](uint32_t v, int bytes) {
                QByteArray b;
                for (int i = 0; i < bytes; ++i) b.append(char((v >> (8 * i)) & 255));
                return b;
            };
            const uint32_t each = uint32_t(channels) * 2;
            const QByteArray chunks = "WAVEfmt " + number(16, 4) + number(1, 2) + number(uint32_t(channels), 2) + number(kRate, 4) + number(kRate * each, 4) +
                                      number(each, 2) + number(16, 2) + "data" + number(uint32_t(data.size()), 4) + data;
            QFile f(QString::fromStdString(file));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("RIFF" + number(uint32_t(chunks.size()), 4) + chunks);
        };
        MediaPool& pool = MediaPool::instance();
        // What the background makes of it, asked for as playback does until it is there.
        auto played = [&](const std::string& key, const AudioBufferPtr& sound, const std::vector<const Effect*>& fx) {
            AudioBufferPtr got;
            for (int i = 0; i < 3000 && !(got = cleanedAudio(key, sound, fx, false)); ++i) QTest::qWait(10);
            return got;
        };

        // Two microphones warped together: where each is cut is found in both, and the second is loud where the first is
        // quiet. Only the first is heard.
        std::mt19937 rng(5);
        std::vector<float> near(kRate * 6), far(kRate * 6);
        for (size_t i = 0; i < near.size(); ++i) {
            const double t = double(i) / kRate;
            const double noise = double(rng() % 2001) / 1000 - 1;
            near[i] = float(0.05 * std::sin(2 * M_PI * 180 * t) + 0.02 * noise);
            far[i] = float((std::fmod(t, 0.31) < 0.12 ? 0.6 : 0.01) * std::sin(2 * M_PI * (200 + 37 * std::floor(t / 0.31)) * t));
        }
        struct Pair {
            Project project;
            std::string near, far;
            Id first = 0;
        };
        auto pair = [&](const std::string& name, Pair& out) {
            out.near = path(name + "-near.wav"), out.far = path(name + "-far.wav");
            write(out.near, 1, near), write(out.far, 1, far);
            Project& p = out.project = makeDefaultProject();
            Sequence& s = *p.active();
            s.fps = {25, 1}, s.sampleRate = kRate;
            while (s.audioTracks.size() < 2) edit::addTrack(p, s, TrackKind::Audio);
            std::vector<Id> clips;
            for (int track = 0; track < 2; ++track) {
                MediaItem m;
                QVERIFY2(probeMedia(track ? out.far : out.near, m, &err), err.c_str());
                m.id = p.newId();
                p.media.push_back(m);
                Clip c = makeClip(p, p.media.back(), TrackKind::Audio, s);
                c.start = 0;
                const edit::Result r = edit::overwrite(p, s, {TrackKind::Audio, track}, c);
                QCOMPARE(r.created.size(), size_t(1));
                clips.push_back(r.created[0]);
            }
            QVERIFY(edit::enableElasticAudio(p, s, clips).ok);
            QVERIFY(edit::moveWarpMarker(p, s, clips[0], 4.0, 4.6).ok);
            s.audioTracks[1].muted = true;
            out.first = clips[0];
        };
        auto exported = [&](const Pair& of, const char* name) {
            ExportSettings e;
            e.path = path(name), e.videoCodec = "none", e.audioCodec = "pcm_s24le";
            err.clear();
            if (!exportSequence(of.project, *of.project.active(), e, {}, nullptr, &err)) return AudioBufferPtr();
            return decodeAudio(e.path, kRate, &err);
        };
        Pair whole, part;
        pair("group-whole", whole);
        if (QTest::currentTestFailed()) return;
        pair("group-part", part);
        if (QTest::currentTestFailed()) return;
        const AudioBufferPtr reference = exported(whole, "group-whole.wav");
        QVERIFY2(reference, err.c_str());
        const AudioBufferPtr sound = pool.audio(part.near, kRate);
        QVERIFY(sound && !sound->cutShort);
        std::vector<const Effect*> fx{elasticEffectOf(*edit::clipById(*part.project.active(), part.first))};
        QVERIFY(fx[0]);
        std::deque<Effect> resolved;
        resolveElasticMembers(part.project, fx, resolved);
        failReadsForTesting(8, 1 << 30, part.far, true);
        const AudioBufferPtr shortOf = played(part.near, sound, fx);
        QVERIFY(shortOf);
        QVERIFY(pool.audio(part.far, kRate)->cutShort);
        // (nor is it made again for every block that plays)
        QCOMPARE(cleanedAudio(part.near, sound, fx, false), shortOf);
        // An export while it is away is not whole; back again, it is as if it had never been.
        QVERIFY(!exported(part, "group-away.wav"));
        QVERIFY2(err.find(part.far) != std::string::npos, err.c_str());
        // (nor is what is handed over to be mixed elsewhere: the clip's own sound can be read, the one it was lined up with not)
        err.clear();
        QVERIFY(!exportAaf(part.project, *part.project.active(), path("group-away.aaf"), nullptr, {}, nullptr, &err));
        QVERIFY(!err.empty());
        failReadsForTesting(0, 0);
        QVERIFY2(exportAaf(part.project, *part.project.active(), path("group-part.aaf"), nullptr, {}, nullptr, &err), err.c_str());
        const AudioBufferPtr again = exported(part, "group-part.wav");
        QVERIFY2(again, err.c_str());
        QCOMPARE(again->frames(), reference->frames());
        QVERIFY(again->samples == reference->samples);
        QVERIFY(cleanedAudio(part.near, sound, fx, false)->samples != shortOf->samples);
        // One that was made in the background only, for an export with nothing in its way.
        Pair later;
        pair("group-later", later);
        if (QTest::currentTestFailed()) return;
        const AudioBufferPtr laterSound = pool.audio(later.near, kRate);
        fx = {elasticEffectOf(*edit::clipById(*later.project.active(), later.first))};
        resolveElasticMembers(later.project, fx, resolved);
        failReadsForTesting(8, 1 << 30, later.far, true);
        QVERIFY(played(later.near, laterSound, fx));
        failReadsForTesting(0, 0);
        const AudioBufferPtr fresh = exported(later, "group-later.wav");
        QVERIFY2(fresh, err.c_str());
        QVERIFY(fresh->samples == reference->samples);

        // A tape's four tracks, each with its own noise and one of them late, lined up before they are mixed.
        std::vector<float> tape(size_t(kRate) * 6 * 4);
        double low = 0, was = 0;
        for (size_t i = 0; i < tape.size() / 4; ++i) {
            const double v = (low += 0.3 * ((double(rng() % 2001) / 1000 - 1) * 0.8 - low));
            for (size_t c = 0; c < 4; ++c) tape[i * 4 + c] = float((c == 2 ? was : v) + 0.002 * (double(rng() % 2001) / 1000 - 1));
            was = v;
        }
        const std::string good = path("tape-whole.wav"), bad = path("tape-part.wav");
        write(good, 4, tape), write(bad, 4, tape);
        if (QTest::currentTestFailed()) return;
        const Effect azimuth = makeEffect("azimuth", 1);
        const AudioBufferPtr goodMix = pool.audio(good, kRate), badMix = pool.audio(bad, kRate);
        QVERIFY(goodMix && badMix && goodMix->samples == badMix->samples);
        const AudioBufferPtr lined = cleanedAudio(good, goodMix, {&azimuth}, true);
        failReadsForTesting(8, 1 << 30, bad, true);
        const AudioBufferPtr onMix = played(bad, badMix, {&azimuth});
        QVERIFY(onMix && onMix->samples != lined->samples);
        {
            // (made again, and no different: the same one, so what was made of it is not made again)
            const UnreadFootage watch;
            QCOMPARE(cleanedAudio(bad, badMix, {&azimuth}, true), onMix);
            QCOMPARE(watch.file(), bad);
        }
        {
            // (given again as it is, still said to be so)
            const UnreadFootage watch;
            QVERIFY(cleanedAudio(bad, badMix, {&azimuth}, true));
            QCOMPARE(watch.file(), bad);
        }
        failReadsForTesting(0, 0);
        // Made in the background, where nobody was told: made again at once for one that waits for it, an export or not.
        const std::string soon = path("tape-soon.wav");
        write(soon, 4, tape);
        const AudioBufferPtr soonMix = pool.audio(soon, kRate);
        failReadsForTesting(8, 1 << 30, soon, true);
        const AudioBufferPtr inPart = played(soon, soonMix, {&azimuth});
        QVERIFY(inPart && inPart->samples != lined->samples);
        failReadsForTesting(0, 0);
        QVERIFY(cleanedAudio(soon, soonMix, {&azimuth}, true)->samples == lined->samples);
        // What plays: something at every moment, and the tracks lined up once that is due.
        QElapsedTimer waited;
        waited.start();
        AudioBufferPtr now;
        do {
            now = cleanedAudio(bad, badMix, {&azimuth}, false);
            QVERIFY(now);
            if (now->samples == lined->samples) break;
            QTest::qWait(20);
        } while (waited.elapsed() < 60000);
        QVERIFY(now->samples == lined->samples);
        const UnreadFootage watch;
        QVERIFY(cleanedAudio(bad, badMix, {&azimuth}, true)->samples == lined->samples);
        QVERIFY(watch.file().empty());
    }

    // The Project Manager's copies of sound kept end to end hold it so, whether the used part is written on its own, into a
    // movie as it was recorded (four channels) or beside frames: the cut sounds the same.
    void consolidatedSoundStaysJoined() {
        std::string err;
        for (const char* how : {"sound", "movie", "frames"}) {
            const bool video = std::strcmp(how, "sound") != 0;
            Spec s;
            s.path = path(std::string("joined-") + how + ".mkv"), s.sound = "pcm_s16le", s.times = steady(180, {30, 1});
            s.soundGaps = {{1, 2}}, s.flashes = {10, 75, 100, 130}, s.soundChannels = std::strcmp(how, "movie") ? 2 : 4;
            QVERIFY2(footage::make(s, &err), err.c_str());
            Project p = makeDefaultProject();
            p.active()->fps = {30, 1}, p.active()->width = 320, p.active()->height = 180;
            MediaItem m;
            QVERIFY2(probeMedia(s.path, m, &err), err.c_str());
            Interpretation in;
            in.sound = "joined";
            m.path = interpretedPath(s.path, in), m.id = p.newId();
            if (!video) m.kind = MediaKind::Audio, m.hasVideo = false;
            p.media.push_back(m);
            // (from the first second to the fifth)
            QVERIFY(edit::placeMedia(p, *p.active(), m.id, 0, 6, 150, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false).ok);
            ConsolidateOptions o;
            o.folder = path(std::string("joined-copies-") + how), o.name = "Copy", o.trim = true, o.trimSound = true, o.handles = 0;
            if (!std::strcmp(how, "frames")) o.output = "frames", o.frames = "tiff";
            ConsolidateResult r;
            QVERIFY2(consolidateProject(p, o, &r, {}, nullptr, &err), err.c_str());
            Project q;
            QVERIFY2(loadProject(r.projectPath, q, &err), err.c_str());
            auto heard = [&](const Project& of, const char* name) {
                ExportSettings e;
                e.path = path(std::string(how) + name), e.videoCodec = "none", e.audioCodec = "pcm_s16le";
                if (!exportSequence(of, *of.active(), e, {}, nullptr, &err)) return std::vector<double>();
                const auto b = decodeAudio(e.path, 48000, &err);
                return b ? footage::clicks(*b) : std::vector<double>();
            };
            const std::vector<double> was = heard(p, "-was.wav"), now = heard(q, "-now.wav");
            QVERIFY2(was.size() == 4, qPrintable(QString("%1: %2 %3").arg(how).arg(was.size()).arg(err.c_str())));
            QCOMPARE(now.size(), was.size());
            for (size_t i = 0; i < was.size(); ++i)
                QVERIFY2(std::fabs(was[i] - now[i]) < 0.001, qPrintable(QString("%1: %2 and %3").arg(how).arg(was[i]).arg(now[i])));
            for (const MediaItem& c : q.media) QVERIFY2(uninterpretedPath(c.path).find("joined-copies-") != std::string::npos, c.path.c_str());
        }
        MediaPool::instance().clear();
    }

    // What other programs are given names the file as it is on disk, whatever Interpret Footage says of it, and an FDL
    // naming that file finds it again.
    void otherProgramsAreGivenTheFilesName() {
        std::string err;
        Spec s;
        s.path = path("named.v2.mov"), s.times = steady(30, {30, 1});
        QVERIFY2(footage::make(s, &err), err.c_str());
        Made made;
        place(s.path, made);
        if (QTest::currentTestFailed()) return;
        MediaItem& m = made.project.media.back();
        Interpretation in;
        in.orientation = "turned", in.sound = "joined";
        m.path = interpretedPath(s.path, in);
        m.name = "Take one";
        const auto labels = sequenceTimeLabels(made.project, made.seq(), 0, 1);
        QCOMPARE(labels.size(), size_t(1));
        QCOMPARE(labels[0].identifier, std::string("named.v2.mov"));
        const std::string xml = exportFcpXml(made.project, made.seq());
        QVERIFY(xml.find("named.v2.mov\"") != std::string::npos);
        const std::string fdl = sequenceFdl(made.project, made.seq(), {}, &err);
        FdlDocument doc;
        QVERIFY2(parseFdl(fdl, doc, &err), (err + fdl).c_str());
        QCOMPARE(doc.contexts.size(), size_t(1));
        QCOMPARE(doc.contexts[0].clipFile, std::string("named.v2.mov"));
        doc.contexts[0].clipName = "Another name";
        QCOMPARE(fdlContextFor(doc, m, false), 0);
        doc.contexts[0].clipFile = "named.v2.mxf";  // (the same recording in another wrapper)
        QCOMPARE(fdlContextFor(doc, m, false), 0);
        doc.contexts[0].clipFile = "named.mov";
        QCOMPARE(fdlContextFor(doc, m, false), -1);
        // Numbered frames.
        ImageSequence frames;
        frames.pattern = path("shot 100%%.%04d.png"), frames.first = 1001, frames.last = 1010;
        m.path = interpretedPath(imageSequencePath(frames), in);
        QCOMPARE(mediaFileName(m.path), std::string("shot 100%.####.png"));
        const std::string numbered = sequenceFdl(made.project, made.seq(), {}, &err);
        QVERIFY2(parseFdl(numbered, doc, &err), err.c_str());
        const QJsonObject id = QJsonDocument::fromJson(QByteArray::fromStdString(numbered)).object().value("contexts").toArray()[0].toObject().value("clip_id").toObject();
        QCOMPARE(id.value("sequence").toObject().value("value").toString(), QString("shot 100%.####.png"));
        QCOMPARE(id.value("sequence").toObject().value("max").toInt(), 1010);
        // They are found again by it, whatever the item is called and whichever of them are used, also as another program
        // writes it; and by what earlier versions wrote, which named the file as Montage holds it.
        QCOMPARE(doc.contexts[0].clipFile, std::string("shot 100%.####.png"));
        auto found = [&](const std::string& file, const std::string& of) {
            FdlDocument d = doc;
            d.contexts[0].clipName = "Another name", d.contexts[0].clipFile = file;
            MediaItem x = m;
            x.name = "Take one", x.path = of;
            return fdlContextFor(d, x, false) == 0;
        };
        ImageSequence fewer = frames;
        fewer.first = 1004, fewer.last = 1007;
        const std::string all = imageSequencePath(frames), some = imageSequencePath(fewer);
        QVERIFY(found(doc.contexts[0].clipFile, all) && found(doc.contexts[0].clipFile, some) && found(doc.contexts[0].clipFile, interpretedPath(some, in)));
        QVERIFY(found(QFileInfo(QString::fromStdString(all)).fileName().toStdString(), some));
        QVERIFY(found(QFileInfo(QString::fromStdString(interpretedPath(all, in))).fileName().toStdString(), all));
        QVERIFY(!found("shot 101%.####.png", all));
        Interpretation wide;
        wide.par = 1.5;
        const std::string movie = path("clip.mov"), before15 = QFileInfo(QString::fromStdString(interpretedPath(movie, wide))).fileName().toStdString();
        QVERIFY2(before15 != "clip.mov" && before15.find('.', 8) != std::string::npos, before15.c_str());
        QVERIFY(found(before15, movie) && found(before15, interpretedPath(movie, wide)));
        QByteArray at = QByteArray::fromStdString(numbered);
        at.replace("shot 100%.####.png", "shot 100%.@@@@.png").replace("\"#\"", "\"@\"");
        FdlDocument other;
        QVERIFY2(parseFdl(at.toStdString(), other, &err), err.c_str());
        QCOMPARE(other.contexts[0].clipFile, std::string("shot 100%.####.png"));
        // Attached to the frames, renamed since, and written again: their FDL's own clip_id is kept; an earlier version's
        // that names them as Montage held them is not handed on.
        for (const bool old : {false, true}) {
            QJsonObject root = QJsonDocument::fromJson(QByteArray::fromStdString(numbered)).object();
            QJsonArray contexts = root.value("contexts").toArray();
            QJsonObject context = contexts[0].toObject(), clip = context.value("clip_id").toObject();
            clip["clip_name"] = "Of its own";
            if (old) {
                clip.remove("sequence");
                clip["file"] = QFileInfo(QString::fromStdString(m.path)).fileName();
            }
            context["clip_id"] = clip, contexts[0] = context, root["contexts"] = contexts;
            Project with = made.project;
            with.media.back().fdl = QJsonDocument(root).toJson().toStdString();
            const std::string again = sequenceFdl(with, *with.active(), {}, &err);
            QVERIFY2(parseFdl(again, other, &err), err.c_str());
            QCOMPARE(other.contexts[0].clipName, std::string(old ? "Take one" : "Of its own"));
            QCOMPARE(other.contexts[0].clipFile, std::string("shot 100%.####.png"));
        }
        // And the history's comparison, of a version from before it was interpreted.
        Project before = made.project;
        before.media.back().path = imageSequencePath(frames);
        for (const VersionDifference& d : compareProjectVersions(before, made.project)) QVERIFY2(d.details.find("relinked") == std::string::npos, d.details.c_str());
    }

    // Whatever way a project from an older Montage comes in, its footage is read as it was there: another copy merged in, a
    // graphics template, a job sent to a render farm. And what is not looked at yet is not said to have been.
    void olderProjectsComeInAsTheyWere() {
        std::string err;
        Spec selfie, gaps;
        selfie.path = path("in-selfie.mov"), selfie.times = steady(60, {30, 1}), selfie.sound.clear(), selfie.turned = true;
        av_display_rotation_set(selfie.display, 0), av_display_matrix_flip(selfie.display, 1, 0);
        gaps.path = path("in-gaps.mkv"), gaps.times = steady(120, {30, 1}), gaps.soundGaps = {{1, 2}}, gaps.flashes = {15, 75, 105};
        QVERIFY2(footage::make(selfie, &err), err.c_str());
        QVERIFY2(footage::make(gaps, &err), err.c_str());
        auto add = [&](Project& p, const std::string& file, FrameTime at) {
            MediaItem m;
            QVERIFY2(probeMedia(file, m, &err), err.c_str());
            m.id = p.newId();
            p.media.push_back(m);
            const auto r = edit::placeMedia(p, *p.active(), m.id, at, 0, -1, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false);
            QVERIFY2(r.ok, r.error.c_str());
        };
        auto reading = [](const Project& p, const std::string& file) {
            for (const MediaItem& m : p.media)
                if (uninterpretedPath(m.path) == file) return interpretationOf(m);
            return Interpretation{{1, 1}};
        };
        auto write = [&](const Project& p, const std::string& file) { QVERIFY2(saveProject(p, file, &err), err.c_str()); };
        Project old = makeDefaultProject();
        old.active()->fps = {30, 1}, old.active()->width = 320, old.active()->height = 180;
        add(old, selfie.path, 0);
        if (QTest::currentTestFailed()) return;
        old.footageChecked = false;  // (as an older Montage left it)
        QVERIFY(!QByteArray::fromStdString(projectToJson(old)).contains("footageReading"));
        Project back;
        QVERIFY(projectFromJson(projectToJson(old), back, &err));
        QVERIFY(!back.footageChecked);
        // (nothing in it to look at: so it is, and stays, with what is brought in now)
        Project empty = makeDefaultProject();
        empty.footageChecked = false;
        QVERIFY(projectFromJson(projectToJson(empty), back, &err));
        QVERIFY(back.footageChecked);

        // Two copies of it: ours, whose clip was since set to be mirrored as its file asks, and theirs, still in the older
        // Montage, with a clip more. Ours keeps what it chose, and theirs comes in as it was.
        Project mine = old, theirs = old;
        setMergeBase(mine, old), setMergeBase(theirs, old);
        mine.footageChecked = true;
        add(theirs, gaps.path, 90);
        if (QTest::currentTestFailed()) return;
        write(mine, path("in-mine.montage")), write(theirs, path("in-theirs.montage"));
        if (QTest::currentTestFailed()) return;
        McpServer server;
        const QJsonObject ask{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
                              {"params", QJsonObject{{"name", "montage_merge_project"},
                                                     {"arguments", QJsonObject{{"project", QString::fromStdString(path("in-mine.montage"))},
                                                                               {"theirs", QString::fromStdString(path("in-theirs.montage"))}}}}}};
        const auto lines = server.handle(QJsonDocument(ask).toJson(QJsonDocument::Compact).toStdString());
        const QJsonObject said = QJsonDocument::fromJson(QByteArray::fromStdString(lines.back())).object().value("result").toObject();
        QVERIFY2(!said.value("isError").toBool(), QJsonDocument(said).toJson().constData());
        Project merged;
        QVERIFY2(loadProject(path("in-mine.montage"), merged, &err), err.c_str());
        QCOMPARE(merged.media.size(), size_t(2));
        QVERIFY(merged.footageChecked);
        QCOMPARE(reading(merged, selfie.path).orientation, std::string());
        QCOMPARE(reading(merged, gaps.path).sound, std::string("joined"));

        // Merged before its media were looked at, a copy an older Montage saved again does not take from ours that its
        // sequence is still to take its first clip's colour space; and the merged project's media are still to be looked at.
        Project fresh = old;
        fresh.footageChecked = true, fresh.active()->colorSpaceChosen = false;
        Project resaved = fresh;
        resaved.footageChecked = false;
        const MergeResult unlooked = mergeProjects(fresh, fresh, resaved);
        QVERIFY2(unlooked.ok, unlooked.error.c_str());
        QVERIFY(!unlooked.project.active()->colorSpaceChosen);
        QVERIFY(!unlooked.project.footageChecked);

        // A template with footage in it.
        write(old, path("in-template.montage"));
        Project into = makeDefaultProject();
        QVERIFY(insertGraphicsTemplate(into, *into.active(), path("in-template.montage"), 0, -1, checkStereoMedia).ok);
        QCOMPARE(reading(into, selfie.path).orientation, std::string("turned"));

        // A farm's job: the sound where the older Montage played it, end to end.
        Project job = makeDefaultProject();
        job.active()->fps = {30, 1}, job.active()->width = 320, job.active()->height = 180;
        add(job, gaps.path, 0);
        if (QTest::currentTestFailed()) return;
        job.footageChecked = false;
        const std::string farm = path("in-farm");
        ExportSettings e;
        e.path = path("in-farm.mov"), e.preset = "ultrafast", e.audioCodec = "pcm_s16le";
        std::string id;
        QVERIFY2(submitFarmJob(farm, "Old", job, job.active()->id, e, 0, &id, &err), err.c_str());
        FarmNodeOptions node;
        node.farm = farm, node.name = "Node", node.pollMs = 50;
        auto state = [&] {
            for (const FarmJob& j : farmJobs(farm))
                if (j.id == id) return j.state;
            return FarmState::Failed;
        };
        node.stopped = [&] { return state() == FarmState::Done || state() == FarmState::Failed; };
        QVERIFY2(runFarmNode(node, nullptr, &err), err.c_str());
        QCOMPARE(state(), FarmState::Done);
        checkStereoMedia(job);
        QCOMPARE(reading(job, gaps.path).sound, std::string("joined"));
        const auto was = decodeAudio(job.media.back().path, 48000, &err), now = decodeAudio(e.path, 48000, &err);
        QVERIFY(was && now);
        const std::vector<double> before = footage::clicks(*was), after = footage::clicks(*now);
        QVERIFY(before.size() > 1);
        QCOMPARE(after.size(), before.size());
        for (size_t i = 0; i < before.size(); ++i) QVERIFY2(std::fabs(before[i] - after[i]) < 0.001, qPrintable(QString::number(after[i])));
        MediaPool::instance().clear();
    }

    // What nobody has been told of yet of an older project's footage stays so through a tool's save, a merge and an import,
    // until the window has looked or its editor chose. The tool says what it read as it was, once.
    void olderFootageStaysToBeLookedAt() {
        std::string err;
        Spec selfie, gaps, plain;
        selfie.path = path("at-selfie.mov"), selfie.times = steady(30, {30, 1}), selfie.sound.clear(), selfie.turned = true;
        av_display_rotation_set(selfie.display, 0), av_display_matrix_flip(selfie.display, 1, 0);
        gaps.path = path("at-gaps.mkv"), gaps.times = steady(120, {30, 1}), gaps.soundGaps = {{1, 2}};
        plain.path = path("at-plain.mov"), plain.times = steady(30, {30, 1});
        Project old = makeDefaultProject();
        std::map<std::string, Id> ids;
        FrameTime at = 0;
        for (const Spec* spec : {&selfie, &gaps, &plain}) {
            QVERIFY2(footage::make(*spec, &err), err.c_str());
            MediaItem m;
            QVERIFY2(probeMedia(spec->path, m, &err), err.c_str());
            ids[spec->path] = m.id = old.newId();
            old.media.push_back(m);
            QVERIFY(edit::placeMedia(old, *old.active(), m.id, at, 0, -1, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false).ok);
            at += 120;
        }
        const std::set<Id> marked{ids[selfie.path], ids[gaps.path]};
        // (as an older Montage left it)
        old.footageChecked = false;
        const std::string file = path("at-old.montage");
        QVERIFY2(saveProject(old, file, &err), err.c_str());
        McpServer server;
        auto call = [&](const char* tool, QJsonObject arguments) {
            arguments["project"] = QString::fromStdString(file);
            const QJsonObject ask{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"}, {"params", QJsonObject{{"name", tool}, {"arguments", arguments}}}};
            const auto lines = server.handle(QJsonDocument(ask).toJson(QJsonDocument::Compact).toStdString());
            return QJsonDocument::fromJson(QByteArray::fromStdString(lines.back())).object().value("result").toObject();
        };
        auto said = [](const QJsonObject& result) {
            QString all;
            for (const QJsonValue& v : result.value("content").toArray()) all += v.toObject().value("text").toString() + '\n';
            return all;
        };
        QJsonObject result = call("montage_add_marker", {{"at", 0}, {"name", "One"}});
        QVERIFY2(!result.value("isError").toBool(), qPrintable(said(result)));
        QVERIFY2(said(result).contains("Read as at-old.montage had them") && said(result).contains("at-selfie.mov, at-gaps.mkv (montage_interpret_media"),
                 qPrintable(said(result)));
        Project saved;
        QVERIFY2(loadProject(file, saved, &err), err.c_str());
        QVERIFY(saved.footageChecked);
        QVERIFY(saved.footageToLookAt == marked);
        checkStereoMedia(saved);  // (looked at once, not each time)
        QVERIFY(saved.footageToLookAt == marked);
        // The other copy has a clip more, its id one that this copy gave to something else.
        Project mine = saved, theirs = saved;
        setMergeBase(mine, saved), setMergeBase(theirs, saved);
        QVERIFY(edit::placeMedia(mine, *mine.active(), ids[plain.path], 600, 0, -1, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false).ok);
        MediaItem more = *theirs.findMedia(ids[gaps.path]);
        QVERIFY(QFile::copy(QString::fromStdString(gaps.path), QString::fromStdString(path("at-more.mkv"))));
        Interpretation joined;
        joined.sound = "joined";
        more.id = mine.active()->videoTracks[0].clips.back().id, more.name = "at-more.mkv", more.path = interpretedPath(path("at-more.mkv"), joined);
        QVERIFY(more.id >= theirs.nextId);
        while (theirs.newId() < more.id) {}
        theirs.media.push_back(more);
        theirs.footageToLookAt.insert(more.id);
        QVERIFY(edit::placeMedia(theirs, *theirs.active(), more.id, 300, 0, -1, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false).ok);
        MergeBase base;
        QVERIFY(commonMergeBase(mine, theirs, base));
        const MergeResult merged = mergeProjects(base, mine, theirs);
        QVERIFY2(merged.ok, merged.error.c_str());
        std::set<std::string> toLookAt;
        for (const Id id : merged.project.footageToLookAt) {
            const MediaItem* m = merged.project.findMedia(id);
            QVERIFY(m);
            toLookAt.insert(m->name);
        }
        QVERIFY((toLookAt == std::set<std::string>{"at-selfie.mov", "at-gaps.mkv", "at-more.mkv"}));
        // Brought into another project, under the ids it has there.
        Project into = makeDefaultProject();
        for (int i = 0; i < 40; ++i) into.newId();
        QVERIFY(!importFromProject(into, saved, {saved.activeSequence}).empty());
        toLookAt.clear();
        for (const Id id : into.footageToLookAt) {
            const MediaItem* m = into.findMedia(id);
            QVERIFY(m);
            toLookAt.insert(m->name);
        }
        QVERIFY((toLookAt == std::set<std::string>{"at-selfie.mov", "at-gaps.mkv"}));
        // Its editor chose how the selfie is shown: nothing is left to say of it. (And the tool does not repeat itself.)
        result = call("montage_interpret_media", {{"media", "at-selfie.mov"}, {"orientation", "file"}});
        QVERIFY2(!result.value("isError").toBool() && !said(result).contains("Read as"), qPrintable(said(result)));
        QVERIFY2(loadProject(file, saved, &err), err.c_str());
        QVERIFY(saved.footageToLookAt == std::set<Id>{ids[gaps.path]});
    }

    // A file that is away when an older project is opened is marked unless its name says that it cannot ask to be mirrored,
    // or cannot say when its sound is heard.
    void missingFootageIsJudgedByItsName_data() {
        QTest::addColumn<bool>("turned");
        QTest::addColumn<bool>("joined");
        for (const char* both : {"VID.insv", "GX01.mp4", "clip.MOV", "film.mk3d", "a.lrv", "capture.f4v", "capture", "phone.3gpp"}) QTest::newRow(both) << true << true;
        for (const char* sound : {"day.mxf", "day.avi", "day.wmv", "day.mpg"}) QTest::newRow(sound) << false << false;
        for (const char* picture : {"take.wav", "take.flac", "take.mp3", "take.aiff"}) QTest::newRow(picture) << true << false;
        for (const char* still : {"logo.png", "logo.webp", "scan.tif", "comp.exr", "photo.RAF", "photo.dng", "art.pdf"}) QTest::newRow(still) << false << true;
        QTest::newRow("photo.heic") << true << true;
    }
    void missingFootageIsJudgedByItsName() {
        QFETCH(bool, turned);
        QFETCH(bool, joined);
        Project p = makeDefaultProject();
        MediaItem m;
        m.id = p.newId(), m.kind = MediaKind::Video, m.hasAudio = true, m.name = QTest::currentDataTag(), m.path = path("away-") + QTest::currentDataTag();
        p.media.push_back(m);
        p.footageChecked = false;
        checkStereoMedia(p);
        const Interpretation in = interpretationOf(p.media.back());
        QCOMPARE(in.orientation, std::string(turned ? "turned" : ""));
        QCOMPARE(in.sound, std::string(joined ? "joined" : ""));
        QCOMPARE(p.footageToLookAt.count(m.id), size_t(turned || joined));
    }
    // A sound made in the place in memory of one that is gone is stretched itself, not given what the other's was.
    void stretchedSoundIsOfItsOwnSource() {
        auto tone = [](double hz) {
            auto b = std::make_shared<AudioBuffer>();
            for (int i = 0; i < 48000; ++i)
                for (int c = 0; c < 2; ++c) b->samples.push_back(float(0.5 * std::sin(2 * M_PI * hz * i / 48000)));
            return AudioBufferPtr(b);
        };
        const auto at = [] {
            std::vector<double> positions;
            for (int k = 0; k < 60; ++k) positions.push_back(k * 576 * 1.5);
            return positions;
        };
        AudioBufferPtr first = tone(200);
        const AudioBufferPtr low = stretchedAudio("one-place", first, at, 576, 30000, true);
        QVERIFY(low);
        QCOMPARE(stretchedAudio("one-place", first, at, 576, 30000, true), low);
        first = nullptr;
        const AudioBufferPtr second = tone(900), high = stretchedAudio("one-place", second, at, 576, 30000, true);
        QVERIFY(high && high->samples != low->samples);
    }

    // One that is there and cannot be opened yet (still being copied) is judged so too.
    void unreadableFootageIsJudgedByItsName() {
        Project p = makeDefaultProject();
        QFile half(QString::fromStdString(path("half.mov")));
        QVERIFY(half.open(QIODevice::WriteOnly) && half.write("not yet a movie") > 0);
        half.close();
        MediaItem m;
        m.id = p.newId(), m.kind = MediaKind::Video, m.name = "half.mov", m.path = path("half.mov");
        p.media.push_back(m);
        p.footageChecked = false;
        checkStereoMedia(p);
        QCOMPARE(interpretationOf(p.media.back()).orientation, std::string("turned"));
    }

    // On the way to a frame, pictures no other needs are passed over, and the last few before it kept: wherever the
    // playhead is dragged, each frame is to the bit the one shown when the file is played through.
    void framesOnTheWayPassedOver_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("encoder");
        QTest::addColumn<QStringList>("options");  // key=value...
        QTest::addColumn<int>("gop");
        QTest::addColumn<int>("bFrames");
        QTest::addColumn<bool>("wanders");
        QTest::addColumn<int>("passes");  // 1: some must be passed over, 0: none may be, -1: as the encoder made it
        const QString deep = "refs=4", pyramid = "b-pyramid=normal";
        QTest::newRow("H.264") << "a.mp4" << "libx264" << QStringList{deep, pyramid} << 90 << 3 << false << 1;
        QTest::newRow("H.264, no picture used by none") << "b.mp4" << "libx264" << QStringList{} << 90 << 0 << false << 0;
        QTest::newRow("H.264, frame times that wander") << "c.mp4" << "libx264" << QStringList{deep, pyramid} << 90 << 3 << true << 1;
        QTest::newRow("H.264, open groups") << "d.mkv" << "libx264" << QStringList{deep, pyramid, "x264-params=open-gop=1"} << 40 << 3 << false << 1;
        QTest::newRow("H.264, in fragments") << "n.mp4" << "libx264" << QStringList{deep, pyramid, "movflags=frag_keyframe+empty_moov"} << 45 << 3 << false << 1;
        QTest::newRow("H.264, transport stream") << "e.ts" << "libx264" << QStringList{deep, pyramid} << 45 << 3 << false << 1;
        QTest::newRow("H.264, interlaced") << "f.mp4" << "libx264" << QStringList{deep, "x264-params=tff=1"} << 60 << 2 << false << 0;
        QTest::newRow("HEVC") << "g.mp4" << "libx265" << QStringList{} << 90 << 4 << false << 1;
        QTest::newRow("HEVC, temporal layers") << "h.mp4" << "libx265"
                                              << QStringList{"x265-params=log-level=error:pools=none:frame-threads=1:temporal-layers=2:b-pyramid=1"} << 90 << 4 << false << -1;
        QTest::newRow("HEVC, open groups, transport stream") << "i.ts" << "libx265"
                                              << QStringList{"x265-params=log-level=error:pools=none:frame-threads=1:open-gop=1"} << 40 << 4 << false << 1;
        QTest::newRow("MPEG-2") << "j.mpg" << "mpeg2video" << QStringList{"b=4000000"} << 60 << 2 << false << 1;
        QTest::newRow("MPEG-2, interlaced") << "k.ts" << "mpeg2video" << QStringList{"b=4000000", "flags=+ilme+ildct"} << 60 << 2 << false << -1;
        QTest::newRow("VP9") << "l.webm" << "libvpx-vp9" << QStringList{} << 90 << 0 << false << 0;
        QTest::newRow("ProRes") << "m.mov" << "prores_ks" << QStringList{} << 1 << 0 << false << 0;
    }
    void framesOnTheWayPassedOver() {
        QFETCH(QString, name);
        QFETCH(QString, encoder);
        QFETCH(QStringList, options);
        QFETCH(int, gop);
        QFETCH(int, bFrames);
        QFETCH(bool, wanders);
        QFETCH(int, passes);
        if (!footage::haveEncoder(encoder.toStdString())) QSKIP("This FFmpeg cannot make it");
        // (what a graphics card decodes can stay on it: none of that is kept)
        const HwDecodeMode was = hwDecodeMode();
        setHwDecodeMode(HwDecodeMode::Off);
        const auto back = qScopeGuard([was] { setHwDecodeMode(was); });
        Spec s;
        s.path = path("way-" + name.toStdString());
        s.encoder = encoder.toStdString();
        if (s.encoder == "prores_ks") s.format = AV_PIX_FMT_YUV422P10LE;
        s.gop = gop, s.bFrames = bFrames;
        s.sound = name.endsWith("webm") || name.endsWith("mpg") || name.endsWith("ts") ? "" : "aac";
        for (const QString& o : options) (o.startsWith("movflags") ? s.muxer : s.coder)[o.section('=', 0, 0).toStdString()] = o.section('=', 1).toStdString();
        const int frames = 200;
        if (wanders) {
            // (some shown far longer than others, one for a second and a half)
            Wander w;
            std::vector<double> each;
            for (int i = 0; i < frames; ++i) each.push_back(i == 120 ? 1.5 : i % 9 == 4 ? w(0.1, 0.3) : w(0.02, 0.05));
            s.times = timesOf(each);
        } else {
            s.times = steady(frames, {30, 1});
        }
        std::string err;
        QVERIFY2(footage::make(s, &err), err.c_str());

        // Played through: each frame, its time and its picture.
        std::vector<std::pair<double, size_t>> played;
        auto pictureOf = [](const Frame16& f) { return qHashBits(f.px.data(), f.px.size() * sizeof f.px[0], 5); };
        std::vector<double> at;
        for (int64_t t : s.times) at.push_back(seconds(t) + 0.004);
        VideoDecoder through;
        QVERIFY2(through.open(s.path, &err), err.c_str());
        for (double t : at) {
            const Frame16Ptr f = through.frameAt(t);
            QVERIFY(f);
            played.push_back({f->pts, pictureOf(*f)});
        }
        QCOMPARE(through.picturesPassedOver(), int64_t(0));
        // (each a picture of its own, from the file's first on: a file whose encoder held pictures back starts late)
        std::set<size_t> different;
        for (const auto& p : played) different.insert(p.second);
        QVERIFY2(different.size() > size_t(frames) - 8, qPrintable(QString::number(different.size())));
        QVERIFY2(played.front().first < 0.12, qPrintable(QString::number(played.front().first)));

        VideoDecoder dec;
        QVERIFY2(dec.open(s.path, &err), err.c_str());
        auto same = [&](int k, const char* how) {
            const Frame16Ptr f = dec.frameAt(at[size_t(k)]);
            const bool is = f && f->pts == played[size_t(k)].first && pictureOf(*f) == played[size_t(k)].second;
            if (!is) qWarning("%s: frame %d is not the one played (%.4f s, not %.4f)", how, k, f ? f->pts : -1.0, played[size_t(k)].first);
            return is;
        };
        std::mt19937 rng(3);
        for (int i = 0; i < 40; ++i) QVERIFY(same(int(rng() % unsigned(frames)), "jumped to"));
        const int64_t before = dec.picturesDecoded();
        QVERIFY(same(170, "stepped back to"));
        const int64_t to170 = dec.picturesDecoded() - before;
        for (int k = 169; k >= 110; --k) QVERIFY(same(k, "stepped back to"));
        const int64_t steps = dec.picturesDecoded() - before - to170;
        for (int k = 199; k >= 0; k -= 7) QVERIFY(same(k, "dragged back to"));
        for (int k = 0; k < frames; k += 7) QVERIFY(same(k, "dragged on to"));
        for (int k = 0; k < frames; k += 33) QVERIFY(same(k, "dragged on fast to"));
        // On and back by turns, and played on from there.
        for (int i = 0; i < 12; ++i) QVERIFY(same(i & 1 ? 60 + i : 150 - i, "went to and fro to"));
        for (int k = 72; k < 110; ++k) QVERIFY(same(k, "played on to"));
        for (int k = 109; k >= 60; k -= 1 + int(rng() % 3)) QVERIFY(same(k, "back again to"));
        // The frames kept for that let go of, as a decoder's are that is not used for a while: decoded again.
        if (gop >= 40) QVERIFY(dec.framesKept() > 0);
        dec.dropKept();
        QCOMPARE(dec.framesKept(), size_t(0));
        QVERIFY(same(58, "back, with none kept, to"));
        // (between two frames, and past the end)
        if (!wanders) QCOMPARE(dec.frameAt(played[130].first + 0.015)->pts, played[130].first);
        QVERIFY(dec.frameAt(1000)->pts >= played.back().first);  // (Matroska's times start with the sound, a little before)
        QVERIFY(same(frames - 2, "back from the end to"));

        if (passes == 1) QVERIFY2(dec.picturesPassedOver() > 50, qPrintable(QString::number(dec.picturesPassedOver())));
        if (passes == 0) QCOMPARE(dec.picturesPassedOver(), int64_t(0));
        // Sixty steps back no longer decode the way from the key frame sixty times.
        if (gop >= 40) QVERIFY2(steps < 60 * 12, qPrintable(QString::number(steps)));
    }

    // Which coded pictures no other needs, told from small streams written here: one that brings what later pictures are
    // decoded by counts as needed, whatever kind it is.
    void picturesOthersAreMadeFrom() {
        using Bytes = std::vector<uint8_t>;
        struct Writer {
            Bytes d;
            int used = 0;
            Writer& bits(uint32_t v, int n) {
                while (n-- > 0) {
                    if (!used) d.push_back(0);
                    d.back() |= uint8_t((v >> n & 1) << (7 - used));
                    used = (used + 1) & 7;
                }
                return *this;
            }
            Writer& ue(uint32_t v) {
                int n = 0;
                while ((v + 1) >> (n + 1)) ++n;
                return bits(0, n).bits(v + 1, n + 1);
            }
            Bytes end() {
                bits(1, 1);
                return d;
            }
        };
        // A unit with its start code, 00 00 followed by 3 or less broken up.
        auto unit = [](Bytes head, const Bytes& body) {
            Bytes out{0, 0, 1};
            out.insert(out.end(), head.begin(), head.end());
            int zeros = 0;
            for (uint8_t b : body) {
                if (zeros >= 2 && b <= 3) out.push_back(3), zeros = 0;
                zeros = b ? 0 : zeros + 1;
                out.push_back(b);
            }
            return out;
        };
        auto join = [](std::initializer_list<Bytes> parts) {
            Bytes out;
            for (const Bytes& p : parts) out.insert(out.end(), p.begin(), p.end());
            return out;
        };
        struct Stream {
            AVCodecParameters* par = avcodec_parameters_alloc();
            Stream(AVCodecID id, const Bytes& extra) {
                par->codec_id = id;
                if (extra.empty()) return;
                par->extradata = static_cast<uint8_t*>(av_mallocz(extra.size() + AV_INPUT_BUFFER_PADDING_SIZE));
                std::copy(extra.begin(), extra.end(), par->extradata);
                par->extradata_size = int(extra.size());
            }
            ~Stream() { avcodec_parameters_free(&par); }
        };
        auto unused = [](AVCodecID id, const Bytes& extra, const Bytes& packet) {
            Stream st(id, extra);
            PacketUse use(st.par);
            return use.unused(packet.data(), packet.size());
        };
        auto remark = [](uint8_t type, Bytes body) {
            body.insert(body.begin(), {type, uint8_t(body.size())});
            body.push_back(0x80);
            return body;
        };
        const Bytes captions{0xb5, 0, 0x31, 'G', 'A', '9', '4', 3, 0x40, 0xff}, dynamic{0xb5, 0, 0x3c, 0, 1, 4, 1, 0, 0x40, 0xff};
        const Bytes slice{0x9a, 0x22, 0x31, 0x55};

        // H.264: the set says whether fields are coded, and how many pictures can be shown out of order.
        auto set = [&](bool frames, bool order, bool rates = false) {
            Writer w;
            w.bits(77, 8).bits(0, 8).bits(30, 8).ue(0).ue(0).ue(0).ue(0).ue(2).bits(0, 1).ue(19).ue(10).bits(frames, 1);
            if (!frames) w.bits(0, 1);
            w.bits(1, 1).bits(1, 1).ue(0).ue(0).ue(0).ue(4).bits(1, 1);           // cropped; more on it follows
            w.bits(1, 1).bits(255, 8).bits(4, 16).bits(3, 16).bits(0, 1);         // the pixels' shape, no overscan
            w.bits(1, 1).bits(5, 3).bits(0, 1).bits(1, 1).bits(0x010101, 24);     // colours
            w.bits(0, 1).bits(1, 1).bits(1, 32).bits(60, 32).bits(1, 1);          // times
            w.bits(rates, 1);
            if (rates) w.ue(1).bits(0, 8).ue(1000).ue(2000).bits(0, 1).ue(3000).ue(4000).bits(1, 1).bits(0, 20);
            w.bits(0, 1);
            if (rates) w.bits(0, 1);
            w.bits(0, 1).bits(order, 1);
            if (order) w.bits(1, 1).ue(0).ue(0).ue(10).ue(10).ue(2).ue(4);
            return unit({0x67}, w.end());
        };
        const Bytes alone = unit({0x01}, slice), needed = unit({0x41}, slice);
        const AVCodecID avc = AV_CODEC_ID_H264, hevc = AV_CODEC_ID_HEVC, mpeg2 = AV_CODEC_ID_MPEG2VIDEO;
        QVERIFY(unused(avc, set(true, true), alone));
        QVERIFY(unused(avc, set(true, true, true), alone));
        QVERIFY(!unused(avc, set(true, true), needed));
        QVERIFY(!unused(avc, set(true, true), join({alone, needed})));
        QVERIFY(!unused(avc, set(false, true), alone));
        QVERIFY(!unused(avc, set(true, false), alone));  // (the decoder learns the order from the pictures it is given)
        QVERIFY(!unused(avc, join({set(true, true), set(true, false)}), alone));
        QVERIFY(!unused(avc, {}, alone));
        QVERIFY(!unused(avc, set(true, true), join({set(true, true), alone})));
        QVERIFY(unused(avc, set(true, true), join({unit({0x06}, remark(1, {0x12, 0x40})), unit({0x06}, remark(5, Bytes(20, 7))), alone})));
        QVERIFY(unused(avc, set(true, true), join({unit({0x06}, remark(4, captions)), alone})));
        QVERIFY(!unused(avc, set(true, true), join({unit({0x06}, remark(45, {0x11, 0x22})), alone})));
        QVERIFY(!unused(avc, set(true, true), join({unit({0x06}, Bytes{5, 200, 1, 2, 0x80}), alone})));  // (cut short)

        // HEVC: one temporal layer; settings for the display, HDR's for each scene and film grain hold for later pictures.
        const Bytes layers = unit({0x42, 0x01}, {0x01, 0x01, 0x60}), last = unit({0x00, 0x01}, slice), used = unit({0x02, 0x01}, slice);
        QVERIFY(unused(hevc, layers, last));
        QVERIFY(!unused(hevc, layers, used));
        QVERIFY(!unused(hevc, unit({0x42, 0x01}, {0x03, 0x01, 0x60}), last));  // (a layer above it could use it)
        QVERIFY(unused(hevc, layers, join({unit({0x4e, 0x01}, remark(1, {0x10})), unit({0x4e, 0x01}, remark(4, captions)), last})));
        for (int type : {4, 19, 137, 144, 147}) QVERIFY(!unused(hevc, layers, join({unit({0x4e, 0x01}, remark(uint8_t(type), dynamic)), last})));
        {
            // (with grain, which pictures get it depends on how many were decoded: none is passed over from there)
            Stream st(hevc, layers);
            PacketUse use(st.par);
            QVERIFY(use.unused(last.data(), last.size()));
            const Bytes grain = join({unit({0x4e, 0x01}, remark(19, {0x04, 0x80, 0x20})), used});
            QVERIFY(!use.unused(grain.data(), grain.size()));
            QVERIFY(!use.known() && !use.unused(last.data(), last.size()));
        }

        // MPEG-2: a B picture's own headers alone.
        const Bytes b{0, 0, 1, 0, 0x00, 0x58, 0xff, 0xf8}, p{0, 0, 1, 0, 0x00, 0x50, 0xff, 0xf8}, coding{0, 0, 1, 0xb5, 0x8f, 0xff, 0xf3, 0x41, 0x80};
        const Bytes field{0, 0, 1, 0xb5, 0x8f, 0xff, 0xf1, 0x41, 0x80}, matrices{0, 0, 1, 0xb5, 0x38, 0x42, 0x42, 0x42}, rows{0, 0, 1, 1, 0x12, 0x34, 0x56};
        QVERIFY(unused(mpeg2, {}, join({b, coding, rows})));
        QVERIFY(!unused(mpeg2, {}, join({p, coding, rows})));
        QVERIFY(!unused(mpeg2, {}, join({b, field, rows})));
        QVERIFY(!unused(mpeg2, {}, join({b, coding, matrices, rows})));
    }

    // A file trimmed by its edit list still holds what comes after the end: going past it shows the last frame that is in it.
    void trimmedByItsEditList() {
        if (!footage::haveEncoder("libx264")) QSKIP("This FFmpeg cannot make it");
        Spec s;
        s.path = path("trimmed.mp4"), s.times = steady(240, {30, 1}), s.gop = 90, s.bFrames = 3, s.sound.clear();
        std::string err;
        QVERIFY2(footage::make(s, &err), err.c_str());
        QFile file(QString::fromStdString(s.path));
        QVERIFY(file.open(QIODevice::ReadWrite));
        const qint64 at = file.readAll().indexOf("elst");
        QVERIFY(at > 0);
        // (after the name: version and flags, how many, then the length, where from and the rate of each)
        file.seek(at + 8);
        QCOMPARE(file.read(4), QByteArray("\0\0\0\1", 4));
        auto number = [](const QByteArray& b) { return qFromBigEndian<quint32>(b.constData()); };
        const quint32 length = number(file.read(4));
        file.seek(at + 12);
        char half[4];
        qToBigEndian<quint32>(length / 2, half);
        QCOMPARE(file.write(half, 4), qint64(4));
        file.close();
        VideoDecoder through, dec;
        QVERIFY(through.open(s.path, &err) && dec.open(s.path, &err));
        Frame16Ptr last;
        for (int k = 0; k < 150; ++k) last = through.frameAt(k / 30.0 + 0.004);
        QVERIFY(last && std::fabs(last->pts - 119 / 30.0) < 0.002);
        for (double t : {100.0, 0.5, 4.3, 1.0, 4.541, 2.0, 4.914, 0.2, 5.0, 4.0}) {
            const Frame16Ptr f = dec.frameAt(t);
            QVERIFY(f);
            if (t > 3.9) QVERIFY2(f->pts == last->pts && f->px == last->px, qPrintable(QStringLiteral("%1: %2").arg(t).arg(f->pts)));
            else QVERIFY(std::fabs(f->pts - t) < 0.035);
        }
    }

    // A stretch that cannot be read: the frames just before it, asked for then, are themselves, not what stood in for those
    // that could not be read, nor said to be.
    void backFromWhereItCannotBeRead() {
        if (!footage::haveEncoder("libx264")) QSKIP("This FFmpeg cannot make it");
        Spec s;
        s.path = path("bad-stretch.mp4"), s.times = steady(240, {30, 1}), s.gop = 240, s.bFrames = 2, s.sound.clear();
        std::string err;
        QVERIFY2(footage::make(s, &err), err.c_str());
        const auto back = qScopeGuard([] { failReadsForTesting(0, 0); });
        VideoDecoder good;
        QVERIFY(good.open(s.path, &err));
        for (const bool later : {false, true}) {
            VideoDecoder dec;
            QVERIFY(dec.open(s.path, &err));
            QVERIFY(dec.frameAt(0.004));
            failReadsForTesting(110, 1 << 30, s.path);
            const Frame16Ptr stood = dec.frameAt(6.004);
            QVERIFY2(stood && dec.stoodIn() && stood->pts < 5.95, qPrintable(QStringLiteral("%1, stood in: %2").arg(stood ? stood->pts : -1).arg(dec.stoodIn())));
            failReadsForTesting(0, 0);
            if (later) QTest::qWait(1100);  // (it is tried again after a second)
            const double t = stood->pts - 2 / 30.0 + 0.004;
            const Frame16Ptr f = dec.frameAt(t), right = good.frameAt(t);
            QVERIFY(f && right);
            QCOMPARE(f->pts, right->pts);
            QVERIFY(f->px == right->px);
            QVERIFY(!dec.stoodIn());
        }
    }

    // Packets lost on the way (a recording off the air): what is put in place of what they held can come from any picture,
    // so none is passed over any more.
    void nothingPassedOverWherePacketsAreLost() {
        if (!footage::haveEncoder("libx264")) QSKIP("This FFmpeg cannot make it");
        Spec s;
        s.path = path("lossy.ts"), s.times = steady(240, {30, 1}), s.gop = 60, s.bFrames = 3, s.sound.clear();
        std::string err;
        QVERIFY2(footage::make(s, &err), err.c_str());
        {
            VideoDecoder whole;
            QVERIFY(whole.open(s.path, &err));
            for (double t : {3.5, 1.5, 7.5}) QVERIFY(whole.frameAt(t));
            QVERIFY(whole.picturesPassedOver() > 10);
        }
        QFile file(QString::fromStdString(s.path));
        QVERIFY(file.open(QIODevice::ReadWrite));
        QByteArray all = file.readAll();
        const qsizetype packets = all.size() / 188;
        all.remove(packets * 3 / 10 * 188, 4 * 188);
        file.seek(0);
        QVERIFY(file.write(all) == all.size() && file.resize(all.size()));
        file.close();
        VideoDecoder dec;
        QVERIFY(dec.open(s.path, &err));
        QVERIFY(dec.frameAt(3.9));  // (past the loss)
        const int64_t then = dec.picturesPassedOver();
        for (double t : {1.5, 7.5, 5.5, 3.5}) QVERIFY(dec.frameAt(t));
        QCOMPARE(dec.picturesPassedOver(), then);
    }

    void readerPicturesMatchDecoder() {
        Spec s;
        s.path = path("reader-seam.mp4");
        s.times = steady(50, {25, 1});
        s.sound.clear();
        std::string err;
        QVERIFY2(footage::make(s, &err), err.c_str());

        VideoDecoder dec;
        QVERIFY2(dec.open(s.path, &err), err.c_str());
        std::unique_ptr<reading::Pictures> pic = reading::openPictures(s.path, &err);
        QVERIFY2(pic != nullptr, err.c_str());
        QCOMPARE(pic->duration(), dec.duration());
        QCOMPARE(pic->fps(), dec.fps());
        QCOMPARE(pic->still(), dec.isStill());
        QCOMPARE(pic->displayWidth(), dec.displayWidth());
        QCOMPARE(pic->displayHeight(), dec.displayHeight());
        for (double t : {0.02, 0.5, 1.98}) {
            const Frame16Ptr a = dec.frameAt(t, 64, 36);
            const Frame16Ptr b = pic->frameAt(t, 64, 36);
            QVERIFY(a && b);
            QCOMPARE(b->width, a->width);
            QCOMPARE(b->height, a->height);
            QCOMPARE(b->px, a->px);
        }
    }

    void livelinessSharedMatchesSimpleAnalysis() {
        Spec s;
        s.path = path("liveliness-shared.mp4");
        s.times = steady(50, {25, 1});
        for (int i = 0; i < 50; i += 2) s.flashes.insert(i);
        std::string err;
        QVERIFY2(footage::make(s, &err), err.c_str());

        MediaItem m;
        m.path = s.path;
        m.duration = 2.0;
        m.hasAudio = true;

        const size_t windows = size_t(std::ceil(m.duration / kHighlightStep));
        bool heard = true, seen = true;
        const std::vector<double> expectedLoud = highlightSoundScores(m.path, windows, nullptr, &heard);
        const std::vector<double> expectedMove = highlightMotionScores(m.path, windows, nullptr, &seen);
        QVERIFY(heard && seen);
        LoudnessMeter meter(48000);
        const bool read = decodeAudioStereoBlocks(m.path, 48000, 48000, [&](const std::vector<float>& samples) {
            meter.add(samples.data(), int64_t(samples.size() / 2));
            return true;
        });
        const LoudnessResult lr = meter.result();
        const double expectedLufs = (read && lr.valid) ? lr.integrated : 0.0;

        LivelinessResult got;
        std::vector<double> seenProgress;
        QVERIFY2(analyseLiveliness(m, got, [&](double p) { seenProgress.push_back(p); }, nullptr, &err), err.c_str());
        QCOMPARE(got.loudness.size(), windows);
        QCOMPARE(got.movement.size(), windows);
        QCOMPARE(got.loudness, expectedLoud);
        QCOMPARE(got.movement, expectedMove);
        QCOMPARE(got.lufs, expectedLufs);
        QVERIFY2(got.lufs < 0.0, qPrintable(QString::number(got.lufs)));
        QVERIFY(seenProgress.size() == 3 && seenProgress[0] == 0.0 && seenProgress[1] == 0.3 && seenProgress[2] == 0.8);

        MediaItem zero;
        zero.path = s.path;
        zero.duration = 0.0;
        err.clear();
        QVERIFY(!analyseLiveliness(zero, got, {}, nullptr, &err));
        QCOMPARE(err, std::string("The video has no length"));

        MediaItem missing;
        missing.path = path("does-not-exist.mp4");
        missing.duration = 2.0;
        missing.hasAudio = true;
        err.clear();
        QVERIFY(!analyseLiveliness(missing, got, {}, nullptr, &err));
        QCOMPARE(err, std::string("Its sound could not be read"));

        missing.hasAudio = false;
        err.clear();
        QVERIFY(!analyseLiveliness(missing, got, {}, nullptr, &err));
        QCOMPARE(err, std::string("Its pictures could not be read"));

        std::vector<double> cuts;
        err.clear();
        QVERIFY(!analyseSceneCuts(missing, cuts, {}, nullptr, &err));
        QVERIFY(!err.empty());
    }
};


QTEST_GUILESS_MAIN(TestFootage)
#include "test_footage.moc"
