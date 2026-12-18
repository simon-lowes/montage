#include "GradeGraph.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>
#include <set>

#include "Effects.h"
#include "GradeVersions.h"
#include "ProjectIO.h"
#include "render/ColorSpace.h"

namespace montage {

bool runsBeforeGrade(const std::string& type) {
    static const std::set<std::string> types = {"video_denoise", "super_scale", "motion_deblur", "reframe_360", "redact_faces",
                                                "stereo_3d",     "motion_blur", "deflicker",     "stabilize",   "rolling_shutter",
                                                "lens_correction", "camera_track", "dirt_removal", "dust_spots", "lip_sync", "fade_restore",
                                                "film_negative", "perf_lock", "frame_repair"};
    return types.count(type) > 0;
}

bool alwaysRanBeforeGrade(const std::string& type) {
    return runsBeforeGrade(type) && type != "stabilize" && type != "rolling_shutter" && type != "lens_correction";
}

bool isGradeMixer(const GradeNode& n) { return n.kind == "parallel" || n.kind == "layer"; }

bool givesKeyOnly(const GradeNode& n) { return n.kind == "key_mixer" || n.kind == "matte"; }

int gradeNodeOutputs(const GradeNode& n) { return givesKeyOnly(n) ? 0 : n.kind == "splitter" ? 3 : 1; }

std::string gradeChannels(const GradeNode& n) { return n.mode == "ycbcr" ? "ycbcr" : "rgb"; }

void forEachGradeNode(const GradeGraph& g, const std::function<void(const GradeNode&)>& fn) {
    for (const GradeNode& n : g.nodes) {
        fn(n);
        if (!n.inner.empty() || !n.inner.links.empty()) forEachGradeNode(n.inner, fn);
    }
}

void forEachGradeNode(GradeGraph& g, const std::function<void(GradeNode&)>& fn) {
    for (GradeNode& n : g.nodes) {
        fn(n);
        if (!n.inner.empty() || !n.inner.links.empty()) forEachGradeNode(n.inner, fn);
    }
}

namespace {

// (depth-limited: a file could nest without end)
int scopeOf(const GradeGraph& g, int key, int here, int depth) {
    if (depth > 64) return -1;
    for (const GradeNode& n : g.nodes) {
        if (n.key == key) return here;
        if (n.kind == "compound")
            if (const int found = scopeOf(n.inner, key, n.key, depth + 1); found >= 0) return found;
    }
    return -1;
}

const GradeNode* findIn(const GradeGraph& g, int key, int depth) {
    if (depth > 64) return nullptr;
    for (const GradeNode& n : g.nodes) {
        if (n.key == key) return &n;
        if (n.kind == "compound")
            if (const GradeNode* found = findIn(n.inner, key, depth + 1)) return found;
    }
    return nullptr;
}

}  // namespace

int gradeScopeOf(const GradeGraph& g, int key) { return key > 0 ? scopeOf(g, key, 0, 0) : -1; }

const GradeGraph* gradeScope(const GradeGraph& g, int compound) {
    if (!compound) return &g;
    const GradeNode* n = findIn(g, compound, 0);
    return n && n->kind == "compound" ? &n->inner : nullptr;
}

GradeGraph* gradeScope(GradeGraph& g, int compound) { return const_cast<GradeGraph*>(gradeScope(std::as_const(g), compound)); }

const GradeNode* findGradeNode(const GradeGraph& g, int key) { return key > 0 ? findIn(g, key, 0) : nullptr; }

GradeNode* findGradeNode(GradeGraph& g, int key) { return const_cast<GradeNode*>(findGradeNode(std::as_const(g), key)); }

const GradeLink* gradeLinkInto(const GradeGraph& g, int to, int input) {
    for (const GradeLink& l : g.links)
        if (l.to == to && l.input == input) return &l;
    return nullptr;
}

namespace {

const GradeNode* nodeHere(const GradeGraph& g, int key) {
    for (const GradeNode& n : g.nodes)
        if (n.key == key) return &n;
    return nullptr;
}

bool validScope(const GradeGraph& g, std::set<int>& keys, bool top, int depth, std::string* why) {
    auto fail = [&](const std::string& w) {
        if (why) *why = w;
        return false;
    };
    if (depth > 64) return fail("Compound nodes are nested too deeply");
    for (const GradeNode& n : g.nodes) {
        if (n.key <= 0 || !keys.insert(n.key).second) return fail("Each node needs a key of its own");
        if (n.kind != "corrector" && !isGradeMixer(n) && n.kind != "key_mixer" && n.kind != "splitter" && n.kind != "combiner" &&
            n.kind != "compound" && n.kind != "matte")
            return fail("Unknown node kind \"" + n.kind + "\"");
        if ((n.kind == "splitter" || n.kind == "combiner") && !n.mode.empty() && n.mode != "rgb" && n.mode != "ycbcr")
            return fail("A splitter or combiner works in \"rgb\" or \"ycbcr\"");
        if (n.kind == "matte" && !n.channel.empty() && n.channel != "luma" && n.channel != "alpha")
            return fail("A matte's key is its \"luma\" or its \"alpha\"");
        if (n.kind != "compound" && (!n.inner.empty() || !n.inner.links.empty())) return fail("Only a compound node has nodes inside it");
        if (n.kind == "compound" && !validScope(n.inner, keys, false, depth + 1, why)) return false;
    }
    std::set<std::pair<int, int>> fed;
    for (const GradeLink& l : g.links) {
        const GradeNode* from = l.from ? nodeHere(g, l.from) : nullptr;
        const GradeNode* to = l.to ? nodeHere(g, l.to) : nullptr;
        if ((l.from && !from) || (l.to && !to)) return fail("A link goes to or from a node that is not there");
        if (l.from && l.from == l.to) return fail("A node cannot feed itself");
        if (!fed.insert({l.to, l.input}).second) return fail("An input takes one link");
        if (l.input < 0) return fail("No such input");
        // What leaves: the picture coming in (no key), a key mixer's or matte's key, a splitter's three pictures, or a
        // node's picture or key.
        if (!l.from && (l.key || l.output)) return fail(top ? "The clip's picture has no key" : "A compound's picture has no key");
        if (from && givesKeyOnly(*from) && !l.key) return fail(from->kind == "matte" ? "A matte gives a key, not a picture" : "A key mixer gives a key, not a picture");
        if (from && (from->kind == "splitter" || from->kind == "combiner") && l.key) return fail("A splitter or combiner gives pictures, not a key");
        if (l.output < 0 || l.output >= std::max(1, from ? gradeNodeOutputs(*from) : 1) || (l.key && l.output)) return fail("No such output");
        // What it goes into.
        if (!to) {
            if (l.input == 1 && l.key && top) continue;  // (the clip's alpha)
            if (l.input != 0 || l.key) return fail(top ? "The output takes a picture, and a key as the clip's alpha" : "A compound's output takes a picture");
        } else if (to->kind == "corrector") {
            if (l.input > 1) return fail("A corrector has a picture input and a key input");
            if ((l.input == 1) != l.key) return fail(l.key ? "A key goes into a key input" : "A picture goes into a picture input");
        } else if (to->kind == "key_mixer") {
            if (!l.key) return fail("A key mixer takes keys");
        } else if (to->kind == "matte") {
            return fail("A matte takes nothing in");
        } else if (to->kind == "splitter" || to->kind == "compound") {
            if (l.input != 0 || l.key) return fail(to->kind == "splitter" ? "A splitter takes one picture" : "A compound node takes one picture");
        } else if (to->kind == "combiner") {
            if (l.input > 2 || l.key) return fail("A combiner takes three pictures, one for each channel");
        } else if (l.key) {
            return fail("A mixer takes pictures");
        }
    }
    if (!gradeLinkInto(g, 0, 0)) return fail(top ? "The graph's output needs a link" : "A compound's output needs a link");
    // No loop: each node's inputs are settled before it.
    std::map<int, int> state;  // 1 being visited, 2 done
    std::function<bool(int)> visit = [&](int key) {
        if (!key || state[key] == 2) return true;
        if (state[key] == 1) return false;
        state[key] = 1;
        for (const GradeLink& l : g.links)
            if (l.to == key && !visit(l.from)) return false;
        state[key] = 2;
        return true;
    };
    for (const GradeNode& n : g.nodes)
        if (!visit(n.key)) return fail("The links would make a loop");
    return true;
}

}  // namespace

bool validGrade(const GradeGraph& g, std::string* why) {
    std::set<int> keys;
    return validScope(g, keys, true, 0, why);
}

bool liveGradeNode(const GradeGraph& g, int key) {
    const int scope = gradeScopeOf(g, key);
    if (scope < 0) return false;
    const GradeGraph* in = gradeScope(g, scope);
    const GradeNode* n = findGradeNode(g, key);
    if (!in || !n || !n->enabled) return false;
    const std::vector<int> order = gradeOrder(*in);
    return std::find(order.begin(), order.end(), key) != order.end() && (!scope || liveGradeNode(g, scope));
}

std::vector<int> gradeOrder(const GradeGraph& g) {
    std::vector<int> out;
    std::set<int> done, visiting;
    std::function<void(int)> visit = [&](int key) {
        if (!key || done.count(key) || visiting.count(key)) return;
        visiting.insert(key);
        std::vector<int> inputs;
        for (const GradeLink& l : g.links)
            if (l.to == key && l.from) inputs.push_back(l.from);
        std::sort(inputs.begin(), inputs.end());
        for (int k : inputs) visit(k);
        visiting.erase(key);
        done.insert(key);
        out.push_back(key);
    };
    if (const GradeLink* last = gradeLinkInto(g, 0, 0)) visit(last->from);
    if (const GradeLink* alpha = gradeLinkInto(g, 0, 1)) visit(alpha->from);
    return out;
}

bool gpuDrawnGrade(const GradeGraph& g, const std::vector<Effect>& effects) {
    if (gradeLinkInto(g, 0, 1)) return false;
    for (const GradeNode& n : g.nodes)
        if (n.kind != "corrector" && n.kind != "key_mixer" && !isGradeMixer(n)) return false;
    for (const GradeLink& l : g.links)
        if (l.output) return false;
    for (const GradeNode& n : g.nodes)
        if (!gradeNodeSpace(effects, n.key).empty()) return false;
    return true;
}

bool serialGrade(const GradeGraph& g) {
    if (g.empty()) return true;
    for (const GradeLink& l : g.links)
        if (l.key) return false;
    for (const GradeNode& n : g.nodes)
        if (n.kind != "corrector") return false;
    // From the output back to the picture, through every node once.
    std::set<int> seen;
    const GradeLink* l = gradeLinkInto(g, 0, 0);
    while (l && l->from) {
        if (!seen.insert(l->from).second) return false;
        l = gradeLinkInto(g, l->from, 0);
    }
    return l && seen.size() == g.nodes.size() && g.links.size() == g.nodes.size() + 1;
}

int nextGradeNodeKey(const GradeGraph& g) {
    int k = 0;
    forEachGradeNode(g, [&](const GradeNode& n) { k = std::max(k, n.key); });
    return k + 1;
}

const Effect* gradeNodeSettings(const std::vector<Effect>& effects, int key) {
    for (const Effect& e : effects)
        if (e.node == key && e.type == "grade_node") return &e;
    return nullptr;
}

const Effect* gradeNodeSettings(const Clip& c, int key) { return gradeNodeSettings(c.effects, key); }

std::string gradeNodeSpace(const std::vector<Effect>& effects, int key) {
    const Effect* st = gradeNodeSettings(effects, key);
    if (!st || !st->enabled) return {};
    const std::string space = st->s("space");
    return space == "Working space" ? std::string() : space;
}

const SharedNode* findSharedNode(const Sequence& s, Id id) {
    for (const SharedNode& n : s.sharedNodes)
        if (id && n.id == id) return &n;
    return nullptr;
}

std::vector<const Effect*> gradeNodeEffects(const Sequence& s, const GradeGraph& g, const std::vector<Effect>& effects, int key) {
    std::vector<const Effect*> out;
    const GradeNode* n = findGradeNode(g, key);
    if (!n || n->kind != "corrector") return out;
    if (n->shared) {
        if (const SharedNode* sn = findSharedNode(s, n->shared))
            for (const Effect& e : sn->effects) out.push_back(&e);
        return out;
    }
    for (const Effect& e : effects)
        if (e.node == key && e.type != "grade_node") out.push_back(&e);
    return out;
}

std::vector<const Effect*> gradeNodeEffects(const Sequence& s, const Clip& c, int key) { return gradeNodeEffects(s, c.grade, c.effects, key); }

std::string gradeNodeName(const GradeNode& n) {
    if (!n.label.empty()) return n.label;
    const std::string kind = n.kind == "parallel" ? "Parallel Mixer" : n.kind == "layer" ? "Layer Mixer" : n.kind == "key_mixer" ? "Key Mixer"
                           : n.kind == "splitter" ? "Splitter" : n.kind == "combiner" ? "Combiner" : n.kind == "compound" ? "Compound"
                           : n.kind == "matte"    ? "Matte"
                                                  : "Node";
    return kind + " " + std::to_string(n.key);
}

std::vector<SharedNode> sharedNodesUsed(const Sequence& s, const Clip& c) {
    std::vector<SharedNode> out;
    auto take = [&](const GradeGraph& g) {
        forEachGradeNode(g, [&](const GradeNode& n) {
            if (const SharedNode* sn = findSharedNode(s, n.shared))
                if (std::none_of(out.begin(), out.end(), [&](const SharedNode& x) { return x.id == sn->id; })) out.push_back(*sn);
        });
    };
    take(c.grade);
    for (const GradeVersion& v : c.gradeVersions) take(v.grade);
    return out;
}

std::map<Id, Id> adoptSharedNodes(Project& p, Sequence& s, const std::vector<SharedNode>& nodes) {
    std::map<Id, Id> ids;
    for (const SharedNode& n : nodes) {
        if (findSharedNode(s, n.id)) {
            ids[n.id] = n.id;
            continue;
        }
        // One of this project's (from another of its sequences) keeps its id; one from elsewhere gets fresh ids, which
        // could otherwise be anything's here.
        bool ours = false;
        for (const Sequence& q : p.sequences) ours = ours || findSharedNode(q, n.id);
        SharedNode copy = n;
        if (!ours) {
            copy.id = p.newId();
            for (Effect& e : copy.effects) e.id = p.newId();
        }
        ids[n.id] = copy.id;
        s.sharedNodes.push_back(std::move(copy));
    }
    return ids;
}

void remapSharedNodes(GradeGraph& g, const std::map<Id, Id>& ids) {
    forEachGradeNode(g, [&](GradeNode& n) {
        if (auto it = ids.find(n.shared); n.shared && it != ids.end()) n.shared = it->second;
    });
}

std::map<Id, std::string> matteMediaFiles(const Project& p, const GradeGraph& g) {
    std::map<Id, std::string> files;
    forEachGradeNode(g, [&](const GradeNode& n) {
        if (n.kind != "matte" || !n.media) return;
        if (const MediaItem* m = p.findMedia(n.media); m && !m->path.empty()) files[n.media] = m->path;
    });
    return files;
}

void adoptMatteMedia(const Project& p, GradeGraph& g, const std::map<Id, std::string>& files) {
    forEachGradeNode(g, [&](GradeNode& n) {
        if (n.kind != "matte" || !n.media) return;
        const auto file = files.find(n.media);
        const MediaItem* own = p.findMedia(n.media);
        if (file == files.end()) {
            if (!own) n.media = 0, n.enabled = false;
            return;
        }
        if (own && own->path == file->second) return;
        const auto same = std::find_if(p.media.begin(), p.media.end(), [&](const MediaItem& m) { return m.path == file->second; });
        if (same != p.media.end()) {
            n.media = same->id;
        } else {
            n.media = 0;
            n.enabled = false;
        }
    });
}

void remapSharedNodes(Clip& c, const std::map<Id, Id>& ids) {
    remapSharedNodes(c.grade, ids);
    for (GradeVersion& v : c.gradeVersions) remapSharedNodes(v.grade, ids);
}

namespace {

// How many effects outside the graph run before it (it runs where its first node's effect is, else after them all).
size_t graphSlot(const std::vector<Effect>& effects) {
    size_t n = 0;
    for (const Effect& e : effects) {
        if (e.node) return n;
        ++n;
    }
    return n;
}

// The nodes' effects together after `slot` effects outside the graph, so an edit taking or adding node effects
// leaves the graph where it ran; a graph whose nodes have no effects of their own there (all shared, or empty) is held
// there by the first corrector's settings.
void keepGraphAt(Project& p, const GradeGraph& grade, std::vector<Effect>& effects, size_t slot) {
    if (grade.empty()) return;
    std::vector<Effect> outside, inside;
    for (Effect& e : effects) (e.node ? inside : outside).push_back(std::move(e));
    slot = std::min(slot, outside.size());
    if (inside.empty() && slot < outside.size()) {
        // (the first corrector, a compound's inside too)
        int first = 0;
        forEachGradeNode(grade, [&](const GradeNode& n) {
            if (!first && n.kind == "corrector") first = n.key;
        });
        for (int key : gradeOrder(grade))
            if (const GradeNode* n = findGradeNode(grade, key); n && n->kind == "corrector") {
                first = key;
                break;
            }
        if (first) {
            Effect anchor = makeEffect(p, "grade_node");
            anchor.node = first;
            inside.push_back(std::move(anchor));
        }
    }
    effects.clear();
    effects.insert(effects.end(), std::make_move_iterator(outside.begin()), std::make_move_iterator(outside.begin() + std::ptrdiff_t(slot)));
    effects.insert(effects.end(), std::make_move_iterator(inside.begin()), std::make_move_iterator(inside.end()));
    effects.insert(effects.end(), std::make_move_iterator(outside.begin() + std::ptrdiff_t(slot)), std::make_move_iterator(outside.end()));
}

}  // namespace

void separateEffectIds(Project& p, const Sequence& s, Clip& c) { separateEffectIds(p, s, c.effects); }

void separateEffectIds(Project& p, const Sequence& s, std::vector<Effect>& effects) {
    std::set<Id> taken;
    for (const SharedNode& n : s.sharedNodes)
        for (const Effect& e : n.effects) taken.insert(e.id);
    std::set<Id> seen;
    for (Effect& e : effects)
        if (taken.count(e.id) || !seen.insert(e.id).second) {
            e.id = p.newId();
            seen.insert(e.id);
        }
}

std::vector<Effect> flattenedEffects(const Sequence& s, const Clip& c) { return flattenedEffects(s, c.grade, c.effects); }

std::vector<Effect> flattenedEffects(const Sequence& s, const GradeGraph& grade, const std::vector<Effect>& effects) {
    if (grade.empty()) return effects;
    std::vector<Effect> graph;
    // The correctors in the order they run, a compound's inside where it runs (a graph that does not hold together:
    // every node, in their order); a node inside one switched off adds nothing.
    const bool valid = validGrade(grade);
    std::function<void(const GradeGraph&, bool)> walk = [&](const GradeGraph& g, bool on) {
        std::vector<int> order = gradeOrder(g);
        if (!valid) {
            order.clear();
            for (const GradeNode& n : g.nodes) order.push_back(n.key);
        }
        for (int key : order) {
            const GradeNode* n = findGradeNode(g, key);
            if (!n) continue;
            if (n->kind == "compound") walk(n->inner, on && n->enabled);
            if (n->kind != "corrector") continue;
            // A node's window goes onto its effects without one of their own (its key input and mix cannot follow).
            const Effect* st = gradeNodeSettings(effects, key);
            const bool window = st && st->enabled && hasMask(*st, 0);
            for (const Effect* x : gradeNodeEffects(s, grade, effects, key)) {
                Effect copy = *x;
                copy.node = 0;
                copy.enabled = copy.enabled && n->enabled && on;
                if (window && !hasMask(copy, 0))
                    for (const auto& [name, prm] : st->params)
                        if (name.rfind("mask.", 0) == 0) copy.params[name] = prm;
                if (window && !hasMask(copy, 0)) copy.strings.insert(st->strings.begin(), st->strings.end());
                graph.push_back(copy);
            }
        }
    };
    walk(grade, true);
    std::vector<Effect> out;
    const size_t slot = graphSlot(effects);
    size_t seen = 0;
    for (const Effect& e : effects) {
        if (e.node) continue;
        if (seen++ == slot) out.insert(out.end(), graph.begin(), graph.end());
        out.push_back(e);
    }
    if (seen <= slot) out.insert(out.end(), graph.begin(), graph.end());
    return out;
}

int sharedNodeUsers(const Sequence& s, Id id) {
    int users = 0;
    auto shows = [&](const GradeGraph& g) {
        bool found = false;
        forEachGradeNode(g, [&](const GradeNode& n) { found = found || n.shared == id; });
        return found;
    };
    for (const auto* tracks : {&s.videoTracks, &s.audioTracks})
        for (const Track& t : *tracks)
            for (const Clip& c : t.clips) {
                bool uses = shows(c.grade);
                for (const GradeVersion& v : c.gradeVersions) uses = uses || shows(v.grade);
                users += uses;
            }
    for (const ColorGroup& g : s.colorGroups) users += shows(g.preGrade) || shows(g.postGrade);
    return users;
}

std::string compoundToJson(const Sequence& s, const GradeGraph& g, const std::vector<Effect>& effects, int key, const std::string& name,
                           const Project* p) {
    const GradeNode* found = findGradeNode(g, key);
    if (!found || found->kind != "compound") return {};
    GradeNode node = *found;
    node.shared = 0;
    std::set<int> inside;
    forEachGradeNode(node.inner, [&](const GradeNode& n) { inside.insert(n.key); });
    QJsonArray fx;
    auto add = [&](const Effect& e) { fx.append(QJsonDocument::fromJson(QByteArray::fromStdString(effectToJsonString(e))).object()); };
    for (const Effect& e : effects)
        if (e.node && inside.count(e.node)) add(e);
    // (a shared node's effects copied in: the file stands on its own)
    forEachGradeNode(node.inner, [&](GradeNode& n) {
        if (!n.shared) return;
        if (const SharedNode* sn = findSharedNode(s, n.shared))
            for (Effect e : sn->effects) {
                e.node = n.key;
                add(e);
            }
        if (const SharedNode* sn = findSharedNode(s, n.shared); sn && n.label == sn->name) n.label.clear();
        n.shared = 0;
    });
    GradeGraph one;
    one.nodes.push_back(std::move(node));
    QJsonObject o{{"montage", "compound-node"},
                  {"version", 1},
                  {"name", QString::fromStdString(name)},
                  {"graph", QJsonDocument::fromJson(QByteArray::fromStdString(gradeGraphToJsonString(one))).object()},
                  {"effects", fx}};
    if (p) {
        QJsonArray mattes;
        for (const auto& [id, file] : matteMediaFiles(*p, one)) mattes.append(QJsonObject{{"id", QString::number(id)}, {"path", QString::fromStdString(file)}});
        if (!mattes.isEmpty()) o.insert("matte_media", mattes);
    }
    return QJsonDocument(o).toJson().toStdString();
}

bool compoundFromJson(const std::string& json, SavedCompound& out, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(json), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) return fail("Not a compound node file");
    const QJsonObject o = doc.object();
    if (o.value("montage").toString() != QLatin1String("compound-node")) return fail("Not a compound node file");
    GradeGraph g;
    if (!gradeGraphFromJsonString(QJsonDocument(o.value("graph").toObject()).toJson().toStdString(), g) || g.nodes.size() != 1 ||
        g.nodes.front().kind != "compound")
        return fail("The file holds no compound node");
    SavedCompound c;
    c.name = o.value("name").toString().toStdString();
    c.node = std::move(g.nodes.front());
    GradeGraph check;
    check.nodes.push_back(c.node);
    check.links = {{0, c.node.key, 0, false}, {c.node.key, 0, 0, false}};
    std::string why;
    if (!validGrade(check, &why)) return fail("The compound node does not hold together: " + why);
    std::set<int> inside;
    forEachGradeNode(c.node.inner, [&](const GradeNode& n) { inside.insert(n.key); });
    for (const auto& v : o.value("effects").toArray()) {
        Effect e;
        if (!effectFromJsonString(QJsonDocument(v.toObject()).toJson().toStdString(), e) || e.type.empty() || !inside.count(e.node)) continue;
        c.effects.push_back(std::move(e));
    }
    for (const auto& v : o.value("matte_media").toArray()) {
        const QJsonObject m = v.toObject();
        if (const Id id = m.value("id").toString().toULongLong(); id && m.value("path").isString())
            c.matteMedia[id] = m.value("path").toString().toStdString();
    }
    out = std::move(c);
    return true;
}

