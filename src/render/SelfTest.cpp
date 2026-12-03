// Montage — the hardware self-test (render/SelfTest.h).
#include "SelfTest.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QScreen>
#include <QSysInfo>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
}

#ifdef __APPLE__
#include <sys/sysctl.h>
#elif defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "control/Hid.h"
#include "control/Hui.h"
#include "control/MackieControl.h"
#include "control/NinePin.h"
#include "control/SerialPort.h"
#include "control/SpeedEditor.h"
#include "control/Tangent.h"
#include "core/EditOps.h"
#include "core/Effects.h"
#include "media/Decoder.h"
#include "media/HwAccel.h"
#include "media/MediaPool.h"
#include "render/Compositor.h"
#include "render/Exporter.h"
#include "render/GpuCompositor.h"

namespace montage::selftest {

namespace {

using Clock = std::chrono::steady_clock;

double since(Clock::time_point t0) { return std::chrono::duration<double>(Clock::now() - t0).count(); }

std::string fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
std::string fmt(const char* f, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(buf, sizeof buf, f, ap);
    va_end(ap);
    return buf;
}

std::string cpuName() {
#ifdef __APPLE__
    char name[256] = {};
    size_t n = sizeof name - 1;
    if (sysctlbyname("machdep.cpu.brand_string", name, &n, nullptr, 0) == 0) return name;
    return {};
#elif defined(_WIN32)
    const QByteArray id = qgetenv("PROCESSOR_IDENTIFIER");
    return id.toStdString();
#else
    std::ifstream f("/proc/cpuinfo");
    std::string line;
    while (std::getline(f, line))
        if (line.rfind("model name", 0) == 0 || line.rfind("Model", 0) == 0) {
            const size_t colon = line.find(':');
            if (colon != std::string::npos) {
                std::string v = line.substr(colon + 1);
                v.erase(0, v.find_first_not_of(" \t"));
                return v;
            }
        }
    return {};
#endif
}

double memoryGb() {
#ifdef __APPLE__
    uint64_t bytes = 0;
    size_t n = sizeof bytes;
    if (sysctlbyname("hw.memsize", &bytes, &n, nullptr, 0) == 0) return double(bytes) / (1024.0 * 1024 * 1024);
    return 0;
#elif defined(_WIN32)
    MEMORYSTATUSEX m{};
    m.dwLength = sizeof m;
    if (GlobalMemoryStatusEx(&m)) return double(m.ullTotalPhys) / (1024.0 * 1024 * 1024);
    return 0;
#else
    const long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGE_SIZE);
    return pages > 0 && size > 0 ? double(pages) * double(size) / (1024.0 * 1024 * 1024) : 0;
#endif
}

struct CodecSpec {
    const char* id;
    const char* label;
    const char* encoder;
    const char* extension;
    const char* preset;
    const char* profile;
    const char* pixFmt;
    int crf;
};
// (Each the kind of file a camera or an editor's intermediate gives at that size.)
const std::vector<CodecSpec>& codecSpecs() {
    static const std::vector<CodecSpec> specs{
        {"h264", "H.264 8-bit 4:2:0", "libx264", "mp4", "veryfast", "", "yuv420p", 20},
        {"hevc10", "HEVC 10-bit 4:2:0", "libx265", "mp4", "ultrafast", "", "yuv420p10le", 22},
        {"prores", "ProRes 422 HQ", "prores_ks", "mov", "", "hq", "", 0},
        {"dnxhr", "DNxHR HQX", "dnxhd", "mov", "", "dnxhr_hqx", "yuv422p10le", 0},
        {"av1", "AV1 10-bit 4:2:0", "libsvtav1", "mp4", "12", "", "yuv420p10le", 35},
    };
    return specs;
}

QJsonArray strings(const std::vector<std::string>& v) {
    QJsonArray a;
    for (const auto& s : v) a.append(QString::fromStdString(s));
    return a;
}

// MIDI ports of one device: an input and an output with the same name (or the same once "In" and "Out" are taken off).
std::string portBase(std::string n) {
    for (const char* tail : {" In", " Out", " IN", " OUT", " Input", " Output", "-In", "-Out"}) {
        const size_t k = std::string(tail).size();
        if (n.size() > k && n.compare(n.size() - k, k, tail) == 0) return n.substr(0, n.size() - k);
    }
    return n;
}

}  // namespace

