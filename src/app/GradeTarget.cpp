#include "GradeTarget.h"

#include "core/GradeGraph.h"

namespace montage {

namespace {

// The effects a node's go in (the shared node's for a shared node).
std::vector<Effect>* nodeEffects(Sequence& s, Clip& c, int node) {
    if (const GradeNode* n = node ? findGradeNode(c.grade, node) : nullptr; n && n->shared) {
        for (SharedNode& sn : s.sharedNodes)
            if (sn.id == n->shared) return &sn.effects;
        return nullptr;
    }
    return &c.effects;
}

}  // namespace

int gradeNodeOf(const Clip& c, int picked) {
    if (c.grade.empty()) return 0;
    if (const GradeNode* n = picked ? findGradeNode(c.grade, picked) : nullptr; n && n->kind == "corrector") return picked;
    for (int key : gradeOrder(c.grade))
        if (const GradeNode* n = findGradeNode(c.grade, key); n && n->kind == "corrector") return key;
    return 0;
}

const Effect* nodeEffect(const Sequence& s, const Clip& c, int node, const std::string& type) {
    if (node)
        for (const Effect* e : gradeNodeEffects(s, c, node))
            if (e->type == type) return e;
    if (!node)
        for (const Effect& e : c.effects)
            if (e.type == type && e.node == 0) return &e;
    return nullptr;
}

Effect* nodeEffect(Sequence& s, Clip& c, int node, const std::string& type) {
    std::vector<Effect>* effects = nodeEffects(s, c, node);
    if (!effects) return nullptr;
    const bool shared = effects != &c.effects;
    for (Effect& e : *effects)
        if (e.type == type && (shared || e.node == node)) return &e;
    return nullptr;
}

Effect* nodeEffectMade(Project& p, Sequence& s, Clip& c, int node, const std::string& type) {
    if (Effect* e = nodeEffect(s, c, node, type)) return e;
    std::vector<Effect>* effects = nodeEffects(s, c, node);
    if (!effects) return nullptr;
    Effect made = makeEffect(p, type);
    if (effects == &c.effects) made.node = node;
    effects->push_back(made);
    return &effects->back();
}

}  // namespace montage
