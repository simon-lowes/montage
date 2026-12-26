// Montage — every dialog fits the screen it opens on, in every language and at every text size, with its buttons in
// sight. One rule for all of them, those written later too: as a dialog is shown (or its contents change), one that
// needs more room than the screen has first lets its long texts wrap; if it is still too tall its rows go into a scroll
// area and its row of buttons stays outside it, beneath. A dialog there is room for is left as it was made.
#pragma once

#include <QSize>

class QDialog;
class QLayout;
class QWidget;

namespace montage::dialogfit {

// Watches the application's dialogs from here on (MainWindow calls it; once is enough).
void install();

// The largest a dialog's contents may be on its screen: what the system leaves of it, less a title bar and borders.
QSize roomFor(const QWidget* dialog);
// Has every dialog fitted as on a screen with this much room (an empty size: its own screen's again). For tests.
void setRoom(const QSize& room);

// The least size a dialog can be shown at with nothing cut off, as its layout and any size set on it say.
QSize leastSize(const QDialog* dialog);
// Makes `dialog` fit its screen now; true when its rows had to be put in a scroll area for it (done once for a dialog).
bool fit(QDialog* dialog);
// Whether its rows were.
bool scrolled(const QDialog* dialog);
// How many pixels wider than what shows them the rows of a scroll area in it are (its pages not shown counted); 0 or less
// when nothing is cut off at the side.
int rowsCutBy(const QDialog* dialog);

}  // namespace montage::dialogfit