// ---- The report.

std::string Report::text() const {
    std::ostringstream o;
    o << "Montage hardware self-test\n";
    o << "Montage " << version << ", " << date << "\n";
    o << "System: " << os << ", " << cores << " cores, " << fmt("%.1f", memoryGb) << " GB" << (cpu.empty() ? "" : ", " + cpu) << "\n";
    o << "Qt " << qt << " (platform " << platform << "), FFmpeg " << ffmpeg << "\n";
    o << "GPU: " << gpu << "\n";
    o << "Hardware decoding: " << hwDecode << "\n";
    if (cancelled) o << "Stopped before the end.\n";
    o << "\nPlayback at " << width << " x " << height << ", " << fmt("%.3g", fps) << " frames a second (" << fmt("%.3g", seconds)
      << " s clips)\n";
    if (codecs.empty()) o << "  Not run.\n";
    for (const CodecRun& c : codecs) {
        o << "  " << c.label << " (" << c.encoder << "): ";
        if (!c.made) {
            o << c.why << "\n";
            continue;
        }
        if (c.frames <= 0) {
            o << (c.why.empty() ? "not timed" : c.why) << "\n";
            continue;
        }
        o << fmt("decoded %.1f fps (%s); drawn for the Program monitor %.1f fps: %s", c.decodeFps, c.decoder.c_str(), c.renderFps,
                 c.renderFps >= fps ? "real time" : "slower than real time");
        if (c.playedSeconds >= 0)
            o << fmt("; played in the Program monitor at %s: %d of %d frames shown in %.1f s", c.playedScale >= 1 ? "full size" : fmt("%g of full size", c.playedScale).c_str(),
                     c.playedShown, c.playedDue, c.playedSeconds);
        o << "\n";
    }
    o << "\nHDR output\n";
    o << "  This build " << (hdr.viewerBuilt ? "has" : "has no") << " HDR viewer" << (hdr.viewerBuilt ? "" : " (it needs Qt 6.7 or later)") << ".\n";
    if (hdr.tried) {
        o << "  The viewer shows: " << (hdr.shownAs.empty() ? "nothing" : hdr.shownAs) << "\n";
        if (hdr.showing)
            o << fmt("  Headroom %.2f (SDR white at %.0f nits), %d-bit surface%s%s\n", hdr.headroom, hdr.sdrWhiteNits, hdr.bufferBits,
                     hdr.transfer.empty() ? "" : ", described as ", hdr.transfer.c_str());
        else if (!hdr.why.empty())
            o << "  Why not: " << hdr.why << "\n";
    } else {
        o << "  The viewer was not asked here (the app's Help > Hardware Self-Test asks it).\n";
    }
    for (const auto& s : hdr.screens) o << "  Screen: " << s << "\n";
    o << "\nAudio round trip\n";
    if (!audio.tried) o << "  Not run.\n";
    else if (audio.device.empty() && audio.rate == 0) o << "  No device opened: " << audio.why << "\n";
    else {
        o << fmt("  %s \"%s\" at %d Hz, %d-frame buffer\n", audio.host.c_str(), audio.device.c_str(), audio.rate, audio.buffer);
        const double ms = audio.rate > 0 ? 1000.0 / audio.rate : 0;
        o << fmt("  Reported: input %d + output %d = %d frames (%.1f ms)\n", audio.inputLatency, audio.outputLatency, audio.reported(),
                 audio.reported() * ms);
        if (audio.measured >= 0)
            o << fmt("  Measured through the loopback: %d frames (%.1f ms), %d frames (%.1f ms) %s than reported\n", audio.measured,
                     audio.measured * ms, std::abs(audio.measured - audio.reported()), std::abs(audio.measured - audio.reported()) * ms,
                     audio.measured >= audio.reported() ? "more" : "fewer");
        else
            o << "  Not measured: " << (audio.why.empty() ? "no click was sent" : audio.why) << "\n";
        o << "  Dropouts while it ran: " << audio.dropouts;
        if (audio.load >= 0) o << fmt(", device load %.0f %%", audio.load * 100);
        o << "\n";
    }
    o << "\nControl surfaces\n";
    if (controls.empty()) o << "  None found.\n";
    for (const ControlRun& c : controls)
        o << "  " << c.kind << " " << c.name << ": " << (c.answering ? "answering" : "not answering") << (c.detail.empty() ? "" : " (" + c.detail + ")") << "\n";
    if (!notes.empty()) {
        o << "\nNotes\n";
        for (const auto& n : notes) o << "  " << n << "\n";
    }
    return o.str();
}

