// Montage — the 3D Scene View (app/SceneViewPanel.h).
#include "SceneViewPanel.h"

#include <QComboBox>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

#include "EditorState.h"
#include "core/EditOps.h"

namespace montage {

namespace {

const QColor kGround(30, 32, 36);
const QColor kPoint(200, 200, 200);
const QColor kPath(240, 150, 40);
const QColor kCamera(90, 160, 255);
const QColor kCard(70, 210, 220);
const QColor kModel(110, 210, 110);
const QColor kSplats(190, 130, 240);
const QColor kTitle(235, 215, 90);
const QColor kLight(255, 190, 70);
const QColor kPicked(255, 255, 255);

QColor itemColor(const SceneViewItem& it) {
    switch (it.kind) {
        case SceneViewItem::Kind::Card: return kCard;
        case SceneViewItem::Kind::Model: return kModel;
        case SceneViewItem::Kind::Splats: return kSplats;
        case SceneViewItem::Kind::Title: return kTitle;
        case SceneViewItem::Kind::Light: return kLight;
        case SceneViewItem::Kind::Camera: return kCamera;
    }
    return kCard;
}

}  // namespace

class SceneViewCanvas : public QWidget {
public:
    explicit SceneViewCanvas(SceneViewPanel* panel) : QWidget(panel), panel_(panel) {
        setMinimumSize(200, 150);
        setFocusPolicy(Qt::ClickFocus);
        setMouseTracking(false);
    }

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent* e) override {
        last_ = e->position();
        if (e->button() == Qt::MiddleButton || (e->button() == Qt::LeftButton && (e->modifiers() & Qt::AltModifier))) {
            mode_ = Mode::Pan;
            return;
        }
        if (e->button() != Qt::LeftButton) return;
        const int i = panel_->pick(e->position());
        if (i >= 0 && panel_->view_.items[size_t(i)].movable) {
            mode_ = Mode::Drag;
            press_ = e->position();
            camera_ = panel_->viewCamera();
            panel_->beginDrag(i);
        } else {
            mode_ = i >= 0 ? Mode::None : Mode::Orbit;
        }
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        const QPointF d = e->position() - last_;
        last_ = e->position();
        if (mode_ == Mode::Orbit) {
            SceneOrbit& o = panel_->orbit_;
            o.yaw -= d.x() * 0.01;
            o.pitch = std::clamp(o.pitch + d.y() * 0.01, -1.55, 1.55);
            update();
        } else if (mode_ == Mode::Pan) {
            panel_->orbit_.pan(d.x(), d.y(), height());
            update();
        } else if (mode_ == Mode::Drag) {
            // From where it was pressed to here, in the plane through its handle facing the view (Shift: level).
            const bool level = e->modifiers() & Qt::ShiftModifier;
            const std::array<double, 3> at = panel_->dragItem_.at;
            std::array<double, 3> from, to;
            if (sceneViewDragPoint(camera_, press_.x(), press_.y(), at, level, from) &&
                sceneViewDragPoint(camera_, e->position().x(), e->position().y(), at, level, to))
                panel_->dragTo({at[0] + to[0] - from[0], at[1] + to[1] - from[1], at[2] + to[2] - from[2]});
        }
    }
    void mouseReleaseEvent(QMouseEvent*) override {
        if (mode_ == Mode::Drag) panel_->endDrag(true);
        mode_ = Mode::None;
    }
    void wheelEvent(QWheelEvent* e) override {
        const double steps = e->angleDelta().y() / 120.0;
        panel_->orbit_.distance *= std::pow(0.85, steps);
        update();
    }
    void keyPressEvent(QKeyEvent* e) override {
        if (e->key() == Qt::Key_Escape && mode_ == Mode::Drag) {
            panel_->endDrag(false);
            mode_ = Mode::None;
            return;
        }
        if (e->key() == Qt::Key_F) {
            panel_->frameAll();
            return;
        }
        QWidget::keyPressEvent(e);
    }

private:
    enum class Mode { None, Orbit, Pan, Drag };
    SceneViewPanel* panel_;
    Mode mode_ = Mode::None;
    QPointF last_, press_;
    ModelCamera camera_;
};

