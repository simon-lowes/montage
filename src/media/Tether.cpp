// Montage — tethered stills capture through gphoto2 run as a separate program (see Tether.h).
#include "Tether.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <fstream>
#include <utility>

#include <QByteArray>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#ifndef _WIN32
#include <csignal>
#include <sys/types.h>
#endif

namespace montage {

namespace {

// ---- Exif -------------------------------------------------------------------------------------------------------

struct Tiff {
    const uint8_t* d;
    size_t n;
    bool little;
    uint32_t u16(size_t at) const {
        if (at + 2 > n) return 0;
        return little ? uint32_t(d[at] | d[at + 1] << 8) : uint32_t(d[at] << 8 | d[at + 1]);
    }
    uint32_t u32(size_t at) const {
        if (at + 4 > n) return 0;
        return little ? uint32_t(d[at]) | uint32_t(d[at + 1]) << 8 | uint32_t(d[at + 2]) << 16 | uint32_t(d[at + 3]) << 24
                      : uint32_t(d[at]) << 24 | uint32_t(d[at + 1]) << 16 | uint32_t(d[at + 2]) << 8 | uint32_t(d[at + 3]);
    }
};

struct ExifValues {
    std::string make, model, lens, taken;
    double exposure = 0, fnumber = 0, focal = 0;
    int iso = 0;
    uint32_t exifIfd = 0;
};

// One directory's entries of the tags wanted.
void readIfd(const Tiff& t, uint32_t at, ExifValues& v) {
    const uint32_t count = t.u16(at);
    if (count == 0 || count > 1000) return;
    for (uint32_t i = 0; i < count; ++i) {
        const size_t e = at + 2 + size_t(i) * 12;
        if (e + 12 > t.n) return;
        const uint32_t tag = t.u16(e), type = t.u16(e + 2), n = t.u32(e + 4);
        const size_t unit = type == 3 ? 2 : type == 4 || type == 9 ? 4 : type == 5 || type == 10 ? 8 : 1;
        const size_t bytes = unit * n;
        const size_t value = bytes <= 4 ? e + 8 : t.u32(e + 8);
        if (bytes > t.n || value + bytes > t.n) continue;
        auto text = [&] {
            std::string s(reinterpret_cast<const char*>(t.d + value), bytes);
            s = s.substr(0, s.find('\0'));
            while (!s.empty() && s.back() == ' ') s.pop_back();
            return s;
        };
        auto rational = [&] {
            const uint32_t num = t.u32(value), den = t.u32(value + 4);
            return den ? double(num) / double(den) : 0.0;
        };
        auto number = [&] { return type == 3 ? t.u16(value) : t.u32(value); };
        switch (tag) {
        case 0x010F: v.make = text(); break;
        case 0x0110: v.model = text(); break;
        case 0x8769: v.exifIfd = number(); break;
        case 0x829A: v.exposure = rational(); break;
        case 0x829D: v.fnumber = rational(); break;
        case 0x8827: v.iso = int(number()); break;
        case 0x9003: v.taken = text(); break;
        case 0x920A: v.focal = rational(); break;
        case 0xA434: v.lens = text(); break;
        default: break;
        }
    }
}

bool readTiff(const uint8_t* d, size_t n, ExifValues& v) {
    if (n < 8) return false;
    Tiff t{d, n, d[0] == 'I'};
    if (!((d[0] == 'I' && d[1] == 'I') || (d[0] == 'M' && d[1] == 'M')) || t.u16(2) != 42) return false;
    readIfd(t, t.u32(4), v);
    if (v.exifIfd) readIfd(t, v.exifIfd, v);
    return true;
}

// A number to a tenth, without a trailing ".0".
std::string tenths(double x) {
    const long r = std::lround(x * 10);
    std::string s = std::to_string(r / 10);
    if (r % 10) s += "." + std::to_string(r % 10);
    return s;
}

// gphoto2's reason in an error line ("*** Error (-52: 'Could not find...') ***"), else the line.
std::string reason(const std::string& line) {
    const size_t a = line.find('\''), b = line.rfind('\'');
    if (a != std::string::npos && b > a + 1) return line.substr(a + 1, b - a - 1);
    std::string s = line;
    for (const char* cut : {"***", "Error:", "Error"})
        for (size_t p; (p = s.find(cut)) != std::string::npos;) s.erase(p, std::strlen(cut));
    while (!s.empty() && (s.front() == ' ' || s.front() == '.')) s.erase(s.begin());
    while (!s.empty() && (s.back() == ' ' || s.back() == '.')) s.pop_back();
    return s;
}

// The camera gone (unplugged, switched off, claimed by something else), as gphoto2 says it.
bool cameraGone(const std::string& text) {
    for (const char* sign : {"-52:", "-53:", "-7:", "-105:", "-60:", "I/O problem", "Could not find the requested device",
                             "Could not claim", "No camera found", "Unknown model", "Could not detect any camera"})
        if (text.find(sign) != std::string::npos) return true;
    return false;
}

void interrupt(QProcess& proc) {
    if (proc.state() == QProcess::NotRunning) return;
#ifndef _WIN32
    const qint64 pid = proc.processId();
    if (pid > 0) ::kill(static_cast<pid_t>(pid), SIGINT);  // (as Ctrl-C: gphoto2 lets the camera go)
#else
    proc.terminate();
#endif
    if (!proc.waitForFinished(3000)) {
        proc.kill();
        proc.waitForFinished(3000);
    }
}

// Output split into lines as it comes.
struct Lines {
    std::string partial;
    template <class F> void feed(const QByteArray& b, F&& line) {
        partial.append(b.constData(), size_t(b.size()));
        for (size_t p; (p = partial.find_first_of("\r\n")) != std::string::npos;) {
            const std::string l = partial.substr(0, p);
            partial.erase(0, p + 1);
            if (!l.empty()) line(l);
        }
    }
    template <class F> void finish(F&& line) {
        if (!partial.empty()) line(partial);
        partial.clear();
    }
};

}  // namespace

std::map<std::string, std::string> readStillMetadata(const std::string& path, std::string* created) {
    std::map<std::string, std::string> out;
    if (created) created->clear();
    std::ifstream in(path, std::ios::binary);
    if (!in) return out;
    std::vector<uint8_t> head(size_t(8) << 20);
    in.read(reinterpret_cast<char*>(head.data()), std::streamsize(head.size()));
    head.resize(size_t(in.gcount()));
    ExifValues v;
    bool found = false;
    if (head.size() > 4 && head[0] == 0xFF && head[1] == 0xD8) {
        // A JPEG: its APP1 Exif segment.
        for (size_t at = 2; at + 4 <= head.size() && head[at] == 0xFF;) {
            const uint8_t marker = head[at + 1];
            if (marker == 0xDA || marker == 0xD9) break;
            const size_t len = size_t(head[at + 2]) << 8 | head[at + 3];
            if (len < 2 || at + 2 + len > head.size()) break;
            if (marker == 0xE1 && len >= 8 && std::memcmp(&head[at + 4], "Exif\0\0", 6) == 0) {
                found = readTiff(&head[at + 10], len - 8, v);
                break;
            }
            at += 2 + len;
        }
    } else {
        found = readTiff(head.data(), head.size(), v);
    }
    if (!found) return out;
    std::string camera = v.model;
    if (!v.make.empty() && (camera.empty() || QString::fromStdString(camera).indexOf(QString::fromStdString(v.make).section(' ', 0, 0), 0,
                                                                                     Qt::CaseInsensitive) != 0))
        camera = v.make + (camera.empty() ? "" : " " + camera);
    if (!camera.empty()) out["camera"] = camera;
    if (!v.lens.empty()) out["lens"] = v.lens;
    if (v.iso > 0) out["iso"] = std::to_string(v.iso);
    if (v.exposure > 0) {
        // (a fraction of a second as cameras show it, 1/N, where it is one: 0.8 s is "0.8 s", not "1/1")
        const long n = std::lround(1 / v.exposure);
        out["shutter"] = n >= 2 && std::fabs(1.0 / double(n) - v.exposure) <= 0.02 * v.exposure ? "1/" + std::to_string(n) : tenths(v.exposure) + " s";
    }
    if (v.fnumber > 0) out["aperture"] = "f/" + tenths(v.fnumber);
    if (v.focal > 0) out["focal_length"] = tenths(v.focal) + " mm";
    // "2026:12:13 10:04:05" as ISO 8601.
    if (created && v.taken.size() >= 19 && v.taken[4] == ':' && v.taken[7] == ':') {
        std::string s = v.taken.substr(0, 19);
        s[4] = s[7] = '-';
        s[10] = 'T';
        *created = s;
    }
    return out;
}

std::vector<TetherCamera> detectTetherCameras(const std::string& program, std::string* error) {
    std::vector<TetherCamera> cameras;
    QProcess proc;
    proc.setProcessChannelMode(QProcess::MergedChannels);
    proc.start(QString::fromStdString(program), {QStringLiteral("--auto-detect")}, QIODevice::ReadOnly);
    if (!proc.waitForStarted(10000)) {
        if (error) *error = "gphoto2 could not be started (" + program + "); is it installed?";
        return cameras;
    }
    if (!proc.waitForFinished(20000)) {
        proc.kill();
        proc.waitForFinished(3000);
        if (error) *error = "gphoto2 took too long to look for cameras";
        return cameras;
    }
    bool table = false;
    for (const QString& line : QString::fromUtf8(proc.readAll()).split('\n')) {
        const QString l = line.trimmed();
        if (l.startsWith(QStringLiteral("---"))) {
            table = true;
            continue;
        }
        if (!table || l.isEmpty()) continue;
        const int space = l.lastIndexOf(QRegularExpression(QStringLiteral("\\s")));
        if (space < 0) continue;
        cameras.push_back({l.left(space).trimmed().toStdString(), l.mid(space + 1).toStdString()});
    }
    if (error) error->clear();
    return cameras;
}

TetherSession::TetherSession() = default;

TetherSession::~TetherSession() { stop(); }

bool TetherSession::start(const TetherSettings& settings, std::string* error) {
    if (running_) {
        if (error) *error = "A tethered session is already running";
        return false;
    }
    if (thread_.joinable()) thread_.join();
    if (settings.folder.empty() || !QDir().mkpath(QString::fromStdString(settings.folder))) {
        if (error) *error = "The folder for the shots cannot be made: " + settings.folder;
        return false;
    }
    settings_ = settings;
    stop_ = false;
    pending_ = 0;
    shots_ = 0;
    liveView_ = settings.liveView;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        error_.clear();
        log_.clear();
        live_ = QImage();
    }
    running_ = true;
    thread_ = std::thread([this] { run(); });
    return true;
}

