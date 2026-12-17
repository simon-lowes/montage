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

// Several devices at once (AggregateDevice.cpp): the settings' first device and each of `more`, as one stream.
std::unique_ptr<Stream> openAggregate(const DeviceSettings& s, int rate, const std::vector<std::string>& outputNames, StreamCallbacks callbacks,
                                      std::string* error);

}  // namespace montage::audiodev::detail
