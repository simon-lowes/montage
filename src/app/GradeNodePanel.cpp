#include "GradeNodePanel.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtConcurrent>
#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>

#include "EditorState.h"
#include "FlowLayout.h"
#include "Language.h"
#include "Theme.h"
#include "core/ColorGroups.h"
#include "core/EditOps.h"
#include "core/Effects.h"
#include "render/GradeGraph.h"

namespace montage {

namespace {

constexpr double kNodeW = 120, kNodeH = 54, kThumbH = 46, kEndW = 76, kEndH = 40, kPortR = 6;
constexpr int kThumbWidth = 128;
const QColor kPictureLink{0x5c, 0xc8, 0x6e};
const QColor kKeyLink{0x4d, 0x9b, 0xff};

// A port: a node's (0: the picture coming in as an output, the graph's output as an input) output or input.
struct Port {
    int node = 0;
    bool output = false;
    int input = 0;     // an input's number (an output's: which of a splitter's pictures)
    bool key = false;  // carries a key (a corrector's or compound's key output, a key input, a key mixer's or matte's)
};

// The graph and effects of `owner` (a clip, a group's pre-clip id or its post-clip id) in `s`.
std::pair<const GradeGraph*, const std::vector<Effect>*> ownerGraph(const Sequence& s, Id owner) {
    if (!owner) return {nullptr, nullptr};
    if (const Clip* c = edit::clipById(s, owner)) return {&c->grade, &c->effects};
    for (const ColorGroup& g : s.colorGroups) {
        if (g.id == owner) return {&g.preGrade, &g.pre};
        if (g.postId == owner) return {&g.postGrade, &g.post};
    }
    return {nullptr, nullptr};
}

}  // namespace

// The graph drawn (the opened compound's inside, or the whole): nodes at their places (graph units, scaled to fit), links
// as curves.
class GradeNodeCanvas : public QWidget {
public:
    GradeNodeCanvas(GradeNodePanel* panel, EditorState* state) : QWidget(panel), panel_(panel), state_(state) {
        setFocusPolicy(Qt::ClickFocus);
        setMouseTracking(true);
        setMinimumSize(200, 90);
    }

    const GradeGraph* graph() const { return panel_->shownGraph(); }
    bool inside() const { return panel_->openCompound() != 0; }

    // A node's box in graph units (0: the picture's, -1: the output's).
    QRectF box(int key) const {
        const GradeGraph* gp = graph();
        if (!gp) return {};
        const GradeGraph& g = *gp;
        double minX = 0, maxX = 0, sumY = 0;
        bool first = true;
        for (const GradeNode& n : g.nodes) {
            minX = first ? n.x : std::min(minX, n.x);
            maxX = first ? n.x : std::max(maxX, n.x);
            sumY += n.y;
            first = false;
        }
        const double midY = g.nodes.empty() ? 0 : sumY / double(g.nodes.size());
        if (key == 0) return {minX - 160 - kEndW + kNodeW, midY + (kNodeH - kEndH) / 2, kEndW, kEndH};
        if (key == -1) return {maxX + 160, midY + (kNodeH - kEndH) / 2, kEndW, kEndH};
        const GradeNode* n = findGradeNode(g, key);
        if (!n) return {};
        const int rows = n->kind == "corrector" || n->kind == "compound" ? 2 : n->kind == "splitter" || n->kind == "combiner" ? 3
                       : n->kind == "matte" ? 1 : inputCount(*n) + 1;
        const double thumb = panel_->thumbs_.count(key) ? kThumbH : 0;
        return {n->x, n->y, kNodeW, std::max(kNodeH, 16.0 * (rows + 1)) + thumb};
    }

    // How many inputs feed a mixer.
    int inputCount(const GradeNode& n) const {
        int count = 0;
        for (const GradeLink& l : graph()->links)
            if (l.to == n.key) count = std::max(count, l.input + 1);
        return count;
    }

    // The ports of a node (0: the picture; -1: the output), in graph units.
    std::vector<std::pair<Port, QPointF>> ports(int key) const {
        std::vector<std::pair<Port, QPointF>> out;
        const QRectF r = box(key);
        if (key == 0) return {{Port{0, true, 0, false}, {r.right(), r.center().y()}}};
        if (key == -1) {
            out.push_back({Port{0, false, 0, false}, {r.left(), inside() ? r.center().y() : r.top() + r.height() * 0.35}});
            if (!inside()) out.push_back({Port{0, false, 1, true}, {r.left(), r.top() + r.height() * 0.78}});  // (the alpha)
            return out;
        }
        const GradeNode* n = findGradeNode(*graph(), key);
        if (!n) return out;
        const double h = r.height() - (panel_->thumbs_.count(key) ? kThumbH : 0);  // (the ports beside the title)
        auto at = [&](double f) { return r.top() + h * f; };
        if (n->kind == "corrector" || n->kind == "compound") {
            out.push_back({Port{key, false, 0, false}, {r.left(), at(0.35)}});
            if (n->kind == "corrector") out.push_back({Port{key, false, 1, true}, {r.left(), at(0.78)}});
            out.push_back({Port{key, true, 0, false}, {r.right(), at(0.35)}});
            out.push_back({Port{key, true, 0, true}, {r.right(), at(0.78)}});
            return out;
        }
        if (n->kind == "splitter" || n->kind == "combiner") {
            const bool split = n->kind == "splitter";
            if (split) out.push_back({Port{key, false, 0, false}, {r.left(), at(0.5)}});
            for (int i = 0; i < 3; ++i) out.push_back({Port{key, split, i, false}, {split ? r.right() : r.left(), at((i + 1) / 4.0)}});
            if (!split) out.push_back({Port{key, true, 0, false}, {r.right(), at(0.5)}});
            return out;
        }
        if (n->kind == "matte") return {{Port{key, true, 0, true}, {r.right(), at(0.5)}}};
        const int ins = inputCount(*n) + 1;  // (one free)
        const bool keys = n->kind == "key_mixer";
        for (int i = 0; i < ins; ++i) out.push_back({Port{key, false, i, keys}, {r.left(), at(double(i + 1) / (ins + 1))}});
        out.push_back({Port{key, true, 0, keys}, {r.right(), at(0.5)}});
        return out;
    }

    QPointF toView(QPointF g) const { return (g - origin_) * scale_ + QPointF(margin_, margin_); }
    QPointF toGraph(QPointF v) const { return (v - QPointF(margin_, margin_)) / scale_ + origin_; }
    QRectF toView(const QRectF& r) const { return {toView(r.topLeft()), toView(r.bottomRight())}; }

