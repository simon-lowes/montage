// Montage — audio devices for professional work (Monitoring › Audio device): JACK (through PipeWire's JACK library on
// Linux, or a system libjack, either loaded when Montage runs, never linked), and through PortAudio ALSA, Core Audio,
// WASAPI shared and exclusive (and ASIO, should a build ever include it). Qt Multimedia stays the default, and the
// fallback when a device cannot be opened.
//
// One duplex stream at a time, kept by the Engine: playback (each PlaybackController) adds outputs to it, recordings
// (Record Voiceover, ADR, talkback) add inputs. Each client works at its own sample rate (the sequence's); where the
// device runs at another, its sound is resampled both ways. Every input block comes with the timeline sample it
// belongs at: the sample the clock's playback had sent out a round trip of the device's frames before it (the device's
// reported input and output latencies, or a loopback measured where the user ran one), counted in the device's own
// frames from what each callback took, not from when the callbacks ran, so a recording lands where what was heard was
// played. Xruns (the device's own reports, or a callback too late) are counted.
//
// The device's callback only copies: sound is mixed a few blocks ahead on the engine's feed thread and waits in a ring,
// and what the inputs bring is handed on from a ring by the same thread. The callback takes no lock, allocates nothing
// and waits for nothing (audio/RtGuard.h counts if it ever does); a ring that runs dry is an underrun, counted too.
#pragma once

#include <QJsonObject>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace montage::audiodev {

enum class Host { Qt, Jack, Alsa, CoreAudio, Wasapi, WasapiExclusive, Asio, Loopback };

const char* hostId(Host h);  // "qt", "jack", "alsa", "coreaudio", "wasapi", "wasapi_exclusive", "asio", "loopback"
std::optional<Host> hostFromId(const std::string& id);
// Whether this build has the host at all (JACK everywhere but where no library can be found; the others with
// PortAudio on their own platforms; ASIO in no build yet; the loopback, a test device, always).
bool hostBuilt(Host h);
// The hosts that can be opened here now, Qt first (the loopback left out: it is for tests).
std::vector<Host> availableHosts();

struct DeviceInfo {
    std::string id;    // what DeviceSettings::output and input name
    std::string name;  // as the system names it
    int inputs = 0, outputs = 0;
    double defaultRate = 0;
};
// A host's devices (JACK: the clients with physical ports, "system" first).
std::vector<DeviceInfo> devices(Host h, std::string* error = nullptr);

constexpr int kMinBuffer = 32, kMaxBuffer = 2048;
int clampBuffer(int frames);  // to a power of two from 32 to 2048

// Another device used at once with the first (DeviceSettings::more): its outputs and inputs follow the first device's in
// the engine's channels, in the order the devices are listed. The first device is the clock; this one follows it, its
// sound resampled to keep in step however far its own clock runs from the first's (audio/AggregateDevice.cpp).
struct MoreDevice {
    Host host = Host::Qt;  // (Qt Multimedia's devices cannot be one: a host of this layer)
    std::string output, input;  // device ids, as DeviceSettings's
    int outputs = 2, inputs = 0;  // channels opened on it (0 to 64 each)
    std::string clock;          // "" the device's own
    bool operator==(const MoreDevice&) const = default;
};

struct DeviceSettings {
    Host host = Host::Qt;
    std::string output, input;  // device ids ("" the host's default; JACK: the client whose physical ports are joined)
    int sampleRate = 0;         // 0: the sequence's (JACK: the server's, whatever is asked)
    int bufferFrames = 256;     // 32 to 2048 (JACK: asked of the server)
    std::string clock;          // "" the device's own
    int inputs = 2;             // input channels opened (0 to 64)
    // Output channels opened on the first device when others are used at once (`more`): theirs follow these. 0: two.
    // (Alone, a device opens as many as the monitoring section needs.)
    int outputs = 0;
    std::vector<MoreDevice> more;  // other devices used at once, each following the first's clock
    std::vector<std::string> inputNames;  // the inputs' port names ("" or missing: "In N")
    bool autoConnect = true;    // JACK: ports joined to the physical ones in order
    // A loopback the user measured (output to input by a cable): the round trip in frames, and the rate and buffer it
    // was measured at (it holds only for them); 0 none.
    int loopbackFrames = 0, loopbackRate = 0, loopbackBuffer = 0;

    QJsonObject toJson() const;
    static DeviceSettings fromJson(const QJsonObject& o);
    bool operator==(const DeviceSettings& o) const;
    bool operator!=(const DeviceSettings& o) const { return !(*this == o); }
};

// An input's port name: its own, else "In N" (from 1).
std::string inputName(const DeviceSettings& s, int index);
// The input channels across every device the settings open (the first's, then each other's).
int totalInputs(const DeviceSettings& s);

struct Latency {
    int input = 0, output = 0;  // device frames, as the device reports them
};

