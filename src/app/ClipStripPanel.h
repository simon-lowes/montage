// Montage — the colour page's clip strip and lightbox: every picture clip of the sequence in timeline order as a graded thumbnail (its own track alone, at
// its middle frame), numbered, with its timecode and name. Clicking one selects it and parks on it; the clip under the
// playhead is marked. Lightbox shows them as a grid of larger thumbnails to judge a scene's grades together. Groups
// shows the colour groups as rows (core/ColorGroups.h: scene groups holding angle groups holding clips): Group Shots
// makes them (render/ShotGroups.h) at the sensitivity set beside it; rows can be split, joined, locked and dragged into.
// A filter narrows the strip (graded or not, flagged with a colour label, one label, one colour group); graded clips are
// marked. In the lightbox a thumbnail dragged before another moves its clip there along its track.
// It follows the project while it is in sight, and catches up when it comes into sight; an edit changes only the rows it
// changed, and thumbnails are drawn for the clips in sight and a few to either side.
#pragma once

#include <QCache>
#include <QHash>
#include <QIcon>
#include <QImage>
#include <QSet>
#include <QWidget>
#include <atomic>
#include <deque>
#include <memory>
#include <vector>

#include "core/Model.h"

class QComboBox;
class QListWidget;
class QSlider;
class QTimer;
class QToolButton;
class QTreeWidget;
class QWidget;

namespace montage {

class EditorState;

class ClipStripPanel : public QWidget {
    Q_OBJECT
public:
    explicit ClipStripPanel(EditorState* state, QWidget* parent = nullptr);

    void setLightbox(bool on);
    bool lightbox() const;
    // The clips shown, in order (those the filter lets through).
    std::vector<Id> clips() const;
    // The filter: "all", "graded", "ungraded", "flagged", "label:<n>" or "group:<id>" (a colour group and the groups
    // in it); one not offered (a group gone) shows all.
    void setFilter(const QString& key);
    QString filter() const;
    QStringList filters() const;  // those offered now
    // Whether the strip marks the clip as graded.
    bool markedGraded(Id clip) const;
    // Moves `clip` to just before `before` on their track (0: after the last clip there), as dragging it in the
    // lightbox does: one undo step; false with a message when they are on different tracks.
    bool reorder(Id clip, Id before);
    // Thumbnails still being drawn.
    int pending() const { return int(drawing_.size()); }
    // Lists the clips again now (it also does so shortly after each change).
    void rebuild();

    // The colour groups as rows.
    void setGroupsShown(bool on);
    bool groupsShown() const;
    QTreeWidget* groupTree() const { return tree_; }
    double sensitivity() const;
    // On the rows selected: the clips split off into a group of their own, the groups joined into the first, the
    // groups locked or unlocked. Whether anything changed.
    bool splitSelected();
    bool joinSelected();
    bool lockSelected(bool locked);
    // Clips or groups dragged onto a group's row (0: onto Not Grouped, out of their groups).
    bool moveInto(const std::vector<Id>& items, Id group);

signals:
    void groupShotsRequested(double sensitivity);

protected:
    void paintEvent(QPaintEvent* e) override;

private:
    struct Row {
        Id id = 0;
        int number = 0, track = 0;
        FrameTime start = 0;
        bool graded = false;
        std::string name;
        QString shown;  // what its thumbnail shows (keyOf), "" while it has none
        bool sameText(const Row& o) const { return number == o.number && track == o.track && start == o.start && graded == o.graded && name == o.name; }
    };
    bool inSight() const;
    void ensureListed() const;  // lists the clips again where the project has changed since
    void writeRow(int row);     // its text
    void setThumbnail(int row, const QString& key, const QImage& image);
    QString keyOf(const Sequence& s, const Clip& c, int track) const;
    void requestThumbnails();
    void markCurrent(bool scroll = false);  // (scrolls to it when it changes, or when asked to)
    void rebuildGroups();
    std::vector<Id> selectedRows(int kind) const;  // the ids of the selected rows of a kind (0 clip, 1 group)

    EditorState* state_;
    void rebuildFilters();
    QListWidget* list_;
    QComboBox* filter_;
    QToolButton* lightbox_;
    QToolButton* groups_;
    QWidget* groupBar_;
    QSlider* sensitivity_;
    QTreeWidget* tree_;
    QTimer* later_ = nullptr;     // lists the clips again shortly after a change
    QTimer* scrolled_ = nullptr;  // asks for the thumbnails that have come into sight
    bool thumbsWanted_ = false;  // asked for while out of sight: drawn when next in sight
    bool stale_ = true;
    std::vector<Row> rows_;  // as listed
    QIcon blank_;            // shown while it has no thumbnail
    QHash<Id, int> rowOf_;
    double fps_ = 0;
    QCache<QString, QImage> thumbs_;               // by what they show; those not looked at for longest go first
    std::deque<Id> withThumbnail_;                 // the rows given one, the longest ago first
    QSet<QString> drawing_;                        // the thumbnails being drawn
    QHash<QString, std::vector<Id>> waiting_;      // and the clips each is for
    std::shared_ptr<std::atomic<int>> generation_ = std::make_shared<std::atomic<int>>(0);  // (read by the renders)
};

}  // namespace montage
