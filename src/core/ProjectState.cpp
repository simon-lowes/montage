#include "core/ProjectState.h"

#include <algorithm>
#include <unordered_map>
#include <utility>

#include "core/WorkCount.h"

namespace montage {

std::vector<std::vector<Clip>*> ProjectState::clipLists(Sequence& s) {
    std::vector<std::vector<Clip>*> lists;
    for (std::vector<Track>* tracks : {&s.videoTracks, &s.audioTracks})
        for (Track& t : *tracks) {
            lists.push_back(&t.clips);
            for (TrackVersion& v : t.versions) lists.push_back(&v.clips);
        }
    return lists;
}

namespace {

// A sequence's clips and playhead, or a project's files and sequences, taken out while the rest is copied or compared,
// and put back.
class ClipsOut {
public:
    ClipsOut(Sequence& s, const std::vector<std::vector<Clip>*>& lists) : s_(s), lists_(lists), clips_(lists.size()), playhead_(std::exchange(s.playhead, 0)) {
        for (size_t i = 0; i < lists_.size(); ++i) clips_[i].swap(*lists_[i]);
    }
    ~ClipsOut() {
        for (size_t i = 0; i < lists_.size(); ++i) clips_[i].swap(*lists_[i]);
        s_.playhead = playhead_;
    }
    ClipsOut(const ClipsOut&) = delete;
    ClipsOut& operator=(const ClipsOut&) = delete;

private:
    Sequence& s_;
    const std::vector<std::vector<Clip>*>& lists_;
    std::vector<std::vector<Clip>> clips_;
    FrameTime playhead_;
};

class PartsOut {
public:
    explicit PartsOut(Project& p) : p_(p), active(std::exchange(p.activeSequence, 0)), next(std::exchange(p.nextId, 1)) {
        files.media.swap(p.media);
        files.footageToLookAt.swap(p.footageToLookAt);
        sequences.swap(p.sequences);
    }
    ~PartsOut() {
        files.media.swap(p_.media);
        files.footageToLookAt.swap(p_.footageToLookAt);
        sequences.swap(p_.sequences);
        p_.activeSequence = active;
        p_.nextId = next;
    }
    PartsOut(const PartsOut&) = delete;
    PartsOut& operator=(const PartsOut&) = delete;

private:
    Project& p_;

public:
    ProjectState::Files files;
    std::vector<Sequence> sequences;
    Id active, next;
};

// Finds things by id in a list that is most often in the same order.
template <class List, class IdOf>
class ById {
public:
    ById(const List& list, IdOf idOf) : list_(list), idOf_(idOf) {}
    // The index of the one with this id, looked for at `near` first; -1: none.
    ptrdiff_t find(Id id, size_t near) {
        if (near < list_.size() && idOf_(list_[near]) == id) return ptrdiff_t(near);
        if (at_.empty())
            for (size_t i = 0; i < list_.size(); ++i) at_.emplace(idOf_(list_[i]), i);
        const auto it = at_.find(id);
        return it == at_.end() ? -1 : ptrdiff_t(it->second);
    }

private:
    const List& list_;
    IdOf idOf_;
    std::unordered_map<Id, size_t> at_;
};

}  // namespace

ProjectState::ProjectState(Project& p, const ProjectState* beside) {
    if (beside && !beside->rest_) beside = nullptr;
    PartsOut out(p);
    activeSequence_ = out.active;
    nextId_ = out.next;
    rest_ = beside && *beside->rest_ == p ? beside->rest_ : std::make_shared<const Project>(p);
    files_ = beside && *beside->files_ == out.files ? beside->files_ : std::make_shared<Files>(out.files);
    sequences_.reserve(out.sequences.size());
    for (size_t k = 0; k < out.sequences.size(); ++k) {
        Sequence& s = out.sequences[k];
        const SequenceState* was = nullptr;
        if (beside) {
            const auto& all = beside->sequences_;
            const auto it = k < all.size() && all[k].rest->id == s.id ? all.begin() + ptrdiff_t(k)
                                                                    : std::find_if(all.begin(), all.end(), [&](const SequenceState& o) { return o.rest->id == s.id; });
            if (it != all.end()) was = &*it;
        }
        SequenceState& now = sequences_.emplace_back();
        now.playhead = s.playhead;
        const auto lists = clipLists(s);
        // Each list beside the same track's (tracks are put in and taken out seldom: then those after it are all new).
        for (size_t l = 0; l < lists.size(); ++l) {
            const std::vector<Clip>& clips = *lists[l];
            const std::shared_ptr<const Clips> old = was && l < was->clips.size() ? was->clips[l] : nullptr;
            auto idOf = [](const std::shared_ptr<const Clip>& c) { return c->id; };
            static const Clips none;
            ById<Clips, decltype(idOf)> known(old ? *old : none, idOf);
            int64_t copied = 0;
            Clips kept;
            kept.reserve(clips.size());
            bool same = old && old->size() == clips.size();
            for (size_t i = 0; i < clips.size(); ++i) {
                const ptrdiff_t at = old ? known.find(clips[i].id, i) : -1;
                if (at >= 0 && *(*old)[size_t(at)] == clips[i]) kept.push_back((*old)[size_t(at)]);
                else kept.push_back(std::make_shared<const Clip>(clips[i])), ++copied;
                same = same && at == ptrdiff_t(i) && kept.back() == (*old)[i];
            }
            if (copied) work::add(work::Kind::ClipsKept, copied);
            now.clips.push_back(same ? old : std::make_shared<const Clips>(std::move(kept)));
        }
        const ClipsOut without(s, lists);
        now.rest = was && *was->rest == s ? was->rest : std::make_shared<const Sequence>(s);
    }
}

bool ProjectState::same(Project& p) const {
    PartsOut out(p);
    if (activeSequence_ != out.active || nextId_ != out.next || sequences_.size() != out.sequences.size()) return false;
    for (size_t k = 0; k < sequences_.size(); ++k) {
        const SequenceState& was = sequences_[k];
        Sequence& s = out.sequences[k];
        if (was.rest->id != s.id || was.playhead != s.playhead) return false;
        const auto lists = clipLists(s);
        if (lists.size() != was.clips.size()) return false;
        for (size_t l = 0; l < lists.size(); ++l) {
            const Clips& kept = *was.clips[l];
            if (kept.size() != lists[l]->size()) return false;
            for (size_t i = 0; i < kept.size(); ++i)
                if (!(*kept[i] == (*lists[l])[i])) return false;
        }
        const ClipsOut without(s, lists);
        if (!(*was.rest == s)) return false;
    }
    return *rest_ == p && *files_ == out.files;
}

void ProjectState::restore(Project& p) const {
    std::vector<Sequence> had = std::move(p.sequences);
    p.sequences.clear();
    Files files;
    files.media.swap(p.media);
    files.footageToLookAt.swap(p.footageToLookAt);
    p = *rest_;
    if (files == *files_) {
        p.media.swap(files.media);
        p.footageToLookAt.swap(files.footageToLookAt);
    } else {
        p.media = files_->media;
        p.footageToLookAt = files_->footageToLookAt;
    }
    p.activeSequence = activeSequence_;
    p.nextId = nextId_;
    p.sequences.reserve(sequences_.size());
    for (size_t k = 0; k < sequences_.size(); ++k) {
        const SequenceState& was = sequences_[k];
        auto from = k < had.size() && had[k].id == was.rest->id ? had.begin() + ptrdiff_t(k)
                                                              : std::find_if(had.begin(), had.end(), [&](const Sequence& s) { return s.id == was.rest->id; });
        std::vector<std::vector<Clip>> old;
        if (from != had.end())
            for (std::vector<Clip>* list : clipLists(*from)) old.push_back(std::move(*list));
        Sequence& s = p.sequences.emplace_back(*was.rest);
        s.playhead = was.playhead;
        const auto lists = clipLists(s);
        for (size_t l = 0; l < lists.size(); ++l) {
            const Clips& kept = *was.clips[l];
            std::vector<Clip> clips = l < old.size() ? std::move(old[l]) : std::vector<Clip>();
            const bool inOrder = clips.size() == kept.size() && std::equal(clips.begin(), clips.end(), kept.begin(), [](const Clip& c, const auto& o) { return c.id == o->id; });
            if (inOrder) {
                for (size_t i = 0; i < kept.size(); ++i)
                    if (!(clips[i] == *kept[i])) clips[i] = *kept[i];
            } else {
                auto idOf = [](const Clip& c) { return c.id; };
                ById<std::vector<Clip>, decltype(idOf)> known(clips, idOf);
                std::vector<ptrdiff_t> at(kept.size());
                std::vector<bool> used(clips.size());
                for (size_t i = 0; i < kept.size(); ++i) {
                    at[i] = known.find(kept[i]->id, i);
                    // (an id twice in a list is an old file's fault, but both its clips are kept)
                    if (at[i] >= 0 && (used[size_t(at[i])] || !(clips[size_t(at[i])] == *kept[i]))) at[i] = -1;
                    if (at[i] >= 0) used[size_t(at[i])] = true;
                }
                std::vector<Clip> next;
                next.reserve(kept.size());
                for (size_t i = 0; i < kept.size(); ++i)
                    if (at[i] >= 0) next.push_back(std::move(clips[size_t(at[i])]));
                    else next.push_back(*kept[i]);
                clips = std::move(next);
            }
            *lists[l] = std::move(clips);
        }
    }
}

Project ProjectState::project() const {
    Project p;
    restore(p);
    return p;
}

}  // namespace montage