void TetherSession::capture() {
    if (running_) ++pending_;
}

void TetherSession::setLiveView(bool on) { liveView_ = on; }

void TetherSession::stop() {
    stop_ = true;
    if (!thread_.joinable()) return;
    if (std::this_thread::get_id() == thread_.get_id()) return;  // (from a callback: it ends by itself)
    thread_.join();
}

QImage TetherSession::liveFrame() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return live_;
}

std::string TetherSession::lastError() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return error_;
}

std::vector<std::string> TetherSession::log() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return log_;
}

void TetherSession::addLine(const std::string& line) {
    std::lock_guard<std::mutex> lock(mutex_);
    log_.push_back(line);
    if (log_.size() > 200) log_.erase(log_.begin());
}

void TetherSession::shotSaved(const std::string& saved, QTemporaryDir& stagingDir, bool asked) {
    // gphoto2 saves into a folder of its own for each run (`staging`), where a camera that names every shot alike (one
    // capturing to its memory names each "capt0000" again in each run) cannot overwrite an earlier shot; the shot is
    // then moved into the shots' folder under a name of its own there (its name, else "-2", "-3"... added).
    const QString staging = stagingDir.path();
    QString p = QString::fromStdString(saved);
    if (QFileInfo(p).isRelative()) p = QDir(staging).filePath(p);
    if (QDir::cleanPath(QFileInfo(p).absolutePath()) == QDir::cleanPath(QFileInfo(staging).absoluteFilePath())) {
        const QDir into(QString::fromStdString(settings_.folder));
        const QFileInfo file(p);
        const QString base = file.completeBaseName(), ext = file.suffix();
        QString name = file.fileName();
        for (int n = 2; QFileInfo::exists(into.filePath(name)); ++n)
            name = base + QStringLiteral("-%1").arg(n) + (ext.isEmpty() ? QString() : "." + ext);
        if (QFile::rename(p, into.filePath(name))) p = into.filePath(name);
        else stagingDir.setAutoRemove(false);  // (kept where it is rather than lost with the folder)
    }
    TetherShot shot;
    shot.path = QDir::cleanPath(p).toStdString();
    shot.number = ++shots_;
    shot.asked = asked;
    shot.metadata = readStillMetadata(shot.path, &shot.created);
    if (onShot) onShot(shot);
}

