// Montage — time labels as SMPTE ST 2120-1 TLX and ST 2134 DMS-TLC items (see TimeLabels.h).
#include "render/TimeLabels.h"

#include <algorithm>
#include <cmath>
#include <map>

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QDir>

#include "core/History.h"
#include "core/Numbers.h"
#include "render/Dmcvt.h"

namespace montage {

namespace {

// The source a frame shows: the clip and the source frame's count from midnight at the source's rate (the media's
// own frames when it has no timecode).
struct FrameSource {
    const Clip* clip = nullptr;
    const MediaItem* media = nullptr;
    Rational rate{0, 1};
    int64_t frame = 0;
    int64_t fileFrame = 0;  // the frame of the media file, from its first
};

FrameSource sourceAt(const Project& p, const Sequence& s, FrameTime t) {
    FrameSource fs;
    for (size_t k = s.videoTracks.size(); k-- > 0;) {
        const Track& tr = s.videoTracks[k];
        if (tr.muted) continue;
        const auto it = std::upper_bound(tr.clips.begin(), tr.clips.end(), t, [](FrameTime f, const Clip& c) { return f < c.start; });
        if (it == tr.clips.begin()) continue;
        const Clip& c = *std::prev(it);
        if (!c.contains(t) || !c.enabled) continue;
        fs.clip = &c;
        fs.media = c.mediaId ? p.findMedia(c.mediaId) : nullptr;
        fs.rate = fs.media && fs.media->fps.valid() ? fs.media->fps : s.fps;
        // (the source position in sequence frames, as seconds of the media, then counted at its rate)
        const double into = c.sourceFrameAt(t) / s.fps.toDouble();
        const double seconds = into + (fs.media && fs.media->timecode >= 0 ? fs.media->timecode : 0.0);
        fs.frame = wholeNumber(std::floor(seconds * fs.rate.toDouble() + 1e-6));
        fs.fileFrame = wholeNumber(std::floor(into * fs.rate.toDouble() + 1e-6));
        return fs;
    }
    return fs;
}

// A media file's own labels (a delivered file imported with them: render/TimeLabels.h readTimeLabels, kept in its
// metadata), read once.
const std::vector<TimeLabel>& mediaLabels(const MediaItem* m, std::map<const MediaItem*, std::vector<TimeLabel>>& cache) {
    auto it = cache.find(m);
    if (it != cache.end()) return it->second;
    std::vector<TimeLabel>& labels = cache[m];
    if (const auto j = m->metadata.find("time_labels"); j != m->metadata.end()) parseTimeLabelsJson(QByteArray::fromStdString(j->second), labels);
    return labels;
}

TimeLabel labelFor(const Sequence& s, const FrameSource& fs, int64_t count, std::map<const MediaItem*, std::vector<TimeLabel>>& cache) {
    TimeLabel l;
    // A file that came labelled passes its labels on: what it came from is what this frame came from.
    if (fs.media && timeLabelAt(mediaLabels(fs.media, cache), fs.fileFrame, l)) {
        l.count = count;
        return l;
    }
    l.count = count;
    l.duration = 1;
    if (fs.media) {
        const auto tape = fs.media->metadata.find("tape");
        l.sourceName = tape != fs.media->metadata.end() && !tape->second.empty() ? tape->second : fs.media->name;
        if (!fs.media->path.empty()) {
            l.identifier = QFileInfo(QString::fromStdString(fs.media->path)).fileName().toStdString();
            l.identifierKind = "FileName";
        }
        if (fs.media->timecode >= 0) {
            l.rate = fs.rate;
            l.timecode = fs.frame;
            l.roundedBase = int(std::ceil(fs.rate.toDouble() - 1e-9));
            const auto drop = fs.media->metadata.find("timecode_drop");
            l.dropFrame = drop != fs.media->metadata.end() && drop->second == "1";
        }
    } else {
        l.sourceName = fs.clip->name.empty() ? s.name : fs.clip->name;
    }
    return l;
}

QJsonObject rationalJson(Rational r) { return QJsonObject{{"Numerator", r.num}, {"Denominator", r.den}}; }

Rational rationalOf(const QJsonValue& v) {
    if (v.isObject()) return Rational{v.toObject().value("Numerator").toVariant().toInt(), v.toObject().value("Denominator").toVariant().toInt()};
    // ("30000/1001" or "1000000000:1", as ST 2134's examples write them)
    const QString t = v.toString();
    const int at = t.indexOf(QRegularExpression("[/:]"));
    return at > 0 ? Rational{t.left(at).toInt(), t.mid(at + 1).toInt()} : Rational{0, 1};
}

// The furthest a label's count, length or timecode may be (2^48 frames: millennia at any rate), so their sums cannot
// overflow; a number beyond it (or not finite) reads as past it, and the label is refused.
constexpr int64_t kMaxLabelFrames = int64_t(1) << 48;

int64_t integerOf(const QJsonValue& v) {
    if (v.isObject()) return integerOf(v.toObject().value("Frames"));  // (BasicTimecode_Count, a record of Frames)
    if (v.isString()) return v.toString().toLongLong();
    const double d = v.toDouble();
    return std::isfinite(d) && std::fabs(d) < double(kMaxLabelFrames) ? int64_t(std::llround(d)) : kMaxLabelFrames;
}

// Whether `l` is what `last`'s next frame would be inferred to be (it runs straight on from it).
bool runsOn(const TimeLabel& last, const TimeLabel& l) {
    if (last.count + last.duration != l.count) return false;
    TimeLabel next = last;
    next.count = l.count;
    next.duration = 1;
    if (next.hasTimecode()) next.timecode = last.timecode + last.duration;
    return next == l;
}

}  // namespace

std::vector<TimeLabel> sequenceTimeLabels(const Project& p, const Sequence& s, FrameTime in, FrameTime out) {
    std::vector<TimeLabel> labels;
    std::map<const MediaItem*, std::vector<TimeLabel>> cache;
    FrameSource prev;  // the frame before's source
    for (FrameTime t = in; t < out; ++t) {
        const FrameSource fs = sourceAt(p, s, t);
        if (!fs.clip) {
            prev = {};
            continue;
        }
        // The same clip, its source a frame on, labelled as the open label's next frame would be: it stands for this
        // frame too.
        TimeLabel l = labelFor(s, fs, t - in, cache);
        if (!labels.empty() && prev.clip == fs.clip && fs.frame == prev.frame + 1 && runsOn(labels.back(), l))
            ++labels.back().duration;
        else
            labels.push_back(std::move(l));
        prev = fs;
    }
    return labels;
}

bool timeLabelAt(const std::vector<TimeLabel>& labels, int64_t frame, TimeLabel& out) {
    const auto it = std::upper_bound(labels.begin(), labels.end(), frame, [](int64_t f, const TimeLabel& l) { return f < l.count; });
    if (it == labels.begin()) return false;
    const TimeLabel& l = *std::prev(it);
    if (frame >= l.count + std::max<int64_t>(1, l.duration)) return false;
    out = l;
    out.count = frame;
    out.duration = 1;
    if (l.hasTimecode()) out.timecode = l.timecode + (frame - l.count);
    return true;
}

std::vector<TimeLabel> deliveredTimeLabels(const std::vector<TimeLabel>& labels, int64_t frames,
                                           const std::function<int64_t(int64_t)>& programmeFrame) {
    std::vector<TimeLabel> out;
    int64_t from = -2;  // the programme frame the last delivered frame showed (-2: none, or no label)
    for (int64_t o = 0; o < frames; ++o) {
        const int64_t a = programmeFrame(o);
        TimeLabel l;
        if (!timeLabelAt(labels, a, l)) {
            from = -2;
            continue;
        }
        l.count = o;
        // (the next programme frame, labelled as the open label's next frame would be inferred: it stands for it too)
        if (!out.empty() && from >= 0 && a == from + 1 && runsOn(out.back(), l))
            ++out.back().duration;
        else
            out.push_back(l);
        from = a;
    }
    return out;
}

std::string timeLabelTimecode(const TimeLabel& l) {
    if (!l.hasTimecode()) return {};
    return formatTimecode(FrameTime(l.timecode), l.rate, l.dropFrame);
}

QByteArray timeLabelsJson(const std::vector<TimeLabel>& labels) {
    QJsonArray sequence;
    for (const TimeLabel& l : labels) {
        QJsonObject label = l.other;
        // (ItemDuration as ST 2134's dynamic items carry it: in the media count and the timecode alike)
        label["TLCMediaCount"] = QJsonObject{{"TLCCount", qint64(l.count)}, {"ItemDuration", qint64(l.duration)}};
        if (!l.sourceName.empty()) label["TLCSourceName"] = QJsonObject{{"TLCName", QString::fromStdString(l.sourceName)}};
        if (!l.identifier.empty())
            label["TLCSourceIdentifier"] = QJsonObject{{"TLCIdentifier", QString::fromStdString(l.identifier)},
                                                       {"TLCIdentifierKind", QString::fromStdString(l.identifierKind)}};
        if (l.hasTimecode()) {
            label["TLCBasicTimecode"] = QJsonObject{{"ItemRate", rationalJson(l.rate)},
                                                    {"ItemDuration", qint64(l.duration)},
                                                    {"BasicTimecodeStart", QJsonObject{{"Frames", qint64(l.timecode)}}},
                                                    {"BasicTimecodeRoundedBase", l.roundedBase},
                                                    {"BasicTimecodeDropFrame", l.dropFrame},
                                                    {"BasicTimecodeDisplayFormat", "ST258"}};
        }
        sequence.append(label);
    }
    return QJsonDocument(sequence).toJson(QJsonDocument::Indented);
}

bool parseTimeLabelsJson(const QByteArray& json, std::vector<TimeLabel>& labels, std::string* error) {
    labels.clear();
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        labels.clear();
        return false;
    };
    if (doc.isNull()) return fail("Not JSON: " + pe.errorString().toStdString());
    QJsonArray sequence;
    if (doc.isArray()) sequence = doc.array();
    else if (doc.isObject()) sequence.append(doc.object());
    else return fail("Not a TLX label sequence");
    static const QStringList known = {"TLCMediaCount", "TLCSourceName", "TLCSourceIdentifier", "TLCBasicTimecode"};
    int64_t next = 0;
    for (const QJsonValue& v : sequence) {
        if (!v.isObject()) return fail("A TLX label is not a JSON object");
        const QJsonObject o = v.toObject();
        // A bare object is a label when each member is an object (an item) and at least one item is known.
        bool recognised = false;
        for (auto it = o.begin(); it != o.end(); ++it) {
            if (!it.value().isObject()) return fail("A TLX label's member " + it.key().toStdString() + " is not an item");
            recognised = recognised || known.contains(it.key());
        }
        if (!recognised) return fail("A TLX label holds no item Montage knows");
        TimeLabel l;
        l.count = next;
        for (auto it = o.begin(); it != o.end(); ++it) {
            const QJsonObject item = it.value().toObject();
            if (it.key() == "TLCMediaCount") {
                l.count = integerOf(item.value("TLCCount"));
                if (item.contains("ItemDuration")) l.duration = std::max<int64_t>(1, integerOf(item.value("ItemDuration")));
            } else if (it.key() == "TLCSourceName") {
                l.sourceName = item.value("TLCName").toString().toStdString();
            } else if (it.key() == "TLCSourceIdentifier") {
                l.identifier = item.value("TLCIdentifier").toString().toStdString();
                l.identifierKind = item.value("TLCIdentifierKind").toString().toStdString();
            } else if (it.key() == "TLCBasicTimecode") {
                l.rate = rationalOf(item.value("ItemRate"));
                if (!l.hasTimecode()) return fail("A TLX label's timecode has no rate");
                l.duration = item.contains("ItemDuration") ? std::max<int64_t>(1, integerOf(item.value("ItemDuration"))) : 1;
                l.timecode = integerOf(item.value("BasicTimecodeStart"));
                l.roundedBase = int(integerOf(item.value("BasicTimecodeRoundedBase")));
                const QJsonValue drop = item.value("BasicTimecodeDropFrame");
                l.dropFrame = drop.isBool() ? drop.toBool() : drop.toInt() != 0;
            } else {
                l.other.insert(it.key(), it.value());
            }
        }
        auto beyond = [](int64_t n) { return n <= -kMaxLabelFrames || n >= kMaxLabelFrames; };
        if (beyond(l.count) || beyond(l.duration) || beyond(l.timecode))
            return fail("A TLX label's count, duration or timecode is beyond 2^48 frames");
        next = l.count + l.duration;
        labels.push_back(std::move(l));
    }
    std::stable_sort(labels.begin(), labels.end(), [](const TimeLabel& a, const TimeLabel& b) { return a.count < b.count; });
    return true;
}

std::string timeLabelsSidecarPath(const std::string& stem) { return stem + ".tlx.json"; }

bool readTimeLabels(const std::string& mediaPath, std::vector<TimeLabel>& labels) {
    const QFileInfo info(QString::fromStdString(mediaPath));
    const QString withExt = info.filePath(), stem = info.dir().filePath(info.completeBaseName());
    for (const QString& base : {withExt, stem}) {
        QFile f(QString::fromStdString(timeLabelsSidecarPath(base.toStdString())));
        if (f.open(QIODevice::ReadOnly) && parseTimeLabelsJson(f.readAll(), labels)) return true;
    }
    if (info.suffix().compare("mxf", Qt::CaseInsensitive) == 0 && readMxfTimeLabels(mediaPath, labels) && !labels.empty()) return true;
    labels.clear();
    return false;
}

}  // namespace montage
