// Montage — footage as people bring it: phone clips whose frame rate wanders and that are held sideways, HDR from phones
// and drones, files in fragments, sound that starts before or after the picture, telemetry tracks, recordings a camera
// split into chapters, screen recordings that stand still for seconds. For each, that the timeline shows the right frame
// of the file at every frame (forwards, backwards, sought at random and through a proxy), and that picture and sound are
// together in the export from first to last, and in one that copies the footage instead of encoding it again. The files
// are made here (Footage.h).
#include <QtTest>
#include <QFile>
#include <QTemporaryDir>
#include <algorithm>
#include <cmath>
#include <random>
#include <set>
#include <tuple>

#include "Footage.h"
#include "core/EditOps.h"
#include "core/Model.h"
#include "core/ProjectIO.h"
#include "media/Decoder.h"
#include "media/FrameTiming.h"
#include "media/MediaPool.h"
#include "media/Proxy.h"
#include "render/Compositor.h"
#include "render/Exporter.h"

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
        s.times = steady(3, {30, 1}), s.sound.clear(), s.bFrames = 0, s.lines = true, s.coder = {{"crf", "0"}};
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
};


QTEST_GUILESS_MAIN(TestFootage)
#include "test_footage.moc"