void TetherSession::run() {
    std::string ended;
    while (!stop_) {
        if (pending_ > 0) {
            --pending_;
            if (!runCapture()) {
                ended = lastError();
                break;
            }
            continue;
        }
        ended = runWatch(liveView_);
        if (!ended.empty()) break;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!ended.empty()) error_ = ended;
        live_ = QImage();
    }
    running_ = false;
    if (onEnded) onEnded(ended);
}

static QStringList portArguments(const TetherSettings& s) {
    QStringList args;
    if (!s.port.empty()) args << QStringLiteral("--port") << QString::fromStdString(s.port);
    return args;
}

// One shot asked for: false when the camera has gone (the session then ends).
bool TetherSession::runCapture() {
    QTemporaryDir staging(QDir(QString::fromStdString(settings_.folder)).filePath(QStringLiteral(".montage-incoming-XXXXXX")));
    if (!staging.isValid()) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_ = "The shot failed: " + settings_.folder + " cannot be written to";
        return true;
    }
    QProcess proc;
    proc.setWorkingDirectory(staging.path());
    proc.setProcessChannelMode(QProcess::MergedChannels);
    // (--keep: the camera keeps its own copy of each shot, as a card's copy is the photographer's backup)
    proc.start(QString::fromStdString(settings_.program),
               portArguments(settings_) << QStringLiteral("--capture-image-and-download") << QStringLiteral("--keep") << QStringLiteral("--filename")
                                        << QString::fromStdString(settings_.pattern) << QStringLiteral("--force-overwrite"),
               QIODevice::ReadOnly);
    if (!proc.waitForStarted(10000)) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_ = "gphoto2 could not be started (" + settings_.program + "); is it installed?";
        return false;
    }
    std::vector<std::string> saved;
    std::string failure;
    Lines lines;
    auto line = [&](const std::string& l) {
        addLine(l);
        if (l.rfind("Saving file as ", 0) == 0) saved.push_back(l.substr(15));
        else if (l.find("*** Error") != std::string::npos) failure = l;
    };
    QElapsedTimer clock;
    clock.start();
    while (proc.state() != QProcess::NotRunning) {
        proc.waitForFinished(50);
        lines.feed(proc.readAll(), line);
        if (stop_ || clock.elapsed() > 60000) {
            interrupt(proc);
            if (!stop_) failure = "The camera took too long to take the shot";
            break;
        }
    }
    lines.feed(proc.readAll(), line);
    lines.finish(line);
    for (const std::string& s : saved) shotSaved(s, staging, true);
    const bool failed = proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0 || saved.empty();
    if (!failed || stop_) return true;
    const std::string why = failure.empty() ? "gphoto2 failed (exit code " + std::to_string(proc.exitCode()) + ")" : reason(failure);
    std::lock_guard<std::mutex> lock(mutex_);
    if (cameraGone(failure)) {
        error_ = "The camera was lost: " + why;
        return false;
    }
    error_ = "The shot failed: " + why;
    return true;
}

