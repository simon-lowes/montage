// Montage — keyframes as other applications' timeline files hold them (FCPXML, AAF, OpenTimelineIO). A format
// has a few interpolations of its own (linear, hold, an ease or two) and no expressions; Montage has twenty-odd easing
// curves, Bezier handles, loops after the last key and Lua expressions. A curve is written with Montage's own keys
// wherever the format has their interpolation and plays it as Montage does, and with linear points put between them
// wherever it does not (an easing the format lacks, an expression, a loop), as few as keep the format's straight
// lines within the stated error of what Montage plays at every frame of the clip. Each stretch is checked by playing
// the written points back as Montage reads them, so a key whose neighbours change (a Bezier's automatic handles) is
// checked again.
#pragma once

#include <functional>
#include <optional>
#include <utility>
#include <vector>

#include "Model.h"

namespace montage {

// The error a written curve keeps to: a ten-thousandth of how far each value moves over the clip (a value that does
// not move: to a billionth of its size), at every frame.
constexpr double kInterchangeCurveError = 1e-4;

struct CurvePoint {
    double t = 0;                    // clip frames (a sound's key may lie between frames)
    std::vector<double> v;           // the values there (an attribute can be several: a position's x and y)
    Interp interp = Interp::Linear;  // towards the next point, as the format reads it back
    bool key = false;                // one of Montage's own keys (else a point put between keys)
};

// How a format holds an interpolation: the interpolation Montage reads it back as, or none when the format has none
// that plays like it.
using CurveInterps = std::function<std::optional<Interp>(Interp)>;

// The keys of one or more parameters together, by time: each time once, with the interpolation they share there
// (linear where they differ: the stretch is then checked and filled in like any other).
std::vector<std::pair<double, Interp>> curveKeys(const std::vector<const Param*>& params);

// The points that write a curve: `values(t)` what Montage plays at clip time t (the expression's result included);
// `keys` Montage's own keys (curveKeys); `length` the clip's frames, [0, length] being checked; `interps` the format's
// interpolations. Empty when there are no keys and no values (nothing to write).
std::vector<CurvePoint> interchangeCurve(const std::function<std::vector<double>(double)>& values,
                                         const std::vector<std::pair<double, Interp>>& keys, double length,
                                         const CurveInterps& interps, double relativeError = kInterchangeCurveError);

// The points played as Montage reads them back: one parameter per value.
std::vector<Param> curveParams(const std::vector<CurvePoint>& points);

// The largest difference at any frame of [0, length] between `points` played back and `values`, as a share of how
// far each value moves there (its size when it does not move); 0 when they agree.
double interchangeCurveError(const std::vector<CurvePoint>& points, const std::function<std::vector<double>(double)>& values,
                             double length);

}  // namespace montage
