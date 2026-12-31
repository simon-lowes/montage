#include "ScopeGrading.h"

#include <algorithm>

#include "EditorState.h"
#include "ScopesWidget.h"
#include "core/EditOps.h"
#include "core/Effects.h"
#include "render/ScopeGrade.h"
#include "render/TrimPasses.h"

namespace montage {

namespace {

// The clip's last Color Correct that is switched on, added at the end of its effects when it has none.
Effect& colorCorrectOf(Project& p, Clip& c) {
    for (auto it = c.effects.rbegin(); it != c.effects.rend(); ++it)
        if (it->type == "color_correct" && it->enabled) return *it;
    c.effects.push_back(makeEffect(p, "color_correct"));
    return c.effects.back();
}

FrameTime localFrame(const Clip& c, FrameTime playhead) { return std::clamp<FrameTime>(playhead - c.start, 0, std::max<FrameTime>(0, c.duration - 1)); }

}  // namespace

ScopeGrading::ScopeGrading(EditorState* state, ScopesWidget* scopes, QObject* parent) : QObject(parent), state_(state), scopes_(scopes) {
    connect(scopes, &ScopesWidget::gradeDragStarted, this, &ScopeGrading::start);
    connect(scopes, &ScopesWidget::levelDragged, this, &ScopeGrading::level);
    connect(scopes, &ScopesWidget::chromaDragged, this, &ScopeGrading::chroma);
    connect(scopes, &ScopesWidget::gradeDragEnded, this, &ScopeGrading::end);
}

Id ScopeGrading::targetClip() const {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    const FrameTime t = state_->playhead();
    const auto& sel = state_->selectedClips();
    if (sel.size() > 8) {
        std::unordered_set<Id> atPlayhead;
        for (int i = 0; i < int(s->videoTracks.size()); ++i)
            if (const Clip* c = edit::clipAt(*s, {TrackKind::Video, i}, t); c && state_->isSelected(c->id))
                atPlayhead.insert(c->id);
        if (!atPlayhead.empty())
            for (Id id : sel)
                if (atPlayhead.count(id)) return id;
    } else {
        for (Id id : sel) {
            const Clip* c = edit::clipById(*s, id);
            if (!c || t < c->start || t >= c->start + c->duration) continue;
            for (const Track& track : s->videoTracks)
                for (const Clip& k : track.clips)
                    if (k.id == id) return id;
        }
    }
    const Clip* shot = trimShot(*s, t);
    return shot ? shot->id : 0;
}

void ScopeGrading::start() {
    clip_ = targetClip();
    if (!clip_) {
        state_->message(tr("No clip at the playhead to grade"));
        return;
    }
    state_->beginGesture(tr("Grade on the Scopes"));
    active_ = state_->inGesture();
}

void ScopeGrading::level(int channel, double from, double to) {
    if (!active_) return;
    double luma[3];
    scopes_->lumaWeights(luma);
    const FrameTime playhead = state_->playhead();
    const Id id = clip_;
    state_->updateGesture([&](Project& p, Sequence& s) {
        if (Clip* c = edit::clipById(s, id)) solveLevelDrag(colorCorrectOf(p, *c), localFrame(*c, playhead), channel, from, to, luma);
    });
}

void ScopeGrading::chroma(double luma, QPointF from, QPointF to) {
    if (!active_) return;
    static const double k709[3] = {0.2126, 0.7152, 0.0722};  // (the vectorscope's weights)
    const double a[2] = {from.x(), from.y()}, b[2] = {to.x(), to.y()};
    const FrameTime playhead = state_->playhead();
    const Id id = clip_;
    state_->updateGesture([&](Project& p, Sequence& s) {
        if (Clip* c = edit::clipById(s, id)) solveChromaDrag(colorCorrectOf(p, *c), localFrame(*c, playhead), luma, a, b, k709);
    });
}

void ScopeGrading::end(bool keep) {
    if (!active_) return;
    active_ = false;
    state_->endGesture(keep);
}

}  // namespace montage
