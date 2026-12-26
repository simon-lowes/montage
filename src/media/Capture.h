// Montage — recording a live feed, through FFmpeg:
// a network stream (SRT, RIST, UDP or RTP MPEG-TS, RTMP, HLS or any URL FFmpeg opens), an Open Media Transport source
// (media/Omt.h: omt://host:port or its announced name, with its timecode and colour when Montage sent it), a feed sent
// over WebRTC by a browser, a phone or an encoder to Montage as a WHIP endpoint (media/WhipEndpoint.h:
// whip://host:port/path, its options token=, the bearer token a sender gives, and wait=, the seconds a sender is
// waited for, else until stopped), a program played from a WHEP server (whep://host:port/path, over HTTPS; its
// options token=, fingerprint=, the server certificate's SHA-256 when it is its own, and wait=), a track subscribed to
// over Media over QUIC (render/Moq.h: moqt://host:port/namespace/track, an MPEG transport stream as Montage's review
// stream offers it; its options fingerprint=, unless the address has it, passphrase= and wait=, the seconds to wait
// for the publisher's answer), or a capture
// device FFmpeg reaches (V4L2 and ALSA or PulseAudio on Linux, AVFoundation on macOS, DirectShow on Windows; built with
// libavdevice), recorded to ProRes, DNxHR or JPEG XS (MXF) with its sound (up to 16 channels, 24-bit) and timecode (the
// feed's own SMPTE 12-M timecode, one given, or the time of day). QuickTime files are written in fragments half a
// second long, so the file can be imported and cut while it records (EditorState's growing media) and survives a crash;
// MXF is written whole at the end. Recording runs on a thread of its own at the feed's frame rate (frames late or
// missing repeated, frames early dropped; a jump in the feed's clock taken as a new start), its sound placed by its
// time against the pictures' (silence where it is missing, trimmed where it runs early), and stops when asked, after
// a set time, or when the feed stops (pictures and sound then end together).
// A feed can also be watched live as it records, or without recording at all (LiveFeed: its latest picture, its
// sound's levels and its timecode), as the Source monitor and the multiviewer show it, and a feed being watched or
// recorded is recorded to another file from the same reception (Recorder::recordTo: nothing is opened again). An MPEG
// transport stream's own time code (its video's GOP time code, as an encoder sends it over SRT, RIST or UDP) is the
// feed's. ST 2110-41 fast metadata that came with an ST 2110 feed's frames is kept beside the recording
// (render/St2110Receive.h, fastMetadataSidecar).
// SDI and HDMI cards (Blackmagic DeckLink, device "decklink") are recorded through the Desktop Video
// driver when it is installed (render/DeckLinkInput.h), as an ST 2110 feed is; when the card finds its signal has changed
// format, the recording ends at the last picture before, whole, with a warning that says so. NDI needs its maker's runtime and is not
// here.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <QImage>

#include "Image.h"

struct AVFrame;
struct SwsContext;

