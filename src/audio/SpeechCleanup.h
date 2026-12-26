// Montage — dialogue cleanup: noise reduction and voice isolation.
//
// Both work on a clip's whole source audio rather than block by block: with
// the entire recording available they need no latency compensation, the
// noise print can come from the quietest moments of the file, and the
// result is cached, so seeking and scrubbing cost nothing. Playback uses
// the original audio until the cleaned copy is ready; exports wait for it.
#pragma once

#include <atomic>
#include <string>
#include <vector>

#include "core/Model.h"
#include "media/BandwidthExtension.h"
#include "media/Decoder.h"

namespace montage {

// Effect types processed this way ("denoise", "voice_isolate", "enhance_speech", "bandwidth_extension",
// "declick", "declip", "deplosive", "dewind" and "pitch_shift" from AudioRepair.h, "dialogue_align" from
// DialogueAlign.h, "elastic_audio" and "pitch_contour" from ElasticAudio.h, and "ara", an ARA plug-in, from AraHost.h).
bool isSourceAudioEffect(const std::string& type);
// (A Dialogue Alignment is for one take of an audition: DialogueAlign.h dialogueAlignmentApplies.)
// True if this build includes the RNNoise voice model.
bool hasVoiceIsolation();

// Spectral noise reduction. The noise print is the average spectrum of the
// quietest tenth of the recording; each frequency is then reduced where it
// is not clearly above that print. `reductionDb` limits how far noise is
// turned down, `sensitivity` (0..100) how readily a sound counts as noise.
void reduceNoise(const AudioBuffer& in, AudioBuffer& out, double reductionDb, double sensitivity,
                 const std::atomic<bool>* cancel = nullptr);

// De-reverb: the late reverberation
// of a room is estimated from the sound itself, as what was heard a little earlier decaying at the room's rate
// (Lebart, Boucher and Denbigh's model), and taken out by spectral subtraction. `reverbTime` is the room's RT60 in
// seconds (0: estimated from how fast the sound dies away after it stops); `amount` 0..100 mixes the result with
// the original, and nothing is turned down by more than `maxReductionDb`.
void dereverb(const AudioBuffer& in, AudioBuffer& out, double amount, double reverbTime, double maxReductionDb,
              const std::atomic<bool>* cancel = nullptr);
// The room's reverberation time (RT60, seconds) from the fastest free decays in the sound; 0 if none was found.
double estimateReverbTime(const AudioBuffer& in);
// The same from a level already measured in 10 ms steps (dB): the lower quartile of the T20-style falls after loud
// moments; 0 if fewer than three were found.
double reverbTimeFromLevels(const std::vector<double>& level);

// Keeps speech and removes everything else with RNNoise (Xiph, BSD), mixed
// with the original by `amount` (0..100). False if unavailable.
bool isolateVoice(const AudioBuffer& in, AudioBuffer& out, double amount, const std::atomic<bool>* cancel = nullptr);

// Takes noise and room out of speech with DeepFilterNet3 (media/SpeechEnhance.h),
// or with `background` keeps everything but the speech (the original less the
// speech, lined up: music, effects and ambience). What is taken out is turned
// down by at most `maxReductionDb`, and the result is mixed with the original
// by `amount` (0..100). False if the model is not available (`error` says why).
bool enhanceSpeech(const AudioBuffer& in, AudioBuffer& out, double amount, double maxReductionDb, bool background = false,
                   const std::atomic<bool>* cancel = nullptr, std::string* error = nullptr);

// Restores the missing top of band-limited speech (media/BandwidthExtension.h): the cut-off found from both channels
// together (or `cutoff` Hz), and each channel restored with the same checkpoints (a mono recording once). False (with
// `error`) when a model is missing or failed.
bool restoreBandwidth(const AudioBuffer& in, AudioBuffer& out, double amount, double cutoff = 0, const std::atomic<bool>* cancel = nullptr,
                      std::string* error = nullptr, const BweNetwork& network = {}, BweResult* result = nullptr);
// It is for speech: a clip whose role is Music or Effects is left alone (true for every other effect).
bool bandwidthExtensionApplies(const Effect& e, const Clip& c);
// The cut-off of the sound's speech and the checkpoints that would restore it (`cutoff` > 0: that one).
BweResult bandwidthPlanFor(const AudioBuffer& in, double cutoff = 0);

// The source audio with the clip's source effects applied, in order. With
// `blocking` the work is done now; otherwise it starts in the background and
// nullptr is returned until it is ready. An ambisonic field (four channels or
// more) has its W cleaned and the same change, frequency by frequency, made to
// its other channels, so its directions hold (with Pitch Shift: the channels in
// pairs). With `keep`, work started without blocking is never cancelled to make room (someone polls for it).
// Where another file it needs could not be read whole (another sound of an elastic group, the file's own tracks), what
// was made without it is given and that file noted (media/MediaPool.h UnreadFootage). It is made again after a while, and
// at once for a blocking caller when what there is was made in the background.
AudioBufferPtr cleanedAudio(const std::string& path, const AudioBufferPtr& source, const std::vector<const Effect*>& effects,
                            bool blocking, bool keep = false);
// Number of cleanups still running in the background.
int cleanupsRunning();
// The cleanups running in the background and how far they have come together (0..1; -1 with none running): each by
// its effects done, wow and flutter's by its own progress.
struct CleanupProgress {
    int running = 0;
    double fraction = -1;
};
CleanupProgress cleanupProgress();
// Forgets the cleaned copies that left an effect out for want of its model, so they are made again (after a download).
void retryCleanupsMissingModels();
// Those made while a file they need could not be read whole are made again when next asked for (an export begins).
void retryUnreadCleanups();
// (Tests: Azimuth on every channel holds at most `samples` of a file's tracks, 0 for its own budget; and how many it
// read of the last file it lined up, or tried to.)
void setAzimuthTrackBudgetForTesting(size_t samples);
size_t azimuthSamplesReadForTesting();

}  // namespace montage
