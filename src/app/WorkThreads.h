// Montage — the threads long work runs on, apart from the ones Qt shares.
//
// Qt's shared pool (QThreadPool::globalInstance) has one thread per processor, and drawing uses it: a larger picture
// scaled smoothly waits for a thread of it, on the window's thread. Work that holds one for minutes would hold the
// window up as soon as there is one such work for each, so none of it runs there. What takes a moment may.
#pragma once

class QThreadPool;

namespace montage {

// For work of minutes or hours that is started one by one (a render, an export, an analysis, a copy): as many threads
// as are asked for, so none waits for another. How many go on at once is for what starts them to say.
QThreadPool* longWork();

// For work started for every file of a project or a bin at once (reading its sound, looking for its cuts): as many
// threads as there are processors; the rest of the files wait their turn.
QThreadPool* fileWork();

}  // namespace montage