void SceneViewCanvas::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), kGround);
    const SceneView3D& v = panel_->view_;
    const ModelCamera cam = panel_->viewCamera();
    auto seen = [&](const std::array<double, 3>& q, QPointF& out) {
        double x, y;
        if (!cam.project(q, x, y)) return false;
        out = {x, y};
        return true;
    };
    auto line = [&](const std::array<double, 3>& a, const std::array<double, 3>& b) {
        QPointF pa, pb;
        if (seen(a, pa) && seen(b, pb)) p.drawLine(pa, pb);
    };
    const double size = v.bounded ? std::max({v.hi[0] - v.lo[0], v.hi[1] - v.lo[1], v.hi[2] - v.lo[2], 1e-6}) : 1;

    // The world's axes at its origin (x red, y green, z blue).
    p.setRenderHint(QPainter::Antialiasing, true);
    const double axis = size * 0.08;
    const QColor axes[3] = {QColor(200, 70, 70), QColor(70, 180, 70), QColor(70, 110, 220)};
    for (int a = 0; a < 3; ++a) {
        std::array<double, 3> end{0, 0, 0};
        end[size_t(a)] = axis;
        p.setPen(QPen(axes[a], 1));
        line({0, 0, 0}, end);
    }

    // The solve's points (squares, without smoothing so each is where it falls) and its camera's path.
    p.setRenderHint(QPainter::Antialiasing, false);
    for (const auto& q : v.points) {
        QPointF at;
        if (seen(q, at)) p.fillRect(QRectF(std::floor(at.x()) - 1, std::floor(at.y()) - 1, 3, 3), kPoint);
    }
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(kPath, 1.5));
    for (size_t i = 1; i < v.path.size(); ++i) line(v.path[i - 1], v.path[i]);

    // A camera as a pyramid from its place to its picture's corners (at a twentieth of the scene's size).
    auto drawCamera = [&](const ModelCamera& c, double w, double h, const QColor& color, bool picked) {
        p.setPen(QPen(picked ? kPicked : color, picked ? 2.5 : 1.5));
        const double depth = size * 0.05;
        std::array<std::array<double, 3>, 4> corner;
        const double px[4] = {0, w, w, 0}, py[4] = {0, 0, h, h};
        for (int k = 0; k < 4; ++k) {
            const std::array<double, 3> d = c.ray(px[k], py[k]);
            // (the ray's length along the view is 1)
            for (size_t a = 0; a < 3; ++a) corner[size_t(k)][a] = c.C[a] + d[a] * depth;
        }
        for (int k = 0; k < 4; ++k) line(c.C, corner[size_t(k)]), line(corner[size_t(k)], corner[size_t((k + 1) % 4)]);
    };
    if (v.haveCamera && v.world.rfind("solve:", 0) == 0) drawCamera(v.camera, v.pictureWidth, v.pictureHeight, kCamera, false);
    if (v.pathNow >= 0) {
        QPointF at;
        if (seen(v.path[size_t(v.pathNow)], at)) {
            p.setBrush(kPath);
            p.setPen(Qt::NoPen);
            p.drawEllipse(at, 4, 4);
            p.setBrush(Qt::NoBrush);
        }
    }

    // The items, the selected clip's brighter.
    const std::vector<Id>& selected = panel_->state_->selectedClips();
    for (const SceneViewItem& it : v.items) {
        const bool picked = std::find(selected.begin(), selected.end(), it.clip) != selected.end();
        const QColor color = itemColor(it);
        p.setPen(QPen(picked ? kPicked : color, picked ? 2.5 : 1.5));
        const auto& c = it.corners;
        if (c.size() == 4) {
            for (size_t k = 0; k < 4; ++k) line(c[k], c[(k + 1) % 4]);
            line(c[0], c[2]);  // (its top left to bottom right: which way round it faces)
        } else if (c.size() == 8) {
            for (int a = 0; a < 8; ++a)
                for (int bit = 1; bit < 8; bit <<= 1)
                    if (!(a & bit)) line(c[size_t(a)], c[size_t(a | bit)]);
        }
        if (it.kind == SceneViewItem::Kind::Camera) drawCamera(it.camera, it.pictureWidth, it.pictureHeight, color, picked);
        if (it.kind == SceneViewItem::Kind::Light) {
            p.setPen(QPen(picked ? kPicked : color, 1, Qt::DashLine));
            line(it.at, it.lightMid);
        }
        QPointF at;
        if (seen(it.at, at)) {
            p.setPen(Qt::NoPen);
            p.setBrush(picked ? kPicked : color);
            const double r = it.kind == SceneViewItem::Kind::Light ? 6 : 4;
            p.drawEllipse(at, r, r);
            p.setBrush(Qt::NoBrush);
        }
    }
}

