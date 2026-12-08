// Montage — the Ideas panel of Simple mode: one to three cards, each an edit idea (core/IdeaGenerator.h) the editor can
// play, use, turn down or adjust. All cards are the same size.
//
// A card shows the idea's title, one line on why, a strip of its shots and a play button. Play shows the idea as a
// temporary cut in the player (core/ProposedEdit's preview; the project and the playhead stay). Use this makes it a new
// version of the cut beside the old one, in one undo step. Not this turns it down for good (the user's one dismissed
// store) and puts a new idea in its place at once, then offers reasons, all optional: too long, wrong music, boring,
// wrong people. Adjust offers the length, the pace and the music; a new idea comes only once one of them is changed,
// with those settings and the idea's own recipe.
//
// Each card keeps the ideas it has shown, newest last. Its back and forward arrows (and the Left and Right keys while
// the card has the focus) step through them; going back shows an idea as it was and makes nothing. New ideas are added
// after the newest. Every control has an accessible name and can be reached and pressed from the keyboard (Tab, Space
// or Enter, Left and Right).
#pragma once

#include <QFrame>
#include <QByteArray>
#include <QPointer>
#include <QString>
#include <deque>
#include <functional>
#include <optional>
#include <vector>

#include "core/IdeaGenerator.h"

class QComboBox;
class QLabel;
class QPushButton;
class QToolButton;
class QVBoxLayout;

namespace montage {

class EditorState;
class PlaybackController;

class IdeaCard;

class IdeasPanel : public QWidget {
    Q_OBJECT
public:
    // Where ideas come from (the app's: an ideas::IdeaGenerator over the open project; tests give their own).
    struct Source {
        // A new idea different from those on screen (none: nothing new can be made yet).
        std::function<std::optional<ideas::Idea>(const std::vector<ideas::Idea>& onScreen)> next;
        // Adjust: the idea's recipe with the settings the editor changed.
        std::function<std::optional<ideas::Idea>(const ideas::Idea& from, const ideas::Settings& settings, const std::vector<ideas::Idea>& onScreen)> adjusted;
        std::function<void(const ideas::Idea&)> dismissed;                  // Not this
        std::function<void(const ideas::Idea&, unsigned reasons)> reasons;  // ideas::Reason bits, after Not this
        std::function<void(const ideas::Idea&)> used;                       // Use this

        // Off the window's thread (the app's source): what next() or adjusted() would give, answered later through
        // `done`, on the window's thread and never from within the call. When set it is used in their place: the card
        // waits ("Finding a new idea…") while the window goes on. The panel asks one thing at a time.
        struct Ask {
            std::vector<ideas::Idea> onScreen;
            std::optional<ideas::Idea> from;  // Adjust: the idea adjusted, with `settings`
            ideas::Settings settings;
        };
        std::function<void(const Ask& ask, std::function<void(std::optional<ideas::Idea>)> done)> ask;
        // Stops the ask running (another project or sequence, or the panel goes); an answer that still comes is dropped.
        std::function<void()> cancel;
    };

    // `restoreProgram` puts the player back on the open sequence after a preview.
    IdeasPanel(EditorState* state, PlaybackController* program, std::function<void()> restoreProgram, QWidget* parent = nullptr);
    ~IdeasPanel() override;

    // Sets where ideas come from (all cards start again) and fills the cards.
    void setSource(Source source);
    // Asks for an idea for each empty card (up to ideas::kMaxOnScreen).
    void fill();
    // Ideas no longer valid in the project (their media gone) are dropped from the cards' lists; then empty cards are
    // filled, when the media, what is known about them or the cut changed since the last try found nothing (or when
    // forced).
    void refresh(bool force = false);

    int cardCount() const;  // cards showing an idea
    IdeaCard* card(int slot) const;
    // The idea a card shows (null for an empty card), and where in its list it is.
    const ideas::Idea* shown(int slot) const;
    int historySize(int slot) const;
    int position(int slot) const;  // 0-based

    // What the card controls do.
    bool back(int slot);
    bool forward(int slot);
    bool play(int slot, bool on);
    Id use(int slot);
    bool notThis(int slot);
    void giveReason(int slot, unsigned reason);
    bool adjust(int slot, const ideas::Settings& settings);