    // Fits everything in the widget (never larger than drawn at 1:1).
    void fit() {
        const GradeGraph* g = graph();
        if (!g || g->empty()) return;
        QRectF all = box(0).united(box(-1));
        for (const GradeNode& n : g->nodes) all = all.united(box(n.key));
        origin_ = all.topLeft();
        const double sx = (width() - 2 * margin_) / std::max(1.0, all.width()), sy = (height() - 2 * margin_) / std::max(1.0, all.height());
        scale_ = std::clamp(std::min(sx, sy), 0.3, 1.0);
    }

    std::vector<int> keys() const {
        std::vector<int> k;
        if (const GradeGraph* g = graph())
            for (const GradeNode& n : g->nodes) k.push_back(n.key);
        return k;
    }

    std::optional<Port> portAt(QPointF v) const {
        std::vector<int> all = keys();
        all.push_back(0);
        all.push_back(-1);
        for (int k : all)
            for (const auto& [port, at] : ports(k))
                if (QLineF(toView(at), v).length() <= kPortR + 3) return port;
        return std::nullopt;
    }

    // The node under a point (0: none; the picture and output are not nodes).
    int nodeAt(QPointF v) const {
        const std::vector<int> all = keys();
        for (auto it = all.rbegin(); it != all.rend(); ++it)
            if (toView(box(*it)).contains(v)) return *it;
        return 0;
    }

    QPointF portView(const Port& p) const {
        const int boxKey = p.node ? p.node : (p.output ? 0 : -1);
        for (const auto& [port, at] : ports(boxKey))
            if (port.output == p.output && port.input == p.input && port.key == p.key) return toView(at);
        return {};
    }

    QPainterPath linkPath(const GradeLink& l) const {
        // (a mixer has one output, whatever it gives; a key mixer's and a matte's is a key)
        const GradeNode* from = l.from ? findGradeNode(*graph(), l.from) : nullptr;
        const bool keyOut = from && givesKeyOnly(*from) ? true : l.key && (!from || !isGradeMixer(*from));
        const QPointF a = portView(Port{l.from, true, l.output, keyOut});
        const QPointF b = portView(Port{l.to, false, l.input, l.key});
        QPainterPath path(a);
        const double dx = std::max(30.0, std::abs(b.x() - a.x()) / 2);
        path.cubicTo(a + QPointF(dx, 0), b - QPointF(dx, 0), b);
        return path;
    }

    // The link under a point, or null.
    const GradeLink* linkAt(QPointF v) const {
        const GradeGraph* g = graph();
        if (!g) return nullptr;
        for (const GradeLink& l : g->links) {
            const QPainterPath path = linkPath(l);
            for (int i = 0; i <= 40; ++i)
                if (QLineF(path.pointAtPercent(i / 40.0), v).length() < 6) return &l;
        }
        return nullptr;
    }

protected:
    void resizeEvent(QResizeEvent*) override { fit(); }

    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.fillRect(rect(), theme::kPanel);
        const GradeGraph* g = graph();
        p.setPen(theme::kTextDim);
        if (!g) {
            p.drawText(rect().adjusted(12, 12, -12, -12), Qt::AlignCenter | Qt::TextWordWrap, GradeNodePanel::tr("Select a picture clip to see its colour nodes."));
            return;
        }
        if (g->empty()) {
            p.drawText(rect().adjusted(12, 12, -12, -12), Qt::AlignCenter | Qt::TextWordWrap,
                       panel_->target() == GradeNodePanel::Target::Clip
                           ? GradeNodePanel::tr("This clip's effects run as a stack. Use Nodes to put its colour effects in nodes, one each.")
                           : GradeNodePanel::tr("This grade's effects run as a list. Use Nodes to put its colour effects in nodes, one each."));
            return;
        }
        fit();
        const Sequence* s = state_->sequence();
        const std::vector<Effect>& effects = *panel_->effects();
        for (const GradeLink& l : g->links) {
            p.setPen(QPen(l.key ? kKeyLink : kPictureLink, 2));
            p.setBrush(Qt::NoBrush);
            p.drawPath(linkPath(l));
        }
        if (drag_) {
            p.setPen(QPen(drag_->key ? kKeyLink : kPictureLink, 2, Qt::DashLine));
            p.drawLine(portView(*drag_), dragAt_);
        }
        auto drawBox = [&](const QRectF& r, double textH, const QString& title, const QString& sub, bool picked, bool on, const QColor& tint) {
            p.setPen(QPen(picked ? theme::kAccent : theme::kBorder, picked ? 2 : 1));
            p.setBrush(on ? tint : theme::kDisabledClip);
            p.drawRoundedRect(r, 6, 6);
            const QRectF t(r.left(), r.top(), r.width(), textH);
            p.setPen(theme::kText);
            QFont f = font();
            f.setBold(true);
            p.setFont(f);
            p.drawText(t.adjusted(8, 4, -8, -t.height() / 2), Qt::AlignLeft | Qt::AlignVCenter, p.fontMetrics().elidedText(title, Qt::ElideRight, int(t.width() - 16)));
            p.setFont(font());
            p.setPen(theme::kTextDim);
            p.drawText(t.adjusted(8, t.height() / 2, -8, -4), Qt::AlignLeft | Qt::AlignVCenter, p.fontMetrics().elidedText(sub, Qt::ElideRight, int(t.width() - 16)));
        };
        const QRectF in = toView(box(0)), out = toView(box(-1));
        drawBox(in, in.height(), inside() ? GradeNodePanel::tr("In") : GradeNodePanel::tr("Picture"),
                inside() ? GradeNodePanel::tr("the compound's") : GradeNodePanel::tr("the clip"), false, true, theme::kPanelAlt);
        drawBox(out, out.height(), inside() ? GradeNodePanel::tr("Out") : GradeNodePanel::tr("Output"),
                inside() || !gradeLinkInto(*g, 0, 1) ? QString() : GradeNodePanel::tr("alpha linked"), false, true, theme::kPanelAlt);
        const int picked = panel_->selectedNode();
        const std::set<int> also = panel_->pickedNodes();
        for (const GradeNode& n : g->nodes) {
            QString sub;
            QColor tint = theme::kPanelAlt;
            if (n.kind == "corrector") {
                const int count = int(gradeNodeEffects(*s, *panel_->graph(), effects, n.key).size());
                const SharedNode* sn = findSharedNode(*s, n.shared);
                sub = sn ? GradeNodePanel::tr("shared · %n effect(s)", "", count) : GradeNodePanel::tr("%n effect(s)", "", count);
                if (const Effect* st = gradeNodeSettings(effects, n.key); st && st->enabled && hasMask(*st, 0)) sub += GradeNodePanel::tr(" · window");
                if (!gradeNodeSpace(effects, n.key).empty()) sub += GradeNodePanel::tr(" · own space");
                if (sn) tint = QColor(0x3a, 0x34, 0x4a);
            } else if (n.kind == "splitter" || n.kind == "combiner") {
                const bool ycc = gradeChannels(n) == "ycbcr";
                sub = n.kind == "splitter" ? (ycc ? GradeNodePanel::tr("into Y′, Cb, Cr") : GradeNodePanel::tr("into R, G, B"))
                                           : (ycc ? GradeNodePanel::tr("joins Y′, Cb, Cr") : GradeNodePanel::tr("joins R, G, B"));
                tint = QColor(0x30, 0x3a, 0x3a);
            } else if (n.kind == "compound") {
                sub = GradeNodePanel::tr("%n node(s) inside", "", int(n.inner.nodes.size()));
                tint = QColor(0x3a, 0x3a, 0x30);
            } else if (n.kind == "matte") {
                const MediaItem* m = state_->project().findMedia(n.media);
                sub = m ? GradeNodePanel::tr("matte: %1").arg(QString::fromStdString(m->name)) : GradeNodePanel::tr("matte: offline");
                tint = QColor(0x30, 0x34, 0x40);
            } else {
                sub = n.kind == "parallel" ? GradeNodePanel::tr("averages its inputs") : n.kind == "layer" ? GradeNodePanel::tr("stacks its inputs")
                                                                                         : GradeNodePanel::tr("joins keys");
                tint = QColor(0x30, 0x3a, 0x3a);
            }
            const QRectF r = toView(box(n.key));
            const auto thumb = panel_->thumbs_.find(n.key);
            const bool hasThumb = thumb != panel_->thumbs_.end() && !thumb->second.isNull();
            drawBox(r, r.height() - (thumb != panel_->thumbs_.end() ? kThumbH * scale_ : 0), language::engineUnlessNamed(n.label, gradeNodeName(n)), sub,
                    n.key == picked || also.count(n.key), n.enabled, tint);
            if (hasThumb) {
                // (its picture, fitted under the title)
                const QRectF area(r.left() + 6, r.bottom() - kThumbH * scale_, r.width() - 12, kThumbH * scale_ - 6);
                QSizeF size = QSizeF(thumb->second.size()).scaled(area.size(), Qt::KeepAspectRatio);
                const QRectF at(area.center().x() - size.width() / 2, area.center().y() - size.height() / 2, size.width(), size.height());
                p.drawImage(at, thumb->second);
            }
        }
        std::vector<int> all = keys();
        all.push_back(0);
        all.push_back(-1);
        for (int k : all)
            for (const auto& [port, at] : ports(k)) {
                p.setPen(QPen(theme::kWindow, 1));
                p.setBrush(port.key ? kKeyLink : kPictureLink);
                p.drawEllipse(toView(at), kPortR, kPortR);
            }
    }

