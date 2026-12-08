// Montage — words for Simple mode's ideas: a card's title ("Beach day, 45 seconds, lively") and the themes the
// generator can make cuts of ("dog", "sunset"). The local language model (media/LanguageModel.h) only names things;
// with seeded variety, so one idea's title differs from the next while the same seed always gives the same words.
// When the model is not installed (or this build has none), titles and themes come from templates and the footage's
// own words, at once, so ideas work the same without it.
//
// The model is never downloaded from here (Simple mode's one prompt does that), and nothing here waits on it unless it
// is given: a card shows its template title at once and may take the model's when it comes.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/Model.h"

namespace montage {

class LanguageModel;

struct IdeaTitleRequest {
    std::string recipe;   // the recipe's id ("best-moments", "music-cut", "story", "theme", "vertical", ...)
    std::string name;     // its label ("Best moments"), for a recipe these templates do not know
    double seconds = 0;   // the cut's length (0: not said)
    std::string shape;    // "Widescreen", "Phone" or "Square" ("" = not said)
    std::string pace;     // "Calm", "Steady" or "Lively" ("" = not said)
    std::string subject;  // a theme's words ("the dog"), "" = none
    bool music = false;   // cut to the user's music
    std::vector<std::string> footage;  // a few lines about the footage (footageLines)
    uint64_t seed = 0;
};

struct IdeaTitle {
    std::string text;  // the whole title: "<name>, <length>[, <pace>]"
    std::string name;  // its first part ("Beach day")
    bool fromModel = false;
};

// The title from templates: instant, never empty, the same for the same request and seed.
IdeaTitle templateIdeaTitle(const IdeaTitleRequest& r);
// The model's title when one is given (its name part written by the model, held to a short form, with the request's
// seed), else, or when the model fails, the template's. Call it off the interface thread when given a model.
IdeaTitle ideaTitle(const IdeaTitleRequest& r, const LanguageModel* model = nullptr, const std::atomic<bool>* cancel = nullptr);

// A title's parts, read back from its text; false when it is not in the form these functions write.
struct IdeaTitleParts {
    std::string name, length, pace;
};
bool parseIdeaTitle(const std::string& text, IdeaTitleParts* out = nullptr);

// "45 seconds", "1 minute", "1 minute 30 seconds" (whole seconds).
std::string lengthWords(double seconds);

// Lines about the footage for a title or a theme: each shot's description, then what is said, each line at most 160
// characters, at most `most` lines, in the order of the media given (empty: the whole project).
std::vector<std::string> footageLines(const Project& p, const std::vector<Id>& media = {}, size_t most = 12);

// Up to `count` themes found in the footage's descriptions and transcripts (short subjects: "dog", "red car"); every
// theme's words appear in the footage's own words. From the model when given (seeded), else the commonest subjects,
// the seed choosing among those nearly as common. Empty when nothing has been described or said yet.
std::vector<std::string> suggestThemes(const Project& p, const std::vector<Id>& media, uint64_t seed, int count,
                                       const LanguageModel* model = nullptr, const std::atomic<bool>* cancel = nullptr);

// The language model when it is installed and this build can run it (loaded once, off the interface thread);
// null otherwise. Never downloads.
std::shared_ptr<LanguageModel> installedLanguageModel();

}  // namespace montage
