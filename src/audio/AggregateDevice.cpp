// Montage — several sound devices at once (audio/AudioDevice.h DeviceSettings::more): one device is the clock, and the
// others follow it, each through rings of its own and a resampler whose ratio tracks how far that device's clock runs
// from the first's. The engine sees one device whose outputs and inputs are the first device's and then each other
// device's in turn.
//
// How the others are kept in step. Each other device's callback only copies: what the first device's callback has
// resampled for it out of one ring, what it hears into another; and it follows its own clock against the computer's
// (below), and publishes that, without a lock, with where its rings stand against its frames. The first device's
// callback follows its own clock the same way, works out from the two where the other device is at each of its frames,
// how far that is from where the frames it hands over and takes are meant to be, and sets the resamplers' ratios: the
// two clocks' rates against each other, and a proportional and integral term on the gap (a second or two to settle, at
// most 2000 parts per million). A gap of more than 64 frames (a device that was held up), or any a ring that ran dry
// or full leaves (frames known lost), is closed at once: silence put in, or frames passed over, and counted.
//
// A ring's frames are played, or taken, at their own time or not at all. Each side reads on by its own clock whether the
// frames are there or not, and what is written behind it is passed over: were the reader to wait for frames that come
// late, all that was already on its way would play late with them, by as much as the ring ran dry, until the other side
// had seen it.
//
// Following a clock. A callback can begin late (the computer busy elsewhere) but never early, so the time it begins
// less its frames at the device's rate is the device's clock plus how late it was: the least of those over 32
// callbacks is near the clock, and a line through those leasts over the last eight seconds is the clock and its slope
// (how fast the device runs against the computer). Each device's clock is so taken from its own on-time callbacks, and
// a late one moves nothing. Where a device's driver gives the time its block was due by its own clock, that is taken
// instead of when the callback began: it is not late however the callback is.
//
// Where they are meant to be: every device's sound leaves and arrives in step. The path through another device is the
// rings' cushion and that device's reported latency; the first device's own channels go through a delay line so that
// its path is as long as the longest, and the aggregate reports that latency, so recordings land as they do on one
// device.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "AudioDeviceInternal.h"
#include "RtGuard.h"

namespace montage::audiodev::detail {

namespace {

int64_t steadyNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

constexpr int kHalf = 8;        // the interpolator's taps each side of the point
constexpr int kTaps = 2 * kHalf;
constexpr int kPhases = 256;    // table steps between two samples (linear between them)
constexpr int kMaxFrames = 8192;  // the most frames of a callback the others take part in (the rest: silence there)
constexpr int kResync = 64;     // a gap of more frames than this is closed at once

double besselI0(double x) {
    double sum = 1, term = 1;
    for (int k = 1; k < 40; ++k) {
        term *= (x / (2 * k)) * (x / (2 * k));
        sum += term;
        if (term < 1e-12 * sum) break;
    }
    return sum;
}

// A windowed-sinc interpolator's table (Kaiser window, β 8): for each of kPhases + 1 fractions, the kTaps weights of
// the samples from kHalf - 1 before the point to kHalf after it, summing to 1. `cutoff` is a fraction of the input's
// Nyquist frequency.
std::vector<float> sincTable(double cutoff) {
    std::vector<float> h(size_t(kPhases + 1) * kTaps);
    const double beta = 8, norm = besselI0(beta);
    for (int p = 0; p <= kPhases; ++p) {
        const double frac = double(p) / kPhases;
        double sum = 0;
        std::array<double, kTaps> w{};
        for (int k = 0; k < kTaps; ++k) {
            const double x = double(k - (kHalf - 1)) - frac;
            const double s = std::fabs(x) < 1e-12 ? cutoff : std::sin(M_PI * cutoff * x) / (M_PI * x);
            const double t = std::clamp(x / kHalf, -1.0, 1.0);
            w[size_t(k)] = s * besselI0(beta * std::sqrt(std::max(0.0, 1 - t * t))) / norm;
            sum += w[size_t(k)];
        }
        for (int k = 0; k < kTaps; ++k) h[size_t(p) * kTaps + size_t(k)] = float(w[size_t(k)] / sum);
    }
    return h;
}

// Frames waiting to be interpolated (interleaved, `ch` channels), with the point the next output is taken at: `pos`
// frames in. The kHalf - 1 frames before it and kHalf after must be there.
struct Fifo {
    int ch = 0, cap = 0;
    std::vector<float> d;
    int have = 0;
    double pos = 0;
    int64_t base = 0;  // the stream's frame (of the side it is fed from) at d[0]