// The frames a recording through the device arrives late by: the loopback measured at this rate and buffer, else the
// reported input and output latencies together. `measured` says which.
int roundTrip(const DeviceSettings& s, int rate, int buffer, Latency reported, bool* measured = nullptr);

// Where a click is in a recording (every `stride`th sample read): the first at or above half the loudest, -1 when
// nothing reaches `floor`.
int64_t findClick(const float* samples, int64_t n, int stride = 1, float floor = 0.05f);

// Places a recording's blocks on the timeline. Clocked (a playback to follow): blocks are passed over until one knows
// its timeline sample, and the take starts at `start` from there (silence first where that block is later, the frames
// before `start` passed over where it is earlier), and a later block more than a block (and at most two seconds) past
// where the take has reached (frames lost to an input overflow) is placed by its own sample again; a jump back, or
// further on, carries the take on from there. Unclocked: the first `fallback` frames
// (what arrived late from before the take began) are passed over and the rest kept as they come. `rate` is the take's
// (its seconds are counted in its own samples).
class TakeAligner {
public:
    TakeAligner(int64_t start = 0, bool clocked = false, int64_t fallback = 0, int rate = 48000)
        : start_(start), fallback_(fallback), rate_(rate > 0 ? rate : 48000), clocked_(clocked) {}
    struct Step {
        int64_t silence = 0;  // frames of silence before this block's
        int skip = 0;         // this block's first frames passed over
    };
    Step next(int64_t sample, int frames);
    bool started() const { return started_; }

private:
    int64_t start_, fallback_, rate_, skip_ = 0, next_ = 0;  // (next_: the timeline sample the take has reached)
    bool clocked_, started_ = false, placed_ = false;
};

// ---------------------------------------------------------------------------
// One open device: a duplex callback, interleaved float.

// Another device's part of a stream of several (DeviceSettings::more), as it runs.
struct LinkStatus {
    std::string device;
    int rate = 0;
    int outputs = 0, inputs = 0;
    int firstOutput = 0, firstInput = 0;  // its first channels among the engine's (from 0)
    double ppm = 0;                       // how far its clock runs from the first device's, as followed
    int64_t underruns = 0, overruns = 0;  // its rings run dry or full
    int64_t resyncs = 0;                  // gaps of more than 64 frames closed at once (it was held up, or ran dry)
};

struct StreamCallbacks {
    std::function<void(const float* in, int inputs, float* out, int outputs, int frames)> process;  // the audio thread
    std::function<void(int rate)> rateChanged;  // the device now runs at `rate` (any thread)
    std::function<void(const std::string& why)> lost;  // the device or server went away (any thread)
};

class Stream {
public:
    virtual ~Stream() = default;
    virtual int sampleRate() const = 0;
    virtual int bufferFrames() const = 0;
    virtual int inputs() const = 0;
    virtual int outputs() const = 0;
    virtual Latency latency() const = 0;
    virtual int64_t xruns() const = 0;
    virtual std::string device() const = 0;  // what it opened, as the system names it
    // JACK: the client's own ports, in full ("montage:L"); others none.
    virtual std::vector<std::string> ports() const { return {}; }
    // JACK: names the outputs after the speakers (in order); false where ports have no names.
    virtual bool renameOutputs(const std::vector<std::string>&) { return false; }
    // JACK: joins two ports by their full names.
    virtual bool connect(const std::string&, const std::string&) { return false; }
    // The clock sources the device offers (none: its own only), and the one in use.
    virtual std::vector<std::string> clockSources() const { return {}; }
    virtual std::string clock() const { return {}; }
    // How busy the callback keeps the device (0..1, -1 not known).
    virtual double load() const { return -1; }
    // Several devices at once: the others, as they run (none for one device).
    virtual std::vector<LinkStatus> links() const { return {}; }
};

// Opens `s.host` at `rate` (0: the device's own) with that many channels; the output ports named `outputNames`
// (JACK). Null with the reason on failure; Host::Qt opens nothing here.
std::unique_ptr<Stream> openStream(const DeviceSettings& s, int rate, int inputs, int outputs,
                                   const std::vector<std::string>& outputNames, StreamCallbacks callbacks, std::string* error);

