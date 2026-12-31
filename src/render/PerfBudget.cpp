// Montage — 4K real-time budgets as a regression gate (render/PerfBudget.h).
#include "PerfBudget.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTemporaryDir>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>

#include "Compositor.h"
#include "Exporter.h"
#include "GpuCompositor.h"
#include "SelfTest.h"
#include "core/EditOps.h"
#include "core/Effects.h"
#include "core/StageTimes.h"
#include "media/MediaPool.h"

namespace montage::budget {

namespace {

using Clock = std::chrono::steady_clock;

std::string fmt(const char* f, double a, double b = 0, double c = 0, double d = 0) {
    char buf[256];
    std::snprintf(buf, sizeof buf, f, a, b, c, d);
    return buf;
}

// A run's stages as a frame's milliseconds.
std::map<std::string, double> perFrame(const stages::Totals& t, int frames) {
    std::map<std::string, double> out;
    for (const auto& [name, sec] : t.seconds) out[name] = frames > 0 ? sec * 1000.0 / frames : 0;
    return out;
}

// The export settings of the workload's render (render/SelfTest's clips are made the same way).
bool exportSettingsFor(const std::string& id, const std::string& path, bool sound, ExportSettings& es) {
    es.path = path;
    es.audioCodec = !sound ? "none" : (id == "prores" ? "pcm_s16le" : "aac");
    if (id == "h264") {
        es.videoCodec = "libx264", es.preset = "veryfast", es.crf = 20, es.pixFmt = "yuv420p";
    } else if (id == "prores") {
        es.videoCodec = "prores_ks", es.profile = "hq";
    } else if (id == "hevc10") {
        es.videoCodec = "libx265", es.preset = "ultrafast", es.crf = 22, es.pixFmt = "yuv420p10le";
    } else {
        return false;
    }
    return true;
}

bool writeBudgetWav(const std::string& path, double seconds, int sampleRate = 48000) {
    const QString qpath = QString::fromStdString(path);
    if (QFile::exists(qpath)) return true;
    const int channels = 2;
    const int frames = std::max(sampleRate, int(std::lround(seconds * sampleRate)));
    const uint32_t dataBytes = uint32_t(frames * channels * 2);
    QByteArray wav;
    wav.reserve(44 + int(dataBytes));
    auto putU16 = [&](uint16_t v) {
        const char b[2] = {char(v & 0xff), char((v >> 8) & 0xff)};
        wav.append(b, 2);
    };
    auto putU32 = [&](uint32_t v) {
        const char b[4] = {char(v & 0xff), char((v >> 8) & 0xff), char((v >> 16) & 0xff), char((v >> 24) & 0xff)};
        wav.append(b, 4);
    };
    wav.append("RIFF", 4);
    putU32(36u + dataBytes);
    wav.append("WAVEfmt ", 8);
    putU32(16u);
    putU16(1u);
    putU16(uint16_t(channels));
    putU32(uint32_t(sampleRate));
    putU32(uint32_t(sampleRate * channels * 2));
    putU16(uint16_t(channels * 2));
    putU16(16u);
    wav.append("data", 4);
    putU32(dataBytes);
    constexpr double kTwoPi = 6.28318530717958647692;
    for (int i = 0; i < frames; ++i) {
        const double t = double(i) / sampleRate;
        const auto l = uint16_t(int16_t(8000.0 * std::sin(kTwoPi * 220.0 * t)));
        const auto r = uint16_t(int16_t(8000.0 * std::sin(kTwoPi * 330.0 * t)));
        putU16(l);
        putU16(r);
    }
    QSaveFile f(qpath);
    return f.open(QIODevice::WriteOnly) && f.write(wav) == wav.size() && f.commit();
}

const char* extensionOf(const std::string& id) { return id == "prores" ? "mov" : "mp4"; }

}  // namespace

const Run* Budget::run(const std::string& key) const {
    for (const Run& r : runs)
        if (r.key() == key) return &r;
    return nullptr;
}

QJsonObject Budget::json() const {
    QJsonArray rs;
    for (const Run& r : runs) {
        QJsonObject st;
        for (const auto& [name, ms] : r.stages) st[QString::fromStdString(name)] = ms;
        rs.append(QJsonObject{{"kind", QString::fromStdString(r.kind)}, {"gpu", r.gpu}, {"frames", r.frames}, {"frameMs", r.frameMs},
                              {"realTimeMs", r.realTimeMs}, {"stages", st}});
    }
    QJsonObject obj{{"machine", QString::fromStdString(machine)},
                    {"description", QString::fromStdString(description)},
                    {"recorded", QString::fromStdString(recorded)},
                    {"version", QString::fromStdString(version)},
                    {"width", width},
                    {"height", height},
                    {"fps", fps},
                    {"source", QString::fromStdString(source)},
                    {"output", QString::fromStdString(output)},
                    {"runs", rs}};
    if (sound) obj[QStringLiteral("sound")] = true;
    return obj;
}

std::optional<Budget> Budget::fromJson(const QJsonObject& o) {
    if (!o.contains("runs") || !o.value("runs").isArray()) return std::nullopt;
    Budget b;
    b.machine = o.value("machine").toString().toStdString();
    b.description = o.value("description").toString().toStdString();
    b.recorded = o.value("recorded").toString().toStdString();
    b.version = o.value("version").toString().toStdString();
    b.width = o.value("width").toInt();
    b.height = o.value("height").toInt();
    b.fps = o.value("fps").toDouble();
    b.source = o.value("source").toString().toStdString();
    b.output = o.value("output").toString().toStdString();
    b.sound = o.value(QStringLiteral("sound")).toBool(false);
    for (const QJsonValue& v : o.value("runs").toArray()) {
        const QJsonObject r = v.toObject();
        Run run;
        run.kind = r.value("kind").toString().toStdString();
        run.gpu = r.value("gpu").toBool();
        run.frames = r.value("frames").toInt();
        run.frameMs = r.value("frameMs").toDouble();
        run.realTimeMs = r.value("realTimeMs").toDouble();
        const QJsonObject st = r.value("stages").toObject();
        for (auto it = st.begin(); it != st.end(); ++it) run.stages[it.key().toStdString()] = it.value().toDouble();
        if (run.kind.empty() || !(run.frameMs > 0)) continue;  // (nothing to hold a run to)
        b.runs.push_back(std::move(run));
    }
    if (b.runs.empty()) return std::nullopt;
    return b;
}

std::string Budget::text() const {
    std::string t = description + "\n" + std::to_string(width) + " x " + std::to_string(height) + " at " + fmt("%g", fps) + " fps, " + source +
                    " clip, " + output + " export" + (sound ? ", with sound and cuts" : "") + "\n";
    for (const Run& r : runs) {
        t += "  " + r.key() + ": " + fmt("%.1f ms a frame (%.1f fps; real time is %.1f ms)", r.frameMs, r.frameMs > 0 ? 1000 / r.frameMs : 0, r.realTimeMs) +
             (r.realTime() ? "" : ", slower than real time") + "\n";
        for (const auto& [name, ms] : r.stages) t += "    " + name + fmt(": %.2f ms", ms) + "\n";
    }
    return t;
}

std::string machineDescription(bool gpu) {
    selftest::Options so;
    const selftest::Report r = selftest::startReport(so);
    std::string d = r.cpu + ", " + std::to_string(r.cores) + " cores, " + fmt("%.0f GB", std::round(r.memoryGb)) + ", " +
                    QSysInfo::kernelType().toStdString() + " " + QSysInfo::currentCpuArchitecture().toStdString();
    if (gpu) {
        const std::string device = gpu::deviceName();
        d += ", GPU: " + (device.empty() ? std::string("none") : device);
    }
    return d;
}

std::string machineKey(bool gpu) {
    // (Readable where it can be: the processor's name, then a short hash of the whole description, so two computers
    // that differ only in memory or GPU do not share a budget.)
    const std::string d = machineDescription(gpu);
    selftest::Options so;
    std::string cpu = selftest::startReport(so).cpu;
    std::string name;
    for (char c : cpu) {
        if (std::isalnum(static_cast<unsigned char>(c))) name += char(std::tolower(static_cast<unsigned char>(c)));
        else if (!name.empty() && name.back() != '-') name += '-';
    }
    while (!name.empty() && name.back() == '-') name.pop_back();
    if (name.size() > 40) name.resize(40);
    const QByteArray hash = QCryptographicHash::hash(QByteArray::fromStdString(d), QCryptographicHash::Sha256).toHex().left(10);
    return (name.empty() ? std::string("computer") : name) + "-" + hash.toStdString();
}

Budget measure(const Options& o, const Progress& progress, const std::atomic<bool>* cancel, std::string* error) {
    Budget b;
    b.width = o.width, b.height = o.height, b.fps = o.fps.toDouble();
    b.source = o.source, b.output = o.output;
    b.sound = o.sound;
    b.version = MONTAGE_VERSION;
    b.recorded = QDateTime::currentDateTimeUtc().toString(Qt::ISODate).toStdString();
    b.machine = machineKey(o.gpu);
    b.description = machineDescription(o.gpu);
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        b.runs.clear();
        return b;
    };
    if (o.frames < 1 || o.width < 16 || o.height < 16 || !(b.fps > 0)) return fail("The workload needs a size, a rate and at least one frame");
    if (o.gpu && !gpu::available()) return fail("No GPU compositor here to measure");
    std::unique_ptr<QTemporaryDir> own;
    std::string folder = o.folder;
    if (folder.empty()) {
        own = std::make_unique<QTemporaryDir>();
        if (!own->isValid()) return fail("No temporary folder");
        folder = own->path().toStdString();
    }
    QDir().mkpath(QString::fromStdString(folder));
    // The clip: bars under moving grain (render/SelfTest's), one frame longer than the frames timed, and kept for the
    // next measurement where the folder is the caller's. (Named for its size and rate, so another workload makes its own.)
    selftest::Options so;
    so.width = o.width, so.height = o.height, so.fps = o.fps;
    so.seconds = double(o.frames + 2) / b.fps;
    so.codecs = {o.source};
    const std::string tag = std::to_string(o.width) + "x" + std::to_string(o.height) + "-" + fmt("%g", b.fps) + "-" + std::to_string(o.frames);
    const std::string clipFolder = folder + "/budget-clip-" + tag;
    selftest::CodecRun clip;
    {
        QDir().mkpath(QString::fromStdString(clipFolder));
        const QStringList kept = QDir(QString::fromStdString(clipFolder)).entryList({QStringLiteral("selftest-") + QString::fromStdString(o.source) + ".*"}, QDir::Files);
        if (!kept.isEmpty()) {
            clip.id = o.source;
            clip.made = true;
            clip.path = clipFolder + "/" + kept.front().toStdString();
        } else {
            if (progress) progress("Making the 4K clip", 0);
            std::vector<selftest::CodecRun> made = selftest::makeClips(so, clipFolder, {}, cancel);
            if (made.empty() || !made.front().made) {
                QDir(QString::fromStdString(clipFolder)).removeRecursively();
                return fail(made.empty() ? "Unknown clip codec " + o.source : "The clip " + made.front().why);
            }
            clip = made.front();
        }
    }
    if (cancel && cancel->load()) return fail("Cancelled");
    // The workload: the clip graded (Color Correct: lift, gain, saturation), a title over it.
    Project p = selftest::clipProject(clip, so);
    Sequence* s = p.active();
    if (!s || s->duration() < o.frames + 1) return fail("The clip could not be placed in a sequence");
    for (Clip& c : s->videoTracks[0].clips) {
        Effect cc = makeEffect(p, "color_correct");
        cc.params["lift"] = Param(0.02);
        cc.params["gain"] = Param(1.1);
        cc.params["saturation"] = Param(1.2);
        c.effects.push_back(cc);
    }
    std::string wavPath;
    if (o.sound) {
        const FrameTime totalDur = s->duration();
        for (FrameTime cut = 4; cut < totalDur; cut += 4) edit::razor(p, *s, {TrackKind::Video, 0}, cut);
        wavPath = clipFolder + "/budget-sound.wav";
        const double wavSeconds = std::max(1.0, double(totalDur + 2) / b.fps);
        if (!writeBudgetWav(wavPath, wavSeconds)) return fail("Could not write the sound clip");
        MediaItem am;
        am.id = p.newId();
        am.kind = MediaKind::Audio;
        am.name = "budget-sound.wav";
        am.path = wavPath;
        am.duration = wavSeconds;
        am.hasAudio = true;
        am.sampleRate = 48000;
        am.channels = 2;
        am.audioCodec = "pcm_s16le";
        p.media.push_back(am);
        while (s->audioTracks.size() < 2)
            s->audioTracks.push_back(makeTrack(p, TrackKind::Audio, "A" + std::to_string(s->audioTracks.size() + 1)));
        for (int ti = 0; ti < 2; ++ti) {
            Clip a = makeClip(p, am, TrackKind::Audio, *s);
            a.start = 0;
            a.head = 0;
            a.duration = totalDur;
            edit::overwrite(p, *s, {TrackKind::Audio, ti}, a);
            for (FrameTime cut = 6; cut < totalDur; cut += 6) edit::razor(p, *s, {TrackKind::Audio, ti}, cut);
            for (Clip& c : s->audioTracks[size_t(ti)].clips) {
                Param gain;
                gain.addKey(0, ti == 0 ? -9.0 : -6.0);
                if (c.duration > 1) gain.addKey(c.duration - 1, ti == 0 ? -3.0 : -9.0);
                c.audio.params["gain_db"] = std::move(gain);
            }
        }
    }
    auto forgetMedia = [&]() {
        MediaPool::instance().forget(clip.path);
        if (!wavPath.empty()) MediaPool::instance().forget(wavPath);
    };
    {
        Clip title = makeGeneratorClip(p, "title", s->duration());
        title.generator.strings["text"] = "Montage 4K budget";
        if (s->videoTracks.size() < 2) s->videoTracks.push_back(makeTrack(p, TrackKind::Video, "V2"));
        edit::overwrite(p, *s, {TrackKind::Video, 1}, title);
    }
    const double realTime = 1000.0 / b.fps;
    // Played as the Program monitor plays it: one frame after another, each drawn as its 8-bit picture.
    if (o.playback) {
        if (progress) progress("Playing the workload", 0.3);
        forgetMedia();
        RenderOptions ro;
        ro.offlineProxies = true;
        ro.displaySpace = "rec709";
        ro.gpu = o.gpu;
        renderProgramFrameRgba8(p, *s, 0, ro);  // (decoders opened, shaders built: not timed)
        stages::start();
        const auto t0 = Clock::now();
        int n = 0;
        for (FrameTime t = 1; t <= o.frames && !(cancel && cancel->load()); ++t, ++n) {
            const stages::Scope frame("composite");
            const QImage q = renderProgramFrameRgba8(p, *s, t, ro);
            if (q.isNull()) {
                stages::stop();
                return fail("A frame could not be drawn");
            }
        }
        const double sec = std::chrono::duration<double>(Clock::now() - t0).count();
        const stages::Totals totals = stages::stop();
        if (cancel && cancel->load()) return fail("Cancelled");
        Run r;
        r.kind = "playback", r.gpu = o.gpu, r.frames = n, r.realTimeMs = realTime;
        r.frameMs = n > 0 ? sec * 1000 / n : 0;
        r.stages = perFrame(totals, n);
        b.runs.push_back(std::move(r));
        forgetMedia();
    }
    // Rendered as an export renders it: every frame, converted to the encoder's format, coded and written.
    if (o.render) {
        if (progress) progress("Rendering the workload", 0.6);
        ExportSettings es;
        const std::string out = folder + "/budget-render." + extensionOf(o.output);
        if (!exportSettingsFor(o.output, out, o.sound, es)) return fail("Unknown export codec " + o.output);
        es.gpu = o.gpu;
        es.in = 1;
        es.out = 1 + o.frames;
        std::string err;
        stages::start();
        const auto t0 = Clock::now();
        const bool ok = exportSequence(p, *s, es, {}, cancel, &err);
        const double sec = std::chrono::duration<double>(Clock::now() - t0).count();
        const stages::Totals totals = stages::stop();
        QFile::remove(QString::fromStdString(out));
        forgetMedia();
        if (!ok) return fail("The render failed: " + err);
        Run r;
        r.kind = "render", r.gpu = o.gpu, r.frames = o.frames, r.realTimeMs = realTime;
        r.frameMs = sec * 1000 / o.frames;
        r.stages = perFrame(totals, o.frames);
        // (what the export did besides its stages: opening the file, its encoders and decoders, the header and trailer)
        double staged = 0;
        for (const auto& [name, ms] : r.stages) staged += ms;
        r.stages["setup"] = std::max(0.0, r.frameMs - staged);
        b.runs.push_back(std::move(r));
    }
    if (progress) progress("Measured", 1);
    return b;
}