    void init(int channels, int capacity) {
        ch = channels;
        cap = capacity;
        d.assign(size_t(cap) * size_t(std::max(1, ch)), 0.0f);
        restart(0);
    }
    // Empty but for silence before the point, which is then `first` of the stream.
    void restart(int64_t first) {
        std::fill(d.begin(), d.end(), 0.0f);
        have = kHalf - 1;
        pos = kHalf - 1;
        base = first - (kHalf - 1);
    }
    int room() const { return cap - have; }
    bool canTake(double at) const { return at >= kHalf - 1 && int(at) + kHalf < have; }
    double point() const { return double(base) + pos; }  // the stream's frame the next output is taken at
    // What is no longer needed let go.
    void compact() {
        const int drop = int(pos) - (kHalf - 1);
        if (drop <= 0) return;
        std::memmove(d.data(), d.data() + size_t(drop) * size_t(ch), size_t(have - drop) * size_t(ch) * sizeof(float));
        have -= drop;
        pos -= drop;
        base += drop;
    }
    // One frame at `pos` into `out` (ch floats, every `stride`th).
    void take(const std::vector<float>& table, float* out, int stride) const {
        const int i0 = int(pos);
        const double p = (pos - i0) * kPhases;
        const int pi = std::min(kPhases - 1, int(p));
        const float pf = float(p - pi);
        const float* a = table.data() + size_t(pi) * kTaps;
        const float* b = a + kTaps;
        const float* x = d.data() + size_t(i0 - (kHalf - 1)) * size_t(ch);
        for (int c = 0; c < ch; ++c) {
            float s = 0;
            for (int k = 0; k < kTaps; ++k) s += x[size_t(k) * size_t(ch) + size_t(c)] * (a[k] + pf * (b[k] - a[k]));
            out[size_t(c) * size_t(stride)] = s;
        }
    }
};

// Frames handed from one thread to another (interleaved), without a lock.
struct Ring {
    int ch = 0;
    int64_t cap = 0;  // a power of two
    std::vector<float> d;
    std::atomic<int64_t> w{0}, r{0};  // the frame to write next, and to read next (past w where the ring ran dry)
    void init(int channels, int64_t frames) {
        ch = std::max(1, channels);
        cap = 1;
        while (cap < frames) cap <<= 1;
        d.assign(size_t(cap) * size_t(ch), 0.0f);
    }
    float* at(int64_t i) { return d.data() + size_t(i & (cap - 1)) * size_t(ch); }
};

// A device's clock against the computer's, from when its callbacks begin (seconds) and its frames by then: the time
// its frame 0 was at (the least of time - frames / rate over 32 callbacks, on a line through the last eight seconds').
struct Clock {
    double base = 0, baseT = 0;  // the line's value at its middle time
    double slope = 0;            // how fast it moves (seconds a second: below 0 where the device runs fast)
    double least = 0, leastT = 0;  // before there is a line: the least so far, and when
    bool fitted = false;
    int slopes = 0;              // lines fitted with a slope
    double span = 0;             // the time the line is fitted over
    // Where frame 0 is taken to be at time T.
    double at(double T) const { return fitted ? base + slope * (T - baseT) : least; }
};

// The least is taken over a set number of callbacks, the same for every device, not over a set time: a device that
// calls back four times as often would otherwise find, over the same time, a least nearer its callbacks' earliest,
// and lie that much early against the other (by more where callbacks wake unevenly, as Windows' timers have them).
// A line is then fitted through the leasts of the last eight seconds (their scatter averaged out, and the slope with
// it: a line's end is twice as uncertain as its middle, and the end is where it is read).
struct ClockFollower {
    static constexpr int kPerLeast = 32;   // callbacks
    static constexpr int kKept = 1024;     // leasts kept (eight seconds of 32-frame blocks at 96 kHz)
    static constexpr double kSpan = 8.0;   // seconds the line is fitted over
    static constexpr double kBroken = 0.02;  // seconds off the line that no clock drifts in the time of a least
    Clock c;
    std::array<double, kKept> times{}, leasts{};
    int kept = 0, newest = -1;
    int seen = 0;  // callbacks in the least being taken
    double least = 0, leastT = 0, tilt = 0;
    void add(double T, double off) {
        // (less the slope's part, so the least is the line's; only a slope from a second or more, as a slope from
        // less, its leasts scattered, would tilt the next leasts its way, and they the slope)
        if (seen == 0) tilt = c.span >= 1.0 ? c.slope : 0.0;
        const double d = off - tilt * T;
        if (seen == 0 || d < least) least = d, leastT = T;
        if (!c.fitted) c.least = least + tilt * leastT, c.leastT = leastT;
        if (++seen < kPerLeast) return;
        seen = 0;
        // (every one of them this far off the line: not late callbacks, but a device that lost time, or a computer that
        // slept. The line is begun again from here; it would lie between the two for eight seconds.)
        if (c.fitted && std::fabs(least + tilt * leastT - c.at(leastT)) > kBroken) kept = 0;
        newest = (newest + 1) % kKept;
        times[size_t(newest)] = leastT;
        leasts[size_t(newest)] = least + tilt * leastT;
        kept = std::min(kept + 1, kKept);
        fit();
    }
    void fit() {
        const double latest = times[size_t(newest)];
        double st = 0, sm = 0;
        int n = 0;
        for (int k = 0; k < kept; ++k) {
            const int i = (newest - k + kKept) % kKept;
            if (latest - times[size_t(i)] > kSpan) break;
            st += times[size_t(i)] - latest, sm += leasts[size_t(i)], ++n;
        }
        const double tm = st / n, mm = sm / n;
        double stt = 0, stm = 0;
        for (int k = 0; k < n; ++k) {
            const int i = (newest - k + kKept) % kKept;
            const double dt = times[size_t(i)] - latest - tm;
            stt += dt * dt, stm += dt * (leasts[size_t(i)] - mm);
        }
        c.base = mm, c.baseT = latest + tm, c.fitted = true;
        c.span = latest - times[size_t((newest - (n - 1) + kKept) % kKept)];
        // (a slope once the leasts span a tenth of a second)
        if (n >= 3 && c.span >= 0.1) {
            c.slope = stm / stt;
            ++c.slopes;
        }
    }
};

// What another device's callback publishes for the first's: a sequence count that is odd while it writes.
struct Published {
    std::atomic<uint64_t> seq{0};
    std::atomic<double> base{0}, baseT{0}, slope{0}, least{0}, leastT{0};  // its Clock
    std::atomic<bool> fitted{false};
    std::atomic<int> slopes{0};
    std::atomic<double> span{0};
    std::atomic<int64_t> inAhead{0};   // the input ring's frame its frame 0 is (the output ring's is its frame 0)
    std::atomic<double> lastT{0};      // when its last callback began
};

// What the first device's callback reads of it.
struct Seen {
    Clock clock;
    int64_t inAhead = 0;
    double lastT = 0;
};

struct Link {
    std::string name;
    int outCh = 0, inCh = 0;    // its channels in the aggregate
    int outAt = 0, inAt = 0;    // where they start there
    std::atomic<int> rate{48000};
    int buffer = 256;
    Ring out, in;
    Published pub;
    std::atomic<int64_t> underruns{0}, overruns{0}, resyncs{0};
    std::atomic<double> ppm{0};  // how far its clock runs from the first's, as followed (parts per million)
    std::atomic<bool> outStarted{false};  // its output ring has been filled (running dry now is an underrun)
    int64_t epochNs = 0;         // the time the clocks are counted from
    // (its callback's own)
    ClockFollower follower;
    int followedRate = 0;        // the rate it is followed at
    int64_t frames = 0;          // its frames since it opened
    // (the first device's callback's own)
    Fifo outFifo, inFifo;
    std::vector<float> table;  // the interpolator's, for the nominal ratio
    double latOut = 0, latIn = 0;  // its latencies (its frames)
    double iOut = 0, iIn = 0;  // the integral terms
    bool inStarted = false;
    int padIn = 0;             // the first device's frames of silence still to put in (a gap closed)
    int dropOut = 0;           // its frames still to pass over (a gap closed)
    Seen seen;                 // what it last published
    double ppmShown = 0;
    int64_t ppmSteps = 0;
    bool seenOk = false;
    bool offIn = false, offOut = false;  // the clocks' rates have been taken into the ratios
    // Frames known lost on a path (a ring run dry or full, on either side): the gap they leave is closed at once, not
    // steered away over seconds.
    bool slipIn = false, slipOut = false;
    int64_t inAheadWas = 0;

