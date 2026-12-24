#include "BackgroundJobs.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QSaveFile>
#include <QThread>
#include <QSettings>
#include <QStandardPaths>
#include <QFileInfo>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <vector>
#include <mutex>
#include <thread>

#include "core/Numbers.h"
#include "core/ProjectLock.h"
#include "core/Preferences.h"

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

namespace montage::jobs {

namespace {

QString folderOr(const QString& folder) { return folder.isEmpty() ? storeFolder() : folder; }

// While a process keeps jobs in a store, it touches "alive/<its token>" there every few seconds (a thread of its own,
// from its first save to its end), so a process that has the pid of one that ran a job, after a restart, is not taken
// for it: a job is held elsewhere only while its process lives and its file is fresh.
constexpr int kBeatSeconds = 5, kStaleSeconds = 30;
QString aliveFile(const QString& folder, const QString& token) { return folder + QStringLiteral("/alive/") + token; }

#ifdef Q_OS_WIN
// Written whole beside `path`, flushed to disk, and renamed over it with POSIX semantics (Windows 10 1709 and later,
// on NTFS): the old file goes out of the folder at once even while a reader that shares its deletion has it open (that
// reader reads on from it), where a plain replace fails until the reader lets go. On a file system without POSIX
// renames the old one is moved aside instead. False when neither can be done (an older Windows), the caller then trying
// the usual way; `wrote` false when the write itself failed.
bool replaceSharing(const QString& path, const QByteArray& text, bool& wrote) {
    wrote = true;
    const QString whole = QDir::toNativeSeparators(QDir::cleanPath(QFileInfo(path).absoluteFilePath()));
    // (one temporary file a thread: two saves of the record at once do not write into each other's)
    const QString temp = whole + QStringLiteral(".%1-%2.tmp").arg(QCoreApplication::applicationPid()).arg(qulonglong(GetCurrentThreadId()));
    const HANDLE h = CreateFileW(reinterpret_cast<const wchar_t*>(temp.utf16()), GENERIC_WRITE | DELETE, 0, nullptr,
                                 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        qWarning("Background jobs: %s could not be made (error %lu)", qPrintable(temp), static_cast<unsigned long>(GetLastError()));
        return false;
    }
    auto dropTemp = [&] {
        // (deleted on close: nothing is left beside the record)
        FILE_DISPOSITION_INFO gone{TRUE};
        SetFileInformationByHandle(h, FileDispositionInfo, &gone, sizeof gone);
        CloseHandle(h);
    };
    DWORD put = 0;
    if (!WriteFile(h, text.constData(), DWORD(text.size()), &put, nullptr) || put != DWORD(text.size()) || !FlushFileBuffers(h)) {
        qWarning("Background jobs: %s could not be written (error %lu)", qPrintable(temp), static_cast<unsigned long>(GetLastError()));
        wrote = false;
        dropTemp();
        return false;
    }
    // FILE_RENAME_INFO as FileRenameInfoEx takes it (its flags in place of ReplaceIfExists), declared here because
    // older MinGW headers have neither the class nor the flags.
    struct RenameEx {
        DWORD flags;
        HANDLE root;
        DWORD length;
        WCHAR name[1];
    };
    constexpr DWORD kReplaceIfExists = 0x1, kPosixSemantics = 0x2;
    constexpr auto kFileRenameInfoEx = FILE_INFO_BY_HANDLE_CLASS(22);
    // (the long form of the name, as the rename takes it: \\?\C:\..., or \\?\UNC\server\share\... for a share)
    const QString target = whole.startsWith(QStringLiteral("\\\\?\\")) ? whole
                           : whole.startsWith(QStringLiteral("\\\\"))  ? QStringLiteral("\\\\?\\UNC\\") + whole.mid(2)
                                                                       : QStringLiteral("\\\\?\\") + whole;
    const size_t bytes = size_t(target.size()) * sizeof(WCHAR);
    std::vector<char> buffer(offsetof(RenameEx, name) + bytes + sizeof(WCHAR), 0);
    auto* info = reinterpret_cast<RenameEx*>(buffer.data());
    info->flags = kReplaceIfExists | kPosixSemantics;
    info->root = nullptr;
    info->length = DWORD(bytes);
    std::memcpy(info->name, target.utf16(), bytes);
    // (Tried again for a moment while another handle on the record does not share its deletion: a virus scanner that
    // opened it as the last save closed it, say. That fails with a sharing violation or access denied even with POSIX
    // semantics, and the caller's plain replace would fail as well while a reader of Montage's has it open.)
    QElapsedTimer waited;
    waited.start();
    int tries = 0;
    for (;;) {
        ++tries;
        if (SetFileInformationByHandle(h, kFileRenameInfoEx, info, DWORD(buffer.size()))) break;
        const DWORD error = GetLastError();
        if (error == ERROR_NOT_SUPPORTED || error == ERROR_INVALID_PARAMETER) {
            // A file system without POSIX renames (some volumes of Windows runners and servers): the old record is
            // moved aside first, which a reader that shares its deletion allows, the new one put in its name, and the
            // old one deleted as its last reader closes it. It reads on from it meanwhile.
            info->flags = kReplaceIfExists;  // (FILE_RENAME_INFO's ReplaceIfExists, in the same place)
            const HANDLE old = CreateFileW(reinterpret_cast<const wchar_t*>(target.utf16()), DELETE,
                                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                           FILE_ATTRIBUTE_NORMAL, nullptr);
            if (old == INVALID_HANDLE_VALUE) {
                const DWORD none = GetLastError();
                if (none == ERROR_FILE_NOT_FOUND && SetFileInformationByHandle(h, FileRenameInfo, info, DWORD(buffer.size()))) {
                    CloseHandle(h);
                    return true;
                }
                qWarning("Background jobs: %s could not be moved aside (error %lu)", qPrintable(whole), static_cast<unsigned long>(none));
                dropTemp();
                return false;
            }
            // (a name of its own each time: an earlier one may still be held by a reader, waiting to go)
            static std::atomic<unsigned> asides{0};
            const QString aside = target + QStringLiteral(".%1-%2.old").arg(QCoreApplication::applicationPid()).arg(asides.fetch_add(1));
            const size_t asideBytes = size_t(aside.size()) * sizeof(WCHAR);
            std::vector<char> asideBuffer(offsetof(RenameEx, name) + asideBytes + sizeof(WCHAR), 0);
            auto* asideInfo = reinterpret_cast<RenameEx*>(asideBuffer.data());
            asideInfo->flags = kReplaceIfExists;
            asideInfo->root = nullptr;
            asideInfo->length = DWORD(asideBytes);
            std::memcpy(asideInfo->name, aside.utf16(), asideBytes);
            bool done = false;
            DWORD failed = 0;
            if (SetFileInformationByHandle(old, FileRenameInfo, asideInfo, DWORD(asideBuffer.size()))) {
                done = SetFileInformationByHandle(h, FileRenameInfo, info, DWORD(buffer.size()));
                if (!done) {
                    failed = GetLastError();
                    SetFileInformationByHandle(old, FileRenameInfo, info, DWORD(buffer.size()));  // (put back)
                }
            } else {
                failed = GetLastError();
            }
            if (done) {
                FILE_DISPOSITION_INFO gone{TRUE};
                SetFileInformationByHandle(old, FileDispositionInfo, &gone, sizeof gone);
            }
            CloseHandle(old);
            if (done) {
                CloseHandle(h);
                return true;
            }
            qWarning("Background jobs: %s could not be replaced by moving it aside (error %lu)", qPrintable(whole), static_cast<unsigned long>(failed));
            dropTemp();
            return false;
        }
        const bool held = error == ERROR_SHARING_VIOLATION || error == ERROR_ACCESS_DENIED || error == ERROR_LOCK_VIOLATION;
        if (!held || waited.elapsed() >= 1000) {
            qWarning("Background jobs: %s could not be renamed over with POSIX semantics (error %lu after %d tries in %lld ms)",
                     qPrintable(whole), static_cast<unsigned long>(error), tries, static_cast<long long>(waited.elapsed()));
            dropTemp();
            return false;
        }
        Sleep(tries < 10 ? 1 : 5);
    }
    CloseHandle(h);
    return true;
}
#endif

class Heartbeat {
public:
    ~Heartbeat() {
        {
            std::lock_guard l(m_);
            stop_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable()) thread_.join();
        for (const QString& f : folders_) QFile::remove(aliveFile(f, token_));
    }
    void beatIn(const QString& folder) {
        std::lock_guard l(m_);
        if (stop_ || std::find(folders_.begin(), folders_.end(), folder) != folders_.end()) return;
        if (token_.isEmpty()) token_ = thisProcessToken();
        folders_.push_back(folder);
        touch(folder);
        if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
    }

private:
    void touch(const QString& folder) const {
        QDir().mkpath(folder + QStringLiteral("/alive"));
        QFile f(aliveFile(folder, token_));
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(QByteArray::number(thisProcess()));
    }
    void run() {
        std::unique_lock l(m_);
        while (!wake_.wait_for(l, std::chrono::seconds(kBeatSeconds), [this] { return stop_; }))
            for (const QString& f : folders_) touch(f);
    }
    std::mutex m_;
    std::condition_variable wake_;
    std::vector<QString> folders_;
    std::thread thread_;
    QString token_;  // (kept: this process's token may be gone by the time this is)
    bool stop_ = false;
};

Heartbeat& heartbeat() {
    static Heartbeat h;
    return h;
}

bool beating(const QString& folder, const QString& token) {
    if (token.isEmpty() || token.contains(QLatin1Char('/')) || token.contains(QLatin1Char('\\')) || token.startsWith(QLatin1Char('.'))) return false;
    const QFileInfo f(aliveFile(folderOr(folder), token));
    return f.exists() && f.lastModified().secsTo(QDateTime::currentDateTime()) < kStaleSeconds;
}

QJsonObject toJson(const Record& r) {
    return QJsonObject{{"id", r.id},           {"owner", r.owner},     {"kind", r.kind},       {"title", r.title},
                       {"status", r.status},   {"progress", r.progress}, {"step", r.step},     {"error", r.error},
                       {"pid", double(r.pid)}, {"process", r.process}, {"created", r.created}, {"updated", r.updated},
                       {"order", r.order},     {"data", r.data},       {"version", 1}};
}

Record fromJson(const QJsonObject& o) {
    Record r;
    r.id = o.value("id").toString();
    r.owner = o.value("owner").toString();
    r.kind = o.value("kind").toString();
    r.title = o.value("title").toString();
    r.status = o.value("status").toString(QStringLiteral("waiting"));
    r.progress = o.value("progress").toDouble();
    r.step = o.value("step").toString();
    r.error = o.value("error").toString();
    r.pid = wholeNumber(o.value("pid").toDouble());
    r.process = o.value("process").toString();
    r.created = o.value("created").toString();
    r.updated = o.value("updated").toString();
    r.order = o.value("order").toInt();
    r.data = o.value("data").toObject();
    return r;
}

}  // namespace

bool Record::finished() const {
    return status == QLatin1String("done") || status == QLatin1String("failed") || status == QLatin1String("cancelled");
}

QString storeFolder() {
    const QString env = qEnvironmentVariable("MONTAGE_JOBS_DIR");
    if (!env.isEmpty()) return env;
    // (the generic folder, not the app's: Montage, montage-cli and its MCP server share it whatever they are called)
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/Montage/jobs");
}

QString jobFolder(const QString& id, const QString& folder) { return folderOr(folder) + QLatin1Char('/') + id; }

bool save(Record r, const QString& folder) {
    if (r.id.isEmpty() || r.id.contains(QLatin1Char('/')) || r.id.contains(QLatin1Char('\\')) || r.id.startsWith(QLatin1Char('.'))) return false;
    const QString dir = jobFolder(r.id, folder);
    if (!QDir().mkpath(dir)) return false;
    if (r.process == thisProcessToken()) heartbeat().beatIn(folderOr(folder));
    const QString now = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    if (r.created.isEmpty()) r.created = now;
    r.updated = now;
    const QByteArray text = QJsonDocument(toJson(r)).toJson(QJsonDocument::Indented);
#ifdef Q_OS_WIN
    // (Montage's own readers share the record's deletion (openRecord): renamed over with POSIX semantics, a job list or
    // a second Montage reading the store holds no save up. A plain replace would fail while one has it open.)
    bool wrote = true;
    if (replaceSharing(dir + QStringLiteral("/job.json"), text, wrote)) return true;
    if (!wrote) return false;
#endif
    // (tried again for up to two seconds when only putting it in place failed: on Windows a record cannot be replaced
    // that way while a reader has it open, as another program might, or one of Montage's where the rename above cannot
    // be done. A write that fails, a full disk say, is not tried again: the GUI saves its running jobs every second.)
    for (int attempt = 0; attempt < 400; ++attempt) {
        QSaveFile f(dir + QStringLiteral("/job.json"));
        if (!f.open(QIODevice::WriteOnly) || f.write(text) != text.size()) {
#ifdef Q_OS_WIN
            qWarning("Background jobs: %s could not be written: %s", qPrintable(f.fileName()), qPrintable(f.errorString()));
#endif
            return false;
        }
        if (f.commit()) return true;
#ifdef Q_OS_WIN
        if (f.error() != QFileDevice::RenameError || attempt == 399) {
            qWarning("Background jobs: %s could not be saved: %s", qPrintable(f.fileName()), qPrintable(f.errorString()));
            return false;
        }
#else
        return false;
#endif
        QThread::msleep(5);
    }
    return false;
}

bool openRecord(QFile& f, const QString& path) {
#ifdef Q_OS_WIN
    const QString native = QDir::toNativeSeparators(path);
    const HANDLE h = CreateFileW(reinterpret_cast<const wchar_t*>(native.utf16()), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const int fd = _open_osfhandle(intptr_t(h), _O_RDONLY | _O_BINARY);
    if (fd < 0) {
        CloseHandle(h);
        return false;
    }
    if (!f.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        _close(fd);
        return false;
    }
    return true;
#else
    f.setFileName(path);
    return f.open(QIODevice::ReadOnly);
#endif
}

namespace {
// A job folder's record. On a file system without POSIX renames the record is replaced in two steps (job.json moved
// aside as "job.json.<n>.old", then the new one, written whole beside it as "job.json.<n>.tmp", put in its name): a
// crash between them leaves no job.json. The newest whole one of those is the record then (the new one before the old
// one); "" when there is none. A job.json there is the record, whatever is beside it.
QString recordFile(const QString& dir) {
    const QString record = dir + QStringLiteral("/job.json");
    if (QFileInfo::exists(record)) return record;
    QString best;
    QString bestUpdated;
    bool bestNew = false;
    for (const QFileInfo& fi : QDir(dir).entryInfoList({QStringLiteral("job.json.*.tmp"), QStringLiteral("job.json.*.old")}, QDir::Files)) {
        QFile f;
        if (!openRecord(f, fi.filePath())) continue;
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
        if (!doc.isObject() || doc.object().value("id").toString().isEmpty()) continue;  // (one cut short as it was written)
        const QString updated = doc.object().value("updated").toString();
        const bool isNew = fi.suffix() == QLatin1String("tmp");
        if (best.isEmpty() || updated > bestUpdated || (updated == bestUpdated && isNew && !bestNew))
            best = fi.filePath(), bestUpdated = updated, bestNew = isNew;
    }
    return best;
}
}  // namespace

bool load(const QString& id, Record& r, const QString& folder) {
    QFile f;
    const QString record = recordFile(jobFolder(id, folder));
    if (record.isEmpty() || !openRecord(f, record)) return false;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return false;
    r = fromJson(doc.object());
    if (r.id.isEmpty()) r.id = id;
    if (r.status == QLatin1String("running") && !runningHere(r) && !runningElsewhere(r, folder)) r.status = QStringLiteral("interrupted");
    return true;
}

std::vector<Record> all(const QString& owner, const QString& folder) {
    std::vector<Record> out;
    const QDir dir(folderOr(folder));
    for (const QString& id : dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (id == QLatin1String("alive")) continue;
        Record r;
        if (load(id, r, folder) && (owner.isEmpty() || r.owner == owner)) out.push_back(std::move(r));
    }
    std::sort(out.begin(), out.end(), [](const Record& a, const Record& b) { return a.owner != b.owner ? a.owner < b.owner : a.order < b.order; });
    return out;
}

bool remove(const QString& id, const QString& folder) {
    if (id.isEmpty() || id.contains(QLatin1Char('/')) || id.contains(QLatin1Char('\\')) || id.startsWith(QLatin1Char('.'))) return false;
    QDir dir(jobFolder(id, folder));
    return !dir.exists() || dir.removeRecursively();
}

int prune(const QString& owner, int keep, const QString& folder) {
    // Folders left without a record (a crash as one was made) or with one that was read but is damaged are never
    // listed: those a day old go too. One whose folder or record cannot be read (no permission, a file another
    // process holds, a read error) is left alone: what could not be read is never taken for damaged.
    int n = 0;
    const QDir dir(folderOr(folder));
    const QDateTime dayAgo = QDateTime::currentDateTimeUtc().addDays(-1);
    for (const QFileInfo& d : dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (d.fileName() == QLatin1String("alive") || d.lastModified().toUTC() > dayAgo) continue;
        if (!d.isReadable() || !d.isExecutable()) continue;  // (its contents cannot be seen)
        // (a record left beside job.json by a crash as it was replaced is the record: its finished parts are kept)
        const QString file = recordFile(d.filePath());
        const QFileInfo record(file.isEmpty() ? d.filePath() + QStringLiteral("/job.json") : file);
        if (record.exists() && record.lastModified().toUTC() > dayAgo) continue;
        if (record.exists()) {
            QFile f;
            if (!openRecord(f, record.filePath())) continue;
            const QByteArray bytes = f.readAll();
            if (f.error() != QFileDevice::NoError || bytes.size() < f.size()) continue;
            if (QJsonDocument::fromJson(bytes).isObject()) continue;  // (a record: listed, and pruned below if done)
        }
        n += remove(d.fileName(), folder) ? 1 : 0;
    }
    std::vector<Record> done;
    for (Record& r : all(owner, folder))
        if (r.finished() || r.status == QLatin1String("resumed")) done.push_back(std::move(r));
    if (int(done.size()) <= keep) return n;
    std::stable_sort(done.begin(), done.end(), [](const Record& a, const Record& b) { return a.updated < b.updated; });
    for (size_t i = 0; i + size_t(std::max(0, keep)) < done.size(); ++i) n += remove(done[i].id, folder) ? 1 : 0;
    return n;
}

qint64 thisProcess() { return QCoreApplication::applicationPid(); }
QString thisProcessToken() { return QString::fromStdString(currentLockOwner().token); }

bool runningHere(const Record& r) { return r.pid == thisProcess() && r.process == thisProcessToken(); }
bool runningElsewhere(const Record& r, const QString& folder) {
    return !runningHere(r) && r.process != thisProcessToken() && processAlive(r.pid) && beating(folder, r.process);
}

int atOnce() {
    return std::clamp(prefs::whole(QStringLiteral("jobs/at_once")), 1, 16);
}

void setAtOnce(int n) { prefs::set(QStringLiteral("jobs/at_once"), std::clamp(n, 1, 16)); }

}  // namespace montage::jobs