namespace montage {

struct CaptureSource {
    std::string url;     // a stream's URL, or the device's name (e.g. "/dev/video0", "0:0", "video=My Camera"); an OMT source's
                         // omt://host:port or "HOST (Name)"
    std::string device;  // FFmpeg's input device ("v4l2", "alsa", "pulse", "avfoundation", "dshow", "lavfi"), "omt", "st2110" or
                         // "decklink"; "" for a URL
    std::map<std::string, std::string> options;  // FFmpeg input options ("video_size", "framerate", "latency"...)
};

class LiveFeed;

struct CaptureSettings {
    CaptureSource video;
    std::optional<CaptureSource> audio;  // a sound device of its own (else the video source's sound, if any)
    std::string path;                    // .mov or .mxf; "" to watch it without recording (`live` given)
    std::string codec = "prores_hq";     // prores_proxy, prores_lt, prores, prores_hq, dnxhr_lb, dnxhr_sq, dnxhr_hq, dnxhr_hqx,
                                         // jpeg_xs (10-bit 4:2:2 in MXF, ST 2124, through SVT-JPEG-XS)
    double jpegXsBpp = 5;                // jpeg_xs: bits a pixel (a constant number of bytes each picture)
    // jpeg_xs from a progressive ST 2110-22 feed: its codestreams are written as they came, at the feed's bits a pixel,
    // depth and sampling (`jpegXsBpp` unused), unless this asks for them to be coded again.
    bool recodeJpegXs = false;
    std::string timecode;                // the first frame's ("hh:mm:ss:ff"); "" the feed's own, else the time of day
    double seconds = 0;                  // stop after this long (0: when stopped)
    double openTimeout = 10;             // seconds to wait for the feed to start (and to send again, at least 5)
    std::string reel;                    // the tape's name, kept with the timecode (QuickTime's reel name)
    double soundLatency = 0;             // seconds a sound device's sound arrives late by (its input latency): taken off (not the feed's own)
    // A range of the feed's frames by their timecode (batch capture from a deck): pictures labelled before `fromFrame`
    // are passed over; the file starts on the first labelled `fromFrame` or later, with that label as its timecode, and
    // holds the pictures up to `fromFrame + frames`, each placed by its label. Labels are frame numbers at the feed's
    // timecode rate (as audio/Ltc counts them): the feed's own timecode on each picture (SMPTE 12-M, as SDI capture
    // and Open Media Transport give it), else `label`'s, asked with when the picture arrived (captureClock()), -1 not
    // known.
    int64_t fromFrame = -1;
    int64_t frames = 0;
    std::function<int64_t(double arrived)> label;
    bool labelDropFrame = false;  // `label`'s frames counted in drop frame (at 29.97)
    // Each picture and each stretch of sound as it is recorded, on the recording thread (so kept brief: a live package
    // copies them, render/LivePackage.h): the picture as coded into the file, its pts the frame's number there at
    // fpsNum/fpsDen frames a second; the sound at 48 kHz, its pts the first sample's number.
    // The picture keeps the feed's CEA-608 and CTA-708 caption data (AV_FRAME_DATA_A53_CC, as its decoder read it from
    // the video's user data; a repeated picture has none, and a dropped one's is carried to the next).
    std::function<void(const AVFrame* picture, int fpsNum, int fpsDen)> onPicture;
    std::function<void(const AVFrame* sound)> onSound;
    // Every sound stream of the feed, not only the one recorded (a network stream's or file's: each language of a
    // broadcast, its commentary, its descriptions): the others given apart, track 1 on, placed against the pictures as
    // the recorded one is, at 48 kHz in planar float with their own channels (at most 8). `onSoundTracks` names them
    // all (track 0 the recorded one) before the first picture is given. A QuickTime or MXF file (not JPEG XS's)
    // records each as a track of its own, in the language the feed states, after track 0. (The feed's own sound
    // streams: not with a sound device of its own.)
    bool allSound = false;
    std::function<void(int track, const AVFrame* sound)> onTrackSound;
    struct SoundTrack {
        int track = 0;
        std::string language;  // the stream's (ISO 639-2, as MPEG-TS and MP4 state it), "" when not said
        std::string title;
        int channels = 0;
    };
    std::function<void(const std::vector<SoundTrack>& tracks)> onSoundTracks;
    // SCTE 35 cue messages in the feed (an MPEG transport stream's splice_info_sections, over SRT, RIST or UDP), each
    // as it came: its bytes, the feed's clock (seconds, the 90 kHz clock of the stream's times) at the recording's first
    // picture (its times, pts_time, are on that clock), and when it came (seconds into the recording, by its own
    // stream time; NaN when it had none). Given once the recording has begun (those before, then).
    std::function<void(const std::vector<uint8_t>& section, double feedZero, double at)> onCue;
    // Watched live as it records (or, with no path, instead of recording).
    std::shared_ptr<LiveFeed> live;
};

// What a feed is recorded to: CaptureSettings' own file, or another while it is received (Recorder::recordTo).
struct CaptureFile {
    std::string path;                 // .mov or .mxf; "" to watch on without recording
    std::string codec = "prores_hq";  // (as CaptureSettings::codec)
    double jpegXsBpp = 5;
    std::string timecode;             // the first frame's; "" the feed's own then, else the time of day
    std::string reel;
};

// A feed as it is now, for watching it live: its latest picture (scaled to fit `maxWidth` by `maxHeight`; an HDR
// feed's as an SDR display shows it, 640 by 360 at most), that picture's number in the recording and its timecode,
// and the sound's peak level on each channel (held, falling 20 dB a second, as a meter shows it). The latest picture
// is also kept as it came, at the feed's own size, for a viewer that shows it whole (full()).
// A Recorder fills it on its own thread (CaptureSettings::live); it is read from any thread.
class LiveFeed {
public:
    explicit LiveFeed(int maxWidth = 640, int maxHeight = 360);
    ~LiveFeed();
    LiveFeed(const LiveFeed&) = delete;
    LiveFeed& operator=(const LiveFeed&) = delete;

