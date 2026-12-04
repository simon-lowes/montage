// Montage — the whole-cut recipes of edit ideas (core/Recipe.h): Best moments, Cut to the music, the story from what is
// said, a theme, and a vertical short. Each turns the project's own data and the analysis kept with it into a whole
// edit plan, through the engines Montage already has:
// - Best moments: the liveliest stretches of the footage (render/Highlights' scores and its way of picking peaks).
// - Cut to the music: a cut on every beat or bar of a step set by the music's tempo and the length and pace asked for
//   (never by how many clips there are), from the beat analysis of a sound the user added (media/Beats); straight cuts,
//   the music under the whole cut from its start.
// - The story from what is said: the clearest sentences of the transcripts (render/Shorts' sentence windows and
//   scores), in the order they were said, each with its own picture and sound (as render/PaperEdit lays out lines).
// - A theme: the shots whose description, or whose look in the visual index, matches the theme's words, in the order
//   shot. Shots are matched against the words only, never against each other.
// - Vertical short: the best stretch of what is said, without its fillers and long pauses, in a 9:16 frame round the
//   subject (media/Reframe), with captions (render/Shorts' way).
// Every plan places each moment's picture with its own sound, and holds only the moments it uses.
#pragma once

#include <string>
#include <vector>

#include "core/Recipe.h"

namespace montage::ideas {

// The recipes, for builtinRecipes(): best-moments, music-cut, story, theme, vertical.
void addWholeCutRecipes(RecipeList& list);

// ---- What the recipes do, as functions of the material (the recipes call these) -------------------------------------

Outcome bestMomentsPlan(const Material& m, const Settings& s, uint64_t seed);
Outcome musicCutPlan(const Material& m, const Settings& s, uint64_t seed);
Outcome storyPlan(const Material& m, const Settings& s, uint64_t seed);
// `query`: the theme's words embedded by the visual search model (media/VisualSearch.h ClipModel::text), or empty to
// match the shot descriptions alone.
Outcome themePlan(const Material& m, const Settings& s, uint64_t seed, const std::vector<float>& query = {});
// `frame`: find each moment's subject in its picture (reads the footage) to frame it; else each is centred.
Outcome verticalPlan(const Material& m, const Settings& s, uint64_t seed, bool frame = true);

// Where Cut to the music cuts: seconds of the music, the first 0 (the start of the cut and the music), each after it
// a beat (or, when the step is a bar or more, the first beat of a bar), the last where the cut ends. The step comes
// from the tempo and the length and pace asked for only. Empty when the music has no beat or is too short.
struct BeatCuts {
    std::vector<double> points;
    int every = 1;      // beats (or bars) from one cut to the next
    bool bars = false;
};
BeatCuts beatCutPoints(const BeatGrid& g, double musicSeconds, double seconds, Pace pace);

// The plan shape for a shape setting (0:0 for widescreen: the sequence's own).
void shapeOf(Shape s, int& w, int& h);

// Themes the shot descriptions suggest: the words most shots are described with (each shot counted once), most used
// first, at most `max`.
std::vector<std::string> themeWords(const Project& p, const std::vector<Id>& footage, size_t max = 5);

}  // namespace montage::ideas
