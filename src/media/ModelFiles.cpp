#include "ModelFiles.h"
#include "core/Preferences.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QDateTime>
#include <QStandardPaths>
#include <cstdlib>
#include <map>
#include <mutex>

namespace montage {

std::string modelsDirectory() {
    if (const QString chosen = prefs::text(QStringLiteral("models/folder")); !chosen.isEmpty()) return chosen.toStdString();
    QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (dir.isEmpty()) dir = QDir::homePath() + "/.montage";
    return dir.toStdString();
}

std::string ModelPack::directory() const {
    if (!directoryEnv.empty())
        if (const char* env = std::getenv(directoryEnv.c_str()); env && *env) return env;
    if (!parentEnv.empty())
        if (const char* env = std::getenv(parentEnv.c_str()); env && *env) return std::string(env) + "/" + id;
    if (sharedFolder) return sharedFolder();
    return modelsDirectory() + "/models/" + id;
}

std::string ModelPack::path(const ModelFile& f) const { return directory() + "/" + f.name; }

std::string ModelPack::url(const ModelFile& f) const {
    if (!urlEnv.empty())
        if (const char* env = std::getenv(urlEnv.c_str()); env && *env) {
            std::string base = env;
            if (base.back() == '/') base.pop_back();
            return base + "/" + f.name;
        }
    if (mirror)
        if (std::string base = mirror(); !base.empty()) {
            if (base.back() == '/') base.pop_back();
            return base + "/" + f.name;
        }
    return f.url;
}

int64_t ModelPack::bytes() const {
    int64_t n = 0;
    for (const auto& f : files) n += f.bytes;
    return n;
}

bool ModelPack::installed() const {
    for (const auto& f : files)
        if (QFileInfo(QString::fromStdString(path(f))).size() != f.bytes) return false;
    return !files.empty();
}

namespace {
struct Licence {
    const char* spdx;
    const char* name;
};
constexpr Licence kAccepted[] = {{"MIT", "MIT License"},
                                 {"Apache-2.0", "Apache License 2.0"},
                                 {"BSD-2-Clause", "BSD 2-Clause License"},
                                 {"BSD-3-Clause", "BSD 3-Clause License"},
                                 {"CC0-1.0", "CC0 1.0 (public domain dedication)"},
                                 {"CC-BY-4.0", "Creative Commons Attribution 4.0"}};
// (and for use only: a share-alike licence, not offered in Simple mode's one download prompt)
constexpr Licence kUsable[] = {{"CC-BY-SA-4.0", "Creative Commons Attribution-ShareAlike 4.0"}};
}  // namespace

bool modelLicenceAccepted(const std::string& spdx) {
    for (const Licence& l : kAccepted)
        if (spdx == l.spdx) return true;
    return false;
}

std::string modelLicenceName(const std::string& spdx) {
    for (const Licence& l : kAccepted)
        if (spdx == l.spdx) return l.name;
    for (const Licence& l : kUsable)
        if (spdx == l.spdx) return l.name;
    return spdx;
}

bool modelLicenceUsable(const std::string& spdx) {
    if (modelLicenceAccepted(spdx)) return true;
    for (const Licence& l : kUsable)
        if (spdx == l.spdx) return true;
    return false;
}

bool modelPackChecked(const ModelPack& pack, std::string* error) {
    if (!modelLicenceUsable(pack.licence)) {
        if (error)
            *error = "The " + pack.title + "'s licence (" + (pack.licence.empty() ? std::string("not stated") : pack.licence) +
                     ") is not one Montage uses models under";
        return false;
    }
    // (never destroyed: checks may run on other threads as Montage quits)
    static auto& lock = *new std::mutex;
    static auto& checked = *new std::map<std::string, std::pair<QString, bool>>;  // path -> (size:written, matched)
    for (const ModelFile& f : pack.files) {
        const std::string path = pack.path(f);
        const QFileInfo fi(QString::fromStdString(path));
        if (!fi.exists()) {
            if (error) *error = "The " + pack.title + " is not downloaded";
            return false;
        }
        const QString stamp = QString::number(fi.size()) + QLatin1Char(':') + QString::number(fi.lastModified().toMSecsSinceEpoch());
        bool ok = false, known = false;
        {
            std::lock_guard l(lock);
            if (const auto it = checked.find(path); it != checked.end() && it->second.first == stamp) ok = it->second.second, known = true;
        }
        if (!known) {
            ok = f.sha256.size() == 64 && modelFileVerified(path, f);
            std::lock_guard l(lock);
            checked[path] = {stamp, ok};
        }
        if (!ok) {
            if (error) *error = "The " + pack.title + "'s " + f.name + " is not the file expected (its checksum does not match): download it again";
            return false;
        }
    }
    return !pack.files.empty();
}

bool modelFileVerified(const std::string& path, const ModelFile& f, const std::atomic<bool>* cancel) {
    QFile file(QString::fromStdString(path));
    if (file.size() != f.bytes || !file.open(QIODevice::ReadOnly)) return false;
    QCryptographicHash h(QCryptographicHash::Sha256);
    std::vector<char> piece(size_t(1) << 20);
    for (qint64 left = file.size(); left > 0;) {
        if (cancel && *cancel) return false;
        const qint64 n = file.read(piece.data(), qint64(piece.size()));
        if (n <= 0) return false;
        h.addData(QByteArrayView(piece.data(), n));
        left -= n;
    }
    return h.result().toHex().toStdString() == f.sha256;
}

bool isSafeModelEntryName(const std::string& name) {
    if (name.empty() || name == "." || name == "..") return false;
    if (name.find("..") != std::string::npos) return false;
    for (unsigned char c : name) {
        if (c == '\0' || c == '/' || c == '\\' || c == ':' || c < 0x20 || c == 0x7f) return false;
    }
    return true;
}

bool resolveModelUnpackPath(const std::string& dataDir, const std::string& relativeName, std::string& outPath,
                            std::string* error) {
    if (!isSafeModelEntryName(relativeName)) {
        if (error) *error = "Unsafe path in model archive";
        return false;
    }
    const QString basePath = QString::fromStdString(dataDir);
    const QFileInfo baseInfo(basePath);
    if (!baseInfo.exists() || !baseInfo.isDir() || baseInfo.isSymLink()) {
        if (error) *error = "Invalid model unpack directory";
        return false;
    }
    const QString canonBase = baseInfo.canonicalFilePath();
    if (canonBase.isEmpty()) {
        if (error) *error = "Invalid model unpack directory";
        return false;
    }
    const QString prefix = canonBase.endsWith(QLatin1Char('/')) ? canonBase : canonBase + QLatin1Char('/');
    const QString candidate = QDir::cleanPath(prefix + QString::fromStdString(relativeName));
    if (!candidate.startsWith(prefix) || candidate.size() <= prefix.size() ||
        candidate.indexOf(QLatin1Char('/'), prefix.size()) != -1) {
        if (error) *error = "Unsafe path in model archive";
        return false;
    }
    const QFileInfo targetInfo(candidate);
    if (targetInfo.isSymLink() || targetInfo.isDir()) {
        if (error) *error = "Unsafe path in model archive";
        return false;
    }
    if (targetInfo.exists()) {
        const QString canonTarget = targetInfo.canonicalFilePath();
        if (canonTarget != candidate) {
            if (error) *error = "Unsafe path in model archive";
            return false;
        }
    }
    outPath = candidate.toStdString();
    return true;
}

}  // namespace montage