std::string defaultFile() {
    const QByteArray env = qgetenv("MONTAGE_BUDGETS");
    if (!env.isEmpty()) return QString::fromLocal8Bit(env).toStdString();
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath(QStringLiteral("budgets.json")).toStdString();
}

namespace {

bool readFile(const std::string& file, QJsonObject& root, std::string* error) {
    QFile f(QString::fromStdString(file));
    if (!f.exists()) return true;
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = "Cannot read " + file;
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error) *error = file + " is not a budgets file: " + pe.errorString().toStdString();
        return false;
    }
    root = doc.object();
    return true;
}

}  // namespace

bool record(const std::string& file, const Budget& b, std::string* error) {
    if (b.runs.empty() || b.machine.empty()) {
        if (error) *error = "Nothing measured to record";
        return false;
    }
    QJsonObject root;
    if (!readFile(file, root, error)) return false;
    QJsonObject machines = root.value("machines").toObject();
    machines[QString::fromStdString(b.machine)] = b.json();
    root["machines"] = machines;
    QDir().mkpath(QFileInfo(QString::fromStdString(file)).absolutePath());
    QSaveFile f(QString::fromStdString(file));
    if (!f.open(QIODevice::WriteOnly) || f.write(QJsonDocument(root).toJson(QJsonDocument::Indented)) < 0 || !f.commit()) {
        if (error) *error = "Cannot write " + file;
        return false;
    }
    return true;
}