    void mousePressEvent(QMouseEvent* e) override {
        const QPointF v = e->position();
        if (e->button() != Qt::LeftButton) return;
        if (std::optional<Port> port = portAt(v); port && port->output) {
            drag_ = port;
            dragAt_ = v;
            return;
        }
        const int key = nodeAt(v);
        if (key && (e->modifiers() & Qt::ControlModifier)) {
            panel_->togglePicked(key);
            return;
        }
        panel_->selectNode(key);
        if (key) {
            moving_ = key;
            pressedAt_ = v;
            const GradeNode* n = findGradeNode(*graph(), key);
            startPos_ = {n->x, n->y};
            moved_ = false;
        }
    }

    void mouseMoveEvent(QMouseEvent* e) override {
        const QPointF v = e->position();
        if (drag_) {
            dragAt_ = v;
            update();
            return;
        }
        if (!moving_ || !(e->buttons() & Qt::LeftButton)) return;
        if (!moved_ && QLineF(v, pressedAt_).length() < 3) return;
        if (!moved_) state_->beginGesture(GradeNodePanel::tr("Move Node"));
        moved_ = true;
        const QPointF d = (v - pressedAt_) / scale_;
        const Id id = panel_->owner();
        const int key = moving_;
        const QPointF to = startPos_ + d;
        state_->updateGesture([id, key, to](Project&, Sequence& s) {
            const GradeGraph* g = ownerGraph(s, id).first;
            const GradeNode* n = g ? findGradeNode(*g, key) : nullptr;
            if (!n) return;
            GradeNode m = *n;
            m.x = std::round(to.x());
            m.y = std::round(to.y());
            edit::setGradeNode(s, id, m);
        });
    }

    void mouseReleaseEvent(QMouseEvent* e) override {
        if (drag_) {
            const Port from = *drag_;
            drag_.reset();
            if (std::optional<Port> to = portAt(e->position()); to && !to->output)
                panel_->connectNodes({from.node, to->node, to->input, from.key, from.input});
            update();
            return;
        }
        if (moving_ && moved_) state_->endGesture(true);
        moving_ = 0;
        moved_ = false;
    }

    void mouseDoubleClickEvent(QMouseEvent* e) override {
        const int key = nodeAt(e->position());
        const GradeNode* n = key ? findGradeNode(*graph(), key) : nullptr;
        if (!n) return;
        if (n->kind == "compound") {
            panel_->openCompound(key);
            return;
        }
        bool ok = false;
        const QString label = QInputDialog::getText(this, GradeNodePanel::tr("Rename Node"), GradeNodePanel::tr("Label:"), QLineEdit::Normal,
                                                    QString::fromStdString(n->label), &ok);
        if (ok) panel_->renameSelected(label);
    }

    bool event(QEvent* e) override {
        // Delete is the node's while one is picked here, not the timeline's (its shortcut would remove the clip).
        // So are the node keys (Alt+S, P, L, O; Ctrl+D), not the menus' or the timeline's, while the canvas has focus.
        if (e->type() == QEvent::ShortcutOverride && nodeKey(*static_cast<QKeyEvent*>(e))) {
            e->accept();
            return true;
        }
        return QWidget::event(e);
    }

