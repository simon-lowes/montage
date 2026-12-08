// Montage — edit-idea recipes: a recipe turns the project's own data (its media, their transcripts, shot descriptions
// and visual index, and the analysis made once in the background: liveliness, scene cuts, beats) into a whole edit,
// given its settings (length, shape, pace, order, music, subject) and a seed. The edit is Phase 19's
// proposal::EditPlan: which source moments go where, in order, plus finishing touches; it previews, is used as a new
// version of the cut in one undo step, and has a fingerprint, all through core/ProposedEdit. There is no second plan
// type.
//
// The same project, recipe, settings and seed give the same plan, on every platform. A recipe draws its randomness
// only from the Rng it is handed (integer maths of its own, never the standard library's distributions, whose output
// differs between standard libraries), walks containers in a fixed order (never an unordered container or pointer
// order), and keeps to plain arithmetic for anything that decides which moments it takes (+ - * / and sqrt are the
// same everywhere; exp, log, pow and the trigonometric functions may differ in the last bit between platforms).
//
// The rules every recipe keeps (the test harness of fixture projects checks the ones it can for every recipe):
// - It reads project data only, never a rendered video.
// - A plan is a whole edit, never a template with slots to fill; it never offers unused moments as additions.
// - Each moment goes in with its picture and its own sound together (proposal::apply places them so); nothing is laid
//   over a talking shot's sound.
// - The number of cuts, or the beats between cuts, never comes from the number of clips: spacing comes from the tempo
//   (music) and the length or pace setting.
// - With music, cuts go straight onto beats or bars from the existing beat analysis (MediaAnalysis::beats); cuts
//   chosen another way are never moved onto nearby beats. No transitions or effects at beats; straight cuts (a fade at
//   the very start and end is fine).
// - Music is only ever music the user added (Settings::music), never chosen for a mood or feel.
// - A theme picks shots by matching the theme's words only, keeps the order shot, and never groups shots by comparing
//   them with each other.
#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <QJsonObject>

#include "Model.h"
#include "ProposedEdit.h"
#include "media/Beats.h"

namespace montage::ideas {

// ---- Seeded randomness, the same on every platform ----------------------------------------------------------------

// splitmix64: a 64-bit state stepped by integer maths only.
class Rng {
public:
    explicit Rng(uint64_t seed = 0) : state_(seed) {}
    uint64_t next();
    // 0..n-1, without bias (n > 0; 0 when n is 0).
    uint64_t below(uint64_t n);
    // lo..hi inclusive.
    int64_t between(int64_t lo, int64_t hi);
    // [0, 1) with 53 bits.
    double unit();
    // Picks an index with chance proportional to its weight (weights >= 0); -1 when all are 0 or the list is empty.
    int weighted(const std::vector<double>& weights);
    // Shuffles in place (Fisher-Yates over below()).
    template <class T>
    void shuffle(std::vector<T>& v) {
        for (size_t i = v.size(); i > 1; --i) std::swap(v[i - 1], v[size_t(below(i))]);
    }

private:
    uint64_t state_;
};

// A 64-bit hash of text (FNV-1a), the same everywhere; for mixing names into seeds.
uint64_t hash64(const std::string& text);

// ---- Settings ------------------------------------------------------------------------------------------------------

enum class Shape { Widescreen, Vertical, Square };   // 16:9, 9:16, 1:1
enum class Pace { Calm, Steady, Lively };            // how long shots stay on screen
enum class Order { AsShot, StrongestFirst, AsSaid }; // in the order recorded; the strongest moment first; as spoken

struct Settings {
    double seconds = 30;    // the length asked for (a recipe keeps within kLengthTolerance of it, or shorter when the
                            // material is shorter)
    Shape shape = Shape::Widescreen;
    Pace pace = Pace::Steady;
    Order order = Order::AsShot;
    Id music = 0;           // a sound the user added to the project, 0 for none
    std::string subject;    // the theme's words ("the dog", "sunset"), "" for none
    bool operator==(const Settings&) const = default;
};
// A plan's length may be this much over the length asked for (it may always be shorter).
constexpr double kLengthTolerance = 0.15;

// Seconds a shot typically stays on screen at each pace (recipes may vary round it).
double shotSeconds(Pace pace);
// For card titles and logs ("Widescreen", "Lively"...).
std::string shapeName(Shape s);
std::string paceName(Pace p);
std::string orderName(Order o);
// The settings as text in a fixed form (for seeding and keys); and as JSON and back.
std::string settingsKey(const Settings& s);
QJsonObject settingsToJson(const Settings& s);
Settings settingsFromJson(const QJsonObject& o);

// The seed a recipe's Rng starts from: the recipe's id, the settings and the idea's seed mixed together.
uint64_t mixSeed(const std::string& recipe, const Settings& s, uint64_t seed);

// ---- The material a recipe works from ------------------------------------------------------------------------------

// What background analysis found in one media item (all in seconds of the media). Empty fields: not analysed (yet).
struct MediaAnalysis {
    // How lively each kLivelinessStep of a video is (render/Highlights' sound and movement score, smoothed).
    std::vector<double> liveliness;
    std::vector<double> sceneCuts;  // where the picture changes shot
    BeatGrid beats;                 // a music item's beats and bars (media/Beats)
    double loudness = 0;            // integrated loudness, LUFS (0: not measured)
    bool analysed = false;          // the background analysis has run on it (even if it found nothing)
    bool operator==(const MediaAnalysis& o) const;
};
constexpr double kLivelinessStep = 0.5;

QJsonObject analysisToJson(const MediaAnalysis& a);
MediaAnalysis analysisFromJson(const QJsonObject& o);

struct Material {
    const Project* project = nullptr;
    Id sequence = 0;                       // the cut ideas are for (0: the active sequence)
    std::map<Id, MediaAnalysis> analysis;  // by media id; what background analysis has found so far
    // Set (from another thread) to stop: the generator tries nothing more, and a recipe that reads footage stops reading
    // it (its plan then does not count). Null: never stopped.
    const std::atomic<bool>* cancel = nullptr;
    bool cancelled() const { return cancel && cancel->load(); }

