// Montage — a clip's grade as a node graph: correctors
// joined in series, side by side through a parallel mixer (each branch from the same picture, averaged, or each where
// its key is), stacked through a layer mixer (each input over the ones before it, with a blend mode, where its key
// is), and keys passed from one node to another (an outside node: the rest of the picture). A node's effects are the
// clip's effects marked with its key (Effect::node), or a shared node's (Sequence::sharedNodes), edited once for
// every clip using it. A clip without a graph runs its effects as a stack, as before; "Convert to Nodes" makes each
// colour effect a node of its own, in series, which renders the same. A splitter gives a picture's three channels
// (R, G, B or Y', Cb, Cr) as three grey pictures, graded apart and joined again by a combiner; a compound node keeps a
// graph of its own as one node (opened to edit, saved to a file and put in other clips); a matte node gives a key from
// a bin item (an external matte); a node's key can be the clip's alpha (the output's alpha input); and a corrector can
// work in a colour space of its own. A colour group's pre- and post-clip grades can be graphs too: the edits below take
// a clip's id, or a group's (its pre-clip grade) or its post-clip id.
#pragma once

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "EditOps.h"
#include "Model.h"

namespace montage {

// The node kinds: "corrector" (effects, its window, qualifier and key input), "parallel" and "layer" (mixers),
// "key_mixer" (keys combined), "splitter" and "combiner" (a picture's channels apart and together), "compound" (a graph
// of its own) and "matte" (a key from a bin item).
bool isGradeMixer(const GradeNode& n);
// Whether a node gives only a key (a key mixer, a matte).
bool givesKeyOnly(const GradeNode& n);
// How many pictures a node gives (a splitter three; a key mixer and a matte none).
int gradeNodeOutputs(const GradeNode& n);
// The channels a splitter or combiner works in: "rgb" (R, G, B) or "ycbcr" (Y', Cb, Cr).
std::string gradeChannels(const GradeNode& n);
// Every node, compounds' insides too (each compound before its inside).
void forEachGradeNode(const GradeGraph& g, const std::function<void(const GradeNode&)>& fn);
void forEachGradeNode(GradeGraph& g, const std::function<void(GradeNode&)>& fn);
// The graph holding node `key`: 0 the whole graph, else the compound whose inside it is; -1 when it is not there.
int gradeScopeOf(const GradeGraph& g, int key);
// Compound `compound`'s inside (0: the graph itself), or null.
const GradeGraph* gradeScope(const GradeGraph& g, int compound);
GradeGraph* gradeScope(GradeGraph& g, int compound);
// Whether the graph uses only what the GPU draws (correctors and mixers in the clip's own graph; no alpha output,
// splitter, combiner, compound, matte or node working in a colour space of its own).
bool gpuDrawnGrade(const GradeGraph& g, const std::vector<Effect>& effects);
// Effects that work on the picture as it comes, or reshape the whole frame, before any grade (Video NR, Super Scale,
// Motion Deblur, Reframe 360, Redact Faces, Stereo 3D, Motion Blur, Deflicker, Stabilize, Rolling Shutter Repair, Lens
// Correction, the camera tracker, Dirt Removal, Dust Spot Removal): they stay outside nodes (a node's window, key or
// mix could not apply to them).
bool runsBeforeGrade(const std::string& type);
// Of those, the ones the renderer always ran ahead of the graph even inside a node (all but Stabilize, Rolling Shutter
// Repair and Lens Correction, which ran in their node), so an old project's are taken out of its nodes when read.
bool alwaysRanBeforeGrade(const std::string& type);
// (inside compounds too)
const GradeNode* findGradeNode(const GradeGraph& g, int key);
GradeNode* findGradeNode(GradeGraph& g, int key);
// The link into `to`'s input `input` (to 0: the graph's output; its input 1 the alpha), or null. (`to` 0 is the
// output of `g` itself, not of a compound inside it.)
const GradeLink* gradeLinkInto(const GradeGraph& g, int to, int input);
// Whether the graph holds together: unique keys, known kinds, links between nodes there, each input fed once, picture
// to picture inputs and keys to key inputs, no loop, and the output fed by a picture; each compound's inside too. An
// input left unconnected takes the clip's picture (inside a compound, the compound's) or no key (a key input).
bool validGrade(const GradeGraph& g, std::string* why = nullptr);
// The nodes the output (and its alpha) depends on, each after those feeding it (by key where there is a choice); of
// `g` itself (a compound's inside is its own).
std::vector<int> gradeOrder(const GradeGraph& g);
// Whether a node takes part: there, switched on and feeding the output.
bool liveGradeNode(const GradeGraph& g, int key);
// Whether it is a plain chain of correctors from the picture to the output (with nothing keyed between them).
bool serialGrade(const GradeGraph& g);
// A key for a new node.
int nextGradeNodeKey(const GradeGraph& g);
// A corrector's settings (its "grade_node" effect), or null for the defaults.
const Effect* gradeNodeSettings(const Clip& c, int key);
const Effect* gradeNodeSettings(const std::vector<Effect>& effects, int key);
// A corrector's effects in order: the clip's own marked with its key (its settings aside), or its shared node's.
std::vector<const Effect*> gradeNodeEffects(const Sequence& s, const Clip& c, int key);
std::vector<const Effect*> gradeNodeEffects(const Sequence& s, const GradeGraph& g, const std::vector<Effect>& effects, int key);
// The colour space a corrector works in (its settings' "space", one of the Apply In choices), or "" for the working
// space.
std::string gradeNodeSpace(const std::vector<Effect>& effects, int key);
const SharedNode* findSharedNode(const Sequence& s, Id id);
// "Node 2", or its label.
std::string gradeNodeName(const GradeNode& n);
// The shared nodes the clip's graphs show (its grade versions' too; copied with it to another sequence). Adopting
// them: those the sequence lacks added to it, under fresh ids when they come from another project; the ids to give
// the pasted clips' nodes (remapSharedNodes).
std::vector<SharedNode> sharedNodesUsed(const Sequence& s, const Clip& c);
std::map<Id, Id> adoptSharedNodes(Project& p, Sequence& s, const std::vector<SharedNode>& nodes);
void remapSharedNodes(Clip& c, const std::map<Id, Id>& ids);
void remapSharedNodes(GradeGraph& g, const std::map<Id, Id>& ids);
// The files of the bin items the graph's matte nodes read (compounds' insides too), by their ids: kept with a graph
// that leaves the project (a gallery still, a saved compound node). Adopting a graph so kept in project `p`: each
// matte's item is this project's own with that file (the one it names when that has the file, else the first with it);
// a matte whose file is not in the project is left with no media and switched off, rather than reading whatever item
// happens to have its id here. A matte named in no list (kept by an older version) keeps an id this project has.
std::map<Id, std::string> matteMediaFiles(const Project& p, const GradeGraph& g);
void adoptMatteMedia(const Project& p, GradeGraph& g, const std::map<Id, std::string>& files);
// The clip's effects as a stack: its nodes' effects (shared ones copied in) in the order the graph runs them, where
// it runs them, its nodes' settings dropped. Its effects as they are when it has no graph.
std::vector<Effect> flattenedEffects(const Sequence& s, const Clip& c);
std::vector<Effect> flattenedEffects(const Sequence& s, const GradeGraph& g, const std::vector<Effect>& effects);
// Fresh ids for the clip's effects whose id repeats an earlier one's or a shared node effect's (a shared node's effects
// copied in when flattening, once for each node showing it), so edits and removal find the one meant.
void separateEffectIds(Project& p, const Sequence& s, Clip& c);
void separateEffectIds(Project& p, const Sequence& s, std::vector<Effect>& effects);
// The clips (and colour groups' grades) whose graphs show shared node `id`.
int sharedNodeUsers(const Sequence& s, Id id);

// A compound node kept in a file, to put in other clips and projects: the node (its inside) and its effects, keyed
// as inside it (shared nodes' effects copied in).
struct SavedCompound {
    std::string name;
    GradeNode node;
    std::vector<Effect> effects;
    std::map<Id, std::string> matteMedia;  // its matte nodes' bin items' files, by the ids they had (matteMediaFiles)
};
// Compound `key` of the graph (and its effects) as a file's JSON; "" when there is no such compound. With the project,
// its matte nodes' files are kept too, so another project finds its own items for them (adoptMatteMedia).
std::string compoundToJson(const Sequence& s, const GradeGraph& g, const std::vector<Effect>& effects, int key, const std::string& name,
                           const Project* p = nullptr);
bool compoundFromJson(const std::string& json, SavedCompound& out, std::string* error = nullptr);

namespace edit {

enum class NodeHow { Serial, Parallel, Layer, Outside };

// The clip's colour effects as a chain of nodes, one each, in their order (an empty node when it has none).
Result convertToNodes(Sequence& s, Id clip);
// A new corrector after node `anchor` (0: the last before the output of `scope`, the graph or a compound's inside): in
// series; beside it through a parallel or layer mixer (joining the mixer it already feeds); or in series taking its key
// inverted (the outside). A clip without a graph is converted first. `created` gets the new corrector's key.
Result addGradeNode(Project& p, Sequence& s, Id clip, NodeHow how, int anchor = 0, int* created = nullptr, int scope = 0);
// After node `anchor` (as addGradeNode places a serial node): a splitter into `channels` ("rgb" or "ycbcr"), a corrector
// for each channel and a combiner joining them. `created` gets the splitter's key (the correctors' follow it, then the
// combiner's).
Result addSplitterCombiner(Project& p, Sequence& s, Id clip, const std::string& channels, int anchor = 0, int* created = nullptr, int scope = 0);
// Nodes `keys` (of one graph: the clip's or a compound's inside) made one compound node: a picture may come in from
// one place and leave from one node; keys may not cross its edge. `created` gets the compound's key.
Result makeCompound(Sequence& s, Id clip, const std::vector<int>& keys, int* created = nullptr);
// The compound's inside put back in its place.
Result expandCompound(Sequence& s, Id clip, int key);
// A saved compound after node `anchor` (in series), its keys and effects' ids made fresh.
Result insertCompound(Project& p, Sequence& s, Id clip, const SavedCompound& compound, int anchor = 0, int* created = nullptr, int scope = 0);
// A matte node (bin item `media`, its "luma" or "alpha", `offset` sequence frames in at the clip's first frame) whose
// key goes into corrector `to`'s key input. `created` gets its key.
Result addMatteNode(Project& p, Sequence& s, Id clip, int to, Id media, const std::string& channel = "luma", double offset = 0,
                    int* created = nullptr);
// Node `from`'s key as the clip's alpha (0: the clip's own alpha again).
Result setGradeAlpha(Sequence& s, Id clip, int from);
// The colour space corrector `key` works in ("" or "Working space": the sequence's working space; else an Apply In
// choice), its settings made when it has none.
Result setGradeNodeSpace(Project& p, Sequence& s, Id clip, int key, const std::string& space);
// A key mixer joining the keys of `keys` (correctors or mixers), and its key into corrector `to`'s key input.
Result addKeyMixer(Sequence& s, Id clip, const std::vector<int>& keys, int to, int* created = nullptr);
// The node gone (its effects with it), what it fed taking what fed it.
Result removeGradeNode(Project& p, Sequence& s, Id clip, int key);
// A link (replacing the one into the same input); refused when the graph would not hold together. `scope`: the graph
// a link between the picture coming in and the output belongs to (the links of others tell it by their nodes).
Result connectGradeNodes(Sequence& s, Id clip, const GradeLink& link, int scope = 0);
// The link into `to`'s input `input` gone (not the output's picture).
Result disconnectGradeNodes(Sequence& s, Id clip, int to, int input, int scope = 0);
// A node's label, switch, blend modes, place, channels (a splitter's or combiner's) and matte (its media, channel and
// offset) (by its key; its kind, inside and sharing are kept).
Result setGradeNode(Sequence& s, Id clip, const GradeNode& node);
// The effect into corrector `key` (0: outside the graph, after it).
Result moveEffectToNode(Project& p, Sequence& s, Id clip, Id effect, int key);
// No graph: the nodes' effects stay, as a stack (shared nodes' copied in under fresh ids); the nodes' settings go.
Result flattenGrade(Project& p, Sequence& s, Id clip);
// Corrector `key`'s effects into a new shared node named `name`, which the node then shows.
Result shareGradeNode(Project& p, Sequence& s, Id clip, int key, const std::string& name, Id* created = nullptr);
// A new corrector at the end of the clip's graph showing shared node `shared`.
Result useSharedNode(Project& p, Sequence& s, Id clip, Id shared, int* created = nullptr);
// The shared node's effects copied into the node, which no longer follows it.
Result unshareGradeNode(Project& p, Sequence& s, Id clip, int key);
Result renameSharedNode(Sequence& s, Id shared, const std::string& name);
// A shared node no clip shows any more gone.
Result removeSharedNode(Sequence& s, Id shared);
// Corrector `key`'s settings (mix, key_gain, key_invert, key_mode, mask.*) set, its "grade_node" effect made when it
// has none.
Result setGradeNodeParams(Project& p, Sequence& s, Id clip, int key, const std::vector<std::pair<std::string, double>>& values);

}  // namespace edit

}  // namespace montage