    // What a key does here, or null.
    std::function<void()> nodeKey(const QKeyEvent& k) const {
        const Qt::KeyboardModifiers mods = k.modifiers() & (Qt::ShiftModifier | Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier);
        GradeNodePanel* p = panel_;
        if ((k.key() == Qt::Key_Delete || k.key() == Qt::Key_Backspace) && !mods && p->selectedNode()) return [p] { p->removeSelected(); };
        if (!p->clip()) return {};
        if (mods == Qt::AltModifier) {
            const std::optional<edit::NodeHow> how = k.key() == Qt::Key_S ? std::optional(edit::NodeHow::Serial)
                                                   : k.key() == Qt::Key_P ? std::optional(edit::NodeHow::Parallel)
                                                   : k.key() == Qt::Key_L ? std::optional(edit::NodeHow::Layer)
                                                   : k.key() == Qt::Key_O ? std::optional(edit::NodeHow::Outside)
                                                                          : std::nullopt;
            if (how) return [p, h = *how] { p->addNode(h); };
        }
        if (mods == Qt::ControlModifier && k.key() == Qt::Key_D && p->selectedNode()) return [p] { p->toggleSelected(); };
        return {};
    }

    void keyPressEvent(QKeyEvent* e) override {
        if (const auto fn = nodeKey(*e)) {
            fn();
            return;
        }
        QWidget::keyPressEvent(e);
    }

    void contextMenuEvent(QContextMenuEvent* e) override {
        const GradeGraph* g = graph();
        if (!g || g->empty()) return;
        QMenu menu(this);
        if (const GradeLink* l = linkAt(e->pos()); l && (l->to || l->input == 1)) {
            const int to = l->to, input = l->input;
            menu.addAction(GradeNodePanel::tr("Disconnect"), this, [this, to, input] { panel_->disconnectInput(to, input); });
            menu.exec(e->globalPos());
            return;
        }
        if (const int key = nodeAt(e->pos()); key && !panel_->pickedNodes().count(key)) panel_->selectNode(key);
        for (QAction* a : panel_->actions()) menu.addAction(a);
        menu.exec(e->globalPos());
    }

private:
    GradeNodePanel* panel_;
    EditorState* state_;
    QPointF origin_;
    double scale_ = 1, margin_ = 24;
    std::optional<Port> drag_;
    QPointF dragAt_, pressedAt_, startPos_;
    int moving_ = 0;
    bool moved_ = false;
    friend class GradeNodePanel;
};

