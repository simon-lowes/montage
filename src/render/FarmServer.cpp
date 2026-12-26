#include "render/FarmServer.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QRandomGenerator>
#include <QNetworkProxy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <map>
#include <sqlite3.h>
#include <tuple>

#include "core/Numbers.h"
#include "render/FarmService.h"
#include "render/FarmWire.h"
#include "render/RenderFarm.h"

namespace montage {

namespace {

int64_t clockMs() { return QDateTime::currentMSecsSinceEpoch(); }

// Whom the connections not let in yet are counted to: an IPv4 address, or an IPv6 one's network (/64: one computer can
// have many addresses in it).
QString peerNetwork(const QHostAddress& address) {
    bool v4 = false;
    const quint32 ip4 = address.toIPv4Address(&v4);
    if (v4) return QHostAddress(ip4).toString();
    if (address.protocol() == QAbstractSocket::IPv6Protocol) {
        Q_IPV6ADDR ip = address.toIPv6Address();
        for (int i = 8; i < 16; ++i) ip[i] = 0;
        return QHostAddress(ip).toString() + QStringLiteral("/64");
    }
    return address.toString();
}

// A prepared statement, finalised when it goes.
class Stmt {
public:
    Stmt(sqlite3* db, const char* sql) { sqlite3_prepare_v2(db, sql, -1, &s_, nullptr); }
    ~Stmt() { sqlite3_finalize(s_); }
    Stmt(const Stmt&) = delete;
    Stmt& operator=(const Stmt&) = delete;
    Stmt& text(int i, const QString& v) {
        const QByteArray b = v.toUtf8();
        sqlite3_bind_text(s_, i, b.constData(), int(b.size()), SQLITE_TRANSIENT);
        return *this;
    }
    Stmt& blob(int i, const QByteArray& v) {
        if (v.isEmpty()) sqlite3_bind_zeroblob(s_, i, 0);
        else sqlite3_bind_blob64(s_, i, v.constData(), sqlite3_uint64(v.size()), SQLITE_TRANSIENT);
        return *this;
    }
    Stmt& integer(int i, int64_t v) {
        sqlite3_bind_int64(s_, i, v);
        return *this;
    }
    bool row() { return s_ && sqlite3_step(s_) == SQLITE_ROW; }
    bool run() {
        if (!s_) return false;
        const int r = sqlite3_step(s_);
        return r == SQLITE_DONE || r == SQLITE_ROW;
    }
    QString str(int i) const { return QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(s_, i)), sqlite3_column_bytes(s_, i)); }
    int64_t num(int i) const { return sqlite3_column_int64(s_, i); }
    bool null(int i) const { return sqlite3_column_type(s_, i) == SQLITE_NULL; }
    QByteArray bytes(int i) const {
        const void* p = sqlite3_column_blob(s_, i);
        return p ? QByteArray(static_cast<const char*>(p), sqlite3_column_bytes(s_, i)) : QByteArray();
    }

private:
    sqlite3_stmt* s_ = nullptr;
};

// A key as the tree holds it: names joined by "/", none empty, "." or "..". `root` lets "" (the farm itself) through.
bool cleanKey(const QString& key, QString* out, bool root = false) {
    if (key.isEmpty()) {
        *out = QString();
        return root;
    }
    if (key.size() > 1024 || key.contains(QChar(0))) return false;
    for (const QString& part : key.split('/'))
        if (part.isEmpty() || part == QLatin1String(".") || part == QLatin1String("..")) return false;
    *out = key;
    return true;
}
QString parentOf(const QString& key) {
    const qsizetype slash = key.lastIndexOf('/');
    return slash < 0 ? QString() : key.left(slash);
}

}  // namespace

static std::atomic<int64_t> gSyncedChanges{0};

class FarmServerCore {
public:
    // The most files' data one answer to "tree" carries (a page takes in more files only up to FarmServerOptions::treeData).
    static constexpr int64_t kTreeData = 64 << 20;

    explicit FarmServerCore(const FarmServerOptions& o) : o_(o) {}
    ~FarmServerCore() {
        // (Taken out of the map first: a socket aborted says it disconnected, which would take it out meanwhile.)
        std::map<QTcpSocket*, Client> clients;
        clients.swap(clients_);
        for (auto& [socket, c] : clients) {
            QObject::disconnect(socket, nullptr, nullptr, nullptr);
            socket->abort();
            delete socket;
        }
        if (db_) sqlite3_close_v2(db_);
    }
    void log(const std::string& s) const {
        if (o_.log) o_.log(s);
    }

