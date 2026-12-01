#include "SampleProject.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QStandardPaths>
#include <algorithm>
#include <cmath>

#include "core/EditOps.h"
#include "core/Effects.h"
#include "core/Model.h"
#include "core/ProjectIO.h"
#include "media/Decoder.h"
#include "render/Exporter.h"

namespace montage {

namespace {

const char* const kContext = "montage::SampleProject";
const int kWidth = 1280, kHeight = 720;
const Rational kFps{25, 1};
const double kShotSeconds = 4;
const double kMusicSeconds = 20;
const int kRate = 48000;

// For texts held elsewhere (marked there with QT_TRANSLATE_NOOP); literals call QCoreApplication::translate.
QString translated(const char* text) { return QCoreApplication::translate(kContext, text); }

void setColor(Effect& e, const std::string& name, double r, double g, double b) {
    e.params[name + ".r"] = Param(r);
    e.params[name + ".g"] = Param(g);
    e.params[name + ".b"] = Param(b);
}

void keyed(Effect& e, const std::string& name, FrameTime last, double from, double to) {
    Param& p = e.params[name];
    p.keys.clear();
    p.addKey(0, from);
    p.addKey(last, to);
}

// The generators each shot is made of, bottom track first.
struct Shot {
    const char* file;
    const char* name;
    std::vector<Clip> (*layers)(Project& p, FrameTime frames);
};

std::vector<Clip> morning(Project& p, FrameTime n) {
    Clip sky = makeGeneratorClip(p, "gradient", n);
    setColor(sky.generator, "color_a", 0.95, 0.55, 0.22);
    setColor(sky.generator, "color_b", 0.18, 0.26, 0.55);
    keyed(sky.generator, "angle", n - 1, 70, 110);
    Clip sun = makeGeneratorClip(p, "shape", n);
    sun.generator.params["shape"] = Param(1);  // an ellipse
    sun.generator.params["width"] = Param(220);
    sun.generator.params["height"] = Param(220);
    setColor(sun.generator, "fill_color", 1.0, 0.9, 0.55);
    keyed(sun.generator, "pos_y", n - 1, 220, -120);
    keyed(sun.generator, "pos_x", n - 1, -260, -120);
    Clip dust = makeGeneratorClip(p, "particles_dust", n);
    return {sky, sun, dust};
}

std::vector<Clip> snowfall(Project& p, FrameTime n) {
    Clip sky = makeGeneratorClip(p, "gradient", n);
    setColor(sky.generator, "color_a", 0.05, 0.10, 0.25);
    setColor(sky.generator, "color_b", 0.10, 0.45, 0.50);
    keyed(sky.generator, "angle", n - 1, 90, 60);
    Clip snow = makeGeneratorClip(p, "particles_snow", n);
    return {sky, snow};
}

std::vector<Clip> sparks(Project& p, FrameTime n) {
    Clip night = makeGeneratorClip(p, "color", n);
    setColor(night.generator, "color", 0.03, 0.02, 0.06);
    Clip star = makeGeneratorClip(p, "shape", n);
    star.generator.params["shape"] = Param(3);  // a star
    star.generator.params["width"] = Param(260);
    star.generator.params["height"] = Param(260);
    setColor(star.generator, "fill_color", 0.95, 0.35, 0.25);
    keyed(star.generator, "rotation", n - 1, 0, 144);
    Clip fire = makeGeneratorClip(p, "particles_sparks", n);
    return {night, star, fire};
}

const Shot kShots[] = {
    {"Morning.mp4", QT_TRANSLATE_NOOP("montage::SampleProject", "Morning"), morning},
    {"Snowfall.mp4", QT_TRANSLATE_NOOP("montage::SampleProject", "Snowfall"), snowfall},
    {"Sparks.mp4", QT_TRANSLATE_NOOP("montage::SampleProject", "Sparks"), sparks},
};
const char* const kMusicFile = "Music bed.wav";
const char* const kProjectFile = "Sample Project.montage";

// Whether a file is there and as long as it was made (an earlier run cut short leaves none: files are renamed into
// place once whole).
bool whole(const QString& path, double seconds, MediaItem* probed = nullptr) {
    if (!QFileInfo::exists(path)) return false;
    MediaItem m;
    if (!probeMedia(path.toStdString(), m) || m.duration < seconds - 0.25) return false;
    if (probed) *probed = m;
    return true;
}

bool renderShot(const Shot& shot, const QString& path, const std::function<void(double)>& progress, const std::atomic<bool>* cancel,
                QString* error) {
    Project p;
    Sequence s = makeSequence(p, shot.name, kWidth, kHeight, kFps, 3, 1);
    p.activeSequence = s.id;
    p.sequences.push_back(s);
    const FrameTime n = FrameTime(std::llround(kShotSeconds * kFps.toDouble()));
    std::vector<Clip> layers = shot.layers(p, n);
    Sequence& seq = p.sequences.back();
    for (size_t i = 0; i < layers.size() && i < seq.videoTracks.size(); ++i) {
        layers[i].start = 0;
        seq.videoTracks[i].clips.push_back(std::move(layers[i]));
    }
    ExportSettings es;
    const QString part = QFileInfo(path).absolutePath() + QStringLiteral("/.") + QFileInfo(path).completeBaseName() + QStringLiteral(".part.mp4");
    es.path = part.toStdString();
    es.videoCodec = "libx264";
    es.audioCodec = "none";
    es.crf = 24;
    es.preset = "veryfast";
    std::string err;
    QFile::remove(part);
    if (!exportSequence(p, seq, es, [&](double f, FrameTime) { if (progress) progress(f); }, cancel, &err)) {
        QFile::remove(part);
        if (error) *error = QCoreApplication::translate("montage::SampleProject", "The shot %1 could not be made: %2").arg(translated(shot.name), QString::fromStdString(err));
        return false;
    }
    QFile::remove(path);
    if (!QFile::rename(part, path)) {
        QFile::remove(part);
        if (error) *error = QCoreApplication::translate("montage::SampleProject", "%1 could not be written").arg(QDir::toNativeSeparators(path));
        return false;
    }
    return true;
}

double midiHz(int note) { return 440.0 * std::pow(2.0, (note - 69) / 12.0); }

}  // namespace

QString sampleProjectFolder() {
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/Sample Project");
}

std::vector<float> sampleMusicBed(double seconds, int rate) {
    const int64_t frames = std::max<int64_t>(0, int64_t(std::llround(seconds * rate)));
    std::vector<double> l(size_t(frames), 0.0), r(size_t(frames), 0.0);
    const double beat = 60.0 / 96.0, bar = 4 * beat;
    // C, G, A minor, F: each a bar, round and round.
    const int chords[4][3] = {{60, 64, 67}, {55, 59, 62}, {57, 60, 64}, {53, 57, 60}};
    const double twoPi = 6.283185307179586;
    auto add = [&](double start, double length, double hz, double gain, double pan, double attack, double decay, bool soft) {
        const int64_t a = std::max<int64_t>(0, int64_t(start * rate)), b = std::min<int64_t>(frames, int64_t((start + length) * rate));
        for (int64_t i = a; i < b; ++i) {
            const double t = double(i) / rate - start;
            double env = std::min(1.0, t / attack) * (decay > 0 ? std::exp(-t * decay) : 1.0);
            env *= std::min(1.0, (length - t) / 0.15);  // (no click where it stops)
            const double ph = twoPi * hz * t;
            const double wave = soft ? std::sin(ph) + 0.3 * std::sin(2 * ph) + 0.12 * std::sin(3 * ph) : std::sin(ph) + 0.5 * std::sin(2 * ph) * std::exp(-t * 8);
            const double v = wave * env * gain;
            l[size_t(i)] += v * (1 - pan) * 0.5;
            r[size_t(i)] += v * (1 + pan) * 0.5;
        }
    };
    for (int k = 0; bar * k < seconds; ++k) {
        const int* c = chords[k % 4];
        const double at = bar * k;
        // The pad: the chord held across the bar (overlapping the next a little), spread across the field.
        for (int n = 0; n < 3; ++n) add(at, bar + 0.25, midiHz(c[n]), 0.16, -0.5 + 0.5 * n, 0.4, 0, true);
        // The bass: the root two octaves down, on the first and third beats.
        for (int b = 0; b < 4; b += 2) add(at + b * beat, 2 * beat, midiHz(c[0] - 24), 0.35, 0, 0.01, 1.5, true);
        // The plucked figure: the chord's notes an octave up, in eighths, left and right in turn.
        for (int e = 0; e < 8; ++e) {
            static const int order[8] = {0, 1, 2, 1, 0, 2, 1, 2};
            add(at + e * beat / 2, beat, midiHz(c[order[e]] + 12), 0.14, e % 2 ? 0.4 : -0.4, 0.005, 6, false);
        }
    }
    double peak = 1e-9;
    for (int64_t i = 0; i < frames; ++i) peak = std::max({peak, std::abs(l[size_t(i)]), std::abs(r[size_t(i)])});
    std::vector<float> out(size_t(frames) * 2);
    for (int64_t i = 0; i < frames; ++i) {
        const double t = double(i) / rate;
        const double fade = std::clamp(std::min(t / 1.0, (seconds - t) / 2.0), 0.0, 1.0);
        out[size_t(i) * 2] = float(l[size_t(i)] / peak * 0.6 * fade);
        out[size_t(i) * 2 + 1] = float(r[size_t(i)] / peak * 0.6 * fade);
    }
    return out;
}

bool writeWav16(const QString& path, const std::vector<float>& stereo, int rate, QString* error) {
    QByteArray data;
    const uint32_t bytes = uint32_t(stereo.size() * 2);
    auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) data.append(char((v >> (8 * i)) & 0xff)); };
    auto u16 = [&](uint16_t v) { data.append(char(v & 0xff)), data.append(char(v >> 8)); };
    data.append("RIFF", 4), u32(36 + bytes), data.append("WAVE", 4);
    data.append("fmt ", 4), u32(16), u16(1), u16(2), u32(uint32_t(rate)), u32(uint32_t(rate) * 4), u16(4), u16(16);
    data.append("data", 4), u32(bytes);
    data.reserve(data.size() + int(bytes));
    for (float s : stereo) u16(uint16_t(int16_t(std::lround(std::clamp(double(s), -1.0, 1.0) * 32767.0))));
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size() || !f.commit()) {
        if (error) *error = QCoreApplication::translate("montage::SampleProject", "%1 could not be written").arg(QDir::toNativeSeparators(path));
        return false;
    }
    return true;
}

