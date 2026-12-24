#include "EncodeFolders.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSettings>
#include <algorithm>
#include <set>

#include "core/EditOps.h"
#include "core/Numbers.h"
#include "media/Decoder.h"
#include "render/Exporter.h"

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace montage {

namespace {
QSettings settings() { return QSettings(QSettings::defaultFormat(), QSettings::UserScope, QStringLiteral("Montage"), QStringLiteral("Montage")); }
}  // namespace

bool encodeFolderSkips(const QString& name) {
    if (name.isEmpty() || name.startsWith(QLatin1Char('.')) || name.startsWith(QLatin1Char('~'))) return true;
    for (const char* partial : {".part", ".crdownload", ".download", ".tmp", ".partial"})
        if (name.endsWith(QLatin1String(partial), Qt::CaseInsensitive)) return true;
    return false;
}

EncodeFolderScan::EncodeFolderScan(EncodeFolder folder, qint64 settleMs) : folder_(std::move(folder)), settleMs_(std::max<qint64>(0, settleMs)) {
    reload();
}

QString EncodeFolderScan::ledgerPath() const { return QDir(folder_.output).filePath(QStringLiteral(".montage-encoded.json")); }

namespace {
QString entryKey(const QString& input, const QString& preset) { return input + QLatin1Char('\n') + preset; }
#ifdef Q_OS_WIN
// The path Windows itself opens a file by: through junctions and links, with long names for short ones (Qt's canonical
// path keeps a junction, Windows' link to a folder, as it is). Empty when it cannot be told.
QString finalPath(const QString& path) {
    const std::wstring native = QDir::toNativeSeparators(path).toStdWString();
    const HANDLE h = CreateFileW(native.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::wstring buf(32768, L'\0');
    const DWORD n = GetFinalPathNameByHandleW(h, buf.data(), DWORD(buf.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(h);
    if (n == 0 || n >= buf.size()) return {};
    QString p = QString::fromWCharArray(buf.data(), int(n));
    if (p.startsWith(QStringLiteral("\\\\?\\UNC\\"))) p = QStringLiteral("\\\\") + p.mid(8);
    else if (p.startsWith(QStringLiteral("\\\\?\\"))) p = p.mid(4);
    return QDir::cleanPath(QDir::fromNativeSeparators(p));
}
#endif
// A file's path as compared: through any link to the file itself, and without case where the file system has none.
QString pathKey(const QString& path) {
    const QFileInfo fi(path);
    QString p = fi.exists() ? fi.canonicalFilePath() : QDir::cleanPath(fi.absoluteFilePath());
#ifdef Q_OS_WIN
    if (fi.exists())
        if (const QString resolved = finalPath(fi.absoluteFilePath()); !resolved.isEmpty()) p = resolved;
#endif
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    p = p.toCaseFolded();
#endif
    return p;
}
// The extension a preset's encodes have.
QString presetExtension(const QString& preset) {
    const ExportPreset* p = findExportPreset(preset.toStdString());
    return p ? QString::fromStdString(p->extension) : QStringLiteral("mp4");
}
}  // namespace

void EncodeFolderScan::readWiredOutputs() {
    if (!wiredStamps_.empty() &&
        std::all_of(wiredStamps_.begin(), wiredStamps_.end(), [](const auto& e) { return stampOf(e.first) == e.second; }))
        return;
    wiredStamps_.clear();
    wiredOutputs_.clear();
    // Each ledger read once: by its folder's pathKey(), its encodes by their outputs' pathKey()s, with the file each was
    // made from ("" for an entry of before, by bare name, which names no folder: `before` has that entry).
    struct Made {
        QString input;
        QJsonObject before;  // (an entry of before: the size and time of the file it was made from, named by `name`)
        QString name;
    };
    std::map<QString, std::map<QString, Made>> ledgers;
    auto ledgerIn = [&](const QString& folder) -> const std::map<QString, Made>& {
        const auto [it, fresh] = ledgers.try_emplace(pathKey(folder));
        if (!fresh) return it->second;
        const QString path = QDir(folder).filePath(QStringLiteral(".montage-encoded.json"));
        wiredStamps_.emplace_back(path, stampOf(path));
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return it->second;
        const QJsonObject all = QJsonDocument::fromJson(f.readAll()).object();
        const QJsonObject files = all.value("files").toObject();
        for (auto e = files.begin(); e != files.end(); ++e)
            it->second.try_emplace(pathKey(e.value().toObject().value("output").toString()), Made{{}, e.value().toObject(), e.key()});
        for (const QJsonValue& v : all.value("encodes").toArray())
            it->second[pathKey(v.toObject().value("output").toString())] = Made{v.toObject().value("input").toString(), {}, {}};
        return it->second;
    };
    const QString path = QDir(folder_.input).filePath(QStringLiteral(".montage-encoded.json"));
    if (pathKey(path) == pathKey(ledgerPath())) {  // (this folder's own ledger: ledger_ has it)
        wiredStamps_.emplace_back(path, stampOf(path));
        return;
    }
    wiredStamps_.emplace_back(ledgerPath(), stamp_);  // (this folder's own encodes, as ledger_ has them, are looked for too)
    const QString outputKey = pathKey(folder_.output);
    for (const auto& [output, made] : ledgerIn(folder_.input)) {
        // (an entry of before names the file it was made from by its bare name, in the input of the folder that made
        // it: a loop when this folder's output has that very file, of that size and time, as two folders wired into
        // each other have, and had it before the encode was written. A copy made since with its time kept, as `cp -p`
        // or rsync make, is a file that came into being after the encode, so a plain chain still takes the encode.
        // An entry of before names no folder to follow further back, so in a loop of three folders or more each takes
        // the encode of before once, and its own entry, which names its input, ends the loop from then on)
        if (made.input.isEmpty()) {
            const QFileInfo was(QDir(folder_.output).filePath(made.name)), encode(made.before.value("output").toString());
            const QDateTime came = was.birthTime().isValid() ? was.birthTime() : was.metadataChangeTime();
            if (!made.name.isEmpty() && was.isFile() && double(was.size()) == made.before.value("size").toDouble() &&
                double(was.lastModified().toMSecsSinceEpoch()) == made.before.value("modified").toDouble() && encode.isFile() &&
                came.isValid() && came <= encode.lastModified())
                wiredOutputs_.insert(output);
            continue;
        }
        // The file it was made from, the one that was made from, and so on (each found in the ledger kept beside it,
        // at most 16 folders back): a loop when it was made from a file in this folder's output (two folders wired
        // into each other), or when one of them is an encode written here (a loop through others).
        QString from = made.input;
        std::set<QString> seen;
        for (int step = 0; step < 16 && !from.isEmpty(); ++step) {
            const QString folder = QFileInfo(from).absolutePath(), fromKey = pathKey(from);
            if ((step == 0 && pathKey(folder) == outputKey) || ownOutputs_.count(fromKey)) {
                wiredOutputs_.insert(output);
                break;
            }
            if (!seen.insert(fromKey).second) break;
            const std::map<QString, Made>& there = ledgerIn(folder);
            const auto back = there.find(fromKey);
            from = back == there.end() ? QString() : back->second.input;
        }
    }
}

void EncodeFolderScan::keyOutputs() {
    ownOutputs_.clear();
    for (const auto& [name, done] : ledger_) ownOutputs_.insert(pathKey(done.output));
}

QString EncodeFolderScan::key(const QString& file) const {
    return entryKey(QDir::cleanPath(QDir(folder_.input).absoluteFilePath(file)), folder_.preset);
}

EncodeFolderScan::LedgerStamp EncodeFolderScan::ledgerStamp() const { return stampOf(ledgerPath()); }

EncodeFolderScan::LedgerStamp EncodeFolderScan::stampOf(const QString& path) {
    const QFileInfo fi(path);
    if (!fi.exists()) return {};
    return {fi.size(), fi.lastModified().toMSecsSinceEpoch(), fi.birthTime().isValid() ? fi.birthTime().toMSecsSinceEpoch() : 0, true};
}

void EncodeFolderScan::reload() {
    ledger_.clear();
    stamp_ = ledgerStamp();
    QFile f(ledgerPath());
    if (!f.open(QIODevice::ReadOnly)) return;
    const QJsonObject all = QJsonDocument::fromJson(f.readAll()).object();
    // (a ledger of before: by bare name, whichever folder or preset it was)
    const QJsonObject files = all.value("files").toObject();
    for (auto it = files.begin(); it != files.end(); ++it) {
        const QJsonObject o = it.value().toObject();
        ledger_[it.key()] = {wholeNumber(o.value("size").toDouble()), wholeNumber(o.value("modified").toDouble()), o.value("output").toString(), {}, {}};
    }
    for (const QJsonValue& v : all.value("encodes").toArray()) {
        const QJsonObject o = v.toObject();
        const QString input = o.value("input").toString(), preset = o.value("preset").toString();
        if (input.isEmpty()) continue;
        ledger_[entryKey(input, preset)] = {wholeNumber(o.value("size").toDouble()), wholeNumber(o.value("modified").toDouble()), o.value("output").toString(), input, preset};
    }
    keyOutputs();
}

const EncodeFolderScan::Done* EncodeFolderScan::entryFor(const QString& file) const {
    if (const auto it = ledger_.find(key(file)); it != ledger_.end()) return &it->second;
    const auto old = ledger_.find(file);
    if (old == ledger_.end()) return nullptr;
    // (an entry of before was one folder's with one preset, which it does not name: it is this one's only when its
    // encode has this preset's extension, so a second preset on the input still encodes the file)
    if (QFileInfo(old->second.output).suffix().compare(presetExtension(folder_.preset), Qt::CaseInsensitive) != 0) return nullptr;
    const QFileInfo fi(QDir(folder_.input).filePath(file));
    return fi.size() == old->second.size && fi.lastModified().toMSecsSinceEpoch() == old->second.modified ? &old->second : nullptr;
}

bool EncodeFolderScan::encoded(const QString& file) const {
    const Done* d = entryFor(file);
    if (!d) return false;
    const QFileInfo fi(QDir(folder_.input).filePath(file));
    return fi.size() == d->size && fi.lastModified().toMSecsSinceEpoch() == d->modified;
}

int EncodeFolderScan::encodedCount() const {
    const QString input = QDir::cleanPath(QDir(folder_.input).absolutePath());
    int n = 0;
    for (const auto& [k, d] : ledger_)
        // (an entry of before, by bare name: when it is this folder's file's, as it is now and with this preset)
        n += d.input.isEmpty() ? entryFor(k) == &d : d.preset == folder_.preset && QFileInfo(d.input).absolutePath() == input;
    return n;
}

std::vector<QString> EncodeFolderScan::ready(qint64 now) {
    std::vector<QString> out;
    const QDir dir(folder_.input);
    if (!dir.exists()) return out;
    // The ledger read again when another folder (or process) has written to it since: one sharing this output folder
    // may have just written an encode into this input folder, which is not to be encoded again.
    if (!(ledgerStamp() == stamp_)) reload();
    readWiredOutputs();
    std::map<QString, Seen> next;
    waiting_ = 0;
    for (const QFileInfo& fi : dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name)) {
        const QString name = fi.fileName();
        if (encodeFolderSkips(name)) continue;
        Seen s{fi.size(), fi.lastModified().toMSecsSinceEpoch(), now};
        if (const auto was = seen_.find(name); was != seen_.end() && was->second.size == s.size && was->second.modified == s.modified)
            s.since = was->second.since;
        next[name] = s;
        if (now - s.since < settleMs_ || s.size <= 0) {  // still growing (or nothing written yet)
            waiting_ += !encoded(name);
            continue;
        }
        if (taken_.count(name) || encoded(name) || isOutput(fi.absoluteFilePath())) continue;
        if (const auto f = failed_.find(name); f != failed_.end() && f->second.size == s.size && f->second.modified == s.modified) continue;
        failed_.erase(name);
        taken_[name] = s;
        out.push_back(name);
    }
    seen_ = std::move(next);
    // (a file taken that is gone from the folder is let go: its encode, if one still runs, ends as any other)
    for (auto it = taken_.begin(); it != taken_.end();) it = seen_.count(it->first) ? std::next(it) : taken_.erase(it);
    return out;
}

bool EncodeFolderScan::isOutput(const QString& path) const {
    const QString key = pathKey(path);
    return wiredOutputs_.count(key) || ownOutputs_.count(key);
}

bool EncodeFolderScan::markDone(const QString& file, const QString& output) {
    const auto t = taken_.find(file);
    Done d;
    if (t != taken_.end()) d.size = t->second.size, d.modified = t->second.modified;
    else {
        const QFileInfo fi(QDir(folder_.input).filePath(file));
        d.size = fi.size(), d.modified = fi.lastModified().toMSecsSinceEpoch();
    }
    d.output = output;
    d.input = QDir::cleanPath(QDir(folder_.input).absoluteFilePath(file));
    d.preset = folder_.preset;
    if (t != taken_.end()) taken_.erase(t);
    reload();  // (another process, or another folder sharing the output folder, may have added to it)
    // (its entry of before, by bare name, now this one's)
    if (const auto old = ledger_.find(file); old != ledger_.end() && entryFor(file) == &old->second) ledger_.erase(old);
    ledger_[key(file)] = d;
    ownOutputs_.insert(pathKey(output));
    QJsonObject files;
    QJsonArray encodes;
    for (const auto& [name, done] : ledger_) {
        QJsonObject o{{"size", double(done.size)}, {"modified", double(done.modified)}, {"output", done.output}};
        if (done.input.isEmpty()) {
            files[name] = o;
            continue;
        }
        o["input"] = done.input;
        o["preset"] = done.preset;
        encodes.append(o);
    }
    QDir().mkpath(folder_.output);
    QSaveFile f(ledgerPath());
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write(QJsonDocument(QJsonObject{{"files", files}, {"encodes", encodes}}).toJson());
    const bool committed = f.commit();
    stamp_ = ledgerStamp();  // (what this scan wrote itself is not read again)
    return committed;
}

void EncodeFolderScan::letGo(const QString& file) {
    if (const auto t = taken_.find(file); t != taken_.end()) {
        failed_[file] = t->second;
        taken_.erase(t);
    }
}

QString EncodeFolderScan::outputFor(const QString& file, const std::vector<QString>& busy) const {
    const QString ext = presetExtension(folder_.preset);
    const QString base = QFileInfo(file).completeBaseName();
    const Done* mine = entryFor(file);
    std::set<QString> taken;
    for (const auto& [name, done] : ledger_)
        if (&done != mine) taken.insert(QFileInfo(done.output).fileName());
    // (what other encodes are writing now: in the output folder, by name)
    const QString into = QDir::cleanPath(QDir(folder_.output).absolutePath());
    for (const QString& b : busy)
        if (QDir::cleanPath(QFileInfo(b).absolutePath()) == into) taken.insert(QFileInfo(b).fileName());
    for (int n = 1;; ++n) {
        const QString name = (n == 1 ? base : QStringLiteral("%1 %2").arg(base).arg(n)) + '.' + ext;
        const QString path = QDir(folder_.output).filePath(name);
        // (Its own earlier encode is written over; another file's, another folder's or preset's, or a file not from
        // here, is not.)
        const bool own = mine && QFileInfo(mine->output).fileName() == name && !taken.count(name);
        if (own || (!taken.count(name) && !QFileInfo::exists(path))) return path;
    }
}

bool encodeFileWithPreset(const QString& input, const QString& preset, const QString& output, std::string* error,
                          const std::function<void(double)>& progress, const std::atomic<bool>* cancel) {
    auto fail = [error](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    const ExportPreset* ps = findExportPreset(preset.toStdString());
    if (!ps) return fail("There is no export preset \"" + preset.toStdString() + "\"");
    Project p = makeDefaultProject();
    MediaItem m;
    m.id = p.newId();
    std::string why;
    if (!probeMedia(QFileInfo(input).absoluteFilePath().toStdString(), m, &why)) return fail(why.empty() ? "The file cannot be read" : why);
    p.media.push_back(m);
    Sequence& s = *p.active();
    if (m.hasVideo && m.width > 0) {
        s.width = m.width, s.height = m.height;
        if (m.fps.valid()) s.fps = m.fps;
    }
    const edit::Result r = edit::placeMedia(p, s, m.id, 0, 0, -1, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false);
    if (!r.ok) return fail(r.error);
    if (s.duration() <= 0) return fail("The file has nothing to encode");
    ExportSettings st = ps->settings;
    st.path = output.toStdString();
    QDir().mkpath(QFileInfo(output).absolutePath());
    // Written under a hidden name beside it (the same extension, which says the format) and moved there once whole,
    // so nothing half-written is taken for an encode.
    const QFileInfo out(output);
    const QString partial = out.dir().filePath(QStringLiteral(".") + out.completeBaseName() + QStringLiteral(".encoding.") + out.suffix());
    st.path = partial.toStdString();
    const bool ok = exportSequence(
        p, s, st, [&progress](double f, FrameTime) { if (progress) progress(f); }, cancel, &why);
    if (!ok) {
        QFile::remove(partial);
        return fail(why.empty() ? "The encode failed" : why);
    }
    QFile::remove(output);
    if (!QFile::rename(partial, output)) {
        QFile::remove(partial);
        return fail("Could not write " + output.toStdString());
    }
    return true;
}

std::vector<EncodeFolder> savedEncodeFolders() {
    std::vector<EncodeFolder> out;
    const QJsonArray a = QJsonDocument::fromJson(settings().value(QStringLiteral("encode/folders")).toByteArray()).array();
    for (const QJsonValue& v : a) {
        const QJsonObject o = v.toObject();
        EncodeFolder f{o.value("input").toString(), o.value("preset").toString(), o.value("output").toString()};
        if (!f.input.isEmpty() && !f.output.isEmpty()) out.push_back(f);
    }
    return out;
}

void saveEncodeFolders(const std::vector<EncodeFolder>& folders) {
    QJsonArray a;
    for (const EncodeFolder& f : folders) a.append(QJsonObject{{"input", f.input}, {"preset", f.preset}, {"output", f.output}});
    settings().setValue(QStringLiteral("encode/folders"), QJsonDocument(a).toJson(QJsonDocument::Compact));
}

}  // namespace montage
