#include "RenderFarm.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QEventLoop>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>
#include <algorithm>
#include <atomic>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QSysInfo>
#include <QTimer>
#include <chrono>
#include <filesystem>
#include <set>
#include <thread>

#include "core/Numbers.h"
#include "core/ProjectCompat.h"
#include "core/ProjectIO.h"
#include "render/BroadcastMxf.h"
#include "render/Dcp.h"
#include "render/FarmStore.h"
#include "media/Decoder.h"
#include "media/HwAccel.h"
#include "media/ModelRest.h"
#include "render/DcpSecurity.h"
#include "render/Imf.h"
#include "render/SegmentedExport.h"

namespace montage {

namespace {

QString qs(const std::string& s) { return QString::fromStdString(s); }
std::string ss(const QString& s) { return s.toStdString(); }

std::string nowIso() { return ss(QDateTime::currentDateTimeUtc().toString(Qt::ISODate)); }
int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Settings both ways through one list of fields.
struct ToJson {
    QJsonObject& o;
    void operator()(const char* k, const std::string& v) { o[k] = qs(v); }
    void operator()(const char* k, bool v) { o[k] = v; }
    void operator()(const char* k, int v) { o[k] = v; }
    void operator()(const char* k, int64_t v) { o[k] = double(v); }
    void operator()(const char* k, double v) { o[k] = v; }
    void operator()(const char* k, Id v) { o[k] = QString::number(v); }  // (ids as text: JSON numbers hold 53 bits)
    void operator()(const char* k, const std::vector<bool>& v) {
        QJsonArray a;
        for (bool b : v) a.append(b);
        o[k] = a;
    }
    void operator()(const char* k, const std::vector<std::string>& v) {
        QJsonArray a;
        for (const std::string& x : v) a.append(qs(x));
        o[k] = a;
    }
    void operator()(const char* k, const std::vector<Id>& v) {
        QJsonArray a;
        for (Id x : v) a.append(QString::number(x));
        o[k] = a;
    }
};

struct FromJson {
    const QJsonObject& o;
    std::string error;
    bool has(const char* k, bool (QJsonValue::*is)() const) {
        if (!o.contains(k)) return false;
        if (!(o.value(k).*is)()) {
            if (error.empty()) error = std::string("the export setting \"") + k + "\" has the wrong type";
            return false;
        }
        return true;
    }
    void operator()(const char* k, std::string& v) {
        if (has(k, &QJsonValue::isString)) v = ss(o.value(k).toString());
    }
    void operator()(const char* k, bool& v) {
        if (has(k, &QJsonValue::isBool)) v = o.value(k).toBool();
    }
    void operator()(const char* k, int& v) {
        if (has(k, &QJsonValue::isDouble)) v = o.value(k).toInt();
    }
    void operator()(const char* k, int64_t& v) {
        if (has(k, &QJsonValue::isDouble)) v = wholeNumber(o.value(k).toDouble());
    }
    void operator()(const char* k, double& v) {
        if (has(k, &QJsonValue::isDouble)) v = o.value(k).toDouble();
    }
    // Every element of an array of the right kind, or an error.
    bool elements(const char* k, bool (QJsonValue::*is)() const) {
        for (const QJsonValue& x : o.value(k).toArray())
            if (!(x.*is)()) {
                if (error.empty()) error = std::string("the export setting \"") + k + "\" holds a value of the wrong type";
                return false;
            }
        return true;
    }
    bool id(const char* k, const QJsonValue& x, Id& v) {
        bool ok = false;
        v = x.toString().toULongLong(&ok);
        if (!ok && error.empty()) error = std::string("the export setting \"") + k + "\" is not an id";
        return ok;
    }
    void operator()(const char* k, Id& v) {
        if (has(k, &QJsonValue::isString)) id(k, o.value(k), v);
    }
    void operator()(const char* k, std::vector<bool>& v) {
        if (!has(k, &QJsonValue::isArray) || !elements(k, &QJsonValue::isBool)) return;
        v.clear();
        for (const QJsonValue& x : o.value(k).toArray()) v.push_back(x.toBool());
    }
    void operator()(const char* k, std::vector<std::string>& v) {
        if (!has(k, &QJsonValue::isArray) || !elements(k, &QJsonValue::isString)) return;
        v.clear();
        for (const QJsonValue& x : o.value(k).toArray()) v.push_back(ss(x.toString()));
    }
    void operator()(const char* k, std::vector<Id>& v) {
        if (!has(k, &QJsonValue::isArray) || !elements(k, &QJsonValue::isString)) return;
        v.clear();
        for (const QJsonValue& x : o.value(k).toArray()) {
            Id i = 0;
            if (!id(k, x, i)) return;
            v.push_back(i);
        }
    }
};

template <class S, class V>
void visitBurnIn(S& b, V& v) {
    v("timecode", b.timecode);
    v("clipName", b.clipName);
    v("footage", b.footage);
    v("keyNumber", b.keyNumber);
    v("inkNumber", b.inkNumber);
    v("frameLines", b.frameLines);
    v("text", b.text);
    v("corner", b.corner);
    v("size", b.size);
    v("watermark", b.watermark);
    v("watermarkCorner", b.watermarkCorner);
    v("watermarkWidth", b.watermarkWidth);
    v("watermarkOpacity", b.watermarkOpacity);
}

template <class S, class V>
void visitStream(S& a, V& v) {
    v("name", a.name);
    v("language", a.language);
    v("tracks", a.tracks);
    v("role", a.role);
    v("unmute", a.unmute);
    v("normalise", a.normalise);
    v("descriptions", a.descriptions);
}

// Every field but burnIn and extraAudio (objects of their own).
template <class S, class V>
void visitSettings(S& s, V& v) {
    v("path", s.path);
    v("videoCodec", s.videoCodec);
    v("startNumber", s.startNumber);
    v("audioCodec", s.audioCodec);
    v("width", s.width);
    v("height", s.height);
    v("fps", s.fps);
    v("crf", s.crf);
    v("gop", s.gop);
    v("videoBitrate", s.videoBitrate);
    v("twoPass", s.twoPass);
    v("hrd", s.hrd);
    v("vbvMaxrate", s.vbvMaxrate);
    v("vbvBuffer", s.vbvBuffer);
    v("vbvInit", s.vbvInit);
    v("hrdCheck", s.hrdCheck);
    v("pass", s.pass);
    v("parameterSetId", s.parameterSetId);
    v("passStats", s.passStats);
    v("preset", s.preset);
    v("profile", s.profile);
    v("pixFmt", s.pixFmt);
    v("exactYcbcr", s.exactYcbcr);
    v("audioBitrate", s.audioBitrate);
    v("sampleRate", s.sampleRate);
    v("in", s.in);
    v("out", s.out);
    v("useProxies", s.useProxies);
    v("alpha", s.alpha);
    v("stereo", s.stereo);
    v("spatialBaseline", s.spatialBaseline);
    v("spatialFieldOfView", s.spatialFieldOfView);
    v("burnInCaptions", s.burnInCaptions);
    v("embedCaptions", s.embedCaptions);
    v("captionTrack", s.captionTrack);
    v("cea608", s.cea608);
    v("cea708", s.cea708);
    v("exrCompression", s.exrCompression);
    v("pngCompression", s.pngCompression);
    v("pngBits", s.pngBits);
    v("jxlDepth", s.jxlDepth);
    v("jxlDistance", s.jxlDistance);
    v("jxlEffort", s.jxlEffort);
    v("jxlPremultiplied", s.jxlPremultiplied);
    v("jpegXsBpp", s.jpegXsBpp);
    v("jpegXsLossless", s.jpegXsLossless);
    v("colorSpace", s.colorSpace);
    v("toneMapping", s.toneMapping);
    v("trimTarget", s.trimTarget);
    v("hdr10Plus", s.hdr10Plus);
    v("filmGrain", s.filmGrain);
    v("loudnessTarget", s.loudnessTarget);
    v("peakCeiling", s.peakCeiling);
    v("dialogueGated", s.dialogueGated);
    v("loudnessReport", s.loudnessReport);
    v("leqmLimit", s.leqmLimit);
    v("downmixStereo", s.downmixStereo);
    v("audioTracks", s.audioTracks);
    v("chapters", s.chapters);
    v("smartRender", s.smartRender);
    v("describedStream", s.describedStream);
    v("describedName", s.describedName);
    v("audioName", s.audioName);
    v("audioLanguage", s.audioLanguage);
    v("monoAudioTracks", s.monoAudioTracks);
    v("startTimecode", s.startTimecode);
    v("extraCaptions", s.extraCaptions);
    v("interlaced", s.interlaced);
    v("bottomFieldFirst", s.bottomFieldFirst);
    v("rateChange", s.rateChange);
    v("rateNum", s.rate.num);
    v("rateDen", s.rate.den);
    v("cadence", s.cadence);
    v("rateKeepPitch", s.rateKeepPitch);
    v("mxfDelivery", s.mxfDelivery);
    v("as11Metadata", s.as11Metadata);
    v("ancCaptions", s.ancCaptions);
    v("ancTeletext", s.ancTeletext);
    v("teletextPage", s.teletextPage);
    v("credentialCertificate", s.credentialCertificate);
    v("credentialKey", s.credentialKey);
    v("credentialAllowAiTraining", s.credentialAllowAiTraining);
}

// A package's settings (render/Imf.h, render/Dcp.h): every field but the lists, which are objects of their own.
template <class S, class V>
void visitImf(S& s, V& v) {
    v("title", s.title);
    v("kind", s.kind);
    v("issuer", s.issuer);
    v("language", s.language);
    v("colour", s.colour);
    v("size", s.size);
    v("bits", s.bits);
    v("lossless", s.lossless);
    v("htj2k", s.htj2k);
    v("megabitsPerSecond", s.megabitsPerSecond);
    v("masteringPeak", s.masteringPeak);
    v("inOut", s.inOut);
    v("threads", s.threads);
    v("captions", s.captions);
    v("supplementOf", s.supplementOf);
    v("originalSequence", s.originalSequence);
    v("application", s.application);
    v("prores", s.prores);
    v("fields", s.fields);
    v("segmentedFields", s.segmentedFields);
    v("ycbcr444", s.ycbcr444);
    v("fullRange", s.fullRange);
    v("edition", s.edition);
    v("events", s.events);
    v("eventsJson", s.eventsJson);
    v("graded", s.graded);
    v("immersive", s.immersive);
    v("sadm", s.sadm);
    v("adm", s.adm);
    v("codestreams", s.codestreams);
    v("codeFrom", s.codeFrom);
    v("codeTo", s.codeTo);
    v("segmentsAtChapters", s.segmentsAtChapters);
    v("replaceSegment", s.replaceSegment);
}
template <class S, class V>
void visitDcp(S& s, V& v) {
    v("title", s.title);
    v("kind", s.kind);
    v("container", s.container);
    v("resolution", s.resolution);
    v("language", s.language);
    v("territory", s.territory);
    v("issuer", s.issuer);
    v("studio", s.studio);
    v("facility", s.facility);
    v("fps", s.fps);
    v("inOut", s.inOut);
    v("threads", s.threads);
    v("stereo", s.stereo);
    v("stereo4kOutsideDci", s.stereo4kOutsideDci);
    v("subtitles", s.subtitles);
    v("closedCaptions", s.closedCaptions);
    v("burnIn", s.burnIn);
    v("subtitleLanguage", s.subtitleLanguage);
    v("encrypt", s.encrypt);
    v("sign", s.sign);
    v("certificates", s.certificates);
    v("dkdms", s.dkdms);
    v("immersive", s.immersive);
    v("standard", s.standard);
    v("codestreams", s.codestreams);
    v("codeFrom", s.codeFrom);
    v("codeTo", s.codeTo);
    v("codestreamCertificate", s.codestreamCertificate);
    v("codestreamJob", s.codestreamJob);
    v("codestreamSegments", s.codestreamSegments);
}

QJsonObject imfToJson(const ImfSettings& s) {
    QJsonObject o;
    ToJson w{o};
    visitImf(s, w);
    QJsonArray sounds, texts;
    for (const ImfSound& x : s.sounds) {
        QJsonArray roles;
        for (const std::string& r : x.roles) roles.append(qs(r));
        sounds.append(QJsonObject{{"language", qs(x.language)}, {"kind", qs(x.kind)}, {"roles", roles}});
    }
    for (const ImfText& x : s.texts) texts.append(QJsonObject{{"track", QString::number(x.track)}, {"kind", qs(x.kind)}, {"image", x.image}});
    o["sounds"] = sounds;
    o["texts"] = texts;
    QJsonArray targets;
    for (FrameTime f : s.targetFrames) targets.append(double(f));
    if (!targets.isEmpty()) o["targetFrames"] = targets;
    QJsonArray segments;
    for (const ImfSegmentStart& x : s.segments) segments.append(QJsonObject{{"at", double(x.at)}, {"name", qs(x.name)}});
    if (!segments.isEmpty()) o["segments"] = segments;
    return o;
}
bool imfFromJson(const QJsonObject& o, ImfSettings& s, std::string* error) {
    FromJson r{o, {}};
    visitImf(s, r);
    s.sounds.clear();
    for (const QJsonValue& v : o.value("sounds").toArray()) {
        const QJsonObject x = v.toObject();
        ImfSound sound;
        FromJson xr{x, {}};
        xr("language", sound.language);
        xr("kind", sound.kind);
        xr("roles", sound.roles);
        if (r.error.empty()) r.error = xr.error;
        s.sounds.push_back(std::move(sound));
    }
    s.texts.clear();
    for (const QJsonValue& v : o.value("texts").toArray()) {
        const QJsonObject x = v.toObject();
        ImfText text;
        FromJson xr{x, {}};
        xr("track", text.track);
        xr("kind", text.kind);
        xr("image", text.image);
        if (r.error.empty()) r.error = xr.error;
        s.texts.push_back(std::move(text));
    }
    s.targetFrames.clear();
    for (const QJsonValue& v : o.value("targetFrames").toArray()) s.targetFrames.push_back(wholeNumber(v.toDouble()));
    s.segments.clear();
    for (const QJsonValue& v : o.value("segments").toArray()) {
        const QJsonObject x = v.toObject();
        ImfSegmentStart seg;
        FromJson xr{x, {}};
        int64_t at = 0;
        xr("at", at);
        xr("name", seg.name);
        seg.at = FrameTime(at);
        if (r.error.empty()) r.error = xr.error;
        s.segments.push_back(std::move(seg));
    }
    if (!r.error.empty() && error) *error = r.error;
    return r.error.empty();
}
QJsonObject dcpToJson(const DcpSettings& s) {
    QJsonObject o;
    ToJson w{o};
    visitDcp(s, w);
    return o;
}
bool dcpFromJson(const QJsonObject& o, DcpSettings& s, std::string* error) {
    FromJson r{o, {}};
    visitDcp(s, r);
    if (!r.error.empty() && error) *error = r.error;
    return r.error.empty();
}

using Store = std::shared_ptr<FarmStore>;
Store storeOf(const std::string& farm) { return FarmStore::open(farm); }

QJsonObject readJson(FarmStore& fs, const QString& key) {
    QByteArray data;
    if (!fs.read(key, &data)) return {};
    return QJsonDocument::fromJson(data).object();
}

bool writeJson(FarmStore& fs, const QString& key, const QJsonObject& o) { return fs.write(key, QJsonDocument(o).toJson(QJsonDocument::Indented)); }

bool fail(std::string* error, const std::string& e) {
    if (error) *error = e;
    return false;
}

// Whether folder `inner` is `outer` or lies inside it, as the file system sees them: compared through links (from the
// nearest folder that is there, so one not made yet is caught too; macOS's /tmp is /private/tmp), on Windows and macOS
// whatever their case, and by the folders themselves (device and file number, or Windows's file id), so one share
// reached two ways (a UNC path and a mapped drive, two mounts of it) is caught where the system can tell.
bool folderWithin(const std::string& inner, const std::string& outer) {
    if (inner.empty() || outer.empty()) return false;
    auto nearest = [](const std::string& path, QString* rest) {
        QString at = QDir::cleanPath(QFileInfo(qs(path)).absoluteFilePath());
        while (!QFileInfo::exists(at)) {
            const QString up = QFileInfo(at).path();
            if (up == at) break;
            *rest = QFileInfo(at).fileName() + (rest->isEmpty() ? QString() : QStringLiteral("/") + *rest);
            at = up;
        }
        return at;
    };
    auto where = [&](const std::string& path) {
        QString rest;
        const QString at = nearest(path, &rest);
        const QString real = QFileInfo(at).canonicalFilePath();
        return QDir::cleanPath((real.isEmpty() ? at : real) + (rest.isEmpty() ? QString() : QStringLiteral("/") + rest));
    };
#if defined(_WIN32) || defined(__APPLE__)
    const Qt::CaseSensitivity cs = Qt::CaseInsensitive;
#else
    const Qt::CaseSensitivity cs = Qt::CaseSensitive;
#endif
    const QString in = where(inner), out = where(outer);
    if (in.compare(out, cs) == 0 || in.startsWith(out + '/', cs)) return true;
    // (the same folder by another path: each folder `inner` is in, as named and through its links, against `outer`)
    const QFileInfo outerInfo(qs(outer));
    if (!outerInfo.isDir()) return false;
    const std::filesystem::path target = outerInfo.filesystemAbsoluteFilePath();
    QString rest;
    const QString there = nearest(inner, &rest);
    for (const QString& start : {there, QFileInfo(there).canonicalFilePath()}) {
        if (start.isEmpty()) continue;
        std::filesystem::path at = QFileInfo(start).filesystemAbsoluteFilePath();
        for (;;) {
            std::error_code ec;
            if (std::filesystem::equivalent(at, target, ec) && !ec) return true;
            const std::filesystem::path up = at.parent_path();
            if (up == at || up.empty()) break;
            at = up;
        }
    }
    return false;
}

// Whether `path` really lies within folder `outer`: where the file system puts it, through every link on the way (a
// link inside `outer` to a folder elsewhere leads elsewhere), or `outer` itself reached by another path (a share's two
// mounts). A path naming a parent folder ("..") is never within: after a link it climbs out of wherever the link led.
// (folderWithin errs the other way, for what must be kept out of a folder.)
bool reallyWithin(const std::string& path, const std::string& outer) {
    if (path.empty() || outer.empty()) return false;
    for (const QString& part : QDir::fromNativeSeparators(qs(path)).split('/'))
        if (part == QLatin1String("..")) return false;
    // (the nearest folder that is there, through its links, then the rest, which is not there yet and so has none)
    auto real = [](const std::string& p, QString* existing) {
        QString at = QDir::cleanPath(QFileInfo(qs(p)).absoluteFilePath()), rest;
        while (!QFileInfo::exists(at)) {
            const QString up = QFileInfo(at).path();
            if (up == at) break;
            rest = QFileInfo(at).fileName() + (rest.isEmpty() ? QString() : QStringLiteral("/") + rest);
            at = up;
        }
        const QString canonical = QFileInfo(at).canonicalFilePath();
        if (existing) *existing = canonical;
        return QDir::cleanPath((canonical.isEmpty() ? at : canonical) + (rest.isEmpty() ? QString() : QStringLiteral("/") + rest));
    };
#if defined(_WIN32) || defined(__APPLE__)
    const Qt::CaseSensitivity cs = Qt::CaseInsensitive;
#else
    const Qt::CaseSensitivity cs = Qt::CaseSensitive;
#endif
    QString existing;
    const QString in = real(path, &existing), out = real(outer, nullptr);
    if (in.compare(out, cs) == 0 || in.startsWith(out + '/', cs)) return true;
    const QFileInfo outerInfo(qs(outer));
    if (!outerInfo.isDir() || existing.isEmpty()) return false;
    const std::filesystem::path target = outerInfo.filesystemCanonicalFilePath();
    for (std::filesystem::path at = QFileInfo(existing).filesystemAbsoluteFilePath();;) {
        std::error_code ec;
        if (std::filesystem::equivalent(at, target, ec) && !ec) return true;
        const std::filesystem::path up = at.parent_path();
        if (up == at || up.empty()) return false;
        at = up;
    }
}

// Whether the signing chain in folder `certificates` has its private key within `outer`: the folder is there, or its
// leaf.key is a link to a file there.
bool keyWithin(const std::string& certificates, const std::string& outer) {
    if (folderWithin(certificates, outer)) return true;
    const QString real = QFileInfo(QDir(qs(certificates)).filePath(QStringLiteral("leaf.key"))).canonicalFilePath();
    return !real.isEmpty() && folderWithin(ss(QFileInfo(real).path()), outer);
}

// Keys of the farm's tree (render/FarmStore.h): a job's folder, and a file in a folder.
QString jobDir(const std::string& id) { return QStringLiteral("jobs/") + qs(id); }
QString in(const QString& folder, const char* name) { return folder + '/' + QLatin1String(name); }
QString in(const QString& folder, const QString& name) { return folder + '/' + name; }

// A job id names a folder of jobs/ and nothing else.
bool validId(const std::string& id) {
    if (id.empty() || id.size() > 64 || id[0] == '.') return false;
    for (char c : id)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_')) return false;
    return true;
}

FarmState stateFrom(const QString& s) {
    if (s == QLatin1String("rendering")) return FarmState::Rendering;
    if (s == QLatin1String("done")) return FarmState::Done;
    if (s == QLatin1String("failed")) return FarmState::Failed;
    if (s == QLatin1String("cancelled")) return FarmState::Cancelled;
    return FarmState::Waiting;
}

bool ended(FarmState s) { return s == FarmState::Done || s == FarmState::Failed || s == FarmState::Cancelled; }

QJsonObject needsToJson(const FarmNeeds& n) { return {{"codec", qs(n.codec)}, {"memoryGb", n.memoryGb}, {"gpu", n.gpu}, {"projectLevel", n.projectLevel}}; }
FarmNeeds needsFromJson(const QJsonObject& o) {
    FarmNeeds n;
    n.codec = ss(o.value("codec").toString());
    n.memoryGb = o.value("memoryGb").toDouble();
    n.gpu = o.value("gpu").toBool();
    n.projectLevel = o.value("projectLevel").toInt();
    return n;
}
QJsonObject limitsToJson(const FarmLimits& l) {
    QJsonArray codecs;
    for (const std::string& c : l.codecs) codecs.append(qs(c));
    return {{"codecs", codecs}, {"memoryGb", l.memoryGb}, {"gpu", l.gpu}, {"projectLevel", l.projectLevel}};
}
FarmLimits limitsFromJson(const QJsonObject& o) {
    FarmLimits l;
    for (const QJsonValue& v : o.value("codecs").toArray()) l.codecs.push_back(ss(v.toString()));
    l.memoryGb = o.value("memoryGb").toDouble();
    l.gpu = o.value("gpu").toBool(true);
    l.projectLevel = o.value("projectLevel").toInt();
    return l;
}
// A job as sent, with what it needs and whom it tells.
QJsonObject withExtras(QJsonObject job, const FarmNeeds& needs, const FarmJobExtras* extras) {
    job["needs"] = needsToJson(needs);
    if (extras && !extras->notify.empty()) {
        QJsonArray urls;
        for (const std::string& u : extras->notify) urls.append(qs(u));
        job["notify"] = urls;
    }
    return job;
}

// A job's files as one look found them: each read from the store when asked, or from `files` (a job folder's files
// by name, from one look at the whole tree: FarmStore::tree), where a file missing there is not there.
struct JobFiles {
    FarmStore& fs;
    QString dir;
    const std::map<QString, QByteArray>* files = nullptr;
    bool read(const char* name, QByteArray* data) const {
        if (!files) return fs.read(in(dir, name), data);
        const auto it = files->find(QLatin1String(name));
        if (it == files->end()) return false;
        if (data) *data = it->second;
        return true;
    }
    bool exists(const char* name) const { return files ? files->count(QLatin1String(name)) > 0 : fs.exists(in(dir, name)); }
    QJsonObject json(const char* name) const {
        QByteArray data;
        return read(name, &data) ? QJsonDocument::fromJson(data).object() : QJsonObject();
    }
};

FarmJob readJob(const JobFiles& f, const std::string& id) {
    const QJsonObject j = f.json("job.json");
    FarmJob job;
    job.id = id;
    job.name = ss(j.value("name").toString());
    job.output = ss(j.value("settings").toObject().value("path").toString());
    job.submittedBy = ss(j.value("submittedBy").toString());
    job.submitted = ss(j.value("submitted").toString());
    job.group = ss(j.value("group").toString());
    job.segment = j.value("segment").toInt();
    job.segments = j.value("segments").toInt();
    job.join = j.value("join").toBool();
    job.pass = j.value("pass").toInt();
    job.signer = ss(j.value("signer").toString());
    job.needs = needsFromJson(j.value("needs").toObject());
    QByteArray claim;
    const bool claimed = f.read("claim", &claim);
    if (claimed) job.claim = ss(QString::fromUtf8(claim));
    job.cancelRequested = f.exists("cancel");
    const QJsonObject st = claimed || f.exists("status.json") ? f.json("status.json") : QJsonObject();
    job.state = stateFrom(st.value("state").toString());
    // (Claimed with no status yet: being started.)
    if (claimed && job.state == FarmState::Waiting) job.state = FarmState::Rendering;
    // (A status left without its claim, not final: taken back from a node; it waits.)
    if (!claimed && !ended(job.state)) job.state = FarmState::Waiting;
    if (job.state == FarmState::Waiting && job.cancelRequested) job.state = FarmState::Cancelled;
    job.progress = job.state == FarmState::Done ? 1.0 : st.value("progress").toDouble();
    job.node = ss(st.value("node").toString());
    job.error = ss(st.value("error").toString());
    job.encoder = ss(st.value("encoder").toString());
    job.started = ss(st.value("started").toString());
    job.finished = ss(st.value("finished").toString());
    job.beat = wholeNumber(st.value("beat").toDouble());
    if (job.state == FarmState::Cancelled && job.error.empty()) job.error = "Cancelled";
    return job;
}
FarmJob readJob(FarmStore& fs, const std::string& id) { return readJob(JobFiles{fs, jobDir(id)}, id); }

bool jobExists(FarmStore& fs, const std::string& id) { return validId(id) && fs.exists(in(jobDir(id), "job.json")); }

// A join job's segments, in order.
std::vector<std::string> segmentIds(FarmStore& fs, const std::string& id) {
    std::vector<std::string> out;
    for (const QJsonValue& v : readJson(fs, in(jobDir(id), "job.json")).value("after").toArray()) out.push_back(ss(v.toString()));
    return out;
}

// A join job's segments and, with two passes, their first passes before them: every job sent with it.
std::vector<std::string> groupIds(FarmStore& fs, const std::string& id) {
    std::vector<std::string> out;
    const QJsonObject j = readJson(fs, in(jobDir(id), "job.json"));
    for (const char* key : {"passes", "after"})
        for (const QJsonValue& v : j.value(QLatin1String(key)).toArray()) out.push_back(ss(v.toString()));
    return out;
}

// A count kept in a job's folder (a segment's failures, a join's checks that sent segments back).
int jobCount(FarmStore& fs, const QString& d, const char* name) {
    QByteArray data;
    return fs.read(in(d, name), &data) ? data.trimmed().toInt() : 0;
}
bool setJobCount(FarmStore& fs, const QString& d, const char* name, int n) { return fs.write(in(d, name), QByteArray::number(n)); }

// (Jobs are taken in the order of their ids. Two sent within one tick of the clock, some 15 ms on Windows, would come
// in the order of their random ends: each id made here is a millisecond on from the one before it at least. A clock set
// back by a minute or more is followed.)
std::string newJobId() {
    static std::atomic<qint64> last{0};
    qint64 before = last.load(), at = 0;
    do {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        at = now <= before && before - now < 60000 ? before + 1 : now;
    } while (!last.compare_exchange_weak(before, at));
    return ss(QDateTime::fromMSecsSinceEpoch(at).toUTC().toString(QStringLiteral("yyyyMMdd-HHmmsszzz-")) +
              QString::number(QRandomGenerator::global()->bounded(0x1000000u), 16).rightJustified(6, '0'));
}

// Written aside, then put in place whole: a node never sees half a job.
bool putJob(FarmStore& fs, const std::string& farm, const std::string& jobId, const QJsonObject& job, const QByteArray& project,
            std::string* error) {
    const QString incoming = QStringLiteral("jobs/.incoming-") + qs(jobId);
    if (!fs.makeFolder(incoming)) return fail(error, "Cannot write in the render farm " + FarmStore::shown(farm));
    auto drop = [&](const std::string& e) {
        fs.removeAll(incoming);
        return fail(error, e);
    };
    if (!fs.write(in(incoming, "project.json"), project)) return drop("Cannot write the job's project");
    if (!writeJson(fs, in(incoming, "job.json"), job)) return drop("Cannot write the job");
    if (!fs.rename(incoming, jobDir(jobId))) return drop("Cannot put the job in the render farm");
    return true;
}

// A job's folder renamed away (no node can claim it from then on) and removed.
bool takeJobAway(FarmStore& fs, const std::string& id) {
    if (!validId(id) || !fs.exists(jobDir(id))) return false;
    const QString gone = QStringLiteral("jobs/.removed-") + qs(id);
    if (!fs.rename(jobDir(id), gone)) return false;
    fs.removeAll(gone);
    return true;
}

}  // namespace

QJsonObject exportSettingsToJson(const ExportSettings& s) {
    QJsonObject o;
    ToJson w{o};
    visitSettings(s, w);
    QJsonObject b;
    ToJson bw{b};
    visitBurnIn(s.burnIn, bw);
    o["burnIn"] = b;
    QJsonArray extra;
    for (const ExportSettings::AudioStream& a : s.extraAudio) {
        QJsonObject x;
        ToJson xw{x};
        visitStream(a, xw);
        extra.append(x);
    }
    o["extraAudio"] = extra;
    // (regions coded finer: only when there are any, so settings without them are written as before)
    if (!s.regions.empty()) o["regions"] = QJsonDocument::fromJson(QByteArray::fromStdString(codingRegionsToJson(s.regions))).array();
    return o;
}

bool exportSettingsFromJson(const QJsonObject& o, ExportSettings& s, std::string* error) {
    FromJson r{o, {}};
    visitSettings(s, r);
    if (o.contains("burnIn") && !o.value("burnIn").isObject() && r.error.empty()) r.error = "the export setting \"burnIn\" is not an object";
    if (o.contains("extraAudio") && !o.value("extraAudio").isArray() && r.error.empty()) r.error = "the export setting \"extraAudio\" is not a list";
    if (o.value("burnIn").isObject()) {
        const QJsonObject b = o.value("burnIn").toObject();
        FromJson br{b, {}};
        visitBurnIn(s.burnIn, br);
        if (r.error.empty()) r.error = br.error;
    }
    if (o.value("extraAudio").isArray()) {
        s.extraAudio.clear();
        for (const QJsonValue& v : o.value("extraAudio").toArray()) {
            if (!v.isObject() && r.error.empty()) r.error = "an \"extraAudio\" stream is not an object";
            const QJsonObject x = v.toObject();
            ExportSettings::AudioStream a;
            FromJson xr{x, {}};
            visitStream(a, xr);
            if (r.error.empty()) r.error = xr.error;
            s.extraAudio.push_back(std::move(a));
        }
    }
    if (o.contains("regions")) {
        std::string why;
        if (!o.value("regions").isArray() ||
            !codingRegionsFromJson(QJsonDocument(o.value("regions").toArray()).toJson(QJsonDocument::Compact).toStdString(), s.regions, &why))
            if (r.error.empty()) r.error = "the export setting \"regions\" is not a list of regions" + (why.empty() ? std::string() : ": " + why);
    }
    if (!r.error.empty()) return fail(error, r.error);
    return true;
}

bool renderExport(const Project& p, Id sequence, const ExportSettings& s, int stems, const ExportProgress& progress,
                  const std::atomic<bool>* cancel, std::string* error, std::string* encoder, bool* keptUnsigned) {
    if (keptUnsigned) *keptUnsigned = false;
    const Sequence* seq = p.findSequence(sequence);
    if (!seq) return fail(error, "The sequence no longer exists");
    try {
        const double share = stems ? 0.5 : 1.0;  // the stems take the second half of the bar
        auto part = [&progress](double from, double share) {
            return ExportProgress([&progress, from, share](double f, FrameTime t) {
                if (progress) progress(from + f * share, t);
            });
        };
        std::string err;
        bool ok = exportSequence(p, *seq, s, part(0, share), cancel, &err, encoder, nullptr, nullptr, keptUnsigned);
        if (ok && stems) ok = exportStems(p, *seq, s, stems, nullptr, part(0.5, 0.5), cancel, &err);
        if (!ok) return fail(error, err);
        return true;
    } catch (const std::exception& e) {
        return fail(error, e.what());
    }
}

std::string mapFarmPath(const std::string& path, const std::vector<FarmPathMap>& maps) {
    auto norm = [](std::string s) {
        for (char& c : s)
            if (c == '\\') c = '/';
        while (s.size() > 1 && s.back() == '/') s.pop_back();
        return s;
    };
    const std::string p = norm(path);
    for (const FarmPathMap& m : maps) {
        const std::string from = norm(m.from);
        if (from.empty() || p.size() < from.size()) continue;
        // Windows paths (a drive letter, a share or backslashes) match whatever their letters' case.
        const bool windows = (m.from.size() > 1 && m.from[1] == ':') || m.from.find('\\') != std::string::npos || m.from.rfind("//", 0) == 0;
        const bool same = windows ? QString::fromStdString(p.substr(0, from.size())).compare(qs(from), Qt::CaseInsensitive) == 0
                                  : p.compare(0, from.size(), from) == 0;
        if (!same) continue;
        if (p.size() > from.size() && p[from.size()] != '/' && from.back() != '/') continue;  // (a folder, not a prefix of a name)
        std::string rest = p.substr(from.size());
        if (!rest.empty() && rest.front() != '/') rest.insert(rest.begin(), '/');  // (from "/")
        const bool backslashes = m.to.find('\\') != std::string::npos && m.to.find('/') == std::string::npos;
        if (backslashes)
            for (char& c : rest)
                if (c == '/') c = '\\';
        std::string to = m.to;
        if (!to.empty() && (to.back() == '/' || to.back() == '\\') && !rest.empty()) to.pop_back();
        return to + rest;
    }
    return path;
}

bool parseFarmPathMap(const std::string& text, FarmPathMap& map) {
    const size_t eq = text.rfind('=');
    if (eq == std::string::npos || eq == 0 || eq + 1 >= text.size()) return false;
    map.from = text.substr(0, eq);
    map.to = text.substr(eq + 1);
    return true;
}

const char* farmStateName(FarmState s) {
    switch (s) {
    case FarmState::Waiting: return "waiting";
    case FarmState::Rendering: return "rendering";
    case FarmState::Done: return "done";
    case FarmState::Failed: return "failed";
    case FarmState::Cancelled: return "cancelled";
    }
    return "waiting";
}

bool openFarm(const std::string& farm, std::string* error) {
    if (farm.empty()) return fail(error, "No render farm folder");
    return storeOf(farm)->prepare(error);
}

bool submitFarmJob(const std::string& farm, const std::string& name, const Project& project, Id sequence, const ExportSettings& settings,
                   int stems, std::string* id, std::string* error, int segments, const FarmJobExtras* extras) {
    if (!openFarm(farm, error)) return false;
    const Store fs = storeOf(farm);
    const Sequence* seq = project.findSequence(sequence);
    if (!seq) return fail(error, "The sequence no longer exists");
    if (settings.path.empty()) return fail(error, "The job has no output file");
    std::vector<ExportSegment> parts;
    if (segments > 1) {
        std::string why;
        if (!exportSplits(settings, &why)) return fail(error, "This export cannot be split into segments: " + why);
        parts = planExportSegments(*seq, settings, segments);
        if (parts.empty()) return fail(error, "Nothing to export: the range is empty");
        if (settings.twoPass && settings.videoCodec == "libx264" && parts.size() > 32)
            return fail(error, "H.264 in two passes is split into 32 segments at most");
        // (A broadcast delivery checked now, not after every segment is rendered.)
        if (parts.size() > 1 && !settings.mxfDelivery.empty()) {
            BroadcastMxfOptions deliver;
            if (!broadcastMxfJoinOptions(*seq, settings, deliver, &why)) return fail(error, why);
        }
    }
    const QByteArray proj = QByteArray::fromStdString(projectToJson(project));
    // (The sequence's picture size, rate and stereoscopy: what a hardware encoder is picked by, with the settings.)
    const QJsonArray picture{seq->width, seq->height, int(seq->fps.num), int(seq->fps.den), seq->stereo3d};
    const QJsonObject sent{{"name", qs(name)},
                          {"sequence", QString::number(sequence)},
                          {"stems", stems},
                          {"picture", picture},
                          {"settings", exportSettingsToJson(settings)},
                          {"submittedBy", QSysInfo::machineHostName()},
                          {"submitted", qs(nowIso())},
                          {"version", 1}};
    QJsonObject job = withExtras(sent, farmJobNeeds(*seq, settings, extras), extras);
    const std::string jobId = newJobId();
    if (parts.size() < 2) {
        if (!putJob(*fs, farm, jobId, job, proj, error)) return false;
        if (id) *id = jobId;
        return true;
    }
    // The segments first (each a job of its own, writing into a hidden folder beside the output, named as the sender
    // names it: each node maps it), then the join, which waits for them.
    const size_t slash = settings.path.find_last_of("/\\");
    const std::string folder = (slash == std::string::npos ? std::string() : settings.path.substr(0, slash + 1)) + ".montage-segments-" + jobId;
    const char sep = slash == std::string::npos ? '/' : settings.path[slash];
    std::vector<std::string> made;
    auto undo = [&](const std::string& e) {
        for (const std::string& m : made) takeJobAway(*fs, m);
        return fail(error, e);
    };
    QJsonArray after, ranges, passes;
    const int n = int(parts.size());
    auto statsOf = [&](int k) {
        char stats[32];
        std::snprintf(stats, sizeof stats, "segment-%03d.log", k + 1);
        return folder + sep + stats;
    };
    // Two passes: each segment's first pass, a job of its own, before the segments (which wait for all of them).
    if (settings.twoPass)
        for (int k = 0; k < n; ++k) {
            const std::string passId = newJobId();
            ExportSettings x = segmentExportSettings(settings, parts[size_t(k)], folder + sep + segmentFileName(settings, k + 1), seq->fps);
            x.twoPass = false;
            x.pass = 1;
            x.passStats = statsOf(k);
            QJsonObject pj = job;
            pj["name"] = qs(name) + QStringLiteral(" - first pass %1 of %2").arg(k + 1).arg(n);
            pj["stems"] = 0;
            pj["settings"] = exportSettingsToJson(x);
            pj["group"] = qs(jobId);
            pj["segment"] = k + 1;
            pj["segments"] = n;
            pj["pass"] = 1;
            std::string err;
            if (!putJob(*fs, farm, passId, pj, proj, &err)) return undo(err);
            made.push_back(passId);
            passes.append(qs(passId));
        }
    for (int k = 0; k < n; ++k) {
        const std::string segId = newJobId();
        ExportSettings x = segmentExportSettings(settings, parts[size_t(k)], folder + sep + segmentFileName(settings, k + 1), seq->fps);
        if (settings.twoPass) {
            x.twoPass = false;
            x.pass = 2;  // (at its share of the bits, worked out when its node takes it)
            x.passStats = statsOf(k);
            x.parameterSetId = k;  // (each segment's own, as their rates differ)
        }
        QJsonObject sj = job;
        sj["name"] = qs(name) + QStringLiteral(" - segment %1 of %2").arg(k + 1).arg(n);
        sj["stems"] = 0;
        sj["settings"] = exportSettingsToJson(x);
        sj["group"] = qs(jobId);
        sj["segment"] = k + 1;
        sj["segments"] = n;
        if (settings.twoPass) {
            sj["pass"] = 2;
            sj["after"] = passes;
        }
        std::string err;
        if (!putJob(*fs, farm, segId, sj, proj, &err)) return undo(err);
        made.push_back(segId);
        after.append(qs(segId));
        ranges.append(QJsonArray{double(parts[size_t(k)].in), double(parts[size_t(k)].out)});
    }
    QJsonObject jj = job;
    jj["join"] = true;
    jj["segments"] = n;
    jj["after"] = after;
    jj["parts"] = ranges;
    if (!passes.isEmpty()) jj["passes"] = passes;
    std::string err;
    if (!putJob(*fs, farm, jobId, jj, proj, &err)) return undo(err);
    if (id) *id = jobId;
    return true;
}

namespace {

// A package's segments (each coding its share of the pictures) and the join that wraps them. `settingsFor` is given the
// codestreams' folder, the frames, the join's id and the number of segments; `extra` goes in every job.
bool submitPackage(const std::string& farm, const std::string& name, const Project& project, Id sequence, const char* kind,
                   const std::function<QJsonObject(const std::string&, int64_t, int64_t, const std::string&, int)>& settingsFor,
                   int64_t frames, const std::string& parent, const std::string& folderName, int segments, std::string* id,
                   std::string* error, const QJsonObject& extra, const FarmNeeds& needs, const FarmJobExtras* extras) {
    const Store fs = storeOf(farm);
    if (parent.empty()) return fail(error, "The job has no folder for the package");
    // (Its name taken already: refused now, not once every segment is coded.)
    if (QFileInfo::exists(QDir(qs(parent)).filePath(qs(folderName)))) return fail(error, "There is already a folder called " + folderName + " in " + parent);
    const int n = int(std::clamp<int64_t>(segments, 1, frames));
    const QByteArray proj = QByteArray::fromStdString(projectToJson(project));
    ExportSettings where;
    where.path = parent;  // (what the queue shows as its output)
    QJsonObject job{{"name", qs(name)},
                          {"sequence", QString::number(sequence)},
                          {"stems", 0},
                          {"package", kind},
                          {"settings", exportSettingsToJson(where)},
                          {"submittedBy", QSysInfo::machineHostName()},
                          {"submitted", qs(nowIso())},
                          {"version", 1}};
    for (auto it = extra.begin(); it != extra.end(); ++it) job[it.key()] = it.value();
    job = withExtras(job, needs, extras);
    const std::string jobId = newJobId();
    const char sep = parent.find('/') == std::string::npos && parent.find('\\') != std::string::npos ? '\\' : '/';
    const std::string folder = (parent.back() == sep ? parent : parent + sep) + ".montage-segments-" + jobId;
    std::vector<std::string> made;
    QJsonArray after, ranges;
    for (int k = 0; k < n; ++k) {
        const int64_t from = frames * k / n, to = frames * (k + 1) / n;
        const std::string segId = newJobId();
        QJsonObject sj = job;
        sj["name"] = qs(name) + QStringLiteral(" - segment %1 of %2").arg(k + 1).arg(n);
        sj["packageSettings"] = settingsFor(folder, from, to, jobId, n);
        sj["group"] = qs(jobId);
        sj["segment"] = k + 1;
        sj["segments"] = n;
        std::string err;
        if (!putJob(*fs, farm, segId, sj, proj, &err)) {
            for (const std::string& m : made) takeJobAway(*fs, m);
            return fail(error, err);
        }
        made.push_back(segId);
        after.append(qs(segId));
        ranges.append(QJsonArray{double(from), double(to)});
    }
    QJsonObject jj = job;
    jj["packageSettings"] = settingsFor(folder, 0, 0, jobId, n);
    jj["join"] = true;
    jj["segments"] = n;
    jj["after"] = after;
    jj["parts"] = ranges;
    std::string err;
    if (!putJob(*fs, farm, jobId, jj, proj, &err)) {
        for (const std::string& m : made) takeJobAway(*fs, m);
        return fail(error, err);
    }
    if (id) *id = jobId;
    return true;
}

}  // namespace

bool submitFarmImf(const std::string& farm, const std::string& name, const Project& project, Id sequence, const ImfSettings& settings,
                   const std::string& parent, int segments, std::string* id, std::string* error, const FarmJobExtras* extras) {
    if (!openFarm(farm, error)) return false;
    const Sequence* seq = project.findSequence(sequence);
    if (!seq) return fail(error, "The sequence no longer exists");
    if (settings.application != 2) return fail(error, "Only Application #2E masters are made on a render farm");
    if (!settings.supplementOf.empty()) return fail(error, "Supplemental packages are made in one go, beside the package they supplement");
    std::string why;
    const int64_t frames = imfCompositionFrames(*seq, settings, &why);
    if (frames <= 0) return fail(error, why);
    auto settingsFor = [&](const std::string& folder, int64_t from, int64_t to, const std::string&, int) {
        ImfSettings x = settings;
        x.codestreams = folder;
        x.codeFrom = from, x.codeTo = to;
        return imfToJson(x);
    };
    return submitPackage(farm, name, project, sequence, "imf", settingsFor, frames, parent, imfFolderName(settings), segments, id, error, {},
                         farmPackageNeeds(*seq, extras), extras);
}

bool submitFarmDcp(const std::string& farm, const std::string& name, const Project& project, Id sequence, const DcpSettings& settings,
                   const std::string& parent, int segments, std::string* id, std::string* error, const FarmJobExtras* extras) {
    if (!openFarm(farm, error)) return false;
    const Sequence* seq = project.findSequence(sequence);
    if (!seq) return fail(error, "The sequence no longer exists");
    if (settings.stereo && !seq->stereo3d) return fail(error, "The sequence is not stereoscopic (Sequence Settings: Stereoscopic 3D)");
    // (The DKDM is written by whichever node joins it: somewhere the sender reaches.)
    if (settings.encrypt && settings.dkdms.empty()) return fail(error, "An encrypted DCP made on a render farm needs a folder for its DKDM");
    const int64_t frames = dcpPackageFrames(*seq, settings);
    if (frames < dcpFrameRate(*seq, settings.fps)) return fail(error, "A DCP must last at least a second (cinema servers refuse shorter reels)");
    // An encrypted package's codestreams are sealed for the signer's leaf, so they are never in the clear in the farm's
    // folder. A coding node needs only that certificate; the join is made only by a node holding the chain itself (in
    // its own certificates folder, FarmNodeOptions::certificates), named in the jobs by the leaf's thumbprint. The chain
    // is never to be on the farm's share, where every node (and anyone reading it) would hold the key that opens the
    // codestreams and every DKDM made with it.
    std::string sealFor;
    QJsonObject extra;
    if (settings.encrypt) {
        dcp::CertificateChain chain;
        dcp::CertificateInfo leaf;
        std::string err;
        if (!dcp::securityAvailable()) return fail(error, "This build cannot encrypt (it has no OpenSSL)");
        const std::string certificates = settings.certificates.empty() ? dcp::signerFolder() : settings.certificates;
        for (const std::string& shared : {storeOf(farm)->folder(), parent})
            if (keyWithin(certificates, shared))
                return fail(error, "The certificates the package is signed with are in " + certificates +
                                       ", where every render node can read their key: keep them on the computers that join encrypted DCPs only");
        if (!dcp::signerCertificateChain(chain, &err, settings.certificates) || chain.empty() || !dcp::readCertificate(chain.certificates.back(), leaf, &err))
            return fail(error, "Cannot read the certificates the package is signed with: " + err);
        sealFor = chain.certificates.back();
        extra["signer"] = qs(leaf.thumbprint);
    }
    auto settingsFor = [&](const std::string& folder, int64_t from, int64_t to, const std::string& job, int n) {
        DcpSettings x = settings;
        x.codestreamCertificate = sealFor;
        x.codestreamJob = settings.encrypt ? job : std::string();
        x.codestreamSegments = settings.encrypt ? n : 0;
        x.codestreams = folder;
        x.codeFrom = from, x.codeTo = to;
        return dcpToJson(x);
    };
    return submitPackage(farm, name, project, sequence, "dcp", settingsFor, frames, parent, dcpFolderName(*seq, settings), segments, id, error,
                         extra, farmPackageNeeds(*seq, extras), extras);
}

QJsonObject imfSettingsToJson(const ImfSettings& s) { return imfToJson(s); }
bool imfSettingsFromJson(const QJsonObject& o, ImfSettings& s, std::string* error) { return imfFromJson(o, s, error); }
QJsonObject dcpSettingsToJson(const DcpSettings& s) { return dcpToJson(s); }
bool dcpSettingsFromJson(const QJsonObject& o, DcpSettings& s, std::string* error) { return dcpFromJson(o, s, error); }

std::vector<FarmJob> farmJobs(const std::string& farm) {
    std::vector<FarmJob> out;
    const Store fs = storeOf(farm);
    if (fs->server()) {
        // (A server's: the whole queue in one look, each job's small files with it, its project left out.)
        std::map<QString, std::map<QString, QByteArray>> files;
        for (FarmEntry& e : fs->tree(QStringLiteral("jobs"), 1 << 20, {QStringLiteral("project.json")})) {
            const qsizetype slash = e.path.indexOf('/');
            if (slash < 0 || e.folder) continue;
            const QString name = e.path.mid(slash + 1);
            if (name.contains('/')) continue;
            // (One too large to come with the rest is read on its own; one that cannot be is left out, not taken for empty.)
            QByteArray data = e.data;
            if (!e.whole && name != QLatin1String("project.json") && !fs->read(in(QStringLiteral("jobs"), e.path), &data)) continue;
            files[e.path.left(slash)][name] = data;
        }
        for (const auto& [id, f] : files) {
            if (id.startsWith('.') || !validId(ss(id)) || !f.count(QStringLiteral("job.json"))) continue;
            out.push_back(readJob(JobFiles{*fs, jobDir(ss(id)), &f}, ss(id)));
        }
        return out;
    }
    const QStringList ids = fs->list(QStringLiteral("jobs"), FarmStore::Kind::Folders);
    for (const QString& id : ids) {
        if (id.startsWith('.') || !validId(ss(id)) || !fs->exists(in(jobDir(ss(id)), "job.json"))) continue;
        out.push_back(readJob(*fs, ss(id)));
    }
    return out;
}

std::vector<FarmNodeInfo> farmNodes(const std::string& farm) {
    std::vector<FarmNodeInfo> out;
    const Store fs = storeOf(farm);
    for (const QString& f : fs->list(QStringLiteral("nodes"), FarmStore::Kind::Files)) {
        if (!f.endsWith(QLatin1String(".json"))) continue;
        const QString key = in(QStringLiteral("nodes"), f);
        const QJsonObject o = readJson(*fs, key);
        if (o.isEmpty()) continue;
        FarmNodeInfo n;
        n.name = ss(o.value("name").toString());
        n.host = ss(o.value("host").toString());
        n.state = ss(o.value("state").toString());
        n.job = ss(o.value("job").toString());
        n.updated = ss(o.value("updated").toString());
        n.beat = wholeNumber(o.value("beat").toDouble());
        const QJsonObject enc = o.value("encoders").toObject();
        for (auto it = enc.begin(); it != enc.end(); ++it) n.encoders[ss(it.key())] = ss(it.value().toString());
        n.signer = ss(o.value("signer").toString());
        n.limits = limitsFromJson(o.value("limits").toObject());
        n.written = fs->modified(key);
        out.push_back(std::move(n));
    }
    return out;
}

std::vector<FarmNodeInfo> farmNodesAnswering(const std::string& farm, int64_t staleMs) {
    const Store fs = storeOf(farm);
    int64_t now = fs->now();
    if (now <= 0) {
        // (A share's clock: the time it stamps a file written now.)
        const QString probe = QStringLiteral("nodes/.now-") + QString::number(QRandomGenerator::global()->generate64(), 16);
        if (fs->write(probe, {})) {
            now = fs->modified(probe);
            fs->remove(probe);
        }
    }
    std::vector<FarmNodeInfo> out;
    for (FarmNodeInfo& n : farmNodes(farm))
        if (n.state != "stopped" && (now <= 0 || now - n.written < staleMs)) out.push_back(std::move(n));
    return out;
}

bool cancelFarmJob(const std::string& farm, const std::string& id, std::string* error) {
    const Store fs = storeOf(farm);
    if (!jobExists(*fs, id)) return fail(error, "No job " + id);
    const FarmJob j = readJob(*fs, id);
    if (ended(j.state)) return fail(error, "The job has already ended");
    if (!fs->write(in(jobDir(id), "cancel"), QSysInfo::machineHostName().toUtf8())) return fail(error, "Cannot write in the render farm");
    if (j.join)
        for (const std::string& seg : groupIds(*fs, id))
            if (jobExists(*fs, seg) && !ended(readJob(*fs, seg).state)) fs->write(in(jobDir(seg), "cancel"), QSysInfo::machineHostName().toUtf8());
    return true;
}

bool retryFarmJob(const std::string& farm, const std::string& id, std::string* error) {
    const Store fs = storeOf(farm);
    if (!jobExists(*fs, id)) return fail(error, "No job " + id);
    const FarmJob j = readJob(*fs, id);
    if (j.state == FarmState::Rendering || j.state == FarmState::Waiting) return fail(error, "The job has not ended");
    const QString d = jobDir(id);
    // (The status first: without it and its claim the job waits.)
    // (A join's segments that did not end well wait again first, so it waits for them; one still stopping is waited
    // for, or it would end cancelled after the join waits again.)
    if (j.join)
        for (const std::string& seg : groupIds(*fs, id))
            if (jobExists(*fs, seg) && !ended(readJob(*fs, seg).state))
                return fail(error, "A segment of the job is still stopping: retry it once it has");
    if (j.join)
        for (const std::string& seg : groupIds(*fs, id))
            if (jobExists(*fs, seg))
                if (const FarmState st = readJob(*fs, seg).state; st == FarmState::Failed || st == FarmState::Cancelled) retryFarmJob(farm, seg);
    fs->remove(in(d, "failures"));
    fs->remove(in(d, "rechecks"));
    fs->remove(in(d, "cancel"));
    // (Told again when it ends again.)
    for (const QString& f : fs->list(d, FarmStore::Kind::Files))
        if (f.startsWith(QLatin1String("notified-"))) fs->remove(in(d, f));
    fs->remove(in(d, "status.json"));
    fs->remove(in(d, "claim"));
    return true;
}

bool removeFarmJob(const std::string& farm, const std::string& id, std::string* error) {
    const Store fs = storeOf(farm);
    if (!validId(id) || !fs->exists(jobDir(id))) return fail(error, "No job " + id);
    const FarmJob j = readJob(*fs, id);
    if (j.state == FarmState::Rendering) return fail(error, "The job is rendering: cancel it first");
    std::vector<std::string> segs;
    QString folder;
    if (j.join) {
        segs = groupIds(*fs, id);
        for (const std::string& seg : segs)
            if (jobExists(*fs, seg) && readJob(*fs, seg).state == FarmState::Rendering)
                return fail(error, "A segment of the job is rendering: cancel the job first");
        // Its segments' files, when their folder is reachable as the sender named it.
        const QJsonObject jj = readJson(*fs, in(jobDir(id), "job.json"));
        if (jj.contains("package")) {
            const QFileInfo codestreams(jj.value("packageSettings").toObject().value("codestreams").toString());
            if (codestreams.fileName().startsWith(QStringLiteral(".montage-segments-"))) folder = codestreams.absoluteFilePath();
        } else if (!segs.empty() && jobExists(*fs, segs.back())) {
            const QJsonObject sj = readJson(*fs, in(jobDir(segs.back()), "job.json"));
            const QFileInfo first(sj.value("settings").toObject().value("path").toString());
            if (first.dir().dirName().startsWith(QStringLiteral(".montage-segments-"))) folder = first.absolutePath();
        }
    }
    // (Renamed away first, the join before its segments, so no node claims any of them while they go.)
    if (!takeJobAway(*fs, id)) return fail(error, "Cannot remove the job");
    for (const std::string& seg : segs) takeJobAway(*fs, seg);
    if (!folder.isEmpty()) QDir(folder).removeRecursively();
    return true;
}

namespace {

// The kind an encoder belongs to, as a node's codecs may name it ("h264" takes libx264 and hw_h264).
std::string codecFamily(const std::string& codec) {
    if (codec == "libx264" || codec == "hw_h264") return "h264";
    if (codec == "libx265" || codec == "hw_hevc") return "hevc";
    if (codec == "prores_ks") return "prores";
    if (codec == "dnxhd") return "dnxhr";
    if (codec == "libsvtav1" || codec == "libaom-av1") return "av1";
    return codec;
}
std::string gb(double v) {
    char t[32];
    std::snprintf(t, sizeof t, "%.1f GB", v);
    return t;
}

bool webAddress(const std::string& url) {
    const QUrl u(qs(url));
    return u.isValid() && (u.scheme() == QLatin1String("http") || u.scheme() == QLatin1String("https")) && !u.host().isEmpty();
}

std::atomic<int> gNotifyMs{10000};

// One POST of `body` to `url`: its HTTP status, or -1 when it could not be sent. Within the notification time in all
// (an answer that trickles in is cut off then), and a redirect is followed only to the same scheme, host and port,
// never to another computer the farm's server or nodes can reach.
int postJson(const std::string& url, const QByteArray& body) {
    QEventLoop loop;  // (first: a node's own thread gets its event dispatcher with it)
    QNetworkAccessManager nam;
    const QUrl target(qs(url));
    QNetworkRequest rq{target};
    rq.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    rq.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Montage render farm"));
    const int ms = std::max(1, gNotifyMs.load());
    rq.setTransferTimeout(ms);
    rq.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    rq.setMaximumRedirectsAllowed(5);
    QNetworkReply* reply = nam.post(rq, body);
    auto portOf = [](const QUrl& u) { return u.port(u.scheme() == QLatin1String("https") ? 443 : 80); };
    QObject::connect(reply, &QNetworkReply::redirected, reply, [reply, target, portOf](const QUrl& to) {
        const QUrl next = target.resolved(to);
        if (next.scheme() == target.scheme() && next.host().compare(target.host(), Qt::CaseInsensitive) == 0 && portOf(next) == portOf(target))
            emit reply->redirectAllowed();
        else
            reply->abort();
    });
    QTimer whole;
    whole.setSingleShot(true);
    QObject::connect(&whole, &QTimer::timeout, reply, &QNetworkReply::abort);
    whole.start(ms);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    if (!reply->isFinished()) loop.exec();
    whole.stop();
    int status = reply->error() == QNetworkReply::OperationCanceledError ? 0 : reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 0) status = -1;
    delete reply;
    return status;
}

}  // namespace

