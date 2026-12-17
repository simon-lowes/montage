// Montage — the device layer's backends (audio/AudioDevice.h), each in a file of its own.
#pragma once

#include "AudioDevice.h"

namespace montage::audiodev::detail {

// JACK (JackDevice.cpp), its library loaded when first asked for.
bool jackLoadable();
std::vector<DeviceInfo> jackDevices(std::string* error);
std::unique_ptr<Stream> openJack(const DeviceSettings& s, int inputs, int outputs, const std::vector<std::string>& outputNames,
                                 StreamCallbacks callbacks, std::string* error);

// PortAudio (PortAudioDevice.cpp; stubs without MONTAGE_WITH_PORTAUDIO).
bool portAudioHas(Host h);
std::vector<DeviceInfo> portAudioDevices(Host h, std::string* error);
std::unique_ptr<Stream> openPortAudio(const DeviceSettings& s, int rate, int inputs, int outputs, StreamCallbacks callbacks,
                                      std::string* error);

// When the block a device's callback is called for began by the device's own clock (steady_clock nanoseconds), where
// its driver says so; set by the backend on the callback's thread just before it calls back, 0 where it does not say.
// (A callback can begin late; the time its driver gives for the block does not.) The aggregate follows a device's clock
// by it where it is given, and by when its callbacks begin where not.
void setBlockTime(int64_t steadyNs);
int64_t blockTime();

// A block's due time from a driver that gives, with each callback, how far the callback began after a time of its own
// for the block (`lag`, seconds: by the driver's clock, from its first sample in, or before its first sample out, a
// device latency off when the block is due). The least lag of the recent callbacks (those of the last 512 to 1024) is
// taken as on time, so the block is due that much less the lag before `nowNs` (when the callback began): due as a late
// callback's block was, however late it began. 0 where the driver gave no time (not finite, or more than a second off).
class BlockClock {
public:
    int64_t due(int64_t nowNs, double lag);

private:
    static constexpr int kWindow = 512;
    double least_ = 0, before_ = 0;  // (this window's least, and the last one's)
    int seen_ = 0;
    bool had_ = false;  // (a window before this one)
};

// Several devices at once (AggregateDevice.cpp): the settings' first device and each of `more`, as one stream.
std::unique_ptr<Stream> openAggregate(const DeviceSettings& s, int rate, const std::vector<std::string>& outputNames, StreamCallbacks callbacks,
                                      std::string* error);

}  // namespace montage::audiodev::detail