// The camera tethered (or its live view read) until something else is wanted; "" then, else why the session ends.
std::string TetherSession::runWatch(bool live) {
    QTemporaryDir staging(QDir(QString::fromStdString(settings_.folder)).filePath(QStringLiteral(".montage-incoming-XXXXXX")));
    if (!staging.isValid()) return settings_.folder + " cannot be written to";
    QProcess proc;
    proc.setWorkingDirectory(staging.path());
    QStringList args = portArguments(settings_);
    if (live) args << QStringLiteral("--capture-movie") << QStringLiteral("--stdout");
    else
        args << QStringLiteral("--capture-tethered") << QStringLiteral("--keep") << QStringLiteral("--filename")
             << QString::fromStdString(settings_.pattern) << QStringLiteral("--force-overwrite");
    proc.start(QString::fromStdString(settings_.program), args, QIODevice::ReadOnly);
    if (!proc.waitForStarted(10000)) return "gphoto2 could not be started (" + settings_.program + "); is it installed?";
    std::string failure;
    Lines out, err;
    QByteArray frames;
    // gphoto2 says where it saves a shot before the shot is there under that name (it writes a file of its own and
    // renames it after): each is taken once it is there, or once gphoto2 has gone on to the next or ended.
    std::deque<std::pair<std::string, QElapsedTimer>> saving;
    auto takeSaved = [&](bool all) {
        while (!saving.empty()) {
            QString p = QString::fromStdString(saving.front().first);
            if (QFileInfo(p).isRelative()) p = QDir(staging.path()).filePath(p);
            if (!all && !QFileInfo::exists(p) && saving.front().second.elapsed() < 30000) break;
            const std::string saved = saving.front().first;
            saving.pop_front();
            shotSaved(saved, staging, false);
        }
    };
    auto outLine = [&](const std::string& l) {
        addLine(l);
        if (l.rfind("Saving file as ", 0) == 0) {
            takeSaved(true);  // (the one before is renamed by now)
            saving.emplace_back(l.substr(15), QElapsedTimer());
            saving.back().second.start();
        } else if (l.find("*** Error") != std::string::npos) {
            failure = l;
        }
    };
    auto errLine = [&](const std::string& l) {
        addLine(l);
        if (l.find("*** Error") != std::string::npos || cameraGone(l)) failure = l;
    };
    // The live picture: a run of JPEGs, each from its start (FF D8) to an end (FF D9) that decodes.
    auto feedFrames = [&](const QByteArray& b) {
        frames += b;
        QImage latest;
        for (;;) {
            const int soi = frames.indexOf(QByteArray("\xFF\xD8\xFF", 3));
            if (soi < 0) {
                frames.clear();
                break;
            }
            if (soi > 0) frames.remove(0, soi);
            int eoi = 2;
            QImage img;
            while ((eoi = frames.indexOf(QByteArray("\xFF\xD9", 2), eoi)) >= 0) {
                img = QImage::fromData(reinterpret_cast<const uchar*>(frames.constData()), eoi + 2, "JPEG");
                if (!img.isNull()) break;
                eoi += 2;
            }
            if (eoi < 0) break;
            latest = img;
            frames.remove(0, eoi + 2);
        }
        if (frames.size() > (32 << 20)) frames.clear();
        if (!latest.isNull()) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                live_ = latest;
            }
            if (onLiveFrame) onLiveFrame();
        }
    };
    bool interrupted = false;
    while (proc.state() != QProcess::NotRunning) {
        proc.waitForFinished(30);
        if (live) feedFrames(proc.readAllStandardOutput());
        else out.feed(proc.readAllStandardOutput(), outLine);
        err.feed(proc.readAllStandardError(), errLine);
        takeSaved(false);
        if (stop_ || pending_ > 0 || liveView_ != live) {
            interrupt(proc);
            interrupted = true;
            break;
        }
    }
    if (live) feedFrames(proc.readAllStandardOutput());
    else out.feed(proc.readAllStandardOutput(), outLine);
    err.feed(proc.readAllStandardError(), errLine);
    out.finish(outLine);
    err.finish(errLine);
    takeSaved(true);  // (gphoto2 has ended: its last rename done)
    if (live) {
        std::lock_guard<std::mutex> lock(mutex_);
        live_ = QImage();
    }
    if (interrupted) return {};
    // gphoto2 stopped by itself: the camera gone, or (live view) a camera without one.
    const std::string why = failure.empty() ? "gphoto2 stopped (exit code " + std::to_string(proc.exitCode()) + ")" : reason(failure);
    if (live && !cameraGone(failure)) {
        liveView_ = false;
        std::lock_guard<std::mutex> lock(mutex_);
        error_ = "The camera gives no live view: " + why;
        live_ = QImage();
        return {};
    }
    return "The camera was lost: " + why;
}

}  // namespace montage
