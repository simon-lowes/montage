// Montage — writes project files off the window's thread: the project itself (EditorState::save) and the versions kept
// of it (app/Recovery.h). One thread writes them one at a time, in the order they were asked for, so a version kept of
// a save is never of an older project than the save, and two saves in a row leave the later one. Each write works on a
// copy of the project of its own, taken when it was asked for; what the window learns of it (that it is saved, or why
// not) is told on the window's thread afterwards.
//
// The live recovery copy has a writer of its own (RecoveryManager): a save to a drive that stopped answering may take
// minutes, or never end, and the copy on this computer must not wait behind it.
//
// What needs the files as they were last asked to be (closing the window, opening another project, listing the
// versions) calls finish(), which waits for every write and for what it tells.
#pragma once

#include <QObject>
#include <QString>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace montage {

class ProjectWriter : public QObject {
public:
    using Step = std::function<void()>;

    explicit ProjectWriter(QObject* parent = nullptr);
    // Waits for the writes asked for; what they would tell the window is not told.
    ~ProjectWriter() override;

    // `write` runs on the writer's thread, `told` afterwards on this object's. With `inPlace`, one of the same kind
    // still waiting is not written at all (nor told): the newest wins.
    enum class Queue { InOrder, InPlace };
    void add(const QString& kind, Step write, Step told = {}, Queue queue = Queue::InOrder);
    // Takes out those of a kind still waiting.
    void drop(const QString& kind);
    // Writes waiting, under way or not yet told of.
    bool busy() const;
    // Waits until everything asked for is written, or for `ms` at most (whether it is, then); what is to be told waits
    // for its turn, or finish().
    void wait();
    bool wait(int ms);
    // Waits for every write, and tells what is to be told, also of writes asked for meanwhile. (Called on this
    // object's thread.)
    void finish();

    // For tests: nothing new begins to be written until let go on.
    void hold(bool on);

private:
    struct Job {
        QString kind;
        Step write, told;
    };
    void run();
    void tell();

    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<Job> waiting_;
    std::deque<Step> written_;  // to be told
    bool writing_ = false;
    bool held_ = false;
    bool stop_ = false;
    std::thread thread_;  // (started with the first write)
};

}  // namespace montage
