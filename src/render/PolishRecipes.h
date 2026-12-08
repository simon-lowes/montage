// Montage — polish ideas for the cut there is: pauses and filler words taken out, the sound levelled, music lowered
// under speech, a shaky shot steadied, a dark one brightened, a title, fades at the start and end, and a shorter
// length. Each is an edit idea (core/Recipe.h) whose plan holds the cut changed with the tools Full mode has
// (core/TranscriptEdit's ripple deletions, render/AutoMix, media/AutoDuck, the Stabilize effect, Color Correct, a
// title, fades, render/MusicEdit's fit), made on a copy and used as a new version of the cut in one undo step
// (proposal::PolishedCut). Each changes only what it says: everything else on the cut, Full mode's work included, is
// kept as it was.
//
// From the project's own data only: transcripts, the media's sound and picture, never a rendered video. No effects
// are placed on faces, there is no pan or zoom for a mood, and filler words are the existing word list's.
#pragma once

#include <atomic>
#include <string>

#include "core/Model.h"
#include "core/ProposedEdit.h"
#include "core/Recipe.h"

namespace montage::polish {

// What a step did: how many things it changed and one line saying so for the idea's card, or why it could not.
struct Step {
    int changed = 0;
    std::string why;
    std::string cannot;
};

// The music of a cut: a sound clip not linked to a picture that has the Music role, or no role, media that is sound
// alone, and no transcript.
bool isMusic(const Project& p, const Sequence& s, const Clip& c);
// Where the cut ends: the end of its last clip that is not music (the sequence's length when all of it is).
FrameTime cutEnd(const Project& p, const Sequence& s);

// The steps. Each changes `s`, a sequence of `p` (both the caller's copies), only as it says, or returns `cannot`.

// Pauses between words longer than `minPause` seconds shortened to `keep`, and filler words (the existing list, in the
// cut's language, and the project's own) taken out, the gaps closed on every track but music's; music that ran to the
// end is fitted to the new end (fitMusicToCut). Needs a transcript.
Step trimPauses(Project& p, Sequence& s, double minPause = 0.8, double keep = 0.3);
// Each sound clip brought to a level for its kind, dialogue ridden gently (render/AutoMix, its ducking off): their
// volume, and the role each was levelled as when it had none.
Step levelSound(Project& p, Sequence& s, const std::atomic<bool>* cancel = nullptr);
// The music clips' volume dipped wherever someone speaks (media/AutoDuck, kept up to date as the cut changes).
Step lowerMusic(Project& p, Sequence& s, const std::atomic<bool>* cancel = nullptr);
// A Stabilize effect (its camera motion measured) on each video clip whose picture shakes: whose frame-to-frame
// wobble round its smoothed path (shotShake) is over `shake` of the frame's width.
constexpr double kShakyShot = 0.004;
Step steadyShots(Project& p, Sequence& s, double shake = kShakyShot, const std::atomic<bool>* cancel = nullptr);
// A Color Correct effect raising the exposure of each picture clip whose average brightness (shotBrightness) is below
// `dark`, enough to bring it towards the middle.
constexpr double kDarkShot = 0.22;
Step brightenShots(Project& p, Sequence& s, double dark = kDarkShot, const std::atomic<bool>* cancel = nullptr);
// A title reading `text` over the first `seconds` of the cut, on the first track above the cut free there (a new one
// when none is). Refused when the cut already starts with a title.
Step addTitle(Project& p, Sequence& s, const std::string& text, double seconds = 3);
// The picture fading in from black at the very start and out at the very end, and the sound in from silence and out
// to it, over `seconds` (dissolve and crossfade transitions to and from nothing). Only those two places.
Step addFades(Project& p, Sequence& s, double seconds = 1);
// The cut made at most `seconds` long by taking the end off each shot in proportion (each keeping at least a second,
// cut between words where it has a transcript), shots kept in order, the gaps closed on every track but music's;
// music that ran to the end is fitted to the new end.
Step shortenTo(Project& p, Sequence& s, double seconds);

// The music clips that ran to `oldEnd` fitted to the cut's end now (render/MusicEdit: re-edited at musical points so
// it ends as it did); one that cannot be fitted is ended there with a short fade.
void fitMusicToCut(Project& p, Sequence& s, FrameTime oldEnd);

// How much a clip's picture wobbles: the root mean square of the corrections that would hold it on its smoothed path
// (half a second wide), in fractions of the frame's width; -1 when its footage cannot be read.
double shotShake(const Project& p, const Sequence& s, const Clip& c, std::string* motion = nullptr,
                 const std::atomic<bool>* cancel = nullptr);
// A picture clip's average brightness, 0 (black) to 1 (white), from frames across what it shows; -1 when it cannot be
// read.
double shotBrightness(const Project& p, const Sequence& s, const Clip& c);
// Both measures are read from the footage once per file (as it is now) and part of it shown, then kept for the session
// (the idea generator runs these recipes again for every idea it looks for); and each polish idea's outcome is kept by
// the cut, media and settings it was made from. How many times footage has been read to measure a shot (for tests).
int footageReads();

// The plan for sequence `target` of `p` holding `cut` (that sequence changed): its moments the ones the cut plays.
proposal::EditPlan polishedPlan(const Project& p, Id target, const Sequence& cut);

// The polish ideas, in the order they are offered.
const ideas::RecipeList& recipes();

}  // namespace montage::polish
