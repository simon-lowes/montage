// Montage — the effects a control outside the Inspector (a Tangent panel, the Grade panel) grades with: those of the
// clip's picked corrector node, a shared node's where it is one, or the clip's own when its grade is a stack.
#pragma once

#include <string>
#include <vector>

#include "core/Effects.h"
#include "core/Model.h"

namespace montage {

// Of a clip whose grade has nodes, the corrector to grade in: `picked` when it is one, else the first (0: none, or a
// grade that is a stack).
int gradeNodeOf(const Clip& c, int picked);
// The effect of a type the clip's node grades with (its first, on or off), or null.
const Effect* nodeEffect(const Sequence& s, const Clip& c, int node, const std::string& type);
Effect* nodeEffect(Sequence& s, Clip& c, int node, const std::string& type);
// The same, made (at the end of the node's effects) when it has none. Null when the shared node is gone.
Effect* nodeEffectMade(Project& p, Sequence& s, Clip& c, int node, const std::string& type);

}  // namespace montage