void setFarmNotifyTimeout(int ms) { gNotifyMs = std::max(1, ms); }
int farmNotifyTimeout() { return gNotifyMs; }

bool farmNodeMayTake(const FarmLimits& limits, const FarmNeeds& needs, std::string* why) {
    if (!limits.codecs.empty() && !needs.codec.empty() &&
        std::none_of(limits.codecs.begin(), limits.codecs.end(), [&](const std::string& c) { return c == needs.codec || c == codecFamily(needs.codec); }))
        return fail(why, "it is coded with " + needs.codec + ", which the node does not take");
    if (limits.memoryGb > 0 && needs.memoryGb > limits.memoryGb + 1e-9)
        return fail(why, "it needs " + gb(needs.memoryGb) + " of memory, and the node takes jobs of up to " + gb(limits.memoryGb));
    if (needs.gpu && !limits.gpu) return fail(why, "it is drawn on the GPU, which the node keeps for other work");
    if (limits.projectLevel > 0 && needs.projectLevel > limits.projectLevel)
        return fail(why, "its project was saved by a newer version of Montage than the node's: update Montage there");
    return true;
}

std::string farmLimitsText(const FarmLimits& limits) {
    std::string codecs;
    for (const std::string& c : limits.codecs) codecs += (codecs.empty() ? "" : ", ") + c;
    return (codecs.empty() ? std::string("any codec") : codecs) + "; up to " + gb(limits.memoryGb) + (limits.gpu ? "; GPU" : "; no GPU");
}

