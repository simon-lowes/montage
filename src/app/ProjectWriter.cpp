#include "ProjectWriter.h"

#include <QPointer>
#include <algorithm>
#include <chrono>
#include <utility>

namespace montage {

ProjectWriter::ProjectWriter(QObject* parent) : QObject(parent) {}

ProjectWriter::~ProjectWriter() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
        held_ = false;
    }
    changed_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void ProjectWriter::add(const QString& kind, Step write, Step told, Queue queue) {
    {
        std::lock_guard lock(mutex_);
        if (queue == Queue::InPlace) std::erase_if(waiting_, [&](const Job& j) { return j.kind == kind; });
        waiting_.push_back({kind, std::move(write), std::move(told)});
        if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
    }
    changed_.notify_all();
}

void ProjectWriter::drop(const QString& kind) {
    std::lock_guard lock(mutex_);
    std::erase_if(waiting_, [&](const Job& j) { return j.kind == kind; });
}

bool ProjectWriter::busy() const {
    std::lock_guard lock(mutex_);
    return writing_ || !waiting_.empty() || !written_.empty();
}

void ProjectWriter::hold(bool on) {
    {
        std::lock_guard lock(mutex_);
        held_ = on;
    }
    changed_.notify_all();
}

void ProjectWriter::run() {
    std::unique_lock lock(mutex_);
    for (;;) {
        changed_.wait(lock, [this] { return stop_ || (!held_ && !waiting_.empty()); });
        if (waiting_.empty()) return;  // (told to stop, and everything asked for is written)
        Job job = std::move(waiting_.front());
        waiting_.pop_front();
        writing_ = true;
        lock.unlock();
        job.write();
        job.write = {};  // (its copy of the project let go here, not on the window's thread)
        lock.lock();
        writing_ = false;
        if (job.told) {
            written_.push_back(std::move(job.told));
            QMetaObject::invokeMethod(this, [this] { tell(); }, Qt::QueuedConnection);
        }
        changed_.notify_all();
    }
}

void ProjectWriter::tell() {
    // One at a time: what is told may open a message and run events, and the next be told from there.
    const QPointer<ProjectWriter> alive(this);
    for (;;) {
        Step next;
        {
            std::lock_guard lock(mutex_);
            if (written_.empty()) return;
            next = std::move(written_.front());
            written_.pop_front();
        }
        next();
        if (!alive) return;
    }
}

void ProjectWriter::wait() {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [this] { return !writing_ && waiting_.empty(); });
}

bool ProjectWriter::wait(int ms) {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, std::chrono::milliseconds(ms), [this] { return !writing_ && waiting_.empty(); });
}

void ProjectWriter::finish() {
    const QPointer<ProjectWriter> alive(this);
    for (;;) {
        {
            std::unique_lock lock(mutex_);
            changed_.wait(lock, [this] { return !writing_ && waiting_.empty(); });
            if (written_.empty()) return;
        }
        tell();
        if (!alive) return;
    }
}

}  // namespace montage