GradeNodePanel::GradeNodePanel(EditorState* state, QWidget* parent)
    : QWidget(parent), state_(state), thumbGeneration_(std::make_shared<std::atomic<int>>(0)) {
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    auto* bar = new QWidget(this);
    auto* h = new FlowLayout(bar, 2);  // (onto further rows when docked narrow)
    h->setContentsMargins(4, 2, 4, 2);
    auto button = [&](const QString& text, const QString& tip, const char* name) {
        auto* b = new QToolButton(bar);
        b->setText(text);
        b->setToolTip(tip);
        b->setObjectName(QString::fromLatin1(name));
        b->setAutoRaise(true);
        h->addWidget(b);
        return b;
    };
    targetBox_ = new QComboBox(bar);
    targetBox_->setObjectName(QStringLiteral("gradeTarget"));
    targetBox_->setToolTip(tr("Whose nodes are shown: the clip's own grade, or its colour group's before or after it"));
    targetBox_->addItem(tr("Clip"));
    targetBox_->addItem(tr("Group pre-clip"));
    targetBox_->addItem(tr("Group post-clip"));
    h->addWidget(targetBox_);
    up_ = button(tr("Up"), tr("Back out of the compound node shown"), "gradeUp");
    convert_ = button(tr("Use Nodes"), tr("Put the colour effects in nodes, one each, in series"), "gradeConvert");
    serial_ = button(tr("Serial"), tr("Add a node after the picked one (Alt+S)"), "gradeAddSerial");
    parallel_ = button(tr("Parallel"), tr("Add a node beside the picked one, joined by a parallel mixer (Alt+P)"), "gradeAddParallel");
    layer_ = button(tr("Layer"), tr("Add a node over the picked one, joined by a layer mixer (Alt+L)"), "gradeAddLayer");
    outside_ = button(tr("Outside"), tr("Add a node grading what the picked node's window leaves out (Alt+O)"), "gradeAddOutside");
    splitter_ = button(tr("Splitter"), tr("Add a splitter after the picked node, a node for each channel and a combiner"), "gradeAddSplitter");
    auto* splitMenu = new QMenu(splitter_);
    splitMenu->addAction(tr("Red, Green, Blue"), this, [this] { addSplitter(QStringLiteral("rgb")); });
    splitMenu->addAction(tr("Luma and Colour Differences (Y′CbCr)"), this, [this] { addSplitter(QStringLiteral("ycbcr")); });
    splitter_->setMenu(splitMenu);
    splitter_->setPopupMode(QToolButton::InstantPopup);
    compound_ = button(tr("Compound"), tr("Keep the picked nodes (Ctrl+click to pick several) as one compound node; save or insert one"), "gradeCompound");
    compoundMenu_ = new QMenu(compound_);
    compound_->setMenu(compoundMenu_);
    compound_->setPopupMode(QToolButton::InstantPopup);
    matte_ = button(tr("Matte"), tr("Key the picked node by a picture from the bin"), "gradeMatte");
    matteMenu_ = new QMenu(matte_);
    matte_->setMenu(matteMenu_);
    matte_->setPopupMode(QToolButton::InstantPopup);
    remove_ = button(tr("Remove"), tr("Remove the picked node and its effects (Delete)"), "gradeRemove");
    share_ = button(tr("Share…"), tr("Make the picked node a shared node other clips can use"), "gradeShare");
    shared_ = button(tr("Use Shared"), tr("Add a shared node after the clip's last node"), "gradeUseShared");
    sharedMenu_ = new QMenu(shared_);
    shared_->setMenu(sharedMenu_);
    shared_->setPopupMode(QToolButton::InstantPopup);
    flatten_ = button(tr("Flatten"), tr("Back to an effect stack: the nodes' effects in the order they ran"), "gradeFlatten");
    v->addWidget(bar);
    canvas_ = new GradeNodeCanvas(this, state_);
    v->addWidget(canvas_, 1);
    thumbTimer_ = new QTimer(this);
    thumbTimer_->setSingleShot(true);
    thumbTimer_->setInterval(120);
    connect(thumbTimer_, &QTimer::timeout, this, &GradeNodePanel::requestThumbnails);

    connect(targetBox_, &QComboBox::activated, this, [this](int i) { setTarget(Target(i)); });
    connect(up_, &QToolButton::clicked, this, &GradeNodePanel::closeCompound);
    connect(convert_, &QToolButton::clicked, this, &GradeNodePanel::convert);
    connect(serial_, &QToolButton::clicked, this, [this] { addNode(edit::NodeHow::Serial); });
    connect(parallel_, &QToolButton::clicked, this, [this] { addNode(edit::NodeHow::Parallel); });
    connect(layer_, &QToolButton::clicked, this, [this] { addNode(edit::NodeHow::Layer); });
    connect(outside_, &QToolButton::clicked, this, [this] { addNode(edit::NodeHow::Outside); });
    connect(remove_, &QToolButton::clicked, this, &GradeNodePanel::removeSelected);
    connect(flatten_, &QToolButton::clicked, this, &GradeNodePanel::flatten);
    connect(share_, &QToolButton::clicked, this, [this] {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Share Node"), tr("Shared node's name:"), QLineEdit::Normal, QString(), &ok);
        if (ok) shareSelected(name);
    });
    connect(sharedMenu_, &QMenu::aboutToShow, this, [this] {
        sharedMenu_->clear();
        const Sequence* s = state_->sequence();
        if (s)
            for (const SharedNode& n : s->sharedNodes) {
                const Id id = n.id;
                sharedMenu_->addAction(QString::fromStdString(n.name), this, [this, id] { useShared(id); });
            }
        if (sharedMenu_->isEmpty()) sharedMenu_->addAction(tr("No shared nodes yet"))->setEnabled(false);
    });
    connect(compoundMenu_, &QMenu::aboutToShow, this, [this] {
        compoundMenu_->clear();
        const GradeGraph* g = graph();
        const GradeNode* n = g ? findGradeNode(*g, selectedNode()) : nullptr;
        const bool isCompound = n && n->kind == "compound";
        compoundMenu_->addAction(tr("Make Compound"), this, &GradeNodePanel::makeCompound)->setEnabled(g && !g->empty() && !pickedNodes().empty());
        compoundMenu_->addAction(tr("Open"), this, [this] { openCompound(selectedNode()); })->setEnabled(isCompound);
        compoundMenu_->addAction(tr("Expand"), this, &GradeNodePanel::expandSelected)->setEnabled(isCompound);
        const QString named = n ? QString::fromStdString(gradeNodeName(*n)) : QString();
        compoundMenu_->addAction(tr("Save Compound…"), this, [this, named] {
            bool ok = false;
            const QString name = QInputDialog::getText(this, tr("Save Compound Node"), tr("Name:"), QLineEdit::Normal, named, &ok);
            if (ok && !name.trimmed().isEmpty()) saveSelectedCompound(name.trimmed());
        })->setEnabled(isCompound);
        compoundMenu_->addSeparator();
        const QDir dir(compoundsFolder());
        const QFileInfoList files = dir.entryInfoList({QStringLiteral("*.json")}, QDir::Files, QDir::Name);
        for (const QFileInfo& f : files) {
            const QString path = f.absoluteFilePath();
            compoundMenu_->addAction(tr("Insert %1").arg(f.completeBaseName()), this, [this, path] { insertCompound(path); })->setEnabled(clip() != 0);
        }
        if (files.isEmpty()) compoundMenu_->addAction(tr("No saved compound nodes yet"))->setEnabled(false);
    });
    connect(matteMenu_, &QMenu::aboutToShow, this, [this] {
        matteMenu_->clear();
        for (const MediaItem& m : state_->project().media) {
            if (m.kind == MediaKind::Sequence || (!m.hasVideo && m.kind != MediaKind::Image)) continue;
            const Id id = m.id;
            QMenu* item = matteMenu_->addMenu(QString::fromStdString(m.name));
            item->addAction(tr("Its Luma"), this, [this, id] { addMatte(id, QStringLiteral("luma")); });
            item->addAction(tr("Its Alpha"), this, [this, id] { addMatte(id, QStringLiteral("alpha")); });
        }
        if (matteMenu_->isEmpty()) matteMenu_->addAction(tr("No pictures in the bin"))->setEnabled(false);
    });

    // The context menu's and the keys' actions (while the panel has focus).
    // (the keys are the canvas's own: see GradeNodeCanvas::nodeKey)
    auto action = [this](const QString& text, const QKeySequence& keys, const std::function<void()>& fn) {
        auto* a = new QAction(keys.isEmpty() ? text : text + '\t' + keys.toString(QKeySequence::NativeText), this);
        connect(a, &QAction::triggered, this, fn);
        addAction(a);
        return a;
    };
    action(tr("Add Serial Node"), QKeySequence(Qt::ALT | Qt::Key_S), [this] { addNode(edit::NodeHow::Serial); });
    action(tr("Add Parallel Node"), QKeySequence(Qt::ALT | Qt::Key_P), [this] { addNode(edit::NodeHow::Parallel); });
    action(tr("Add Layer Node"), QKeySequence(Qt::ALT | Qt::Key_L), [this] { addNode(edit::NodeHow::Layer); });
    action(tr("Add Outside Node"), QKeySequence(Qt::ALT | Qt::Key_O), [this] { addNode(edit::NodeHow::Outside); });
    action(tr("Add Splitter and Combiner"), {}, [this] { addSplitter(QStringLiteral("rgb")); });
    action(tr("Add Key Mixer"), {}, [this] { addKeyMixer(); });
    action(tr("Make Compound"), {}, [this] { makeCompound(); });
    action(tr("Open Compound"), {}, [this] { openCompound(selectedNode()); });
    action(tr("Expand Compound"), {}, [this] { expandSelected(); });
    action(tr("Use Key as Clip's Alpha"), {}, [this] { setAlphaFromSelected(true); });
    action(tr("Clip's Own Alpha"), {}, [this] { setAlphaFromSelected(false); });
    action(tr("Enable / Disable Node"), QKeySequence(Qt::CTRL | Qt::Key_D), [this] { toggleSelected(); });
    action(tr("Unshare Node"), {}, [this] { unshareSelected(); });
    action(tr("Remove Node"), {}, [this] { removeSelected(); });

    for (auto sig : {&EditorState::projectChanged, &EditorState::selectionChanged, &EditorState::sequenceSwitched, &EditorState::gradeNodeSelected})
        connect(state_, sig, this, &GradeNodePanel::sync);
    // (the pictures change with the project, not with a node picked)
    connect(state_, &EditorState::projectChanged, this, [this] {
        if (const GradeGraph* g = graph(); g && !g->empty()) {
            thumbsPending_ = true;
            thumbTimer_->start();
        }
    });
    // The playhead moved to another of the clip's frames: drawn again there once it has stayed a moment (so not on
    // every frame while it plays or is scrubbed), and not at all where the clip's frame is the one drawn (outside it,
    // where the frame is held at its end).
    playheadTimer_ = new QTimer(this);
    playheadTimer_->setSingleShot(true);
    playheadTimer_->setInterval(250);
    connect(playheadTimer_, &QTimer::timeout, this, [this] {
        const GradeGraph* g = graph();
        if (!g || g->empty() || !isVisible() || thumbnailFrame() == thumbsAt_) return;
        thumbsPending_ = true;
        thumbTimer_->start();
    });
    connect(state_, &EditorState::playheadChanged, this, [this] {
        if (thumbnailFrame() != thumbsAt_) playheadTimer_->start();
    });
    sync();
}