FarmNeeds farmJobNeeds(const Sequence& seq, const ExportSettings& settings, const FarmJobExtras* extras) {
    FarmNeeds n;
    n.codec = settings.videoCodec;
    int w = 0, h = 0;
    codedPictureSize(seq, settings, w, h);
    // (pictures at 16 bits a channel with alpha: some 48 in flight through decoding, compositing and look-ahead)
    const double frame = double(std::max(w, 1)) * double(std::max(h, 1)) * 8;
    n.memoryGb = std::round((0.5 + frame * 48 / (1024.0 * 1024 * 1024)) * 10) / 10;
    n.gpu = settings.gpu;
    n.projectLevel = kProjectLevel;
    if (extras && extras->memoryGb > 0) n.memoryGb = extras->memoryGb;
    if (extras && extras->gpu) n.gpu = true;
    return n;
}

FarmNeeds farmPackageNeeds(const Sequence& seq, const FarmJobExtras* extras) {
    FarmNeeds n;
    n.codec = "jpeg2000";
    n.projectLevel = kProjectLevel;
    const double frame = double(std::max(seq.width, 1)) * double(std::max(seq.height, 1)) * 8;
    n.memoryGb = std::round((0.5 + frame * 32 / (1024.0 * 1024 * 1024)) * 10) / 10;
    if (extras && extras->memoryGb > 0) n.memoryGb = extras->memoryGb;
    if (extras && extras->gpu) n.gpu = true;
    return n;
}

