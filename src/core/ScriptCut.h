// Montage — a cut built from a script: each line of the script is found in the
// transcribed takes, the best reading of each goes on the timeline in script
// order, and the other readings sit on the tracks above as alternates.
#pragma once

#include <string>
#include <vector>

#include "Model.h"

namespace montage {

struct ScriptLine {
    std::string speaker;  // "" when the script does not say
    std::string text;
    bool operator==(const ScriptLine&) const = default;
};

// Parses a script into the lines to find. Paragraphs (separated by blank
// lines) are lines; a long one is split at sentence ends. "NAME: words" and a
// name in capitals on its own line above the words both give the speaker.
// Scene headings (INT./EXT.), transitions (CUT TO:), parentheticals,
// [directions] and # headings are skipped.
std::vector<ScriptLine> parseScript(const std::string& text);
// A Final Draft (.fdx) screenplay as text parseScript reads: each character
// cue and its dialogue (parentheticals, action and headings left out).
std::string fdxToScript(const std::string& xml);

// A screenplay as it reads on the page, for the lined script: its blocks in
// order, and the lines to find (what parseScript would give for plain text),
// each dialogue block pointing at the lines it became.
struct ScriptBlock {
    enum class Kind { Heading, Action, Character, Parenthetical, Dialogue, Transition, Centered, Lyric, PageBreak };
    Kind kind = Kind::Action;
    std::string text;
    int firstLine = -1, lineCount = 0;  // Dialogue: Screenplay::lines[firstLine ...]
    bool operator==(const ScriptBlock&) const = default;
};
struct Screenplay {
    std::string title;  // a Fountain title page's Title ("" when it has none)
    std::vector<ScriptBlock> blocks;
    std::vector<ScriptLine> lines;
};
// Fountain (fountain.io, version 1.1): a title page, scene headings (INT.,
// EXT., or forced with "."), character cues in capitals (or forced with "@",
// "^" for dual dialogue), parentheticals, dialogue, transitions ("TO:" or
// forced with ">"), centred text (>text<), lyrics (~), forced action (!),
// page breaks (===); sections, synopses, [[notes]] and /* boneyard */ are
// left out, and *emphasis* and _underlining_ shown plain.
Screenplay parseFountain(const std::string& text);
// A Final Draft (.fdx) screenplay as Fountain: headings, action, cues,
// parentheticals, dialogue and transitions.
std::string fdxToFountain(const std::string& xml);
// Plain text read as parseScript reads it (screenplay.lines == parseScript),
// with what it skips (headings, transitions, directions) kept as blocks.
Screenplay plainScreenplay(const std::string& text);
// "fdx" for Final Draft XML, "fountain" for a .fountain or .spmd file or text
// with a Fountain title page or forced cues (@NAME), else "text".
std::string scriptFormat(const std::string& fileName, const std::string& text);
// The project's script read in its format.
Screenplay readScreenplay(const ProjectScript& s);
// The lines of a script in whichever format it is (scriptFormat).
std::vector<ScriptLine> scriptLines(const std::string& text, const std::string& fileName = {});

// One reading of a line.
struct ScriptTake {
    Id mediaId = 0;
    double start = 0, end = 0;  // media seconds, first to last matching word
    double coverage = 0;        // share of the line's words that were said (0..1)
    int extraWords = 0;         // words said in that range that are not in the line (flubs, restarts)
    double score = 0;           // higher is better
    std::string speaker;        // who says it, when the transcript names them
};

struct ScriptMatch {
    ScriptLine line;
    std::vector<ScriptTake> takes;  // best first; empty when the line was not found
};

struct ScriptCutOptions {
    double minCoverage = 0.6;  // a reading must say at least this share of the line
    int maxAlternates = 3;     // readings placed above the chosen one
    double handle = 0.15;      // seconds kept before and after each reading
    bool markers = true;       // a marker on each line (and where a line is missing)
    std::vector<Id> media;     // the takes to search; empty = every transcribed item
};

// Finds each line's readings in the transcripts: a local alignment over
// normalised words (Smith-Waterman), so dropped, added and misheard words
// still match. The best reading says most of the line with the fewest extra
// words, by the speaker the script names when the transcript knows names;
// among equals the later take wins.
std::vector<ScriptMatch> matchScript(const Project& p, const std::vector<ScriptLine>& lines, const ScriptCutOptions& o = {});

// Builds a new sequence from the matches (sized like the active sequence):
// the chosen readings back to back on V1/A1 in script order, alternates
// disabled on the tracks above, a marker per line. It gets an item in the
// media bin. Returns its id, or 0 when no line was found.
struct ScriptCutResult {
    Id sequence = 0;
    int placed = 0;     // lines on the timeline
    int missing = 0;    // lines not found
    int alternates = 0;
};
ScriptCutResult buildScriptCut(Project& p, const std::vector<ScriptMatch>& matches, const std::string& name,
                               const ScriptCutOptions& o = {});

// Sets the project's script and finds each of its lines in the transcribed
// takes (matchScript; every reading that says at least o.minCoverage of the
// line). An empty text takes the script away. Returns how many lines have a
// reading.
int setProjectScript(Project& p, const std::string& name, const std::string& format, const std::string& text,
                     const ScriptCutOptions& o = {});
// Finds the lines again (after transcribing more takes). Returns how many
// lines have a reading.
int matchProjectScript(Project& p, const ScriptCutOptions& o = {});
// For each of the script's lines, which of its readings (an index into
// p.script.readings[line]) an enabled clip of the sequence plays at least half
// of; -1 for none.
std::vector<int> scriptLinesInCut(const Project& p, const Sequence& s);
// A take the script supervisor circled (the field recorder's "circled" note).
bool isCircledTake(const MediaItem& m);

// ---- Revisions, notes and takes found as they are transcribed (the Script panel)

// The colours revised pages are issued on, in the order productions use them: White (the first draft), Blue, Pink,
// Yellow, Green, Goldenrod, Buff, Salmon, Cherry; then the same again as Double White, Double Blue... Name and
// "#rrggbb" for the k-th (0 is White).
ScriptRevision revisionColour(int k);
// The revision after the script's last (Blue after none).
ScriptRevision nextScriptRevision(const ProjectScript& s);
// Starts a revision: what changes in the script from now on is marked with it. False when the project has no script.
bool startScriptRevision(Project& p, const ScriptRevision& r);
// The revision a block of readScreenplay's was last changed in (an index into revisions), -1 for the first draft.
int blockRevision(const ProjectScript& s, size_t block);
// The script's text replaced by `text` (typed in the panel, or a new draft read in): blocks and lines found unchanged
// keep their revision marks, their takes and their notes (the lines matched in order, as a diff matches lines); the
// others are marked with the current revision (the last started; the first draft before any) and their lines looked
// for in the takes. Final Draft text is kept as the Fountain it is edited as. An empty text takes the script away.
// Returns how many lines have a reading.
int reviseProjectScript(Project& p, const std::string& text, const ScriptCutOptions& o = {});
// Looks for every line of the script in these takes only (after they were transcribed again): their old readings
// replaced by what their transcripts say now, the others kept. Returns how many lines have a reading.
int findScriptTakesIn(Project& p, const std::vector<Id>& media, const ScriptCutOptions& o = {});
// The media whose transcripts differ between two states of a project (new, changed or taken away).
std::vector<Id> transcriptsChanged(const Project& before, const Project& after);
// Sets or clears (empty text) a script line's note. False for a line the script does not have.
bool setScriptNote(Project& p, int line, const std::string& text);

// What each line of Fountain text is, as the Script panel lays it out while it is typed: the rules parseFountain reads
// by, except that a character cue on the last line counts as one before its speech is written.
enum class TypedLine { Blank, Title, Heading, Action, Character, Parenthetical, Dialogue, Transition, Centered, Lyric,
                       PageBreak, Section, Synopsis, Note, Boneyard };
std::vector<TypedLine> fountainLineKinds(const std::string& text);

// Two readings of a script line side by side (the two-up view): `out` becomes a copy of the project with a sequence
// twice as wide as the takes' pictures, reading `first` (an index into p.script.readings[line]) on the left from its
// start and `second` on the right from its start, both as long as the longer reading (and `handle` seconds either
// side), the left one's sound heard (or the right one's). The sequence is sized like the active one's rate. Returns
// its id, 0 when the line or a reading is not there.
Id scriptTwoUp(const Project& p, int line, int first, int second, Project& out, bool rightSound = false, double handle = 0);

}  // namespace montage