FrameTime GradeNodePanel::thumbnailFrame() const {
    const Sequence* s = state_->sequence();
    const Clip* c = s ? edit::clipById(*s, clip()) : nullptr;
    if (!c) return -1;
    return std::clamp(state_->playhead(), c->start, c->start + std::max<FrameTime>(c->duration, 1) - 1) - c->start;
}

Id GradeNodePanel::clip() const {
    const Clip* c = state_->primaryClip();
    const Sequence* s = state_->sequence();
    if (!c || !s) return 0;
    const auto loc = edit::locate(*s, c->id);
    return loc && loc->track.kind == TrackKind::Video ? c->id : 0;
}

Id GradeNodePanel::owner() const {
    const Id id = clip();
    const Sequence* s = state_->sequence();
    if (!id || !s || target_ == Target::Clip) return id;
    const ColorGroup* g = colorGroupOf(*s, *edit::clipById(*s, id));
    if (!g) return id;
    return target_ == Target::GroupPre ? g->id : g->postId;
}

const GradeGraph* GradeNodePanel::graph() const {
    const Sequence* s = state_->sequence();
    return s ? ownerGraph(*s, owner()).first : nullptr;
}

const std::vector<Effect>* GradeNodePanel::effects() const {
    const Sequence* s = state_->sequence();
    return s ? ownerGraph(*s, owner()).second : nullptr;
}

const GradeGraph* GradeNodePanel::shownGraph() const {
    const GradeGraph* g = graph();
    if (!g) return nullptr;
    const GradeGraph* in = scope_ ? gradeScope(*g, scope_) : g;
    return in ? in : g;
}

void GradeNodePanel::setTarget(Target t) {
    if (t == target_) return;
    target_ = t;
    scope_ = 0;
    picked_.clear();
    groupPicked_ = 0;
    sync();
}

int GradeNodePanel::selectedNode() const {
    if (!clip()) return 0;
    return owner() == clip() ? state_->selectedGradeNode() : groupPicked_;
}

void GradeNodePanel::selectNode(int key) {
    picked_.clear();
    if (owner() == clip()) {
        state_->selectGradeNode(key);
    } else {
        groupPicked_ = key;
        sync();
    }
}

void GradeNodePanel::togglePicked(int key) {
    if (!key) return;
    if (!selectedNode()) {
        selectNode(key);
        return;
    }
    if (key == selectedNode()) return;
    if (!picked_.erase(key)) picked_.insert(key);
    canvas_->update();
}

std::set<int> GradeNodePanel::pickedNodes() const {
    std::set<int> all = picked_;
    if (const int k = selectedNode()) all.insert(k);
    return all;
}

void GradeNodePanel::sync() {
    const Sequence* s = state_->sequence();
    const Id id = clip();
    // (the target a group's only while the clip is in one)
    const ColorGroup* group = id && s ? colorGroupOf(*s, *edit::clipById(*s, id)) : nullptr;
    if (!group && target_ != Target::Clip) {
        target_ = Target::Clip;
        scope_ = 0;
    }
    {
        const QSignalBlocker b(targetBox_);
        targetBox_->setCurrentIndex(int(target_));
        targetBox_->setVisible(group != nullptr);
    }
    const Id own = owner();
    bool redraw = false;
    if (own != shownOwner_) {
        shownOwner_ = own;
        scope_ = 0;
        picked_.clear();
        groupPicked_ = 0;
        thumbs_.clear();
        redraw = true;
    }
    const GradeGraph* whole = graph();
    // (an opened compound gone, by an undo or an edit elsewhere: back to the top)
    if (scope_ && (!whole || !gradeScope(*whole, scope_))) scope_ = 0;
    const GradeGraph* g = shownGraph();
    const bool nodes = g && !g->empty();
    const GradeNode* n = nodes ? findGradeNode(*g, selectedNode()) : nullptr;
    const bool corrector = n && n->kind == "corrector";
    std::erase_if(picked_, [&](int k) { return !g || !findGradeNode(*g, k); });
    convert_->setVisible(!(whole && !whole->empty()));
    convert_->setEnabled(id);
    up_->setVisible(scope_ != 0);
    for (QToolButton* b : {serial_, parallel_, layer_, outside_, splitter_}) b->setEnabled(id);
    compound_->setEnabled(id);
    matte_->setEnabled(corrector);
    remove_->setEnabled(n);
    share_->setEnabled(corrector && !n->shared);
    shared_->setEnabled(id && s && !s->sharedNodes.empty());
    flatten_->setEnabled(whole && !whole->empty());
    canvas_->fit();
    canvas_->update();
    if (whole && !whole->empty()) {
        if (redraw || (thumbs_.empty() && !thumbsPending_)) {
            thumbsPending_ = true;
            thumbTimer_->start();
        }
    } else {
        thumbs_.clear();
        thumbsPending_ = false;
    }
}