std::string farmJobBlocked(const FarmJob& job, const std::vector<FarmNodeInfo>& answering) {
    if (job.state != FarmState::Waiting || answering.empty()) return {};
    std::vector<std::string> reasons;
    for (const FarmNodeInfo& n : answering) {
        std::string why;
        if (farmNodeMayTake(n.limits, job.needs, &why)) return {};
        if (std::find(reasons.begin(), reasons.end(), why) == reasons.end()) reasons.push_back(why);
    }
    std::string out = "no node answering may take it: ";
    for (size_t i = 0; i < reasons.size(); ++i) out += (i ? "; " : "") + reasons[i];
    return out;
}

FarmNotify farmNotifySettings(const std::string& farm) {
    const Store fs = storeOf(farm);
    const QJsonObject o = readJson(*fs, QStringLiteral("farm.json"));
    FarmNotify n;
    for (const QJsonValue& v : o.value("notify").toArray())
        if (webAddress(ss(v.toString()))) n.urls.push_back(ss(v.toString()));
    if (o.contains("stallSeconds")) n.stallSeconds = std::max(0, o.value("stallSeconds").toInt());
    return n;
}

bool setFarmNotifySettings(const std::string& farm, const FarmNotify& notify, std::string* error) {
    for (const std::string& u : notify.urls)
        if (!webAddress(u)) return fail(error, "Not a web address (http:// or https://): " + u);
    if (!openFarm(farm, error)) return false;
    const Store fs = storeOf(farm);
    QJsonObject o = readJson(*fs, QStringLiteral("farm.json"));
    QJsonArray urls;
    for (const std::string& u : notify.urls) urls.append(qs(u));
    o["notify"] = urls;
    o["stallSeconds"] = std::max(0, notify.stallSeconds);
    if (!writeJson(*fs, QStringLiteral("farm.json"), o)) return fail(error, "Cannot write the farm's settings");
    return true;
}