namespace edit {

namespace {

// Whose grade an edit is on: a picture clip's, or a colour group's pre-clip grade (by the group's id) or post-clip
// grade (by its post id).
struct Owner {
    GradeGraph& grade;
    std::vector<Effect>& effects;
};

std::optional<Owner> ownerOf(Sequence& s, Id id) {
    if (!id) return std::nullopt;
    for (Track& t : s.videoTracks)
        for (Clip& c : t.clips)
            if (c.id == id) return Owner{c.grade, c.effects};
    for (ColorGroup& g : s.colorGroups) {
        if (g.id == id) return Owner{g.preGrade, g.pre};
        if (g.postId == id) return Owner{g.postGrade, g.post};
    }
    return std::nullopt;
}

// The graph (`scope`: a compound's inside) changed by `change`, kept only when the whole still holds together.
Result changeGraph(Owner& c, int scope, const std::function<Result(GradeGraph&)>& change) {
    GradeGraph whole = c.grade;
    GradeGraph* g = gradeScope(whole, scope);
    if (!g) return Result::fail("No such compound node");
    if (Result r = change(*g); !r.ok) return r;
    if (whole.nodes.empty()) {
        c.grade = {};  // (no nodes left: a stack again)
        return {};
    }
    std::string why;
    if (!validGrade(whole, &why)) return Result::fail(why);
    c.grade = std::move(whole);
    return {};
}
Result changeGraph(Owner& c, const std::function<Result(GradeGraph&)>& change) { return changeGraph(c, 0, change); }

// A mixer's inputs numbered 0, 1, 2... in their order (a layer mixer's blend modes one for each after the first);
// how many it has.
size_t compactInputs(GradeGraph& g, int mixer) {
    std::vector<GradeLink*> ins;
    for (GradeLink& x : g.links)
        if (x.to == mixer) ins.push_back(&x);
    std::sort(ins.begin(), ins.end(), [](const GradeLink* a, const GradeLink* b) { return a->input < b->input; });
    for (size_t i = 0; i < ins.size(); ++i) ins[i]->input = int(i);
    if (GradeNode* m = findGradeNode(g, mixer); m && m->kind == "layer") m->blend.resize(ins.empty() ? 0 : ins.size() - 1, "normal");
    return ins.size();
}

// Whether a node's inputs are numbered as they come (mixers and key mixers), rather than fixed.
bool numberedInputs(const GradeNode& n) { return isGradeMixer(n) || n.kind == "key_mixer"; }

// Where a new node goes on screen: right of `anchor` (lower when beside it).
void placeNear(GradeGraph& g, GradeNode& n, int anchor, bool below) {
    const GradeNode* a = findGradeNode(g, anchor);
    n.x = a ? a->x + (below ? 0 : 160) : 160.0 * double(g.nodes.size());
    n.y = a ? a->y + (below ? 110 : 0) : 0;
}

// The node a new one goes after, and the graph it is in: `anchor` (refused when it gives no single picture), else the
// last before `scope`'s output.
Result anchorFor(const GradeGraph& whole, int& anchor, int& scope) {
    if (anchor) {
        scope = gradeScopeOf(whole, anchor);
        if (scope < 0) return Result::fail("No such node");
    }
    const GradeGraph* g = gradeScope(whole, scope);
    if (!g) return Result::fail("No such compound node");
    if (!anchor) {
        const GradeLink* last = gradeLinkInto(*g, 0, 0);
        anchor = last ? last->from : 0;
        if (last && last->output) return Result::fail("Pick the node to add after");
    }
    const GradeNode* at = anchor ? findGradeNode(*g, anchor) : nullptr;
    if (at && at->kind == "key_mixer") return Result::fail("A key mixer gives a key: add the node after a corrector or mixer");
    if (at && at->kind == "matte") return Result::fail("A matte gives a key: add the node after a corrector or mixer");
    if (at && at->kind == "splitter") return Result::fail("A splitter gives three pictures: add the node after one of the nodes it feeds");
    return {};
}

// Every key in the graph.
std::set<int> allKeys(const GradeGraph& g) {
    std::set<int> keys;
    forEachGradeNode(g, [&](const GradeNode& n) { keys.insert(n.key); });
    return keys;
}

}  // namespace

Result convertToNodes(Sequence& s, Id clip) {
    auto found = ownerOf(s, clip);
    if (!found) return Result::fail("Nodes are for picture clips");
    Owner* c = &*found;
    if (!c->grade.empty()) return Result::fail("The grade is in nodes already");
    GradeGraph g;
    int key = 0;
    // The colour effects and whatever runs between them (a blur between two corrections): each a node, so the graph,
    // running where the first one was, renders the same.
    auto colour = [](const Effect& e) { return isGradeEffect(e) && e.type != "grade_node"; };
    const auto first = std::find_if(c->effects.begin(), c->effects.end(), colour);
    const auto last = std::find_if(c->effects.rbegin(), c->effects.rend(), colour).base();
    for (auto it = first; it < last; ++it) {
        Effect& e = *it;
        if (e.type == "grade_node" || runsBeforeGrade(e.type)) continue;
        e.node = ++key;
        GradeNode n;
        n.key = key;
        n.x = 160.0 * (key - 1);
        g.nodes.push_back(n);
    }
    if (g.nodes.empty()) {
        GradeNode n;
        n.key = 1;
        g.nodes.push_back(n);
    }
    for (size_t i = 0; i <= g.nodes.size(); ++i)
        g.links.push_back({i ? g.nodes[i - 1].key : 0, i < g.nodes.size() ? g.nodes[i].key : 0, 0, false});
    c->grade = std::move(g);
    return {};
}

Result addGradeNode(Project& p, Sequence& s, Id clip, NodeHow how, int anchor, int* created, int scope) {
    auto found = ownerOf(s, clip);
    if (!found) return Result::fail("Nodes are for picture clips");
    Owner* c = &*found;
    if (c->grade.empty() && !scope)
        if (Result r = convertToNodes(s, clip); !r.ok) return r;
    if (Result r = anchorFor(c->grade, anchor, scope); !r.ok) return r;
    if (const GradeNode* at = findGradeNode(c->grade, anchor);
        at && how == NodeHow::Outside && (at->kind == "combiner" || at->kind == "splitter"))
        return Result::fail("A combiner gives no key: choose a corrector or mixer for the outside of");
    const size_t slot = graphSlot(c->effects);
    int key = nextGradeNodeKey(c->grade);
    const int made = key;
    Result r = changeGraph(*c, scope, [&](GradeGraph& g) -> Result {
        GradeNode n;
        n.key = key;
        if (how == NodeHow::Serial || how == NodeHow::Outside) {
            placeNear(g, n, anchor, false);
            // What the anchor's picture fed now comes from the new node, which the anchor feeds.
            for (GradeLink& l : g.links)
                if (l.from == anchor && !l.key) l.from = key, l.output = 0;
            g.links.push_back({anchor, key, 0, false});
            if (how == NodeHow::Outside) {
                if (!anchor) return Result::fail("The outside is of a node: choose one");
                g.links.push_back({anchor, key, 1, true});
            }
            g.nodes.push_back(n);
            return {};
        }
        // Beside the anchor: from what feeds it, into a mixer after it (the one it feeds already, when of this kind).
        if (!anchor) return Result::fail("A node goes beside another: choose one");
        const std::string kind = how == NodeHow::Parallel ? "parallel" : "layer";
        const GradeLink* in = gradeLinkInto(g, anchor, 0);
        const int source = in && !in->key ? in->from : 0;
        const int sourceOutput = in && !in->key ? in->output : 0;
        placeNear(g, n, anchor, true);
        GradeNode* mixer = nullptr;
        for (const GradeLink& l : g.links)
            if (l.from == anchor && !l.key)
                if (GradeNode* m = findGradeNode(g, l.to); m && m->kind == kind) mixer = m;
        if (!mixer) {
            GradeNode m;
            m.key = key + 1;
            m.kind = kind;
            m.x = (findGradeNode(g, anchor) ? findGradeNode(g, anchor)->x : 0) + 160;
            m.y = findGradeNode(g, anchor) ? findGradeNode(g, anchor)->y + 55 : 55;
            for (GradeLink& l : g.links)
                if (l.from == anchor && !l.key) l.from = m.key, l.output = 0;
            g.links.push_back({anchor, m.key, 0, false});
            g.nodes.push_back(m);
            mixer = &g.nodes.back();
        }
        int input = 0;
        for (const GradeLink& l : g.links)
            if (l.to == mixer->key) input = std::max(input, l.input + 1);
        const int mixerKey = mixer->key;
        if (kind == "layer") {
            mixer->blend.resize(size_t(std::max(0, input)), "normal");  // (one for each input after the first)
        }
        g.links.push_back({source, n.key, 0, false, sourceOutput});
        g.links.push_back({n.key, mixerKey, input, false});
        // (the new node sits below the ones already beside the anchor)
        for (const GradeNode& o : g.nodes)
            if (o.key != anchor && o.x == n.x && o.y >= n.y) n.y = o.y + 110;
        g.nodes.push_back(n);
        return {};
    });
    if (!r.ok) return r;
    if (how == NodeHow::Outside) {
        // The node's key: the anchor's, inverted.
        Effect settings = makeEffect(p, "grade_node");
        settings.node = made;
        settings.params["key_invert"] = Param(1.0);
        c->effects.push_back(settings);
    }
    keepGraphAt(p, c->grade, c->effects, slot);
    if (created) *created = made;
    return {};
}

Result addSplitterCombiner(Project& p, Sequence& s, Id clip, const std::string& channels, int anchor, int* created, int scope) {
    if (channels != "rgb" && channels != "ycbcr") return Result::fail("A splitter works in \"rgb\" or \"ycbcr\"");
    auto found = ownerOf(s, clip);
    if (!found) return Result::fail("Nodes are for picture clips");
    Owner* c = &*found;
    if (c->grade.empty() && !scope)
        if (Result r = convertToNodes(s, clip); !r.ok) return r;
    if (Result r = anchorFor(c->grade, anchor, scope); !r.ok) return r;
    const size_t slot = graphSlot(c->effects);
    const int first = nextGradeNodeKey(c->grade);
    Result r = changeGraph(*c, scope, [&](GradeGraph& g) -> Result {
        const GradeNode* a = findGradeNode(g, anchor);
        const double x = a ? a->x : 160.0 * double(g.nodes.size()) - 160, y = a ? a->y : 0;
        GradeNode split, join;
        split.key = first;
        split.kind = "splitter";
        split.mode = channels;
        split.x = x + 160, split.y = y;
        join.key = first + 4;
        join.kind = "combiner";
        join.mode = channels;
        join.x = x + 480, join.y = y;
        for (GradeLink& l : g.links)
            if (l.from == anchor && !l.key) l.from = join.key, l.output = 0;
        g.links.push_back({anchor, split.key, 0, false});
        static const char* rgb[] = {"Red", "Green", "Blue"};
        static const char* ycc[] = {"Luma", "Blue Difference", "Red Difference"};
        for (int i = 0; i < 3; ++i) {
            GradeNode n;
            n.key = first + 1 + i;
            n.label = channels == "rgb" ? rgb[i] : ycc[i];
            n.x = x + 320, n.y = y + (i - 1) * 110.0;
            g.links.push_back({split.key, n.key, 0, false, i});
            g.links.push_back({n.key, join.key, i, false});
            g.nodes.push_back(n);
        }
        g.nodes.push_back(split);
        g.nodes.push_back(join);
        return {};
    });
    if (!r.ok) return r;
    keepGraphAt(p, c->grade, c->effects, slot);
    if (created) *created = first;
    return {};
}

Result makeCompound(Sequence& s, Id clip, const std::vector<int>& keys, int* created) {
    auto found = ownerOf(s, clip);
    if (!found || found->grade.empty()) return Result::fail("There are no nodes");
    Owner* c = &*found;
    if (keys.empty()) return Result::fail("Pick the nodes to keep as one");
    const std::set<int> chosen(keys.begin(), keys.end());
    const int scope = gradeScopeOf(c->grade, keys.front());
    for (int k : chosen)
        if (gradeScopeOf(c->grade, k) != scope || scope < 0) return Result::fail("The nodes of a compound come from one graph");
    const int key = nextGradeNodeKey(c->grade);
    Result r = changeGraph(*c, scope, [&](GradeGraph& g) -> Result {
        // The picture coming in (one place) and the node it leaves from (one).
        std::optional<std::pair<int, int>> in, out;
        GradeNode compound;
        compound.key = key;
        compound.kind = "compound";
        std::vector<GradeLink> outer, outgoing;
        for (const GradeLink& l : g.links) {
            const bool from = chosen.count(l.from) > 0, to = chosen.count(l.to) > 0;
            if (from && to) {
                compound.inner.links.push_back(l);
            } else if (to) {
                if (l.key) return Result::fail("A key cannot come into a compound node: take the key link away first");
                if (in && *in != std::pair(l.from, l.output)) return Result::fail("A compound node takes one picture in: these nodes take several");
                in = std::pair(l.from, l.output);
                GradeLink inside = l;
                inside.from = 0, inside.output = 0;
                compound.inner.links.push_back(inside);
            } else if (from) {
                if (l.key) return Result::fail("A key cannot leave a compound node: take the key link away first");
                if (out && *out != std::pair(l.from, l.output)) return Result::fail("A compound node gives one picture: these nodes give several");
                out = std::pair(l.from, l.output);
                outgoing.push_back(l);
            } else {
                outer.push_back(l);
            }
        }
        if (!out) return Result::fail("These nodes feed nothing outside them");
        // (an input left unconnected took the graph's picture; inside, it would take the compound's)
        if (in && in->first)
            for (const GradeNode& n : g.nodes) {
                if (!chosen.count(n.key)) continue;
                const int inputs = n.kind == "corrector" || n.kind == "splitter" || n.kind == "compound" ? 1 : n.kind == "combiner" ? 3 : 0;
                for (int i = 0; i < inputs; ++i)
                    if (!gradeLinkInto(g, n.key, i)) return Result::fail("A node there takes the picture as it comes: link its input first");
            }
        double sx = 0, sy = 0;
        std::vector<GradeNode> rest;
        for (GradeNode& n : g.nodes) {
            if (chosen.count(n.key)) {
                sx += n.x, sy += n.y;
                compound.inner.nodes.push_back(std::move(n));
            } else {
                rest.push_back(std::move(n));
            }
        }
        if (compound.inner.nodes.size() != chosen.size()) return Result::fail("No such node");
        compound.x = std::round(sx / double(chosen.size()));
        compound.y = std::round(sy / double(chosen.size()));
        compound.inner.links.push_back({out->first, 0, 0, false, out->second});
        outer.push_back({in ? in->first : 0, key, 0, false, in ? in->second : 0});
        for (GradeLink l : outgoing) {
            l.from = key, l.output = 0;
            outer.push_back(l);
        }
        rest.push_back(std::move(compound));
        g.nodes = std::move(rest);
        g.links = std::move(outer);
        return {};
    });
    if (r.ok && created) *created = key;
    return r;
}

Result expandCompound(Sequence& s, Id clip, int key) {
    auto found = ownerOf(s, clip);
    if (!found) return Result::fail("No such clip");
    Owner* c = &*found;
    const GradeNode* n = findGradeNode(c->grade, key);
    if (!n || n->kind != "compound") return Result::fail("That is not a compound node");
    const int scope = gradeScopeOf(c->grade, key);
    return changeGraph(*c, scope, [&](GradeGraph& g) -> Result {
        GradeNode compound;
        for (auto it = g.nodes.begin(); it != g.nodes.end(); ++it)
            if (it->key == key) {
                compound = std::move(*it);
                g.nodes.erase(it);
                break;
            }
        const GradeLink* in = gradeLinkInto(g, key, 0);
        const int src = in ? in->from : 0, srcOut = in ? in->output : 0;
        const GradeLink* last = gradeLinkInto(compound.inner, 0, 0);
        int outFrom = last ? last->from : 0, outOut = last ? last->output : 0;
        if (!outFrom) outFrom = src, outOut = srcOut;  // (an empty compound passes its picture on)
        const GradeNode* outNode = last && last->from ? findGradeNode(compound.inner, last->from) : nullptr;
        const bool outKey = outNode && outNode->kind != "splitter" && outNode->kind != "combiner";
        // Its inside where it was (its nodes' places moved to its own).
        double minX = 0, minY = 0;
        for (size_t i = 0; i < compound.inner.nodes.size(); ++i) {
            minX = i ? std::min(minX, compound.inner.nodes[i].x) : compound.inner.nodes[i].x;
            minY = i ? std::min(minY, compound.inner.nodes[i].y) : compound.inner.nodes[i].y;
        }
        std::vector<GradeLink> links;
        for (const GradeLink& l : g.links) {
            if (l.to == key) continue;  // (its input)
            if (l.from != key) {
                links.push_back(l);
                continue;
            }
            GradeLink moved = l;
            if (l.key) {
                if (!outKey) continue;  // (its key was the last node's)
                moved.from = outFrom;
            } else {
                moved.from = outFrom, moved.output = outOut;
            }
            links.push_back(moved);
        }
        for (GradeLink l : compound.inner.links) {
            if (!l.to && l.input == 0) continue;  // (its output: what fed it feeds what the compound fed)
            if (!l.from) l.from = src, l.output = srcOut;
            links.push_back(l);
        }
        for (GradeNode& m : compound.inner.nodes) {
            m.x = std::round(m.x - minX + compound.x);
            m.y = std::round(m.y - minY + compound.y);
            g.nodes.push_back(std::move(m));
        }
        g.links = std::move(links);
        return {};
    });
}

Result insertCompound(Project& p, Sequence& s, Id clip, const SavedCompound& compound, int anchor, int* created, int scope) {
    if (compound.node.kind != "compound") return Result::fail("Not a compound node");
    auto found = ownerOf(s, clip);
    if (!found) return Result::fail("Nodes are for picture clips");
    Owner* c = &*found;
    if (c->grade.empty() && !scope)
        if (Result r = convertToNodes(s, clip); !r.ok) return r;
    if (Result r = anchorFor(c->grade, anchor, scope); !r.ok) return r;
    // Fresh keys for it and everything inside it.
    std::map<int, int> keys;
    int next = nextGradeNodeKey(c->grade);
    GradeNode node = compound.node;
    keys[node.key] = next++;
    forEachGradeNode(node.inner, [&](const GradeNode& n) {
        if (!keys.count(n.key)) keys[n.key] = next++;
    });
    auto renumber = [&](GradeGraph& g) {
        std::function<void(GradeGraph&)> walk = [&](GradeGraph& in) {
            for (GradeNode& n : in.nodes) {
                n.key = keys[n.key];
                n.shared = 0;
                walk(n.inner);
            }
            for (GradeLink& l : in.links) {
                if (l.from) l.from = keys.count(l.from) ? keys[l.from] : -1;
                if (l.to) l.to = keys.count(l.to) ? keys[l.to] : -1;
            }
        };
        walk(g);
    };
    node.key = keys[node.key];
    renumber(node.inner);
    adoptMatteMedia(p, node.inner, compound.matteMedia);
    {
        GradeGraph check;
        check.nodes.push_back(node);
        check.links.push_back({0, node.key, 0, false});
        check.links.push_back({node.key, 0, 0, false});
        std::string why;
        if (!validGrade(check, &why)) return Result::fail("The compound node does not hold together: " + why);
    }
    const size_t slot = graphSlot(c->effects);
    const int made = node.key;
    Result r = changeGraph(*c, scope, [&](GradeGraph& g) -> Result {
        placeNear(g, node, anchor, false);
        for (GradeLink& l : g.links)
            if (l.from == anchor && !l.key) l.from = made, l.output = 0;
        g.links.push_back({anchor, made, 0, false});
        g.nodes.push_back(node);
        return {};
    });
    if (!r.ok) return r;
    for (const Effect& e : compound.effects) {
        if (!keys.count(e.node)) continue;
        Effect copy = e;
        copy.id = p.newId();
        copy.node = keys[e.node];
        c->effects.push_back(std::move(copy));
    }
    keepGraphAt(p, c->grade, c->effects, slot);
    if (created) *created = made;
    return {};
}

Result addMatteNode(Project& p, Sequence& s, Id clip, int to, Id media, const std::string& channel, double offset, int* created) {
    auto found = ownerOf(s, clip);
    if (!found || found->grade.empty()) return Result::fail("There are no nodes");
    Owner* c = &*found;
    const MediaItem* m = p.findMedia(media);
    if (!m) return Result::fail("Choose the matte's media in the bin");
    if (m->kind == MediaKind::Sequence || (!m->hasVideo && m->kind != MediaKind::Image)) return Result::fail("A matte is a picture file or a clip with a picture");
    if (!channel.empty() && channel != "luma" && channel != "alpha") return Result::fail("A matte's key is its \"luma\" or its \"alpha\"");
    if (!std::isfinite(offset) || std::fabs(offset) > 1e9) return Result::fail("No such offset");
    const GradeNode* target = findGradeNode(c->grade, to);
    if (!target || target->kind != "corrector") return Result::fail("A matte's key goes into a corrector");
    const int scope = gradeScopeOf(c->grade, to);
    const int key = nextGradeNodeKey(c->grade);
    Result r = changeGraph(*c, scope, [&](GradeGraph& g) -> Result {
        GradeNode n;
        n.key = key;
        n.kind = "matte";
        n.media = media;
        n.channel = channel.empty() ? "luma" : channel;
        n.offset = offset;
        n.label = m->name.empty() ? std::string() : m->name;
        const GradeNode* t = findGradeNode(g, to);
        n.x = t->x - 80, n.y = t->y + 110;
        std::erase_if(g.links, [&](const GradeLink& l) { return l.to == to && l.input == 1; });
        g.links.push_back({key, to, 1, true});
        g.nodes.push_back(n);
        return {};
    });
    if (r.ok && created) *created = key;
    return r;
}

Result setGradeAlpha(Sequence& s, Id clip, int from) {
    auto found = ownerOf(s, clip);
    if (!found || found->grade.empty()) return Result::fail("There are no nodes");
    Owner* c = &*found;
    const GradeLink* now = gradeLinkInto(c->grade, 0, 1);
    if ((!from && !now) || (now && now->from == from)) return Result::fail("");
    if (from && gradeScopeOf(c->grade, from) != 0) return Result::fail("The clip's alpha comes from a node of its own graph, not one inside a compound");
    return changeGraph(*c, [&](GradeGraph& g) -> Result {
        std::erase_if(g.links, [](const GradeLink& l) { return l.to == 0 && l.input == 1; });
        if (from) g.links.push_back({from, 0, 1, true});
        return {};
    });
}

Result setGradeNodeSpace(Project& p, Sequence& s, Id clip, int key, const std::string& space) {
    auto found = ownerOf(s, clip);
    if (!found) return Result::fail("No such clip");
    Owner* c = &*found;
    const GradeNode* n = findGradeNode(c->grade, key);
    if (!n || n->kind != "corrector") return Result::fail("A colour space is a corrector node's");
    const std::string label = space.empty() ? "Working space" : space;
    if (label != "Working space") {
        const auto& spaces = colorSpaces();
        if (std::none_of(spaces.begin(), spaces.end(), [&](const ColorSpace& cs) { return cs.label == label; }))
            return Result::fail("Unknown colour space \"" + label + "\"");
    }
    Effect* settings = nullptr;
    for (Effect& e : c->effects)
        if (e.node == key && e.type == "grade_node") settings = &e;
    if (settings && settings->s("space") == label) return Result::fail("");
    if (!settings && label == "Working space") return Result::fail("");
    const size_t slot = graphSlot(c->effects);
    if (!settings) {
        Effect e = makeEffect(p, "grade_node");
        e.node = key;
        c->effects.push_back(std::move(e));
        settings = &c->effects.back();
    }
    settings->strings["space"] = label;
    keepGraphAt(p, c->grade, c->effects, slot);
    return {};
}

Result addKeyMixer(Sequence& s, Id clip, const std::vector<int>& keys, int to, int* created) {
    auto found = ownerOf(s, clip);
    if (!found || found->grade.empty()) return Result::fail("The clip has no nodes");
    Owner* c = &*found;
    if (keys.empty()) return Result::fail("Choose the nodes whose keys are joined");
    const int scope = gradeScopeOf(c->grade, to);
    for (int k : keys)
        if (gradeScopeOf(c->grade, k) != scope) return Result::fail("Keys are joined within one graph");
    const int key = nextGradeNodeKey(c->grade);
    Result r = changeGraph(*c, std::max(0, scope), [&](GradeGraph& g) -> Result {
        GradeNode m;
        m.key = key;
        m.kind = "key_mixer";
        const GradeNode* target = findGradeNode(g, to);
        if (!target || target->kind != "corrector") return Result::fail("A key mixer's key goes into a corrector");
        m.x = target->x - 80;
        m.y = target->y - 110;
        for (size_t i = 0; i < keys.size(); ++i) g.links.push_back({keys[i], key, int(i), true});
        std::erase_if(g.links, [&](const GradeLink& l) { return l.to == to && l.input == 1; });
        g.links.push_back({key, to, 1, true});
        g.nodes.push_back(m);
        return {};
    });
    if (r.ok && created) *created = key;
    return r;
}

Result removeGradeNode(Project& p, Sequence& s, Id clip, int key) {
    auto found = ownerOf(s, clip);
    if (!found) return Result::fail("No such clip");
    Owner* c = &*found;
    const int scope = gradeScopeOf(c->grade, key);
    if (scope < 0) return Result::fail("No such node");
    const size_t slot = graphSlot(c->effects);
    Result r = changeGraph(*c, scope, [&](GradeGraph& g) -> Result {
        // Takes a node out: what its picture fed takes what fed its picture (a mixer's or combiner's first input)
        // instead, a mixer it fed loses that input, and its keys go.
        std::function<void(int)> remove = [&](int k) {
            const GradeLink* in = gradeLinkInto(g, k, 0);
            const int source = in && !in->key ? in->from : 0;
            const int sourceOutput = in && !in->key ? in->output : 0;
            std::vector<std::pair<int, int>> mixers;  // the mixers it fed, and which input
            for (GradeLink& l : g.links)
                if (l.from == k) {
                    if (const GradeNode* m = findGradeNode(g, l.to); m && numberedInputs(*m)) mixers.push_back({m->key, l.input});
                    else if (!l.key) l.from = source, l.output = sourceOutput;
                }
            std::erase_if(g.links, [&](const GradeLink& l) {
                return l.to == k || l.from == k;  // (its own inputs, its keys and its pictures into mixers)
            });
            std::erase_if(g.nodes, [&](const GradeNode& x) { return x.key == k; });
            for (const auto& [m, input] : mixers) {
                GradeNode* mn = findGradeNode(g, m);
                if (!mn) continue;
                // Each remaining input keeps its blend mode (the first input has none).
                if (mn->kind == "layer" && !mn->blend.empty()) mn->blend.erase(mn->blend.begin() + std::clamp<std::ptrdiff_t>(input - 1, 0, std::ptrdiff_t(mn->blend.size()) - 1));
                const size_t left = compactInputs(g, m);
                if (mn->kind == "key_mixer" ? left == 0 : left <= 1) remove(m);  // (a mixer of one picture passes it on; a key mixer of none goes)
            }
        };
        remove(key);
        return {};
    });
    if (!r.ok) return r;
    const std::set<int> left = allKeys(c->grade);
    std::erase_if(c->effects, [&](const Effect& e) { return e.node && !left.count(e.node); });
    keepGraphAt(p, c->grade, c->effects, slot);
    return {};
}

Result connectGradeNodes(Sequence& s, Id clip, const GradeLink& link, int scope) {
    auto found = ownerOf(s, clip);
    if (!found || found->grade.empty()) return Result::fail("The clip has no nodes");
    Owner* c = &*found;
    if (link.to) scope = gradeScopeOf(c->grade, link.to);
    if (link.from) {
        const int from = gradeScopeOf(c->grade, link.from);
        if (link.to && from != scope) return Result::fail("A link stays inside one graph: open the compound node to link inside it");
        scope = from;
    }
    if (scope < 0) return Result::fail("No such node");
    const GradeGraph* sg = gradeScope(c->grade, scope);
    if (!sg) return Result::fail("No such compound node");
    if (const GradeLink* l = gradeLinkInto(*sg, link.to, link.input); l && *l == link) return Result::fail("");
    if (const GradeNode* m = findGradeNode(c->grade, link.to); m && numberedInputs(*m)) {
        int inputs = 0;
        for (const GradeLink& l : sg->links) inputs += l.to == link.to;
        if (link.input > inputs) return Result::fail("A mixer's inputs are numbered from 0: the next one is " + std::to_string(inputs));
    }
    return changeGraph(*c, scope, [&](GradeGraph& g) -> Result {
        std::erase_if(g.links, [&](const GradeLink& l) { return l.to == link.to && l.input == link.input; });
        g.links.push_back(link);
        if (GradeNode* m = findGradeNode(g, link.to); m && m->kind == "layer")
            if (m->blend.size() < size_t(std::max(0, link.input))) m->blend.resize(size_t(link.input), "normal");
        return {};
    });
}

Result disconnectGradeNodes(Sequence& s, Id clip, int to, int input, int scope) {
    auto found = ownerOf(s, clip);
    if (!found || found->grade.empty()) return Result::fail("The clip has no nodes");
    Owner* c = &*found;
    if (!to && input == 0) return Result::fail("The graph's output needs a link");
    if (to) scope = gradeScopeOf(c->grade, to);
    if (scope < 0) return Result::fail("No such node");
    const GradeGraph* sg = gradeScope(c->grade, scope);
    if (!sg || !gradeLinkInto(*sg, to, input)) return Result::fail("");
    return changeGraph(*c, scope, [&](GradeGraph& g) -> Result {
        std::erase_if(g.links, [&](const GradeLink& l) { return l.to == to && l.input == input; });
        if (GradeNode* m = findGradeNode(g, to); m && numberedInputs(*m)) {
            if (m->kind == "layer" && input >= 1 && size_t(input - 1) < m->blend.size()) m->blend.erase(m->blend.begin() + (input - 1));
            else if (m->kind == "layer" && input == 0 && !m->blend.empty()) m->blend.erase(m->blend.begin());
            compactInputs(g, to);
        }
        return {};
    });
}

Result setGradeNode(Sequence& s, Id clip, const GradeNode& node) {
    auto found = ownerOf(s, clip);
    if (!found) return Result::fail("No such clip");
    Owner* c = &*found;
    GradeNode* n = findGradeNode(c->grade, node.key);
    if (!n) return Result::fail("No such node");
    GradeNode changed = *n;
    changed.label = node.label;
    changed.enabled = node.enabled;
    changed.x = node.x;
    changed.y = node.y;
    if (n->kind == "layer") {
        for (const std::string& b : node.blend)
            if (std::find(blendModes().begin(), blendModes().end(), b) == blendModes().end()) return Result::fail("Unknown blend mode \"" + b + "\"");
        changed.blend = node.blend;
        changed.blend.resize(n->blend.size(), "normal");  // (one for each input after the first)
    }
    if (n->kind == "splitter" || n->kind == "combiner") {
        if (!node.mode.empty() && node.mode != "rgb" && node.mode != "ycbcr") return Result::fail("A splitter or combiner works in \"rgb\" or \"ycbcr\"");
        changed.mode = node.mode;
    }
    if (n->kind == "matte") {
        if (!node.channel.empty() && node.channel != "luma" && node.channel != "alpha") return Result::fail("A matte's key is its \"luma\" or its \"alpha\"");
        if (!std::isfinite(node.offset) || std::fabs(node.offset) > 1e9) return Result::fail("No such offset");
        changed.media = node.media;
        changed.channel = node.channel;
        changed.offset = node.offset;
    }
    if (changed == *n) return Result::fail("");
    *n = changed;
    return {};
}

Result moveEffectToNode(Project& p, Sequence& s, Id clip, Id effect, int key) {
    auto found = ownerOf(s, clip);
    if (!found) return Result::fail("No such clip");
    Owner* c = &*found;
    const size_t slot = graphSlot(c->effects);
    if (key) {
        const GradeNode* n = findGradeNode(c->grade, key);
        if (!n || n->kind != "corrector") return Result::fail("Effects go into a corrector node");
        if (n->shared) return Result::fail("That node is shared: add to the shared node instead");
    }
    for (Effect& e : c->effects)
        if (e.id == effect) {
            if (e.type == "grade_node") return Result::fail("That is a node's own settings");
            if (key && runsBeforeGrade(e.type)) return Result::fail("That effect works on the picture as it comes, before the grade: it stays outside the nodes");
            if (e.node == key) return Result::fail("");
            const bool out = e.node && !key;
            e.node = key;
            if (out) {
                // Outside the graph, after it.
                Effect moved = std::move(e);
                std::erase_if(c->effects, [&](const Effect& x) { return x.id == effect; });
                auto last = std::find_if(c->effects.rbegin(), c->effects.rend(), [](const Effect& x) { return x.node != 0; });
                c->effects.insert(last.base(), std::move(moved));
            }
            keepGraphAt(p, c->grade, c->effects, slot);
            return {};
        }
    return Result::fail("No such effect");
}

Result flattenGrade(Project& p, Sequence& s, Id clip) {
    auto found = ownerOf(s, clip);
    if (!found) return Result::fail("No such clip");
    Owner* c = &*found;
    if (c->grade.empty()) return Result::fail("");
    // (where the graph ran; a node switched off adds nothing)
    c->effects = flattenedEffects(s, c->grade, c->effects);
    c->grade = {};
    separateEffectIds(p, s, c->effects);
    return {};
}

Result shareGradeNode(Project& p, Sequence& s, Id clip, int key, const std::string& name, Id* created) {
    auto found = ownerOf(s, clip);
    if (!found) return Result::fail("No such clip");
    Owner* c = &*found;
    GradeNode* n = findGradeNode(c->grade, key);
    if (!n || n->kind != "corrector") return Result::fail("Only a corrector node can be shared");
    if (n->shared) return Result::fail("That node is shared already");
    const size_t slot = graphSlot(c->effects);
    SharedNode sn;
    sn.id = p.newId();
    sn.name = name.empty() ? "Shared Node " + std::to_string(s.sharedNodes.size() + 1) : name;
    std::vector<Effect> rest;
    // (an old project's that ran ahead of the graph wherever they were stay on the clip, off if the node was)
    const bool live = liveGradeNode(c->grade, key);
    for (Effect& e : c->effects) {
        if (e.node == key && alwaysRanBeforeGrade(e.type)) e.node = 0, e.enabled = e.enabled && live;
        if (e.node == key && e.type != "grade_node") {
            Effect moved = e;
            moved.node = 0;
            moved.id = p.newId();
            sn.effects.push_back(std::move(moved));
        } else {
            rest.push_back(std::move(e));
        }
    }
    c->effects = std::move(rest);
    n->shared = sn.id;
    if (n->label.empty()) n->label = sn.name;
    if (created) *created = sn.id;
    s.sharedNodes.push_back(std::move(sn));
    keepGraphAt(p, c->grade, c->effects, slot);
    return {};
}

Result useSharedNode(Project& p, Sequence& s, Id clip, Id shared, int* created) {
    const SharedNode* sn = findSharedNode(s, shared);
    if (!sn) return Result::fail("No such shared node");
    const std::string name = sn->name;
    int key = 0;
    if (Result r = addGradeNode(p, s, clip, NodeHow::Serial, 0, &key); !r.ok) return r;
    auto found = ownerOf(s, clip);
    GradeNode* n = findGradeNode(found->grade, key);
    n->shared = shared;
    n->label = name;
    if (created) *created = key;
    return {};
}

Result unshareGradeNode(Project& p, Sequence& s, Id clip, int key) {
    auto found = ownerOf(s, clip);
    if (!found) return Result::fail("No such clip");
    Owner* c = &*found;
    GradeNode* n = findGradeNode(c->grade, key);
    if (!n || !n->shared) return Result::fail("That node is not shared");
    const size_t slot = graphSlot(c->effects);
    if (const SharedNode* sn = findSharedNode(s, n->shared)) {
        if (n->label == sn->name) n->label.clear();
        for (const Effect& e : sn->effects) {
            Effect copy = e;
            copy.id = p.newId();
            copy.node = key;
            c->effects.push_back(std::move(copy));
        }
    }
    n->shared = 0;
    keepGraphAt(p, c->grade, c->effects, slot);
    return {};
}

Result renameSharedNode(Sequence& s, Id shared, const std::string& name) {
    for (SharedNode& n : s.sharedNodes)
        if (n.id == shared) {
            if (name.empty()) return Result::fail("Give the shared node a name");
            if (n.name == name) return Result::fail("");
            // (nodes showing it under its old name take the new one)
            auto relabel = [&](GradeNode& g) {
                if (g.shared == shared && g.label == n.name) g.label = name;
            };
            for (Track& t : s.videoTracks)
                for (Clip& c : t.clips) forEachGradeNode(c.grade, relabel);
            for (ColorGroup& g : s.colorGroups) {
                forEachGradeNode(g.preGrade, relabel);
                forEachGradeNode(g.postGrade, relabel);
            }
            n.name = name;
            return {};
        }
    return Result::fail("No such shared node");
}

Result removeSharedNode(Sequence& s, Id shared) {
    if (!findSharedNode(s, shared)) return Result::fail("No such shared node");
    if (const int users = sharedNodeUsers(s, shared))
        return Result::fail(std::to_string(users) + (users == 1 ? " clip uses" : " clips use") + " that shared node: unshare it there first");
    std::erase_if(s.sharedNodes, [&](const SharedNode& n) { return n.id == shared; });
    return {};
}

Result setGradeNodeParams(Project& p, Sequence& s, Id clip, int key, const std::vector<std::pair<std::string, double>>& values) {
    auto found = ownerOf(s, clip);
    if (!found) return Result::fail("No such clip");
    Owner* c = &*found;
    const GradeNode* n = findGradeNode(c->grade, key);
    if (!n || n->kind != "corrector") return Result::fail("Settings are a corrector node's");
    const EffectInfo* info = findEffectInfo("grade_node");
    for (const auto& [name, v] : values) {
        const bool known = name.rfind("mask.", 0) == 0 ||
                           std::any_of(info->params.begin(), info->params.end(), [&](const ParamInfo& pi) { return pi.name == name; });
        if (!known) return Result::fail("A node has no setting \"" + name + "\"");
    }
    Effect* settings = nullptr;
    for (Effect& e : c->effects)
        if (e.node == key && e.type == "grade_node") settings = &e;
    const size_t slot = graphSlot(c->effects);
    if (!settings) {
        Effect e = makeEffect(p, "grade_node");
        e.node = key;
        c->effects.push_back(std::move(e));
        settings = &c->effects.back();
    }
    for (const auto& [name, v] : values) settings->params[name] = Param(v);
    keepGraphAt(p, c->grade, c->effects, slot);
    return {};
}

}  // namespace edit

}  // namespace montage