QJsonObject Report::json() const {
    QJsonObject j;
    j["version"] = QString::fromStdString(version);
    j["date"] = QString::fromStdString(date);
    j["os"] = QString::fromStdString(os);
    j["cpu"] = QString::fromStdString(cpu);
    j["cores"] = cores;
    j["memory_gb"] = std::round(memoryGb * 10) / 10;
    j["qt"] = QString::fromStdString(qt);
    j["ffmpeg"] = QString::fromStdString(ffmpeg);
    j["platform"] = QString::fromStdString(platform);
    j["gpu"] = QString::fromStdString(gpu);
    j["hardware_decoding"] = QString::fromStdString(hwDecode);
    j["cancelled"] = cancelled;
    QJsonObject play;
    play["width"] = width;
    play["height"] = height;
    play["fps"] = fps;
    play["seconds"] = seconds;
    QJsonArray cs;
    for (const CodecRun& c : codecs) {
        QJsonObject x;
        x["id"] = QString::fromStdString(c.id);
        x["label"] = QString::fromStdString(c.label);
        x["encoder"] = QString::fromStdString(c.encoder);
        x["made"] = c.made;
        if (!c.why.empty()) x["why"] = QString::fromStdString(c.why);
        if (c.made) {
            x["decoder"] = QString::fromStdString(c.decoder);
            x["frames"] = c.frames;
            x["decode_fps"] = std::round(c.decodeFps * 10) / 10;
            x["render_fps"] = std::round(c.renderFps * 10) / 10;
            x["real_time"] = c.frames > 0 && c.renderFps >= fps;
            if (c.playedSeconds >= 0) {
                QJsonObject p;
                p["seconds"] = std::round(c.playedSeconds * 100) / 100;
                p["shown"] = c.playedShown;
                p["due"] = c.playedDue;
                p["scale"] = c.playedScale;
                x["played"] = p;
            }
        }
        cs.append(x);
    }
    play["codecs"] = cs;
    j["playback"] = play;
    QJsonObject h;
    h["viewer_built"] = hdr.viewerBuilt;
    h["tried"] = hdr.tried;
    h["showing"] = hdr.showing;
    h["shown_as"] = QString::fromStdString(hdr.shownAs);
    h["why"] = QString::fromStdString(hdr.why);
    h["headroom"] = hdr.headroom;
    h["sdr_white_nits"] = hdr.sdrWhiteNits;
    h["buffer_bits"] = hdr.bufferBits;
    h["transfer"] = QString::fromStdString(hdr.transfer);
    h["platform"] = QString::fromStdString(hdr.platform);
    h["screens"] = strings(hdr.screens);
    j["hdr"] = h;
    QJsonObject a;
    a["tried"] = audio.tried;
    a["host"] = QString::fromStdString(audio.host);
    a["device"] = QString::fromStdString(audio.device);
    a["rate"] = audio.rate;
    a["buffer"] = audio.buffer;
    a["input_latency"] = audio.inputLatency;
    a["output_latency"] = audio.outputLatency;
    a["reported_round_trip"] = audio.reported();
    a["measured_round_trip"] = audio.measured;
    a["clicked"] = audio.clicked;
    a["why"] = QString::fromStdString(audio.why);
    a["dropouts"] = double(audio.dropouts);
    a["load"] = audio.load;
    j["audio"] = a;
    QJsonArray ctl;
    for (const ControlRun& c : controls)
        ctl.append(QJsonObject{{"kind", QString::fromStdString(c.kind)}, {"name", QString::fromStdString(c.name)}, {"answering", c.answering},
                               {"detail", QString::fromStdString(c.detail)}});
    j["controls"] = ctl;
    j["notes"] = strings(notes);
    return j;
}