    struct Now {
        QImage picture;          // (null before the first)
        int64_t frame = -1;      // the picture's number in the recording (its first is 0)
        std::string timecode;    // the picture's ("hh:mm:ss:ff", ';' before the frames in drop frame)
        double fps = 0;
        int width = 0, height = 0;  // the feed's own size
        int64_t pictures = 0;    // pictures seen in all
        std::vector<float> peaks;  // each channel's peak level (0 to 1), held and falling
        bool running = false;    // pictures still coming (since begin, until the recording ended)
        std::string hdr;         // an HDR feed's transfer: "pq" or "hlg" (BT.2100, as the feed states it); "" SDR
    };
    Now look() const;
    // The latest picture at the feed's own size (scaled down, its shape kept, only where it is larger than `maxWidth`
    // by `maxHeight`), converted on the calling thread (any but the recording's, which is not held up by it): an SDR
    // feed's as `picture`; an HDR feed's as `light`, its R'G'B' code values (0 to 1, alpha 1) in `space`
    // ("rec2100pq" or "rec2100hlg"), for render/HdrView.h and convertColor. Nothing (pictures 0) before the first
    // picture, or when the latest is still picture number `after` (Now::pictures, as an earlier call gave it). An HDR
    // feed's light as its HDR metadata states it, in nits (0 where it is not stated): the mastering display's peak
    // and minimum, and the content light levels (an ST 2110 feed's ST 2108-1 packets or Montage's ST 2110-41 item,
    // an HEVC feed's SEI messages).
    struct Full {
        int64_t pictures = 0;
        QImage picture;
        Image light;
        std::string space;
        int width = 0, height = 0;  // the feed's own size
        double masteringMaxNits = 0, masteringMinNits = 0, maxCll = 0, maxFall = 0;
    };
    Full full(int maxWidth, int maxHeight, int64_t after = 0) const;
    // A viewer asked for full() within the last second: a feed decoded smaller for a tile (ST 2110-22's
    // jpegxs_proxy=) is decoded at its own size again while one does.
    bool wholeWanted() const;
    // The timecode of picture `frame` (its number in the recording): the first's counted on at the feed's rate.
    std::string timecodeAt(int64_t frame) const;
    std::string firstTimecode() const;

