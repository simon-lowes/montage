#include "StarterPack.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <cmath>
#include <set>

#include "Effects.h"
#include "Numbers.h"

namespace montage::starter {

namespace {

std::map<std::string, double> numbersOf(const QJsonValue& v) {
    std::map<std::string, double> out;
    const QJsonObject o = v.toObject();
    for (auto it = o.begin(); it != o.end(); ++it) out[it.key().toStdString()] = it.value().toDouble();
    return out;
}

QString sha256Of(const QString& path, qint64* size = nullptr) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    if (size) *size = f.size();
    QCryptographicHash h(QCryptographicHash::Sha256);
    if (!h.addData(&f)) return {};
    return QString::fromLatin1(h.result().toHex());
}

// The setting names an effect of `type` has (a colour's as name.r, name.g and name.b), and its text settings.
std::set<std::string> settingsOf(const std::string& type, std::set<std::string>* strings = nullptr) {
    std::set<std::string> out;
    if (const EffectInfo* info = findEffectInfo(type)) {
        for (const ParamInfo& p : info->params) {
            if (p.kind == ParamKind::Color) {
                out.insert(p.name + ".r");
                out.insert(p.name + ".g");
                out.insert(p.name + ".b");
            } else {
                out.insert(p.name);
            }
        }
        if (strings)
            for (const auto& s : info->strings) strings->insert(s.name);
    }
    return out;
}

}  // namespace

bool parsePack(const QByteArray& json, Pack& out, QString* error) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject() || doc.object().value("montage-starter-pack").toInt() != 1) {
        if (error) *error = err.error != QJsonParseError::NoError ? err.errorString() : QStringLiteral("Not a starter pack list");
        return false;
    }
    const QJsonObject root = doc.object();
    Pack p;
    for (const QJsonValue& v : root.value("media").toArray()) {
        const QJsonObject o = v.toObject();
        MediaFile f;
        f.file = o.value("file").toString();
        f.kind = o.value("kind").toString();
        f.name = o.value("name").toString();
        f.author = o.value("author").toString();
        f.source = o.value("source").toString();
        f.download = o.value("download").toString();
        f.originalSha256 = o.value("originalSha256").toString();
        f.changes = o.value("changes").toString();
        f.licence = o.value("licence").toString();
        f.bytes = wholeNumber(o.value("bytes").toDouble());
        f.sha256 = o.value("sha256").toString().toLower();
        p.media.push_back(f);
    }
    for (const QJsonValue& v : root.value("titles").toArray()) {
        const QJsonObject o = v.toObject();
        TitleStyle t;
        t.id = o.value("id").toString();
        t.name = o.value("name").toString();
        t.params = numbersOf(o.value("params"));
        const QJsonObject s = o.value("strings").toObject();
        for (auto it = s.begin(); it != s.end(); ++it) t.strings[it.key().toStdString()] = it.value().toString().toStdString();
        p.titles.push_back(t);
    }
    for (const QJsonValue& v : root.value("transitions").toArray()) {
        const QJsonObject o = v.toObject();
        TransitionStyle t;
        t.id = o.value("id").toString();
        t.name = o.value("name").toString();
        t.type = o.value("type").toString().toStdString();
        t.seconds = o.value("seconds").toDouble(0.5);
        t.params = numbersOf(o.value("params"));
        p.transitions.push_back(t);
    }
    out = std::move(p);
    return true;
}

QString packFolder() { return QStringLiteral(":/montage/starter"); }

const Pack& pack() {
    static const Pack built = [] {
        Pack p;
        QFile f(packFolder() + QStringLiteral("/starter.json"));
        if (f.open(QIODevice::ReadOnly)) parsePack(f.readAll(), p);
        return p;
    }();
    return built;
}