std::optional<Budget> recorded(const std::string& file, const std::string& machine, std::string* error) {
    QJsonObject root;
    if (!readFile(file, root, error)) return std::nullopt;
    const QJsonValue v = root.value("machines").toObject().value(QString::fromStdString(machine));
    if (!v.isObject()) {
        if (error) *error = "No budget is recorded for this computer (" + machine + ") in " + file;
        return std::nullopt;
    }
    auto b = Budget::fromJson(v.toObject());
    if (!b && error) *error = "The budget for this computer in " + file + " holds no runs";
    return b;
}

std::string Verdict::text() const {
    std::string t;
    if (!comparable) t = "Not comparable with the budget:\n";
    else if (passed) t = fmt("Within budget (margin %.0f %%).\n", margin * 100);
    else {
        const Slow& w = slow.front();
        t = "Slower than the budget: " + w.stage + " in " + w.run + fmt(" took %.2f ms a frame against %.2f (%.0f %% over; margin %.0f %%).\n",
                                                                         w.ms, w.budgetMs, w.over() * 100, margin * 100);
    }
    for (const std::string& l : lines) t += "  " + l + "\n";
    return t;
}

Verdict check(const Budget& budget, const std::vector<Budget>& measured, double margin, double floorMs) {
    Verdict v;
    v.margin = margin;
    if (measured.empty()) {
        v.comparable = v.passed = false;
        v.lines.push_back("nothing was measured");
        return v;
    }
    const Budget& first = measured.front();
    if (first.width != budget.width || first.height != budget.height || std::fabs(first.fps - budget.fps) > 1e-6 || first.source != budget.source ||
        first.output != budget.output || first.sound != budget.sound) {
        v.comparable = v.passed = false;
        v.lines.push_back("the budget was measured at " + std::to_string(budget.width) + " x " + std::to_string(budget.height) + fmt(" %g fps", budget.fps) +
                          " (" + budget.source + " to " + budget.output + (budget.sound ? ", with sound and cuts" : "") + "), this run at " + std::to_string(first.width) + " x " +
                          std::to_string(first.height) + fmt(" %g fps", first.fps) + " (" + first.source + " to " + first.output + (first.sound ? ", with sound and cuts" : "") + ")");
        return v;
    }
    for (const Run& want : budget.runs) {
        // The best of the repeats, the frame and each stage on its own.
        double bestFrame = -1;
        std::map<std::string, double> best;
        bool any = false;
        for (const Budget& m : measured)
            if (const Run* r = m.run(want.key())) {
                any = true;
                bestFrame = bestFrame < 0 ? r->frameMs : std::min(bestFrame, r->frameMs);
                for (const auto& [name, ms] : r->stages) best[name] = best.count(name) ? std::min(best[name], ms) : ms;
            }
        if (!any) {
            v.comparable = v.passed = false;
            v.lines.push_back(want.key() + ": not measured in this run");
            continue;
        }
        auto judge = [&](const std::string& stage, double ms, double budgetMs) {
            const bool slow = ms > budgetMs * (1 + margin) && ms - budgetMs > floorMs;
            v.lines.push_back(want.key() + " " + stage + fmt(": %.2f ms a frame, budget %.2f (%+.0f %%)", ms, budgetMs, budgetMs > 0 ? (ms / budgetMs - 1) * 100 : 0) +
                              (slow ? ", SLOW" : ""));
            if (slow) v.slow.push_back({want.key(), stage, ms, budgetMs});
        };
        judge("frame", bestFrame, want.frameMs);
        for (const auto& [name, budgetMs] : want.stages) judge(name, best.count(name) ? best[name] : 0.0, budgetMs);
        // (a stage the budget never saw: held to nothing but the floor)
        for (const auto& [name, ms] : best)
            if (!want.stages.count(name)) judge(name, ms, 0.0);
    }
    // The worst first: by how much over its allowance it went (in ms), so the stage that cost the frame its budget leads,
    // the whole frame only when no single stage accounts for it.
    std::stable_sort(v.slow.begin(), v.slow.end(), [margin](const Slow& a, const Slow& b) {
        auto excess = [margin](const Slow& s) { return (s.stage == "frame" ? 0.5 : 1.0) * (s.ms - s.budgetMs * (1 + margin)); };
        return excess(a) > excess(b);
    });
    if (!v.slow.empty()) {
        v.passed = false;
        v.slowest = v.slow.front().stage;
    }
    return v;
}