// The loopback (Host::Loopback): an in-process device whose outputs come back on its inputs (output k on input k),
// late by the latencies it reports plus `unreported` frames, as an interface with a cable from output to input
// would. Paced in real time by a thread of its own; a callback that runs past its period is an xrun.
struct LoopbackOptions {
    int reportedInput = 0, reportedOutput = 0;  // frames
    int unreported = 0;                         // more frames of round trip it does not report
    bool unplugged = false;                     // gone (as a device unplugged): the one open is lost, none opens
    int openMs = 0;                             // how long an open takes (as a system listing its devices first)
    // Callbacks as a busy computer has them, chosen by `seed` (0 none; the same seed, the same callbacks): about one in
    // `lateEvery` run a buffer late (and the next made up at once after it), about one in `doubleEvery` taking two
    // buffers at once (its round trip then never less than two buffers).
    uint32_t seed = 0;
    int lateEvery = 0, doubleEvery = 0;
    // The device named ("loopback") gone, as an interface unplugged while the computer's own sound stays: the one open
    // by that name is lost and none opens by it, while the host's default (no device named) still opens.
    bool away = false;
    // Its clock this many parts per million fast (negative: slow), as two interfaces' clocks differ.
    double ppm = 0;
};
void setLoopbackOptions(const LoopbackOptions& o);
LoopbackOptions loopbackOptions();
// A second loopback, "loopback-b" (its devices' id; the first is "loopback"), to be used beside the first as another
// device at once: options of its own (its own clock among them), and its own counts.
void setSecondLoopbackOptions(const LoopbackOptions& o);
LoopbackOptions secondLoopbackOptions();
// The loopback open now: runs at `rate` from its next period (as a server whose rate is changed), reporting
// `reportedOutput` frames of output latency from then on (-1: as it did), or holds its next callback back for `ms`
// (an overload).
void loopbackChangeRate(int rate, int reportedOutput = -1);
void loopbackStall(int ms);
void secondLoopbackChangeRate(int rate);
void secondLoopbackStall(int ms);  // the same of the second loopback
// The loopback open now: the frames its outputs have taken, and of them those with sound on the first output (its own
// count, for checking what Montage counts as played); zero with none open.
struct LoopbackCounts {
    int64_t frames = 0, sounding = 0;
};
LoopbackCounts loopbackCounts();

// JACK: the library that would be loaded (MONTAGE_JACK_LIBRARY, PipeWire's, then the system's), "" when none loads.
std::string jackLibrary();

// ---------------------------------------------------------------------------
// The engine: the device Montage uses, shared by playback and recording.

struct EngineStatus {
    bool open = false;
    std::string error;  // why it is not open (or what went wrong last)
    Host host = Host::Qt;
    std::string device;
    int rate = 0, buffer = 0, inputs = 0, outputs = 0;
    Latency latency;
    int roundTrip = 0;      // what recordings are moved by (frames at `rate`)
    bool measured = false;  // from a measured loopback
    int64_t xruns = 0;
    int64_t underruns = 0;   // callbacks that found less mixed than they asked for (the computer did not keep up)
    int64_t inputsLost = 0;  // input blocks let go because nothing took them in time
    int cushion = 0;         // frames mixed ahead of the device
    int64_t resamplers = 0;  // resamplers built since the engine began (on the feed thread, never in the callback)
    bool standIn = false;    // the device named is gone: the host's own choice plays until it is back
    int64_t standInRetries = 0;  // times the device named was asked for again while the host's own choice stood in
    int rateChanges = 0;    // times the device's rate changed while open
    std::vector<std::string> ports;
    std::string clock;
    std::vector<std::string> clocks;
    double load = -1;
    std::vector<LinkStatus> more;  // the other devices used at once, as they run
};

class Engine {
public:
    Engine();
    ~Engine();
    static Engine& shared();

    // Opens the device the settings name (closes it for Host::Qt). Clients stay, and go on through the new device.
    void setSettings(const DeviceSettings& s);
    DeviceSettings settings() const;
    bool active() const;  // a device other than Qt Multimedia's is chosen
    bool isOpen() const;
    // The rate to open at when the settings leave it to the sequence (the program's; reopens when it changes).
    void setPreferredRate(int rate);
    // At least this many output channels (the monitoring section's); reopens when more are needed.
    void setOutputChannels(int channels);
    // The outputs' port names (the monitoring section's speakers, in channel order).
    void setOutputNames(const std::vector<std::string>& names);

    // An output: `render` fills `frames` frames of `channels` channels (interleaved) at `rate`, and returns the timeline
    // sample its first frame is (-1 when nothing of the timeline plays). Summed with the others onto the first outputs.
    // `owner` names it for the inputs that follow it. -1 when no device is open (with the reason). `render` is called
    // on the engine's feed thread, a few blocks ahead of the device, never on the device's own; once removeOutput
    // returns it is not called again.
    using Render = std::function<int64_t(float* out, int channels, int frames)>;
    int addOutput(const void* owner, int rate, int channels, Render render, std::string* error = nullptr);
    void removeOutput(int id);
    // The seconds of an output heard so far: what it has sent less the output latency (the picture's clock); -1 when
    // it is not running.
    double heardSeconds(int id) const;
    // The frames of an output's own (at its rate) that the device has taken: what it has played, not what has been
    // mixed ahead of it; -1 when it is not running.
    int64_t takenFrames(int id) const;