void GradeNodePanel::requestThumbnails() {
    const Sequence* s = state_->sequence();
    const Id id = clip(), own = owner();
    const int generation = ++*thumbGeneration_;
    if (!s || !id) {
        thumbsPending_ = false;
        return;
    }
    // Drawn from a copy, away from the interface; a newer change makes this one stale.
    auto project = std::make_shared<const Project>(state_->project());
    const Id seq = s->id;
    const FrameTime at = state_->playhead();
    thumbsAt_ = thumbnailFrame();
    QPointer<GradeNodePanel> self(this);
    std::weak_ptr<std::atomic<int>> current = thumbGeneration_;
    (void)QtConcurrent::run([project, seq, id, own, at, generation, self, current] {
        const Sequence* sq = project->findSequence(seq);
        if (const auto g = current.lock(); !g || g->load() != generation || !sq) return;
        std::map<int, QImage> made;
        for (const auto& [key, img] : gradeNodeThumbnails(*project, *sq, id, own, at, kThumbWidth)) {
            QImage q(img.width, img.height, QImage::Format_RGBA8888);
            if (img.width > 0) toRgba8(img, q.bits(), size_t(q.bytesPerLine()));
            made[key] = q;
        }
        QMetaObject::invokeMethod(
            qApp, [self, current, generation, made = std::move(made)] {
                const auto g = current.lock();
                if (!self || !g || g->load() != generation) return;
                self->thumbs_ = made;
                self->thumbsPending_ = false;
                self->canvas_->fit();
                self->canvas_->update();
            },
            Qt::QueuedConnection);
    });
}

QString GradeNodePanel::compoundsFolder() {
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/Compound Nodes");
}

bool GradeNodePanel::convert() {
    const Id id = owner();
    if (!id) return false;
    const bool done = state_->apply(tr("Use Nodes"), [id](Project&, Sequence& s) { return edit::convertToNodes(s, id); });
    if (done) selectNode(1);
    return done;
}

bool GradeNodePanel::addNode(edit::NodeHow how) {
    const Id id = owner();
    const GradeGraph* g = shownGraph();
    if (!id || !g) return false;
    const GradeNode* at = findGradeNode(*g, selectedNode());
    const int anchor = at && !givesKeyOnly(*at) && at->kind != "splitter" ? at->key : 0;
    const int scope = scope_;
    int made = 0;
    const QString label = how == edit::NodeHow::Parallel ? tr("Add Parallel Node") : how == edit::NodeHow::Layer ? tr("Add Layer Node")
                        : how == edit::NodeHow::Outside  ? tr("Add Outside Node")
                                                         : tr("Add Serial Node");
    if (!state_->apply(label, [&](Project& p, Sequence& s) { return edit::addGradeNode(p, s, id, how, anchor, &made, scope); })) return false;
    selectNode(made);
    return true;
}

bool GradeNodePanel::addSplitter(const QString& channels) {
    const Id id = owner();
    const GradeGraph* g = shownGraph();
    if (!id || !g) return false;
    const GradeNode* at = findGradeNode(*g, selectedNode());
    const int anchor = at && !givesKeyOnly(*at) && at->kind != "splitter" ? at->key : 0;
    const int scope = scope_;
    const std::string mode = channels.toStdString();
    int made = 0;
    if (!state_->apply(tr("Add Splitter and Combiner"),
                       [&](Project& p, Sequence& s) { return edit::addSplitterCombiner(p, s, id, mode, anchor, &made, scope); }))
        return false;
    selectNode(made + 1);  // (the first channel's node)
    return true;
}

bool GradeNodePanel::addKeyMixer() {
    const Id id = owner();
    const GradeGraph* g = shownGraph();
    const GradeNode* n = g ? findGradeNode(*g, selectedNode()) : nullptr;
    if (!id || !n || n->kind != "corrector") {
        state_->message(tr("Pick the corrector whose key input the key mixer feeds"));
        return false;
    }
    // Joining the key it takes already and the key of the node feeding its picture.
    std::vector<int> keys;
    if (const GradeLink* k = gradeLinkInto(*g, n->key, 1); k && k->from) keys.push_back(k->from);
    if (const GradeLink* in = gradeLinkInto(*g, n->key, 0); in && in->from && std::find(keys.begin(), keys.end(), in->from) == keys.end())
        keys.push_back(in->from);
    if (keys.empty()) {
        state_->message(tr("Nothing gives a key to join yet: link a node's key into this one"));
        return false;
    }
    const int to = n->key;
    int made = 0;
    if (!state_->apply(tr("Add Key Mixer"), [&](Project&, Sequence& s) { return edit::addKeyMixer(s, id, keys, to, &made); })) return false;
    selectNode(made);
    return true;
}

bool GradeNodePanel::makeCompound() {
    const Id id = owner();
    const std::set<int> chosen = pickedNodes();
    if (!id || chosen.empty()) return false;
    const std::vector<int> keys(chosen.begin(), chosen.end());
    int made = 0;
    if (!state_->apply(tr("Make Compound Node"), [&](Project&, Sequence& s) { return edit::makeCompound(s, id, keys, &made); })) return false;
    selectNode(made);
    return true;
}

bool GradeNodePanel::openCompound(int key) {
    const GradeGraph* g = graph();
    const GradeNode* n = g ? findGradeNode(*g, key) : nullptr;
    if (!n || n->kind != "compound") return false;
    scope_ = key;
    selectNode(0);
    sync();
    return true;
}

bool GradeNodePanel::closeCompound() {
    const GradeGraph* g = graph();
    if (!scope_ || !g) return false;
    const int was = scope_;
    scope_ = std::max(0, gradeScopeOf(*g, scope_));
    selectNode(was);
    sync();
    return true;
}

bool GradeNodePanel::expandSelected() {
    const Id id = owner();
    const int key = selectedNode();
    if (!id || !key) return false;
    if (!state_->apply(tr("Expand Compound Node"), [id, key](Project&, Sequence& s) { return edit::expandCompound(s, id, key); })) return false;
    selectNode(0);
    return true;
}

bool GradeNodePanel::saveSelectedCompound(const QString& name, const QString& path) {
    const Sequence* s = state_->sequence();
    const GradeGraph* g = graph();
    if (!s || !g) return false;
    const std::string json = compoundToJson(*s, *g, *effects(), selectedNode(), name.toStdString(), &state_->project());
    if (json.empty()) {
        state_->message(tr("Pick a compound node to save"));
        return false;
    }
    QString file = path;
    if (file.isEmpty()) {
        QString safe = name;
        safe.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|]")), QStringLiteral("_"));
        QDir().mkpath(compoundsFolder());
        file = compoundsFolder() + '/' + safe + QStringLiteral(".json");
    }
    QSaveFile f(file);
    if (!f.open(QIODevice::WriteOnly)) {
        state_->message(tr("Could not save the compound node: %1").arg(f.errorString()));
        return false;
    }
    f.write(QByteArray::fromStdString(json));
    if (!f.commit()) {
        state_->message(tr("Could not save the compound node: %1").arg(f.errorString()));
        return false;
    }
    state_->message(tr("Saved compound node \"%1\"").arg(name));
    return true;
}

