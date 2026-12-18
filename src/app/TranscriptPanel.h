// Montage — edit by transcript. In Sequence mode the panel shows what the
// cut says: click a word to go there, select words and delete them to cut
// them out (ripple), remove filler words and long pauses. In Source mode it
// shows the source clip's transcript: select words to mark In and Out, then
// insert or overwrite them into the timeline.
#pragma once

#include <QWidget>
#include <vector>

#include "core/Model.h"
#include "core/Transcript.h"
#include "core/TranscriptEdit.h"
#include "render/PaperEdit.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QTextEdit;
class QToolButton;

namespace montage {

class EditorState;

class TranscriptPanel : public QWidget {
    Q_OBJECT
public:
    enum class Mode { Sequence, Source };
    explicit TranscriptPanel(EditorState* state, QWidget* parent = nullptr);

    Mode mode() const { return mode_; }
    void setMode(Mode m);
    // The words shown, in seconds (timeline seconds in Sequence mode, media seconds in Source mode).
    const std::vector<TranscriptWord>& words() const { return words_; }
    // Selects words [first, last] in the text.
    void selectWords(int first, int last);
    // Indices of the selected words (first, last), or (-1, -1).
    std::pair<int, int> selectedWords() const;
    // Finds `text` (case-insensitive, whole words); returns the number of matches and selects the next one.
    int find(const QString& text, bool backwards = false);
    // What counts as a filler here: the transcripts' language, "like" / "you know" when chosen, the project's own.
    FillerOptions fillerOptions() const;
    void setDiscourseFillers(bool on);
    bool discourseFillers() const { return discourse_; }
    // Corrections (core/TranscriptCorrect.h), each one undo step: the selected words of the source clip's transcript
    // replaced by `text`; the correction under the selection put back as heard; a phrase replaced in every transcript
    // of the project; and the near misses of the project's vocabulary fixed. Counts or false when nothing changed.
    bool correctSelection(const QString& text);
    bool revertSelection();
    int replaceInAllTranscripts(const QString& find, const QString& with);
    int applyVocabulary();
    // Sequence: the selected words said again as `text` in the speaker's own voice (cloned from the clip heard there,
    // in `language`), made to fill their time and put over them on that clip's track, with the new words in the
    // transcript; one undo step. The caller has the speaker's consent. Returns the new clip, or 0.
    Id regenerateSelection(const QString& text, const std::string& language, QString* error = nullptr);
    // Each of the words of `text` placed at the time it is said in the sound of `file` (media/WordAlign.h), off the
    // window's thread behind a progress dialog that can cancel it; an empty transcript when cancelled or not read.
    Transcript alignSaid(const std::string& file, const QString& text, const std::string& language);
    // Sequence: what the transcripts say translated into `to` (ISO 639-1) on this computer, each sentence whole, as a
    // hidden caption track "Transcript (<language>)" with a caption to each sentence at the time its words take; one
    // undo step. Returns the new track, or 0.
    Id translateTranscript(const std::string& to, QString* error = nullptr);

public slots:
    void deleteSelection();     // Sequence: ripple-delete the selected words
    void removeFillerWords();   // Sequence
    void removeRetakes();       // Sequence: keep only the last take where the speaker started again
    void bleepSelection();      // Sequence: a tone over the selected words, masked in the captions
    void bleepProfanity();      // Sequence: the same for every swear word found
    void removePauses(double minPause = 1.0, double keep = 0.3);  // Sequence
    void markSelection();       // Source: In/Out from the selection
    void insertSelection(bool overwrite);  // Source
    void setSourcePosition(montage::FrameTime frame);  // highlights the word under the source playhead
    // Source: renames a speaker of the source clip's transcript (one undo step).
    bool renameSpeaker(const QString& from, const QString& to);
    // Paper Edit (Source): the selected words join the list (from any clip), which can be reordered and
    // assembled into a new sequence, made active (one undo step). Returns the list's length / the new sequence.
    int addToPaperEdit();
    Id assemblePaperEdit(const QString& name = QString());
    std::vector<PaperLine> paperEdit() const;  // in the list's order
    void clearPaperEdit();

signals:
    void sourceSeekRequested(montage::FrameTime frame);

protected:
    bool eventFilter(QObject* obj, QEvent* e) override;

private:
    void rebuild();
    void refreshHighlights();
    int wordAtPosition(int pos) const;
    double fps() const;
    // Frames of Smooth Cut to put at the joins a deletion leaves (0 when off).
    FrameTime smoothCutFrames() const;

    struct Span {
        int pos = 0, len = 0;
        int word = -1;  // -1: a timecode label (seeks to `seconds`)
        double seconds = 0;
    };

    EditorState* state_;
    Mode mode_ = Mode::Sequence;
    QComboBox* modeBox_;
    QLineEdit* search_;
    QLabel* matches_;
    QTextEdit* text_;
    QLabel* status_;
    QToolButton* deleteBtn_;
    QToolButton* fillersBtn_;
    QToolButton* retakesBtn_;
    QToolButton* pausesBtn_;
    QToolButton* bleepBtn_;
    QToolButton* correctBtn_ = nullptr;
    QToolButton* insertBtn_;
    QToolButton* overwriteBtn_;
    QToolButton* smoothBtn_;
    QToolButton* paperAddBtn_;
    QToolButton* paperBuildBtn_;
    QListWidget* paperList_ = nullptr;  // (null until made: the event filter runs before it is)
    std::vector<TranscriptWord> words_;
    std::string language_;   // of the words' transcripts, "" when unknown or mixed
    bool discourse_ = false;  // "like", "you know"... count as fillers too
    std::vector<Span> spans_;
    QString signature_;
    std::vector<std::pair<int, int>> found_;  // word ranges matching the search
    int current_ = -1;                        // word under the playhead
    FrameTime sourcePosition_ = 0;
};

}  // namespace montage
