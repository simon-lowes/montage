// Montage — grading by dragging on the scopes. A drag on a level trace (the luma waveform, a parade panel) takes the
// graded pixels at the level pressed to the level released at; a drag on the vectorscope takes the colours at the
// chroma pressed (at the luma they have) to the chroma released at. Either is solved through a Color Correct itself,
// with the rest of its settings kept: the controls of the part of the range the level falls in (lift in the shadows,
// gamma in the mid-tones, gain in the highlights), the master control for the luma waveform, a channel's for a parade
// panel and all three channels' (the colour wheel) for the vectorscope.
#pragma once

#include <string>

#include "core/Model.h"

namespace montage {

enum class ScopeRange { Lift, Gamma, Gain };
// Lift below a third of the range, gain above two thirds, gamma between.
ScopeRange scopeRangeAt(double level);
const char* scopeRangeControl(ScopeRange r);  // "lift", "gamma", "gain"

// A Color Correct's picture of one pixel (code values 0..1 in, as the effect renders them).
void gradePixel(const Effect& cc, FrameTime t, const double in[3], double out[3]);

// The level drag: graded pixels of `channel` (0 R, 1 G, 2 B; -1 the luma, with the sequence's weights `luma`) at
// level `from` taken to `to`, by the controls of the range `from` lies in (`range`, when given, set to it). The pixel
// dragged is taken as neutral (a grey whose graded channel reads `from`). The control is set at frame t (a keyframe
// when it is animated). False when no pixel reads `from` (`cc` unchanged) or the control's range does not reach `to`
// (it is set as close as it gets).
bool solveLevelDrag(Effect& cc, FrameTime t, int channel, double from, double to, const double luma[3],
                    ScopeRange* range = nullptr);

// The vectorscope drag: colours at chroma `from` (Cb, Cr of R′G′B′ 0..1, with the weights `luma`) and luma `level`
// taken to chroma `to` at that luma, by the three channel controls of the range `level` lies in. False when the
// controls cannot reach it (they are set as close as they get).
bool solveChromaDrag(Effect& cc, FrameTime t, double level, const double from[2], const double to[2], const double luma[3],
                     ScopeRange* range = nullptr);

// R′G′B′ of luma y and chroma (cb, cr), with the weights `luma` (closed form: Cb = (B′ − Y′) / (2 (1 − Kb))).
void rgbOfYCbCr(const double luma[3], double y, double cb, double cr, double rgb[3]);

}  // namespace montage