bool notifyFarmJob(const std::string& farm, const FarmJob& j, const std::string& event, const std::string& detail, const std::string& by) {
    const Store fs = storeOf(farm);
    if (!jobExists(*fs, j.id)) return false;
    std::vector<std::string> urls = farmNotifySettings(farm).urls;
    for (const QJsonValue& v : readJson(*fs, in(jobDir(j.id), "job.json")).value("notify").toArray())
        if (const std::string u = ss(v.toString()); webAddress(u) && std::find(urls.begin(), urls.end(), u) == urls.end()) urls.push_back(u);
    if (urls.empty()) return false;
    QJsonObject body{{"event", qs(event)},
                     {"job", qs(j.id)},
                     {"name", qs(j.name)},
                     {"output", qs(j.output)},
                     {"node", qs(j.node)},
                     {"by", qs(by)},
                     {"farm", qs(FarmStore::shown(farm))},
                     {"time", qs(nowIso())}};
    body[event == "failed" ? "error" : "reason"] = qs(detail);
    if (j.join) body["segments"] = j.segments;
    if (j.segment > 0) {
        body["join"] = qs(j.group);
        body["segment"] = j.segment;
    }
    // (Marked first: only the one that makes the mark sends it. A stall once for each claim, an ending once for each run.)
    const QString mark = event == "stalled"
                             ? QStringLiteral("notified-stalled-") +
                                   QString::fromLatin1(QCryptographicHash::hash(QByteArray::fromStdString(j.claim), QCryptographicHash::Sha1).toHex().left(16))
                             : QStringLiteral("notified-") + qs(event);
    const QByteArray sent = QJsonDocument(body).toJson(QJsonDocument::Compact);
    if (!fs->create(in(jobDir(j.id), mark), sent)) return false;
    QJsonArray results;
    for (const std::string& u : urls) {
        int status = -1;
        for (int tries = 0; tries < 3; ++tries) {
            if (tries) std::this_thread::sleep_for(std::chrono::milliseconds(tries == 1 ? 1000 : 3000));
            status = postJson(u, sent);
            if (status >= 200 && status < 300) break;
        }
        results.append(QJsonObject{{"url", qs(u)}, {"status", status}});
    }
    QJsonObject record = body;
    record["sent"] = results;
    fs->write(in(jobDir(j.id), mark), QJsonDocument(record).toJson(QJsonDocument::Compact));
    return true;
}

FarmWatcher::FarmWatcher(const FarmWatchOptions& options) : o_(options), beats_(options.staleMs) {}

int64_t FarmWatcher::look(const std::function<int64_t(int64_t)>& ageOf) {
    const Store fs = storeOf(o_.farm);
    int64_t started = 0;
    const int64_t serverNow = fs->server() ? fs->now(&started) : 0;
    // The farm out of reach: nothing judged now, and from the last whole look until it is back, nothing counts (no node
    // could write its heartbeat, nor anyone read it).
    auto unreachable = [&]() -> int64_t {
        if (!lostAt_) lostAt_ = lastLook_ ? lastLook_ : nowMs();
        return 0;
    };
    if (fs->server() ? serverNow <= 0 : fs->lost()) return unreachable();
    auto age = [&](const QString& key) -> int64_t {
        const int64_t written = fs->modified(key);
        if (written <= 0) return 0;
        int64_t a = ageOf ? ageOf(written) : serverNow > 0 ? std::max<int64_t>(0, serverNow - written) : 0;
        // (never older than the server's last start: a heartbeat could not be written while it was down)
        if (serverNow > 0 && started > 0) a = std::min(a, std::max<int64_t>(0, serverNow - started));
        return a;
    };
    auto log = [&](const std::string& s) {
        if (o_.log) o_.log(s);
    };
    const int64_t stallMs = int64_t(farmNotifySettings(o_.farm).stallSeconds) * 1000;
    const std::vector<FarmJob> jobs = farmJobs(o_.farm);
    if (fs->lost()) return unreachable();
    int64_t gone = 0;
    if (lostAt_) {
        gone = nowMs() - lostAt_;
        beats_.pause(gone);
        for (auto& [key, st] : still_)
            if (st.since > 0) st.since += gone;
        log("The farm " + FarmStore::shown(o_.farm) + " answers again: the " + std::to_string(gone / 1000) +
            " s it could not be reached do not count against any node");
        lostAt_ = 0;
    }
    lastLook_ = nowMs();
    std::set<std::string> seen;
    for (const FarmJob& j : jobs) {
        if (j.state != FarmState::Rendering) continue;
        // (Watched per claim: a job taken by another node is watched afresh.)
        // (A job first seen is as old as its status, or its claim when it has none yet.)
        const QString d = jobDir(j.id);
        const QString status = in(d, "status.json");
        const std::string key = j.id + "|" + j.claim;
        seen.insert(key);
        if (beats_.stale(key, j.beat, age(fs->exists(status) ? status : in(d, "claim")))) {
            if (reclaimFarmJob(o_.farm, j.id, j.claim)) {
                const std::string who = j.node.empty() ? std::string("a node") : j.node;
                log("Took back " + j.id + " from " + who + ", which stopped answering");
                notifyFarmJob(o_.farm, j, "stalled", "Its node (" + who + ") stopped answering: the job waits for another", o_.by);
            }
            beats_.forget(key);
            still_.erase(key);
            continue;
        }
        // (Its progress standing still while its node answers: told once, by whoever notices first.)
        Still& st = still_[key];
        if (st.progress != j.progress) {
            st.progress = j.progress;
            st.since = nowMs();
        } else if (stallMs > 0 && st.since > 0 && nowMs() - st.since >= stallMs) {
            st.since = 0;  // (looked at once)
            notifyFarmJob(o_.farm, j, "stalled",
                          "No progress for " + std::to_string(stallMs / 1000) + " s at " + std::to_string(int(j.progress * 100)) + "% on " + j.node, o_.by);
        }
    }
    for (auto it = still_.begin(); it != still_.end();) it = seen.count(it->first) ? std::next(it) : still_.erase(it);
    return gone;
}

void FarmHeartbeats::pause(int64_t ms) {
    const int64_t now = nowMs();
    for (auto& [key, s] : seen_) s.since = std::min(s.since + ms, now);
}

bool FarmHeartbeats::stale(const std::string& key, int64_t beat, int64_t age) {
    const int64_t now = nowMs();
    const auto [it, first] = seen_.try_emplace(key);
    Seen& s = it->second;
    if (first || s.beat != beat) {
        // (a beat that moved while watched is fresh; one never seen before is as old as its file)
        s.beat = beat;
        s.since = first ? now - std::max<int64_t>(0, age) : now;
    }
    return now - s.since >= ms_;
}

namespace {

// Takes a job's claim away when `token` holds it: read first (a claim another node holds by now is left where it is, or
// that node would find it gone and stop rendering), then renamed aside (only one rename succeeds), read again, and put
// back when another took the job in between (whose node also finds its claim aside meanwhile: Node::holds). Its status
// goes with it, so the job waits.
bool releaseClaim(FarmStore& fs, const QString& d, const std::string& token) {
    const QString claim = in(d, "claim");
    QByteArray held;
    if (!fs.read(claim, &held) || held != QByteArray::fromStdString(token)) return false;
    const QString aside = in(d, QStringLiteral(".claim-") + QString::number(QRandomGenerator::global()->generate64(), 16));
    if (!fs.rename(claim, aside)) return false;
    held.clear();
    fs.read(aside, &held);
    if (held != QByteArray::fromStdString(token)) {
        // (Another's: given back to it; when a node claimed the job meanwhile, that claim stands and this one goes.)
        if (!fs.rename(aside, claim)) fs.remove(aside);
        return false;
    }
    fs.remove(in(d, "status.json"));
    fs.remove(aside);
    return true;
}

}  // namespace

bool reclaimFarmJob(const std::string& farm, const std::string& id, const std::string& claim, std::string* error) {
    const Store fs = storeOf(farm);
    if (!validId(id) || readJob(*fs, id).state != FarmState::Rendering) return fail(error, "The job is not rendering");
    if (!releaseClaim(*fs, jobDir(id), claim)) return fail(error, "The job was taken back already, or another node has it now");
    return true;
}

namespace {

struct Node {
    const FarmNodeOptions& o;
    Store store;
    FarmStore& fs;
    std::string name, token;
    int64_t beat = 0;
    FarmHeartbeats watched;
    std::map<std::string, int64_t> leftFor;  // segments this node failed, left for other nodes until then (its clock)
    std::map<std::string, std::string> found;  // the hardware encoders found, by family and size
    std::string signer;             // the leaf thumbprint of the DCP signing chain this node joins with (ownSigner)
    int64_t signerRead = -1;        // when its files were last looked at (this node's clock)
    std::string signerFiles;        // their sizes and times then: the key is read again only once one has changed
    std::set<std::string> told;     // what was said once (a job left for other nodes)
    FarmLimits limits;              // what this node takes (its memory filled in)
    std::map<std::string, std::string> encoders;  // FarmNodeOptions::encoders, software ones with no GPU
    FarmWatcher watcher;

