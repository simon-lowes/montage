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
#include <chrono>
#include <future>
#include <map>
#include <sqlite3.h>

#include "render/FarmWire.h"
#include "render/RenderFarm.h"

namespace montage {

namespace {

int64_t clockMs() { return QDateTime::currentMSecsSinceEpoch(); }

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

class FarmServerCore {
public:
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
    struct Client {
        QByteArray buffer, nonce, id;
        bool in = false;
    };
    struct Last {
        qint64 seq = -1;
        QByteArray answer;
        int64_t used = 0;
    };

    bool exec(const char* sql) {
        char* message = nullptr;
        const bool ok = sqlite3_exec(db_, sql, nullptr, nullptr, &message) == SQLITE_OK;
        sqlite3_free(message);
        return ok;
    }

    void accept() {
        while (QTcpSocket* s = server_->nextPendingConnection()) {
            s->setParent(nullptr);
            s->setSocketOption(QAbstractSocket::LowDelayOption, 1);
            Client& c = clients_[s];
            c.nonce = QByteArray::number(QRandomGenerator::system()->generate64(), 16) + QByteArray::number(QRandomGenerator::system()->generate64(), 16);
            s->write(farmwire::frame({{"hello", "montage-farm"}, {"version", farmwire::kVersion}, {"nonce", QString::fromLatin1(c.nonce)}}));
            QObject::connect(s, &QTcpSocket::readyRead, server_.get(), [this, s] { readFrom(s); });
            QObject::connect(s, &QTcpSocket::disconnected, server_.get(), [this, s] { drop(s); });
        }
    }
    void drop(QTcpSocket* s) {
        if (clients_.erase(s)) s->deleteLater();
    }
    void readFrom(QTcpSocket* s) {
        const auto it = clients_.find(s);
        if (it == clients_.end()) return;
        Client& c = it->second;
        c.buffer += s->readAll();
        QJsonObject header;
        QByteArray payload;
        bool bad = false;
        while (farmwire::takeFrame(c.buffer, &header, &payload, &bad)) {
            if (!c.in) {
                const QByteArray id = header.value("client").toString().toLatin1();
                const QByteArray proof = header.value("proof").toString().toLatin1();
                const QByteArray want = farmwire::proof(QByteArray::fromStdString(key_), c.nonce, id);
                bool same = proof.size() == want.size();
                unsigned char diff = 0;
                for (qsizetype i = 0; same && i < want.size(); ++i) diff |= static_cast<unsigned char>(proof[i] ^ want[i]);
                if (header.value("op").toString() != QLatin1String("auth") || id.isEmpty() || (!o_.open && (!same || diff))) {
                    log("Refused a client at " + s->peerAddress().toString().toStdString() + ": its key is not the farm's");
                    s->write(farmwire::frame({{"ok", false}, {"error", "the key is not the farm's"}}));
                    s->flush();
                    s->disconnectFromHost();
                    return;
                }
                if (header.value("version").toInt() > farmwire::kVersion) {
                    s->write(farmwire::frame({{"ok", false}, {"error", "this server is older than the client: update it"}}));
                    s->disconnectFromHost();
                    return;
                }
                c.in = true;
                c.id = id;
                s->write(farmwire::frame({{"ok", true}, {"time", double(clockMs())}}));
                continue;
            }
            // A change asked again (its answer lost with a connection) is answered as it was, not made again.
            const qint64 seq = qint64(header.value("seq").toDouble());
            Last& last = last_[c.id];
            last.used = clockMs();
            if (seq == last.seq && !last.answer.isEmpty()) {
                s->write(last.answer);
                continue;
            }
            bool change = false;
            const QByteArray answer = handle(header, payload, &change);
            last.seq = seq;
            last.answer = change ? answer : QByteArray();
            s->write(answer);
        }
        if (bad) {
            s->write(farmwire::frame({{"ok", false}, {"error", "not a farm request"}}));
            s->disconnectFromHost();
        }
        // (The memory of answers kept for clients seen within the hour.)
        if (last_.size() > 4096) {
            const int64_t old = clockMs() - 3600000;
            for (auto l = last_.begin(); l != last_.end();) l = l->second.used < old ? last_.erase(l) : std::next(l);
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
    // A change made whole or not at all.
    template <typename F>
    bool transaction(F&& f) {
        if (!exec("BEGIN IMMEDIATE")) return false;
        const bool ok = f();
        if (ok && exec("COMMIT")) return true;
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
        if (op == QLatin1String("time")) return answer(true, {{"time", double(now)}});
        if (op == QLatin1String("read")) {
            Stmt q(db_, "SELECT data FROM entries WHERE path=? AND folder=0");
            q.text(1, key);
            if (!q.row()) return answer(false);
            return answer(true, {}, q.bytes(0));
        }
        if (op == QLatin1String("write") || op == QLatin1String("create")) {
            const bool create = op == QLatin1String("create");
            const bool ok = transaction([&] {
                const int k = kind(key);
                if (k == 1 || (create && k >= 0) || !inFolder(key)) return false;
                Stmt in(db_, "INSERT OR REPLACE INTO entries(path, parent, folder, data, modified) VALUES(?, ?, 0, ?, ?)");
                return in.text(1, key).text(2, parentOf(key)).blob(3, payload).integer(4, now).run();
            });
            return answer(ok);
        }
        if (op == QLatin1String("remove")) {
            Stmt q(db_, "DELETE FROM entries WHERE path=? AND folder=0");
            const bool ok = q.text(1, key).run() && sqlite3_changes(db_) > 0;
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
                Stmt below(db_, "UPDATE entries SET path = ?1 || substr(path, ?2), parent = ?1 || substr(parent, ?2) WHERE path >= ?3 AND path < ?4");
                return below.text(1, to).integer(2, key.size() + 1).text(3, key + '/').text(4, key + '0').run();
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
            const int64_t limit = int64_t(r.value("limit").toDouble());
            Stmt q(db_, key.isEmpty() ? "SELECT path, folder, modified, length(data), CASE WHEN folder=0 AND length(data) <= ?1 THEN data END "
                                        "FROM entries ORDER BY path"
                                      : "SELECT path, folder, modified, length(data), CASE WHEN folder=0 AND length(data) <= ?1 THEN data END "
                                        "FROM entries WHERE path >= ?2 AND path < ?3 ORDER BY path");
            q.integer(1, limit);
            if (!key.isEmpty()) q.text(2, key + '/').text(3, key + '0');
            QJsonArray entries;
            QByteArray data;
            const qsizetype skip = key.isEmpty() ? 0 : key.size() + 1;
            while (q.row()) {
                QJsonObject e{{"path", q.str(0).mid(skip)}, {"folder", q.num(1) != 0}, {"modified", double(q.num(2))}, {"size", double(q.num(3))}};
                if (!q.num(1)) {
                    if (q.null(4)) {
                        e["whole"] = false;
                    } else {
                        e["at"] = double(data.size());
                        data += q.bytes(4);
                    }
                }
                entries.append(e);
            }
            return answer(true, {{"entries", entries}}, data);
        }
        return refuse("not a farm request: " + op.toStdString());
    }

    FarmServerOptions o_;
    sqlite3* db_ = nullptr;
    std::unique_ptr<QTcpServer> server_;
    std::string key_;
    std::map<QTcpSocket*, Client> clients_;
    std::map<QByteArray, Last> last_;
};

bool farmServerKey(const std::string& file, std::string* key, std::string* error, bool* made) {
    if (made) *made = false;
    QFile f(QString::fromStdString(file));
    if (f.open(QIODevice::ReadOnly)) {
        const QByteArray k = f.readAll().trimmed();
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
    QDir().mkpath(QFileInfo(f).absolutePath());
    if (!f.open(QIODevice::WriteOnly | QIODevice::NewOnly) || f.write(k + '\n') != k.size() + 1) {
        if (error) *error = "Cannot write the farm's key file " + file;
        return false;
    }
    f.close();
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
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
