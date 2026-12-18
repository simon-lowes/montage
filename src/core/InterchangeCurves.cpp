#include "InterchangeCurves.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace montage {

std::vector<std::pair<double, Interp>> curveKeys(const std::vector<const Param*>& params) {
    // (every key in time order, then those at one time merged: sorted once, not searched for each key)
    std::vector<std::pair<double, Interp>> all, out;
    for (const Param* q : params)
        if (q)
            for (const Keyframe& k : q->keys) all.emplace_back(k.time(), k.interp);
    std::stable_sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& k : all) {
        if (!out.empty() && std::fabs(k.first - out.back().first) < 1e-9) {
            if (out.back().second != k.second) out.back().second = Interp::Linear;
        } else {
            out.push_back(k);
        }
    }
    return out;
}

std::vector<Param> curveParams(const std::vector<CurvePoint>& points) {
    std::vector<Param> out;
    if (points.empty()) return out;
    out.resize(points.front().v.size());
    for (size_t c = 0; c < out.size(); ++c) {
        for (const CurvePoint& p : points)
            if (c < p.v.size()) out[c].addKeyAt(p.t, p.v[c], p.interp);
        if (!out[c].keys.empty()) out[c].value = out[c].keys.front().v;
    }
    return out;
}

namespace {

// The frames a curve is checked at: every whole frame of [0, length], its end, and the keys within it.
std::vector<double> checkTimes(const std::vector<std::pair<double, Interp>>& keys, double length) {
    std::vector<double> ts;
    for (double f = 0; f <= length + 1e-9; f += 1) ts.push_back(f);
    if (ts.empty() || std::fabs(ts.back() - length) > 1e-9) ts.push_back(length);
    for (const auto& k : keys)
        if (k.first > 0 && k.first < length) ts.push_back(k.first);
    std::sort(ts.begin(), ts.end());
    ts.erase(std::unique(ts.begin(), ts.end(), [](double a, double b) { return std::fabs(a - b) < 1e-9; }), ts.end());
    return ts;
}

// How far each value moves over `truth`, and the size it reaches.
void spans(const std::vector<std::vector<double>>& truth, std::vector<double>& span, std::vector<double>& size) {
    const size_t n = truth.empty() ? 0 : truth.front().size();
    std::vector<double> lo(n, std::numeric_limits<double>::infinity()), hi(n, -std::numeric_limits<double>::infinity());
    size.assign(n, 0);
    for (const auto& v : truth)
        for (size_t c = 0; c < n && c < v.size(); ++c) {
            lo[c] = std::min(lo[c], v[c]);
            hi[c] = std::max(hi[c], v[c]);
            size[c] = std::max(size[c], std::fabs(v[c]));
        }
    span.assign(n, 0);
    for (size_t c = 0; c < n; ++c) span[c] = hi[c] >= lo[c] ? hi[c] - lo[c] : 0;
}

struct Sample {
    double t;
    std::vector<double> v;
};

// The samples between two points that keep straight lines through them within `tol` of every sample (Douglas and
// Peucker's thinning, on every value at once): the ones kept, in order, without the two ends.
std::vector<Sample> thinned(const Sample& a, const Sample& b, const std::vector<Sample>& between, const std::vector<double>& tol) {
    std::vector<Sample> all;
    all.reserve(between.size() + 2);
    all.push_back(a);
    all.insert(all.end(), between.begin(), between.end());
    all.push_back(b);
    std::vector<char> keep(all.size(), 0);
    std::vector<std::pair<size_t, size_t>> stack{{0, all.size() - 1}};
    while (!stack.empty()) {
        const auto [i, j] = stack.back();
        stack.pop_back();
        if (j <= i + 1) continue;
        double worst = 0;
        size_t at = i;
        const double dt = all[j].t - all[i].t;
        for (size_t k = i + 1; k < j; ++k) {
            const double u = dt > 0 ? (all[k].t - all[i].t) / dt : 0;
            for (size_t c = 0; c < tol.size() && c < all[k].v.size(); ++c) {
                const double line = all[i].v[c] + (all[j].v[c] - all[i].v[c]) * u;
                const double d = std::fabs(all[k].v[c] - line) / tol[c];
                if (d > worst) worst = d, at = k;
            }
        }
        if (worst > 1) {
            keep[at] = 1;
            stack.emplace_back(i, at);
            stack.emplace_back(at, j);
        }
    }
    std::vector<Sample> out;
    for (size_t k = 1; k + 1 < all.size(); ++k)
        if (keep[k]) out.push_back(all[k]);
    return out;
}

}  // namespace