bool GradeNodePanel::insertCompound(const QString& path) {
    const Id id = owner();
    const GradeGraph* g = shownGraph();
    if (!id || !g) return false;
    QFile f(path);
    SavedCompound saved;
    std::string why;
    if (!f.open(QIODevice::ReadOnly) || !compoundFromJson(f.readAll().toStdString(), saved, &why)) {
        state_->message(tr("Not a compound node: %1").arg(QFileInfo(path).fileName()));
        return false;
    }
    const GradeNode* at = findGradeNode(*g, selectedNode());
    const int anchor = at && !givesKeyOnly(*at) && at->kind != "splitter" ? at->key : 0;
    const int scope = scope_;
    int made = 0;
    if (!state_->apply(tr("Insert Compound Node"),
                       [&](Project& p, Sequence& s) { return edit::insertCompound(p, s, id, saved, anchor, &made, scope); }))
        return false;
    selectNode(made);
    return true;
}

bool GradeNodePanel::addMatte(Id media, const QString& channel) {
    const Id id = owner();
    const int to = selectedNode();
    if (!id || !to) {
        state_->message(tr("Pick the corrector the matte keys"));
        return false;
    }
    const std::string ch = channel.toStdString();
    int made = 0;
    if (!state_->apply(tr("Add Matte"), [&](Project& p, Sequence& s) { return edit::addMatteNode(p, s, id, to, media, ch, 0, &made); })) return false;
    selectNode(to);
    return true;
}

bool GradeNodePanel::setAlphaFromSelected(bool on) {
    const Id id = owner();
    const int from = on ? selectedNode() : 0;
    if (!id || (on && !from)) return false;
    return state_->apply(on ? tr("Key as Alpha") : tr("Clip's Own Alpha"), [id, from](Project&, Sequence& s) { return edit::setGradeAlpha(s, id, from); });
}

bool GradeNodePanel::removeSelected() {
    const Id id = owner();
    const int key = selectedNode();
    if (!id || !key) return false;
    if (!state_->apply(tr("Remove Node"), [id, key](Project& p, Sequence& s) { return edit::removeGradeNode(p, s, id, key); })) return false;
    selectNode(0);
    return true;
}

bool GradeNodePanel::connectNodes(const GradeLink& link) {
    const Id id = owner();
    const int scope = scope_;
    return id && state_->apply(tr("Link Nodes"), [id, link, scope](Project&, Sequence& s) { return edit::connectGradeNodes(s, id, link, scope); });
}

bool GradeNodePanel::disconnectInput(int to, int input) {
    const Id id = owner();
    const int scope = scope_;
    return id && state_->apply(tr("Unlink Nodes"),
                               [id, to, input, scope](Project&, Sequence& s) { return edit::disconnectGradeNodes(s, id, to, input, scope); });
}

namespace {

// The picked node changed by `fn`, one undo step.
bool changeNode(EditorState* state, Id id, int key, const QString& label, const std::function<void(GradeNode&)>& fn) {
    if (!id || !key) return false;
    return state->apply(label, [id, key, fn](Project&, Sequence& s) {
        const GradeGraph* g = ownerGraph(s, id).first;
        const GradeNode* n = g ? findGradeNode(*g, key) : nullptr;
        if (!n) return edit::Result::fail("No such node");
        GradeNode m = *n;
        fn(m);
        return edit::setGradeNode(s, id, m);
    });
}

}  // namespace

bool GradeNodePanel::setSelectedEnabled(bool on) {
    return changeNode(state_, owner(), selectedNode(), on ? tr("Enable Node") : tr("Disable Node"), [on](GradeNode& n) { n.enabled = on; });
}

bool GradeNodePanel::toggleSelected() {
    const GradeGraph* g = graph();
    const GradeNode* n = g ? findGradeNode(*g, selectedNode()) : nullptr;
    return n && setSelectedEnabled(!n->enabled);
}

bool GradeNodePanel::renameSelected(const QString& label) {
    return changeNode(state_, owner(), selectedNode(), tr("Rename Node"), [label](GradeNode& n) { n.label = label.trimmed().toStdString(); });
}

bool GradeNodePanel::moveNode(int key, double x, double y) {
    return changeNode(state_, owner(), key, tr("Move Node"), [x, y](GradeNode& n) {
        n.x = x;
        n.y = y;
    });
}

bool GradeNodePanel::shareSelected(const QString& name) {
    const Id id = owner();
    const int key = selectedNode();
    if (!id || !key) return false;
    return state_->apply(tr("Share Node"), [&](Project& p, Sequence& s) { return edit::shareGradeNode(p, s, id, key, name.trimmed().toStdString()); });
}

bool GradeNodePanel::useShared(Id shared) {
    const Id id = owner();
    if (!id) return false;
    int made = 0;
    if (!state_->apply(tr("Use Shared Node"), [&](Project& p, Sequence& s) { return edit::useSharedNode(p, s, id, shared, &made); })) return false;
    selectNode(made);
    return true;
}

bool GradeNodePanel::unshareSelected() {
    const Id id = owner();
    const int key = selectedNode();
    if (!id || !key) return false;
    return state_->apply(tr("Unshare Node"), [&](Project& p, Sequence& s) { return edit::unshareGradeNode(p, s, id, key); });
}

bool GradeNodePanel::flatten() {
    const Id id = owner();
    if (!id) return false;
    if (!state_->apply(tr("Flatten Nodes"), [id](Project& p, Sequence& s) { return edit::flattenGrade(p, s, id); })) return false;
    scope_ = 0;
    selectNode(0);
    return true;
}

QWidget* GradeNodePanel::canvas() const { return canvas_; }

QPointF GradeNodePanel::nodeCentre(int key) const {
    canvas_->fit();
    return canvas_->toView(canvas_->box(key)).center();
}

QPointF GradeNodePanel::portPoint(int node, bool output, int input, bool key) const {
    canvas_->fit();
    return canvas_->portView(Port{node, output, input, key});
}

}  // namespace montage