    bool previewing() const { return previewSlot_ >= 0; }
    int previewSlot() const { return previewSlot_; }
    void stopPreview();

    // An asynchronous source's ask still running, or one waiting its turn (for a card, or for any).
    bool waiting(int slot = -1) const;
    // A better title for an idea (the language model's, when it comes): every card's entry with that key takes it.
    void retitle(const std::string& key, const std::string& title);
    // The most ideas a card keeps (the oldest let go).
    static constexpr int kMostKept = 50;

signals:
    void previewChanged(bool on);

protected:
    void showEvent(QShowEvent* e) override;

private:
    friend class IdeaCard;
    struct Entry {
        ideas::Idea idea;
        bool dismissed = false;
        QString usedAs;  // the sequence it was made as ("" when not used)
    };
    struct Slot {
        std::vector<Entry> history;
        int at = -1;
        int reasonsFor = -1;  // the entry Not this turned down, while its reasons are offered
    };
    std::vector<ideas::Idea> onScreen(int except = -1) const;
    void showSlot(int slot);
    void equalise();
    bool valid(int slot) const { return slot >= 0 && slot < int(slots_.size()); }
    void added(Slot& s, ideas::Idea idea);  // a new idea after the newest, shown
    // The asynchronous source's asks.
    enum class AskFor { Fill, NotThis, Adjust };
    struct Wanted {
        int slot = 0;
        AskFor kind = AskFor::Fill;
        std::optional<ideas::Idea> from;
        ideas::Settings settings;
        int token = 0;
        QByteArray material;  // what the project was when asked
        uint64_t generation = 0;  // and which project (EditorState::projectGeneration)
    };
    void want(Wanted w);
    void pump();
    void answered(int token, std::optional<ideas::Idea> idea);
    void stopAsking(bool again);

    EditorState* state_;
    PlaybackController* program_;
    std::function<void()> restoreProgram_;
    Source source_;
    std::vector<Slot> slots_;
    std::vector<IdeaCard*> cards_;
    QLabel* empty_ = nullptr;
    int previewSlot_ = -1;
    bool stale_ = false;  // (refreshed when next shown: ideas are only made while the panel shows)
    QByteArray triedFor_;  // the media (and what is known of them) and the cut when filling last left a card empty
    std::optional<Wanted> asking_;
    std::deque<Wanted> wanted_;
    int askToken_ = 0;
};

// One card (its controls are found by their object names: ideaBack, ideaForward, ideaPosition, ideaTitle, ideaWhy,
// ideaThumbs, ideaPlay, ideaUse, ideaNotThis, ideaAdjust, ideaReasons and its buttons, ideaAdjustBox with ideaLength,
// ideaPace, ideaMusic and ideaAdjustGo, ideaStatus).
class IdeaCard : public QFrame {
    Q_OBJECT
public:
    IdeaCard(IdeasPanel* panel, int slot, QWidget* parent);
    int slot() const { return slot_; }
    // The settings the Adjust controls hold (the idea's own until the editor changes one).
    ideas::Settings adjustSettings() const;

protected:
    void keyPressEvent(QKeyEvent* e) override;

private:
    friend class IdeasPanel;
    void present(const IdeasPanel::Entry* entry, int at, int count, bool reasons, bool previewing, bool waiting);
    void drawThumbs();
    void adjustChanged();

    IdeasPanel* panel_;
    int slot_;
    std::optional<ideas::Idea> idea_;
    QToolButton* back_ = nullptr;
    QToolButton* forward_ = nullptr;
    QLabel* position_ = nullptr;
    QLabel* title_ = nullptr;
    QLabel* why_ = nullptr;
    QLabel* thumbs_ = nullptr;
    QPushButton* play_ = nullptr;
    QPushButton* use_ = nullptr;
    QPushButton* notThis_ = nullptr;
    QPushButton* adjust_ = nullptr;
    QWidget* reasons_ = nullptr;
    std::vector<QPushButton*> reasonButtons_;
    QWidget* adjustBox_ = nullptr;
    QComboBox* length_ = nullptr;
    QComboBox* pace_ = nullptr;
    QComboBox* music_ = nullptr;
    QPushButton* adjustGo_ = nullptr;
    QLabel* status_ = nullptr;
};

}  // namespace montage
