#include "FaceMotion.h"

#include <algorithm>
#include <cmath>
#include <complex>

namespace montage {

namespace {

struct Eye {
    int outer, inner, upper, lower, iris;
};
constexpr Eye kEyes[2] = {{33, 133, 159, 145, 468}, {263, 362, 386, 374, 473}};

double median(std::vector<double> v) {
    if (v.empty()) return 0;
    const size_t k = v.size() / 2;
    std::nth_element(v.begin(), v.begin() + long(k), v.end());
    return v[k];
}

}  // namespace

double eyeOpenness(const FaceMesh& m, bool left) {
    if (!m.valid()) return 0;
    const Eye& e = kEyes[left ? 1 : 0];
    const double width = std::hypot(m.x(e.outer) - m.x(e.inner), m.y(e.outer) - m.y(e.inner));
    return width > 1e-6 ? std::hypot(m.x(e.upper) - m.x(e.lower), m.y(e.upper) - m.y(e.lower)) / width : 0;
}

void eyeGaze(const FaceMesh& m, double& right, double& up) {
    right = up = 0;
    if (!m.valid()) return;
    for (const Eye& e : kEyes) {
        // The eye's own directions: across from corner to corner (to the picture's right), and down at right angles.
        double ax = m.x(e.outer) - m.x(e.inner), ay = m.y(e.outer) - m.y(e.inner);
        const double width = std::hypot(ax, ay);
        if (width < 1e-6) continue;
        ax /= width, ay /= width;
        if (ax < 0) ax = -ax, ay = -ay;
        const double dx = -ay, dy = ax;
        const double cx = (m.x(e.outer) + m.x(e.inner)) / 2, cy = (m.y(e.upper) + m.y(e.lower)) / 2;
        const double ix = m.x(e.iris) - cx, iy = m.y(e.iris) - cy, r = 0.4 * width;
        right += std::asin(std::clamp((ix * ax + iy * ay) / r, -1.0, 1.0)) * 180 / M_PI / 2;
        up -= std::asin(std::clamp((ix * dx + iy * dy) / r, -1.0, 1.0)) * 180 / M_PI / 2;
    }
}

std::vector<Blink> findBlinks(const std::vector<double>& openness, int longest) {
    std::vector<Blink> out;
    const double usual = median(openness);
    if (usual <= 0) return out;
    const int n = int(openness.size());
    for (int i = 0; i < n;) {
        if (openness[size_t(i)] >= 0.5 * usual) {
            ++i;
            continue;
        }
        Blink b{i, i, i};
        while (b.last + 1 < n && openness[size_t(b.last) + 1] < 0.5 * usual) ++b.last;
        for (int k = b.first; k <= b.last; ++k)
            if (openness[size_t(k)] < openness[size_t(b.deepest)]) b.deepest = k;
        if (b.last - b.first + 1 <= longest) out.push_back(b);
        i = b.last + 1;
    }
    return out;
}

std::vector<int> findGazeTurns(const std::vector<double>& right, const std::vector<double>& up, double degrees) {
    const int n = int(std::min(right.size(), up.size()));
    std::vector<double> change(size_t(std::max(0, n)), 0);
    for (int i = 3; i + 3 <= n; ++i) {
        double bx = 0, by = 0, ax = 0, ay = 0;
        for (int k = 1; k <= 3; ++k) bx += right[size_t(i - k)] / 3, by += up[size_t(i - k)] / 3;
        for (int k = 0; k < 3; ++k) ax += right[size_t(i + k)] / 3, ay += up[size_t(i + k)] / 3;
        change[size_t(i)] = std::hypot(ax - bx, ay - by);
    }
    std::vector<int> out;
    for (int i = 0; i < n; ++i) {
        if (change[size_t(i)] < degrees) continue;
        // (the largest of a run of changes within three frames)
        bool largest = true;
        for (int k = std::max(0, i - 3); k <= std::min(n - 1, i + 3) && largest; ++k)
            largest = k == i || change[size_t(k)] < change[size_t(i)] || (change[size_t(k)] == change[size_t(i)] && k > i);
        if (largest) out.push_back(i);
    }
    return out;
}

void steadyMeshes(std::vector<FaceMesh>& frames, const MeshSteadying& s) {
    const int n = int(frames.size()), N = kFaceMeshAllPoints;
    if (n < 2 || s.radius < 1) return;
    for (const FaceMesh& m : frames)
        if (!m.valid()) return;
    using C = std::complex<double>;
    auto at = [](const FaceMesh& m, int i) { return C(m.x(i), m.y(i)); };
    // Each frame's head: the similarity (a complex factor and two middles) taking the first frame's face onto it, fitted
    // to all the face's points.
    const FaceMesh& ref = frames[0];
    C refMid = 0;
    for (int i = 0; i < kFaceMeshPoints; ++i) refMid += at(ref, i) / double(kFaceMeshPoints);
    std::vector<C> factor(static_cast<size_t>(n)), mid(static_cast<size_t>(n));
    for (int f = 0; f < n; ++f) {
        C m = 0;
        for (int i = 0; i < kFaceMeshPoints; ++i) m += at(frames[size_t(f)], i) / double(kFaceMeshPoints);
        C num = 0;
        double den = 0;
        for (int i = 0; i < kFaceMeshPoints; ++i) {
            const C a = at(ref, i) - refMid, b = at(frames[size_t(f)], i) - m;
            num += std::conj(a) * b, den += std::norm(a);
        }
        factor[size_t(f)] = den > 0 && std::abs(num) > 0 ? num / den : C(1);
        mid[size_t(f)] = m;
    }
    // Each point where it is on the face (the first frame's face), and its depth on that scale.
    std::vector<C> local(size_t(n) * N);
    std::vector<double> depth(size_t(n) * N);
    for (int f = 0; f < n; ++f)
        for (int i = 0; i < N; ++i) {
            local[size_t(f) * N + i] = (at(frames[size_t(f)], i) - mid[size_t(f)]) / factor[size_t(f)] + refMid;
            depth[size_t(f) * N + i] = frames[size_t(f)].z(i) / std::abs(factor[size_t(f)]);
        }
    // Smoothed over the frames either side, each weighted by its nearness in time and by how near the point is to where
    // it is on this frame (a point that has moved by much more than the noise has really moved).
    const double sigmaT = std::max(1.0, s.radius / 2.0), range = 2 * std::max(1e-6, s.noise * s.noise);
    for (int f = 0; f < n; ++f) {
        FaceMesh& out = frames[size_t(f)];
        for (int i = 0; i < N; ++i) {
            const C here = local[size_t(f) * N + i];
            C sum = 0;
            double z = 0, weight = 0;
            for (int g = std::max(0, f - s.radius); g <= std::min(n - 1, f + s.radius); ++g) {
                const C there = local[size_t(g) * N + i];
                const double w = std::exp(-0.5 * (g - f) * (g - f) / (sigmaT * sigmaT) - std::norm(there - here) / range);
                sum += w * there, z += w * depth[size_t(g) * N + i], weight += w;
            }
            const C p = (sum / weight - refMid) * factor[size_t(f)] + mid[size_t(f)];
            out.points[size_t(i) * 3] = float(p.real());
            out.points[size_t(i) * 3 + 1] = float(p.imag());
            out.points[size_t(i) * 3 + 2] = float(z / weight * std::abs(factor[size_t(f)]));
        }
        faceMeshPose(out);
    }
}

std::vector<FaceMesh> steadyFacesAt(const std::vector<std::vector<FaceMesh>>& frames, size_t middle, const MeshSteadying& s) {
    if (middle >= frames.size()) return {};
    std::vector<FaceMesh> out = frames[middle];
    // (a face's middle and width, from its points)
    auto place = [](const FaceMesh& m, double& x, double& y, double& w) {
        double x0 = 1e300, x1 = -1e300;
        x = y = 0;
        for (int i = 0; i < kFaceMeshPoints; ++i) x += m.x(i) / kFaceMeshPoints, y += m.y(i) / kFaceMeshPoints, x0 = std::min(x0, double(m.x(i))), x1 = std::max(x1, double(m.x(i)));
        w = x1 - x0;
    };
    for (FaceMesh& face : out) {
        if (!face.valid()) continue;
        std::vector<FaceMesh> run{face};
        size_t at = 0;  // (where the middle frame is in the run)
        for (const int way : {-1, 1}) {
            const FaceMesh* last = &face;
            for (long f = long(middle) + way; f >= 0 && f < long(frames.size()); f += way) {
                double lx, ly, lw;
                place(*last, lx, ly, lw);
                const FaceMesh* best = nullptr;
                double bestD = lw / 3;
                for (const FaceMesh& m : frames[size_t(f)]) {
                    if (!m.valid()) continue;
                    double x, y, w;
                    place(m, x, y, w);
                    if (const double d = std::hypot(x - lx, y - ly); d < bestD) best = &m, bestD = d;
                }
                if (!best) break;
                if (way < 0) run.insert(run.begin(), *best), ++at;
                else run.push_back(*best);
                last = best;
            }
        }
        if (run.size() < 2) continue;
        steadyMeshes(run, s);
        face = run[at];
    }
    return out;
}

}  // namespace montage
