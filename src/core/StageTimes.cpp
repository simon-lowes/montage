// Montage — where the time of a frame goes (core/StageTimes.h).
#include "StageTimes.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

namespace montage::stages {

namespace {

std::atomic<bool> gOn{false};
std::mutex gMutex;
Totals gTotals;
std::map<std::string, double> gDelays;  // (tests)
thread_local Scope* tInner = nullptr;   // the stage this thread is in now

long long now() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

}  // namespace

void start() {
    std::lock_guard lock(gMutex);
    gTotals = {};
    gOn = true;
}

Totals stop() {
    std::lock_guard lock(gMutex);
    gOn = false;
    return gTotals;
}

bool measuring() { return gOn.load(std::memory_order_relaxed); }

void setDelayForTesting(const std::string& stage, double seconds) {
    std::lock_guard lock(gMutex);
    if (seconds > 0) gDelays[stage] = seconds;
    else gDelays.erase(stage);
}

Scope::Scope(const char* name) : name_(name) {
    if (!gOn.load(std::memory_order_relaxed)) return;
    on_ = true;
    parent_ = tInner;
    tInner = this;
    start_ = now();
}

Scope::~Scope() {
    if (!on_) return;
    double delay = 0;
    {
        std::lock_guard lock(gMutex);
        if (auto it = gDelays.find(name_); it != gDelays.end()) delay = it->second;
    }
    if (delay > 0) std::this_thread::sleep_for(std::chrono::duration<double>(delay));
    const long long total = now() - start_;
    tInner = parent_;
    if (parent_) parent_->children_ += total;
    const double own = double(std::max(0LL, total - children_)) * 1e-9;
    std::lock_guard lock(gMutex);
    if (!gOn) return;  // (the measurement ended meanwhile)
    gTotals.seconds[name_] += own;
    ++gTotals.calls[name_];
}

}  // namespace montage::stages
