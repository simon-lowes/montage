// Montage — on-device models give their memory back when nothing has used them for a while: a model opened for one mask
// or one transcript would otherwise stay in memory (gigabytes, for the language model) until Montage closes. Each
// holder of a model says how to let it go; the window (and an idle farm node) asks every half minute for those unused
// for some minutes. A model let go opens again by itself at its next use, as it did at its first.
#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <vector>

namespace montage {

// How long a model is kept without being used: long enough to go on after a pause without waiting for it again.
inline constexpr std::chrono::milliseconds kModelKept = std::chrono::minutes(3);

// How long after one that was let go would not open again it is tried once more (not at every frame that wants it).
inline constexpr std::chrono::milliseconds kModelTriedAgain = std::chrono::seconds(30);

// When a model was last used, by a clock that never goes back.
class LastUse {
public:
    LastUse() { now(); }
    void now() { at_ = std::chrono::steady_clock::now().time_since_epoch().count(); }
    bool before(std::chrono::milliseconds ago) const {
        return std::chrono::steady_clock::now().time_since_epoch() - std::chrono::steady_clock::duration(at_.load()) >= ago;
    }

private:
    std::atomic<std::chrono::steady_clock::rep> at_{0};
};

// In use until its end, which is then the last use.
class InUse {
public:
    explicit InUse(LastUse& used) : used_(used) { used_.now(); }
    ~InUse() { used_.now(); }
    InUse(const InUse&) = delete;
    InUse& operator=(const InUse&) = delete;

private:
    LastUse& used_;
};

// A holder's place among those asked, from its making to its end. `letGo` hands over the model it holds when nothing is
// using it and nothing has for `unused`, else null; the memory goes when what it returned does. It is called from any
// thread and must not wait (try_lock), nor make or end another ModelRest.
class ModelRest {
public:
    using LetGo = std::function<std::shared_ptr<void>(std::chrono::milliseconds unused)>;
    explicit ModelRest(LetGo letGo);
    ~ModelRest();
    ModelRest(const ModelRest&) = delete;
    ModelRest& operator=(const ModelRest&) = delete;

private:
    friend std::vector<std::shared_ptr<void>> takeUnusedModels(std::chrono::milliseconds);
    LetGo letGo_;
};

// The models unused for that long, taken from their holders (at once: nothing is freed yet).
std::vector<std::shared_ptr<void>> takeUnusedModels(std::chrono::milliseconds unused);
// Frees what was taken, and hands the memory back to the system. (A large model takes a moment.)
void freeModels(std::vector<std::shared_ptr<void>> taken);
// Both; how many there were.
int restModels(std::chrono::milliseconds unused = kModelKept);

}  // namespace montage
