// Montage — undo / redo.
//
// Snapshot based: before an edit the whole Project goes onto the undo stack,
// which makes every operation undoable without per-command inverse logic. The
// model is metadata only (no pixels), and a state shares all that an edit left
// as it was with the state before it (core/ProjectState.h).
#pragma once

#include <deque>
#include <string>

#include "Model.h"
#include "ProjectState.h"

namespace montage {

class History {
public:
    explicit History(size_t limit = 500) : limit_(limit) {}

    // Records `before` as the state to return to when undoing `label`.
    void push(const std::string& label, const Project& before);
    void push(const std::string& label, ProjectState before);
    // `p` as it is now, for push(): what is the same in the latest step is shared with it.
    ProjectState state(Project& p) const;
    bool canUndo() const { return !undo_.empty(); }
    bool canRedo() const { return !redo_.empty(); }
    std::string undoLabel() const { return undo_.empty() ? std::string() : undo_.back().label; }
    std::string redoLabel() const { return redo_.empty() ? std::string() : redo_.back().label; }
    // Swaps `current` with the previous / next state. Returns false if none.
    bool undo(Project& current);
    bool redo(Project& current);
    void clear();
    size_t undoCount() const { return undo_.size(); }
    // Increments whenever the history changes; used for "modified" tracking.
    uint64_t revision() const { return revision_; }
    // Marks a change that is merged into the latest undo step (or not undoable).
    void touch() { ++revision_; }
    // A fact about the files, not an edit, set in every state undo and redo can return to: `f` is given a Project with
    // the media and footageToLookAt of each (once for all the states they are the same in), and nothing else. `also`: a
    // state kept elsewhere (a gesture's origin, which may share them).
    template <class F>
    void forEachState(F&& f, ProjectState* also = nullptr) {
        std::set<const ProjectState::Files*> done;
        for (std::deque<Entry>* entries : {&undo_, &redo_})
            for (Entry& e : *entries)
                if (ProjectState::Files* files = e.state.files(); done.insert(files).second) withFiles(*files, f);
        if (also && done.insert(also->files()).second) withFiles(*also->files(), f);
    }

private:
    template <class F>
    static void withFiles(ProjectState::Files& files, F&& f) {
        Project p;
        p.media.swap(files.media);
        p.footageToLookAt.swap(files.footageToLookAt);
        f(p);
        p.media.swap(files.media);
        p.footageToLookAt.swap(files.footageToLookAt);
    }
    struct Entry {
        std::string label;
        ProjectState state;
    };
    std::deque<Entry> undo_;
    std::deque<Entry> redo_;
    size_t limit_;
    uint64_t revision_ = 0;
};

// Timecode helpers (SMPTE, with drop-frame for 29.97 / 59.94).
std::string formatTimecode(FrameTime frame, Rational fps, bool dropFrame = true);
// A time between frames as timecode and the samples past that frame at `rate`: "00:00:01:12+0801".
std::string formatTimecodeSamples(double frames, Rational fps, int rate, bool dropFrame = true);
// Parses "HH:MM:SS:FF", "HH:MM:SS;FF", "+FF", plain frame counts, or "N s".
bool parseTimecode(const std::string& text, Rational fps, FrameTime& out);
bool isDropFrameRate(Rational fps);

}  // namespace montage