    // Its callback.
    void process(const float* input, int ic, float* output, int oc, int frames) noexcept {
        const rtguard::Scope scope;
        const int64_t now = steadyNs(), due = blockTime();
        const double T = double(now - epochNs) * 1e-9, At = due ? double(due - epochNs) * 1e-9 : T;
        // (at another rate, its frames so far count back to another time: its clock is followed afresh)
        const int nowRate = rate.load(std::memory_order_relaxed);
        if (nowRate != followedRate) follower = ClockFollower{}, followedRate = nowRate;
        follower.add(At, At - double(this->frames) / nowRate);
        const int64_t r0 = out.r.load(std::memory_order_relaxed), w0 = out.w.load(std::memory_order_acquire);
        const int n = int(std::clamp<int64_t>(w0 - r0, 0, frames));
        const int k = std::min(oc, outCh);
        for (int i = 0; i < frames; ++i) {
            float* dst = output + size_t(i) * size_t(oc);
            for (int c = 0; c < oc; ++c) dst[c] = 0.0f;
            if (i < n) {
                const float* src = out.at(r0 + i);
                for (int c = 0; c < k; ++c) dst[c] = src[c];
            }
        }
        if (n < frames && outStarted.load(std::memory_order_relaxed) && outCh > 0) underruns.fetch_add(1, std::memory_order_relaxed);
        // (the frames it ran dry for are its frames all the same: read on past them, so that they are passed over when
        // they do come, and the frames after them play when they were meant to)
        out.r.store(r0 + frames, std::memory_order_release);
        int64_t given = in.w.load(std::memory_order_relaxed);
        const int64_t inAhead = given - this->frames;
        if (inCh > 0 && input) {
            const int64_t rr = in.r.load(std::memory_order_acquire);
            const int m = int(std::clamp<int64_t>(in.cap - (given - rr), 0, frames));
            const int kc = std::min(ic, inCh);
            for (int i = 0; i < m; ++i) {
                float* dst = in.at(given + i);
                const float* src = input + size_t(i) * size_t(ic);
                for (int c = 0; c < inCh; ++c) dst[c] = c < kc ? src[c] : 0.0f;
            }
            if (m < frames) overruns.fetch_add(1, std::memory_order_relaxed);
            given += m;
            in.w.store(given, std::memory_order_release);
        }
        this->frames += frames;
        const uint64_t s = pub.seq.load(std::memory_order_relaxed);
        pub.seq.store(s + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        const Clock& c = follower.c;
        pub.base.store(c.base, std::memory_order_relaxed);
        pub.baseT.store(c.baseT, std::memory_order_relaxed);
        pub.slope.store(c.slope, std::memory_order_relaxed);
        pub.least.store(c.least, std::memory_order_relaxed);
        pub.leastT.store(c.leastT, std::memory_order_relaxed);
        pub.fitted.store(c.fitted, std::memory_order_relaxed);
        pub.slopes.store(c.slopes, std::memory_order_relaxed);
        pub.span.store(c.span, std::memory_order_relaxed);
        pub.inAhead.store(inAhead, std::memory_order_relaxed);
        pub.lastT.store(T, std::memory_order_relaxed);
        pub.seq.store(s + 2, std::memory_order_release);
    }

    // What it last published; false while it writes (try again) or before its first callback.
    bool read(Seen& seen) const {
        for (int tries = 0; tries < 8; ++tries) {
            const uint64_t a = pub.seq.load(std::memory_order_acquire);
            if (a & 1) continue;
            seen.clock.base = pub.base.load(std::memory_order_relaxed);
            seen.clock.baseT = pub.baseT.load(std::memory_order_relaxed);
            seen.clock.slope = pub.slope.load(std::memory_order_relaxed);
            seen.clock.least = pub.least.load(std::memory_order_relaxed);
            seen.clock.leastT = pub.leastT.load(std::memory_order_relaxed);
            seen.clock.fitted = pub.fitted.load(std::memory_order_relaxed);
            seen.clock.slopes = pub.slopes.load(std::memory_order_relaxed);
            seen.clock.span = pub.span.load(std::memory_order_relaxed);
            seen.inAhead = pub.inAhead.load(std::memory_order_relaxed);
            seen.lastT = pub.lastT.load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            if (pub.seq.load(std::memory_order_relaxed) == a) return a > 0;
        }
        return false;
    }
};

// A delay line of interleaved frames (the first device's own channels).
struct Delay {
    int ch = 0, length = 0;
    int64_t cap = 0, pos = 0;
    std::vector<float> d;
    void init(int channels, int frames) {
        ch = channels;
        length = std::max(0, frames);
        cap = 1;
        while (cap < length + kMaxFrames) cap <<= 1;
        d.assign(size_t(cap) * size_t(std::max(1, ch)), 0.0f);
        pos = 0;
    }
    // `frames` frames of `ch` channels (every `stride`th float, from `src`) in, the same frames `length` back out.
    void run(const float* src, int srcStride, float* dst, int dstStride, int frames) {
        if (ch <= 0) return;
        for (int i = 0; i < frames; ++i) {
            float* slot = d.data() + size_t((pos + i) & (cap - 1)) * size_t(ch);
            for (int c = 0; c < ch; ++c) slot[c] = src[size_t(i) * size_t(srcStride) + size_t(c)];
            const float* back = d.data() + size_t((pos + i - length) & (cap - 1)) * size_t(ch);
            for (int c = 0; c < ch; ++c) dst[size_t(i) * size_t(dstStride) + size_t(c)] = back[c];
        }
        pos += frames;
    }
};

class AggregateStream final : public Stream {
public:
    ~AggregateStream() override {
        quit_.store(true);
        preparer_.post();
        if (preparerThread_.joinable()) preparerThread_.join();
        main_.reset();  // (its callback is the one that reaches the others' rings)
        subs_.clear();
    }

