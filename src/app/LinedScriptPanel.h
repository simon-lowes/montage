// Montage — the Script panel: the project's screenplay as a lined script (render/LinedScript.h), each take a line down
// the script lines it reads, the circled takes ringed, ticks beside what the active sequence uses and red bars beside
// what no take reads. Clicking a line opens its take in the Source monitor at that line (the one the cut uses, else
// the best); clicking a take's line opens that take there. Open Script reads Fountain, Final Draft or plain text and
// finds its lines in the transcribed takes; Find Takes looks again (takes transcribed later are looked in by
// themselves, as part of the transcription's own undo step); Export PDF writes the pages.
//
// Type shows the script's text beside the pages to type in: each line laid out as what it is while it is typed (a
// scene heading in bold capitals, a cue, its dialogue and parentheticals indented, transitions to the right), and the
// pages follow a moment after, lines left alone keeping their takes and notes (a pause in the typing is one undo step).
// Revision starts a revision in the next colour (Blue, Pink, Yellow...): what changes from then on is starred and its
// pages issued in that colour; Read Revised Draft takes a new draft in the same way. A line's note (right-click) is
// numbered beside it and written at the foot of its page. Two-Up plays two takes of a line side by side, each from
// where it starts the line.
#pragma once

#include <QWidget>

#include "core/Model.h"
#include "render/LinedScript.h"

class QLabel;
class QScrollArea;
class QSplitter;
class QTextEdit;
class QTimer;
class QPushButton;

namespace montage {

class EditorState;
class LinedScriptPages;
class PlaybackController;
class ScriptTwoUpView;
class ViewerWidget;

class LinedScriptPanel : public QWidget {
    Q_OBJECT
public:
    explicit LinedScriptPanel(EditorState* state, QWidget* parent = nullptr);
    ~LinedScriptPanel() override;

    // Each one undo step; false (with a message) when nothing changed.
    bool openFile(const QString& path);
    bool setScript(const QString& name, const QString& text, const QString& format = QString());
    bool findTakes();
    bool removeScript();
    bool exportPdf(const QString& path);
    // A new draft (a file or text) in place of the script, marked with the current revision (core/ScriptCut.h
    // reviseProjectScript).
    bool reviseFromFile(const QString& path);
    bool revise(const QString& text, const QString& label = QString());
    // Starts a revision (the next colour's name and colour when not given).
    bool newRevision(const QString& name = QString(), const QString& colour = QString());
    // Sets or clears (empty) a line's note.
    bool setNote(int line, const QString& text);
    // Opens the take of a script line in the Source monitor at that line: `reading` indexes the line's readings
    // (-1: the one the active sequence uses, else the best). False when the line has none.
    bool cueLine(int line, int reading = -1);

    // The two-up view: two readings of a line side by side, each from where it starts the line (-1: the one the cut
    // uses, else the best; and the best of another take). False (with a message) when the line has fewer than two.
    bool twoUp(int line, int first = -1, int second = -1);
    void closeTwoUp();
    bool twoUpShown() const;
    ViewerWidget* twoUpViewer() const;
    PlaybackController* twoUpPlayer() const;
    QString twoUpLabel(bool right) const;

    // Typing the script in the panel.
    void setTyping(bool on);
    bool typing() const;
    QTextEdit* typingEditor() const { return editor_; }
    bool commitTyping();  // what is typed, now (else a moment after the typing stops)

    void refresh();  // lays the pages out again now
    const LinedScriptLayout& layout() const { return layout_; }
    int selectedLine() const { return selected_; }
    QWidget* pagesWidget() const;

signals:
    void openRequested(Id media, FrameTime in, FrameTime out, FrameTime at);

protected:
    void showEvent(QShowEvent* e) override;

private:
    void scheduleRefresh();
    void layOutTyping();  // the editor's lines formatted as what they are
    void loadTyping();    // the editor's text from the project
    void lineMenu(int line, const QPoint& global);
    void noteDialog(int line);
    void revisionDialog();

    EditorState* state_;
    LinedScriptLayout layout_;
    LinedScriptPages* pages_;
    QScrollArea* scroll_;
    QLabel* summary_;
    QSplitter* split_ = nullptr;
    QTextEdit* editor_ = nullptr;
    QPushButton* typeButton_ = nullptr;
    QTimer* commitTimer_ = nullptr;
    ScriptTwoUpView* twoUp_ = nullptr;
    int selected_ = -1;
    std::string shownText_;  // the script's text when last laid out
    std::string typedFrom_;  // the project's script text the editor holds (or was loaded from)
    bool pending_ = false;
    bool layingOut_ = false;
    bool layoutQueued_ = false;  // (a layout of the typing waiting for the event loop)
    bool typedPending_ = false;  // typed, not yet in the project
    friend class LinedScriptPages;
};

}  // namespace montage