std::vector<CurvePoint> interchangeCurve(const std::function<std::vector<double>(double)>& values,
                                         const std::vector<std::pair<double, Interp>>& keys, double length,
                                         const CurveInterps& interps, double relativeError) {
    length = std::max(0.0, length);
    const std::vector<double> ts = checkTimes(keys, length);
    std::vector<std::vector<double>> truth;
    truth.reserve(ts.size());
    for (double t : ts) truth.push_back(values(t));
    if (truth.empty() || truth.front().empty()) return {};
    const size_t n = truth.front().size();
    std::vector<double> span, size, tol(n);
    spans(truth, span, size);
    for (size_t c = 0; c < n; ++c) tol[c] = std::max({relativeError * span[c], 1e-9 * size[c], 1e-12});

    std::vector<CurvePoint> pts;
    for (const auto& [t, interp] : keys) {
        CurvePoint p;
        p.t = t;
        p.v = values(t);
        p.v.resize(n);
        const std::optional<Interp> held = interps ? interps(interp) : std::nullopt;
        p.interp = held ? *held : Interp::Linear;
        p.key = true;
        pts.push_back(std::move(p));
    }
    if (pts.empty()) {
        pts.push_back(CurvePoint{0, truth.front(), Interp::Linear, false});
        if (length > 0) pts.push_back(CurvePoint{ts.back(), truth.back(), Interp::Linear, false});
    }

    for (int round = 0; round < 8; ++round) {
        const bool lastTry = round == 7;
        const std::vector<Param> played = curveParams(pts);
        // The stretches some check fails in: -1 before the first point, i from point i to the next (the last: after it).
        std::set<long> failing;
        for (size_t i = 0; i < ts.size(); ++i) {
            bool bad = lastTry;
            for (size_t c = 0; c < n && !bad; ++c) bad = std::fabs(played[c].keyedAtTime(ts[i]) - truth[i][c]) > tol[c];
            if (!bad) continue;
            const long at = long(std::upper_bound(pts.begin(), pts.end(), ts[i], [](double t, const CurvePoint& p) { return t < p.t - 1e-9; }) - pts.begin()) - 1;
            failing.insert(at);
        }
        if (failing.empty()) return pts;
        if (lastTry)
            for (CurvePoint& p : pts) p.interp = Interp::Linear;
        // The frames of points already there (a key between frames and a point on its frame are one key to Montage).
        std::set<double> taken;
        for (const CurvePoint& p : pts) taken.insert(std::floor(p.t + 1e-9));
        std::vector<CurvePoint> added;
        auto fill = [&](const Sample& a, const Sample& b) {
            std::vector<Sample> between;
            for (size_t i = 0; i < ts.size(); ++i)
                if (ts[i] > a.t + 1e-9 && ts[i] < b.t - 1e-9 && !taken.count(std::floor(ts[i] + 1e-9))) between.push_back({ts[i], truth[i]});
            for (Sample& s : thinned(a, b, between, tol)) added.push_back(CurvePoint{s.t, std::move(s.v), Interp::Linear, false});
        };
        for (long s : failing) {
            if (s < 0) {
                // Before the first point: from the first frame checked.
                if (ts.front() < pts.front().t - 1e-9) {
                    added.push_back(CurvePoint{ts.front(), truth.front(), Interp::Linear, false});
                    taken.insert(std::floor(ts.front() + 1e-9));
                    fill({ts.front(), truth.front()}, {pts.front().t, pts.front().v});
                }
            } else if (size_t(s) + 1 >= pts.size()) {
                // After the last: to the last frame checked.
                if (ts.back() > pts.back().t + 1e-9) {
                    pts.back().interp = Interp::Linear;
                    added.push_back(CurvePoint{ts.back(), truth.back(), Interp::Linear, false});
                    taken.insert(std::floor(ts.back() + 1e-9));
                    fill({pts.back().t, pts.back().v}, {ts.back(), truth.back()});
                }
            } else {
                pts[size_t(s)].interp = Interp::Linear;
                fill({pts[size_t(s)].t, pts[size_t(s)].v}, {pts[size_t(s) + 1].t, pts[size_t(s) + 1].v});
            }
        }
        pts.insert(pts.end(), added.begin(), added.end());
        std::stable_sort(pts.begin(), pts.end(), [](const CurvePoint& a, const CurvePoint& b) { return a.t < b.t; });
    }
    return pts;
}

double interchangeCurveError(const std::vector<CurvePoint>& points, const std::function<std::vector<double>(double)>& values,
                             double length) {
    if (points.empty()) return 0;
    const std::vector<double> ts = checkTimes({}, std::max(0.0, length));
    std::vector<std::vector<double>> truth;
    for (double t : ts) truth.push_back(values(t));
    std::vector<double> span, size;
    spans(truth, span, size);
    const std::vector<Param> played = curveParams(points);
    double worst = 0;
    for (size_t i = 0; i < ts.size(); ++i)
        for (size_t c = 0; c < played.size() && c < truth[i].size(); ++c) {
            const double scale = span[c] > 0 ? span[c] : std::max(size[c], 1e-12);
            worst = std::max(worst, std::fabs(played[c].keyedAtTime(ts[i]) - truth[i][c]) / scale);
        }
    return worst;
}

}  // namespace montage
