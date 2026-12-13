// Montage — the Nodes panel: the selected picture clip's colour nodes (core/GradeGraph.h), or its colour group's pre- or
// post-clip grade's (the target above the graph). The picture comes in on the left and the output leaves on the right;
// correctors, parallel and layer mixers, key mixers, splitters and combiners, compound nodes and mattes between them,
// joined by picture (green) and key (blue) links, each node showing its picture. Click a node to see only its effects in
// the Inspector (Ctrl+click picks several); drag it to move it; drag from an output's dot to an input's to link them
// (right-click a link to take it away; a key into the output's lower dot is the clip's alpha); Delete removes the picked
// node. The toolbar and the context menu add nodes after the picked one (Alt+S serial, Alt+P parallel, Alt+L layer,
// Alt+O outside, a splitter and combiner), keep the picked nodes as one compound node (double-click opens it, Up goes
// back), save a compound to use in other clips, add a matte from the bin, switch one off (Ctrl+D), share it with other
// clips, use a shared one, and flatten the graph back into an effect stack. Each change is one undo step.
#pragma once

#include <QImage>
#include <QPointF>
#include <QWidget>
#include <atomic>
#include <map>
#include <memory>
#include <set>

#include "core/GradeGraph.h"

class QComboBox;
class QMenu;
class QTimer;
class QToolButton;

namespace montage {

class EditorState;
class GradeNodeCanvas;

class GradeNodePanel : public QWidget {
    Q_OBJECT
public:
    explicit GradeNodePanel(EditorState* state, QWidget* parent = nullptr);

    // Whose graph is shown: the clip's own, or its colour group's pre- or post-clip grade.
    enum class Target { Clip, GroupPre, GroupPost };
    Target target() const { return target_; }
    // (a group's when the clip is in one; else the clip's)
    void setTarget(Target t);

    // The clip shown (the Inspector's picture clip), or 0.
    Id clip() const;
    // The id the edits take: the clip's, or its group's (pre-clip) or the group's post-clip id.
    Id owner() const;
    // The whole graph shown and its effects (null without a clip), and the compound opened in it (0: none).
    const GradeGraph* graph() const;
    const std::vector<Effect>* effects() const;
    int openCompound() const { return scope_; }
    const GradeGraph* shownGraph() const;
    int selectedNode() const;
    void selectNode(int key);
    // Ctrl+click: `key` picked as well as (or no longer with) the others.
    void togglePicked(int key);
    std::set<int> pickedNodes() const;
    // The edits, on the shown graph, each one undo step; a new node is picked.
    bool convert();
    bool addNode(edit::NodeHow how);
    bool addSplitter(const QString& channels);  // "rgb" or "ycbcr"
    bool addKeyMixer();  // the picked corrector's key input fed by a key mixer joining its current key
    bool makeCompound();  // the picked nodes as one
    bool openCompound(int key);
    bool closeCompound();  // up one level
    bool expandSelected();
    bool saveSelectedCompound(const QString& name, const QString& path = {});
    bool insertCompound(const QString& path);
    bool addMatte(Id media, const QString& channel = QStringLiteral("luma"));  // into the picked corrector's key
    bool setAlphaFromSelected(bool on);  // the picked node's key as the clip's alpha, or the clip's own alpha again
    bool removeSelected();
    bool connectNodes(const GradeLink& link);
    bool disconnectInput(int to, int input);
    bool setSelectedEnabled(bool on);
    bool toggleSelected();
    bool renameSelected(const QString& label);
    bool moveNode(int key, double x, double y);
    bool shareSelected(const QString& name);
    bool useShared(Id shared);
    bool unshareSelected();
    bool flatten();
    // Where saved compound nodes are kept.
    static QString compoundsFolder();

    // Each node's picture as last drawn (in the background after each change, and when the playhead has moved to another
    // frame of the clip and stayed there a moment), and whether a drawing is under way.
    const std::map<int, QImage>& thumbnails() const { return thumbs_; }
    bool thumbnailsPending() const { return thumbsPending_; }

    // Where things are drawn in the canvas, for tests and the mouse: a node's centre, and a port (output or input
    // `input`; `key`: a corrector's key; a splitter's outputs by `input`).
    QPointF nodeCentre(int key) const;
    QPointF portPoint(int node, bool output, int input, bool key = false) const;
    QWidget* canvas() const;

private:
    void sync();
    void requestThumbnails();
    // The clip's frame the thumbnails are of at the playhead (it clamped into the clip, as they are drawn), or -1.
    FrameTime thumbnailFrame() const;
    EditorState* state_;
    GradeNodeCanvas* canvas_ = nullptr;
    QComboBox* targetBox_ = nullptr;
    QToolButton* convert_ = nullptr;
    QToolButton* serial_ = nullptr;
    QToolButton* parallel_ = nullptr;
    QToolButton* layer_ = nullptr;
    QToolButton* outside_ = nullptr;
    QToolButton* splitter_ = nullptr;
    QToolButton* compound_ = nullptr;
    QToolButton* up_ = nullptr;
    QToolButton* matte_ = nullptr;
    QToolButton* remove_ = nullptr;
    QToolButton* share_ = nullptr;
    QToolButton* shared_ = nullptr;  // Use Shared, a menu of the sequence's shared nodes
    QToolButton* flatten_ = nullptr;
    QMenu* sharedMenu_ = nullptr;
    QMenu* matteMenu_ = nullptr;
    QMenu* compoundMenu_ = nullptr;
    Target target_ = Target::Clip;
    int scope_ = 0;
    int groupPicked_ = 0;  // (a group's picked node; a clip's is the editor's)
    std::set<int> picked_;
    Id shownOwner_ = 0;
    std::map<int, QImage> thumbs_;
    bool thumbsPending_ = false;
    QTimer* thumbTimer_ = nullptr;
    QTimer* playheadTimer_ = nullptr;  // (the playhead still for a moment: the thumbnails drawn there)
    FrameTime thumbsAt_ = -1;          // the clip's frame the thumbnails were last asked for at
    std::shared_ptr<std::atomic<int>> thumbGeneration_;
    friend class GradeNodeCanvas;
};

}  // namespace montage
