// Montage — shared decoder pool and caches (frames, audio, waveform peaks).
#pragma once

#include <functional>
#include <list>
#include <chrono>
#include <map>
#include <optional>
#include <set>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include "Decoder.h"

namespace montage {

// The pool's name for some of a file's audio channels (Clip::channels): audio(), audioIfReady() and the peaks take it
// in place of the path, decoding just those channels. With none it is the path itself.
std::string audioKey(const std::string& path, const std::vector<int>& channels);
// The file an audio key names, and (if asked) its channels.
std::string audioKeyFile(const std::string& key, std::vector<int>* channels = nullptr);
// The pool's name for a file's ambisonic field to an order: audio() gives its channels to that order, or the highest
// the file holds when lower (media/Decoder.h decodeAmbisonic).
// `normalisation` is the file's (MediaItem::ambisonicNorm: "" AmbiX, "fuma" or "n3d"), read as AmbiX.
std::string ambisonicAudioKey(const std::string& path, int order = 1, const std::string& normalisation = {});
bool isAmbisonicAudioKey(const std::string& key);
// The order an ambisonic key names (1 to 5), or 0 for any other key.
int ambisonicAudioKeyOrder(const std::string& key);
// The normalisation an ambisonic key names ("", "fuma" or "n3d").
std::string ambisonicAudioKeyNormalisation(const std::string& key);

// What could not be read of the footage asked for while this stands, by the thread it was made on and by those it is lent
// to (On): what other threads read meanwhile, of the same files or others, is not its concern. One made while another
// stands on the thread tells that one too.
class UnreadFootage {
public:
    UnreadFootage();
    ~UnreadFootage();
    UnreadFootage(const UnreadFootage&) = delete;
    UnreadFootage& operator=(const UnreadFootage&) = delete;
    // The first file not all of which could be read ("" none).
    std::string file() const;
    // Sound asked for that the pool leaves out of a file it did read, which pauses for longer than is kept
    // (AudioBuffer::goesOnAt): no failure, but whoever gets the export is told.
    struct LeftOut {
        std::string file;
        double from = 0;           // seconds into it
        std::string time() const;  // the same as "1:15:00"
    };
    std::vector<LeftOut> leftOut() const;

    static UnreadFootage* here();                // the one that stands on this thread (null: none)
    const UnreadFootage* outer() const { return outer_; }  // the one that stood before it (null: none)
    static void note(const std::string& path);   // this thread was given something in place of what could not be read
    static void noteLeftOut(const std::string& path, double from);
    // A thread at work for the one `watch` stands on (null: for none).
    class On {
    public:
        explicit On(UnreadFootage* watch);
        ~On();
        On(const On&) = delete;
        On& operator=(const On&) = delete;

    private:
        UnreadFootage* was_;
    };

private:
    UnreadFootage* outer_;
    mutable std::mutex m_;
    std::string file_;
    std::vector<LeftOut> leftOut_;
};

class MediaPool {
public:
    static MediaPool& instance();

    // Decoded video frame at media time t, scaled to w x h (0 = native). With `planes`, Y′CbCr as decoded where the
    // decoder can (VideoDecoder::frameAt), for the GPU. One that only stands in for a frame that could not be read
    // (VideoDecoder::stoodIn) is noted (UnreadFootage): an export that was given one is not whole.
    Frame16Ptr videoFrame(const std::string& path, double t, int w = 0, int h = 0, bool highQuality = false, bool planes = false);
    // Native display size of the video (0,0 if it cannot be opened).
    bool videoSize(const std::string& path, int& w, int& h);

    // Fully decoded stereo audio at `sampleRate` (blocking on first use), of a file or an audioKey. Where the file could not
    // be read to its end it is the sound up to there (AudioBuffer::unread), which is noted (UnreadFootage), and the rest
    // is asked for again after a while.
    AudioBufferPtr audio(const std::string& path, int sampleRate);
    // Returns cached audio or nullptr without decoding.
    AudioBufferPtr audioIfReady(const std::string& path, int sampleRate);
    // Starts decoding it in the background unless it is cached or being decoded (or failed in the last ten seconds).
    void requestAudio(const std::string& path, int sampleRate);
    // What could not be read to its end is read again the next time it is wanted, not only after a while: for an export
    // about to start (the drive may be back).
    void retryShortAudio();
    PeaksPtr peaks(const std::string& path, int sampleRate = 48000);
    PeaksPtr peaksIfReady(const std::string& path);

