#include "WorkCount.h"

#include <atomic>

namespace montage::work {

namespace {
std::atomic<int64_t> gCounts[int(Kind::Count)];
}

void add(Kind k, int64_t n) { gCounts[int(k)].fetch_add(n, std::memory_order_relaxed); }

int64_t count(Kind k) { return gCounts[int(k)].load(std::memory_order_relaxed); }

void Tally::restart() {
    for (int i = 0; i < int(Kind::Count); ++i) at_[i] = gCounts[i].load(std::memory_order_relaxed);
}

int64_t Tally::operator[](Kind k) const { return count(k) - at_[int(k)]; }

}  // namespace montage::work
