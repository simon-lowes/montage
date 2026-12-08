// Montage — Match Voice: makes dialogue recorded on another microphone or in another room
// sound like a reference clip. Both voices' long-term spectra are measured
// (third-octave bands over the speech), and the Parametric EQ is fitted to
// the difference in shape (not level: Auto Mix and clip volume handle that).
#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "core/Model.h"

namespace montage {

// Third-octave band centres, 100 Hz to 10 kHz.
const std::vector<double>& voiceBands();
// The long-term spectrum of the louder (spoken) moments, dB per band.
std::vector<double> speechSpectrum(const std::vector<float>& mono, int rate);

struct VoiceEq {
    double lowDb = 0, b1Db = 0, b2Db = 0, b3Db = 0, highDb = 0;  // the Parametric EQ's gains
    double beforeDb = 0;  // RMS difference in shape before matching
    double afterDb = 0;   // and what the EQ leaves
};
// The EQ setting that turns `target`'s spectrum towards `reference`'s: low
// shelf 120 Hz, bells at 300 Hz, 1.2 kHz and 4 kHz (Q 0.9), high shelf 8 kHz,
// each within +/-12 dB.
VoiceEq fitVoiceEq(const std::vector<double>& target, const std::vector<double>& reference, double rate = 48000);
// The Parametric EQ effect for it, tagged as Match Voice's (strings["match"] = "voice").
Effect voiceEqEffect(Project& p, const VoiceEq& eq);
// Applies an EQ to a spectrum (for checking a match).
std::vector<double> withVoiceEq(const std::vector<double>& spectrum, const VoiceEq& eq, double rate = 48000);

// Runs the EQ over mono audio (for measuring what it does).
void applyVoiceEqTo(std::vector<float>& mono, const VoiceEq& eq, double rate = 48000);

// What a clip plays (its source range, decoded) as mono at `rate`; at least a second of it.
bool clipSpeechAudio(const Project& p, const Sequence& s, const Clip& c, std::vector<float>& mono, std::string* error = nullptr,
                     int rate = 48000);
// The same with its two sides apart (a mono clip's alike).
bool clipStereoAudio(const Project& p, const Sequence& s, const Clip& c, std::vector<float>& left, std::vector<float>& right,
                     std::string* error = nullptr, int rate = 48000);
// The spectrum of what a clip plays.
bool clipSpeechSpectrum(const Project& p, const Sequence& s, const Clip& c, std::vector<double>& out, std::string* error = nullptr);
// Puts the EQ first in the clip's effects, replacing an earlier Match Voice EQ.
void applyVoiceEq(Project& p, Clip& c, const VoiceEq& eq);
// Matches each clip to the reference: a Match Voice EQ first in its effects
// (replacing an earlier one). Returns how many clips were matched.
int matchVoices(Project& p, Sequence& s, const std::vector<Id>& clips, const std::vector<double>& reference,
                std::string* error = nullptr);

// ---- EQ and level matching ----
// A clip's tone and loudness made a reference clip's, as an ordinary Parametric EQ: up to sixteen bands (a low and a
// high shelf, bells between) whose gains are fitted to the difference between the two sounds' long-term spectra, every
// third octave from 25 Hz to 20 kHz, and its Output bringing the clip to the reference's loudness. Unlike Match Voice
// it hears all of a sound (music, effects, ambience), or with `speech` only its louder moments.

// Third-octave band centres, 25 Hz to 20 kHz.
const std::vector<double>& matchBands();
// The long-term spectrum, dB per matchBands() band: the mean power of every frame within 50 dB of the loudest, or with
// `speech` of the louder 40 %. Bands past the rate's Nyquist frequency are -120.
std::vector<double> longTermSpectrum(const std::vector<float>& mono, int rate, bool speech = false);

struct MatchEqBand {
    int type = 0;  // core/Effects.h EqBandType: kEqLowShelf, kEqBell or kEqHighShelf
    double hz = 1000, db = 0, q = 1;
};
struct MatchEq {
    std::vector<MatchEqBand> bands;
    double outputDb = 0;     // the EQ's Output: the level
    bool levelSet = false;   // (not when either's loudness could not be measured)
    double beforeDb = 0, afterDb = 0;  // the spectra's RMS difference in shape (level taken out) before and after
    double worstDb = 0;      // and the largest left in any band
    double referenceLufs = -70, targetLufs = -70, matchedLufs = -70;
};
struct MatchEqOptions {
    bool tone = true;
    bool level = true;
    bool speech = false;  // the louder moments only (dialogue)
    int maxBands = 16;    // 2 to 16
};
// The bands that turn spectrum `target` towards `reference` (dB per matchBands() band), within +/-24 dB, those that
// would move less than a quarter of a dB left out.
MatchEq fitMatchEq(const std::vector<double>& target, const std::vector<double>& reference, double rate = 48000, int maxBands = 16);
// Works the whole match out from mono audio at `rate`: tone, then the level of what the tone makes.
MatchEq planMatchEq(const std::vector<float>& reference, const std::vector<float>& target, int rate, const MatchEqOptions& o = {});
// `mono` as the match makes it sound (its bands and Output).
void applyMatchEqTo(std::vector<float>& mono, const MatchEq& eq, double rate = 48000);
// The Parametric EQ effect for it, its bands b1, b2, ... as any EQ's, tagged as the match's (strings["match"] = "eq").
Effect matchEqEffect(Project& p, const MatchEq& eq);
// Puts it first in the clip's effects, replacing an earlier EQ and level match.
void applyMatchEq(Project& p, Clip& c, const MatchEq& eq);
// Matches each audio clip to the reference clip as each is heard (their clip volumes counted, at their middles).
// Returns how many were matched; `plans` gets each one's, in order.
int matchEqToReference(Project& p, Sequence& s, Id reference, const std::vector<Id>& clips, const MatchEqOptions& o = {},
                       std::vector<std::pair<Id, MatchEq>>* plans = nullptr, std::string* error = nullptr,
                       const std::function<void(double)>& progress = {}, const std::atomic<bool>* cancel = nullptr);

}  // namespace montage
