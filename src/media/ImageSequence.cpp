#include "media/ImageSequence.h"
#include "media/Psd.h"
#include "core/Interpretation.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <cmath>
#include <cstdio>
#include <set>

extern "C" {
#include <libavformat/avformat.h>
}

namespace montage {

namespace {

constexpr char kMark = '\x1e';  // never in a file name

// The file name split round its last number: prefix, digits, extension (with its dot).
bool splitNumbered(const QString& name, QString& prefix, QString& digits, QString& ext) {
    static const QRegularExpression re(QStringLiteral("^(.*?)(\\d+)(\\.[A-Za-z0-9]+)$"));
    const auto m = re.match(name);
    if (!m.hasMatch()) return false;
    prefix = m.captured(1);
    digits = m.captured(2);
    ext = m.captured(3);
    return true;
}

}  // namespace

bool isImageSequencePath(const std::string& path) { return path.find(kMark) != std::string::npos; }

bool parseImageSequencePath(const std::string& path, ImageSequence& out) {
    const size_t mark = path.find(kMark);
    if (mark == std::string::npos) return false;
    int num = 0, den = 0, first = 0;
    if (std::sscanf(path.c_str() + mark + 1, "%d,%d:%d", &num, &den, &first) != 3 || num <= 0 || den <= 0) return false;
    out.pattern = ffmpegFramePattern(path.substr(0, mark));
    out.fps = Rational{num, den};
    out.first = first;
    out.last = first;
    const size_t dash = path.find('-', mark);
    if (dash != std::string::npos) out.last = std::max(first, std::atoi(path.c_str() + dash + 1));
    return true;
}

std::string imageSequencePath(const ImageSequence& s) {
    return s.pattern + kMark + std::to_string(s.fps.num) + ',' + std::to_string(s.fps.den) + ':' + std::to_string(s.first) + '-' +
           std::to_string(s.last);
}

bool findFrameNumberSpec(const std::string& name, size_t& at, size_t& length) {
    for (size_t i = 0; i < name.size(); ++i) {
        if (name[i] != '%') continue;
        if (i + 1 < name.size() && name[i + 1] == '%') {  // (a % of the name itself)
            ++i;
            continue;
        }
        size_t j = i + 1;
        while (j < name.size() && name[j] >= '0' && name[j] <= '9') ++j;
        if (j < name.size() && name[j] == 'd') {
            at = i, length = j + 1 - i;
            return true;
        }
        return false;  // (a pattern FFmpeg refuses)
    }
    return false;
}

std::string ffmpegFramePattern(const std::string& pattern) {
    // Already FFmpeg's: every % is a written %% or the one number.
    int numbers = 0;
    bool valid = true;
    for (size_t i = 0; i < pattern.size() && valid; ++i) {
        if (pattern[i] != '%') continue;
        if (i + 1 < pattern.size() && pattern[i + 1] == '%') {
            ++i;
            continue;
        }
        size_t j = i + 1;
        while (j < pattern.size() && pattern[j] >= '0' && pattern[j] <= '9') ++j;
        if (j < pattern.size() && pattern[j] == 'd') {
            ++numbers;
            i = j;
        } else {
            valid = false;
        }
    }
    if (valid && numbers == 1) return pattern;
    // As earlier versions wrote it, read as printf read it: a written %% one %, a %d or %0Nd a number, any other %
    // itself. The number is the last one in the file name (where sequences found on disk put it); every other % is
    // the names' own.
    const size_t slash = pattern.find_last_of("/\\");
    const size_t nameStart = slash == std::string::npos ? 0 : slash + 1;
    size_t numberAt = std::string::npos, numberEnd = 0;
    for (size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] != '%') continue;
        if (i + 1 < pattern.size() && pattern[i + 1] == '%') {
            ++i;
            continue;
        }
        size_t j = i + 1;
        while (j < pattern.size() && pattern[j] >= '0' && pattern[j] <= '9') ++j;
        if (j < pattern.size() && pattern[j] == 'd') {
            if (i >= nameStart) numberAt = i, numberEnd = j + 1;
            i = j;
        }
    }
    if (numberAt == std::string::npos) return pattern;  // (no number: names no frame, as it did)
    std::string out;
    out.reserve(pattern.size() + 8);
    for (size_t i = 0; i < pattern.size(); ++i) {
        if (i == numberAt) {
            out += pattern.substr(numberAt, numberEnd - numberAt);
            i = numberEnd - 1;
        } else if (pattern[i] == '%' && i + 1 < pattern.size() && pattern[i + 1] == '%') {
            out += "%%";
            ++i;
        } else {
            out += pattern[i];
            if (pattern[i] == '%') out += '%';
        }
    }
    return out;
}

std::string escapeFramePattern(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        out += c;
        if (c == '%') out += '%';
    }
    return out;
}

std::string unescapeFramePattern(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        out += text[i];
        if (text[i] == '%' && i + 1 < text.size() && text[i + 1] == '%') ++i;
    }
    return out;
}