std::string Report::file() const {
    return text() + "\n--- JSON ---\n" + QJsonDocument(json()).toJson(QJsonDocument::Indented).toStdString() + "--- JSON ---\n";
}

bool Report::write(const std::string& path, std::string* error) const {
    QFile f(QString::fromStdString(path));
    const std::string bytes = file();
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(bytes.data(), qint64(bytes.size())) != qint64(bytes.size())) {
        if (error) *error = "Could not write " + path + (f.errorString().isEmpty() ? "" : ": " + f.errorString().toStdString());
        return false;
    }
    f.close();
    return true;
}

QJsonObject readReportJson(const std::string& text) {
    const std::string mark = "--- JSON ---\n";
    const size_t a = text.find(mark);
    if (a == std::string::npos) return {};
    const size_t b = text.find(mark, a + mark.size());
    const std::string body = text.substr(a + mark.size(), b == std::string::npos ? std::string::npos : b - a - mark.size());
    return QJsonDocument::fromJson(QByteArray::fromStdString(body)).object();
}

// ---- The parts.

Report startReport(const Options& o) {
    Report r;
    r.version = MONTAGE_VERSION;
    r.date = QDateTime::currentDateTime().toString(Qt::ISODate).toStdString();
    r.os = (QSysInfo::prettyProductName() + " (" + QSysInfo::kernelType() + " " + QSysInfo::kernelVersion() + ", " +
            QSysInfo::currentCpuArchitecture() + ")")
               .toStdString();
    r.cpu = cpuName();
    r.cores = int(std::thread::hardware_concurrency());
    r.memoryGb = memoryGb();
    r.qt = qVersion();
    r.ffmpeg = av_version_info();
    r.platform = QGuiApplication::platformName().toStdString();
    r.width = o.width;
    r.height = o.height;
    r.fps = o.fps.toDouble();
    r.seconds = o.seconds;
    std::string why;
    const std::string device = gpu::deviceName();
    if (!device.empty()) r.gpu = device + (o.gpu ? " (the Program monitor draws on it)" : " (not used for these frames)");
    else if (!gpu::available(&why)) r.gpu = "none set up (" + why + ")";
    if (hwDecodeMode() == HwDecodeMode::Off) r.hwDecode = "off";
    else {
        std::string tried;
        for (const auto& d : hwDeviceCandidates()) tried += (tried.empty() ? "" : ", ") + d;
        r.hwDecode = tried.empty() ? "on, no devices on this platform" : "on (tried: " + tried + ")";
    }
    r.hdr.platform = r.platform;
    if (qobject_cast<QGuiApplication*>(QCoreApplication::instance()))
        for (QScreen* s : QGuiApplication::screens())
            r.hdr.screens.push_back(fmt("%s, %d x %d at %.0f Hz, %d-bit, scale %.2f", s->name().toUtf8().constData(),
                                        int(std::lround(s->size().width() * s->devicePixelRatio())),
                                        int(std::lround(s->size().height() * s->devicePixelRatio())), s->refreshRate(), s->depth(),
                                        s->devicePixelRatio()));
    return r;
}