    const Project& p() const { return *project; }
    const MediaAnalysis* analysisOf(Id media) const;
    // Footage to cut from: the project's videos and stills (not sequences, not subclips, not rejected ones), in the
    // order shot (recording time, then name, then id).
    std::vector<Id> footage() const;
    // Sounds the user added that can be music: audio-only items of at least kMinMusicSeconds, in the order added.
    std::vector<Id> music() const;
    // Seconds of footage in all.
    double footageSeconds() const;
};
constexpr double kMinMusicSeconds = 20;

// ---- Recipes -------------------------------------------------------------------------------------------------------

// What a recipe is for: the generator picks recipes that suit the material by this (talking footage gets Story ideas,
// footage with music gets Music ideas, many short clips get Moments and Theme ideas).
enum class Kind { Moments, Music, Story, Theme, Vertical, Polish };

// What a recipe needs before it can run, so ideas that need nothing show first and the rest as analysis finishes.
enum Need : unsigned {
    NeedNothing = 0,
    NeedLiveliness = 1u << 0,  // MediaAnalysis::liveliness
    NeedSceneCuts = 1u << 1,
    NeedBeats = 1u << 2,       // a music item with MediaAnalysis::beats
    NeedTranscript = 1u << 3,  // MediaItem::transcript (a speech-to-text model)
    NeedShots = 1u << 4,       // MediaItem::shots (the shot-description model)
    NeedVisualIndex = 1u << 5, // MediaItem::visual (the visual-search model)
    NeedCut = 1u << 6,         // a cut already in the sequence (the polish recipes)
};

// The choices a recipe takes for each setting, for the generator to vary. An empty list: the setting means nothing to
// this recipe (the generator leaves it at its default).
struct Choices {
    std::vector<double> seconds;
    std::vector<Shape> shapes;
    std::vector<Pace> paces;
    std::vector<Order> orders;
    std::vector<Id> music;              // of Material::music(); include 0 when the recipe can also go without
    std::vector<std::string> subjects;  // themes it can make from this material
};

// What a recipe made: a plan, or why it cannot run.
struct Outcome {
    proposal::EditPlan plan;  // its title is the recipe's own (the template title); proposer "ideas/<recipe id>"
    std::string why;          // one line for the card on why this idea ("your clips have a lot of laughter")
    std::string cannot;       // "" when there is a plan; else why not, in plain words ("No music in the project yet")
    bool ok() const { return cannot.empty() && !plan.moments.empty(); }
};

class Recipe {
public:
    virtual ~Recipe() = default;
    // Stable, lower case, for keys and the plan's proposer ("best-moments").
    virtual std::string id() const = 0;
    // Its label ("Best moments").
    virtual std::string name() const = 0;
    virtual Kind kind() const = 0;
    virtual unsigned needs() const { return NeedNothing; }
    // Whether its plan depends on the seed. A recipe whose plan does not (the polish ones: the cut changed as they say,
    // whatever the seed) is run once per settings in each call of the generator, not again with other seeds.
    virtual bool seeded() const { return true; }
    // How well the material suits it, 0 (not at all) to 1; the generator multiplies this with its own weighting by
    // kind. Default 1.
    virtual double suits(const Material&) const { return 1; }
    virtual Choices choices(const Material& m) const = 0;
    // The plan for these settings and seed; same inputs, same plan. It returns Outcome::cannot when it cannot run on
    // this material (what it needs is missing, too little footage, no such subject...).
    virtual Outcome make(const Material& m, const Settings& s, uint64_t seed) const = 0;
};

using RecipeList = std::vector<std::shared_ptr<const Recipe>>;

// The recipes Montage offers ideas from (core/Recipe.cpp lists them).
const RecipeList& builtinRecipes();

// Runs the recipe as the generator does: its plan's proposer, sequence and title filled in where it left them empty,
// and the plan checked (proposal::check) and kept within its length; a plan that fails comes back as `cannot`.
Outcome run(const Recipe& r, const Material& m, const Settings& s, uint64_t seed);

// The plan's length in seconds at the target sequence's rate (as proposal::apply lays it out).
double planSeconds(const Project& p, const proposal::EditPlan& plan);

// Helpers for recipes ---------------------------------------------------------------------------------------------

// "Best moments, 45 seconds" (whole seconds; "1 minute 30 seconds" from 90).
std::string templateTitle(const std::string& name, double seconds);

}  // namespace montage::ideas