SceneViewPanel::SceneViewPanel(EditorState* state, QWidget* parent) : QWidget(parent), state_(state) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(2);
    auto* bar = new QHBoxLayout;
    bar->setContentsMargins(4, 2, 4, 0);
    worlds_ = new QComboBox(this);
    worlds_->setToolTip(tr("What is seen through the same kind of camera is in one scene: the scene's camera, a solve, or a file's camera"));
    connect(worlds_, &QComboBox::activated, this, [this](int i) {
        if (i >= 0) setWorld(worlds_->itemData(i).toString().toStdString());
    });
    auto* frame = new QToolButton(this);
    frame->setText(tr("Frame all"));
    frame->setToolTip(tr("Aim the view at everything in the scene (F)"));
    connect(frame, &QToolButton::clicked, this, &SceneViewPanel::frameAll);
    status_ = new QLabel(this);
    status_->setTextInteractionFlags(Qt::NoTextInteraction);
    bar->addWidget(worlds_);
    bar->addWidget(frame);
    bar->addWidget(status_, 1);
    layout->addLayout(bar);
    canvas_ = new SceneViewCanvas(this);
    canvas_->setToolTip(tr("Drag to orbit, middle-drag or Alt-drag to pan, scroll to zoom; drag an item to move it (Shift: along the ground)"));
    layout->addWidget(canvas_, 1);

    for (auto sig : {&EditorState::projectChanged, &EditorState::selectionChanged, &EditorState::sequenceSwitched})
        connect(state_, sig, this, &SceneViewPanel::sync);
    connect(state_, &EditorState::playheadChanged, this, &SceneViewPanel::sync);
    sync();
}

QWidget* SceneViewPanel::canvas() const { return canvas_; }

ModelCamera SceneViewPanel::viewCamera() const { return orbit_.camera(canvas_->width(), canvas_->height()); }

bool SceneViewPanel::projected(const std::array<double, 3>& at, QPointF& out) const {
    double x, y;
    if (!viewCamera().project(at, x, y)) return false;
    out = {x, y};
    return true;
}

void SceneViewPanel::fillWorlds() {
    const Sequence* s = state_->sequence();
    std::vector<std::string> worlds = s ? sceneViewWorlds(state_->project(), *s, state_->playhead()) : std::vector<std::string>{};
    if (!wanted_.empty() && std::find(worlds.begin(), worlds.end(), wanted_) == worlds.end()) worlds.push_back(wanted_);
    QSignalBlocker block(worlds_);
    worlds_->clear();
    for (const std::string& w : worlds) {
        QString label;
        if (w == "front") {
            label = tr("The scene's camera");
        } else if (w.rfind("solve:", 0) == 0) {
            label = tr("The solve on V%1").arg(std::atoi(w.c_str() + 6) + 1);
        } else {
            label = tr("The camera in %1").arg(QFileInfo(QString::fromStdString(w.substr(5))).fileName());
        }
        worlds_->addItem(label, QString::fromStdString(w));
    }
    const int i = worlds_->findData(QString::fromStdString(view_.world));
    if (i >= 0) worlds_->setCurrentIndex(i);
}

