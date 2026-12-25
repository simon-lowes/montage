// Montage tests — what an export is said to come to before and while it is made (render/ExportEstimate.h): the file's
// size, exact where the settings fix it and within what it says elsewhere, and the time left when an export's parts
// take unlike times.
#include <QFileInfo>
#include <QGuiApplication>
#include <QTemporaryDir>
#include <QtTest>
#include <clocale>

#include "ManualFootage.h"
#include "render/ExportEstimate.h"

using namespace montage;

class TestExportEstimate : public QObject {
    Q_OBJECT

    QTemporaryDir dir_;
    Project film_;

    const Sequence& seq() const { return film_.sequences.back(); }
    const ExportPreset* preset(const char* name) const { return findExportPreset(name); }
    // A film of one painted place moved over, with a sound.
    void makeFilm(int w, int h, FrameTime frames) {
        film_ = Project();
        film_.sequences.push_back(makeSequence(film_, "film", w, h, Rational{25, 1}, 1, 1));
        film_.activeSequence = film_.sequences.back().id;
        for (const char* file : {"harbour.png", "tune.wav"}) {
            MediaItem m;
            QVERIFY(probeMedia(dir_.filePath(QLatin1String(file)).toStdString(), m));
            m.id = film_.newId();
            film_.media.push_back(m);
        }
        Clip c = makeClip(film_, film_.media[0], TrackKind::Video, seq());
        c.duration = frames;
        c.motion.params["scale"] = 130.0 * w / 1920;
        c.motion.params["pos_x"].addKey(0, 0.10 * w, Interp::Linear);
        c.motion.params["pos_x"].addKey(frames - 1, -0.10 * w, Interp::Linear);
        edit::overwrite(film_, film_.sequences.back(), {TrackKind::Video, 0}, c);
        Clip a = makeClip(film_, film_.media[1], TrackKind::Audio, seq());
        a.duration = frames;
        edit::overwrite(film_, film_.sequences.back(), {TrackKind::Audio, 0}, a);
    }
    // Exported: the size it had, 0 when it failed.
    double sizeOf(ExportSettings s, const QString& file, std::string* why) {
        s.path = dir_.filePath(file).toStdString();
        if (!exportSequence(film_, seq(), s, nullptr, nullptr, why)) return 0;
        const double bytes = double(QFileInfo(dir_.filePath(file)).size());
        QFile::remove(dir_.filePath(file));
        return bytes;
    }

private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        QImage img(testing::paint::kW, testing::paint::kH, QImage::Format_RGB32);
        {
            QPainter p(&img);
            p.setRenderHint(QPainter::Antialiasing);
            testing::paint::harbour(p);
        }
        testing::paint::finish(img, 3);
        QVERIFY(img.save(dir_.filePath("harbour.png")));
        QVERIFY(testing::writeSound(dir_.filePath("tune.wav"), 12, [](double t, int c) { return 0.3 * std::sin(2 * 3.14159265 * (220 + 20 * c) * t); }));
    }

    void everyPresetSaysASize() {
        makeFilm(1920, 1080, 250);
        for (const ExportPreset& x : exportPresets()) {
            const ExportSize e = estimateExportSize(seq(), x.settings);
            QVERIFY2(e.bytes > 1000 && std::abs(e.seconds - 10) < 0.05, qPrintable(QStringLiteral("%1: %2 bytes, %3 s").arg(QString::fromStdString(x.name)).arg(e.bytes).arg(e.seconds)));
            QVERIFY2(e.low <= e.bytes && e.bytes <= e.high && (!e.exact || e.high < e.low * 1.025), x.name.c_str());
        }
        // Nothing to export has no size; part of it, its part; at another rate, the same time.
        ExportSettings s = preset("H.264 High Quality") ? preset("H.264 High Quality")->settings : exportPresets().front().settings;
        s.in = 50, s.out = 50;
        QCOMPARE(estimateExportSize(seq(), s).bytes, 0.0);
        s.out = 100;
        const ExportSize fifth = estimateExportSize(seq(), s);
        s.in = 0, s.out = -1;
        QVERIFY(std::abs(estimateExportSize(seq(), s).bytes / fifth.bytes - 5) < 0.01);
        // Half the size of the picture takes less, and a better quality more.
        const double whole = estimateExportSize(seq(), s).bytes;
        ExportSettings t = s;
        t.width = 960, t.height = 540;
        QVERIFY(estimateExportSize(seq(), t).bytes < whole * 0.6);
        t = s;
        t.crf -= 6;
        QVERIFY(estimateExportSize(seq(), t).bytes > whole * 1.5);
    }

    // Where the codec fixes the size, it is what the file has, within a hundredth; coded sound is said to be about that.
    void fixedRatesAreExact_data() {
        QTest::addColumn<QString>("codec");
        QTest::addColumn<QString>("profile");
        QTest::addColumn<QString>("pixels");
        QTest::addColumn<QString>("sound");
        QTest::addColumn<QString>("file");
        QTest::newRow("DNxHR HQX") << "dnxhd" << "dnxhr_hqx" << "yuv422p10le" << "pcm_s24le" << "a.mov";
        QTest::newRow("DNxHR SQ") << "dnxhd" << "dnxhr_sq" << "yuv422p" << "pcm_s16le" << "b.mov";
        QTest::newRow("DNxHR LB, MXF") << "dnxhd" << "dnxhr_lb" << "yuv422p" << "pcm_s24le" << "c.mxf";
        QTest::newRow("uncompressed") << "v210" << "" << "yuv422p10le" << "pcm_s24le" << "d.mov";
        QTest::newRow("sound alone, WAV") << "none" << "" << "" << "pcm_s24le" << "e.wav";
        QTest::newRow("sound alone, AAC") << "none" << "" << "" << "aac" << "f.m4a";
    }
    void fixedRatesAreExact() {
        QFETCH(QString, codec);
        QFETCH(QString, profile);
        QFETCH(QString, pixels);
        QFETCH(QString, sound);
        QFETCH(QString, file);
        makeFilm(1920, 1080, codec == "none" ? 250 : 20);
        ExportSettings s;
        s.videoCodec = codec.toStdString(), s.profile = profile.toStdString(), s.pixFmt = pixels.toStdString(), s.audioCodec = sound.toStdString();
        const ExportSize e = estimateExportSize(seq(), s);
        std::string why;
        const double got = sizeOf(s, file, &why);
        QVERIFY2(got > 0, why.c_str());
        QCOMPARE(e.exact, sound != "aac");
        QVERIFY2(e.exact ? std::abs(got / e.bytes - 1) < 0.01 : got > e.low && got < e.high, qPrintable(QStringLiteral("%1 bytes, said to be %2").arg(got).arg(e.bytes)));
    }

    // Where the pictures decide it, it says it is a guess, and the file lies within what it says; a guess that is far
    // off comes right from what has been written.
    void guessesHoldAndAreCorrected() {
        makeFilm(1280, 720, 150);
        ExportSettings s;
        s.videoCodec = "libx264", s.crf = 20, s.preset = "veryfast", s.audioCodec = "aac";
        ExportSize e = estimateExportSize(seq(), s);
        QVERIFY(!e.exact && e.low < e.bytes && e.bytes < e.high);
        std::vector<std::pair<double, double>> told;  // bytes and the seconds they hold
        s.written = [&](int64_t bytes, double seconds) { told.push_back({double(bytes), seconds}); };
        std::string why;
        const double got = sizeOf(s, "g.mp4", &why);
        QVERIFY2(got > 0, why.c_str());
        QVERIFY2(got > e.low && got < e.high, qPrintable(QStringLiteral("%1 bytes, said to be %2 to %3").arg(got).arg(e.low).arg(e.high)));
        QVERIFY(told.size() > 5);
        for (size_t i = 1; i < told.size(); ++i) QVERIFY(told[i].first >= told[i - 1].first && told[i].second >= told[i - 1].second);
        QVERIFY(told.back().first <= got && told.back().second <= e.seconds + 0.05);
        // From half of it, nearer than the guess by far, even when that was four times too much.
        e.bytes = got * 4, e.high = got * 5;
        double half = 0;
        for (const auto& [bytes, seconds] : told)
            if (!half && seconds >= e.seconds / 2) half = e.corrected(bytes, seconds);
        QVERIFY2(half > got * 0.6 && half < got * 1.5, qPrintable(QStringLiteral("%1 at half way, %2 in the end").arg(half).arg(got)));
        QCOMPARE(e.corrected(1000, e.seconds), 1000.0);
        QVERIFY(std::abs(e.corrected(0, 0) - e.bytes) < 1);
    }

    // A film whose first two thirds are one plain clip and whose last third holds six layers with effects, which take
    // eight times as long to make: the time left, told as the export goes, against what is then really left.
    void timeLeftWhenPartsDiffer() {
        Project p;
        p.sequences.push_back(makeSequence(p, "s", 1920, 1080, Rational{25, 1}, 6, 1));
        p.activeSequence = p.sequences.back().id;
        Sequence& s = p.sequences.back();
        constexpr FrameTime kPlain = 1000, kAll = 1500;
        edit::overwrite(p, s, {TrackKind::Video, 0}, makeGeneratorClip(p, "color", kPlain));
        for (int i = 0; i < 6; ++i) {
            Clip c = makeGeneratorClip(p, "color", kAll - kPlain);
            c.start = kPlain;
            for (int k = 0; k < 2; ++k) c.effects.push_back(makeEffect(p, "gaussian_blur"));
            edit::overwrite(p, s, {TrackKind::Video, i}, c);
        }
        QVERIFY(exportFrameWeight(p, s, kPlain + 5) > 4 * exportFrameWeight(p, s, 5));
        auto cost = [&](FrameTime f) { return f < kPlain ? 0.01 : 0.08; };
        double all = 0;
        for (FrameTime f = 0; f < kAll; ++f) all += cost(f);
        // Told every five frames; the worst either is off by, in shares of the whole.
        auto run = [&](int passes, double* worst, double* plainWorst, double* nearEnd) {
            ExportTimeLeft left;
            left.start(p, s, 0, kAll);
            QCOMPARE(left.stretches().size(), size_t(2));
            QVERIFY(left.left() < 0);
            double t = 0;
            *worst = *plainWorst = *nearEnd = 0;
            for (int pass = 0; pass < passes; ++pass)
                for (FrameTime f = 0; f < kAll; ++f) {
                    t += cost(f);
                    if (f % 5 && f + 1 < kAll) continue;
                    const double done = (pass + double(f + 1) / kAll) / passes, really = all * passes - t;
                    left.at(done, f, t);
                    if (done < 0.1) continue;  // (the first tenth to find its feet)
                    QVERIFY(left.left() >= 0);
                    const double off = std::abs(left.left() - really) / (all * passes);
                    *worst = std::max(*worst, off);
                    *plainWorst = std::max(*plainWorst, std::abs(t * (1 - done) / done - really) / (all * passes));
                    if (done > 0.8) *nearEnd = std::max(*nearEnd, off);
                }
            QVERIFY(left.left() < 0.2);
        };
        double worst = 0, plain = 0, nearEnd = 0;
        run(1, &worst, &plain, &nearEnd);
        QVERIFY2(plain > 0.6, qPrintable(QString::number(plain)));  // (in proportion to the frames, most of it is missed)
        QVERIFY2(worst < 0.35 && nearEnd < 0.05, qPrintable(QStringLiteral("off by %1, near the end by %2").arg(worst).arg(nearEnd)));
        run(2, &worst, &plain, &nearEnd);
        QVERIFY2(worst < 0.35 && nearEnd < 0.05, qPrintable(QStringLiteral("two passes: off by %1, near the end by %2").arg(worst).arg(nearEnd)));
    }
};

int main(int argc, char** argv) {
    qputenv("MONTAGE_INFERENCE", "cpu");
    QGuiApplication app(argc, argv);
    std::setlocale(LC_NUMERIC, "C");
    TestExportEstimate tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "test_export_estimate.moc"
