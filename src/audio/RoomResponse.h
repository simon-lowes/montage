// Montage — rooms: how reverberant a recording is (its decay time in each octave and how much of it is the room), a
// room's response made to measure (or read from an impulse-response file), and convolution with it, both offline
// and in real time (the Convolution Reverb effect). Dialogue Match (render/DialogueMatch.h) puts them together to make
// ADR sound as if it were recorded in the production take's room.
#pragma once

#include <array>
#include <complex>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "media/Decoder.h"

namespace montage {

// Octave bands, 125 Hz to 8 kHz.
constexpr int kRoomBands = 7;
// The Convolution Reverb effect's decay parameters, one per band; and the right side's, where it has its own (a room
// whose sides differ: absent, the right is as the left).
inline constexpr const char* kRoomDecayParams[kRoomBands] = {"rt_125", "rt_250", "rt_500", "rt_1k", "rt_2k", "rt_4k", "rt_8k"};
inline constexpr const char* kRoomRightDecayParams[kRoomBands] = {"rt_r_125", "rt_r_250", "rt_r_500", "rt_r_1k",
                                                                  "rt_r_2k",  "rt_r_4k",  "rt_r_8k"};
const std::array<double, kRoomBands>& roomBandCentres();

// In place, any power of two; the inverse is unscaled.
void fftInPlace(std::vector<std::complex<float>>& a, bool inverse);

// A room's shape: its decay time (RT60, seconds) in each octave and when the reverberation starts.
struct RoomShape {
    std::array<double, kRoomBands> rt60{{0.6, 0.6, 0.6, 0.6, 0.6, 0.5, 0.4}};
    double predelayMs = 12;
    bool operator==(const RoomShape&) const = default;
};
// The reverberant part of the room's response (no direct sound): noise decaying at each octave's own rate, starting
// after the pre-delay, with unit energy. Each channel (seed) is its own noise, so stereo is wide.
std::vector<float> roomImpulse(int sampleRate, const RoomShape& room, uint32_t seed = 1);
// An impulse response from a sound file, each channel at `sampleRate` (mono files give the same to both), scaled to
// unit energy over both channels, its silence at the end left out and at most 10 s kept. False with `error` if it
// cannot be read or is silent.
bool loadImpulseResponse(const std::string& path, int sampleRate, std::vector<float>& left, std::vector<float>& right,
                         std::string* error = nullptr);

// A true-stereo room: four responses, from the left input to the left and the right output and from the right input to
// each, so a sound on one side reaches both sides of the room each its own way, and the two sides' reverberation stays
// their own (left output = ll * left + rl * right; right output = lr * left + rr * right). Scaled so a sound in both
// inputs alike comes out with unit energy on each side.
struct StereoResponse {
    std::vector<float> ll, lr, rl, rr;
};
// Made to measure: each output side's two responses decay as that side's room (`left`, `right`), each its own noise.
StereoResponse roomResponse(int sampleRate, const RoomShape& left, const RoomShape& right);
// From a sound file: four channels are left to left, left to right, right to left and right to right (as true-stereo
// response files are laid out); two (one input to two outputs) or one are heard from both inputs alike. Trimmed and at
// most 10 s, as loadImpulseResponse. False with `error` if it cannot be read or is silent.
bool loadStereoResponse(const std::string& path, int sampleRate, StereoResponse& out, std::string* error = nullptr);
// Offline: mono `signal` in both inputs through a true-stereo room, into `left` and `right` (as long as the signal).
void convolveStereo(const std::vector<float>& signal, const StereoResponse& room, std::vector<float>& left, std::vector<float>& right);

// An impulse response made ready for convolution in blocks: its first block of taps as they are (back to front), the
// rest as the spectra of block-long parts. Made once, shared by every Convolver using it.
struct ConvolutionKernel {
    int block = 0;
    std::vector<float> head;
    std::vector<std::vector<std::complex<float>>> parts;
};
std::shared_ptr<const ConvolutionKernel> makeConvolutionKernel(const std::vector<float>& ir, int block = 512);

// Convolution with an impulse response in real time and without latency: its first block of taps directly, the rest
// in uniformly partitioned FFT blocks (overlap-save) that come due one block after their input is complete.
class Convolver {
public:
    void setImpulse(const std::vector<float>& ir, int block = 512) { setKernel(makeConvolutionKernel(ir, block)); }
    void setKernel(std::shared_ptr<const ConvolutionKernel> kernel);  // (silence before: nothing carried over)
    const std::shared_ptr<const ConvolutionKernel>& kernel() const { return kernel_; }
    bool empty() const { return !kernel_ || kernel_->head.empty(); }
    void reset();
    // `n` samples of output (the response's alone, no dry sound) for `n` of input; `stride` steps through
    // interleaved buffers. `in` and `out` may be the same.
    void process(const float* in, float* out, int n, int stride = 1);

private:
    std::shared_ptr<const ConvolutionKernel> kernel_;
    std::vector<std::vector<std::complex<float>>> inputs_;  // the spectra of the latest input frames (a ring)
    size_t newest_ = 0;
    std::vector<float> history_;  // the last `block` inputs, kept twice over
    size_t at_ = 0;
    std::vector<float> previous_, current_, tail_;  // the input frame before, this one, and the later taps' output now
    int pos_ = 0;
    std::vector<std::complex<float>> work_;
};

// Offline: `signal` (mono) convolved with `ir`, as long as the signal.
std::vector<float> convolve(const std::vector<float>& signal, const std::vector<float>& ir);

// How a recording's room sounds, measured blind from the speech in it.
struct RoomEstimate {
    std::array<double, kRoomBands> rt60{};  // per octave (0 where no decay could be followed)
    double broadband = 0;                   // 500 Hz to 4 kHz, as De-Reverb measures it
    int bandsFound = 0;
    // The bands where none was found, filled from the nearest found (or the broadband time).
    RoomShape shape() const;
};
// The decay time in the octave around `centreHz` (0 if fewer than three falls could be followed).
double bandReverbTime(const std::vector<float>& mono, int sampleRate, double centreHz);
RoomEstimate estimateRoom(const std::vector<float>& mono, int sampleRate);
// How much late reverberation there is (dB): in the quieter moments, the sound against what a room of this decay time
// would hold there with as much reverberant energy as direct (300 Hz to 4 kHz, the noise floor taken out). Adding
// more of a room raises it; dry speech is far below 0 dB. -60 if it cannot be told.
double lateReverbDb(const std::vector<float>& mono, int sampleRate, double rt60);
}  // namespace montage
