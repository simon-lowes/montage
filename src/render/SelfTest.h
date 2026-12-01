// Montage — the hardware self-test (Help › Hardware Self-Test…, `montage-cli selftest`): what this computer does with
// Montage, measured, written to one report the user can attach to an issue (plain text, then the same as JSON).
//  - Playback: a short clip of each codec this build can write (H.264, HEVC 10-bit, ProRes 422 HQ, DNxHR HQX, AV1
//    10-bit) is made at the size asked (UHD by default), then decoded alone and drawn as the Program monitor draws it
//    (its options, one frame after another, as its render thread does), each timed; the app also plays each through a
//    Program monitor's own player at normal speed and counts the frames shown.
//  - HDR output: what the display path says (the app's HDR viewer; from the command line, the screens alone).
//  - Audio round trip: the device's reported latencies, and where its output comes back to its input (a cable), the
//    round trip measured with a click; the user's settings are left as they were.
//  - Control surfaces: MIDI surfaces asked if they are there (Mackie Control's device query, HUI's ping), Blackmagic
//    keyboards authenticated, Tangent Hub's greeting waited for, and decks on the ports named asked their type over
//    Sony 9-pin.
#pragma once

#include <QJsonObject>
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "audio/AudioDevice.h"
#include "control/Midi.h"
#include "core/Model.h"

namespace montage::selftest {

// One codec's clip and how fast it played.
struct CodecRun {
    std::string id;       // "h264", "hevc10", "prores", "dnxhr", "av1"
    std::string label;    // "H.264 8-bit 4:2:0"
    std::string encoder;  // the FFmpeg encoder that made the clip
    bool made = false;    // the clip was made (else `why`)
    std::string why;
    std::string path;     // the clip (until the folder goes)
    std::string decoder;  // "software" or the hardware device that decoded it
    int frames = 0;           // frames timed
    double decodeFps = 0;     // decoded alone (to RGBA, as the monitor's decoder gives them)
    double renderFps = 0;     // drawn as the Program monitor draws them, one after another
    // Played through a Program monitor's player at normal speed (the app; -1 not played): the frames shown of those due.
    double playedSeconds = -1;
    int playedShown = 0, playedDue = 0;
    double playedScale = 1;  // the monitor's preview scale while it played
};

struct AudioRun {
    bool tried = false;
    std::string host, device;
    int rate = 0, buffer = 0;
    int inputLatency = 0, outputLatency = 0;  // as reported, device frames
    int measured = -1;                        // the round trip measured through a loopback, device frames (-1 none)
    bool clicked = false;                     // a click was sent to measure it
    std::string why;                          // why nothing was opened or measured
    int64_t dropouts = 0;                     // xruns, underruns and input blocks lost while it ran
    double load = -1;
    int reported() const { return inputLatency + outputLatency; }
};

struct ControlRun {
    std::string kind;    // "MIDI", "HID", "Tangent", "9-pin", "OSC"
    std::string name;
    bool answering = false;
    std::string detail;  // what it said, or why not
};

struct HdrRun {
    bool viewerBuilt = false;  // this build has the HDR viewer (Qt 6.7 or later)
    bool tried = false;        // a viewer was asked to show HDR (the app)
    bool showing = false;
    std::string shownAs;  // the viewer's own words ("PQ", "SDR: this display does not take HDR")
    std::string why;      // why HDR does not show
    double headroom = 1, sdrWhiteNits = 203;
    int bufferBits = 0;
    std::string transfer;  // what the surface is described as ("PQ", "HLG", "" none)
    std::string platform;
    std::vector<std::string> screens;  // each screen's name, size, refresh rate and depth
};

struct Report {
    std::string version, date;
    std::string os, cpu, gpu;
    int cores = 0;
    double memoryGb = 0;
    std::string qt, ffmpeg, platform;
    std::string hwDecode;  // hardware decoding: off, or the devices tried
    int width = 0, height = 0;
    double fps = 0, seconds = 0;
    std::vector<CodecRun> codecs;
    HdrRun hdr;
    AudioRun audio;
    std::vector<ControlRun> controls;
    std::vector<std::string> notes;
    bool cancelled = false;

    std::string text() const;
    QJsonObject json() const;
    // The file: the text, then the JSON between "--- JSON ---" lines (an issue shows both).
    std::string file() const;
    bool write(const std::string& path, std::string* error = nullptr) const;
};
// The JSON part of a report file read back (empty when it has none).
QJsonObject readReportJson(const std::string& fileText);

using Progress = std::function<void(const std::string& step, double fraction)>;

struct Options {
    int width = 3840, height = 2160;
    Rational fps{25, 1};
    double seconds = 3;              // each clip's length
    std::vector<std::string> codecs;  // ids to run (empty: all)
    bool playback = true, audio = true, controls = true;
    bool gpu = false;                // the Program monitor draws on the GPU
    std::string folder;              // where the clips go (empty: a folder of its own, removed after)
    // Audio: the device to measure (Host::Qt: the first other host this build has, its default device), or the engine
    // given (its device as chosen, when one is) measured without changing its settings; `click` false: only what the
    // device reports.
    audiodev::DeviceSettings device;
    audiodev::Engine* engine = nullptr;
    bool click = true;
    double clickSeconds = 1;
    int loopOutput = 0, loopInput = 0;  // the output the click goes out on and the input it is listened for on
    // Control surfaces: MIDI ports (stand-ins for tests), ports to leave alone (in use), serial ports to ask as decks,
    // and Tangent Hub's port (0: not asked).
    std::function<std::vector<MidiPortInfo>()> midiInputs, midiOutputs;
    std::function<std::unique_ptr<MidiConnection>(const std::string& in, const std::string& out,
                                                  std::function<void(const MidiMessage&)> onMessage, std::string* error)>
        openMidi;
    std::vector<std::string> midiInUse;
    int answerMs = 400;  // how long a MIDI surface is given to answer
    bool hid = true;
    std::vector<std::string> decks;
    int tangentPort = 64246;
    int tangentMs = 1500;
};

// The parts, for a caller that runs some of them itself (the app plays the clips on its own thread).
Report startReport(const Options& o);  // the computer, the build and the screens
// Each codec's clip made in `folder`; those this build cannot write come back with `why`.
std::vector<CodecRun> makeClips(const Options& o, const std::string& folder, const Progress& progress = {},
                                const std::atomic<bool>* cancel = nullptr);
// A project playing one clip (a sequence of the options' size and rate).
Project clipProject(const CodecRun& c, const Options& o);
void timePlayback(CodecRun& c, const Options& o, const std::atomic<bool>* cancel = nullptr);
AudioRun measureAudio(const Options& o);
std::vector<ControlRun> probeControls(const Options& o);
// Everything but the app's own parts, in order.
Report run(const Options& o, const Progress& progress = {}, const std::atomic<bool>* cancel = nullptr);

}  // namespace montage::selftest
