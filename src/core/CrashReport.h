// Montage — crash reports kept on this computer, and the safe start.
//
// When Montage crashes (a fault, an abort, an exception nothing caught) a report is written beside the recovery
// sessions: Montage's version, the system it ran on, how it ended, its stack, the commands last run (by their
// keyboard-shortcut ids, never their text) and the plug-ins loaded (their file names). It holds no project content,
// and nothing is sent anywhere: the next start offers to show it or copy it, and that is all.
//
// A start in safe mode runs without plug-ins, GPU rendering, the saved window layout and control surfaces: asked for
// (--safe-mode), with Shift held as Montage starts, or after two crashes in a row.
#pragma once

#include <QString>
#include <QStringList>
#include <QtCore/qnamespace.h>  // (Qt::KeyboardModifiers)

#include <string>

namespace montage::crash {

// The folder the reports are kept in: "crashes" in the recovery folder (MONTAGE_RECOVERY_DIR, else "recovery" in the
// app's data folder), beside the recovery sessions.
QString reportsFolder();

// Installs the handlers that write a report and count the crash: on Linux and macOS for the signals of a crash
// (SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT), on Windows for an exception nothing handled (and SIGABRT); everywhere
// std::terminate. They run on a stack of their own on every thread, so one that ran out of its own is reported too
// (core/ThreadStacks.h). What a report says of the version and the system is made here, as is its
// folder (named now, when the handlers can no longer ask). Once Montage's name and version are set; again does nothing.
void install();
bool installed();

// A command run (its keymap id, "<menu>/<command>"): the last 32 are written into a report, oldest first.
void noteCommand(const QString& id);
// A library loaded into Montage (a plug-in, a device's driver library): its file name is written into a report.
void noteLibrary(const std::string& path);

// How many starts in a row before this one ended in a crash (read by install), and the end of the run: Montage closed
// normally, so the next start counts from none.
int crashesInARow();
void endedCleanly();

// The reports the next start has not offered yet (their paths, newest first), and those offered (not offered again).
// At most the 20 newest reports are kept.
QStringList unofferedReports();
void markOffered(const QStringList& reports);

// Why a start is in safe mode.
enum class SafeReason { None, Asked, ShiftHeld, CrashedTwice };
struct SafeStart {
    bool on = false;
    SafeReason why = SafeReason::None;
};
// Safe mode: asked for, Shift held as Montage starts (the keys held then), or after two crashes in a row.
SafeStart decideSafeStart(bool asked, Qt::KeyboardModifiers held, int crashesInARow);
// This session's, set as Montage starts (before its window is made) and read by the window.
void setSafeStart(const SafeStart& s);
SafeStart safeStart();
// As Montage starts: the handlers installed, and safe mode decided from `asked` (--safe-mode), the keys held now and
// the crashes in a row.
SafeStart beginSession(bool asked);

}  // namespace montage::crash