    bool start(std::string* error) {
        auto fail = [&](const std::string& e) {
            if (error) *error = e;
            return false;
        };
        if (o_.database.empty()) return fail("The farm server needs a database file (--database)");
        if (!o_.open) {
            const std::string keyFile = o_.keyFile.empty() ? o_.database + ".key" : o_.keyFile;
            bool made = false;
            if (!farmServerKey(keyFile, &key_, error, &made)) return false;
            if (made) log("Made the farm's key in " + keyFile + ": give it to each controller and node (montage-farm://KEY@host:port)");
        }
        QDir().mkpath(QFileInfo(QString::fromStdString(o_.database)).absolutePath());
        if (sqlite3_open_v2(o_.database.c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
            const std::string why = db_ ? sqlite3_errmsg(db_) : "cannot open it";
            if (db_) sqlite3_close_v2(db_), db_ = nullptr;
            return fail("Cannot open the farm's database " + o_.database + ": " + why);
        }
        // (Held by this server alone: a second server on the same file is refused, rather than both handing out the same
        // jobs. Every change is on disk before it is answered.)
        if (!exec("PRAGMA locking_mode=EXCLUSIVE; PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL;"
                  "CREATE TABLE IF NOT EXISTS entries(path TEXT PRIMARY KEY, parent TEXT NOT NULL, folder INTEGER NOT NULL, "
                  "data BLOB, modified INTEGER NOT NULL);"
                  "CREATE INDEX IF NOT EXISTS entries_parent ON entries(parent);"
                  "CREATE TABLE IF NOT EXISTS answers(client TEXT PRIMARY KEY, seq INTEGER NOT NULL, used INTEGER NOT NULL);"
                  "PRAGMA user_version=1;") ||
            !exec("BEGIN EXCLUSIVE; COMMIT;")) {
            const std::string why = sqlite3_errmsg(db_);
            sqlite3_close_v2(db_), db_ = nullptr;
            return fail("Cannot use the farm's database " + o_.database + " (another farm server may have it open): " + why);
        }
        // Asking no key is for a network the user names: never every address by default.
        if (o_.open && o_.address.empty()) return fail("A farm server that asks no key listens only on an address it is given (--address)");
        const QHostAddress address = o_.address.empty() ? QHostAddress(QHostAddress::Any) : QHostAddress(QString::fromStdString(o_.address));
        if (address.isNull()) return fail("Not an address of this computer: " + o_.address);
        server_ = std::make_unique<QTcpServer>();
        server_->setProxy(QNetworkProxy::NoProxy);
        if (!server_->listen(address, quint16(o_.port)))
            return fail("Cannot listen on port " + std::to_string(o_.port) + ": " + server_->errorString().toStdString());
        QObject::connect(server_.get(), &QTcpServer::newConnection, server_.get(), [this] { accept(); });
        log("Farm server on port " + std::to_string(server_->serverPort()) + " with its database " + o_.database +
            (o_.open ? " (open: no key asked)" : ""));
        return true;
    }
    int port() const { return server_ ? server_->serverPort() : 0; }
    const std::string& key() const { return key_; }
    int clients() const { return int(clients_.size()); }

private:
    static constexpr int kIdleMs = 300000;  // a client let in, silent this long, is let go (it connects again when it asks more)
    static constexpr qint64 kMaxPreAuthBuffer = 8 + farmwire::kMaxPreAuthHeader;
    static constexpr size_t kMaxLastEntries = 4096;
    static constexpr size_t kMaxAuthRateEntries = 4096;
    static constexpr int kMaxAuthFailures = 10;
    static constexpr int64_t kAuthWindowMs = 60000;
    // A key this long is not guessed (16 bytes in base64; the ones made here are 32).
    static constexpr qsizetype kStrongKey = 22;
    static constexpr int64_t kAnswersKeptMs = 24 * 3600000;  // (far longer than a client asks again for)

    struct Client {
        QByteArray buffer, nonce, id;
        QString peer, network;  // (failed keys and waiting connections are counted by these)
        uint64_t order = 0;     // (when it came, among the others)
        QTimer* idle = nullptr;
        bool in = false;
        bool closing = false;  // refused: what it sends from now on is dropped unread
    };
    struct Last {
        qint64 seq = -1;
        QByteArray answer;
        int64_t used = 0;
    };
    struct AuthFailures {
        int count = 0;
        int64_t windowStart = 0;
        int64_t last = 0;
    };

    void pruneAuthFailures(int64_t now) {
        for (auto it = authFailures_.begin(); it != authFailures_.end();)
            it = (now - it->second.last > kAuthWindowMs) ? authFailures_.erase(it) : std::next(it);
        while (authFailures_.size() > kMaxAuthRateEntries) {
            const auto oldest = std::min_element(authFailures_.begin(), authFailures_.end(),
                                                 [](const auto& a, const auto& b) { return a.second.last < b.second.last; });
            authFailures_.erase(oldest);
        }
    }
    bool authBlocked(const QString& peer, int64_t now) {
        const auto it = authFailures_.find(peer);
        if (it == authFailures_.end()) return false;
        if (now - it->second.windowStart > kAuthWindowMs) {
            authFailures_.erase(it);
            return false;
        }
        return it->second.count >= kMaxAuthFailures;
    }
    void recordAuthFailure(const QString& peer, int64_t now) {
        if (authFailures_.size() >= kMaxAuthRateEntries) pruneAuthFailures(now);
        AuthFailures& f = authFailures_[peer];
        if (f.count == 0 || now - f.windowStart > kAuthWindowMs) {
            f.count = 1;
            f.windowStart = now;
        } else {
            ++f.count;
        }
        f.last = now;
    }

    bool exec(const char* sql) {
        char* message = nullptr;
        const bool ok = sqlite3_exec(db_, sql, nullptr, nullptr, &message) == SQLITE_OK;
        sqlite3_free(message);
        return ok;
    }

    void accept() {
        while (QTcpSocket* s = server_->nextPendingConnection()) {
            s->setParent(nullptr);
            // (Clients not let in yet, and all clients, counted, so no one without the key holds more than a few kilobytes
            // of the server's memory for a few seconds each. When all the places for those not let in yet are taken, a
            // newcomer takes that of the one waiting longest in the network with the most waiting: proving a key takes a
            // moment, so a computer holding idle connections keeps no node out. In that network the computer with the most
            // of them gives one up first: one there holding many takes no place from a node beside it. Past all clients'
            // limit it is closed.)
            std::map<QString, int> from, each;
            qsizetype waiting = 0;
            for (const auto& [socket, c] : clients_)
                if (!c.in) ++waiting, ++from[c.network], ++each[c.peer];
            if (waiting >= o_.maxWaiting && qsizetype(clients_.size()) - 1 < o_.maxClients) {
                QTcpSocket* longest = nullptr;
                std::tuple<int, int, uint64_t> at;
                for (const auto& [socket, c] : clients_) {
                    const std::tuple<int, int, uint64_t> key{c.in ? 1 : -from[c.network], c.in ? 0 : -each[c.peer], c.order};
                    if (!longest || key < at) longest = socket, at = key;
                }
                if (longest && std::get<0>(at) < 0) {
                    letGo(longest);
                    --waiting;
                }
            }
            if (qsizetype(clients_.size()) >= o_.maxClients || waiting >= o_.maxWaiting) {
                if (clockMs() - busySaid_ > 60000) {
                    busySaid_ = clockMs();
                    log("Turned away a client at " + s->peerAddress().toString().toStdString() + ": " + std::to_string(clients_.size()) +
                        " connections already, " + std::to_string(waiting) + " of them not let in yet");
                }
                s->abort();
                delete s;
                continue;
            }
            s->setSocketOption(QAbstractSocket::LowDelayOption, 1);
            s->setReadBufferSize(kMaxPreAuthBuffer);  // (until it is let in)
            Client& c = clients_[s];
            c.peer = farmPeerAddress(s->peerAddress());
            c.network = peerNetwork(s->peerAddress());
            c.order = ++arrivals_;
            // A client that has not proved it holds the key in time, or is silent long after, is let go.
            c.idle = new QTimer(s);
            c.idle->setSingleShot(true);
            if (o_.helloMs > 0) c.idle->start(o_.helloMs);
            QObject::connect(c.idle, &QTimer::timeout, server_.get(), [this, s] { letGo(s); });
            c.nonce = QByteArray::number(QRandomGenerator::system()->generate64(), 16) + QByteArray::number(QRandomGenerator::system()->generate64(), 16);
            s->write(farmwire::frame({{"hello", "montage-farm"}, {"version", farmwire::kVersion}, {"nonce", QString::fromLatin1(c.nonce)}}));
            QObject::connect(s, &QTcpSocket::readyRead, server_.get(), [this, s] { readFrom(s); });
            QObject::connect(s, &QTcpSocket::disconnected, server_.get(), [this, s] { drop(s); });
            // (An answer being taken slowly is no silence.)
            QObject::connect(s, &QTcpSocket::bytesWritten, server_.get(), [this, s] {
                if (const auto it = clients_.find(s); it != clients_.end() && it->second.in && !it->second.closing) it->second.idle->start(kIdleMs);
            });
        }
    }
    void drop(QTcpSocket* s) {
        if (clients_.erase(s)) s->deleteLater();
    }
    void letGo(QTcpSocket* s) {
        if (!clients_.erase(s)) return;
        QObject::disconnect(s, nullptr, nullptr, nullptr);
        s->abort();
        s->deleteLater();
    }
    void readFrom(QTcpSocket* s) {
        const auto it = clients_.find(s);
        if (it == clients_.end()) return;
        Client& c = it->second;
        if (c.closing) {
            s->readAll();
            return;
        }
        // (Before it is let in, only a frame as short as an answer to the hello, with no payload, is read.)
        c.buffer += c.in ? s->readAll() : s->read(kMaxPreAuthBuffer - c.buffer.size());
        // (Anything it sends, a long upload too, shows it is there.)
        if (c.in) c.idle->start(kIdleMs);
        QJsonObject header;
        QByteArray payload;
        bool bad = false;
        while (farmwire::takeFrame(c.buffer, &header, &payload, &bad, c.in ? farmwire::kMaxHeader : farmwire::kMaxPreAuthHeader,
                                   c.in ? farmwire::kMaxPayload : farmwire::kMaxPreAuthPayload)) {
            if (!c.in) {
                const int64_t now = clockMs();
                const QByteArray id = header.value("client").toString().toLatin1();
                const QByteArray proof = header.value("proof").toString().toLatin1();
                const QByteArray farmKey = QByteArray::fromStdString(key_);
                const bool asks = header.value("op").toString() == QLatin1String("auth") && !id.isEmpty() && id.size() <= 256;
                const bool right = asks && (o_.open || farmwire::sameProof(proof, farmwire::proof(farmKey, c.nonce, id)));
                // (A Montage from before the proof's "|": it has the farm's key, and only updating it lets it in.)
                const bool early = asks && !right && farmwire::sameProof(proof, farmwire::earlyProof(farmKey, c.nonce, id));
                // Wrong keys from an address keep out the next ones, not a client there that proves the key: nodes behind
                // one router share its address. (Only a key short enough to be guessed is not looked at meanwhile.)
                if (!o_.open && !((right || early) && farmKey.size() >= kStrongKey) && authBlocked(c.peer, now)) {
                    log("Rate-limited a client at " + s->peerAddress().toString().toStdString() + ": too many failed key attempts");
                    c.closing = true;
                    c.buffer.clear();
                    s->write(farmwire::frame({{"ok", false}, {"error", "too many failed key attempts; try again later"}, {"later", true}}));
                    s->flush();
                    s->disconnectFromHost();
                    return;
                }
                if (early) {
                    log("Refused a client at " + s->peerAddress().toString().toStdString() + ": its Montage is older than this farm server's. Update it there");
                    c.closing = true;
                    c.buffer.clear();
                    s->write(farmwire::frame({{"ok", false}, {"error", "this computer's Montage is older than the farm server's: update it"}}));
                    s->flush();
                    s->disconnectFromHost();
                    return;
                }
                if (!right) {
                    if (!o_.open) recordAuthFailure(c.peer, now);
                    log("Refused a client at " + s->peerAddress().toString().toStdString() + ": its key is not the farm's");
                    c.closing = true;
                    c.buffer.clear();
                    s->write(farmwire::frame({{"ok", false}, {"error", "the key is not the farm's"}}));
                    s->flush();
                    s->disconnectFromHost();
                    return;
                }
                if (header.value("version").toInt() > farmwire::kVersion) {
                    s->write(farmwire::frame({{"ok", false}, {"error", "this server is older than the client: update it"}}));
                    c.closing = true;
                    c.buffer.clear();
                    s->disconnectFromHost();
                    return;
                }
                c.in = true;
                c.id = id;
                s->setReadBufferSize(0);  // (a job's project may come next)
                c.idle->start(kIdleMs);
                s->write(farmwire::frame({{"ok", true}, {"time", double(now)}}));
                c.buffer += s->readAll();  // (what came with it)
                continue;
            }
            // A change asked again (its answer lost with a connection) is answered as it was, not made again.
            const qint64 seq = wholeNumber(header.value("seq").toDouble());
            const auto [kept, first] = last_.try_emplace(c.id);
            Last& last = kept->second;
            if (first) {  // (not heard since this server started: what the one before it had answered)
                Stmt q(db_, "SELECT seq FROM answers WHERE client=?");
                q.text(1, QString::fromLatin1(c.id));
                if (q.row()) last.seq = q.num(0), last.answer = farmwire::frame({{"ok", true}});
            }
            last.used = clockMs();
            if (seq == last.seq && !last.answer.isEmpty()) {
                s->write(last.answer);
                continue;
            }
            bool change = false;
            asking_ = {c.id, seq};
            const QByteArray answer = handle(header, payload, &change);
            last.seq = seq;
            last.answer = change ? answer : QByteArray();
            s->write(answer);
        }
        if (bad || (!c.in && c.buffer.size() >= kMaxPreAuthBuffer)) {
            if (!c.in) log("Refused a client at " + s->peerAddress().toString().toStdString() + ": it sent more than a farm client sends before it is let in");
            c.closing = true;
            c.buffer.clear();
            s->write(farmwire::frame({{"ok", false}, {"error", "not a farm request"}}));
            s->disconnectFromHost();
        }
        // (The memory of answers kept for clients seen within the hour, strictly bounded.)
        if (last_.size() > kMaxLastEntries) {
            const int64_t old = clockMs() - 3600000;
            for (auto l = last_.begin(); l != last_.end();) l = l->second.used < old ? last_.erase(l) : std::next(l);
            while (last_.size() > kMaxLastEntries) {
                const auto oldest = std::min_element(last_.begin(), last_.end(),
                                                     [](const auto& a, const auto& b) { return a.second.used < b.second.used; });
                last_.erase(oldest);
            }
        }
    }

    // Folders `key` and those it is in made; false when one of them is a file.
    bool folders(const QString& key, int64_t now) {
        QString at;
        for (const QString& part : key.split('/', Qt::SkipEmptyParts)) {
            const QString parent = at;
            at = at.isEmpty() ? part : at + '/' + part;
            Stmt q(db_, "SELECT folder FROM entries WHERE path=?");
            q.text(1, at);
            if (q.row()) {
                if (!q.num(0)) return false;
                continue;
            }
            Stmt in(db_, "INSERT INTO entries(path, parent, folder, data, modified) VALUES(?, ?, 1, NULL, ?)");
            if (!in.text(1, at).text(2, parent).integer(3, now).run()) return false;
        }
        return true;
    }
    // -1 missing, 0 a file, 1 a folder.
    int kind(const QString& key) {
        Stmt q(db_, "SELECT folder FROM entries WHERE path=?");
        q.text(1, key);
        return q.row() ? int(q.num(0)) : -1;
    }
    // Whether the folder `key` goes in is there (as a file system's: nothing is written into a folder that is not).
    bool inFolder(const QString& key) {
        const QString parent = parentOf(key);
        return parent.isEmpty() || kind(parent) == 1;
    }
    // A change made whole or not at all, with who asked for it and its number: asked again of a server started since (the
    // answer lost with the one before), it is known to have been made. Not a file written over, which can be written
    // again: that is the same change.
    template <typename F>
    bool transaction(F&& f, bool again = false) {
        if (!exec("BEGIN IMMEDIATE")) return false;
        bool ok = f();
        if (ok && !again) {
            const int64_t now = clockMs();
            if (now - answersPruned_ > 3600000) {
                answersPruned_ = now;
                Stmt old(db_, "DELETE FROM answers WHERE used < ?");
                old.integer(1, now - kAnswersKeptMs).run();
            }
            Stmt in(db_, "INSERT OR REPLACE INTO answers(client, seq, used) VALUES(?, ?, ?)");
            ok = in.text(1, QString::fromLatin1(asking_.first)).integer(2, asking_.second).integer(3, now).run();
        }
        if (ok && exec("COMMIT")) {
            if (!light_) ++gSyncedChanges;
            return true;
        }
        exec("ROLLBACK");
        return false;
    }

    QByteArray handle(const QJsonObject& r, const QByteArray& payload, bool* change) {
        const QString op = r.value("op").toString();
        const int64_t now = clockMs();
        QString key;
        auto answer = [](bool ok, QJsonObject extra = {}, const QByteArray& data = {}) {
            extra["ok"] = ok;
            return farmwire::frame(extra, data);
        };
        auto refuse = [](const std::string& why) { return farmwire::frame({{"ok", false}, {"error", QString::fromStdString(why)}}); };
        const bool root = op == QLatin1String("list") || op == QLatin1String("tree") || op == QLatin1String("exists") || op == QLatin1String("mkdir") ||
                          op == QLatin1String("time");
        if (op != QLatin1String("time") && !cleanKey(r.value("key").toString(), &key, root)) return refuse("not a key of the farm's tree");
        *change = op == QLatin1String("write") || op == QLatin1String("create") || op == QLatin1String("remove") || op == QLatin1String("rename") ||
                  op == QLatin1String("removeAll") || op == QLatin1String("mkdir");
        if (op == QLatin1String("time")) return answer(true, {{"time", double(now)}, {"started", double(started_)}});
        if (op == QLatin1String("read")) {
            Stmt q(db_, "SELECT data FROM entries WHERE path=? AND folder=0");
            q.text(1, key);
            if (!q.row()) return answer(false);
            return answer(true, {}, q.bytes(0));
        }
        if (op == QLatin1String("write") || op == QLatin1String("create")) {
            const bool create = op == QLatin1String("create");
            // A node's heartbeat and a render's progress, written over every half second by each node, are not waited
            // onto the disk (in the write-ahead log the database stays whole either way): a power cut can lose the last
            // of them, which only makes them look older, as a stopped server does. Every other change is on the disk
            // before it is answered.
            light_ = !create && (key.startsWith(QLatin1String("nodes/")) ||
                                 (key.startsWith(QLatin1String("jobs/")) && key.endsWith(QLatin1String("/status.json")) &&
                                  QJsonDocument::fromJson(payload).object().value("state").toString() == QLatin1String("rendering")));
            if (light_) exec("PRAGMA synchronous=NORMAL");
            const bool ok = transaction([&] {
                const int k = kind(key);
                if (k == 1 || (create && k >= 0) || !inFolder(key)) return false;
                Stmt in(db_, "INSERT OR REPLACE INTO entries(path, parent, folder, data, modified) VALUES(?, ?, 0, ?, ?)");
                return in.text(1, key).text(2, parentOf(key)).blob(3, payload).integer(4, now).run();
            }, !create);
            if (light_) exec("PRAGMA synchronous=FULL"), light_ = false;
            return answer(ok);
        }
        if (op == QLatin1String("remove")) {
            const bool ok = transaction([&] {
                Stmt q(db_, "DELETE FROM entries WHERE path=? AND folder=0");
                return q.text(1, key).run() && sqlite3_changes(db_) > 0;
            });
            return answer(ok);
        }
        if (op == QLatin1String("exists")) return answer(key.isEmpty() || kind(key) >= 0);
        if (op == QLatin1String("mkdir")) {
            const bool ok = key.isEmpty() || transaction([&] { return folders(key, now); });
            return answer(ok);
        }
        if (op == QLatin1String("modified")) {
            Stmt q(db_, "SELECT modified FROM entries WHERE path=?");
            q.text(1, key);
            return q.row() ? answer(true, {{"modified", double(q.num(0))}}) : answer(false, {{"modified", 0}});
        }
        if (op == QLatin1String("rename")) {
            QString to;
            if (!cleanKey(r.value("to").toString(), &to)) return refuse("not a key of the farm's tree");
            const bool ok = transaction([&] {
                const int k = kind(key);
                if (k < 0 || kind(to) >= 0 || to.startsWith(key + '/') || !inFolder(to)) return false;
                Stmt one(db_, "UPDATE entries SET path=?, parent=? WHERE path=?");
                if (!one.text(1, to).text(2, parentOf(to)).text(3, key).run()) return false;
                if (k == 0) return true;
                // (substr counts characters, as SQLite reads the text: a name outside the Basic Multilingual Plane is one
                // there, two of a QString's units.)
                Stmt below(db_, "UPDATE entries SET path = ?1 || substr(path, ?2), parent = ?1 || substr(parent, ?2) WHERE path >= ?3 AND path < ?4");
                return below.text(1, to).integer(2, int64_t(key.toUcs4().size()) + 1).text(3, key + '/').text(4, key + '0').run();
            });
            return answer(ok);
        }
        if (op == QLatin1String("removeAll")) {
            const bool ok = transaction([&] {
                Stmt q(db_, "DELETE FROM entries WHERE path=? OR (path >= ? AND path < ?)");
                return q.text(1, key).text(2, key + '/').text(3, key + '0').run();
            });
            return answer(ok);
        }
        if (op == QLatin1String("list")) {
            Stmt q(db_, "SELECT path FROM entries WHERE parent=? AND folder=? ORDER BY path");
            q.text(1, key).integer(2, r.value("kind").toString() == QLatin1String("folders") ? 1 : 0);
            QJsonArray names;
            while (q.row()) {
                const QString p = q.str(0);
                names.append(p.mid(p.lastIndexOf('/') + 1));
            }
            return answer(true, {{"names", names}});
        }
        if (op == QLatin1String("tree")) {
            const int64_t limit = std::clamp<int64_t>(wholeNumber(r.value("limit").toDouble()), 0, kTreeData);
            // Files named in "leave" are listed without their data (a job's project, which a queue never reads). A client
            // that pages (asking "page", then "after" the last path) gets the tree in answers of bounded size, each well
            // within a frame's limits however large the farm.
            QStringList leave;
            for (const QJsonValue& v : r.value("leave").toArray())
                if (const QString n = v.toString(); !n.isEmpty() && !n.contains('/') && leave.size() < 16) leave << n;
            const bool page = r.value("page").toBool();
            const QString after = r.value("after").toString();
            // (A client from before pages gets the tree in one answer, which has a most: the projects, by far the largest
            // files, which no client reads from a tree, are left out of it. Past the most it is refused: what it cannot
            // carry would be taken for empty files, and a job that seems to have no state for one to render again.)
            if (!page && !leave.contains(QStringLiteral("project.json"))) leave << QStringLiteral("project.json");
            QString sql = QStringLiteral("SELECT path, folder, modified, length(data), CASE WHEN folder=0 AND length(data) <= ?1");
            for (qsizetype i = 0; i < leave.size(); ++i)
                sql += QStringLiteral(" AND substr(path, -?%1) <> ?%2").arg(5 + 2 * i).arg(6 + 2 * i);
            sql += QStringLiteral(" THEN data END FROM entries WHERE ");
            sql += key.isEmpty() ? QStringLiteral("1") : QStringLiteral("path >= ?2 AND path < ?3");
            if (page && !after.isEmpty()) sql += QStringLiteral(" AND path > ?4");
            sql += QStringLiteral(" ORDER BY path");
            const QByteArray sqlText = sql.toUtf8();
            Stmt q(db_, sqlText.constData());
            q.integer(1, limit);
            if (!key.isEmpty()) q.text(2, key + '/').text(3, key + '0');
            if (page && !after.isEmpty()) q.text(4, after);
            for (qsizetype i = 0; i < leave.size(); ++i) {
                const QString tail = '/' + leave[i];
                q.integer(int(5 + 2 * i), int64_t(tail.toUcs4().size())).text(int(6 + 2 * i), tail);  // (SQLite counts characters)
            }
            auto tooLong = [&] {
                if (now - tooLongSaid_ > 3600000) log("Refused a client from an older Montage the farm's jobs: there are too many for it to list. Update it, or remove jobs that are done");
                tooLongSaid_ = now;
                return refuse("the farm has too many jobs for this version of Montage to list: update it");
            };
            QJsonArray entries;
            QByteArray data;
            QString last;
            bool more = false;
            const qsizetype skip = key.isEmpty() ? 0 : key.size() + 1;
            while (q.row()) {
                const bool carried = !q.num(1) && !q.null(4);
                if (page && !entries.isEmpty() &&
                    (entries.size() >= o_.treeEntries || data.size() >= o_.treeData || (carried && data.size() + q.num(3) > kTreeData))) {
                    more = true;
                    break;
                }
                last = q.str(0);
                QJsonObject e{{"path", last.mid(skip)}, {"folder", q.num(1) != 0}, {"modified", double(q.num(2))}, {"size", double(q.num(3))}};
                if (!page && carried && data.size() + q.num(3) > o_.wholeTreeData) return tooLong();
                if (!q.num(1)) {
                    if (!carried || data.size() + q.num(3) > kTreeData) {  // (read on its own)
                        e["whole"] = false;
                    } else {
                        e["at"] = double(data.size());
                        data += q.bytes(4);
                    }
                }
                entries.append(e);
            }
            if (!page && QJsonDocument(entries).toJson(QJsonDocument::Compact).size() > farmwire::kMaxHeader - 1024) return tooLong();
            QJsonObject extra{{"entries", entries}};
            if (more) extra["more"] = true, extra["next"] = last;
            return answer(true, extra, data);
        }
        return refuse("not a farm request: " + op.toStdString());
    }

    FarmServerOptions o_;
    sqlite3* db_ = nullptr;
    std::unique_ptr<QTcpServer> server_;
    std::string key_;
    std::map<QTcpSocket*, Client> clients_;
    std::map<QByteArray, Last> last_;
    std::pair<QByteArray, qint64> asking_;  // the client whose request is being answered, and the request's number
    int64_t answersPruned_ = 0;
    uint64_t arrivals_ = 0;
    int64_t busySaid_ = 0;  // when turning a client away was last said in the log
    int64_t tooLongSaid_ = 0;  // when a tree too long for an older client was
    bool light_ = false;    // the change being made is not waited onto the disk
    const int64_t started_ = clockMs();  // (nothing was written while the server was down)
    std::map<QString, AuthFailures> authFailures_;
};

int64_t farmServerSyncedChanges() { return gSyncedChanges.load(); }

QString farmPeerAddress(const QHostAddress& address) {
    bool v4 = false;
    const quint32 ip4 = address.toIPv4Address(&v4);
    return v4 ? QHostAddress(ip4).toString() : address.toString();
}

QByteArray farmKeyText(QByteArray text) {
    if (text.startsWith("\xEF\xBB\xBF")) text.remove(0, 3);
    return text.trimmed();
}

bool farmServerKey(const std::string& file, std::string* key, std::string* error, bool* made) {
    if (made) *made = false;
    const QString path = QString::fromStdString(file);
    QFile f(path);
    if (f.open(QIODevice::ReadOnly)) {
        const QByteArray k = farmKeyText(f.readAll());
        if (k.isEmpty()) {
            if (error) *error = "The farm's key file " + file + " is empty";
            return false;
        }
        *key = k.toStdString();
        return true;
    }
    if (f.exists()) {
        if (error) *error = "Cannot read the farm's key file " + file;
        return false;
    }
    QByteArray bytes(32, 0);
    QRandomGenerator::system()->generate(reinterpret_cast<quint32*>(bytes.data()), reinterpret_cast<quint32*>(bytes.data() + bytes.size()));
    const QByteArray k = bytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
    // (Readable by its owner only from the moment it exists.)
    std::string why;
    if (!writePrivateFile(file, k + '\n', true, false, &why)) {
        if (error) *error = "Cannot write the farm's key file " + file + (why.empty() ? std::string() : " (" + why + ")");
        return false;
    }
    *key = k.toStdString();
    if (made) *made = true;
    return true;
}

std::string farmServerUrl(const std::string& host, int port, const std::string& key) {
    QUrl url;
    url.setScheme(QStringLiteral("montage-farm"));
    url.setHost(QString::fromStdString(host));
    url.setPort(port);
    if (!key.empty()) url.setUserName(QString::fromStdString(key));
    return url.toString().toStdString();
}

FarmServer::FarmServer(const FarmServerOptions& options, QObject* parent) : QObject(parent), core_(std::make_unique<FarmServerCore>(options)) {}
FarmServer::~FarmServer() = default;
bool FarmServer::start(std::string* error) { return core_->start(error); }
int FarmServer::port() const { return core_->port(); }
std::string FarmServer::key() const { return core_->key(); }
int FarmServer::clients() const { return core_->clients(); }

bool runFarmServer(const FarmServerOptions& options, const std::function<bool()>& stopped, std::string* error,
                   const std::function<void(int, const std::string&)>& started) {
    // (The loop made first: on a thread Qt did not start, its event dispatcher comes with it, and a server listening
    // before then would never hear its clients.)
    QEventLoop loop;
    FarmServer server(options);
    if (!server.start(error)) return false;
    if (started) started(server.port(), server.key());
    // The farm watched from here too, as one of its clients: a silent node's job handed back and stalled jobs notified
    // with no other node running.
    std::atomic<bool> done{false};
    std::thread watcher;
    if (options.watch) {
        const std::string host = options.address.empty() || options.address == "0.0.0.0" ? "127.0.0.1" : options.address == "::" ? "::1" : options.address;
        const std::string self = farmServerUrl(host, server.port(), server.key());
        watcher = std::thread([&done, self, &options] {
            FarmWatchOptions w;
            w.farm = self;
            w.staleMs = options.staleMs;
            w.log = options.log;
            w.by = "the farm server";
            FarmWatcher watch(w);
            while (!done) {
                watch.look();
                for (int i = 0; i < 20 && !done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        });
    }
    QTimer ask;
    QObject::connect(&ask, &QTimer::timeout, &loop, [&] {
        if (stopped && stopped()) loop.quit();
    });
    ask.start(200);
    loop.exec();
    done = true;
    // (The watcher's requests answered while it finishes its look.)
    if (watcher.joinable()) {
        std::atomic<bool> ended{false};
        std::thread joiner([&] {
            watcher.join();
            ended = true;
        });
        QEventLoop wait;
        QTimer poll;
        QObject::connect(&poll, &QTimer::timeout, &wait, [&] {
            if (ended) wait.quit();
        });
        poll.start(20);
        wait.exec();
        joiner.join();
    }
    if (options.log) options.log("Farm server stopped");
    return true;
}

bool FarmServerThread::start(const FarmServerOptions& options, std::string* error) {
    stop();
    stop_ = false;
    std::promise<std::string> ready;
    std::future<std::string> result = ready.get_future();
    thread_ = std::thread([this, options, &ready] {
        std::string err;
        bool told = false;
        const bool ok = runFarmServer(options, [this] { return stop_.load(); }, &err, [&](int port, const std::string& key) {
            port_ = port;
            key_ = key;
            told = true;
            ready.set_value({});
        });
        if (!ok && !told) ready.set_value(err.empty() ? std::string("cannot start") : err);
    });
    const std::string err = result.get();
    if (!err.empty()) {
        thread_.join();
        if (error) *error = err;
        return false;
    }
    return true;
}

void FarmServerThread::stop() {
    if (!thread_.joinable()) return;
    stop_ = true;
    thread_.join();
}

}  // namespace montage