    // An input: every block of the device's inputs (all of them, interleaved, at `rate`), with the timeline sample its
    // first frame belongs at: the output of `clockOwner`'s sent out beside it less the round trip (-1 when that plays
    // nothing of the timeline, or none is named). `tap` is called on the feed thread; once removeInput returns it is
    // not called again.
    using Tap = std::function<void(const float* in, int channels, int frames, int64_t sample)>;
    int addInput(const void* clockOwner, int rate, Tap tap, std::string* error = nullptr);
    void removeInput(int id);
    // The round trip in frames at `rate` (resampling included), as inputs are moved by it.
    int roundTripAt(int rate) const;
    // Told when the device or its server goes away (unplugged, a JACK server stopped), on the feed thread, after the
    // inputs' taps have been given everything the device brought before it went. The stream is closed by the next
    // call here; outputs and inputs stay, and go on through whatever opens next.
    int addLostListener(std::function<void(const std::string& why)> told);
    void removeLostListener(int id);
    // Xruns, underruns and input blocks lost since they were last reset (-1 with no device open), without waiting for
    // a device being opened.
    int64_t dropouts() const;
    // How the input blocks delivered to inputs since the engine began were placed on the timeline: at the device's own
    // count of what went out (at), before the stream began (before: nothing of the timeline), or further back than that
    // count is kept (unknown: the output sent beside the block less the round trip). For takes (inputs with a timeline
    // of their own), against the way before 27 Nov (always the output sent beside the block less the round trip): the
    // stretches where the two differ by more than a sample, and the most they differ by (input samples). For the logs
    // of tests run on real machines.
    struct Placement {
        int64_t at = 0, before = 0, unknown = 0;
        int64_t compared = 0, oldWayOff = 0, oldWayWorst = 0;
    };
    Placement placement() const;
    // Holds everything a caller's thread can hold here for `ms` (tests: the device goes on without it).
    void holdStateForTest(int ms);

    EngineStatus status() const;
    // The same, false at once (and `out` untouched) while another thread opens or closes the device: for what asks
    // every so often, as the Monitoring panel's status line, which must not wait on a device being opened.
    bool statusIfFree(EngineStatus& out) const;
    void resetXruns();
    // JACK: joins two ports by their full names (the device's own and others').
    bool connect(const std::string& from, const std::string& to);
    // A click out of `output` and listened for on `input` (channels from 0), for up to `seconds`: the round trip in
    // device frames, kept in the settings for this rate and buffer (`keep` false: only measured, as the hardware
    // self-test measures it). -1 with the reason when nothing came back.
    int measureLoopback(int output, int input, double seconds, std::string* error, bool keep = true);

    struct Impl;

private:
    std::unique_ptr<Impl> d_;
};

// ---------------------------------------------------------------------------
// Sound that is not the timeline's (scrubbing, the sound library's preview, a remote review's sound), played through
// the engine's device as one more output at its own rate: pushed from one thread (the GUI's), played from the audio
// thread, through a ring that holds `seconds` of it. Not on the timeline: inputs do not follow it.
class Feed {
public:
    explicit Feed(Engine& engine = Engine::shared());
    ~Feed();
    Feed(const Feed&) = delete;
    Feed& operator=(const Feed&) = delete;

    // False with the reason when the engine has no device open.
    bool open(int rate, int channels, double seconds = 0.5, std::string* error = nullptr);
    void close();
    bool isOpen() const { return id_ >= 0; }
    int rate() const { return rate_; }
    int channels() const { return channels_; }
    int64_t room() const;                              // frames that can be pushed now
    int64_t push(const float* interleaved, int frames);  // as many as there is room for; the frames taken
    int64_t queued() const;                            // pushed and not yet mixed for the device
    // Frames played since open, and frames the device found missing while something was owed: both as the device took
    // them, not as they were mixed ahead of it.
    int64_t played() const;
    int64_t starved() const;
    void clear();                                      // what is queued let go

    struct Ring;

private:
    Engine& engine_;
    std::shared_ptr<Ring> ring_;
    int id_ = -1, rate_ = 0, channels_ = 0;
};

// The rate a device really runs at, judged from the frames its callbacks bring over time: for hosts that say nothing
// when a device's rate is changed under them (by its control panel, or another program). Windows of a second; a rate
// within 2% of a standard one is taken as that one, and reported once two windows in a row agree on it and it is more
// than 4% from the last. A gap of more than half a second between callbacks starts it again.
class RateWatch {
public:
    void reset(int nominal);
    // A callback of `frames` at `ns` (a steady clock): the new rate when it has just been judged to change, else 0.
    int add(int frames, int64_t ns);
    int rate() const { return rate_; }

private:
    int rate_ = 0, candidate_ = 0;
    int64_t start_ = -1, last_ = -1, frames_ = 0;
};

}  // namespace montage::audiodev