    void setFrameCacheBudget(size_t bytes);
    size_t frameCacheBytes() const;
    void clear();
    // Closes the idle decoders, so that each file is opened again as the settings and the devices are now; what is cached stays.
    void closeIdleDecoders();
    // Drops everything cached for one file (decoded frames, idle decoders, audio and peaks), after it changed on disk;
    // `sound` false keeps its audio and peaks (a file still growing, whose sound refreshAudio replaces when read).
    void forget(const std::string& path, bool sound = true);
    // Decodes again the audio cached for a file (every rate and channel choice), replacing each when it is read, so
    // what plays stays meanwhile; false if none was cached. A decode of it already going is left to finish instead.
    bool refreshAudio(const std::string& path);
    // The files idle decoders may stay open on (the open project's media). Any other file's decoders are closed now
    // if idle, or as soon as they are released, so a closed project's files are let go even while background jobs
    // finish (on Windows an open file stops its folder being moved or renamed). nullopt (the start) lifts the limit.
    void setOpenFiles(std::optional<std::set<std::string>> paths);
    size_t openDecoders() const;  // decoders open now, busy or idle
    // Called (from any thread) when audio/peaks for a path become available.
    void setReadyCallback(std::function<void(const std::string&)> cb);

private:
    MediaPool() = default;
    struct Slot {
        std::unique_ptr<VideoDecoder> dec;
        bool busy = false;
        uint64_t lastUsed = 0;
    };
    // Closes the least recently used idle decoder (any file). Caller holds m_.
    bool evictOne();
    static constexpr size_t kMaxDecoders = 16;  // open files / FFmpeg thread pools across the app
    uint64_t useClock_ = 0;
    VideoDecoder* acquire(const std::string& path, double t);
    void release(VideoDecoder* d);

    struct FrameKey {
        std::string path;
        int64_t micros;
        int w, h;
        bool hq;
        bool planes;
        bool operator==(const FrameKey& o) const {
            return micros == o.micros && w == o.w && h == o.h && hq == o.hq && planes == o.planes && path == o.path;
        }
    };
    struct FrameKeyHash {
        size_t operator()(const FrameKey& k) const {
            size_t h = std::hash<std::string>()(k.path);
            h ^= std::hash<int64_t>()(k.micros) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
            h ^= size_t(k.w) * 31 + size_t(k.h) * 131 + (k.hq ? 7 : 0) + (k.planes ? 11 : 0);
            return h;
        }
    };

    mutable std::mutex m_;
    std::map<std::string, std::vector<Slot>> decoders_;
    std::optional<std::set<std::string>> openFiles_;  // setOpenFiles; nullopt = no limit
    std::list<std::pair<FrameKey, Frame16Ptr>> lru_;
    std::unordered_map<FrameKey, decltype(lru_)::iterator, FrameKeyHash> index_;
    size_t cacheBytes_ = 0;
    size_t budget_ = size_t(1) << 30;  // 1 GiB

    std::mutex audioM_;
    std::map<std::pair<std::string, int>, AudioBufferPtr> audio_;
    std::map<std::pair<std::string, int>, std::chrono::steady_clock::time_point> requested_;  // background decodes asked for
    std::map<std::pair<std::string, int>, std::chrono::steady_clock::time_point> readAgainAt_;  // for those that are cut short
    bool audioStands(const std::pair<std::string, int>& key, AudioBufferPtr* found);  // (holding audioM_) cached, and not due again
    std::map<std::string, PeaksPtr> peaks_;
    std::map<std::pair<std::string, int>, std::shared_ptr<std::mutex>> audioLocks_;
    std::function<void(const std::string&)> readyCb_;
};

}  // namespace montage
