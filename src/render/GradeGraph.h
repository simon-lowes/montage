// Montage — a clip's grade node graph rendered (core/GradeGraph.h): each node after those feeding it, a corrector's
// effects limited by its window, qualifier and key input (in a colour space of its own when it has one), the mixers
// joining their branches, a splitter's channels graded apart and a combiner joining them, a compound node's inside as a
// graph of its own, a matte node's key read from its media, and the output's picture back in `img` (its alpha times the
// key linked to the output's alpha). Everything runs in the sequence's working space, as the stack does.
#pragma once

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "core/Model.h"
#include "media/Image.h"

namespace montage {

// Runs `c`'s node graph (nothing when it has none) on `img`, at clip time `lt`. `skip`: effects run elsewhere (those
// the compositor runs before or after the grade). `colourOnly`: only what depends on a pixel's colour alone (for a
// LUT): nodes limited by a window, a depth, an object or a matte are passed over and named in `skipped`.
void applyGradeGraph(const Sequence& s, const Clip& c, FrameTime lt, Image& img, double pixelScale, double sourceSeconds,
                     const std::function<bool(const Effect&)>& skip = {}, bool colourOnly = false,
                     std::vector<std::string>* skipped = nullptr);
// Any graph over its effects (a clip's, or a colour group's pre- or post-clip grade): `owner` the clip's or group's
// id, for GradeCaptureScope.
void applyGradeGraph(const Sequence& s, const GradeGraph& g, const std::vector<Effect>& effects, Id owner, FrameTime lt, Image& img,
                     double pixelScale, double sourceSeconds, const std::function<bool(const Effect&)>& skip = {}, bool colourOnly = false,
                     std::vector<std::string>* skipped = nullptr);

// The project renders on this thread read matte nodes' media from (the compositor sets it while it draws a clip).
class GradeProjectScope {
public:
    explicit GradeProjectScope(const Project* p);
    ~GradeProjectScope();
    GradeProjectScope(const GradeProjectScope&) = delete;
    GradeProjectScope& operator=(const GradeProjectScope&) = delete;

private:
    const Project* previous_;
};

// While one lives on a thread, the pictures each node of `owner`'s graph gives (its first picture; a key mixer's or
// matte's key as grey) are kept in `pictures` by node key, as drawn (in the working space, at the clip's picture's
// size): for the Nodes panel's thumbnails.
class GradeCaptureScope {
public:
    explicit GradeCaptureScope(Id owner);
    ~GradeCaptureScope();
    GradeCaptureScope(const GradeCaptureScope&) = delete;
    GradeCaptureScope& operator=(const GradeCaptureScope&) = delete;
    Id owner;
    std::map<int, Image> pictures;

private:
    GradeCaptureScope* previous_;
};

// Each node's picture in `owner`'s graph (the clip's own, or a colour group's pre- or post-clip grade the clip is in)
// as the clip, drawn alone on its track at timeline frame `t` (clamped into it), shows it: about `width` pixels wide,
// in Rec. 709 for display. Empty when the clip is not in `seq` or the owner's graph does not run for it.
std::map<int, Image> gradeNodeThumbnails(const Project& p, const Sequence& seq, Id clip, Id owner, FrameTime t, int width);

}  // namespace montage
