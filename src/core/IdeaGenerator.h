// Montage — the idea generator: endless edit ideas from the recipes (core/Recipe.h), each one new.
//
// Each idea is a point in recipe x length x shape x pace x order x music x subject x seed. The generator picks recipes
// that suit the material (talking footage gets story ideas, footage with music gets cuts to the music, many short
// clips get best moments and themes), varies their settings and seeds, and keeps an idea only when
// - its plan is valid (proposal::check) and within its length,
// - it was never dismissed (the one dismissed store of core/ProposedEdit, per user) nor already offered,
// - and it differs enough from the cards on screen and from what was dismissed while it ran: not the same source
//   moments in another order, not mostly the same moments.
// When most of what it tries is turned away, it widens: other lengths and orders, new seeds, and new themes from the
// theme source (the local language model, when the app gives one). At most three ideas are on screen at once.
//
// What the user tells it (the reasons on Not this, and the ideas used) is learned locally, per user (IdeaPreferences),
// and only re-ranks: every clip is still analysed and can still be in any idea. "Forget my preferences" clears it.
#pragma once

#include <QJsonObject>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "Recipe.h"

namespace montage::ideas {

constexpr int kMaxOnScreen = 3;

// The reasons Not this offers (any of them, or none).
enum Reason : unsigned {
    ReasonNone = 0,
    TooLong = 1u << 0,
    WrongMusic = 1u << 1,
    Boring = 1u << 2,
    WrongPeople = 1u << 3,
};

struct Idea {
    std::string recipe;      // the recipe's id
    std::string recipeName;  // its label
    Kind kind = Kind::Moments;
    Settings settings;
    uint64_t seed = 0;
    proposal::EditPlan plan;  // preview and use it through core/ProposedEdit
    std::string fingerprint;  // proposal::fingerprint of the plan
    // What makes it this idea for not repeating it: the fingerprint, or for a polish idea (whose moments are the cut's
    // own) a fingerprint of the recipe and the moments together, so one polish dismissed does not refuse another.
    std::string key;
    std::string why;      // the card's line on why
    double seconds = 0;   // the plan's length
    bool operator==(const Idea& o) const { return key == o.key && recipe == o.recipe && settings == o.settings && seed == o.seed; }
};

// What the material is like, as the generator weighs recipes by it.
struct Traits {
    double talking = 0;   // the share of the footage's length with words spoken in it (from transcripts), 0..1
    bool music = false;   // the user added music
    bool manyShort = false;  // many short clips (at least 6, most under 20 seconds)
    int clips = 0;
    bool cut = false;     // the target sequence already has a cut (for polish ideas)
};
Traits traitsOf(const Material& m);
// The generator's weighting of a kind of recipe for this material (before the recipe's own suits() and preferences).
double kindWeight(Kind k, const Traits& t);

// The material for a project's ideas: its media (with their transcripts, shot descriptions and visual index) and what
// background analysis has stored with them. The project must outlive the Material.
Material materialOf(const Project& p, Id sequence = 0);

// ---- Preferences learned on this computer, per user ----------------------------------------------------------------

class IdeaPreferences {
public:
    // The user's own (Montage's settings, "ideas/preferences"); empty when nothing has been learned.
    static IdeaPreferences load();
    void save() const;
    // "Forget my preferences": what was learned is cleared, here and in the user's settings.
    static void forget();

    void learnDismissed(const Idea& idea, unsigned reasons, const Project& p);
    void learnUsed(const Idea& idea, const Project& p);

    // Re-ranking only: weights > 0 that multiply how likely a choice is; never a reason to leave a clip out.
    double recipeWeight(const std::string& recipe) const;
    double lengthWeight(double seconds) const;
    double paceWeight(Pace pace) const;
    double musicWeight(const Project& p, Id music) const;   // 0: no music
    double ideaWeight(const Project& p, const proposal::EditPlan& plan) const;  // the media it uses ("wrong people")

