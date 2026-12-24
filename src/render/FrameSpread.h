// Montage — frames made on several GPUs at once (render/GpuCompositor.h openDevices): a thread a device, each making
// the next frame not yet taken with its device in scope (gpu::DeviceScope), the frames handed back in order. An
// export draws on as many devices as are open (the Graphics devices setting); with one, it makes its frames itself, one
// after the other, as before.
#pragma once

#include <condition_variable>
#include <exception>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#include "core/Model.h"
#include "media/Image.h"

namespace montage {

class FrameSpread {
public:
    using Make = std::function<Image(FrameTime)>;
    // Frames from..to-1, each made by `make` on one of `devices` (0 to devices-1), at most `ahead` beyond the one taken
    // last (0: two a device). `make` is called from the spread's threads, several at once.
    FrameSpread(FrameTime from, FrameTime to, int devices, Make make, int ahead = 0);
    ~FrameSpread();  // (stops, waiting for the frames being made)
    FrameSpread(const FrameSpread&) = delete;
    FrameSpread& operator=(const FrameSpread&) = delete;

    // Frame f, waited for; frames are taken in order, from `from` on. Where its making threw, that exception is thrown
    // here, as it would be had the frame been made on the caller's own thread.
    Image take(FrameTime f);
    // The device frame f was made on (-1 before it was, and once it is long taken: kept for the last kDevicesKept
    // frames taken and those made since), and how many frames' devices are kept.
    int deviceOf(FrameTime f) const;
    size_t devicesKept() const;
    static constexpr FrameTime kDevicesKept = 64;

private:
    void work(int device);

    FrameTime from_, to_, next_, taken_;
    int ahead_;
    Make make_;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::map<FrameTime, Image> made_;
    std::map<FrameTime, int> madeOn_;
    std::map<FrameTime, std::exception_ptr> failed_;  // (frames whose making threw)
    bool stop_ = false;
    std::vector<std::thread> threads_;
};

// How many devices an export draws its frames on: those open, when it draws on the GPU (1 otherwise).
int exportDevices(bool gpu);

}  // namespace montage