Project clipProject(const CodecRun& c, const Options& o) {
    Project p = makeDefaultProject();
    Sequence* s = p.active();
    s->width = o.width;
    s->height = o.height;
    s->fps = o.fps;
    MediaItem m;
    m.id = p.newId();
    if (!c.path.empty() && probeMedia(c.path, m)) {
        p.media.push_back(m);
        edit::placeMedia(p, *s, m.id, 0, 0, -1, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false);
    }
    return p;
}

std::vector<CodecRun> makeClips(const Options& o, const std::string& folder, const Progress& progress, const std::atomic<bool>* cancel) {
    std::vector<const CodecSpec*> chosen;
    for (const CodecSpec& c : codecSpecs())
        if (o.codecs.empty() || std::find(o.codecs.begin(), o.codecs.end(), c.id) != o.codecs.end()) chosen.push_back(&c);
    // What every clip shows: colour bars under moving grain (each frame different, as footage is, so no codec has an
    // easy time of a still picture).
    Project src = makeDefaultProject();
    Sequence* seq = src.active();
    seq->width = o.width;
    seq->height = o.height;
    seq->fps = o.fps;
    const FrameTime frames = std::max<FrameTime>(2, FrameTime(std::lround(o.seconds * o.fps.toDouble())));
    Clip bars = makeGeneratorClip(src, "bars", frames);
    Effect grain = makeEffect(src, "noise");
    grain.params["amount"] = Param(6.0);
    bars.effects.push_back(grain);
    edit::overwrite(src, *seq, {TrackKind::Video, 0}, bars);
    std::vector<CodecRun> out;
    for (size_t i = 0; i < chosen.size(); ++i) {
        const CodecSpec& c = *chosen[i];
        CodecRun run;
        run.id = c.id;
        run.label = c.label;
        run.encoder = c.encoder;
        if (cancel && cancel->load()) {
            run.why = "stopped";
            out.push_back(run);
            continue;
        }
        if (!avcodec_find_encoder_by_name(c.encoder)) {
            run.why = std::string("not in this build (FFmpeg here has no ") + c.encoder + " encoder)";
            out.push_back(run);
            continue;
        }
        ExportSettings es;
        es.path = folder + "/selftest-" + c.id + "." + c.extension;
        es.videoCodec = c.encoder;
        es.audioCodec = "none";
        es.preset = c.preset;
        es.profile = c.profile;
        es.pixFmt = c.pixFmt;
        if (c.crf > 0) es.crf = c.crf;
        std::string err;
        const double base = double(i) / double(chosen.size()), part = 1.0 / double(chosen.size());
        if (progress) progress(std::string("Making the ") + c.label + " clip", base);
        const bool ok = exportSequence(
            src, *seq, es, [&](double f, FrameTime) { if (progress) progress(std::string("Making the ") + c.label + " clip", base + part * f); },
            cancel, &err);
        if (!ok) {
            run.why = cancel && cancel->load() ? "stopped" : "could not be made: " + err;
            QFile::remove(QString::fromStdString(es.path));
        } else {
            run.made = true;
            run.path = es.path;
        }
        out.push_back(run);
    }
    return out;
}

