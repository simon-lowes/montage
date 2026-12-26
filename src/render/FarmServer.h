// Montage — a render farm's shared job database on the local network, with no cloud service: `montage-cli
// farm-server --database FILE` on one computer keeps the farm's jobs, claims, statuses and nodes' heartbeats in an
// SQLite database on its own disk (never on a share, where SQLite's locks cannot be trusted), and every controller (the
// app's Render Queue, `montage-cli farm`) and render node (`montage-cli node`) names the farm
// "montage-farm://KEY@host[:port]" instead of a folder. Everything a folder farm does works the same (segments, joins,
// two passes, packages, taking back a silent node's job), as the farm's code reads and changes the tree only through
// its store (render/FarmStore.h): one claim of a job succeeds (an insert in one transaction), and a node lost mid-job
// is noticed by its heartbeat as before, its job handed back for another. The jobs' outputs and media still go where
// the jobs say, on whatever storage the nodes reach.
//
// The server takes requests one at a time on one thread (each change one transaction), answers a change asked again
// after a lost connection from its memory (never doing it twice), and lets in only clients that prove they hold its
// key (HMAC over a nonce; the key never crosses the network). The key is made when the server first starts, in a file
// beside the database readable only by its owner (`--key-file`), unless it runs open (`--open`, a trusted network).
// It also watches the farm (render/RenderFarm.h watchFarm): a job whose node stopped answering is handed back and a
// stalled one notified even when no other node is running.
#pragma once

#include <QByteArray>
#include <QHostAddress>
#include <QObject>
#include <QString>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>

namespace montage {

struct FarmServerOptions {
    std::string database;  // the SQLite file (made when missing)
    std::string keyFile;   // "" = the database's name with ".key"
    bool open = false;     // no key asked (a trusted network)
    std::string address;   // "" = every address of this computer
    int port = 7451;       // 0 = any free one (tests)
    bool watch = true;     // hand back silent nodes' jobs and send stalled notifications itself
    int64_t staleMs = 60000;  // a node silent this long has its job handed back (as FarmNodeOptions::staleMs)
    // Before a client has proved it holds the key it may send only its short answer to the hello, and must do so within
    // `helloMs`; at most `maxWaiting` such clients, and `maxClients` in all, are let in at once (a
    // newcomer past the first takes the place of one waiting long; past the second it is closed at once).
    int helloMs = 10000;
    int maxWaiting = 32;
    int maxClients = 512;
    // A tree asked for in pages comes in answers of at most this many entries and (about) this many bytes of files' data.
    int treeEntries = 20000;
    int64_t treeData = 64 << 20;
    // One asked for whole (by a client from before pages) with more than this of files' data is refused.
    int64_t wholeTreeData = 64 << 20;
    std::function<void(const std::string&)> log;
};

// The key in what a key file holds: without white space around it, nor the mark (EF BB BF) that some editors put before
// text in UTF-8.
QByteArray farmKeyText(QByteArray text);
// The key in `file`: read, or made (32 random bytes as base64url, the file readable by its owner only) when missing.
bool farmServerKey(const std::string& file, std::string* key, std::string* error = nullptr, bool* made = nullptr);
// Whom failed keys are counted against: the address itself. (Not its IPv6 /64 network: every farm node of an office is
// in the same one, and one computer with an old key would keep them all out. Keys are 32 random bytes, so a stranger with
// many addresses gains nothing by them.)
QString farmPeerAddress(const QHostAddress& address);
// The changes farm servers in this process have waited onto the disk before answering (all but nodes' heartbeats and
// renders' progress), since it started.
int64_t farmServerSyncedChanges();
// The farm's name for a server at `host`:`port` with `key` ("montage-farm://KEY@host:port").
std::string farmServerUrl(const std::string& host, int port, const std::string& key);

class FarmServerCore;

// A server on the thread it is made on (which must run an event loop).
class FarmServer : public QObject {
public:
    explicit FarmServer(const FarmServerOptions& options, QObject* parent = nullptr);
    ~FarmServer() override;
    bool start(std::string* error = nullptr);
    int port() const;
    std::string key() const;
    int clients() const;

private:
    std::unique_ptr<FarmServerCore> core_;
};

// Runs a server and its watcher until `stopped` (asked every 200 ms): what `montage-cli farm-server` and its service
// run. False with `error` when it cannot start.
bool runFarmServer(const FarmServerOptions& options, const std::function<bool()>& stopped, std::string* error = nullptr,
                   const std::function<void(int port, const std::string& key)>& started = {});

// A server on a thread of its own (tests, and anything that hosts a farm beside other work).
class FarmServerThread {
public:
    ~FarmServerThread() { stop(); }
    bool start(const FarmServerOptions& options, std::string* error = nullptr);
    void stop();
    int port() const { return port_; }
    std::string key() const { return key_; }
    std::string url(const std::string& host = "127.0.0.1") const { return farmServerUrl(host, port_, key_); }

private:
    std::thread thread_;
    std::atomic<bool> stop_{false};
    int port_ = 0;
    std::string key_;
};

}  // namespace montage
