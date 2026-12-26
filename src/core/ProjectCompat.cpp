#include "ProjectCompat.h"

#include <cstring>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <set>

#include "ProjectIO.h"

namespace montage {

const char* const kNewerProjectError =
    "this project was saved by a newer version of Montage, and this one would leave out what it does not know of it: update Montage";

bool projectLevelIsNewer(int version, int level) { return version > kProjectFormatVersion || level > kProjectLevel; }

namespace {

// The keys of `theirs` that `ours` (this build's writing of what it read) does not have, under `where` (the name of the
// object holding them): objects compared key by key, arrays item by item.
void missing(const QJsonValue& theirs, const QJsonValue& ours, const QString& where, std::set<std::string>& out) {
    if (theirs.isObject()) {
        const QJsonObject t = theirs.toObject(), o = ours.toObject();
        for (auto it = t.begin(); it != t.end(); ++it) {
            if (!o.contains(it.key())) {
                out.insert((where.isEmpty() ? it.key() : where + QStringLiteral(" › ") + it.key()).toStdString());
                continue;
            }
            missing(it.value(), o.value(it.key()), it.key(), out);
        }
    } else if (theirs.isArray()) {
        const QJsonArray t = theirs.toArray(), o = ours.toArray();
        for (qsizetype i = 0; i < t.size() && i < o.size(); ++i) missing(t.at(i), o.at(i), where, out);
    }
}

}  // namespace

ProjectOrigin projectOrigin(const std::string& json, const std::string& projectPath) {
    ProjectOrigin r;
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(json));
    const QJsonObject root = doc.object();
    if (!doc.isObject() || root.value("format").toString() != QLatin1String("montage-project")) return r;
    r.project = true;
    r.version = root.value("version").toInt();
    r.level = root.value("level").toInt();
    r.newer = projectLevelIsNewer(r.version, r.level);
    if (!r.newer) return r;
    Project p;
    if (!projectFromJson(json, p, nullptr, projectPath, NewerProject::Read)) return r;
    const QJsonDocument ours = QJsonDocument::fromJson(QByteArray::fromStdString(projectToJson(p, projectPath)));
    QJsonObject theirs = root;
    // (what says which build wrote it is not something lost)
    theirs.remove(QStringLiteral("version"));
    theirs.remove(QStringLiteral("level"));
    std::set<std::string> out;
    missing(theirs, ours.object(), QString(), out);
    r.unknown.assign(out.begin(), out.end());
    return r;
}

bool projectFileIsNewer(const std::string& path) {
    QFile f(QString::fromStdString(path));
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) return false;
    // (-1: not there; else the whole number after the key)
    auto number = [](const QByteArray& data, const char* key) {
        const qsizetype at = data.indexOf(key);
        if (at < 0) return -1;
        int n = 0;
        qsizetype i = at + qsizetype(std::strlen(key));
        if (i >= data.size() || data[i] < '0' || data[i] > '9') return -1;
        for (; i < data.size() && data[i] >= '0' && data[i] <= '9' && n < 100000000; ++i) n = n * 10 + (data[i] - '0');
        return n;
    };
    // Montage writes a project indented, its own keys four spaces in and in order: the level is before the media and the
    // sequences (nearly all of the file) and the version after them, so both are found reading the file's two ends. It
    // is looked at before every save, those kept for a crash too.
    constexpr qint64 kEnd = 64 << 10, kMostHead = 16 << 20;
    QByteArray data = f.read(kEnd);
    if (data.startsWith("{\n")) {
        while (!data.contains("\n    \"media\": ") && data.size() < kMostHead) {
            const QByteArray more = f.read(std::max<qint64>(kEnd, data.size()));
            if (more.isEmpty()) break;
            data += more;
        }
        const qsizetype media = data.indexOf("\n    \"media\": ");
        const QByteArray head = media >= 0 ? data.left(media) : QByteArray();
        if (head.contains("\n    \"format\": \"montage-project\"") && f.seek(std::max<qint64>(0, f.size() - kEnd)))
            if (const int v = number(f.read(kEnd), "\n    \"version\": "); v >= 0) return projectLevelIsNewer(v, std::max(0, number(head, "\n    \"level\": ")));
    }
    if (!f.seek(0)) return false;
    data = f.readAll();
    if (data.startsWith("{\n") && data.contains("\"montage-project\""))
        if (const int v = number(data, "\n    \"version\": "); v >= 0) return projectLevelIsNewer(v, std::max(0, number(data, "\n    \"level\": ")));
    const QJsonObject root = QJsonDocument::fromJson(data).object();
    if (root.value("format").toString() != QLatin1String("montage-project")) return false;
    return projectLevelIsNewer(root.value("version").toInt(), root.value("level").toInt());
}

ProjectOrigin projectFileOrigin(const std::string& path) {
    QFile f(QString::fromStdString(path));
    return f.open(QIODevice::ReadOnly) ? projectOrigin(f.readAll().toStdString(), path) : ProjectOrigin();
}

std::string unknownText(const ProjectOrigin& origin, size_t most) {
    std::string out;
    const size_t n = origin.unknown.size(), shown = n > most ? most : n;
    for (size_t i = 0; i < shown; ++i) out += (i ? ", " : "") + origin.unknown[i];
    if (n > shown) out += " and " + std::to_string(n - shown) + " more";
    return out;
}

}  // namespace montage