void timePlayback(CodecRun& c, const Options& o, const std::atomic<bool>* cancel) {
    if (!c.made || c.path.empty()) return;
    constexpr double kLongest = 10;  // seconds a pass is given at most (a slow computer's count is as good as a whole one)
    // Decoded alone, frame after frame, to the RGBA the monitor's renderer is given.
    {
        VideoDecoder d;
        std::string err;
        if (!d.open(c.path, &err)) {
            c.why = "could not be read: " + err;
            return;
        }
        const double fps = o.fps.toDouble();
        const int frames = std::max(2, int(std::lround(d.duration() * fps)));
        d.frameAt(0.0);  // (opened and its first frame decoded: not timed)
        c.decoder = d.hardware().empty() ? "software" : d.hardware();
        const auto t0 = Clock::now();
        int n = 0;
        for (int f = 1; f < frames && since(t0) < kLongest && !(cancel && cancel->load()); ++f, ++n)
            if (!d.frameAt(double(f) / fps + 1e-4)) break;
        const double sec = since(t0);
        c.decodeFps = n > 0 && sec > 0 ? n / sec : 0;
    }
    // Drawn as the Program monitor draws a Rec.709 sequence (its options, the frame shown as 8-bit RGBA), one after
    // another as its render thread draws them ahead of the playhead.
    MediaPool::instance().forget(c.path);
    const Project p = clipProject(c, o);
    const Sequence& s = *p.active();
    if (s.duration() <= 1) {
        c.why = "could not be placed in a sequence";
        return;
    }
    RenderOptions ro;
    ro.offlineProxies = true;
    ro.displaySpace = "rec709";
    ro.gpu = o.gpu;
    renderProgramFrameRgba8(p, s, 0, ro);  // (decoders opened: not timed)
    const auto t0 = Clock::now();
    int n = 0;
    for (FrameTime t = 1; t < s.duration() && since(t0) < kLongest && !(cancel && cancel->load()); ++t, ++n) renderProgramFrameRgba8(p, s, t, ro);
    const double sec = since(t0);
    c.frames = n;
    c.renderFps = n > 0 && sec > 0 ? n / sec : 0;
    MediaPool::instance().forget(c.path);
}

AudioRun measureAudio(const Options& o) {
    AudioRun a;
    a.tried = true;
    std::unique_ptr<audiodev::Engine> own;
    audiodev::Engine* e = o.engine;
    if (!e || !e->active()) {
        audiodev::DeviceSettings s = o.device;
        if (s.host == audiodev::Host::Qt) {
            // (the system's own sound: through the first host this build has for it, its default device)
            std::optional<audiodev::Host> pick;
            const auto hosts = audiodev::availableHosts();
            for (audiodev::Host h : {audiodev::Host::CoreAudio, audiodev::Host::Wasapi, audiodev::Host::Alsa, audiodev::Host::Jack})
                if (std::find(hosts.begin(), hosts.end(), h) != hosts.end()) {
                    pick = h;
                    break;
                }
            if (!pick) {
                a.why = "this build has no audio device host other than Qt Multimedia's, whose latencies cannot be read";
                return a;
            }
            s = audiodev::DeviceSettings{};
            s.host = *pick;
            s.inputs = 2;
        }
        own = std::make_unique<audiodev::Engine>();
        own->setSettings(s);
        e = own.get();
    }
    audiodev::EngineStatus st = e->status();
    a.host = audiodev::hostId(e->settings().host);
    if (!st.open) {
        a.why = st.error.empty() ? "the device did not open" : st.error;
        return a;
    }
    a.device = st.device;
    a.rate = st.rate;
    a.buffer = st.buffer;
    a.inputLatency = st.latency.input;
    a.outputLatency = st.latency.output;
    const int64_t before = std::max<int64_t>(0, e->dropouts());
    if (!o.click) a.why = "no click was sent (asked not to)";
    else if (o.loopOutput < 0 || o.loopInput < 0 || o.loopOutput >= st.outputs || o.loopInput >= st.inputs)
        a.why = fmt("the device has no output %d or no input %d to measure through", o.loopOutput + 1, o.loopInput + 1);
    else {
        a.clicked = true;
        std::string why;
        a.measured = e->measureLoopback(o.loopOutput, o.loopInput, o.clickSeconds, &why, false);
        if (a.measured < 0) a.why = why;
    }
    st = e->status();
    a.dropouts = std::max<int64_t>(0, e->dropouts() - before);
    a.load = st.load;
    return a;
}