    bool open(const DeviceSettings& s, int rate, const std::vector<std::string>& outputNames, StreamCallbacks cb, std::string* error) {
        cb_ = std::move(cb);
        // The others first, at the rate asked (each may run at its own: its ratio is then not one).
        DeviceSettings first = s;
        first.more.clear();
        mainOut_ = s.outputs > 0 ? std::clamp(s.outputs, 1, 64) : 2;
        mainIn_ = std::clamp(s.inputs, 0, 64);
        int outAt = mainOut_, inAt = mainIn_;
        epochNs_ = steadyNs();
        for (const MoreDevice& m : s.more) {
            auto link = std::make_shared<Link>();
            link->epochNs = epochNs_;
            link->outCh = std::clamp(m.outputs, 0, 64);
            link->inCh = std::clamp(m.inputs, 0, 64);
            if (link->outCh + link->inCh == 0) continue;
            if (outAt + link->outCh > 64 || inAt + link->inCh > 64) {
                if (error) *error = "More than 64 channels each way across the devices";
                return false;
            }
            link->outAt = outAt;
            link->inAt = inAt;
            outAt += link->outCh;
            inAt += link->inCh;
            DeviceSettings ds;
            ds.host = m.host;
            ds.output = m.output;
            ds.input = m.input;
            ds.sampleRate = s.sampleRate;
            ds.bufferFrames = s.bufferFrames;
            ds.clock = m.clock;
            ds.inputs = link->inCh;
            ds.autoConnect = s.autoConnect;
            StreamCallbacks sc;
            Link* raw = link.get();
            sc.process = [raw](const float* in, int ic, float* out, int oc, int frames) { raw->process(in, ic, out, oc, frames); };
            sc.rateChanged = [this, raw](int r) {
                raw->rate = r;
                askPrepare(0);
            };
            sc.lost = [this](const std::string& why) { tellLost(why); };
            // (the ring and its cushion before the callbacks can run)
            link->out.init(link->outCh, 4 * kMaxFrames);
            link->in.init(link->inCh, 4 * kMaxFrames);
            std::string err;
            auto stream = openStream(ds, rate, link->inCh, link->outCh, {}, std::move(sc), &err);
            if (!stream) {
                if (error) *error = "The device " + (m.output.empty() ? m.input : m.output) + " could not be opened: " + err;
                return false;
            }
            link->name = stream->device();
            link->rate = stream->sampleRate();
            link->buffer = stream->bufferFrames();
            links_.push_back(link);
            subs_.push_back(std::move(stream));
        }
        totalOut_ = outAt;
        totalIn_ = inAt;
        StreamCallbacks mc;
        mc.process = [this](const float* in, int ic, float* out, int oc, int frames) { process(in, ic, out, oc, frames); };
        mc.rateChanged = [this](int r) {
            rate_ = r;
            askPrepare(r);  // (the owner told once the cushions are made again for it)
        };
        mc.lost = [this](const std::string& why) { tellLost(why); };
        // (made before the first device's callback can run)
        inAll_.assign(size_t(kMaxFrames) * size_t(std::max(1, totalIn_)), 0.0f);
        outAll_.assign(size_t(kMaxFrames) * size_t(std::max(1, totalOut_)), 0.0f);
        scratch_.assign(size_t(kMaxFrames) * 64, 0.0f);
        std::vector<std::string> names(outputNames.begin(), outputNames.begin() + std::min<size_t>(outputNames.size(), size_t(mainOut_)));
        prepared_.store(false);
        main_ = openStream(first, rate, mainIn_, mainOut_, names, std::move(mc), error);
        if (!main_) return false;
        rate_ = main_->sampleRate();
        prepare();
        prepared_.store(true);  // (what prepare made is the callback's from here: published to it)
        // A rate changed later (the first device's, or another's) makes them again, away from the callbacks' threads.
        preparerThread_ = std::thread([this] { prepareWhenAsked(); });
        return true;
    }

