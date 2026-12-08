// Montage — Simple mode's story row and the selected clip's settings (core/SimpleStory.h).
//
// StoryRow shows the active sequence as rows: titles (V2) above the story (V1's clips as thumbnails in order, each with
// its own sound), music (A2) and voice (A3) below. Drag a story clip to reorder it, drag an edge to trim it, split at the
// playhead, delete (the gap closes); drag a music, voice or title clip along its row, or onto another of its row to
// swap the two; media is added by dropping it on the rows or through addMedia (the media area's Add
// button). There are no buttons between clips. Every change is one undo step through EditorState, made with the same
// edit operations as Full mode.
//
// Clips carrying work Simple cannot show (a grade, a mask, effects, keyframes...) show a small "Edited in Full mode"
// badge and are left as they are. A cut too complex to show as rows opens read-only, with "Make a simple copy" (a new
// sequence Simple can edit; the original is left alone) and "Open in Full mode" (openInFullMode, for the window).
//
// StoryClipSettings is the selected clip's few settings: volume, speed (half, normal, double), fit or fill, a title's
// text, a look, fade in and out, and a cut or dissolve to the next clip. Each writes what Full mode's own control does.
#pragma once

#include <QWidget>
#include <vector>

#include "core/EditOps.h"
#include "core/Model.h"
#include "core/SimpleStory.h"
#include "core/StarterPack.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QScrollArea;
class QSlider;
class QToolButton;

namespace montage {

class EditorState;
class StoryCanvas;

class StoryRow : public QWidget {
    Q_OBJECT
public:
    explicit StoryRow(EditorState* state, QWidget* parent = nullptr);

    // The rows as shown now.
    simple::Story story() const { return story_; }
    // The cut is too complex to show as rows: shown read-only, and why ("" when it is not).
    bool readOnly() const { return !complex_.isEmpty(); }
    QString complexReason() const { return complex_; }
    // The painted rows (for keyboard focus and tests), and where a clip is drawn on them.
    QWidget* canvas() const;
    QRect clipRect(Id clip) const;
    // Pixels per second of the rows (Ctrl+wheel changes it).
    double pixelsPerSecond() const { return pps_; }
    void setPixelsPerSecond(double pps);

public slots:
    // Media added: pictures and videos (with their sound) to the end of the story, sound alone to the end of the music
    // row. One undo step; false when nothing was added.
    bool addMedia(const std::vector<Id>& media);
    // The same before story clip `index` (a drop between clips).
    bool addMediaAt(const std::vector<Id>& media, int index);
    bool splitAtPlayhead();
    bool deleteSelected();
    bool addTitle();
    // A title in a starter pack style (StarterPackMenu::titleChosen) at the playhead, on the titles row.
    bool addTitleStyle(const starter::TitleStyle& style);
    bool moveClip(Id clip, int index);
    bool trimClip(Id clip, edit::Edge edge, FrameTime delta);
    bool moveOnRow(Id clip, FrameTime delta);
    // Two clips of the music, voice or titles row change places (one dragged onto the other).
    bool swapOnRow(Id clip, Id other);
    // A new sequence made from this one that Simple can edit, opened; the original is left as it was.
    bool makeSimpleCopy();

signals:
    // "Open in Full mode" on a cut too complex to show simply: the window switches to Full.
    void openInFullMode();

private:
    friend class StoryCanvas;
    void refresh();
    EditorState* state_;
    simple::Story story_;
    QString complex_;
    double pps_ = 24;
    QWidget* complexBar_ = nullptr;
    QLabel* complexText_ = nullptr;
    QPushButton* copyButton_ = nullptr;
    QPushButton* fullButton_ = nullptr;
    QToolButton* splitButton_ = nullptr;
    QToolButton* deleteButton_ = nullptr;
    QToolButton* titleButton_ = nullptr;
    QScrollArea* scroll_ = nullptr;
    StoryCanvas* canvas_ = nullptr;
};

class StoryClipSettings : public QWidget {
    Q_OBJECT
public:
    explicit StoryClipSettings(EditorState* state, QWidget* parent = nullptr);
    // The clip whose settings are shown (0: none; the panel then says to pick one).
    Id clip() const { return clip_; }

private:
    void refresh();
    template <class F>
    void change(const QString& label, F&& fn);
    EditorState* state_;
    Id clip_ = 0;
    QLabel* heading_ = nullptr;
    QLabel* badge_ = nullptr;
    QWidget* form_ = nullptr;
    QSlider* volume_ = nullptr;
    QLabel* volumeText_ = nullptr;
    QComboBox* speed_ = nullptr;
    QComboBox* fit_ = nullptr;
    QLineEdit* text_ = nullptr;
    QComboBox* look_ = nullptr;
    QCheckBox* fadeIn_ = nullptr;
    QCheckBox* fadeOut_ = nullptr;
    QComboBox* toNext_ = nullptr;
    std::vector<QWidget*> rows_;  // each control's row (label and control), shown for the clips it applies to
};

}  // namespace montage
