// Montage tests: where two composed USD stages differ (for the tests of USD composition and of USD written again).
#pragma once

#include <QString>
#include <cmath>
#include <functional>
#include <set>
#include <string>

#include "media/Usd.h"

namespace montage::testing {

// The first difference between two stages' composed prims (empty when they are the same): the same prims at the same
// paths with the same specifier and type, the same attributes (type, default, time samples, connections) and the same
// relationships. Numbers match to `tolerance`; asset paths match when the files they resolve to hold the same bytes
// (`byBytes`) or are the same path. What only says how the prims were composed (their arcs, variant selections, kind
// and API schemas) is not compared.
inline QString usdStageDifference(const usd::Stage& a, const usd::Stage& b, bool byBytes = false, double tolerance = 1e-9) {
    auto sameValue = [&](const usd::Value& x, const usd::Value& y) {
        if (x.kind != y.kind || x.width != y.width || x.numbers.size() != y.numbers.size() || x.texts.size() != y.texts.size() || x.asset != y.asset)
            return false;
        for (size_t i = 0; i < x.numbers.size(); ++i)
            if (!(std::fabs(x.numbers[i] - y.numbers[i]) <= tolerance)) return false;
        for (size_t i = 0; i < x.texts.size(); ++i) {
            if (x.texts[i] == y.texts[i]) continue;
            if (!x.asset || !byBytes) return false;
            std::string bx, by;
            if (!a.readAsset(x.texts[i], bx) || !b.readAsset(y.texts[i], by) || bx != by) return false;
        }
        return true;
    };
    std::function<QString(const usd::Prim&, const usd::Prim&, const std::string&)> prim = [&](const usd::Prim& x, const usd::Prim& y,
                                                                                               const std::string& path) -> QString {
        const QString at = QString::fromStdString(path);
        if (x.specifier != y.specifier) return at + ": specifier";
        if (x.typeName != y.typeName) return at + ": type " + QString::fromStdString(x.typeName) + " against " + QString::fromStdString(y.typeName);
        if (x.active != y.active) return at + ": active";
        std::set<std::string> names;
        for (const auto& [n, v] : x.attributes) names.insert(n);
        for (const auto& [n, v] : y.attributes) names.insert(n);
        for (const std::string& n : names) {
            const usd::Attribute* p = x.attribute(n);
            const usd::Attribute* q = y.attribute(n);
            const QString name = at + "." + QString::fromStdString(n);
            if (!p || !q) return name + (p ? " only in the first" : " only in the second");
            if (p->typeName != q->typeName) return name + ": type";
            if (!sameValue(p->value, q->value)) return name + ": value";
            if (p->samples.size() != q->samples.size()) return name + ": number of time samples";
            for (size_t s = 0; s < p->samples.size(); ++s)
                if (std::fabs(p->samples[s].first - q->samples[s].first) > tolerance || !sameValue(p->samples[s].second, q->samples[s].second))
                    return name + ": time sample " + QString::number(s);
            if (p->connections != q->connections) return name + ": connections";
        }
        if (x.relationships != y.relationships) return at + ": relationships";
        std::set<std::string> kids;
        for (const usd::Prim& c : x.children) kids.insert(c.name);
        for (const usd::Prim& c : y.children) kids.insert(c.name);
        for (const std::string& k : kids) {
            const usd::Prim* p = x.child(k);
            const usd::Prim* q = y.child(k);
            const std::string kp = (path == "/" ? "/" : path + "/") + k;
            if (!p || !q) return QString::fromStdString(kp) + (p ? " only in the first" : " only in the second");
            if (QString d = prim(*p, *q, kp); !d.isEmpty()) return d;
        }
        return {};
    };
    return prim(a.layer.root, b.layer.root, "/");
}

}  // namespace montage::testing
