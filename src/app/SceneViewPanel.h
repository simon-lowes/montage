// Montage — the 3D Scene View: the sequence's 3D scene at the playhead seen from a free camera (render/SceneView3D.h):
// the points and camera path the 3D Camera Tracker solved and the camera now, the 3D Layers' cards, models, splats'
// boxes, 3D titles in the scene, the lights of cards and models, and the scene's Camera clip. Drag on empty space to
// orbit, with the middle button or Alt to pan, and the wheel to come nearer; Frame All aims at everything. Click an
// item to select its clip (the Inspector shows it); drag it to move it in the plane facing the view (with Shift held,
// along the ground), its Position (a light: its direction, height and distance) changed as the Inspector changes it,
// the whole drag one undo step. One world is shown at a time: the scene's camera, a solve, or a file's camera.
#pragma once

#include <QPointF>
#include <QString>
#include <QWidget>

#include <array>
#include <string>

#include "render/SceneView3D.h"

class QComboBox;
class QLabel;

namespace montage {

class EditorState;
class SceneViewCanvas;

class SceneViewPanel : public QWidget {
    Q_OBJECT
public:
    explicit SceneViewPanel(EditorState* state, QWidget* parent = nullptr);

    // What is shown (at the playhead), the world shown and the free camera looking at it.
    const SceneView3D& view() const { return view_; }
    std::string world() const { return view_.world; }
    void setWorld(const std::string& world);
    SceneOrbit& orbit() { return orbit_; }
    void frameAll();
    // The view's camera on the canvas, and where a world point is drawn there (false: behind it).
    ModelCamera viewCamera() const;
    bool projected(const std::array<double, 3>& at, QPointF& out) const;
    QWidget* canvas() const;

    // Picks the item drawn at a point of the canvas (-1: none), selecting its clip.
    int pick(const QPointF& at);
    // Moves item `index`'s handle to `to` (the world), as one undo step.
    bool moveItem(int index, const std::array<double, 3>& to);

private:
    friend class SceneViewCanvas;
    void sync();
    void fillWorlds();
    // A drag of item `index` from its press: its parameters set from the sequence as it was when the drag began.
    void beginDrag(int index);
    bool dragTo(const std::array<double, 3>& to);
    void endDrag(bool commit);

    EditorState* state_;
    SceneViewCanvas* canvas_ = nullptr;
    QComboBox* worlds_ = nullptr;
    QLabel* status_ = nullptr;
    SceneView3D view_;
    SceneOrbit orbit_;
    std::string wanted_;  // the world chosen (kept while it holds nothing at the playhead)
    bool framed_ = false;
    int dragging_ = -1;
    SceneViewItem dragItem_;
};

}  // namespace montage