    int sampleRate() const override { return rate_.load(); }
    int bufferFrames() const override { return main_->bufferFrames(); }
    int inputs() const override { return totalIn_; }
    int outputs() const override { return totalOut_; }
    Latency latency() const override {
        const Latency l = main_->latency();
        return {l.input + delayIn_, l.output + delayOut_};
    }
    int64_t xruns() const override {
        int64_t n = main_->xruns();
        for (const auto& s : subs_) n += s->xruns();
        for (const auto& l : links_) n += l->underruns.load() + l->overruns.load();
        return n;
    }
    std::string device() const override {
        std::string d = main_->device();
        for (const auto& l : links_) d += " + " + l->name;
        return d;
    }
    std::vector<std::string> ports() const override { return main_->ports(); }
    bool renameOutputs(const std::vector<std::string>& names) override { return main_->renameOutputs(names); }
    bool connect(const std::string& a, const std::string& b) override { return main_->connect(a, b); }
    std::vector<std::string> clockSources() const override { return main_->clockSources(); }
    std::string clock() const override { return main_->clock(); }
    double load() const override { return main_->load(); }
    std::vector<LinkStatus> links() const override {
        std::vector<LinkStatus> out;
        for (const auto& l : links_) {
            LinkStatus st;
            st.device = l->name;
            st.rate = l->rate.load();
            st.outputs = l->outCh;
            st.inputs = l->inCh;
            st.firstOutput = l->outAt;
            st.firstInput = l->inAt;
            st.ppm = l->ppm.load();
            st.underruns = l->underruns.load();
            st.overruns = l->overruns.load();
            st.resyncs = l->resyncs.load();
            out.push_back(st);
        }
        return out;
    }

private:
    void tellLost(const std::string& why) {
        if (lostTold_.exchange(true)) return;
        if (cb_.lost) cb_.lost(why);
    }

    // A device's rate changed (on its callback's thread, maybe within the first device's callback): the callback goes
    // silent at once and the preparer makes the cushions again for the new rate; `told` (not 0) is then passed on.
    void askPrepare(int told) {
        if (told) toldRate_.store(told);
        prepared_.store(false);  // (what was made for the rate before is not steered by at the new one)
        prepareAsked_.store(true);
        preparer_.post();
    }
    void prepareWhenAsked() {
        while (!quit_.load()) {
            preparer_.wait(200);
            if (quit_.load() || !prepareAsked_.exchange(false)) continue;
            // (the callback seen out of the structures before they are made again: it checks prepared_ inside busy_,
            // both sequentially consistent, so either it sees prepared_ false or this sees it busy and waits)
            prepared_.store(false);
            while (busy_.load()) std::this_thread::yield();
            rate_ = main_->sampleRate() > 0 ? main_->sampleRate() : rate_.load();
            prepare();
            prepared_.store(true);
            if (const int r = toldRate_.exchange(0); r && cb_.rateChanged) cb_.rateChanged(r);
        }
    }

