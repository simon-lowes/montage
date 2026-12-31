// Montage — counts of the costly work the program does, kept as it goes: how many times the timeline laid out its rows
// and painted, how many clips it looked at to do so, how many times the whole project was copied or compared, how many
// bytes a save wrote. A large project stays quick when each step does work in proportion to what it changes or shows,
// not to the size of the whole project, and these say so the same way on a slow computer as on a fast one (tests hold
// the steps of editing a feature-length project to budgets of them). Counting is a relaxed atomic add: cheap enough to
// leave on.
#pragma once

#include <cstdint>

namespace montage::work {

enum class Kind {
    TimelineLayout,   // the timeline's rows laid out again (heights, places, folders)
    TimelinePaint,    // the timeline painted
    ClipsLookedAt,    // clips the timeline looked at while painting (drawn or passed over)
    ClipsDrawn,       // clips the timeline drew
    ProjectCopies,    // the whole project copied (what a save writes)
    PlayerCopies,     // and those the Program monitor plays from (one an edit)
    ClipsKept,        // clips copied to go back to: those an undo step does not share with the one before it
    RecoveryCopies,   // and those the recovery copy is written from (one, a second after the last of some edits)
    ProjectCompares,  // the whole project compared with another state of it
    ClipListsBuilt,   // a list of every clip of the sequence (the Sequence Index) made again whole
    ClipListRowsChanged,  // its rows changed in place, put in or taken out instead
    ClipStripRowsWritten,  // rows of the Colour page's clip strip written
    BytesWritten,     // bytes of project files written
    DictionariesLoaded,  // a spelling dictionary read
    DeviceListsRead,  // the computer's sound devices or drivers asked for their list
    ToolListsMade,    // the Assistant's list of every tool, with its schema
    Count
};

void add(Kind k, int64_t n = 1);
int64_t count(Kind k);

// What was counted between its making and now (or the last restart()).
class Tally {
public:
    Tally() { restart(); }
    void restart();
    int64_t operator[](Kind k) const;

private:
    int64_t at_[int(Kind::Count)];
};

}  // namespace montage::work
