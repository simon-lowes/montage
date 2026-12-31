#include "WorkThreads.h"

#include <QCoreApplication>
#include <QThread>
#include <QThreadPool>

namespace montage {

namespace {

// (never deleted; the application waits at its end for what still runs, as it does for the shared pool's)
QThreadPool* made(int threads, void (*atEnd)()) {
    auto* p = new QThreadPool;
    p->setMaxThreadCount(threads);
    qAddPostRoutine(atEnd);
    return p;
}

}  // namespace

QThreadPool* longWork() {
    static QThreadPool* const pool = made(256, [] { longWork()->waitForDone(); });
    return pool;
}

QThreadPool* fileWork() {
    static QThreadPool* const pool = made(QThread::idealThreadCount(), [] { fileWork()->waitForDone(); });
    return pool;
}

QThreadPool* deviceWork() {
    static QThreadPool* const pool = [] {
        QThreadPool* p = made(16, [] { deviceWork()->waitForDone(); });
        p->setExpiryTimeout(1000);
        return p;
    }();
    return pool;
}

}  // namespace montage