std::string numberedFramePattern(const std::string& path, bool& numbered) {
    numbered = false;
    const size_t slash = path.find_last_of("/\\");
    const size_t start = slash == std::string::npos ? 0 : slash + 1;
    const std::string name = path.substr(start);
    std::string out;
    for (size_t i = 0; i < name.size(); ++i) {
        if (name[i] != '%') {
            out += name[i];
            continue;
        }
        if (i + 1 < name.size() && name[i + 1] == '%') {  // (a % written as a pattern writes it)
            out += "%%";
            ++i;
            continue;
        }
        size_t j = i + 1;
        while (j < name.size() && name[j] >= '0' && name[j] <= '9') ++j;
        if (!numbered && j < name.size() && name[j] == 'd') {
            out += name.substr(i, j + 1 - i);
            numbered = true;
            i = j;
            continue;
        }
        out += "%%";  // (the name's own)
    }
    if (!numbered) return path;
    // (the folder as a pattern: as it is when each % is written %%, else its every % its own; a folder whose name as
    // written is there, and not as a pattern, is its name, a %% in it two of its own)
    const std::string dir = path.substr(0, start);
    bool lone = false, any = false;
    for (size_t i = 0; i < dir.size(); ++i)
        if (dir[i] == '%') {
            any = true;
            if (i + 1 < dir.size() && dir[i + 1] == '%') ++i;
            else lone = true;
        }
    if (any && !lone && QFileInfo(QString::fromStdString(dir)).isDir() && !QFileInfo(QString::fromStdString(unescapeFramePattern(dir))).isDir())
        lone = true;
    return (lone ? escapeFramePattern(dir) : dir) + out;
}

std::string exportFramePattern(const std::string& path) {
    bool numbered = false;
    const std::string pattern = numberedFramePattern(path, numbered);
    if (numbered) return pattern;
    const size_t slash = path.find_last_of("/\\"), dot = path.find_last_of('.');
    const size_t at = dot != std::string::npos && (slash == std::string::npos || dot > slash) ? dot : path.size();
    return escapeFramePattern(path.substr(0, at)) + "_%06d" + escapeFramePattern(path.substr(at));
}

std::string imageSequenceFrame(const ImageSequence& s, int n) {
    // Read as FFmpeg reads the pattern (never as a printf format: a name may hold any text): %% a % of the name, one
    // %d or %0Nd the number. A pattern FFmpeg refuses names no frame, and is given back as it is.
    char buf[4096];
    if (av_get_frame_filename2(buf, sizeof buf, s.pattern.c_str(), n, 0) < 0) return s.pattern;
    return buf;
}

std::string imageSequenceName(const ImageSequence& s) {
    const std::string file = QFileInfo(QString::fromStdString(s.pattern)).fileName().toStdString();
    size_t at = 0, length = 0;
    if (!findFrameNumberSpec(file, at, length)) return unescapeFramePattern(file);
    ImageSequence one;
    one.pattern = file.substr(at, length);
    return unescapeFramePattern(file.substr(0, at)) + "[" + imageSequenceFrame(one, s.first) + "-" + imageSequenceFrame(one, s.last) + "]" +
           unescapeFramePattern(file.substr(at + length));
}

std::string mediaFileOnDisk(const std::string& decorated) {
    const std::string path = uninterpretedPath(decorated);  // how it is read does not change where it is
    ImageSequence s;
    if (parseImageSequencePath(path, s)) return imageSequenceFrame(s, s.first);
    std::string file;
    int layer = 0;
    return parsePsdLayerPath(path, file, layer) ? file : path;
}

std::string hashedFrameName(const std::string& pattern) {
    const std::string file = QFileInfo(QString::fromStdString(pattern)).fileName().toStdString();
    size_t at = 0, length = 0;
    if (!findFrameNumberSpec(file, at, length)) return unescapeFramePattern(file);
    // (the width as written, at most 18 digits' worth: a name "%2000000000d" asks for no 2 GB of '#')
    int width = 0;
    for (size_t i = at + 1; i + 1 < at + length; ++i) width = std::min(18, width * 10 + (file[i] - '0'));
    return unescapeFramePattern(file.substr(0, at)) + std::string(size_t(std::max(1, width)), '#') + unescapeFramePattern(file.substr(at + length));
}

std::string mediaFileName(const std::string& path) {
    ImageSequence s;
    if (parseImageSequencePath(uninterpretedPath(path), s)) return hashedFrameName(s.pattern);
    return QFileInfo(QString::fromStdString(mediaFileOnDisk(path))).fileName().toStdString();
}