Options workloadOf(const Budget& budget, const Options& o) {
    Options own = o;
    own.width = budget.width, own.height = budget.height;
    // (the rate as a fraction again: whole, a thousand-and-first's (23.976, 29.97, 59.94), else to the thousandth, so
    // that measured again it is the budget's to the last digit)
    own.fps = Rational{int(std::lround(budget.fps * 1000)), 1000};
    for (const int den : {1, 1001})
        if (const double n = budget.fps * den; n >= 1 && std::fabs(n - std::round(n)) < 1e-6 * den) {
            own.fps = Rational{int(std::lround(n)), den};
            break;
        }
    own.source = budget.source, own.output = budget.output;
    own.sound = budget.sound;
    own.playback = budget.run("playback/cpu") || budget.run("playback/gpu");
    own.render = budget.run("render/cpu") || budget.run("render/gpu");
    // (as many frames as the budget timed: a frame's share of the run's setup depends on them; a render's count, all
    // of whose frames are timed, before a playback's, which stops early when cancelled)
    int frames = 0;
    for (const Run& r : budget.runs)
        if (r.frames > 0 && (frames == 0 || r.kind == "render")) frames = r.frames;
    if (frames > 0) own.frames = frames;
    return own;
}

Verdict measureAndCheck(const Budget& budget, const Options& o, int repeats, double margin, const Progress& progress,
                        const std::atomic<bool>* cancel, std::string* error) {
    const Options own = workloadOf(budget, o);
    std::vector<Budget> measured;
    Verdict v;
    for (int i = 0; i < std::max(1, repeats); ++i) {
        if (progress) progress("Measuring, " + std::to_string(i + 1) + " of " + std::to_string(std::max(1, repeats)), double(i) / std::max(1, repeats));
        std::string e;
        Budget m = measure(own, {}, cancel, &e);
        if (m.runs.empty()) {
            if (error) *error = e;
            v.comparable = v.passed = false;
            v.lines.push_back("the measurement failed: " + e);
            return v;
        }
        measured.push_back(std::move(m));
        v = check(budget, measured, margin);
        if (v.passed || !v.comparable) break;  // (within budget once is enough; a slow stage must be slow every time)
    }
    return v;
}

}  // namespace montage::budget