std::vector<ControlRun> probeControls(const Options& o) {
    std::vector<ControlRun> out;
    // MIDI: each device's input and output asked whether it is a surface (Mackie Control and HUI both).
    const auto ins = o.midiInputs ? o.midiInputs() : midiInputs();
    const auto outs = o.midiOutputs ? o.midiOutputs() : midiOutputs();
    // (a port Montage has open, or the other port of its device, is left to what has it open to report)
    auto inUse = [&](const std::string& name) {
        for (const std::string& u : o.midiInUse)
            if (u == name || portBase(u) == portBase(name)) return true;
        return false;
    };
    std::vector<bool> outUsed(outs.size(), false);
    for (const MidiPortInfo& in : ins) {
        ControlRun r;
        r.kind = "MIDI";
        r.name = in.name;
        if (inUse(in.name)) continue;
        int match = -1;
        for (size_t k = 0; k < outs.size(); ++k)
            if (!outUsed[k] && (outs[k].name == in.name || portBase(outs[k].name) == portBase(in.name))) {
                match = int(k);
                break;
            }
        if (match < 0) {
            r.detail = "an input with no output of its own to ask through";
            out.push_back(r);
            continue;
        }
        outUsed[size_t(match)] = true;
        std::mutex m;
        std::condition_variable cv;
        bool mcu = false, hui = false;
        int heard = 0;
        std::string err;
        auto onMessage = [&](const MidiMessage& msg) {
            std::lock_guard lock(m);
            ++heard;
            int dev = 0, cmd = 0;
            if (mcu::surfaceSysex(msg, dev, cmd) && cmd == 0x01) mcu = true;
            if (hui::isPingReply(msg)) hui = true;
            cv.notify_all();
        };
        std::unique_ptr<MidiConnection> conn = o.openMidi ? o.openMidi(in.id, outs[size_t(match)].id, onMessage, &err)
                                                          : openMidi(in.id, outs[size_t(match)].id, onMessage, &err);
        if (!conn) {
            r.detail = "could not be opened" + (err.empty() ? std::string() : ": " + err);
            out.push_back(r);
            continue;
        }
        conn->send(mcu::deviceQuery());
        conn->send(hui::ping());
        {
            std::unique_lock lock(m);
            cv.wait_for(lock, std::chrono::milliseconds(o.answerMs), [&] { return mcu || hui; });
        }
        conn.reset();  // (closed before the flags are read: no message comes after this)
        r.answering = mcu || hui;
        r.detail = mcu && hui ? "Mackie Control and HUI" : mcu ? "Mackie Control" : hui ? "HUI"
                   : heard > 0 ? fmt("sent %d messages but answered neither Mackie Control nor HUI", heard)
                               : "silent: not a Mackie Control or HUI surface, or switched to another mode";
        out.push_back(r);
    }
    for (size_t k = 0; k < outs.size(); ++k)
        if (!outUsed[k] && !inUse(outs[k].name))
            out.push_back({"MIDI", outs[k].name, false, "an output with no input to answer on"});
    // Blackmagic keyboards: authenticated as Montage authenticates them.
    if (o.hid)
        for (const HidDeviceInfo& d : hidDevices(speed::kVendor)) {
            if (d.isKeyboardOrMouse()) continue;
            ControlRun r{"HID", d.name.empty() ? fmt("%04x:%04x", d.vendor, d.product) : d.name, false, {}};
            std::string err;
            auto dev = openHid(d.path, [](const uint8_t*, size_t) {}, {}, &err);
            if (!dev) r.detail = "could not be opened" + (err.empty() ? std::string() : ": " + err);
            else {
                const int seconds = speed::authenticate([&](const std::vector<uint8_t>& rep) { return dev->sendFeature(rep); },
                                                        [&](uint8_t id, std::vector<uint8_t>& rep) { return dev->getFeature(id, rep); }, &err);
                r.answering = seconds > 0;
                r.detail = seconds > 0 ? fmt("authenticated for %d s", seconds) : "did not authenticate" + (err.empty() ? std::string() : ": " + err);
            }
            out.push_back(r);
        }
    // Tangent Hub: its greeting (the panels it has) waited for, nothing said back.
    if (o.tangentPort > 0) {
        QTcpSocket sock;
        sock.connectToHost(QStringLiteral("127.0.0.1"), quint16(o.tangentPort));
        if (sock.waitForConnected(500)) {
            ControlRun r{"Tangent", "Tangent Hub", false, {}};
            tangent::Decoder dec;
            std::vector<tangent::HubMessage> got;
            const auto t0 = Clock::now();
            std::string err;
            while (since(t0) * 1000 < o.tangentMs && !r.answering) {
                if (!sock.waitForReadyRead(50)) continue;
                if (!dec.feed(sock.readAll().toStdString(), got, &err)) break;
                for (const auto& m : got)
                    if (m.command == tangent::InitiateComms) {
                        r.answering = true;
                        r.detail = fmt("protocol revision %u, %zu panels", m.protocolRev, m.panels.size());
                    }
            }
            if (!r.answering) r.detail = err.empty() ? "connected but sent no greeting" : "sent what is not its protocol: " + err;
            sock.abort();
            out.push_back(r);
        }
    }
    // Decks: only the ports named are asked (anything could be on a serial port); the others are listed.
    for (const std::string& port : SerialPort::available())
        if (std::find(o.decks.begin(), o.decks.end(), port) == o.decks.end()) out.push_back({"9-pin", port, false, "a serial port, not asked"});
    for (const std::string& port : o.decks) {
        ControlRun r{"9-pin", port, false, {}};
        ninepin::Deck deck;
        std::string err;
        if (!deck.open(port, &err)) r.detail = "could not be opened" + (err.empty() ? std::string() : ": " + err);
        else if (const auto type = deck.deviceType()) {
            r.answering = true;
            r.detail = fmt("device type %02X %02X", (*type)[0], (*type)[1]);
        } else
            r.detail = "no answer to the device type request" + (deck.lastError().empty() ? std::string() : ": " + deck.lastError());
        out.push_back(r);
    }
    return out;
}