    // (from the recording thread)
    void begin(const std::string& timecode, int fpsNum, int fpsDen);
    void picture(const AVFrame* f);
    void sound(const AVFrame* f);
    void end();

private:
    mutable std::mutex m_;
    int maxWidth_, maxHeight_;
    Now now_;
    std::string first_;
    int fpsNum_ = 25, fpsDen_ = 1;
    SwsContext* sws_ = nullptr;
    int swsKey_[7] = {0, 0, -1, 0, 0, 0, 0};
    AVFrame* latest_ = nullptr;  // the latest picture as it came (a reference to its planes)
    mutable std::atomic<int64_t> wholeAsked_{0};  // (when full() was last called: the steady clock's ms, 0 never)
    // (full()'s scaler, kept from call to call: one caller at a time)
    mutable std::mutex fullM_;
    mutable SwsContext* fullSws_ = nullptr;
    mutable int fullKey_[7] = {0, 0, -1, 0, 0, 0, 0};
};

// The feed's caption data kept beside a recording (".mcc" in place of its extension: MacCaption MCC, a line a frame
// with every CTA-708 service and CEA-608 channel as it came), written once a picture brings any.
std::string captionSidecar(const std::string& recording);

// The clock CaptureSettings::label is asked by (seconds, steady).
double captureClock();

// The codecs offered: id and name.
std::vector<std::pair<std::string, std::string>> captureCodecs();
// The capture devices this build can open: "omt" (Open Media Transport) and FFmpeg's (none without libavdevice).
std::vector<std::string> captureDeviceKinds();

// (of the file being recorded, or of the feed since it was last begun to be watched: Recorder::recordTo begins both again)
struct CaptureStatus {
    bool recording = false, finished = false;
    std::string path;  // the file being recorded ("" while the feed is only watched)
    int64_t frames = 0, dropped = 0, repeated = 0;
    double seconds = 0;
    int width = 0, height = 0, channels = 0;
    double fps = 0;
    std::string timecode;  // the first frame's
    std::string error;     // why it failed (nothing usable written)
    std::string warning;   // what went wrong in a recording kept (the feed or the sound device stopped...)
};

class Recorder {
public:
    Recorder();
    ~Recorder();  // stops

    // Starts recording on a thread of its own; false with the reason when the settings cannot be recorded (an unknown
    // codec, a file that is not .mov or .mxf, no feed named). The feed is opened on that thread: one that cannot be
    // opened, or sends no picture, ends the recording with the reason (onFinished, status().error) and writes nothing.
    // The file is written from the feed's first picture.
    bool start(const CaptureSettings& settings, std::string* error = nullptr);
    // Stops and finishes the file (waits for it).
    void stop();
    // Waits up to `seconds` for a recording with a set length to end by itself; false if it is still going.
    bool wait(double seconds);
    bool recording() const;
    CaptureStatus status() const;

    // While it runs: the feed recorded to another file, or (path "") watched on without recording, from the same
    // reception: nothing is opened again (a caller is not made to call again, a multicast group not left and joined),
    // the file being recorded ends at the picture reached, its sound with it, and the next picture begins the new
    // one, with the feed's timecode at that picture and the sound that belongs from there on. A live view
    // (CaptureSettings::live) begins again with it, as does status(). Waits until the file being recorded is
    // finished (onFileFinished has been called by then; never call it from one of the recorder's own notices, which
    // run on the thread it waits for). False with why when `file` cannot be recorded (as start says) or the feed has
    // ended. (A set length, CaptureSettings::seconds, and a range by timecode are the first file's alone.)
    // `wait` false: asked for and not waited for, as for a feed still being opened, which takes it once it runs (a
    // file that cannot be begun is then told by onFileFinished alone).
    bool recordTo(const CaptureFile& file, std::string* error = nullptr, bool wait = true);

    // On the recording thread: the file's first second is written (it can be opened and imported now), and the
    // recording ended: ok (the file finished; `message` any warning) or not (`message` why: the feed not found, a
    // disk full...).
    std::function<void()> onFirstFragment;
    std::function<void(bool ok, const std::string& message)> onFinished;
    // On the recording thread: a file recordTo ended (ok: finished; `message` any warning; status() is still that
    // file's while it is called), or one it named that could not be begun (not ok, `message` why: the feed is watched
    // on).
    std::function<void(const std::string& path, bool ok, const std::string& message)> onFileFinished;

    struct State;

private:
    void run();
    std::unique_ptr<State> s_;
    std::thread thread_;
};

}  // namespace montage
