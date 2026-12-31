#include "MediaPool.h"

#include "core/StageTimes.h"

#include <thread>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <utility>

#include "core/Ambisonics.h"
#include "core/Interpretation.h"

namespace montage {

namespace {
constexpr char kChannelMark = '\x1f';  // never in a file name
}  // namespace

std::string audioKey(const std::string& path, const std::vector<int>& channels) {
    if (channels.empty()) return path;
    std::string key = path + kChannelMark;
    for (size_t i = 0; i < channels.size(); ++i) key += (i ? "," : "") + std::to_string(channels[i]);
    return key;
}

namespace {
// An ambisonic key's tail: its normalisation's name, then its order past the first ("ambix", "ambix3", "fuma2",
// "n3d5"). The normalisation named, or empty when the tail is not one; `order` gets its order.
std::string ambisonicTail(const std::string& key, int& order) {
    order = 0;
    const size_t mark = key.find(kChannelMark);
    if (mark == std::string::npos) return {};
    const std::string tail = key.substr(mark + 1);
    for (const char* name : {"ambix", "fuma", "n3d"}) {
        const size_t n = std::strlen(name);
        if (tail.compare(0, n, name) != 0) continue;
        if (tail.size() == n) order = 1;
        else if (tail.size() == n + 1 && tail[n] >= '2' && tail[n] <= '0' + kMaxAmbisonicOrder) order = tail[n] - '0';
        if (order) return name;
    }
    return {};
}
}  // namespace

std::string ambisonicAudioKey(const std::string& path, int order, const std::string& normalisation) {
    const std::string name = normalisation == "fuma" || normalisation == "n3d" ? normalisation : std::string("ambix");
    return path + kChannelMark + (order > 1 ? name + std::to_string(std::min(order, kMaxAmbisonicOrder)) : name);
}

int ambisonicAudioKeyOrder(const std::string& key) {
    int order = 0;
    ambisonicTail(key, order);
    return order;
}

std::string ambisonicAudioKeyNormalisation(const std::string& key) {
    int order = 0;
    const std::string name = ambisonicTail(key, order);
    return name == "ambix" ? std::string() : name;
}

bool isAmbisonicAudioKey(const std::string& key) { return ambisonicAudioKeyOrder(key) > 0; }

std::string audioKeyFile(const std::string& key, std::vector<int>* channels) {
    const size_t mark = key.find(kChannelMark);
    if (channels) {
        channels->clear();
        if (mark != std::string::npos && !isAmbisonicAudioKey(key)) {
            size_t from = mark + 1;
            while (from < key.size()) {
                size_t comma = key.find(',', from);
                if (comma == std::string::npos) comma = key.size();
                channels->push_back(std::atoi(key.substr(from, comma - from).c_str()));
                from = comma + 1;
            }
        }
    }
    return mark == std::string::npos ? key : key.substr(0, mark);
}

namespace {
thread_local UnreadFootage* tUnread = nullptr;
}

UnreadFootage::UnreadFootage() : outer_(tUnread) { tUnread = this; }

UnreadFootage::~UnreadFootage() { tUnread = outer_; }

std::string UnreadFootage::file() const {
    std::lock_guard lock(m_);
    return file_;
}

UnreadFootage* UnreadFootage::here() { return tUnread; }

void UnreadFootage::note(const std::string& path) {
    for (UnreadFootage* u = tUnread; u; u = u->outer_) {
        std::lock_guard lock(u->m_);
        if (u->file_.empty()) u->file_ = path;
    }
}

std::vector<UnreadFootage::LeftOut> UnreadFootage::leftOut() const {
    std::lock_guard lock(m_);
    return leftOut_;
}

std::string UnreadFootage::LeftOut::time() const {
    const long long s = std::max(0LL, std::llround(from));
    char text[32];
    std::snprintf(text, sizeof text, "%lld:%02lld:%02lld", s / 3600, s / 60 % 60, s % 60);
    return text;
}

void UnreadFootage::noteLeftOut(const std::string& path, double from) {
    const std::string file = uninterpretedPath(path);
    for (UnreadFootage* u = tUnread; u; u = u->outer_) {
        std::lock_guard lock(u->m_);
        const auto had = std::find_if(u->leftOut_.begin(), u->leftOut_.end(), [&](const LeftOut& l) { return l.file == file; });
        if (had == u->leftOut_.end()) u->leftOut_.push_back({file, from});
        else had->from = std::min(had->from, from);
    }
}

UnreadFootage::On::On(UnreadFootage* watch) : was_(tUnread) { tUnread = watch; }

UnreadFootage::On::~On() { tUnread = was_; }

MediaPool& MediaPool::instance() {
    static MediaPool pool;
    return pool;
}

VideoDecoder* MediaPool::acquire(const std::string& path, double t) {
    std::unique_lock lock(m_);
    auto& slots = decoders_[path];
    // Prefer an idle decoder holding the frame shown at t, or positioned just before it (cheap sequential decode).
    Slot* best = nullptr;
    double bestScore = 1e18;
    for (auto& s : slots) {
        if (s.busy) continue;
        const double ahead = s.dec->ahead(t);
        const double score = ahead >= 0 ? ahead : 1e9 + std::fabs(t - s.dec->position());
        if (score < bestScore) {
            bestScore = score;
            best = &s;
        }
    }
    if (best && (bestScore < 1e9 || slots.size() >= 4)) {
        best->busy = true;
        best->lastUsed = ++useClock_;
        return best->dec.get();
    }
    if (slots.size() >= 6) {
        if (best) {
            best->busy = true;
            return best->dec.get();
        }
        return nullptr;  // all busy
    }
    size_t open = 0;
    for (const auto& [p, list] : decoders_) open += list.size();
    if (open >= kMaxDecoders) evictOne();
    lock.unlock();
    auto dec = std::make_unique<VideoDecoder>();
    if (!dec->open(path)) return nullptr;
    lock.lock();
    auto& slots2 = decoders_[path];
    slots2.push_back(Slot{std::move(dec), true, ++useClock_});
    return slots2.back().dec.get();
}

bool MediaPool::evictOne() {
    std::vector<Slot>* bestList = nullptr;
    size_t bestIndex = 0;
    uint64_t oldest = UINT64_MAX;
    for (auto& [p, list] : decoders_)
        for (size_t i = 0; i < list.size(); ++i)
            if (!list[i].busy && list[i].lastUsed < oldest) {
                oldest = list[i].lastUsed;
                bestList = &list;
                bestIndex = i;
            }
    if (!bestList) return false;
    bestList->erase(bestList->begin() + long(bestIndex));
    for (auto it = decoders_.begin(); it != decoders_.end();) it = it->second.empty() ? decoders_.erase(it) : std::next(it);
    return true;
}

void MediaPool::release(VideoDecoder* d) {
    std::lock_guard lock(m_);
    auto it = decoders_.find(d->path());
    if (it == decoders_.end()) return;
    if (openFiles_ && !openFiles_->count(it->first)) {
        // Not one of the open project's files: closed rather than kept.
        std::erase_if(it->second, [d](const Slot& s) { return s.dec.get() == d; });
        if (it->second.empty()) decoders_.erase(it);
        return;
    }
    for (auto& s : it->second)
        if (s.dec.get() == d) {
            s.busy = false;
            s.lastUsed = ++useClock_;
        }
    // The frames decoders keep for steps back are let go where others were used instead for a while (more than a
    // multicam's angles by turns), and the longest unused first where they take more than kMaxKept in all.
    constexpr size_t kMaxKept = size_t(512) << 20;
    for (;;) {
        size_t kept = 0;
        VideoDecoder* oldest = nullptr;
        uint64_t used = UINT64_MAX;
        for (auto& [path, slots] : decoders_)
            for (auto& s : slots)
                if (!s.busy && s.dec->framesKept()) {
                    kept += s.dec->keptBytes();
                    if (s.lastUsed < used) used = s.lastUsed, oldest = s.dec.get();
                }
        if (!oldest || (kept <= kMaxKept && used + 32 >= useClock_)) break;
        oldest->dropKept();
    }
}

size_t MediaPool::openDecoders() const {
    std::lock_guard lock(m_);
    size_t n = 0;
    for (const auto& [path, slots] : decoders_) n += slots.size();
    return n;
}

void MediaPool::setOpenFiles(std::optional<std::set<std::string>> paths) {
    std::lock_guard lock(m_);
    openFiles_ = std::move(paths);
    if (!openFiles_) return;
    for (auto it = decoders_.begin(); it != decoders_.end();) {
        if (!openFiles_->count(it->first)) std::erase_if(it->second, [](const Slot& s) { return !s.busy; });
        it = it->second.empty() ? decoders_.erase(it) : std::next(it);
    }
}

Frame16Ptr MediaPool::videoFrame(const std::string& path, double t, int w, int h, bool highQuality, bool planes) {
    FrameKey key{path, int64_t(std::llround(t * 1e6)), w, h, highQuality, planes};
    {
        std::lock_guard lock(m_);
        auto it = index_.find(key);
        if (it != index_.end()) {
            lru_.splice(lru_.begin(), lru_, it->second);
            return it->second->second;
        }
    }
    Frame16Ptr f;
    bool standsIn = false;
    {
        const stages::Scope stage("decode");  // (core/StageTimes.h)
        VideoDecoder* dec = acquire(path, t);
        if (!dec) return nullptr;
        f = dec->frameAt(t, w, h, highQuality, planes);
        standsIn = dec->stoodIn();
        release(dec);
    }
    if (standsIn) UnreadFootage::note(path);
    std::lock_guard lock(m_);
    if (!f || standsIn) return f;  // (one that stands in for a frame that could not be read is not kept: it may be read next time)
    if (index_.count(key)) return f;
    lru_.emplace_front(key, f);
    index_[key] = lru_.begin();
    cacheBytes_ += f->bytes();
    while (cacheBytes_ > budget_ && lru_.size() > 1) {
        auto& back = lru_.back();
        cacheBytes_ -= back.second->bytes();
        index_.erase(back.first);
        lru_.pop_back();
    }
    return f;
}

bool MediaPool::videoSize(const std::string& path, int& w, int& h) {
    VideoDecoder* dec = acquire(path, 0);
    if (!dec) {
        w = h = 0;
        return false;
    }
    w = dec->displayWidth();
    h = dec->displayHeight();
    release(dec);
    return true;
}

bool MediaPool::audioStands(const std::pair<std::string, int>& key, AudioBufferPtr* found) {
    const auto it = audio_.find(key);
    if (it == audio_.end()) return false;
    if (found) *found = it->second;
    if (!it->second->unread()) return true;
    const auto again = readAgainAt_.find(key);
    return again != readAgainAt_.end() && std::chrono::steady_clock::now() < again->second;
}

AudioBufferPtr MediaPool::audioIfReady(const std::string& path, int sampleRate) {
    AudioBufferPtr found;
    {
        std::lock_guard lock(audioM_);
        if (audioStands({path, sampleRate}, &found) || !found) return found;
    }
    requestAudio(path, sampleRate);  // (what there is of it meanwhile)
    return found;
}

void MediaPool::retryShortAudio() {
    std::lock_guard lock(audioM_);
    readAgainAt_.clear();
}

void MediaPool::requestAudio(const std::string& path, int sampleRate) {
    {
        std::lock_guard lock(audioM_);
        const auto key = std::make_pair(path, sampleRate);
        if (audioStands(key, nullptr)) return;
        const auto now = std::chrono::steady_clock::now();
        auto it = requested_.find(key);
        if (it != requested_.end() && now - it->second < std::chrono::seconds(10)) return;
        requested_[key] = now;
    }
    std::thread([this, path, sampleRate] { audio(path, sampleRate); }).detach();
}

AudioBufferPtr MediaPool::audio(const std::string& path, int sampleRate) {
    std::shared_ptr<std::mutex> decodeLock;
    const auto key = std::make_pair(path, sampleRate);
    AudioBufferPtr before;
    auto given = [&](const AudioBufferPtr& b) {
        if (b->unread()) UnreadFootage::note(audioKeyFile(path));
        return b;
    };
    {
        std::lock_guard lock(audioM_);
        if (audioStands(key, &before)) return given(before);
        auto& l = audioLocks_[{path, sampleRate}];
        if (!l) l = std::make_shared<std::mutex>();
        decodeLock = l;
    }
    std::lock_guard dl(*decodeLock);  // one decode per (path, rate)
    {
        std::lock_guard lock(audioM_);
        if (audioStands(key, &before)) return given(before);
    }
    const auto began = std::chrono::steady_clock::now();
    std::vector<int> channels;
    const std::string file = audioKeyFile(path, &channels);
    AudioBufferPtr buf = isAmbisonicAudioKey(path) ? decodeAmbisonic(file, sampleRate, nullptr, nullptr, ambisonicAudioKeyOrder(path),
                                                                                     ambisonicAudioKeyNormalisation(path), true)
                                                   : decodeAudio(file, sampleRate, nullptr, nullptr, channels, true);
    if (before && (!buf || (buf->unread() && buf->frames() <= before->frames()))) {
        // No further than the last time.
        const auto now = std::chrono::steady_clock::now();
        std::lock_guard lock(audioM_);
        readAgainAt_[key] = now + std::max<std::chrono::steady_clock::duration>(std::chrono::seconds(1), 4 * (now - began));
        return given(before);
    }
    if (!buf) buf = std::make_shared<AudioBuffer>();  // remember failures as silence
    PeaksPtr pk = computePeaks(*buf);
    std::function<void(const std::string&)> cb;
    {
        std::lock_guard lock(audioM_);
        audio_[key] = buf;
        if (before || !peaks_.count(path)) peaks_[path] = pk;
        const auto now = std::chrono::steady_clock::now();
        if (buf->unread()) readAgainAt_[key] = now + std::max<std::chrono::steady_clock::duration>(std::chrono::seconds(1), 4 * (now - began));
        else readAgainAt_.erase(key);
        cb = readyCb_;
    }
    if (cb) cb(path);
    return given(buf);
}

PeaksPtr MediaPool::peaks(const std::string& path, int sampleRate) {
    if (PeaksPtr p = peaksIfReady(path)) return p;
    audio(path, sampleRate);
    return peaksIfReady(path);
}

PeaksPtr MediaPool::peaksIfReady(const std::string& path) {
    std::lock_guard lock(audioM_);
    auto it = peaks_.find(path);
    return it == peaks_.end() ? nullptr : it->second;
}

void MediaPool::setFrameCacheBudget(size_t bytes) {
    std::lock_guard lock(m_);
    budget_ = bytes;
}

size_t MediaPool::frameCacheBytes() const {
    std::lock_guard lock(m_);
    return cacheBytes_;
}

void MediaPool::clear() {
    {
        std::lock_guard lock(m_);
        lru_.clear();
        index_.clear();
        cacheBytes_ = 0;
    }
    closeIdleDecoders();
    std::lock_guard lock(audioM_);
    audio_.clear();
    readAgainAt_.clear();
    peaks_.clear();
}

void MediaPool::closeIdleDecoders() {
    std::lock_guard lock(m_);
    for (auto it = decoders_.begin(); it != decoders_.end();) {
        auto& slots = it->second;
        slots.erase(std::remove_if(slots.begin(), slots.end(), [](const Slot& s) { return !s.busy; }), slots.end());
        it = slots.empty() ? decoders_.erase(it) : std::next(it);
    }
}

void MediaPool::forget(const std::string& path, bool sound) {
    // The file however it is read (each eye of a stereo file, every interpretation of it).
    const std::string file = uninterpretedPath(path);
    auto same = [&](const std::string& key) { return key == path || uninterpretedPath(key) == file; };
    {
        std::lock_guard lock(m_);
        for (auto it = lru_.begin(); it != lru_.end();) {
            if (same(it->first.path)) {
                cacheBytes_ -= it->second->bytes();
                index_.erase(it->first);
                it = lru_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto d = decoders_.begin(); d != decoders_.end();) {
            if (!same(d->first)) {
                ++d;
                continue;
            }
            auto& slots = d->second;
            slots.erase(std::remove_if(slots.begin(), slots.end(), [](const Slot& s) { return !s.busy; }), slots.end());
            d = slots.empty() ? decoders_.erase(d) : std::next(d);
        }
    }
    if (!sound) return;
    std::lock_guard lock(audioM_);
    for (auto it = audio_.begin(); it != audio_.end();) it = same(audioKeyFile(it->first.first)) ? audio_.erase(it) : std::next(it);
    for (auto it = peaks_.begin(); it != peaks_.end();) it = same(audioKeyFile(it->first)) ? peaks_.erase(it) : std::next(it);
}

bool MediaPool::refreshAudio(const std::string& path) {
    const std::string file = uninterpretedPath(path);
    auto same = [&](const std::string& key) { return key == path || uninterpretedPath(key) == file; };
    std::vector<std::pair<std::pair<std::string, int>, std::shared_ptr<std::mutex>>> cached;
    {
        std::lock_guard lock(audioM_);
        for (const auto& [key, buf] : audio_)
            if (same(audioKeyFile(key.first))) {
                auto& l = audioLocks_[key];
                if (!l) l = std::make_shared<std::mutex>();
                cached.push_back({key, l});
            }
    }
    for (const auto& [key, decodeLock] : cached) {
        std::unique_lock dl(*decodeLock, std::try_to_lock);
        if (!dl.owns_lock()) continue;  // (being decoded already: that read stands)
        std::vector<int> channels;
        const std::string f = audioKeyFile(key.first, &channels);
        AudioBufferPtr buf = isAmbisonicAudioKey(key.first) ? decodeAmbisonic(f, key.second, nullptr, nullptr, ambisonicAudioKeyOrder(key.first),
                                                                                              ambisonicAudioKeyNormalisation(key.first))
                                                            : decodeAudio(f, key.second, nullptr, nullptr, channels);
        if (!buf) continue;  // (unreadable mid-write, or not to its end: the last read stays)
        PeaksPtr pk = computePeaks(*buf);
        std::function<void(const std::string&)> cb;
        {
            std::lock_guard lock(audioM_);
            audio_[key] = buf;
            peaks_[key.first] = pk;
            cb = readyCb_;
        }
        if (cb) cb(key.first);
    }
    return !cached.empty();
}

void MediaPool::setReadyCallback(std::function<void(const std::string&)> cb) {
    std::lock_guard lock(audioM_);
    readyCb_ = std::move(cb);
}

}  // namespace montage
