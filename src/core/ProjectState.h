// Montage — a state of a project kept to go back to.
//
// Undo keeps hundreds of them, and one edit changes a clip or two of what may be ten thousand. So a state shares with
// the one it is made beside whatever is the same in both: each clip, each track's list of them, each sequence's other
// settings, the media. A step in a large project then takes a few kilobytes, not the size of the project.
#pragma once

#include <memory>
#include <set>
#include <vector>

#include "Model.h"

namespace montage {

class ProjectState {
public:
    ProjectState() = default;
    // `p` as it is now, sharing with `beside` (a state like it, or null) what is the same. `p` is the same afterwards, its
    // clips where they were; it is taken apart meanwhile, so no other thread may be reading it.
    ProjectState(Project& p, const ProjectState* beside);

    // Makes `p` as it was: what is the same already stays where it is, the rest is copied.
    void restore(Project& p) const;
    Project project() const;
    // Whether `p` is as it was (taken apart meanwhile, as above).
    bool same(Project& p) const;

    // What is known of the project's files, held once by all the states it is the same in.
    struct Files {
        std::vector<MediaItem> media;
        std::set<Id> footageToLookAt;
        bool operator==(const Files&) const = default;
    };
    Files* files() const { return files_.get(); }

private:
    using Clips = std::vector<std::shared_ptr<const Clip>>;
    struct SequenceState {
        std::shared_ptr<const Sequence> rest;  // without its clips and playhead
        FrameTime playhead = 0;
        std::vector<std::shared_ptr<const Clips>> clips;  // each track's and each of its versions', in clipLists' order
    };
    static std::vector<std::vector<Clip>*> clipLists(Sequence& s);

    std::shared_ptr<Files> files_;
    std::shared_ptr<const Project> rest_;  // without its files, sequences and what follows
    Id activeSequence_ = 0, nextId_ = 1;
    std::vector<SequenceState> sequences_;
};

}  // namespace montage
