// Montage — frames made on several GPUs at once (render/FrameSpread.h).
#include "FrameSpread.h"

#include <algorithm>

#include "GpuCompositor.h"
#include "media/MediaPool.h"

namespace montage {

FrameSpread::FrameSpread(FrameTime from, FrameTime to, int devices, Make make, int ahead)
    : from_(from), to_(std::max(from, to)), next_(from), taken_(from), make_(std::move(make)) {
    devices = std::max(1, devices);
    ahead_ = ahead > 0 ? ahead : 2 * devices;
    for (int d = 0; d < devices; ++d)
        threads_.emplace_back([this, d, unread = UnreadFootage::here()] {
            const UnreadFootage::On watched(unread);  // (what they cannot read is the caller's to know of)
            work(d);
        });
}

FrameSpread::~FrameSpread() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    changed_.notify_all();
    for (std::thread& t : threads_) t.join();
}

void FrameSpread::work(int device) {
    const gpu::DeviceScope scope(device);
    for (;;) {
        FrameTime f;
        {
            std::unique_lock lock(mutex_);
            changed_.wait(lock, [&] { return stop_ || next_ >= to_ || next_ < taken_ + ahead_; });
            if (stop_ || next_ >= to_) return;
            f = next_++;
        }
        Image img;
        std::exception_ptr failed;
        try {
            img = make_(f);
        } catch (...) {
            // (thrown again where the frame is taken: the export reports it as it does a frame made on its own thread)
            failed = std::current_exception();
        }
        {
            std::lock_guard lock(mutex_);
            if (f >= taken_) {  // (unless passed over meanwhile)
                made_[f] = std::move(img);
                if (failed) failed_[f] = failed;
            }
            madeOn_[f] = device;
        }
        changed_.notify_all();
    }
}

Image FrameSpread::take(FrameTime f) {
    std::unique_lock lock(mutex_);
    // (frames passed over are let go, and the frames ahead counted from this one)
    if (f > taken_) {
        taken_ = f;
        made_.erase(made_.begin(), made_.lower_bound(f));
        changed_.notify_all();
    }
    // (which device made each frame is kept for the last few taken, not every frame of a long export)
    madeOn_.erase(madeOn_.begin(), madeOn_.lower_bound(taken_ - kDevicesKept));
    changed_.wait(lock, [&] {
        return made_.count(f) > 0 || f < from_ || f >= to_ || f < taken_ - kDevicesKept || (f < next_ && madeOn_.count(f) && !made_.count(f));
    });
    const auto it = made_.find(f);
    if (it == made_.end()) return {};
    Image img = std::move(it->second);
    made_.erase(it);
    std::exception_ptr failed;
    if (const auto e = failed_.find(f); e != failed_.end()) failed = e->second, failed_.erase(e);
    failed_.erase(failed_.begin(), failed_.lower_bound(f));  // (frames passed over: theirs let go too)
    taken_ = std::max(taken_, f + 1);
    lock.unlock();
    changed_.notify_all();
    if (failed) std::rethrow_exception(failed);
    return img;
}

size_t FrameSpread::devicesKept() const {
    std::lock_guard lock(mutex_);
    return madeOn_.size();
}

int FrameSpread::deviceOf(FrameTime f) const {
    std::lock_guard lock(mutex_);
    const auto it = madeOn_.find(f);
    return it == madeOn_.end() ? -1 : it->second;
}

int exportDevices(bool gpu) { return gpu ? std::max(1, gpu::deviceCount()) : 1; }

}  // namespace montage