QString existingSampleProject(const QString& folder) {
    const QDir dir(folder);
    const QString project = dir.filePath(QString::fromLatin1(kProjectFile));
    if (!QFileInfo::exists(project) || !QFileInfo::exists(dir.filePath(QStringLiteral("Music/") + QString::fromLatin1(kMusicFile)))) return {};
    for (const Shot& s : kShots)
        if (!QFileInfo::exists(dir.filePath(QStringLiteral("Footage/") + QString::fromLatin1(s.file)))) return {};
    return project;
}

bool makeSampleProject(const QString& folder, QString* project, const std::function<void(double)>& progress, const std::atomic<bool>* cancel,
                       QString* error) {
    const QDir dir(folder);
    if (!QDir().mkpath(dir.filePath(QStringLiteral("Footage"))) || !QDir().mkpath(dir.filePath(QStringLiteral("Music")))) {
        if (error) *error = QCoreApplication::translate("montage::SampleProject", "%1 could not be made").arg(QDir::toNativeSeparators(folder));
        return false;
    }
    const int parts = int(std::size(kShots)) + 1;
    std::vector<MediaItem> shots;
    for (int i = 0; i < int(std::size(kShots)); ++i) {
        const Shot& s = kShots[i];
        const QString path = dir.filePath(QStringLiteral("Footage/") + QString::fromLatin1(s.file));
        MediaItem m;
        if (!whole(path, kShotSeconds, &m)) {
            auto step = [&](double f) { if (progress) progress((i + f) / parts); };
            if (!renderShot(s, path, step, cancel, error)) return false;
            if (!whole(path, kShotSeconds, &m)) {
                if (error) *error = QCoreApplication::translate("montage::SampleProject", "The shot %1 could not be read back").arg(translated(s.name));
                return false;
            }
        }
        m.name = translated(s.name).toStdString();
        m.bin = "Footage";
        shots.push_back(m);
        if (cancel && *cancel) {
            if (error) *error = QCoreApplication::translate("montage::SampleProject", "Stopped");
            return false;
        }
    }
    const QString musicPath = dir.filePath(QStringLiteral("Music/") + QString::fromLatin1(kMusicFile));
    MediaItem music;
    if (!whole(musicPath, kMusicSeconds, &music)) {
        if (!writeWav16(musicPath, sampleMusicBed(kMusicSeconds, kRate), kRate, error)) return false;
        std::string err;
        if (!probeMedia(musicPath.toStdString(), music, &err)) {
            if (error) *error = QString::fromStdString(err);
            return false;
        }
    }
    music.name = QCoreApplication::translate("montage::SampleProject", "Music bed").toStdString();
    music.bin = "Music";
    if (progress) progress(double(parts - 1) / parts + 0.5 / parts);

    // The project: the shots and the music in their bins, cut one after another under a title, the music beneath.
    Project p;
    p.name = "Sample Project";
    p.bins = {"Footage", "Music"};
    Sequence s = makeSequence(p, QCoreApplication::translate("montage::SampleProject", "Sample cut").toStdString(), kWidth, kHeight, kFps, 2, 2);
    p.activeSequence = s.id;
    p.sequences.push_back(s);
    {
        MediaItem item;
        item.id = p.newId();
        item.kind = MediaKind::Sequence;
        item.name = s.name;
        item.sequenceId = s.id;
        item.hasVideo = item.hasAudio = true;
        item.width = kWidth;
        item.height = kHeight;
        item.fps = kFps;
        p.media.push_back(item);
    }
    for (MediaItem& m : shots) {
        m.id = p.newId();
        p.media.push_back(m);
    }
    music.id = p.newId();
    p.media.push_back(music);
    Sequence& cut = p.sequences.back();
    const double fps = kFps.toDouble();
    FrameTime at = 0;
    for (const MediaItem& m : shots) {
        const edit::Result r = edit::placeMedia(p, cut, m.id, at, 0, kShotSeconds * fps, {TrackKind::Video, 0}, {TrackKind::Audio, 1}, false);
        if (!r.ok) {
            if (error) *error = QString::fromStdString(r.error);
            return false;
        }
        at += FrameTime(std::llround(kShotSeconds * fps));
    }
    Clip title = makeGeneratorClip(p, "title", FrameTime(std::llround(3 * fps)));
    title.generator.strings["text"] = QCoreApplication::translate("montage::SampleProject", "A day in colour").toStdString();
    title.start = FrameTime(std::llround(0.5 * fps));
    edit::overwrite(p, cut, {TrackKind::Video, 1}, title);
    edit::placeMedia(p, cut, music.id, 0, 0, double(at), {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false, false, true);
    const QString path = dir.filePath(QString::fromLatin1(kProjectFile));
    std::string err;
    if (!saveProject(p, path.toStdString(), &err)) {
        if (error) *error = QString::fromStdString(err);
        return false;
    }
    if (progress) progress(1.0);
    if (project) *project = path;
    return true;
}

}  // namespace montage