void SceneViewPanel::sync() {
    const Sequence* s = state_->sequence();
    if (!s) {
        view_ = SceneView3D{};
        fillWorlds();
        canvas_->update();
        return;
    }
    const FrameTime t = state_->playhead();
    std::string world = wanted_;
    if (world.empty()) {
        // The first world that holds something; the scene's camera with nothing at all.
        const std::vector<std::string> worlds = sceneViewWorlds(state_->project(), *s, t);
        world = worlds.empty() ? "front" : worlds.front();
    }
    view_ = sceneView3D(state_->project(), *s, t, world);
    if (!framed_ && view_.bounded) {
        orbit_.frame(view_);
        framed_ = true;
    }
    fillWorlds();
    if (view_.items.empty() && view_.points.empty())
        status_->setText(tr("Nothing in 3D here: add a 3D Layer, a 3D Model or a Camera, or solve a camera with the 3D Camera Tracker"));
    else if (!view_.points.empty())
        status_->setText(tr("%n solved point(s)", "", int(view_.points.size())));
    else
        status_->setText(tr("%n item(s)", "", int(view_.items.size())));
    canvas_->update();
}

void SceneViewPanel::setWorld(const std::string& world) {
    wanted_ = world;
    framed_ = false;
    sync();
}

void SceneViewPanel::frameAll() {
    orbit_.frame(view_);
    canvas_->update();
}

int SceneViewPanel::pick(const QPointF& at) {
    const int i = pickSceneViewItem(view_, viewCamera(), at.x(), at.y());
    if (i >= 0) state_->setSelection({view_.items[size_t(i)].clip});
    return i;
}

void SceneViewPanel::beginDrag(int index) {
    if (index < 0 || size_t(index) >= view_.items.size()) return;
    dragging_ = index;
    dragItem_ = view_.items[size_t(index)];
    state_->beginGesture(tr("Move in the 3D scene"));
}

bool SceneViewPanel::dragTo(const std::array<double, 3>& to) {
    if (dragging_ < 0 || !state_->inGesture()) return false;
    const Sequence* base = state_->gestureBase();
    if (!base) return false;
    const FrameTime playhead = state_->playhead();
    std::vector<std::pair<std::string, double>> values;
    std::string why;
    if (!sceneViewMove(state_->project(), *base, playhead, dragItem_, to, values, &why)) {
        status_->setText(tr("It cannot be moved there"));
        return false;
    }
    const Id clip = dragItem_.clip, effect = dragItem_.effect;
    state_->updateGesture([=](Project&, Sequence& s) {
        Clip* c = edit::clipById(s, clip);
        if (!c) return;
        Effect* e = &c->generator;
        if (effect != 0) {
            e = nullptr;
            for (Effect& x : c->effects)
                if (x.id == effect) e = &x;
        }
        if (!e) return;
        // (at the clip's frame under the playhead, as the Inspector sets it)
        const FrameTime lt = std::clamp<FrameTime>(playhead - c->start, 0, std::max<FrameTime>(0, c->duration - 1));
        for (const auto& [n, v] : values) e->params[n].set(lt, v);
    });
    return true;
}

void SceneViewPanel::endDrag(bool commit) {
    if (dragging_ < 0) return;
    dragging_ = -1;
    state_->endGesture(commit);
}

bool SceneViewPanel::moveItem(int index, const std::array<double, 3>& to) {
    if (index < 0 || size_t(index) >= view_.items.size() || !view_.items[size_t(index)].movable) return false;
    beginDrag(index);
    if (!state_->inGesture()) {
        dragging_ = -1;
        return false;
    }
    const bool moved = dragTo(to);
    endDrag(moved);
    return moved;
}

}  // namespace montage