    bool empty() const;
    QJsonObject toJson() const;
    static IdeaPreferences fromJson(const QJsonObject& o);
    bool operator==(const IdeaPreferences&) const = default;

private:
    std::map<std::string, double> recipe_;          // recipe id -> a score (up: used; down: boring, dismissed)
    std::vector<double> tooLong_;                   // the lengths dismissed as too long, newest last (at most 32)
    std::vector<double> usedLengths_;               // the lengths of ideas used, newest last (at most 32)
    int lively_ = 0;                                // up: boring, or lively ideas used; down: calm ideas used
    int musicScore_ = 0;                            // down: wrong music; up: music ideas used
    // A file is kept as a hash of its path (never the path), at most 64 of each, those named least often let go first.
    std::map<std::string, int> musicFiles_;         // a music file -> times called the wrong music
    std::map<std::string, int> people_;             // a footage file -> times in an idea of the wrong people
};

// ---- The generator -------------------------------------------------------------------------------------------------

class IdeaGenerator {
public:
    // `seed`: where this generator's own choices start (a session); the same seed and the same calls give the same
    // ideas.
    explicit IdeaGenerator(RecipeList recipes = builtinRecipes(), uint64_t seed = 1);

    // Learning: the generator re-ranks by these preferences and, when `persist` is set, saves what it learns to the
    // user's settings (the app's case; tests keep it in memory).
    void setPreferences(const IdeaPreferences& prefs, bool persist);
    const IdeaPreferences& preferences() const { return prefs_; }
    // Where new themes come from when it widens (the app gives the local language model's, or its template fallback).
    void setThemeSource(std::function<std::vector<std::string>(const Material&, uint64_t seed, int count)> source);

    // A new idea, different from those on screen; none when nothing new can be made from this material (yet).
    std::optional<Idea> next(const Material& m, const std::vector<Idea>& onScreen = {});
    // Up to kMaxOnScreen ideas to start with, each different from the others.
    std::vector<Idea> first(const Material& m, int count = kMaxOnScreen);
    // Adjust: a new idea from the same recipe with the settings the user changed (only those; the rest as they were).
    std::optional<Idea> adjusted(const Material& m, const Idea& from, const Settings& settings, const std::vector<Idea>& onScreen = {});
    // The plan for an idea's recipe, settings and seed again (as Adjust or a reopened card needs); none when it no
    // longer runs on this material.
    std::optional<Idea> remake(const Material& m, const std::string& recipe, const Settings& s, uint64_t seed) const;

    // Not this: dismissed for good (the user's dismissed store), and the reasons learned.
    void dismiss(const Material& m, const Idea& idea, unsigned reasons = ReasonNone);
    // The reasons for an idea already dismissed (Not this swaps the card at once; its reasons may come after).
    void learnReasons(const Material& m, const Idea& idea, unsigned reasons);
    // Use this: learned as liked (the caller applies the plan through core/ProposedEdit).
    void used(const Material& m, const Idea& idea);

    // The generator off the window's thread: next() (or adjusted()) run on a copy of this generator, then the copy's
    // progress taken back here: its random state, the ideas it offered and the themes it found. What was learned here
    // meanwhile (dismissals, reasons, ideas used) stays. One copy at a time, so two never make the same idea.
    void adopt(const IdeaGenerator& ran);

    // How the last next() went: whether it had to widen, and how many tries it made.
    bool widened() const { return widened_; }
    int lastTries() const { return lastTries_; }
    const RecipeList& recipes() const { return recipes_; }

    // How alike two plans are, 0..1: the share of their source time in common (order left out), so the same moments
    // shuffled count as the same.
    static double overlap(const proposal::EditPlan& a, const proposal::EditPlan& b);
    // The most an idea may share with one on screen or one dismissed (by overlap()).
    static constexpr double kMaxOverlap = 0.6;

private:
    std::optional<Idea> attempt(const Material& m, const Recipe& r, const Settings& s, uint64_t seed) const;
    bool fresh(const Idea& idea, const std::vector<Idea>& onScreen, const std::set<std::string>& dismissed) const;
    Settings pickSettings(const Material& m, const Recipe& r, const Choices& c, bool wide);
    const Recipe* recipeById(const std::string& id) const;

    RecipeList recipes_;
    Rng rng_;
    IdeaPreferences prefs_;
    bool persist_ = false;
    std::function<std::vector<std::string>(const Material&, uint64_t, int)> themes_;
    std::vector<std::string> extraThemes_;            // themes the theme source gave
    std::set<std::string> offered_;                   // keys offered while it runs
    std::vector<Idea> dismissedIdeas_;                // dismissed while it runs (for overlap), the newest
    static constexpr size_t kMostDismissedKept = 2000;  // (as many as the dismissed store keeps)
    bool widened_ = false;
    int lastTries_ = 0;
};

}  // namespace montage::ideas