Report run(const Options& o, const Progress& given, const std::atomic<bool>* cancel) {
    // The bar only goes forward: an export can report its passes one after another, each from its own start.
    double shown = 0;
    const Progress progress = given ? Progress([&](const std::string& s, double f) {
        shown = std::max(shown, std::clamp(f, 0.0, 1.0));
        given(s, shown);
    })
                                    : Progress();
    Report r = startReport(o);
    std::unique_ptr<QTemporaryDir> own;
    std::string folder = o.folder;
    if (o.playback) {
        if (folder.empty()) {
            own = std::make_unique<QTemporaryDir>(QDir::tempPath() + "/montage-selftest-XXXXXX");
            if (own->isValid()) folder = own->path().toStdString();
        }
        if (folder.empty()) r.notes.push_back("Playback not run: no folder could be made for the clips in " + QDir::tempPath().toStdString());
        else r.codecs = makeClips(o, folder, [&](const std::string& s, double f) { if (progress) progress(s, 0.6 * f); }, cancel);
        for (size_t i = 0; i < r.codecs.size() && !(cancel && cancel->load()); ++i) {
            if (progress) progress("Playing the " + r.codecs[i].label + " clip", 0.6 + 0.3 * double(i) / double(r.codecs.size()));
            timePlayback(r.codecs[i], o, cancel);
        }
    }
    if (o.audio && !(cancel && cancel->load())) {
        if (progress) progress("Measuring the audio round trip", 0.92);
        r.audio = measureAudio(o);
    }
    if (o.controls && !(cancel && cancel->load())) {
        if (progress) progress("Looking for control surfaces", 0.96);
        r.controls = probeControls(o);
    }
    r.cancelled = cancel && cancel->load();
    if (progress) progress("Done", 1);
    return r;
}

}  // namespace montage::selftest
