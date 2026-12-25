// Montage — where a render farm keeps its jobs (render/RenderFarm.h): a folder every computer reaches (a network
// share), or a farm server's database on the local network (render/FarmServer.h: `montage-cli farm-server`), named
// "montage-farm://[key@]host[:port]". Both hold the same tree of small files (jobs/<id>/job.json, its claim, status
// and so on), and the farm's code reads and changes them only through a store, so either works for every job, node,
// segment and join.
//
// What the farm relies on is the same in both: a file is created only when it is not there (one claim of a job
// succeeds), a file or folder is renamed only onto nothing (one taking-back succeeds), a file is replaced whole, and a
// file's time is stamped by one clock (the share's, or the server's). A server does each change as one transaction in
// its database (SQLite, kept on its own disk, never on a share), and a change asked again after a lost connection is
// answered as the first was, never made twice.
#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace montage {

// One file or folder of a store's tree (FarmStore::tree).
struct FarmEntry {
    QString path;        // relative to the folder asked for
    QByteArray data;     // a file's, when it was no larger than asked
    int64_t modified = 0;
    int64_t size = 0;
    bool folder = false;
    bool whole = true;   // false: larger than asked, `data` left empty
};

class FarmStore {
public:
    virtual ~FarmStore() = default;

    // The store a farm names: a farm server's for "montage-farm://...", else the folder's.
    static std::shared_ptr<FarmStore> open(const std::string& farm);
    static bool isServer(const std::string& farm);
    // The farm as it is shown: a server's address without its key, or the folder as it is.
    static std::string shown(const std::string& farm);

    virtual bool server() const = 0;
    // Made ready: the folder and its jobs/ and nodes/ made, or the server reached and its key taken. False with
    // `error` when the farm cannot be used.
    virtual bool prepare(std::string* error) = 0;

    // Keys are paths below the farm, "/" between their names ("jobs/<id>/claim").
    virtual bool read(const QString& key, QByteArray* data) = 0;
    virtual bool write(const QString& key, const QByteArray& data) = 0;   // replaced whole
    virtual bool create(const QString& key, const QByteArray& data) = 0;  // only when nothing is there
    virtual bool remove(const QString& key) = 0;                          // a file
    virtual bool exists(const QString& key) = 0;                          // a file or a folder
    virtual bool rename(const QString& from, const QString& to) = 0;      // a file or folder, only onto nothing
    virtual bool removeAll(const QString& folder) = 0;                    // true when it is not there (any more)
    virtual bool makeFolder(const QString& folder) = 0;
    enum class Kind { Files, Folders };
    virtual QStringList list(const QString& folder, Kind kind) = 0;  // names, hidden ones too, by name
    virtual int64_t modified(const QString& key) = 0;                 // ms since 1970 by the store's clock; 0 missing
    // Every file and folder below `folder`, each file's data with it when no larger than `limit` bytes and not named in
    // `leaveOut` (a job's project: listed, its data not sent). A server answers in pages of bounded size, however large
    // the tree, so a farm of any size is listed whole.
    virtual std::vector<FarmEntry> tree(const QString& folder, int64_t limit, const QStringList& leaveOut = {}) = 0;
    // The store's clock now (ms since 1970): the server's, or 0 for a folder (whose files the share stamps). `started`
    // gets when the server last started, by the same clock (0 for a folder or an older server): nothing was written
    // while it was down, so a file is never judged older than that.
    virtual int64_t now(int64_t* started = nullptr) = 0;
    // Whether this thread's last operation failed because the farm could not be reached (its server down or away, its
    // folder gone), rather than finding nothing there: what failed then is not known to be missing.
    virtual bool lost() const = 0;
    // The folder on this computer, "" for a server's.
    virtual std::string folder() const { return {}; }
};

// How long a server's client keeps trying to reach it before an operation fails (ms; 20 s unless set): a server
// restarted meanwhile is reached again and the operation done once.
void setFarmServerPatience(int ms);
int farmServerPatience();
// (Testing: called by a folder's lost() when it finds the farm out of reach, before it says so.)
extern std::function<void()> farmFolderLostForTest;

}  // namespace montage
