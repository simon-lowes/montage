// Montage — the tests' thread keeps the scheduling it started with. SVT-AV1 makes a thread that opens an encoder
// real-time where it is allowed to (as root is); left so, every thread started afterwards is real-time as well, and
// four of them waiting in a loop keep the ones they wait for from running.
#pragma once

#include <QString>

#ifndef _WIN32
#include <pthread.h>
#include <sched.h>
#endif

namespace scheduling {

// This thread's policy and priority, "0/0" the ordinary ones. (On Linux from the kernel: glibc answers from what it last
// set itself, and misses a change made another way.)
inline QString now() {
#ifndef _WIN32
    int policy = 0;
    sched_param param{};
#ifdef __linux__
    const bool known = (policy = sched_getscheduler(0)) >= 0 && sched_getparam(0, &param) == 0;
#else
    const bool known = pthread_getschedparam(pthread_self(), &policy, &param) == 0;
#endif
    if (known) return QStringLiteral("%1/%2").arg(policy).arg(param.sched_priority);
#endif
    return QStringLiteral("0/0");
}

}  // namespace scheduling