    // The cushions, delay lines and interpolators, from the devices' latencies and buffers.
    void prepare() {
        const Latency ml = main_->latency();
        const double R = rate_.load();
        const int N = main_->bufferFrames();
        // Each path's length in the first device's frames, at the least cushion; then the longest, which all are made.
        double needOut = ml.output, needIn = ml.input;
        for (size_t j = 0; j < links_.size(); ++j) {
            Link& l = *links_[j];
            const Latency sl = subs_[j]->latency();
            const double rho = double(l.rate.load()) / R;
            // (its buffer and the first's, the interpolator's reach, and 4 ms for a callback that begins late)
            const double spare = 0.002 * l.rate.load(), minOut = l.buffer + N * rho + kHalf + spare, minIn = minOut;
            if (l.outCh > 0) needOut = std::max(needOut, (minOut + sl.output) / rho);
            if (l.inCh > 0) needIn = std::max(needIn, (minIn + sl.input) / rho);
        }
        delayOut_ = int(std::ceil(needOut - ml.output));
        delayIn_ = int(std::ceil(needIn - ml.input));
        for (size_t j = 0; j < links_.size(); ++j) {
            Link& l = *links_[j];
            const Latency sl = subs_[j]->latency();
            const double rho = double(l.rate.load()) / R;
            l.latOut = sl.output, l.latIn = sl.input;
            l.table = sincTable(0.94 * std::min(1.0, rho));
            l.outFifo.init(l.outCh, kMaxFrames + 4 * kTaps);
            l.inFifo.init(l.inCh, int(kMaxFrames * std::max(1.0, rho) * 1.01) + 4 * kTaps);
            // (and its steering begun afresh, as when it opened: frames still to pass over or pad, from before, would
            // otherwise be taken at the new rate, and the path closed block after block for a second or more)
            l.inStarted = false, l.outStarted.store(false);
            l.padIn = l.dropOut = 0;
            l.iIn = l.iOut = 0;
            l.slipIn = l.slipOut = false;
            l.offIn = l.offOut = false;
        }
        pathOut_ = ml.output + delayOut_, pathIn_ = ml.input + delayIn_;
        outDelay_.init(mainOut_, delayOut_);
        inDelay_.init(mainIn_, delayIn_);
        mainFrames_ = 0;
        mainClock_ = ClockFollower{};
    }

    // The first device's callback.
    void process(const float* in, int ic, float* out, int oc, int frames) noexcept {
        const rtguard::Scope scope;
        busy_.store(true);
        struct Done {
            std::atomic<bool>& b;
            ~Done() { b.store(false); }
        } leaving{busy_};
        if (!prepared_.load()) {
            std::fill(out, out + size_t(frames) * size_t(oc), 0.0f);
            return;
        }
        const int64_t now = steadyNs(), due = blockTime();
        const double T = double(now - epochNs_) * 1e-9, At = due ? double(due - epochNs_) * 1e-9 : T;
        const double R = rate_.load();
        mainClock_.add(At, At - double(mainFrames_) / R);
        // (each other device as it last said; one that has not called back for a quarter of a second is not steered)
        for (auto& lp : links_) lp->seenOk = lp->read(lp->seen) && T - lp->seen.lastT < 0.25;
        for (int done = 0; done < frames;) {
            const int n = std::min(kMaxFrames, frames - done);
            block(in ? in + size_t(done) * size_t(ic) : nullptr, ic, out + size_t(done) * size_t(oc), oc, n, R);
            done += n;
        }
    }

    void block(const float* in, int ic, float* out, int oc, int n, double R) noexcept {
        const int64_t M = mainFrames_;
        // In: the first device's own (delayed), then each other's, resampled to this rate.
        std::fill(inAll_.begin(), inAll_.begin() + size_t(n) * size_t(std::max(1, totalIn_)), 0.0f);
        if (mainIn_ > 0 && in) {
            for (int i = 0; i < n; ++i)
                for (int c = 0; c < mainIn_; ++c) scratch_[size_t(i) * size_t(mainIn_) + size_t(c)] = c < ic ? in[size_t(i) * size_t(ic) + size_t(c)] : 0.0f;
            inDelay_.run(scratch_.data(), mainIn_, inAll_.data(), totalIn_, n);
        }
        for (auto& lp : links_) takeIn(*lp, n, R, M);
        // The engine's callback, for every channel.
        if (cb_.process) cb_.process(inAll_.data(), totalIn_, outAll_.data(), totalOut_, n);
        // Out: the first device's own (delayed), and each other's to its ring.
        if (oc > 0) {
            const int k = std::min(oc, mainOut_);
            for (int i = 0; i < n; ++i)
                for (int c = 0; c < mainOut_; ++c) scratch_[size_t(i) * size_t(mainOut_) + size_t(c)] = outAll_[size_t(i) * size_t(totalOut_) + size_t(c)];
            std::vector<float>& delayed = scratch_;  // (in place: run reads frame i before writing it)
            outDelay_.run(scratch_.data(), mainOut_, delayed.data(), mainOut_, n);
            for (int i = 0; i < n; ++i)
                for (int c = 0; c < oc; ++c) out[size_t(i) * size_t(oc) + size_t(c)] = c < k ? delayed[size_t(i) * size_t(mainOut_) + size_t(c)] : 0.0f;
        }
        for (auto& lp : links_) giveOut(*lp, n, R, M);
        mainFrames_ = M + n;
    }

    // When the first device's frame `x` is (seconds from the epoch, as its clock is followed).
    double mainTime(double x, double R) const {
        const double guess = x / R + mainClock_.c.base;
        return x / R + mainClock_.c.at(guess);
    }
    // Another device's frame at that time.
    static double framesAt(const Link& l, double T) { return l.rate.load(std::memory_order_relaxed) * (T - l.seen.clock.at(T)); }
    // How much faster the other device runs than its rate says, against the first (once both slopes are known).
    // (once both lines span half a second: before, the integral term follows the rate alone)
    double rateOff(const Link& l) const {
        return mainClock_.c.span >= 0.5 && l.seen.clock.span >= 0.5 ? mainClock_.c.slope - l.seen.clock.slope : 0.0;
    }