bool detectImageSequence(const std::string& file, ImageSequence& out) {
    const QFileInfo fi(QString::fromStdString(file));
    QString prefix, digits, ext;
    if (!fi.exists() || !splitNumbered(fi.fileName(), prefix, digits, ext)) return false;
    const bool padded = digits.size() > 1 && digits.startsWith(QLatin1Char('0'));
    const int width = int(digits.size());
    // The other files written the same way.
    std::set<int> numbers;
    for (const QString& other : QDir(fi.absolutePath()).entryList(QDir::Files)) {
        QString p, d, e;
        if (!splitNumbered(other, p, d, e) || p != prefix || e.compare(ext, Qt::CaseInsensitive) != 0) continue;
        if (padded ? d.size() < width || (d.size() > width && d.startsWith(QLatin1Char('0'))) : (d.size() > 1 && d.startsWith(QLatin1Char('0'))))
            continue;
        numbers.insert(d.toInt());
    }
    const int n = digits.toInt();
    int first = n, last = n;
    while (numbers.count(first - 1)) --first;
    while (numbers.count(last + 1)) ++last;
    if (last == first) return false;
    // (the folder's and the name's own % written %%, as the pattern's number is not)
    out.pattern = escapeFramePattern(QDir(fi.absolutePath()).filePath(prefix).toStdString()) +
                  (padded ? "%0" + std::to_string(width) + "d" : std::string("%d")) + escapeFramePattern(ext.toStdString());
    out.first = first;
    out.last = last;
    return true;
}

namespace edit {

Result setImageSequenceRate(Project& p, Id media, Rational fps) {
    MediaItem* m = p.findMedia(media);
    ImageSequence seq;
    if (!m || !parseImageSequencePath(m->path, seq)) return Result::fail("Only image sequences take a frame rate");
    if (!fps.valid() || fps.toDouble() <= 0 || fps.toDouble() > 1000) return Result::fail("Not a frame rate");
    if (seq.fps == fps) return Result::fail("");
    const double ratio = seq.fps.toDouble() / fps.toDouble();  // media seconds now per media second before
    seq.fps = fps;
    m->path = interpretedPath(imageSequencePath(seq), interpretationOf(*m));  // keeping how it is read otherwise
    m->fps = fps;
    m->duration = seq.frames() / fps.toDouble();
    for (Sequence& s : p.sequences)
        for (TrackRef r : allTracks(s))
            for (Clip& c : trackAt(s, r)->clips) {
                if (c.mediaId != media) continue;
                c.sourceIn *= ratio;  // the same frame
                const double available = m->duration * s.fpsValue() - c.sourceIn;
                if (c.sourceExtent() > available) c.duration = std::max<FrameTime>(1, FrameTime(std::floor(available / c.speed)));
            }
    for (MediaItem& sub : p.media)
        if (sub.subclipOf == media) sub.subclipIn *= ratio, sub.subclipOut *= ratio;
    return {};
}

}  // namespace edit

Rational rateFor(double fps) {
    if (std::fabs(fps - std::round(fps)) < 1e-6) return Rational{int(std::lround(fps)), 1};
    if (const double ntsc = fps * 1001 / 1000; std::fabs(ntsc - std::round(ntsc)) < 0.002) return Rational{int(std::lround(ntsc)) * 1000, 1001};
    return Rational{int(std::lround(fps * 1000)), 1000};
}

bool cinemaDng(const std::string& file, double* fps) {
    if (fps) *fps = 0;
    QFile f(QString::fromStdString(file));
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray head = f.read(8);
    if (head.size() < 8 || !(head.startsWith("II*") || head.startsWith("MM\0*"))) return false;
    const bool le = head[0] == 'I';
    auto num = [&](const QByteArray& b, int at, int n) {
        uint32_t v = 0;
        for (int i = 0; i < n; ++i) v |= uint32_t(uint8_t(b[at + i])) << (8 * (le ? i : n - 1 - i));
        return v;
    };
    if (!f.seek(num(head, 4, 4))) return false;
    const QByteArray countBytes = f.read(2);
    if (countBytes.size() < 2) return false;
    const int count = int(num(countBytes, 0, 2));
    const QByteArray entries = f.read(qint64(count) * 12);
    if (entries.size() < count * 12) return false;
    bool found = false;
    for (int e = 0; e < count; ++e) {
        const uint32_t tag = num(entries, e * 12, 2);
        if (tag == 51043) found = true;  // TimeCodes
        if (tag == 51044) {              // FrameRate (SRATIONAL)
            found = true;
            if (fps && f.seek(num(entries, e * 12 + 8, 4))) {
                const QByteArray r = f.read(8);
                if (r.size() == 8) {
                    const double n = double(int32_t(num(r, 0, 4))), d = double(int32_t(num(r, 4, 4)));
                    if (d > 0 && n > 0) *fps = n / d;
                }
            }
        }
    }
    return found;
}

bool isFrameFormat(const std::string& file) {
    static const QStringList exts = {"exr", "dpx", "png", "tif", "tiff", "tga", "bmp", "cin", "sgi", "jxl"};
    const QString ext = QFileInfo(QString::fromStdString(file)).suffix().toLower();
    // A numbered run of DNG files is a CinemaDNG clip only when its frames say so (DNG photos are numbered too).
    return exts.contains(ext) || (ext == "dng" && cinemaDng(file));
}

}  // namespace montage
