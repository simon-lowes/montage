// Montage — Help › Manual: the manual (docs/manual/*.md), the beta's release notes (docs/release-notes.md) and its known
// issues (docs/known-issues.md, made from PROGRESS.md by scripts/known-issues.py), built into the app so they need no
// network. A list of pages, a search through all of them (the pages that have every word kept in the list, the words
// marked on the page shown, Enter for the next), and Help › Manual for This Panel opening it at the section about the
// panel being worked in.
//
// A manual section says which panels it is about with a comment on the line before its heading:
//   <!-- panels: mixer meters -->
//   ## Audio Mixer
// naming the panels by their object names (the docks' names; "timeline" for the timeline). test_app
// helpOpensAtThePanelsPage checks every panel has a section.
//
// A picture is one of docs/manual/pictures (made by tests/manual_pictures.cpp), in a paragraph of its own with what it
// shows in words:
//   ![The Colour workspace: ...](pictures/colour.jpg)
// It is shown as wide as the page (never wider than it is), drawn with every pixel of a dense display, and the words
// stand beneath it as its caption, so a screen reader reads them with the page.
#pragma once

#include <QDialog>
#include <QMap>
#include <QString>
#include <vector>

class QLabel;
class QLineEdit;
class QListWidget;
class QTextBrowser;
class QWidget;

namespace montage {

struct ManualPage {
    QString name;      // its file's name without ".md": "02-editing", "release-notes", "known-issues"
    QString title;     // its first heading
    QString markdown;  // its text, the panel comments taken out
    QMap<QString, QString> panels;  // panel -> the heading of its section
};

// The manual's pages in order, then the release notes and the known issues.
const std::vector<ManualPage>& manualPages();
// The page and heading of the section about a panel; false when no section names it.
bool manualSectionFor(const QString& panel, QString* page, QString* heading);
// The panel a widget is in: its dock's name ("mixer"), "timeline" in the main window's centre, "scripts" for a
// script's own panel, or empty.
QString panelOf(const QWidget* w);

class HelpManual : public QDialog {
    Q_OBJECT
public:
    explicit HelpManual(QWidget* parent = nullptr);

    // The parent's window's manual (made the first time), shown and brought forward.
    static HelpManual* open(QWidget* parent);
    // Opened at the section about the panel `inside` is in (at its first page when no section names one).
    static HelpManual* openFor(QWidget* parent, const QWidget* inside);

    // A page shown (by name), at a heading's section when one is given; false when there is no such page or heading.
    bool showPage(const QString& name, const QString& heading = QString());
    bool showPanel(const QString& panel);
    QString currentPage() const;
    // The heading of the section shown (the one at the cursor, at the top of the view once a section is opened).
    QString currentHeading() const;

    // Keeps in the list only the pages with every word (all of them for none), marks the words on the page shown (one
    // with them, if the one shown has none) and puts the cursor on the first. The number of pages found.
    int search(const QString& words);
    // How many places the words are marked on the page shown.
    int marked() const;
    // The next place marked (on to the next page found after the last); false when there is none.
    bool findNext();

    QListWidget* pageList() const { return pages_; }
    QLineEdit* searchField() const { return search_; }
    QTextBrowser* view() const { return view_; }

protected:
    bool eventFilter(QObject* o, QEvent* e) override;

private:
    void mark();
    void captionPictures();  // the words under each picture, once a page is set
    void fitPictures();      // each picture as wide as the page
    void fitPicturesTo(int room);
    int pageRoom() const;    // the page's width between its margins
    bool goToHeading(const QString& heading);

    QListWidget* pages_ = nullptr;
    QLineEdit* search_ = nullptr;
    QLabel* found_ = nullptr;
    QTextBrowser* view_ = nullptr;
    QString shown_;
    QStringList words_;
    int marked_ = 0;
    int fitted_ = 0;  // the width the pictures were last fitted to
    bool fitting_ = false;
};

}  // namespace montage
