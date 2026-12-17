#include "AdmOsc.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "render/Adm.h"

namespace montage::admosc {

namespace {

constexpr double kPi = 3.14159265358979323846;

}  // namespace

bool isAdmAddress(const std::string& address) { return address.rfind("/adm/", 0) == 0; }

bool parse(const osc::Message& m, Change& out, std::string* error) {
    out = Change{};
    auto fail = [&](const std::string& e) {
        if (error) *error = e;
        return false;
    };
    const std::string& a = m.address;
    if (a.rfind("/adm/obj/", 0) != 0) return fail(a + " is not an ADM-OSC object address (/adm/obj/<n>/...)");
    const size_t slash = a.find('/', 9);
    const std::string number = a.substr(9, slash == std::string::npos ? std::string::npos : slash - 9);
    char* end = nullptr;
    const long n = std::strtol(number.c_str(), &end, 10);
    if (number.empty() || !end || *end || n < 1 || n > 65535) return fail(a + ": objects are numbered from 1");
    out.object = int(n);
    if (slash == std::string::npos) return fail(a + " names no parameter");
    const std::string what = a.substr(slash + 1);
    // Its numbers, `count` of them.
    std::vector<double> v;
    auto numbers = [&](size_t count) {
        if (m.args.size() < count) return false;
        for (size_t i = 0; i < count; ++i) {
            bool ok = false;
            const double d = m.args[i].number(&ok);
            if (!ok || !std::isfinite(d)) return false;
            v.push_back(d);
        }
        return true;
    };
    const size_t count = what == "aed" || what == "xyz" ? 3 : what == "xy" ? 2 : 1;
    const bool known = what == "azim" || what == "elev" || what == "dist" || what == "aed" || what == "x" || what == "y" || what == "z" ||
                       what == "xy" || what == "xyz" || what == "gain" || what == "mute";
    if (!known) return true;  // (a parameter Montage does not use)
    if (what == "mute") {
        if (m.args.empty()) return fail(a + " takes 0 or 1");
        out.mute = m.args.front().truthy();
        return true;
    }
    if (!numbers(count)) return fail(a + " takes " + std::to_string(count) + (count == 1 ? " number" : " numbers"));
    if (what == "azim") out.azimuth = v[0];
    else if (what == "elev") out.elevation = v[0];
    else if (what == "dist") out.distance = v[0];
    else if (what == "aed") out.azimuth = v[0], out.elevation = v[1], out.distance = v[2];
    else if (what == "x") out.x = v[0];
    else if (what == "y") out.y = v[0];
    else if (what == "z") out.z = v[0];
    else if (what == "xy") out.x = v[0], out.y = v[1];
    else if (what == "xyz") out.x = v[0], out.y = v[1], out.z = v[2];
    else if (what == "gain") out.gainDb = v[0] > 0 ? 20 * std::log10(v[0]) : -100.0;
    return true;
}

SurroundPan apply(const Change& c, const SurroundPan& current) {
    SurroundPan p = current;
    if (c.azimuth || c.elevation || c.distance) {
        // Polar: the panner's own angle and distance (ADM's azimuth, round to the left), elevation as its height.
        const double az0 = -std::atan2(current.x, current.y) * 180 / kPi, d0 = std::min(1.0, std::hypot(current.x, current.y));
        double az = c.azimuth.value_or(az0);
        const double d = std::clamp(c.distance.value_or(d0), 0.0, 1.0);
        if (!std::isfinite(az)) az = az0;
        p.x = -std::sin(az * kPi / 180) * d;
        p.y = std::cos(az * kPi / 180) * d;
        if (c.elevation) p.z = std::clamp(*c.elevation / 30.0, 0.0, 1.0);
    }
    if (c.x || c.y || c.z) {
        // Cartesian: where an ADM file's object at that point is put (the panner's inverse of how it writes them).
        AdmPoint at = admPanPoint(p);
        if (c.x) at.x = std::clamp(*c.x, -1.0, 1.0);
        if (c.y) at.y = std::clamp(*c.y, -1.0, 1.0);
        if (c.z) at.z = std::clamp(*c.z, -1.0, 1.0);
        const SurroundPan placed = admPanPosition(at);
        p.x = placed.x, p.y = placed.y, p.z = placed.z;
    }
    return p;
}

std::vector<osc::Message> positionMessages(int object, const SurroundPan& p) {
    const std::string base = "/adm/obj/" + std::to_string(object) + "/";
    const AdmPoint at = admPanPoint(p);
    const double az = -std::atan2(p.x, p.y) * 180 / kPi, d = std::min(1.0, std::hypot(p.x, p.y));
    return {{base + "xyz", {osc::float32(float(at.x)), osc::float32(float(at.y)), osc::float32(float(at.z))}},
            {base + "aed", {osc::float32(float(az)), osc::float32(float(p.z * 30)), osc::float32(float(d))}}};
}

}  // namespace montage::admosc