    // The proportional and integral step on a gap `e` (frames at the other device's rate), with the time between steps
    // `dt`: a ratio's fraction to change by.
    static constexpr double kP = 3.8, kI = 3.55;
    static double steer(double e, double& integral, double rate, double dt) {
        const double kp = kP / rate, ki = kI / rate;
        // (a gap of more than 8 frames counts as 8 here: one the clocks' first readings leave would otherwise wind the
        // integral up, and it overshoot for seconds; counted at all, a rate the integral still holds wrongly is undone)
        integral = std::clamp(integral + std::clamp(e, -8.0, 8.0) * dt, -2e-3 / ki, 2e-3 / ki);
        return std::clamp(kp * e + ki * integral, -2e-3, 2e-3);
    }

    // The rate it is followed at, as shown (over two seconds or so).
    static void followed(Link& l, double ppm, double dt) {
        l.ppmShown = l.ppmSteps++ == 0 ? ppm : l.ppmShown + (ppm - l.ppmShown) * std::min(1.0, dt / 2);
        l.ppm.store(l.ppmShown, std::memory_order_relaxed);
    }

    void takeIn(Link& l, int n, double R, int64_t M) {
        if (l.inCh <= 0) return;
        float* dst = inAll_.data() + size_t(l.inAt);
        if (!l.seenOk) {
            l.inStarted = false, l.padIn = 0;  // (silence there, and in step again when it is back)
            return;
        }
        const double rate = l.rate.load(), rho = rate / R;
        Fifo& f = l.inFifo;
        // The input ring's frame the first device's frame M is to be taken from: that device's frame heard when the
        // first's own input heard it (its path's frames back, by its clock), its latency on. (Each length taken by its
        // own device's clock, as followed: by the rates as named, a device 1000 ppm off would be 1.5 frames out.)
        const double want = double(l.seen.inAhead) + framesAt(l, mainTime(double(M) - pathIn_, R)) + l.latIn;
        // (less the silence still to put in, by which it will have caught up: silence asked for by a clock read wrongly
        // for one block is so asked for anew at the next, not played out)
        double e = want + l.padIn * rho - f.point();
        const bool slip = l.inStarted && (l.slipIn || l.seen.inAhead != l.inAheadWas);
        l.inAheadWas = l.seen.inAhead, l.slipIn = false;
        if (!l.inStarted || std::fabs(e) > kResync || (slip && std::fabs(e) >= 0.5)) {
            if (l.inStarted) l.resyncs.fetch_add(1, std::memory_order_relaxed);
            // Taken from where it should be: frames passed over (those not there yet too, as they come), or silence
            // first.
            const int64_t at = int64_t(std::floor(want));
            int64_t r = l.in.r.load(std::memory_order_relaxed);
            // (Reading on past what has come goes by the clocks, and theirs are wrong for a moment where a device lost
            // time: taken from further back again, it must not wait for that device to reach where it had read to, which
            // can be minutes on. What has come and was passed over is not gone back to.)
            if (const int64_t w = l.in.w.load(std::memory_order_acquire); at < r && w < r) {
                r = std::max(at, w);
                l.in.r.store(r, std::memory_order_release);
            }
            l.padIn = 0;
            if (at >= r) {
                l.in.r.store(at, std::memory_order_release);
                f.restart(at);
                f.pos += want - double(at);
            } else {
                // (not yet there: silence until it is)
                f.restart(r);
                l.padIn = int(std::ceil(std::min((double(r) - want) / rho, 1e9)));
            }
            if (!slip) l.iIn = 0;  // (frames lost leave the rate as it was)
            e = 0;
        }
        const double dt = n / R, off = rateOff(l);
        if (off != 0 && !l.offIn) l.iIn = 0, l.offIn = true;  // (the rate as followed, not the integral, holds it now)
        const double step = rho * (1 + off + steer(e, l.iIn, rate, dt));
        if (l.outCh <= 0) followed(l, (off + kI / rate * l.iIn) * 1e6, dt);
        int i = 0;
        for (; i < n && l.padIn > 0; ++i, --l.padIn) {}
        for (; i < n; ++i) {
            // (frames from the ring as they are needed)
            while (!f.canTake(f.pos) && f.room() > 0) {
                const int64_t r = l.in.r.load(std::memory_order_relaxed), w = l.in.w.load(std::memory_order_acquire);
                const int got = int(std::min<int64_t>({w - r, int64_t(f.room()), int64_t(kHalf + 64)}));
                if (got <= 0) break;
                for (int k = 0; k < got; ++k) std::memcpy(f.d.data() + size_t(f.have + k) * size_t(f.ch), l.in.at(r + k), size_t(f.ch) * sizeof(float));
                f.have += got;
                l.in.r.store(r + got, std::memory_order_release);
            }
            if (!f.canTake(f.pos)) {
                l.underruns.fetch_add(1, std::memory_order_relaxed);
                l.slipIn = true;
                break;  // (the rest silence; the gap is closed next time)
            }
            f.take(l.table, dst + size_t(i) * size_t(totalIn_), 1);
            f.pos += step;
            if (f.pos > f.cap / 2) f.compact();
        }
        f.compact();
        l.inStarted = true;
    }