    static FarmWatchOptions watching(const FarmNodeOptions& o, const std::string& name) {
        FarmWatchOptions w;
        w.farm = o.farm;
        w.staleMs = o.staleMs;
        w.log = o.log;
        w.by = "node " + name;
        return w;
    }
    static std::string nameOf(const FarmNodeOptions& o) {
        const std::string n = o.name.empty() ? ss(QSysInfo::machineHostName()) : o.name;
        return n.empty() ? std::string("node") : n;
    }
    explicit Node(const FarmNodeOptions& options)
        : o(options), store(storeOf(options.farm)), fs(*store), name(nameOf(options)), watched(options.staleMs), watcher(watching(options, name)) {
        token = name + "-" + std::to_string(QRandomGenerator::global()->generate64());
        limits = o.limits;
        if (limits.memoryGb <= 0) limits.memoryGb = farmMemoryGb();
        if (limits.projectLevel <= 0) limits.projectLevel = kProjectLevel;
        encoders = o.encoders;
        // (A node kept off its GPU codes the hardware families in software, and says so: segments match by it.)
        if (!limits.gpu) {
            encoders.try_emplace("h264", "libx264");
            encoders.try_emplace("hevc", "libx265");
        }
    }
    void log(const std::string& s) const {
        if (o.log) o.log(s);
    }
    bool stopped() const { return o.stopped && o.stopped(); }
    // Whether the job may write `path` here: within one of this node's output folders (as the file system sees them,
    // through links), or anywhere when it names none. `why` says what was refused, and where it may write.
    bool mayWrite(const std::string& path, std::string* why) const {
        if (o.outputs.empty() || path.empty()) return true;
        std::string folders;
        for (const std::string& f : o.outputs) {
            if (reallyWithin(path, f)) return true;
            folders += (folders.empty() ? "" : ", ") + f;
        }
        return fail(why, "The job writes " + path + ", outside the folders node " + name + " writes in (" + folders +
                             "): send it with its output there, or give the node that folder (--output-folder)");
    }
    QString nodeFile() const {
        QString safe = qs(name);
        for (QChar& c : safe)
            if (!(c.isLetterOrNumber() || c == '-' || c == '_' || c == '.')) c = '_';
        return QStringLiteral("nodes/") + safe + QStringLiteral(".json");
    }
    void heartbeat(const char* state, const std::string& job = {}) {
        QJsonObject enc;
        for (const char* family : {"h264", "hevc"}) {
            Sequence hd;
            hd.width = 1920, hd.height = 1080, hd.fps = {25, 1};
            ExportSettings x;
            x.videoCodec = std::string("hw_") + family;
            enc[family] = qs(encoderFor(x, hd));
        }
        writeJson(fs, nodeFile(), QJsonObject{{"name", qs(name)},
                                          {"host", QSysInfo::machineHostName()},
                                          {"state", state},
                                          {"job", qs(job)},
                                          {"updated", qs(nowIso())},
                                          {"beat", double(++beat)},
                                          {"encoders", enc},
                                          {"signer", qs(ownSigner())},
                                          {"limits", limitsToJson(limits)}});
    }
    void tellOnce(const std::string& key, const std::string& line) {
        if (told.insert(key).second) log(line);
    }
    // How long before this node's own heartbeat (written each time it looks for work, and while it renders) a file on
    // the share was written, both by the clock that stamps the share's files: how old a heartbeat or lock seen for the
    // first time is (FarmHeartbeats). 0 when either time cannot be read.
    // (A server's files are stamped by its own clock, which it says.)
    int64_t ageOf(int64_t written) const {
        int64_t started = 0;
        const int64_t own = fs.server() ? fs.now(&started) : fs.modified(nodeFile());
        if (own <= 0 || written <= 0) return 0;
        // (Never older than the server's last start: nothing could be written while it was down.)
        return std::max<int64_t>(0, own - std::max(written, started));
    }
    int64_t ageOf(const QString& file) const {
        const int64_t at = fs.modified(file);
        return at > 0 ? ageOf(at) : 0;
    }
    // The leaf thumbprint of the signing chain in this node's certificates folder, "" with none there (never made here:
    // a chain made on the spot could open nothing sealed for the sender's), or with one that cannot open what is sealed
    // for its leaf (a file missing or unreadable, or a key that is not the leaf's). Its files looked at every ten
    // seconds, and the chain read again (the private key with it) only when one of them has changed.
    std::string ownSigner() {
        if (signerRead >= 0 && nowMs() - signerRead < 10000) return signer;
        signerRead = nowMs();
        const QDir dir(qs(certificatesFolder()));
        std::string files;
        for (const char* file : {"root.pem", "intermediate.pem", "leaf.pem", "leaf.key"}) {
            const QFileInfo f(dir.filePath(QString::fromLatin1(file)));
            files += f.exists() ? std::to_string((long long)f.size()) + '@' + std::to_string((long long)f.lastModified().toMSecsSinceEpoch()) : "-";
            files += ';';
        }
        if (files == signerFiles) return signer;
        signerFiles = files;
        signer.clear();
        if (!dcp::securityAvailable()) return signer;
        dcp::CertificateChain chain;
        dcp::CertificateInfo info;
        std::string why;
        if (!QFileInfo::exists(dir.filePath(QStringLiteral("leaf.pem")))) return signer;  // (none: nothing to say)
        if (dcp::signerCertificateChain(chain, &why, certificatesFolder(), false) && dcp::chainKeyMatches(chain, &why) &&
            dcp::readCertificate(chain.certificates.back(), info, &why))
            signer = info.thumbprint;
        else
            tellOnce("chain|" + why, "The DCP signing chain in " + certificatesFolder() + " cannot be used, so this node joins no encrypted DCP: " + why);
        dcp::cleanse(chain.privateKey.data(), chain.privateKey.size());
        return signer;
    }
    std::string certificatesFolder() const { return o.certificates.empty() ? dcp::signerFolder() : o.certificates; }
    // An encrypted DCP's join is taken only by a node holding the chain its codestreams were sealed for, and its
    // segments are coded only while such a node answers (this one or another), so none is coded for a join no node can
    // make. Those left wait, said once in the node's log.
    bool maySeal(const FarmJob& j) {
        const std::string mine = ownSigner();
        if (mine == j.signer) return true;
        if (j.join) {
            tellOnce(j.id, "Left the join of " + j.id + " for a node holding the certificates it is signed with (this node's --certificates holds others or none)");
            return false;
        }
        for (const FarmNodeInfo& n : farmNodes(o.farm)) {
            if (n.name == name || n.state == "stopped" || watched.stale("node|" + n.name, n.beat, ageOf(n.written))) continue;
            if (n.signer == j.signer) return true;
        }
        tellOnce(j.group, "The segments of " + j.group +
                              " wait: no node holding the certificates the package is signed with is answering, and only such a node can join it "
                              "(start one with them in its --certificates folder)");
        return false;
    }
    // The encoder this node codes a hardware export of `seq` with: the export's own choice (exportHwEncoder), asked
    // once for each picture.
    std::string encoderFor(const ExportSettings& st, const Sequence& seq) {
        const std::string family = st.videoCodec == "hw_hevc" ? "hevc" : "h264";
        if (const auto it = encoders.find(family); it != encoders.end()) return it->second;
        int w = 0, h = 0;
        codedPictureSize(seq, st, w, h);
        const std::string key = family + " " + std::to_string(w) + "x" + std::to_string(h) + "@" + std::to_string(seq.fps.num) + "/" +
                                std::to_string(seq.fps.den);
        if (const auto it = found.find(key); it != found.end()) return it->second;
        return found[key] = exportHwEncoder(seq, st);
    }
    // Whether this node may take a segment of a hardware-encoded export: its kind pinned to the export's join by the
    // first node that takes one (a file only one creation of succeeds), the others taking them only with that kind.
    // When no node coding with the pinned kind answers any more, the pin passes to this node if none of the segments
    // was coded with it yet; else the segment cannot be coded to match the others, and `stranded` says why. `pinned`
    // gets the kind the segment is to be coded with, checked again once it is claimed (pinHolds).
    bool mayCodeSegment(const FarmJob& j, std::string* stranded, std::string* pinned) {
        if (j.segment <= 0 || j.group.empty()) return true;
        ExportSettings st;
        const QJsonObject job = readJson(fs, in(jobDir(j.id), "job.json"));
        if (!exportSettingsFromJson(job.value("settings").toObject(), st)) return true;  // (failed when rendered, saying why)
        if (st.videoCodec != "hw_h264" && st.videoCodec != "hw_hevc") return true;
        // (The sequence's picture as the export codes it, sent with the job: its size, rate and stereoscopy.)
        const QJsonArray pic = job.value("picture").toArray();
        auto at = [&](int i, int otherwise) { return pic.size() >= 4 && pic.at(i).toInt() > 0 ? pic.at(i).toInt() : otherwise; };
        Sequence seq;
        seq.width = at(0, 1920), seq.height = at(1, 1080), seq.fps = {at(2, 25), at(3, 1)};
        seq.stereo3d = pic.size() >= 5 && pic.at(4).toBool();
        const std::string family = st.videoCodec.substr(3);
        const std::string mine = encoderFor(st, seq);
        if (pinned) *pinned = mine;
        const QString pin = in(jobDir(j.group), "encoder");
        auto pinIt = [&] {
            if (!fs.create(pin, QByteArray::fromStdString(mine))) return false;
            log("Segments of " + j.group + " are coded with " + mine);
            return true;
        };
        if (pinIt()) return true;
        auto readPin = [&] {
            QByteArray kind;
            for (int tries = 0; tries < 20 && kind.isEmpty(); ++tries) {  // (another node's, being written)
                fs.read(pin, &kind);
                if (kind.isEmpty()) std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
            return kind;
        };
        const QByteArray kind = readPin();
        if (kind.isEmpty()) return false;
        if (kind == QByteArray::fromStdString(mine)) return true;
        // Another kind's: left to the nodes with it while one answers.
        const std::string was = ss(QString::fromUtf8(kind));
        for (const FarmNodeInfo& n : farmNodes(o.farm)) {
            if (n.name == name || n.state == "stopped" || watched.stale("node|" + n.name, n.beat, ageOf(n.written))) continue;
            if (const auto e = n.encoders.find(family); e != n.encoders.end() && e->second == was) return false;
        }
        // None does: taken over under a lock only one node makes. A node coding a segment claims it first and only then
        // looks for the lock and the pin (pinHolds), and this looks for claims only once it holds the lock, so either this
        // sees that claim and leaves the pin, or that node sees the lock or the new pin and gives its segment back: two
        // kinds never code one export. A lock left by a node that stopped holding it goes once seen unchanged that long.
        // (Each lock its own: this node's token and a number of its own, so one this node makes again is watched afresh.)
        const QString lock = pin + QStringLiteral(".lock");
        const QByteArray me = QByteArray::fromStdString(token + "-" + std::to_string(QRandomGenerator::global()->generate64()));
        if (!fs.create(lock, me)) {
            pinLocked(j.group);  // (another node's, or one left)
            return false;
        }
        auto unlock = [&] {
            QByteArray held;
            const bool ours = fs.read(lock, &held) && held == me;
            // (on Windows a file another node is reading cannot go for that moment: tried again)
            for (int tries = 0; ours && tries < 20 && !fs.remove(lock) && fs.exists(lock); ++tries)
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
        };
        // (Read again under the lock: another node may have taken it over just before.)
        if (readPin() != kind) return unlock(), false;
        // Its segments being coded are waited for (a silent node's are taken back); with one coded already, none can
        // match it.
        bool coded = false;
        for (const std::string& seg : segmentIds(fs, j.group)) {
            if (!jobExists(fs, seg)) continue;
            const FarmState state = readJob(fs, seg).state;  // (claimed with no status yet counts as rendering)
            if (state == FarmState::Rendering) return unlock(), false;
            coded |= state == FarmState::Done;
        }
        if (coded) {
            unlock();
            if (stranded)
                *stranded = "The export's other segments were coded with " + was + ", and no node coding with it is answering: start one, then retry the job";
            return false;
        }
        // (Still this node's lock: one judged left by a stopped node, wrongly, and replaced meanwhile is not.)
        {
            QByteArray held;
            if (!fs.read(lock, &held) || held != me) return unlock(), false;
        }
        const bool taken = fs.write(pin, QByteArray::fromStdString(mine));
        unlock();
        if (taken) log("No node coding with " + was + " answers: segments of " + j.group + " are coded with " + mine);
        return taken;
    }
    // Whether a node is taking the pin of `group` over (its lock). A lock left by a node that stopped while holding it
    // goes once it is as old as a silent node's job is taken back at (still locked this time): that one lock, by what
    // it holds and when it was written, watched here or older than this node's heartbeat by that much. It is renamed
    // aside first (only one rename succeeds) and goes only when that is the lock judged left; another (made meanwhile,
    // after another node took the old one away) is put back, or, when yet another was made meanwhile, its node finds it
    // gone before it changes the pin.
    bool pinLocked(const std::string& group) {
        const QString d = jobDir(group);
        const QString lock = in(d, "encoder.lock");
        QByteArray held;
        if (!fs.read(lock, &held)) return fs.exists(lock);
        const int64_t at = fs.modified(lock);
        const std::string key = "lock|" + group + "|" + held.toStdString() + "|" + std::to_string(at);
        if (!watched.stale(key, 0, at > 0 ? ageOf(at) : 0)) return true;
        watched.forget(key);
        const QString aside = in(d, QStringLiteral(".encoder.lock-") + QString::number(QRandomGenerator::global()->generate64(), 16));
        if (!fs.rename(lock, aside)) return true;  // (gone meanwhile, or open on Windows: looked at again next time)
        QByteArray was;
        fs.read(aside, &was);
        if (was == held && fs.modified(aside) == at) {
            fs.remove(aside);
            log("Removed the encoder lock of " + group + ", left by a node that stopped");
        } else if (!fs.rename(aside, lock)) {
            fs.remove(aside);
        }
        return true;
    }
    // Whether a hardware-encoded segment just claimed is still to be coded with `kind`: no node taking the pin over
    // (its lock) and the pin still `kind`, looked for in that order (mayCodeSegment).
    bool pinHolds(const std::string& group, const std::string& kind) {
        if (pinLocked(group)) return false;
        QByteArray held;
        return fs.read(in(jobDir(group), "encoder"), &held) && held == QByteArray::fromStdString(kind);
    }
    // Whether this node still holds the job's claim (another may have taken it back while this one was silent). Its
    // claim counts while another node has it aside for a moment, checking whether it was the stale one. While the farm
    // cannot be reached the claim is not known to be lost, so it counts (the render goes on, and is asked about again
    // once the farm answers), and `unread` is set: nothing may be put in place or written on that. (Asked here, by whoever
    // reads the claim: a share asked again a moment later may be back, with the job another node's by now.)
    bool holds(const QString& d, bool* unread = nullptr) const {
        if (unread) *unread = false;
        auto away = [&] {
            if (!fs.lost()) return false;
            if (unread) *unread = true;
            return true;
        };
        const QString claim = in(d, "claim");
        auto mine = [&](const QString& key) {
            QByteArray held;
            return fs.read(key, &held) && held == QByteArray::fromStdString(token);
        };
        if (mine(claim)) return true;
        if (away()) return true;  // (not read: the farm out of reach)
        if (fs.exists(claim)) {
            // Another node's, unless the read before failed as the farm came back: read again.
            QByteArray held;
            if (fs.read(claim, &held)) return held == QByteArray::fromStdString(token);
            return away();
        }
        if (away()) return true;
        // No claim: one aside holding this node's token counts while there is still none (a claim made meanwhile is
        // another's, and wins); the claim is read again after, as it may have been put back while looking.
        const QStringList files = fs.list(d, FarmStore::Kind::Files);
        if (away()) return true;
        for (const QString& f : files)
            if (f.startsWith(QLatin1String(".claim-")) && mine(in(d, f))) {
                if (fs.exists(claim)) return mine(claim) || away();
                away();
                return true;
            }
        return mine(claim) || away();
    }

    // While the farm cannot be reached, what a finished render still has to ask or write waits for it: whether to stop
    // waiting (this node stopping, or, one that ends when out of work, after ten minutes).
    bool waitedEnough(int64_t since) const { return stopped() || (o.once && nowMs() - since > 10 * 60 * 1000); }
    // Whether a finished render may be put in place (or a job gone on with after the farm was away): the job's claim read
    // from the farm and this node's. False too when the farm never answered (`away`): then nothing may be put in place,
    // nor said of the job. `waiting`: what waits for the farm, as the log says it.
    bool mayPlace(const QString& d, const std::string& waiting, bool* away) {
        bool said = false;
        for (const int64_t since = nowMs();;) {
            bool unread = false;
            const bool held = holds(d, &unread);
            if (!unread) return held;
            if (waitedEnough(since)) return *away = true, false;
            if (!said) log("The farm " + FarmStore::shown(o.farm) + " cannot be reached: " + waiting + " waits for it");
            said = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    }
    // What a claimed job needs to find on the farm: `found` looks for it. What a look does not find while the farm cannot
    // be reached is not known to be missing, so it is waited for (`waited`) as a finished render is, and with the farm
    // answering it is looked for a few times more before it counts as missing: the farm may have come back between the
    // look and the question.
    enum class Look { Found, Missing, Away };
    template <class F> Look look(const std::string& id, const F& found, bool* waited) {
        const int64_t since = nowMs();
        bool said = false;
        for (int tries = 0;;) {
            if (found()) return Look::Found;
            // (asked with a question of its own: a farm server's store knows of the last one alone)
            fs.exists(QStringLiteral("jobs"));
            if (fs.lost()) {
                if (waitedEnough(since)) return Look::Away;
                if (!said) log("The farm " + FarmStore::shown(o.farm) + " cannot be reached: " + id + " waits for it");
                *waited = said = true;
                tries = 0;
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            } else if (++tries >= 4) {
                return Look::Missing;
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
    }

    // Jobs whose node stopped answering wait again (and are told as stalled, once).
    // (What this node watches itself, other nodes' heartbeats and encoder locks, is not aged by an outage either.)
    void takeBackStale() {
        if (const int64_t gone = watcher.look([this](int64_t written) { return ageOf(written); }); gone > 0) watched.pause(gone);
    }

    // Jobs this node's last run left claimed (it ended without giving them back: stopped by force, its computer
    // restarted), handed back at once rather than once a watcher finds them silent. A claim is this node's when its
    // token is this node's name and a number; only those whose heartbeat stays still for two seconds go, so a second
    // node wrongly given the same name keeps the job it is rendering.
    // The same for a job of this run it could not hand back when it meant to (giveBack).
    std::vector<FarmJob> leftovers;  // those still to hand back
    // Hands back the job this node holds: at once, else each time this node looks for work until it is (or is another's).
    bool giveBack(const std::string& id) {
        if (releaseClaim(fs, jobDir(id), token)) return true;
        FarmJob held;
        held.id = id;
        held.claim = token;
        leftovers.push_back(held);
        return false;
    }
    // The same, as the log says it.
    std::string gaveBack(const std::string& id) { return giveBack(id) ? "Gave back " + id : "Could not give back " + id + " yet"; }
    void findLeftovers() {
        auto leftover = [&](const std::string& claim) {
            const std::string mine = name + "-";
            if (claim.size() <= mine.size() || claim.compare(0, mine.size(), mine) != 0 || claim == token) return false;
            return std::all_of(claim.begin() + long(mine.size()), claim.end(), [](char c) { return c >= '0' && c <= '9'; });
        };
        for (const FarmJob& j : farmJobs(o.farm))
            if (j.state == FarmState::Rendering && leftover(j.claim)) leftovers.push_back(j);
        if (leftovers.empty()) return;
        for (int waited = 0; waited < 2000 && !stopped(); waited += 100) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        giveBackLeftovers();
    }
    // (Tried again each time this node looks for work: on Windows, and on a share, a file another program has open that
    // moment can be neither read nor renamed, and a job tried once stayed rendering for the minute after which its node
    // counts as gone.)
    void giveBackLeftovers() {
        std::vector<FarmJob> still;
        for (const FarmJob& j : leftovers) {
            const FarmJob now = readJob(fs, j.id);
            const bool gone = now.claim.empty() ? !jobExists(fs, j.id) || !fs.exists(in(jobDir(j.id), "claim")) : now.claim != j.claim;
            if (gone && fs.lost()) {  // (not seen: the farm out of reach)
                still.push_back(j);
                continue;
            }
            if (gone) continue;  // (given back, or another's)
            const bool own = j.claim == token;  // (this run's, which renders nothing while it looks for work)
            if ((!own && now.beat > j.beat) || ended(now.state)) continue;  // (a node of this name renders it, or it ended)
            if (now.claim == j.claim && (own || now.beat == j.beat) && releaseClaim(fs, jobDir(j.id), j.claim))
                log("Gave back " + j.id + (own ? ", which it could not before" : ", left rendering by this node's last run"));
            else
                still.push_back(j);
        }
        leftovers = std::move(still);
    }

    // Claims the oldest waiting job this node may take; its id, or "".
    std::string claim() {
        for (const FarmJob& j : farmJobs(o.farm)) {
            if (j.state != FarmState::Waiting || j.cancelRequested) continue;
            if (const auto it = leftFor.find(j.id); it != leftFor.end() && nowMs() < it->second) continue;
            // (Beyond this node's limits: left for a node that may take it, said once.)
            if (std::string why; !farmNodeMayTake(limits, j.needs, &why)) {
                tellOnce("limits|" + j.id, "Left " + j.id + " for another node: " + why);
                continue;
            }
            // (A join waits for its segments to end, well or not: taken then, it says which did not; a second pass for
            // every first pass likewise.)
            if (j.join || j.pass == 2) {
                const std::vector<std::string> segs = segmentIds(fs, j.id);
                if (std::any_of(segs.begin(), segs.end(), [&](const std::string& seg) { return jobExists(fs, seg) && !ended(readJob(fs, seg).state); }))
                    continue;
            }
            // (An encrypted DCP's: its join only on a node holding the signer's chain, its segments only while one answers.)
            if (!j.signer.empty() && !maySeal(j)) continue;
            std::string stranded, pinned;
            if (!mayCodeSegment(j, &stranded, &pinned) && stranded.empty()) continue;
            const QString d = jobDir(j.id);
            if (!fs.create(in(d, "claim"), QByteArray::fromStdString(token))) continue;  // (another node's)
            // Ends the job as it is. When the farm takes no more, it is given back, or it would stay this node's, silent.
            auto end = [&](const char* state, const std::string& why, const std::string& how) {
                if (writeJson(fs, in(d, "status.json"), QJsonObject{{"state", state}, {"node", qs(name)}, {"error", qs(why)}, {"finished", qs(nowIso())}})) return true;
                const std::string back = gaveBack(j.id);
                tellOnce("not ended|" + back, "Could not write in the render farm that " + j.id + " " + how + ". " + back);
                return false;
            };
            // (A hardware-encoded segment, claimed: given back when the pin was taken over meanwhile.)
            if (stranded.empty() && !pinned.empty() && !pinHolds(j.group, pinned)) {
                const bool back = giveBack(j.id);
                tellOnce((back ? "gave back|" : "not given back|") + j.group, (back ? "Gave back " + j.id : "Could not give back " + j.id + " yet") +
                                                                                  ": the encoder its export is coded with was being changed");
                continue;
            }
            // (A segment no node can code to match the others: it fails, and so its join, saying why.)
            if (!stranded.empty()) {
                if (end("failed", stranded, "failed (" + stranded + ")")) log("Failed " + j.id + ": " + stranded);
                continue;
            }
            // (Cancelled between the look and the claim: ended here.)
            if (fs.exists(in(d, "cancel"))) {
                end("cancelled", "Cancelled", "was cancelled");
                continue;
            }
            return j.id;
        }
        return {};
    }

    // Renders a claimed job; whether it ended (false: given back, this node stopping or losing it).
    bool render(const std::string& id) {
        const QString d = jobDir(id);
        const std::string started = nowIso();
        int64_t jobBeat = 0;
        auto status = [&](const char* state, double progress, const std::string& error = {}, const std::string& encoder = {}, bool* away = nullptr) {
            QJsonObject s{{"state", state}, {"progress", progress}, {"node", qs(name)}, {"started", qs(started)}, {"beat", double(++jobBeat)}};
            if (!error.empty()) s["error"] = qs(error);
            if (!encoder.empty()) s["encoder"] = qs(encoder);
            if (std::string(state) != "rendering") s["finished"] = qs(nowIso());
            // (never on a claim that was not read: another node may have the job by now, and have said more of it)
            bool unread = false;
            const bool written = holds(d, &unread) && !unread && writeJson(fs, in(d, "status.json"), s);
            if (away) *away = !written && (unread || fs.lost());
            return written;
        };
        // An ending written until it is (a share busy for a moment, or the farm out of reach for as long as it is), as
        // long as the job is this node's. Given up as soon as this node is to stop with the farm still out of reach: the
        // job is then said to be left (`unsaid`), as nothing is known of it.
        bool unsaid = false;
        auto finish = [&](const char* state, double progress, const std::string& error = {}, const std::string& encoder = {}) {
            const int64_t since = nowMs();
            bool waiting = false;
            for (int tries = 0; tries < 40 && holds(d);) {
                bool away = false;
                if (status(state, progress, error, encoder, &away)) return true;
                if (!away) ++tries;
                else if (waitedEnough(since)) return unsaid = true, false;
                else if (!waiting) log("The farm " + FarmStore::shown(o.farm) + " cannot be reached: how " + id + " ended is told once it is"), waiting = true;
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
            }
            return false;
        };
        auto leftUnsaid = [&](const std::string& how) {
            log("Gave up " + id + ", " + how + ": the farm could not be reached to say so. It is taken up again once it is");
            return false;
        };
        // What a segment or a first pass measured, written as its ending is. False when it could not be: `err` then says
        // so; or the job is another node's by now (`gone`: its own measure stands); or, the farm still out of reach, `away`
        // is set (nothing is known of the job, so nothing is said of it).
        auto record = [&](const char* file, const QJsonObject& o, bool* away, bool* gone) {
            for (const int64_t since = nowMs();;) {
                bool unread = false;
                if (!holds(d, &unread)) return *gone = true, false;
                if (!unread && writeJson(fs, in(d, file), o)) return true;
                if (!unread && !fs.lost()) return false;
                if (waitedEnough(since)) return *away = true, false;
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }
        };
        auto lostIt = [&] {
            log("Lost " + id + " (taken back by another node)");
            return false;
        };
        // An ending that could not be written, with the farm answering: the job is another node's by now, or the farm takes
        // no more (its disk full) and it stays this node's until it is taken back for its silence, and is rendered again.
        auto untold = [&](const std::string& how) {
            if (!holds(d)) return lostIt();
            log("Could not write in the render farm that " + id + " " + how + ": it is taken up again once it is taken back from this node");
            return false;
        };
        int segment = 0;
        // Its ending told to those the farm and the job name (a segment's through its join), once.
        auto told = [&](const char* event, const std::string& error = {}) {
            if (segment > 0) return;
            notifyFarmJob(o.farm, readJob(fs, id), event, error, "node " + name);
        };
        auto failJob = [&](const std::string& e) {
            // A segment is tried again on its own (twice), by whichever node is free. (All of it with the farm answering:
            // while it does not, no cancel and no failure is seen, and the claim stays.)
            bool again = segment > 0, counted = false, released = false;
            for (int tries = 0; again && tries < 20; ++tries) {
                bool away = false;
                if (!mayPlace(d, "how " + id + " failed", &away)) return away ? leftUnsaid("which failed (" + e + ")") : lostIt();
                const int failures = jobCount(fs, d, "failures");
                if (fs.exists(in(d, "cancel")) || (!counted && failures >= 2)) {
                    again = false;
                    break;
                }
                if (fs.lost()) continue;
                if (!counted && !(counted = setJobCount(fs, d, "failures", failures + 1)) && fs.lost()) continue;
                counted = true;
                if ((released = releaseClaim(fs, d, token))) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            if (again) {
                released = released || giveBack(id);
                // (Left a while for another node, as the failure may be this computer's: a node working alone, or
                // ending when out of work, tries it again itself.)
                if (!o.once) leftFor[id] = nowMs() + std::max<int64_t>(4 * o.pollMs, 15000);
                log("Segment " + id + " failed (" + e + "): " +
                    (released ? "it waits to be rendered again" : "it could not be given back yet, and waits to be rendered again once it is"));
                return false;
            }
            const bool said = finish("failed", 0, e);
            if (unsaid) return leftUnsaid("which failed (" + e + ")");
            if (!said) return untold("failed (" + e + ")");
            log("Failed " + id + ": " + e);
            told("failed", e);
            return true;
        };
        // What the job needs of the farm, looked for (Node::look). When it had to be waited for, the job is gone on with only
        // if it is still this node's. False: not there, or why this node leaves the job (`left`); `without` ends it then.
        enum class Left { No, Away, Lost } left = Left::No;
        auto find = [&](const auto& found) {
            for (;;) {
                bool waited = false, away = false;
                const Look seen = look(id, found, &waited);
                if (seen == Look::Away) return left = Left::Away, false;
                if (!waited) return seen == Look::Found;
                if (!mayPlace(d, id, &away)) return left = away ? Left::Away : Left::Lost, false;
                status("rendering", 0);
                if (seen == Look::Found) return true;
            }
        };
        auto without = [&](const std::string& why) {
            if (left == Left::Away) return leftUnsaid("not rendered");
            return left == Left::Lost ? lostIt() : failJob(why);
        };
        // (A join or a second pass taken while what it waits for could not be seen: it waits on.)
        auto tooSoon = [&](const std::string& which) {
            log(gaveBack(id) + ": " + which + " has not ended");
            return false;
        };
        auto findJson = [&](const QString& key, QJsonObject& o) {
            return find([&] { return !(o = readJson(fs, key)).isEmpty(); });
        };
        QJsonObject job;
        if (!findJson(in(d, "job.json"), job)) return without("Cannot read the job");
        segment = job.value("segment").toInt();
        const bool join = job.value("join").toBool();
        const int pass = job.value("pass").toInt();
        log("Rendering " + id + " (" + ss(job.value("name").toString()) + ")");
        heartbeat("rendering", id);
        status("rendering", 0);
        ExportSettings st;
        std::string err;
        if (!exportSettingsFromJson(job.value("settings").toObject(), st, &err)) return failJob(err);
        // A package's segment or join: its settings (the codestreams' folder, and which frames a segment codes).
        const std::string package = ss(job.value("package").toString());
        ImfSettings imf;
        DcpSettings dcp;
        if (package == "imf" ? !imfFromJson(job.value("packageSettings").toObject(), imf, &err)
                             : package == "dcp" && !dcpFromJson(job.value("packageSettings").toObject(), dcp, &err))
            return failJob(err);
        if (!package.empty() && package != "imf" && package != "dcp") return failJob("The job's package is IMF or DCP, not " + package);
        // The project with every path in it mapped (media, proxies, LUTs, pictures), then the output's.
        QJsonDocument doc;
        if (!find([&] {
                QByteArray data;
                return fs.read(in(d, "project.json"), &data) && (doc = QJsonDocument::fromJson(data)).isObject();
            }))
            return without("Cannot read the job's project");
        if (!o.maps.empty()) {
            std::function<QJsonValue(const QJsonValue&)> map = [&](const QJsonValue& v) -> QJsonValue {
                if (v.isString()) return qs(mapFarmPath(ss(v.toString()), o.maps));
                if (v.isArray()) {
                    QJsonArray a;
                    for (const QJsonValue& x : v.toArray()) a.append(map(x));
                    return a;
                }
                if (v.isObject()) {
                    QJsonObject ob = v.toObject();
                    for (auto it = ob.begin(); it != ob.end(); ++it) *it = map(*it);
                    return ob;
                }
                return v;
            };
            doc = QJsonDocument(map(doc.object()).toObject());
            st.path = mapFarmPath(st.path, o.maps);
            st.passStats = mapFarmPath(st.passStats, o.maps);
            st.burnIn.watermark = mapFarmPath(st.burnIn.watermark, o.maps);
            st.credentialCertificate = mapFarmPath(st.credentialCertificate, o.maps);
            st.credentialKey = mapFarmPath(st.credentialKey, o.maps);
            imf.codestreams = mapFarmPath(imf.codestreams, o.maps);
            dcp.codestreams = mapFarmPath(dcp.codestreams, o.maps);
            dcp.certificates = mapFarmPath(dcp.certificates, o.maps);
            dcp.dkdms = mapFarmPath(dcp.dkdms, o.maps);
        }
        // An encrypted DCP's: a segment seals for the leaf its job names, and the join opens them with this node's own
        // chain (claim made sure it is that leaf's), never one at a path the sender named.
        if (package == "dcp" && dcp.encrypt) {
            dcp::CertificateInfo sealFor;
            if (job.value("signer").toString().isEmpty() || !dcp::readCertificate(dcp.codestreamCertificate, sealFor) ||
                sealFor.thumbprint != ss(job.value("signer").toString()))
                return failJob("The certificate the package's codestreams are sealed for is not its signer's");
            if (join) dcp.certificates = o.certificates;
            // (and never one where the package goes, beside the codestreams, for whoever is given it to read)
            if (join && keyWithin(certificatesFolder(), st.path))
                return failJob("This node's DCP certificates are in " + certificatesFolder() + ", inside " + st.path +
                               " where the package goes: anyone given it could read their key, which opens its codestreams and every DKDM "
                               "made with them. Keep them elsewhere on this computer (--certificates) and retry the job");
        }
        const std::string codestreams = package == "imf" ? imf.codestreams : dcp.codestreams;
        Project p;
        if (!projectFromJson(ss(QString::fromUtf8(doc.toJson(QJsonDocument::Compact))), p, &err)) return failJob("Cannot read the job's project: " + err);
        checkStereoMedia(p);  // (sent by an older Montage: it renders as it would have there)
        const Id seq = job.value("sequence").toString().toULongLong();
        const int stems = job.value("stems").toInt();
        // A join: every segment done, each with its settings (its file as this node reaches it) and what its node found
        // in it.
        std::vector<std::string> segs;
        std::vector<ExportSegment> parts;
        std::vector<ExportSettings> segSettings;
        std::vector<SegmentCheck> recorded;
        if (join) {
            if (!p.findSequence(seq)) return failJob("The sequence no longer exists");
            for (const QJsonValue& v : job.value("after").toArray()) segs.push_back(ss(v.toString()));
            const QJsonArray ranges = job.value("parts").toArray();
            if (segs.empty() || ranges.size() != qsizetype(segs.size())) return failJob("The job's segments are not listed");
            for (size_t k = 0; k < segs.size(); ++k) {
                const std::string which = "Segment " + std::to_string(k + 1) + " of " + std::to_string(segs.size());
                bool there = false;
                FarmJob sj;
                if (!find([&] { return (there = jobExists(fs, segs[k])) && (sj = readJob(fs, segs[k])).state == FarmState::Done; })) {
                    if (left == Left::No && there && !ended(sj.state)) return tooSoon(which);
                    return without(which + (!there                             ? std::string(" was removed")
                                            : sj.state == FarmState::Cancelled ? std::string(" was cancelled")
                                                                               : " failed" + (sj.node.empty() ? std::string() : " on " + sj.node) + ": " + sj.error));
                }
                const QString sd = jobDir(segs[k]);
                ExportSettings x;
                QJsonObject sent, c;
                if (!findJson(in(sd, "job.json"), sent)) return without(which + " was removed");
                if (!exportSettingsFromJson(sent.value("settings").toObject(), x, &err)) return failJob(err);
                x.path = mapFarmPath(x.path, o.maps);
                segSettings.push_back(x);
                // (With no check of its own there, it does not check out.)
                if (!findJson(in(sd, "segment.json"), c) && left != Left::No) return without({});
                recorded.push_back({wholeNumber(c.value("frames").toDouble()), wholeNumber(c.value("bytes").toDouble()), ss(c.value("sha256").toString())});
                const QJsonArray r = ranges.at(qsizetype(k)).toArray();
                parts.push_back({wholeNumber(r.at(0).toDouble()), wholeNumber(r.at(1).toDouble())});
            }
        }
        // A second pass: its share of the bits, by what every segment's first pass measured.
        if (pass == 2) {
            QJsonObject group;
            if (!findJson(in(jobDir(job.value("group").toString().toStdString()), "job.json"), group)) return without("The job's first passes are not listed");
            const QJsonArray firsts = group.value("passes").toArray(), ranges = group.value("parts").toArray();
            if (firsts.isEmpty() || firsts.size() != ranges.size() || segment < 1 || segment > firsts.size())
                return failJob("The job's first passes are not listed");
            std::vector<ExportSegment> all;
            std::vector<int64_t> measured;
            for (qsizetype k = 0; k < firsts.size(); ++k) {
                const std::string first = ss(firsts.at(k).toString());
                const std::string which = "The first pass of segment " + std::to_string(k + 1);
                bool there = false;
                FarmJob fj;
                QJsonObject measure;
                if (!find([&] { return (there = jobExists(fs, first)) && (fj = readJob(fs, first)).state == FarmState::Done; })) {
                    if (left == Left::No && there && !ended(fj.state)) return tooSoon(which);
                    return without(which + (!there ? " was removed" : fj.state == FarmState::Cancelled ? " was cancelled" : " failed: " + fj.error));
                }
                if (!findJson(in(jobDir(first), "pass.json"), measure) && left != Left::No) return without({});
                measured.push_back(wholeNumber(measure.value("bytes").toDouble()));
                const QJsonArray r = ranges.at(k).toArray();
                all.push_back({wholeNumber(r.at(0).toDouble()), wholeNumber(r.at(1).toDouble())});
            }
            st.videoBitrate = twoPassBitrates(st.videoBitrate, all, measured)[size_t(segment - 1)];
        }
        // Everything the job would write (or remove) kept within this node's output folders.
        {
            std::vector<std::string> writes{st.path};
            if (pass == 1) writes.push_back(st.passStats);
            if (!package.empty()) writes.push_back(codestreams);
            if (package == "dcp" && dcp.encrypt && !dcp.dkdms.empty()) writes.push_back(dcp.dkdms);
            for (const ExportSettings& x : segSettings) writes.push_back(x.path);
            for (const std::string& w : writes)
                if (std::string why; !mayWrite(w, &why)) return failJob(why);
        }
        // Rendered into a folder of this claim's own beside the output, and moved into place only while the job is
        // still this node's: a node that lost it (silent too long) never touches what another renders there.
        const QFileInfo out(qs(st.path));
        const QDir outDir(package.empty() ? out.absolutePath() : out.absoluteFilePath());  // (a package's: the folder it goes in)
        const QString scratch = outDir.filePath(QStringLiteral(".montage-farm-") + QString::number(QRandomGenerator::global()->generate64(), 16));
        if (!QDir().mkpath(scratch)) return failJob("Cannot write in the output's folder " + ss(outDir.path()));
        const std::string finalPath = st.path;
        st.path = ss(QDir(scratch).filePath(out.fileName()));
        const QString ownCodestreams = QDir(scratch).filePath(QStringLiteral("codestreams"));  // (a package segment's)
        // A first pass's statistics written there too, and put beside the segments only while the job is this node's.
        const std::string sharedStats = st.passStats;
        if (pass == 1) st.passStats = ss(QDir(scratch).filePath(QFileInfo(qs(sharedStats)).fileName()));

        // The render on its own thread; here, every half second, its status and heartbeats, and whether to stop.
        std::atomic<bool> cancel{false}, done{false};
        std::atomic<double> progress{0};
        bool ok = false, kept = false;
        std::string encoder;
        err.clear();
        std::vector<size_t> bad;  // a join's segments that did not check out
        SegmentCheck made;        // a segment's
        std::string dkdm;         // an encrypted DCP join's, removed unless its package is put in place
        bool placed = false;
        const bool hardware = limits.gpu;
        std::thread worker([&] {
            setHwEncodersOnThisThread(hardware);  // (a node whose GPU is kept for other work codes in software)
            const ExportProgress report = [&progress](double f, FrameTime) { progress = f; };
            const Sequence* sequence = p.findSequence(seq);
            if (!package.empty() && !sequence) {
                err = "The sequence no longer exists";
            } else if (!package.empty() && join) {
                // Each segment's codestreams checked (as its node hashed them), then wrapped with the rest of the package.
                const double checking = 0.2;
                const bool stereo = package == "dcp" && dcp.stereo;
                size_t unread = 0;
                for (size_t k = 0; k < parts.size() && !cancel; ++k) {
                    SegmentCheck c;
                    const auto part = [&](double f) { progress = checking * (double(k) + f) / double(parts.size()); };
                    const bool read = checkCodestreams(codestreams, parts[k].in, parts[k].out, stereo, c, &err, &cancel, part) && c.frames > 0;
                    unread += !read;
                    if (!read || c.frames != parts[k].out - parts[k].in || c.sha256 != recorded[k].sha256) bad.push_back(k);
                }
                if (!cancel && unread == parts.size()) {
                    bad.clear();
                    err = "This node cannot read the segments' pictures in " + codestreams + ": check its --map for the package's folder";
                }
                const auto wrapping = [&progress, &cancel, checking](double f) {
                    progress = checking + (1 - checking) * f;
                    return !cancel;
                };
                if (cancel) err = "Cancelled";
                else if (bad.empty() && unread < parts.size()) {
                    err.clear();
                    const std::string into = ss(scratch);
                    if (package == "imf") {
                        ImfSettings x = imf;
                        x.codeFrom = x.codeTo = 0;
                        ok = exportImf(p, *sequence, x, into, nullptr, wrapping, &err);
                    } else {
                        DcpSettings x = dcp;
                        x.codeFrom = x.codeTo = 0;
                        DcpResult result;
                        ok = exportDcp(p, *sequence, x, into, &result, wrapping, &err);
                        dkdm = result.dkdm;
                    }
                }
            } else if (!package.empty()) {
                // A package's segment: its share of the pictures coded into this claim's folder, then counted and
                // hashed for the join (and moved beside the others' only while the job is this node's).
                const auto coding = [&progress, &cancel](double f) {
                    progress = 0.95 * f;
                    return !cancel;
                };
                const int64_t from = package == "imf" ? imf.codeFrom : dcp.codeFrom, to = package == "imf" ? imf.codeTo : dcp.codeTo;
                ImfSettings ix = imf;
                DcpSettings dx = dcp;
                ix.codestreams = dx.codestreams = ss(ownCodestreams);
                // (The package's folder named now, not once every segment is coded.)
                const QString named = qs(package == "imf" ? imfFolderName(imf) : dcpFolderName(*sequence, dcp));
                if (QFileInfo::exists(outDir.filePath(named)))
                    err = "There is already a folder called " + ss(named) + " in " + ss(outDir.path());
                else
                    ok = package == "imf" ? exportImf(p, *sequence, ix, ss(scratch), nullptr, coding, &err)
                                          : exportDcp(p, *sequence, dx, ss(scratch), nullptr, coding, &err);
                if (ok) ok = checkCodestreams(ss(ownCodestreams), from, to, package == "dcp" && dcp.stereo, made, &err, &cancel);
                if (ok && made.frames != to - from) {
                    ok = false;
                    err = "The segment has " + std::to_string(made.frames) + " pictures, not " + std::to_string(to - from);
                }
            } else if (join) {
                // Each segment checked (its frames and bytes as its node found them), then joined.
                const double checking = 0.3;
                size_t unread = 0;
                std::string unreadWhy;
                for (size_t k = 0; k < segSettings.size() && !cancel; ++k) {
                    SegmentCheck c;
                    std::string why;
                    const auto part = [&](double f) { progress = checking * (double(k) + f) / double(segSettings.size()); };
                    const bool read = checkExportSegment(segSettings[k], c, &why, &cancel, part) && c.frames > 0;
                    if (!read) {
                        ++unread;
                        if (unreadWhy.empty()) unreadWhy = why.empty() ? "no frames at " + segSettings[k].path : why;
                    }
                    if (!read || c.frames != parts[k].out - parts[k].in || c.sha256 != recorded[k].sha256) bad.push_back(k);
                }
                // None of them readable here: this node's path to them (its maps, the share) rather than the segments.
                if (!cancel && unread == segSettings.size()) {
                    bad.clear();
                    err = "This node cannot read the segments (" + unreadWhy + "): check its --map for the output's folder";
                }
                std::vector<std::string> files;
                if (!exportIsImageSequence(st))
                    for (const ExportSettings& x : segSettings) files.push_back(x.path);
                if (cancel) err = "Cancelled";
                else if (bad.empty() && err.empty())
                    ok = joinExportSegments(p, *p.findSequence(seq), st, stems, files, parts,
                                            [&progress, checking](double f, FrameTime) { progress = checking + (1 - checking) * f; }, &cancel, &err);
            } else {
                ok = renderExport(p, seq, st, stems, report, &cancel, &err, &encoder, &kept);
                // A first pass: what it took at constant quality, its measure (the statistics are beside the segments).
                if (ok && pass == 1) made.bytes = QFileInfo(qs(st.path)).size();
                // A segment: its frames counted and its bytes hashed, for the join to check against.
                else if (ok && segment > 0) {
                    ok = checkExportSegment(st, made, &err, &cancel);
                    if (ok && made.frames != st.out - st.in) {
                        ok = false;
                        err = "The segment has " + std::to_string(made.frames) + " frames, not " + std::to_string(st.out - st.in);
                    }
                }
            }
            done = true;
        });
        bool cancelled = false, givenBack = false, lost = false;
        int64_t last = nowMs();
        // A render whose progress stands still for the farm's stall time is told as stalled (once for this claim), on a
        // thread of its own so the heartbeats go on meanwhile.
        const int64_t stallMs = farmNotifySettings(o.farm).stallSeconds * int64_t(1000);
        double stillAt = -1;
        int64_t stillSince = nowMs();
        struct Joined {
            std::thread t;
            ~Joined() {
                if (t.joinable()) t.join();
            }
        } stallTold;
        while (!done) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            if (nowMs() - last < 500) continue;
            last = nowMs();
            if (fs.exists(in(d, "cancel"))) cancelled = cancel = true;
            if (stopped()) givenBack = cancel = true;
            if (!holds(d)) lost = cancel = true;
            if (!cancel) {
                status("rendering", progress);
                heartbeat("rendering", id);
            }
            if (const double now = progress; now != stillAt) {
                stillAt = now;
                stillSince = nowMs();
            } else if (stallMs > 0 && nowMs() - stillSince >= stallMs && !stallTold.t.joinable() && !cancel) {
                const FarmJob seen = readJob(fs, id);
                const std::string reason = "No progress for " + std::to_string((nowMs() - stillSince) / 1000) + " s at " +
                                           std::to_string(int(stillAt * 100)) + "% on " + name;
                stallTold.t = std::thread([this, seen, reason] {
                    log("Stalled " + seen.id + ": " + reason);
                    notifyFarmJob(o.farm, seen, "stalled", reason, "node " + name);
                });
            }
        }
        worker.join();
        // The finished files (the output, its stems and sidecars, an image sequence's frames) put in place; an export
        // that could not be signed too (it is kept, unsigned, and the job fails saying where). A render whose claim is not
        // this node's any more, or could not be read, is given up whole: nothing of it is put in place, and nothing
        // says the job is done.
        bool away = false;
        if (!lost && (ok || kept) && !mayPlace(d, "the finished render of " + id, &away)) lost = true;
        if (lost) {
        } else if (ok && !package.empty() && !join) {
            // (A package segment's codestreams, beside the other segments'.)
            if (!QDir().mkpath(qs(codestreams))) {
                ok = false;
                err = "Cannot write in " + codestreams;
            }
            for (const QFileInfo& f : QDir(ownCodestreams).entryInfoList(QDir::Files)) {
                const QString to = QDir(qs(codestreams)).filePath(f.fileName());
                QFile::remove(to);
                if (ok && !QFile::rename(f.filePath(), to)) {
                    ok = false;
                    err = "Cannot move the segment's pictures into " + codestreams;
                }
            }
        } else if ((ok || kept) && pass != 1) {
            // (A package's folder, which never replaces one there.)
            for (const QFileInfo& f : QDir(scratch).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                const QString to = outDir.filePath(f.fileName());
                if (package.empty()) continue;
                if (QFileInfo::exists(to)) {
                    ok = false;
                    err = "There is already a folder called " + ss(f.fileName()) + " in " + ss(outDir.path());
                } else if (!QDir().rename(f.filePath(), to)) {
                    ok = false;
                    err = "Cannot move the package into place as " + ss(to);
                } else {
                    placed = true;
                }
            }
            for (const QFileInfo& f : QDir(scratch).entryInfoList(QDir::Files)) {
                const QString to = outDir.filePath(f.fileName());
                QFile::remove(to);
                if (!QFile::rename(f.filePath(), to)) {
                    ok = kept = false;
                    err = "Cannot move the render into place as " + ss(to);
                }
            }
            if (kept)
                if (const size_t at = err.rfind(st.path); at != std::string::npos) err.replace(at, st.path.size(), finalPath);
        }
        if (ok && !lost && pass == 1) {
            // (Its encoder's files: the statistics and those beside them, such as x264's .mbtree and x265's .cutree.)
            const QString stem = QFileInfo(qs(sharedStats)).fileName();
            const QDir statsDir = QFileInfo(qs(sharedStats)).absoluteDir();
            for (const QFileInfo& f : QDir(scratch).entryInfoList(QDir::Files | QDir::Hidden))
                if (f.fileName().startsWith(stem)) {
                    QFile::remove(statsDir.filePath(f.fileName()));
                    if (!QFile::rename(f.filePath(), statsDir.filePath(f.fileName()))) {
                        ok = false;
                        err = "Cannot move the first pass's statistics to " + ss(statsDir.path());
                    }
                }
        }
        QDir(scratch).removeRecursively();
        // (The keys of a package that was not put in place: no DKDM is left for it.)
        if (!dkdm.empty() && !placed) QFile::remove(qs(dkdm));
        if (ok && !lost && pass == 1 && !record("pass.json", QJsonObject{{"bytes", double(made.bytes)}}, &away, &lost)) {
            ok = false;
            err = "Cannot write the first pass's measure in the render farm folder";
        }
        if (ok && !lost && segment > 0 && pass != 1 &&
            !record("segment.json", QJsonObject{{"frames", double(made.frames)}, {"bytes", double(made.bytes)}, {"sha256", qs(made.sha256)}}, &away, &lost)) {
            ok = false;
            err = "Cannot write the segment's check in the render farm folder";
        }
        if (away) return leftUnsaid("rendered");
        if (lost || (ok && !holds(d))) return lostIt();
        if (givenBack && !ok) {
            // Left for another node: no status, no claim (unless another has it by now).
            // (Not yet: tried a little longer as the node ends, and else as a silent node's, or by its next run.)
            log(gaveBack(id));
            return false;
        }
        if (!bad.empty() && !cancelled && !givenBack) {
            // Segments that do not check out (changed or lost on the way) are rendered again alone, and the join waits
            // for them; after two rounds of that, it fails.
            std::string which;
            for (size_t k : bad) which += (which.empty() ? "" : ", ") + std::to_string(k + 1);
            if (!mayPlace(d, "what " + id + " found", &away)) return away ? leftUnsaid("whose segment " + which + " does not check out") : lostIt();
            if (jobCount(fs, d, "rechecks") >= 2) return failJob("Segment " + which + " does not check out (its frames or bytes are not what its node wrote)");
            setJobCount(fs, d, "rechecks", jobCount(fs, d, "rechecks") + 1);
            for (size_t k : bad) retryFarmJob(o.farm, segs[k]);
            giveBack(id);
            log("Segment " + which + " of " + id + " did not check out: rendered again before the join");
            return false;
        }
        if (ok) {
            // The segments' files, joined, go once the join is done (an image sequence's frames are the output).
            const bool finished = finish("done", 1, {}, encoder);
            if (unsaid) return leftUnsaid("rendered");
            if (!finished) return untold("is rendered");
            if (join && !package.empty()) {
                if (QFileInfo(qs(codestreams)).fileName().startsWith(QStringLiteral(".montage-segments-"))) QDir(qs(codestreams)).removeRecursively();
            } else if (join && !exportIsImageSequence(st) && !segSettings.empty()) {
                const QFileInfo first(qs(segSettings.front().path));
                if (first.dir().dirName().startsWith(QStringLiteral(".montage-segments-"))) QDir(first.absolutePath()).removeRecursively();
            }
            log("Done " + id + " -> " + finalPath);
            told("done");
        } else if (cancelled) {
            const bool said = finish("cancelled", progress, "Cancelled");
            if (unsaid) return leftUnsaid("which was cancelled");
            if (!said) return untold("was cancelled");
            log("Cancelled " + id);
        } else {
            return failJob(err);
        }
        return true;
    }
};

}  // namespace

bool runFarmNode(const FarmNodeOptions& options, int* rendered, std::string* error) {
    if (rendered) *rendered = 0;
    if (!openFarm(options.farm, error)) return false;
    // The DCP signing chain this node joins with is never on the farm's share, where every node (and anyone reading it)
    // would hold the key that opens every encrypted DCP's codestreams and DKDMs (submitFarmDcp refuses the sender's).
    const std::string certificates = options.certificates.empty() ? dcp::signerFolder() : options.certificates;
    const std::string shared = storeOf(options.farm)->folder();
    if (keyWithin(certificates, shared))
        return fail(error, "This node's DCP certificates folder " + certificates + " is in the render farm's folder " + options.farm +
                               ", where every render node can read their key: keep them on the computers that join encrypted DCPs only (--certificates)");
    Node n(options);
    n.log("Node " + n.name + " on " + FarmStore::shown(options.farm) + " (" + farmLimitsText(n.limits) + ")");
    if (options.outputs.empty())
        n.log("It writes wherever its jobs say, as far as this account may: name the folders it writes in (--output-folder) to keep them there");
    n.heartbeat("idle");
    n.findLeftovers();
    while (!n.stopped()) {
        n.heartbeat("idle");
        n.giveBackLeftovers();
        n.takeBackStale();
        const std::string id = n.claim();
        if (!id.empty()) {
            if (n.render(id) && rendered) ++*rendered;
            continue;
        }
        if (options.once) break;
        restModels();  // (the models its last jobs used)
        // (Looking now and then for work, ready to stop.)
        for (int waited = 0; waited < options.pollMs && !n.stopped(); waited += 100) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    // (What it could not give back: no other chance comes before a watcher finds it silent.)
    for (int tries = 0; tries < 10 && !n.leftovers.empty() && !n.fs.lost(); ++tries) {
        if (tries > 0) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        n.giveBackLeftovers();
    }
    n.heartbeat("stopped");
    return true;
}

}  // namespace montage
