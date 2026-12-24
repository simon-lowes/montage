// Montage — the Media eXchange Layer (MXL, through its library: scripts/build-mxl.sh): media shared with other
// programs on this computer through shared memory, grain by grain, without copies over a network.
//  - A flow is a ring of grains (one picture each, 10-bit 4:2:2 as V210 lines) or of samples (one ring a channel, 32-bit
//    float), in a domain (a folder on a memory-backed file system: /dev/shm/mxl by default), named by its UUID and
//    described by an NMOS flow definition (JSON). Grains are numbered by the time since the epoch (TAI) at the flow's
//    rate, so every program on the computer agrees which grain is which picture.
//  - The MXL reference output (output::makeMxlBackend, render/ReferenceOutput.h): the program as a video flow and an
//    audio flow whose definitions its sdp() gives (each with its id), paced by the computer's clock.
//  - Writer and Reader: one flow written or read, grain by grain or sample by sample (and Capture's tests read back
//    what an output wrote).
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/Model.h"
#include "render/ReferenceOutput.h"

namespace montage::mxl {

// Whether this build has MXL (else why not).
bool available(std::string* why = nullptr);
// The domain programs use unless told otherwise: /dev/shm/mxl (Linux), the temporary folder's mxl elsewhere.
std::string defaultDomain();
// A new flow id (a random UUID, lower case).
std::string newFlowId();

// NMOS flow definitions for MXL: 10-bit 4:2:2 pictures (V210 lines) at `fps` frames a second, in `colorSpace`
// ("BT709", "BT2020"), progressive or interlaced (the upper field first, or the lower: MXL then writes each frame as two
// grains, its fields in time order, at twice `fps`, which it takes only at 25 and 30000/1001); float sound at 48 kHz.
enum class Scan { Progressive, UpperFirst, LowerFirst };
std::string videoFlowDefinition(const std::string& id, const std::string& label, int width, int height, Rational fps,
                                const std::string& colorSpace = "BT709", Scan scan = Scan::Progressive);
std::string audioFlowDefinition(const std::string& id, const std::string& label, int channels, int rate = 48000);

// The grain (or, for sound, the sample) a time stands at, by MXL's numbering: TAI nanoseconds since the epoch at the
// flow's rate. now() is MXL's own clock.
uint64_t indexAt(uint64_t taiNs, Rational rate);
uint64_t timeOf(uint64_t index, Rational rate);
uint64_t now();

class Writer {
public:
    Writer();
    ~Writer();  // releases the flow (other programs' readers see it end)
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;

    // Creates the flow in `domain` (or opens it, when a flow with that id is there already), as `definition` describes.
    bool open(const std::string& domain, const std::string& definition, std::string* error = nullptr);
    void close();
    bool isVideo() const;
    // A video flow: one picture as grain `index`, `height` rows of V210 `stride` bytes apart (each row's bytes as MXL's
    // slice, its padding included). An interlaced flow's grain is a field: half the rows (a frame's every other row,
    // its first given and `stride` twice the frame's).
    bool writeGrain(uint64_t index, const uint8_t* v210, size_t stride, std::string* error = nullptr);
    // A sound flow: `frames` samples of each channel, interleaved, ending before sample `endIndex` (the first is
    // endIndex - frames; each write starts where the last ended, or later).
    bool writeSamples(uint64_t endIndex, const float* interleaved, int frames, std::string* error = nullptr);
    // The bytes of one row (V210, padded) and the grains the ring holds; the samples a write may give at most.
    size_t rowBytes() const;
    int grainCount() const;
    size_t maxSamples() const;

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

class Reader {
public:
    Reader();
    ~Reader();
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;

    // Opens flow `flowId` in `domain` (false with the reason: no such flow, or one Montage does not read).
    bool open(const std::string& domain, const std::string& flowId, std::string* error = nullptr);
    void close();
    // Its definition (JSON, as its writer gave it), kind and shape.
    std::string definition() const;
    bool isVideo() const;
    int width() const, height() const, channels() const;
    Rational rate() const;  // grains (or samples) a second
    // The last grain (or sample, exclusive) written; 0 before any.
    uint64_t head() const;
    // Grain `index` whole (V210 rows, `rowBytes` each), waited for up to `timeoutMs`: false with the reason when it
    // did not come in time, has gone from the ring, or its writer marked it invalid.
    bool readGrain(uint64_t index, int timeoutMs, std::vector<uint8_t>& v210, size_t* rowBytes = nullptr, std::string* error = nullptr);
    // `frames` samples of every channel ending before sample `endIndex`, interleaved, waited for up to `timeoutMs`.
    bool readSamples(uint64_t endIndex, int frames, int timeoutMs, std::vector<float>& interleaved, std::string* error = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}  // namespace montage::mxl