    void giveOut(Link& l, int n, double R, int64_t M) {
        if (l.outCh <= 0) return;
        Fifo& f = l.outFifo;
        if (!l.seenOk) {
            // (nothing handed over; in step again when it is back)
            l.outStarted = false, l.dropOut = 0;
            f.restart(M + n);
            return;
        }
        const double rate = l.rate.load(), rho = rate / R;
        // This block's frames for it into the interpolator.
        const int take = std::min(n, f.room());
        for (int i = 0; i < take; ++i)
            for (int c = 0; c < f.ch; ++c)
                f.d[size_t(f.have + i) * size_t(f.ch) + size_t(c)] = outAll_[size_t(i) * size_t(totalOut_) + size_t(l.outAt + c)];
        f.have += take;
        // The output ring's frame the one it hands over next is meant to be: that device's frame when the first's frame
        // the interpolator is at is heard (its path's frames on, by its clock), less that device's latency.
        const int64_t w0 = l.out.w.load(std::memory_order_relaxed);
        // (less what is still to be passed over, as above)
        const double gap = double(w0) - (framesAt(l, mainTime(f.point() + pathOut_, R)) - l.latOut);
        double e = gap - l.dropOut;
        const bool slip = l.outStarted.load(std::memory_order_relaxed) && l.slipOut;
        l.slipOut = false;
        if (!l.outStarted.load(std::memory_order_relaxed) || std::fabs(e) > kResync || (slip && std::fabs(e) >= 0.5)) {
            if (l.outStarted.load(std::memory_order_relaxed)) l.resyncs.fetch_add(1, std::memory_order_relaxed);
            double left = 0;  // (what is left of the gap, under a frame)
            if (gap < 0) {
                // (silence first, as much as is missing; none where that device has read on past it already)
                const int64_t r = l.out.r.load(std::memory_order_acquire);
                const int64_t to = std::min(w0 + int64_t(std::ceil(-gap)), r + l.out.cap);
                for (int64_t k = std::max(w0, r); k < to; ++k) std::fill(l.out.at(k), l.out.at(k) + l.out.ch, 0.0f);
                l.out.w.store(to, std::memory_order_release);
                left = gap + double(to - w0);
                l.dropOut = 0;
            } else {
                // (too much waiting: this much passed over in what is handed over next)
                l.dropOut = int(std::min(gap, 1e9));
                left = gap - l.dropOut;
            }
            // (and the fraction of a frame by where the interpolator is, so the gap is closed exactly)
            if (left > 0 && left < 1) f.pos += left / rho;
            if (!slip) l.iOut = 0;  // (frames lost leave the rate as it was)
            e = 0;
        }
        const double dt = n / R, off = rateOff(l);
        if (off != 0 && !l.offOut) l.iOut = 0, l.offOut = true;  // (the rate as followed, not the integral, holds it now)
        const double step = (1 / rho) * (1 + steer(e, l.iOut, rate, dt)) / (1 + off);
        followed(l, (off - kI / rate * l.iOut) * 1e6, dt);
        int64_t w = l.out.w.load(std::memory_order_relaxed);
        const int64_t r = l.out.r.load(std::memory_order_acquire);
        float frame[64];
        while (f.canTake(f.pos)) {
            f.take(l.table, frame, 1);
            f.pos += step;
            if (l.dropOut > 0) {
                --l.dropOut;
                continue;
            }
            if (w - r >= l.out.cap) {
                l.overruns.fetch_add(1, std::memory_order_relaxed);
                l.slipOut = true;
                continue;
            }
            std::memcpy(l.out.at(w), frame, size_t(f.ch) * sizeof(float));
            ++w;
        }
        l.out.w.store(w, std::memory_order_release);
        l.outStarted.store(true, std::memory_order_relaxed);
        f.compact();
    }

    StreamCallbacks cb_;
    std::unique_ptr<Stream> main_;
    std::vector<std::unique_ptr<Stream>> subs_;
    std::vector<std::shared_ptr<Link>> links_;
    std::atomic<int> rate_{48000};
    std::atomic<bool> lostTold_{false};
    int mainOut_ = 2, mainIn_ = 0, totalOut_ = 2, totalIn_ = 0;
    std::atomic<int> delayOut_{0}, delayIn_{0};  // (read by latency() on any thread)
    double pathOut_ = 0, pathIn_ = 0;  // every path's length (the first device's frames)
    // The callback's structures made (by open, or the preparer after a rate change) and published to it; busy_ while
    // the callback runs. Atomic both: the first device's callback starts inside openStream, before prepare.
    std::atomic<bool> prepared_{false}, busy_{false}, prepareAsked_{false}, quit_{false};
    std::atomic<int> toldRate_{0};
    rtguard::Wake preparer_;
    std::thread preparerThread_;
    int64_t mainFrames_ = 0;
    int64_t epochNs_ = 0;
    ClockFollower mainClock_;
    std::vector<float> inAll_, outAll_, scratch_;
    Delay outDelay_, inDelay_;
};

}  // namespace

std::unique_ptr<Stream> openAggregate(const DeviceSettings& s, int rate, const std::vector<std::string>& outputNames, StreamCallbacks callbacks,
                                      std::string* error) {
    auto st = std::make_unique<AggregateStream>();
    if (!st->open(s, rate, outputNames, std::move(callbacks), error)) return nullptr;
    return st;
}

}  // namespace montage::audiodev::detail