QStringList problems(const Pack& p, const QString& folder) {
    QStringList out;
    std::set<QString> listed;
    for (const MediaFile& f : p.media) {
        listed.insert(QDir::cleanPath(f.file));
        const QString path = folder + QLatin1Char('/') + f.file;
        if (f.licence != QLatin1String("CC0-1.0")) out << QStringLiteral("%1: licence %2, not CC0-1.0").arg(f.file, f.licence);
        if (f.author.isEmpty() || f.source.isEmpty() || f.name.isEmpty())
            out << QStringLiteral("%1: its name, author or source is not recorded").arg(f.file);
        if (!f.source.startsWith(QLatin1String("https://"))) out << QStringLiteral("%1: its source is not a web address").arg(f.file);
        if (f.kind != QLatin1String("music") && f.kind != QLatin1String("sound")) out << QStringLiteral("%1: kind %2").arg(f.file, f.kind);
        if (f.sha256.size() != 64) out << QStringLiteral("%1: no SHA-256 recorded").arg(f.file);
        qint64 size = -1;
        const QString sha = sha256Of(path, &size);
        if (sha.isEmpty()) out << QStringLiteral("%1: missing").arg(f.file);
        else if (size != f.bytes) out << QStringLiteral("%1: %2 bytes, not %3").arg(f.file).arg(size).arg(f.bytes);
        else if (sha != f.sha256) out << QStringLiteral("%1: SHA-256 %2, not %3").arg(f.file, sha, f.sha256);
    }
    // Every media file in the pack is listed (none slips in without its source and licence).
    QDir media(folder + QStringLiteral("/media"));
    for (const QString& name : media.entryList(QDir::Files))
        if (!listed.count(QStringLiteral("media/") + name)) out << QStringLiteral("media/%1: not listed").arg(name);
    std::set<QString> ids;
    std::set<std::string> titleStrings;
    const std::set<std::string> titleSettings = settingsOf("title", &titleStrings);
    for (const TitleStyle& t : p.titles) {
        if (t.id.isEmpty() || t.name.isEmpty() || !ids.insert(t.id).second) out << QStringLiteral("title %1: no name, or its id is used twice").arg(t.id);
        for (const auto& [name, v] : t.params)
            if (!titleSettings.count(name)) out << QStringLiteral("title %1: Title has no setting %2").arg(t.id, QString::fromStdString(name));
        for (const auto& [name, v] : t.strings)
            if (!titleStrings.count(name)) out << QStringLiteral("title %1: Title has no text %2").arg(t.id, QString::fromStdString(name));
    }
    for (const TransitionStyle& t : p.transitions) {
        if (t.id.isEmpty() || t.name.isEmpty() || !ids.insert(t.id).second) out << QStringLiteral("transition %1: no name, or its id is used twice").arg(t.id);
        const EffectInfo* info = findEffectInfo(t.type);
        if (!info || info->category != EffectCategory::VideoTransition) {
            out << QStringLiteral("transition %1: %2 is not a transition").arg(t.id, QString::fromStdString(t.type));
            continue;
        }
        if (!(t.seconds > 0 && t.seconds <= 5)) out << QStringLiteral("transition %1: %2 seconds").arg(t.id).arg(t.seconds);
        const std::set<std::string> settings = settingsOf(t.type);
        for (const auto& [name, v] : t.params)
            if (!settings.count(name)) out << QStringLiteral("transition %1: %2 has no setting %3").arg(t.id, QString::fromStdString(t.type), QString::fromStdString(name));
    }
    return out;
}

QString copyMedia(const MediaFile& f, const QString& folder, QString* error) {
    auto fail = [&](const QString& why) {
        if (error) *error = why;
        return QString();
    };
    const QString target = folder + QLatin1Char('/') + QFileInfo(f.file).fileName();
    if (sha256Of(target) == f.sha256) return target;
    const QString from = packFolder() + QLatin1Char('/') + f.file;
    if (sha256Of(from) != f.sha256) return fail(QStringLiteral("The starter pack's %1 is damaged").arg(f.name));
    if (!QDir().mkpath(folder)) return fail(QStringLiteral("Cannot write to %1").arg(QDir::toNativeSeparators(folder)));
    const QString part = target + QStringLiteral(".part");
    QFile::remove(part);
    if (!QFile::copy(from, part)) return fail(QStringLiteral("Cannot write %1").arg(QDir::toNativeSeparators(target)));
    QFile::setPermissions(part, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther);  // (resources copy read-only)
    QFile::remove(target);
    if (!QFile::rename(part, target)) {
        QFile::remove(part);
        return fail(QStringLiteral("Cannot write %1").arg(QDir::toNativeSeparators(target)));
    }
    return target;
}

Effect titleEffect(const TitleStyle& t, Id id) {
    Effect e = makeEffect("title", id);
    for (const auto& [name, v] : t.params)
        if (e.params.count(name)) e.params[name] = Param(v);
    for (const auto& [name, v] : t.strings) e.strings[name] = v;
    for (int k : textAnimators(e)) addTextAnimator(e, k);  // (the rest of a text animation's settings)
    return e;
}

Transition transition(const TransitionStyle& t, Rational fps, Id clipA, Id clipB, Id id) {
    Transition tr;
    tr.id = id;
    tr.type = t.type;
    tr.clipA = clipA;
    tr.clipB = clipB;
    tr.duration = std::max<FrameTime>(1, FrameTime(std::llround(t.seconds * fps.toDouble())));
    tr.params = makeEffect(t.type, 0);
    for (const auto& [name, v] : t.params)
        if (tr.params.params.count(name)) tr.params.params[name] = Param(v);
    return tr;
}

}  // namespace montage::starter
