#include "render/FarmStore.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QNetworkProxy>
#include <QTcpSocket>
#include <QUrl>
#include <atomic>
#include <chrono>
#include <map>
#include <thread>

#include "core/Numbers.h"
#include "render/FarmWire.h"

namespace montage {

std::function<void()> farmFolderLostForTest;

namespace {

std::atomic<int> gPatience{20000};

int64_t clockMs() { return QDateTime::currentMSecsSinceEpoch(); }

// ---- A folder every computer reaches.
// On Windows, and on a share Windows serves, a file another program has open (a node or a window reading the farm just
// then, for a moment) cannot be renamed, replaced or removed, nor one being changed read: `change` is tried again for up
// to half a second while `again` says it is still worth it. A claim that could not be released so left its job rendering
// for the minute after which its node counts as gone.
template <class Change, class Again>
bool overReaders(const Change& change, const Again& again) {
    for (int tries = 0;; ++tries) {
        if (change()) return true;
        if (tries >= 25 || !again()) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

class FolderStore final : public FarmStore {
public:
    explicit FolderStore(const std::string& root) : root_(QString::fromStdString(root)) {}
    bool server() const override { return false; }
    std::string folder() const override { return root_.toStdString(); }
    bool prepare(std::string* error) override {
        auto fail = [&](const std::string& e) {
            if (error) *error = e;
            return false;
        };
        if (root_.isEmpty()) return fail("No render farm folder");
        QDir d(root_);
        if (!d.exists() && !QDir().mkpath(d.absolutePath())) return fail("Cannot make the render farm folder " + root_.toStdString());
        if (!d.mkpath(QStringLiteral("jobs")) || !d.mkpath(QStringLiteral("nodes")))
            return fail("Cannot write in the render farm folder " + root_.toStdString());
        return true;
    }
    bool read(const QString& key, QByteArray* data) override {
        const QString p = path(key);
        QByteArray all;
        // (One being renamed or replaced that moment cannot be opened either, and a claim that could not be read was
        // taken for no claim.)
        if (!overReaders(
                [&] {
                    QFile f(p);
                    if (!f.open(QIODevice::ReadOnly)) return false;
                    all = f.readAll();
                    return f.error() == QFileDevice::NoError;  // (the share gone in the middle of it)
                },
                [&] { return QFileInfo(p).isFile() && QFileInfo(p).isReadable(); }))
            return false;
        if (data) *data = all;
        return true;
    }
    bool write(const QString& key, const QByteArray& data) override {
        const QString to = path(key);
        bool opened = true;
        return overReaders(
            [&] {
                QSaveFile f(to);
                // (Where a share takes no other file beside it, written in place instead.)
                f.setDirectWriteFallback(true);
                if (!(opened = f.open(QIODevice::WriteOnly))) return false;
                f.write(data);
                return f.commit();
            },
            [&] { return opened && QFileInfo::exists(to); });
    }
    bool create(const QString& key, const QByteArray& data) override {
        QFile f(path(key));
        if (!f.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return false;
        const bool ok = f.write(data) == data.size();
        f.close();
        return ok;
    }
    bool remove(const QString& key) override {
        const QString p = path(key);
        return overReaders([&] { return QFile::remove(p); }, [&] { return QFileInfo(p).isFile(); });
    }
    bool exists(const QString& key) override { return QFileInfo::exists(path(key)); }
    bool rename(const QString& from, const QString& to) override {
        const QString a = path(from), b = path(to);
        return overReaders([&] { return QFileInfo(a).isDir() ? QDir().rename(a, b) : QFile::rename(a, b); },
                           [&] { return QFileInfo::exists(a) && !QFileInfo::exists(b); });
    }
    bool removeAll(const QString& folder) override { return QDir(path(folder)).removeRecursively(); }
    bool makeFolder(const QString& folder) override { return QDir().mkpath(path(folder)); }
    QStringList list(const QString& folder, Kind kind) override {
        const QDir::Filters f = (kind == Kind::Files ? QDir::Files : QDir::Dirs) | QDir::Hidden | QDir::NoDotAndDotDot;
        return QDir(path(folder)).entryList(f, QDir::Name);
    }
    int64_t modified(const QString& key) override {
        const QDateTime at = QFileInfo(path(key)).lastModified();
        return at.isValid() ? at.toMSecsSinceEpoch() : 0;
    }
    std::vector<FarmEntry> tree(const QString& folder, int64_t limit, const QStringList& leaveOut = {}) override {
        std::vector<FarmEntry> out;
        const QString base = path(folder);
        const QDir root(base);
        QDirIterator it(base, QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            const QFileInfo fi = it.fileInfo();
            FarmEntry e;
            e.path = root.relativeFilePath(fi.filePath());
            e.folder = fi.isDir();
            e.modified = fi.lastModified().isValid() ? fi.lastModified().toMSecsSinceEpoch() : 0;
            e.size = e.folder ? 0 : fi.size();
            if (!e.folder && e.size <= limit && !leaveOut.contains(fi.fileName())) {
                QFile f(fi.filePath());
                if (f.open(QIODevice::ReadOnly)) e.data = f.readAll();
                else continue;  // (gone meanwhile)
            } else if (!e.folder) {
                e.whole = false;
            }
            out.push_back(std::move(e));
        }
        std::sort(out.begin(), out.end(), [](const FarmEntry& a, const FarmEntry& b) { return a.path < b.path; });
        return out;
    }
    int64_t now(int64_t* started = nullptr) override {
        if (started) *started = 0;
        return 0;
    }
    bool lost() const override {
        if (QFileInfo::exists(path(QStringLiteral("jobs")))) return false;
        if (farmFolderLostForTest) farmFolderLostForTest();
        return true;
    }

private:
    QString path(const QString& key) const { return key.isEmpty() ? root_ : QDir(root_).filePath(key); }
    QString root_;
};

// ---- A farm server's database, over the network.
struct Endpoint {
    QString host;
    quint16 port = farmwire::kDefaultPort;
    QByteArray key;
    std::string id() const { return host.toStdString() + ":" + std::to_string(port) + "|" + key.toStdString(); }
};

bool parseEndpoint(const std::string& farm, Endpoint& e) {
    const QUrl url(QString::fromStdString(farm));
    if (!url.isValid() || url.scheme() != QLatin1String("montage-farm") || url.host().isEmpty()) return false;
    e.host = url.host();
    e.port = quint16(url.port(farmwire::kDefaultPort));
    e.key = url.userName(QUrl::FullyDecoded).toUtf8();
    if (e.key.isEmpty()) e.key = qgetenv("MONTAGE_FARM_KEY");
    return true;
}

// One connection to a server for each thread that uses it (operations are made one at a time on it), kept open.
struct Link {
    std::unique_ptr<QTcpSocket> socket;
    QByteArray buffer;
    QByteArray client = QByteArray::number(QRandomGenerator::global()->generate64(), 16);
    qint64 seq = 0;
    bool lost = false;  // the last operation could not reach the server
    ~Link() {
        if (socket) socket->abort();
    }
};
thread_local std::map<std::string, std::unique_ptr<Link>> tLinks;

class ServerStore final : public FarmStore {
public:
    explicit ServerStore(const Endpoint& e, const std::string& shown) : e_(e), shown_(shown) {}
    bool server() const override { return true; }
    bool prepare(std::string* error) override {
        QJsonObject r;
        QByteArray p;
        if (!call({{"op", "mkdir"}, {"key", "jobs"}}, {}, &r, &p, error) || !call({{"op", "mkdir"}, {"key", "nodes"}}, {}, &r, &p, error)) return false;
        return true;
    }
    bool read(const QString& key, QByteArray* data) override {
        QJsonObject r;
        QByteArray p;
        if (!call({{"op", "read"}, {"key", key}}, {}, &r, &p) || !r.value("ok").toBool()) return false;
        if (data) *data = p;
        return true;
    }
    bool write(const QString& key, const QByteArray& data) override { return simple({{"op", "write"}, {"key", key}}, data); }
    bool create(const QString& key, const QByteArray& data) override { return simple({{"op", "create"}, {"key", key}}, data); }
    bool remove(const QString& key) override { return simple({{"op", "remove"}, {"key", key}}); }
    bool exists(const QString& key) override { return simple({{"op", "exists"}, {"key", key}}); }
    bool rename(const QString& from, const QString& to) override { return simple({{"op", "rename"}, {"key", from}, {"to", to}}); }
    bool removeAll(const QString& folder) override { return simple({{"op", "removeAll"}, {"key", folder}}); }
    bool makeFolder(const QString& folder) override { return simple({{"op", "mkdir"}, {"key", folder}}); }
    QStringList list(const QString& folder, Kind kind) override {
        QJsonObject r;
        QByteArray p;
        QStringList out;
        if (!call({{"op", "list"}, {"key", folder}, {"kind", kind == Kind::Files ? "files" : "folders"}}, {}, &r, &p)) return out;
        for (const QJsonValue& v : r.value("names").toArray()) out << v.toString();
        return out;
    }
    int64_t modified(const QString& key) override {
        QJsonObject r;
        QByteArray p;
        if (!call({{"op", "modified"}, {"key", key}}, {}, &r, &p)) return 0;
        return wholeNumber(r.value("modified").toDouble());
    }
    std::vector<FarmEntry> tree(const QString& folder, int64_t limit, const QStringList& leaveOut = {}) override {
        std::vector<FarmEntry> out;
        // (Page by page, each after the last path the one before ended at: a server that pages says there is more.)
        QString after;
        for (;;) {
            QJsonObject r;
            QByteArray p;
            QJsonObject ask{{"op", "tree"}, {"key", folder}, {"limit", double(limit)}, {"leave", QJsonArray::fromStringList(leaveOut)}, {"page", true}};
            if (!after.isEmpty()) ask["after"] = after;
            if (!call(ask, {}, &r, &p)) return {};
            const QJsonArray entries = r.value("entries").toArray();
            for (const QJsonValue& v : entries) {
                const QJsonObject o = v.toObject();
                FarmEntry e;
                e.path = o.value("path").toString();
                e.folder = o.value("folder").toBool();
                e.modified = wholeNumber(o.value("modified").toDouble());
                e.size = wholeNumber(o.value("size").toDouble());
                e.whole = o.value("whole").toBool(true);
                const qint64 at = wholeNumber(o.value("at").toDouble());
                if (!e.folder && e.whole && at >= 0 && at + e.size <= p.size()) e.data = p.mid(at, e.size);
                out.push_back(std::move(e));
            }
            const QString next = r.value("next").toString();
            if (!r.value("more").toBool() || entries.isEmpty() || next.isEmpty() || next == after) break;
            after = next;
        }
        return out;
    }
    int64_t now(int64_t* started = nullptr) override {
        QJsonObject r;
        QByteArray p;
        if (started) *started = 0;
        if (!call({{"op", "time"}}, {}, &r, &p)) return 0;
        if (started) *started = wholeNumber(r.value("started").toDouble());
        return wholeNumber(r.value("time").toDouble());
    }
    bool lost() const override {
        const auto it = tLinks.find(e_.id());
        return it != tLinks.end() && it->second && it->second->lost;
    }

private:
    bool simple(const QJsonObject& request, const QByteArray& payload = {}) {
        QJsonObject r;
        QByteArray p;
        return call(request, payload, &r, &p) && r.value("ok").toBool();
    }
    // Reads one frame within `ms`; false when the connection is lost or the time is up.
    static bool receive(Link& l, QJsonObject* header, QByteArray* payload, int ms) {
        const int64_t until = clockMs() + ms;
        for (;;) {
            bool bad = false;
            if (farmwire::takeFrame(l.buffer, header, payload, &bad)) return true;
            if (bad || l.socket->state() != QAbstractSocket::ConnectedState) return false;
            const int64_t left = until - clockMs();
            if (left <= 0) return false;
            if (l.socket->waitForReadyRead(int(std::min<int64_t>(left, 1000)))) l.buffer += l.socket->readAll();
            else if (l.socket->state() != QAbstractSocket::ConnectedState) return false;
        }
    }
    // Connected and let in; `refused` when the server turned the key down (not worth trying again).
    bool connect(Link& l, std::string* why, bool* refused) {
        l.socket = std::make_unique<QTcpSocket>();
        l.socket->setProxy(QNetworkProxy::NoProxy);  // (a farm server on the local network: never through a web proxy)
        l.buffer.clear();
        l.socket->connectToHost(e_.host, e_.port);
        if (!l.socket->waitForConnected(3000)) {
            *why = "Cannot reach the farm server " + shown_ + ": " + l.socket->errorString().toStdString();
            l.socket.reset();
            return false;
        }
        l.socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
        QJsonObject hello;
        QByteArray none;
        if (!receive(l, &hello, &none, 5000) || hello.value("hello").toString() != QLatin1String("montage-farm")) {
            *why = shown_ + " is not a Montage farm server";
            l.socket.reset();
            return false;
        }
        const QByteArray nonce = hello.value("nonce").toString().toLatin1();
        const int version = std::clamp(hello.value("version").toInt(1), 1, farmwire::kVersion);  // (an older server's own)
        l.socket->write(farmwire::frame({{"op", "auth"}, {"version", version}, {"client", QString::fromLatin1(l.client)},
                                         {"proof", QString::fromLatin1(farmwire::proof(e_.key, nonce, l.client))}}));
        QJsonObject answer;
        if (!l.socket->waitForBytesWritten(5000) || !receive(l, &answer, &none, 5000)) {
            *why = "The farm server " + shown_ + " did not answer";
            l.socket.reset();
            return false;
        }
        if (!answer.value("ok").toBool()) {
            *why = "The farm server " + shown_ + " refused this computer: " + answer.value("error").toString().toStdString();
            *refused = !answer.value("later").toBool();  // (asked to wait: tried again for the patience)
            if (*refused && version < farmwire::kVersion) *why += " (its Montage is older than this computer's: if the key is right, update it there)";
            l.socket.reset();
            return false;
        }
        return true;
    }
    // One request and its answer, tried again (with the same number, so a change is never made twice) while the
    // server cannot be reached, for the patience.
    bool call(QJsonObject request, const QByteArray& payload, QJsonObject* answer, QByteArray* data, std::string* error = nullptr) {
        std::unique_ptr<Link>& slot = tLinks[e_.id()];
        if (!slot) slot = std::make_unique<Link>();
        Link& l = *slot;
        request["client"] = QString::fromLatin1(l.client);
        request["seq"] = double(++l.seq);
        const QByteArray message = farmwire::frame(request, payload);
        const int64_t until = clockMs() + farmServerPatience();
        std::string why;
        for (int attempt = 0;; ++attempt) {
            if (attempt > 0) {
                if (clockMs() >= until) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(std::min(1000, 50 << std::min(attempt, 5))));
            }
            bool refused = false;
            if ((!l.socket || l.socket->state() != QAbstractSocket::ConnectedState) && !connect(l, &why, &refused)) {
                if (refused) break;
                continue;
            }
            l.socket->write(message);
            if (!l.socket->waitForBytesWritten(30000) && l.socket->bytesToWrite() > 0) {
                why = "Lost the farm server " + shown_;
                l.socket.reset();
                continue;
            }
            if (receive(l, answer, data, 120000)) {
                l.lost = false;
                if (answer->contains("error") && !answer->value("ok").toBool()) {
                    why = answer->value("error").toString().toStdString();
                    if (error) *error = why;
                    return false;
                }
                return true;
            }
            why = "Lost the farm server " + shown_;
            l.socket.reset();
        }
        l.lost = true;
        if (error) *error = why.empty() ? "Cannot reach the farm server " + shown_ : why;
        return false;
    }

    Endpoint e_;
    std::string shown_;
};

}  // namespace

bool FarmStore::isServer(const std::string& farm) { return farm.rfind("montage-farm://", 0) == 0; }

std::string FarmStore::shown(const std::string& farm) {
    if (!isServer(farm)) return farm;
    QUrl url(QString::fromStdString(farm));
    url.setUserInfo({});
    return url.toString().toStdString();
}

std::shared_ptr<FarmStore> FarmStore::open(const std::string& farm) {
    if (isServer(farm)) {
        Endpoint e;
        if (!parseEndpoint(farm, e)) e.host = QStringLiteral("invalid.");  // (fails to connect, saying where)
        return std::make_shared<ServerStore>(e, shown(farm));
    }
    return std::make_shared<FolderStore>(farm);
}

void setFarmServerPatience(int ms) { gPatience = std::max(0, ms); }
int farmServerPatience() { return gPatience; }

}  // namespace montage
