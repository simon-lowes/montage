#include "LinedScriptPanel.h"

#include <QColorDialog>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSplitter>
#include <QTextBlock>
#include <QTextEdit>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <iterator>
#include <set>

#include "EditorState.h"
#include "ExportPath.h"
#include "FlowLayout.h"
#include "MonitorPanel.h"
#include "PlaybackController.h"
#include "core/ScriptCut.h"

namespace montage {

// The pages, one under another, as wide as the panel.
class LinedScriptPages : public QWidget {
    Q_DECLARE_TR_FUNCTIONS(montage::LinedScriptPages)  // (its texts under its own name, as lupdate files them)

public:
    explicit LinedScriptPages(LinedScriptPanel* panel) : QWidget(panel), panel_(panel) {
        setObjectName(QStringLiteral("linedScriptPages"));
        setMouseTracking(true);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    double scale() const { return std::max(0.2, (width() - 2.0 * kGap) / LinedScriptLayout::kPageWidth); }
    double pageTop(int page) const { return kGap + page * (LinedScriptLayout::kPageHeight * scale() + kGap); }
    // The page a point is on, and where on it (page points); -1 for none.
    int pageAt(QPointF at, QPointF& onPage) const {
        const double s = scale();
        for (int pg = 0; pg < panel_->layout_.pages; ++pg) {
            const QRectF r(kGap, pageTop(pg), LinedScriptLayout::kPageWidth * s, LinedScriptLayout::kPageHeight * s);
            if (r.contains(at)) {
                onPage = (at - r.topLeft()) / s;
                return pg;
            }
        }
        return -1;
    }
    void fit() {
        const int pages = std::max(1, panel_->layout_.pages);
        setFixedHeight(int(std::ceil(pageTop(pages))));
        update();
    }
    // A point on the page of a script line's first row (widget coordinates), to scroll to it.
    QPointF pointOf(int line) const {
        for (const auto& r : panel_->layout_.rows)
            if (r.line == line) return {kGap + r.x * scale(), pageTop(r.page) + r.y * scale()};
        return {};
    }

protected:
    void resizeEvent(QResizeEvent*) override { fit(); }
    void paintEvent(QPaintEvent* e) override {
        QPainter painter(this);
        painter.fillRect(rect(), palette().color(QPalette::Mid));
        const LinedScriptLayout& l = panel_->layout_;
        if (l.pages == 0) {
            painter.setPen(palette().color(QPalette::Text));
            painter.drawText(rect().adjusted(12, 12, -12, -12), Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap,
                             tr("No script. Open a screenplay (Fountain, Final Draft or text) to see which takes read each line."));
            return;
        }
        const double s = scale();
        for (int pg = 0; pg < l.pages; ++pg) {
            const QRectF r(kGap, pageTop(pg), LinedScriptLayout::kPageWidth * s, LinedScriptLayout::kPageHeight * s);
            if (!r.intersects(e->rect())) continue;
            painter.save();
            painter.translate(r.topLeft());
            painter.scale(s, s);
            paintLinedScriptPage(painter, l, pg);
            // The line picked, lit.
            for (const auto& row : l.rows)
                if (row.page == pg && row.line >= 0 && row.line == panel_->selected_)
                    painter.fillRect(QRectF(row.x - 2, row.y, row.text.size() * 7.2 + 4, LinedScriptLayout::kRow), QColor(255, 220, 0, 70));
            painter.restore();
        }
    }
    void mousePressEvent(QMouseEvent* e) override {
        QPointF at;
        const int pg = pageAt(e->position(), at);
        if (pg >= 0 && e->button() == Qt::RightButton) {
            int line = panel_->layout_.lineAt(pg, at);
            if (const auto* n = panel_->layout_.noteAt(pg, at)) line = n->line;
            if (line >= 0) panel_->lineMenu(line, e->globalPosition().toPoint());
            return;
        }
        if (pg < 0 || e->button() != Qt::LeftButton) return;
        if (const auto* seg = panel_->layout_.segmentAt(pg, at)) panel_->cueLine(seg->line, seg->reading);
        else if (const int line = panel_->layout_.lineAt(pg, at); line >= 0) panel_->cueLine(line);
    }
    bool event(QEvent* e) override {
        if (e->type() == QEvent::ToolTip) {
            auto* h = static_cast<QHelpEvent*>(e);
            QPointF at;
            const int pg = pageAt(h->pos(), at);
            const auto* seg = pg >= 0 ? panel_->layout_.segmentAt(pg, at) : nullptr;
            const Project& p = panel_->state_->project();
            const auto* note = pg >= 0 ? panel_->layout_.noteAt(pg, at) : nullptr;
            const int line = pg >= 0 ? panel_->layout_.lineAt(pg, at) : -1;
            if (!note && line >= 0)
                for (const auto& n : panel_->layout_.notes)
                    if (n.line == line) note = &n;
            if (note && !seg) {
                QToolTip::showText(h->globalPos(), tr("Note %1: %2").arg(note->number).arg(note->text), this);
            } else if (seg && size_t(seg->line) < p.script.readings.size() && size_t(seg->reading) < p.script.readings[size_t(seg->line)].size()) {
                const ScriptReading& r = p.script.readings[size_t(seg->line)][size_t(seg->reading)];
                const MediaItem* m = p.findMedia(r.media);
                QString tip = tr("%1\n%2 % of the line said, %3 extra word(s)")
                                  .arg(m ? QString::fromStdString(m->name) : QString())
                                  .arg(std::lround(r.coverage * 100))
                                  .arg(r.extraWords);
                if (m && isCircledTake(*m)) tip += '\n' + tr("Circled");
                if (seg->inCut) tip += '\n' + tr("In the cut");
                QToolTip::showText(h->globalPos(), tip, this);
            } else {
                QToolTip::hideText();
            }
            return true;
        }
        return QWidget::event(e);
    }

private:
    static constexpr double kGap = 10;
    LinedScriptPanel* panel_;
};

// Two takes of a line side by side: a player of its own on a sequence holding both (core/ScriptCut.h scriptTwoUp).
// The typing box keeps the keys typing uses (Return, Tab, Backspace, the arrows, plain characters) rather than the
// window's shortcuts on them (Return renders In to Out, a letter may be a tool).
class TypingKeys : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject* o, QEvent* e) override {
        if (e->type() == QEvent::ShortcutOverride) {
            auto* k = static_cast<QKeyEvent*>(e);
            const bool chord = k->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier);
            static const int keys[] = {Qt::Key_Return, Qt::Key_Enter, Qt::Key_Tab, Qt::Key_Backtab, Qt::Key_Backspace, Qt::Key_Delete,
                                       Qt::Key_Left, Qt::Key_Right, Qt::Key_Up, Qt::Key_Down, Qt::Key_Home, Qt::Key_End,
                                       Qt::Key_PageUp, Qt::Key_PageDown, Qt::Key_Space};
            if (!chord && (!k->text().isEmpty() || std::find(std::begin(keys), std::end(keys), k->key()) != std::end(keys))) {
                e->accept();
                return true;
            }
        }
        return QObject::eventFilter(o, e);
    }
};

class ScriptTwoUpView : public QWidget {
    Q_DECLARE_TR_FUNCTIONS(montage::ScriptTwoUpView)

public:
    explicit ScriptTwoUpView(QWidget* parent) : QWidget(parent) {
        setObjectName(QStringLiteral("scriptTwoUpView"));
        auto* v = new QVBoxLayout(this);
        v->setContentsMargins(0, 0, 0, 0);
        viewer_ = new ViewerWidget(this);
        viewer_->setObjectName(QStringLiteral("scriptTwoUpViewer"));
        viewer_->setPlaceholder(tr("Two-Up"));
        // Each half's take named under it.
        viewer_->addOverlay([this](QPainter& painter, const QRectF& r) {
            painter.save();
            painter.setPen(Qt::white);
            for (int k = 0; k < 2; ++k) {
                const QRectF half(r.left() + k * r.width() / 2, r.bottom() - 22, r.width() / 2, 20);
                painter.fillRect(half.adjusted(4, 0, -4, 0), QColor(0, 0, 0, 140));
                painter.drawText(half, Qt::AlignCenter, labels_[k]);
            }
            painter.restore();
        });
        v->addWidget(viewer_, 1);
        auto* row = new QHBoxLayout;
        title_ = new QLabel(this);
        title_->setObjectName(QStringLiteral("twoUpLine"));
        title_->setTextFormat(Qt::PlainText);
        auto button = [&](const QString& text, const char* name) {
            auto* b = new QPushButton(text, this);
            b->setObjectName(QLatin1String(name));
            row->addWidget(b);
            return b;
        };
        play_ = button(tr("Play"), "twoUpPlay");
        sound_ = button(tr("Sound: Left"), "twoUpSound");
        sound_->setCheckable(true);
        sound_->setToolTip(tr("Which take is heard"));
        QPushButton* close = button(tr("Close"), "twoUpClose");
        row->insertWidget(0, title_, 1);
        v->addLayout(row);
        connect(play_, &QPushButton::clicked, this, [this] {
            if (player_) player_->togglePlay();
        });
        connect(sound_, &QPushButton::toggled, this, [this](bool right) {
            sound_->setText(right ? tr("Sound: Right") : tr("Sound: Left"));
            if (line_ >= 0) build(right);
        });
        connect(close, &QPushButton::clicked, this, [this] { closeView(); });
    }

    bool open(const Project& p, int line, int first, int second, const QString& a, const QString& b, const QString& title) {
        project_ = p;
        line_ = line, first_ = first, second_ = second;
        labels_[0] = a, labels_[1] = b;
        title_->setText(title);
        {
            const QSignalBlocker block(sound_);
            sound_->setChecked(false);
            sound_->setText(tr("Sound: Left"));
        }
        if (!build(false)) return false;
        show();
        return true;
    }
    void closeView() {
        // The player goes with the view: a closed two-up holds no files open and plays nothing.
        if (player_) {
            player_->pause();
            player_->deleteLater();
            player_ = nullptr;
            play_->setText(tr("Play"));
        }
        line_ = -1;
        hide();
    }
    ViewerWidget* viewer() const { return viewer_; }
    PlaybackController* player() const { return player_; }
    QString label(bool right) const { return labels_[right ? 1 : 0]; }

private:
    bool build(bool rightSound) {
        Project two;
        const Id seq = scriptTwoUp(project_, line_, first_, second_, two, rightSound);
        if (!seq) return false;
        if (!player_) {
            player_ = new PlaybackController(this);
            player_->setObjectName(QStringLiteral("scriptTwoUpPlayback"));
            connect(player_, &PlaybackController::frameRendered, viewer_, [this](const QImage& img, FrameTime t) { viewer_->setImage(img, t); });
            connect(player_, &PlaybackController::playingChanged, this, [this](bool on) { play_->setText(on ? tr("Stop") : tr("Play")); });
        }
        const FrameTime at = player_->sequence() && rightSound != rightSound_ ? player_->position() : 0;
        rightSound_ = rightSound;
        player_->pause();
        player_->setProject(two, seq);
        player_->seek(at);
        player_->requestFrame();
        return true;
    }

    ViewerWidget* viewer_;
    PlaybackController* player_ = nullptr;
    QLabel* title_;
    QPushButton* play_;
    QPushButton* sound_;
    QString labels_[2];
    Project project_;
    int line_ = -1, first_ = 0, second_ = 1;
    bool rightSound_ = false;
};

LinedScriptPanel::LinedScriptPanel(EditorState* state, QWidget* parent) : QWidget(parent), state_(state) {
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(4, 4, 4, 4);
    auto* top = new FlowLayout;  // (wraps when the panel is docked narrow)
    auto button = [&](const QString& text, const QString& name, const QString& tip) {
        auto* b = new QPushButton(text, this);
        b->setObjectName(name);
        b->setToolTip(tip);
        top->addWidget(b);
        return b;
    };
    QPushButton* open = button(tr("Open Script…"), QStringLiteral("openScript"), tr("Read a screenplay (Fountain, Final Draft .fdx or plain text) and find each line in the transcribed takes"));
    typeButton_ = button(tr("Type"), QStringLiteral("editScript"), tr("Type the script beside its pages, each line laid out as you type it"));
    typeButton_->setCheckable(true);
    QPushButton* find = button(tr("Find Takes"), QStringLiteral("findScriptTakes"), tr("Look for each line again in every take"));
    QPushButton* two = button(tr("Two-Up"), QStringLiteral("scriptTwoUp"), tr("Play two takes of the line picked side by side, each from where it starts the line"));
    auto* revision = new QToolButton(this);
    revision->setObjectName(QStringLiteral("scriptRevisionMenu"));
    revision->setText(tr("Revision"));
    revision->setPopupMode(QToolButton::InstantPopup);
    revision->setToolTip(tr("Script revisions: what changes is starred and its pages issued in the revision's colour"));
    auto* revisionMenu = new QMenu(revision);
    revisionMenu->addAction(tr("New Revision…"), this, [this] { revisionDialog(); })->setObjectName(QStringLiteral("newScriptRevision"));
    revisionMenu->addAction(tr("Read Revised Draft…"), this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Read Revised Draft"), QString(),
                                                          tr("Screenplays (*.fountain *.spmd *.fdx *.txt);;All files (*)"));
        if (!path.isEmpty()) reviseFromFile(path);
    })->setObjectName(QStringLiteral("reviseScript"));
    revision->setMenu(revisionMenu);
    top->addWidget(revision);
    QPushButton* pdf = button(tr("Export PDF…"), QStringLiteral("exportLinedScript"), tr("Write the lined script as a PDF"));
    v->addLayout(top);
    summary_ = new QLabel(this);
    summary_->setWordWrap(true);
    summary_->setObjectName(QStringLiteral("linedScriptSummary"));
    v->addWidget(summary_);

    split_ = new QSplitter(Qt::Vertical, this);
    twoUp_ = new ScriptTwoUpView(split_);
    twoUp_->hide();
    auto* across = new QSplitter(Qt::Horizontal, split_);
    editor_ = new QTextEdit(across);
    editor_->setObjectName(QStringLiteral("scriptText"));
    editor_->setAcceptRichText(false);
    editor_->installEventFilter(new TypingKeys(editor_));
    QFont mono(QStringLiteral("Courier"));
    mono.setStyleHint(QFont::TypeWriter);
    mono.setFamilies({QStringLiteral("Courier Prime"), QStringLiteral("Courier New"), QStringLiteral("Courier"), QStringLiteral("Liberation Mono"),
                      QStringLiteral("DejaVu Sans Mono")});
    editor_->setFont(mono);
    editor_->setPlaceholderText(tr("Fountain: INT. or EXT. starts a scene, a name in capitals above each speech"));
    editor_->hide();
    pages_ = new LinedScriptPages(this);
    scroll_ = new QScrollArea(across);
    scroll_->setWidget(pages_);
    scroll_->setWidgetResizable(true);
    across->addWidget(editor_);
    across->addWidget(scroll_);
    split_->addWidget(twoUp_);
    split_->addWidget(across);
    split_->setStretchFactor(1, 1);
    v->addWidget(split_, 1);

    commitTimer_ = new QTimer(this);
    commitTimer_->setSingleShot(true);
    commitTimer_->setInterval(400);
    connect(commitTimer_, &QTimer::timeout, this, [this] { commitTyping(); });
    connect(editor_, &QTextEdit::textChanged, this, [this] {
        if (layingOut_) return;
        // Each line as it is typed, once the key's own edit is finished (formatting inside it can undo a new line).
        if (!layoutQueued_) {
            layoutQueued_ = true;
            QMetaObject::invokeMethod(
                this,
                [this] {
                    layoutQueued_ = false;
                    if (!editor_->isHidden()) layOutTyping();
                },
                Qt::QueuedConnection);
        }
        if (editor_->toPlainText().toStdString() != typedFrom_ || typedPending_) {
            typedPending_ = true;
            commitTimer_->start();
        }
    });

    connect(open, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Open Script"), QString(),
                                                          tr("Screenplays (*.fountain *.spmd *.fdx *.txt);;All files (*)"));
        if (!path.isEmpty()) openFile(path);
    });
    connect(typeButton_, &QPushButton::toggled, this, [this](bool on) { setTyping(on); });
    connect(find, &QPushButton::clicked, this, [this] { findTakes(); });
    connect(two, &QPushButton::clicked, this, [this] {
        if (selected_ < 0) state_->message(tr("Click a line of the script first"), 4000);
        else twoUp(selected_);
    });
    connect(pdf, &QPushButton::clicked, this, [this] {
        const QString path = exportFileName(state_, this, tr("Export Lined Script"), tr("Lined Script.pdf"), tr("PDF (*.pdf)"));
        if (!path.isEmpty()) exportPdf(path);
    });
    connect(state_, &EditorState::projectChanged, this, &LinedScriptPanel::scheduleRefresh);
    refresh();
}

LinedScriptPanel::~LinedScriptPanel() = default;

QWidget* LinedScriptPanel::pagesWidget() const { return pages_; }

void LinedScriptPanel::scheduleRefresh() {
    // (a drag changes the project at every step: the pages follow a moment later, and only while they are seen)
    if (pending_) return;
    pending_ = true;
    QTimer::singleShot(150, this, [this] {
        if (pending_ && isVisible()) refresh();
    });
}

void LinedScriptPanel::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    if (pending_) refresh();
}

void LinedScriptPanel::refresh() {
    pending_ = false;
    const Project& p = state_->project();
    layout_ = layoutLinedScript(p, state_->sequence());
    if (p.script.text != shownText_ && !typedPending_ && editor_->toPlainText().toStdString() != p.script.text) {
        // (changed elsewhere: undone, or read from a file; what is being typed is not)
        selected_ = -1;
        if (editor_->isVisible() && p.script.text != typedFrom_) loadTyping();
    }
    shownText_ = p.script.text;
    int read = 0;
    for (const auto& line : p.script.readings) read += line.empty() ? 0 : 1;
    std::set<int> usedLines;
    for (const auto& m : layout_.marks)
        if (m.state == 1) usedLines.insert(m.line);
    const int used = int(usedLines.size());
    const int lines = int(layout_.screenplay.lines.size());
    QString summary = p.script.text.empty()
                          ? QString()
                          : tr("%1: %2 of %3 lines read by a take, %4 in the cut")
                                .arg(QFileInfo(QString::fromStdString(p.script.name)).fileName(), QString::number(read), QString::number(lines),
                                     QString::number(used));
    if (!p.script.revisions.empty() && !p.script.text.empty())
        summary += tr("; revision %1").arg(QString::fromStdString(p.script.revisions.back().name));
    summary_->setText(summary);
    pages_->fit();
}

bool LinedScriptPanel::setScript(const QString& name, const QString& text, const QString& format) {
    int found = 0;
    const bool ok = state_->edit(tr("Set Script"), [&](Project& p, Sequence&) {
        found = setProjectScript(p, name.toStdString(), format.toStdString(), text.toStdString());
        return true;
    });
    if (!ok) {
        state_->message(tr("Open a sequence first"), 5000);
        return false;
    }
    refresh();
    if (editor_->isVisible()) loadTyping();
    state_->message(tr("Script: %1 of %2 lines found in the takes").arg(found).arg(layout_.screenplay.lines.size()), 6000);
    return true;
}

bool LinedScriptPanel::openFile(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        state_->message(tr("Cannot open %1").arg(path), 6000);
        return false;
    }
    const QByteArray bytes = f.readAll();
    return setScript(path, QString::fromUtf8(bytes));
}

bool LinedScriptPanel::reviseFromFile(const QString& path) {
    if (state_->project().script.text.empty()) return openFile(path);
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        state_->message(tr("Cannot open %1").arg(path), 6000);
        return false;
    }
    std::string text = f.readAll().toStdString();
    if (scriptFormat(path.toStdString(), text) == "fdx") text = fdxToFountain(text);
    return revise(QString::fromStdString(text), tr("Read Revised Draft"));
}

bool LinedScriptPanel::revise(const QString& text, const QString& label) {
    if (state_->project().script.text.empty() && text.trimmed().isEmpty()) return false;
    int found = 0;
    const bool ok = state_->edit(label.isEmpty() ? tr("Revise Script") : label, [&](Project& p, Sequence&) {
        found = reviseProjectScript(p, text.toStdString());
        return true;
    });
    refresh();
    if (editor_->isVisible()) loadTyping();
    if (ok) state_->message(tr("Script: %1 of %2 lines found in the takes").arg(found).arg(layout_.screenplay.lines.size()), 6000);
    return ok;
}

bool LinedScriptPanel::newRevision(const QString& name, const QString& colour) {
    if (state_->project().script.text.empty()) {
        state_->message(tr("Open a script first"), 5000);
        return false;
    }
    ScriptRevision r = nextScriptRevision(state_->project().script);
    if (!name.trimmed().isEmpty()) r.name = name.trimmed().toStdString();
    if (QColor c(colour); c.isValid()) r.color = c.name().toStdString();
    const bool ok = state_->edit(tr("New Script Revision"), [&](Project& p, Sequence&) { return startScriptRevision(p, r); });
    refresh();
    if (ok) state_->message(tr("Revision %1: changes from now on are marked with it").arg(QString::fromStdString(r.name)), 6000);
    return ok;
}

bool LinedScriptPanel::setNote(int line, const QString& text) {
    const auto& notes = state_->project().script.notes;
    const auto it = notes.find(line);
    if ((it == notes.end() && text.trimmed().isEmpty()) || (it != notes.end() && QString::fromStdString(it->second) == text.trimmed())) return false;
    const bool ok = state_->edit(text.trimmed().isEmpty() ? tr("Clear Script Note") : tr("Script Note"),
                                 [&](Project& p, Sequence&) { return setScriptNote(p, line, text.toStdString()); });
    refresh();
    return ok;
}

bool LinedScriptPanel::findTakes() {
    if (state_->project().script.text.empty()) {
        state_->message(tr("Open a script first"), 5000);
        return false;
    }
    int found = 0;
    const bool ok = state_->edit(tr("Find Script Takes"), [&](Project& p, Sequence&) {
        const auto before = p.script.readings;
        found = matchProjectScript(p);
        return p.script.readings != before;
    });
    refresh();
    state_->message(tr("Script: %1 of %2 lines found in the takes").arg(found).arg(layout_.screenplay.lines.size()), 6000);
    return ok;
}

bool LinedScriptPanel::removeScript() {
    if (state_->project().script.text.empty()) return false;
    const bool ok = state_->edit(tr("Remove Script"), [](Project& p, Sequence&) {
        p.script = {};
        return true;
    });
    refresh();
    if (editor_->isVisible()) loadTyping();
    return ok;
}

bool LinedScriptPanel::exportPdf(const QString& path) {
    refresh();
    QString error;
    if (!exportLinedScriptPdf(layout_, path, &error)) {
        state_->message(error, 6000);
        return false;
    }
    state_->message(tr("Wrote %n page(s) to %1", nullptr, layout_.pages).arg(QFileInfo(path).fileName()), 6000);
    return true;
}

bool LinedScriptPanel::cueLine(int line, int reading) {
    const Project& p = state_->project();
    if (line < 0 || size_t(line) >= p.script.readings.size() || p.script.readings[size_t(line)].empty()) {
        if (line >= 0) state_->message(tr("No take reads this line"), 4000);
        return false;
    }
    const auto& readings = p.script.readings[size_t(line)];
    if (reading < 0) {
        reading = 0;
        if (const Sequence* s = state_->sequence())
            if (const auto used = scriptLinesInCut(p, *s); size_t(line) < used.size() && used[size_t(line)] >= 0) reading = used[size_t(line)];
    }
    if (size_t(reading) >= readings.size()) return false;
    const ScriptReading& r = readings[size_t(reading)];
    if (!p.findMedia(r.media)) return false;
    selected_ = line;
    pages_->update();
    scroll_->ensureVisible(int(pages_->pointOf(line).x()), int(pages_->pointOf(line).y()), 0, 60);
    const double fps = state_->sequence() ? state_->sequence()->fpsValue() : 30.0;
    // (Out is the last frame played, as the Transcript panel marks words)
    const FrameTime in = FrameTime(std::floor(r.start * fps)), out = std::max(in + 1, FrameTime(std::ceil(r.end * fps)) - 1);
    emit openRequested(r.media, in, out, in);
    return true;
}

// ---- Two-up

bool LinedScriptPanel::twoUp(int line, int first, int second) {
    const Project& p = state_->project();
    const auto* readings = line >= 0 && size_t(line) < p.script.readings.size() ? &p.script.readings[size_t(line)] : nullptr;
    if (!readings || readings->size() < 2) {
        state_->message(tr("Two-Up needs two takes of the line"), 4000);
        return false;
    }
    if (first < 0) {
        first = 0;
        if (const Sequence* s = state_->sequence())
            if (const auto used = scriptLinesInCut(p, *s); size_t(line) < used.size() && used[size_t(line)] >= 0) first = used[size_t(line)];
    }
    if (second < 0) {
        // The best reading of another take (else another reading of the same one).
        for (size_t k = 0; k < readings->size() && second < 0; ++k)
            if (int(k) != first && (*readings)[k].media != (*readings)[size_t(first)].media) second = int(k);
        for (size_t k = 0; k < readings->size() && second < 0; ++k)
            if (int(k) != first) second = int(k);
    }
    if (first < 0 || second < 0 || size_t(first) >= readings->size() || size_t(second) >= readings->size() || first == second) return false;
    auto label = [&](int k) {
        const MediaItem* m = p.findMedia((*readings)[size_t(k)].media);
        QString text = m ? QString::fromStdString(m->name) : QString();
        if (m && isCircledTake(*m)) text += ' ' + tr("(circled)");
        return text;
    };
    const Screenplay sp = readScreenplay(p.script);
    QString title;
    if (size_t(line) < sp.lines.size()) {
        title = QString::fromStdString(sp.lines[size_t(line)].text).simplified();
        if (title.size() > 60) title = title.left(59) + QChar(0x2026);
        if (!sp.lines[size_t(line)].speaker.empty()) title = QString::fromStdString(sp.lines[size_t(line)].speaker) + QStringLiteral(": ") + title;
    }
    if (!twoUp_->open(p, line, first, second, label(first), label(second), title)) {
        state_->message(tr("The takes of this line cannot be shown"), 4000);
        return false;
    }
    selected_ = line;
    pages_->update();
    return true;
}

void LinedScriptPanel::closeTwoUp() { twoUp_->closeView(); }
bool LinedScriptPanel::twoUpShown() const { return !twoUp_->isHidden(); }
ViewerWidget* LinedScriptPanel::twoUpViewer() const { return twoUp_->viewer(); }
PlaybackController* LinedScriptPanel::twoUpPlayer() const { return twoUp_->player(); }
QString LinedScriptPanel::twoUpLabel(bool right) const { return twoUp_->label(right); }

// ---- Notes and revisions

void LinedScriptPanel::lineMenu(int line, const QPoint& global) {
    QMenu menu(this);
    selected_ = line;
    pages_->update();
    menu.addAction(tr("Two-Up"), this, [this, line] { twoUp(line); });
    menu.addAction(tr("Note…"), this, [this, line] { noteDialog(line); });
    if (state_->project().script.notes.count(line)) menu.addAction(tr("Clear Note"), this, [this, line] { setNote(line, {}); });
    menu.exec(global);
}

void LinedScriptPanel::noteDialog(int line) {
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Script Note"));
    dlg.setObjectName(QStringLiteral("scriptNoteDialog"));
    auto* v = new QVBoxLayout(&dlg);
    auto* text = new QPlainTextEdit(&dlg);
    text->setObjectName(QStringLiteral("scriptNoteText"));
    const auto& notes = state_->project().script.notes;
    if (const auto it = notes.find(line); it != notes.end()) text->setPlainText(QString::fromStdString(it->second));
    v->addWidget(text);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    v->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    dlg.resize(420, 200);
    if (dlg.exec() == QDialog::Accepted) setNote(line, text->toPlainText());
}

void LinedScriptPanel::revisionDialog() {
    if (state_->project().script.text.empty()) {
        state_->message(tr("Open a script first"), 5000);
        return;
    }
    const ScriptRevision next = nextScriptRevision(state_->project().script);
    QDialog dlg(this);
    dlg.setWindowTitle(tr("New Revision"));
    dlg.setObjectName(QStringLiteral("newRevisionDialog"));
    auto* form = new QFormLayout(&dlg);
    auto* name = new QLineEdit(QString::fromStdString(next.name), &dlg);
    name->setObjectName(QStringLiteral("revisionName"));
    form->addRow(tr("Name:"), name);
    QColor colour(QString::fromStdString(next.color));
    auto* pick = new QPushButton(colour.name(), &dlg);
    pick->setObjectName(QStringLiteral("revisionColour"));
    auto show = [pick](const QColor& c) {
        pick->setText(c.name());
        pick->setStyleSheet(QStringLiteral("background-color: %1; color: black").arg(c.name()));
    };
    show(colour);
    connect(pick, &QPushButton::clicked, &dlg, [&] {
        if (const QColor c = QColorDialog::getColor(colour, &dlg, tr("Revision Colour")); c.isValid()) colour = c, show(c);
    });
    form->addRow(tr("Pages:"), pick);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    if (dlg.exec() == QDialog::Accepted) newRevision(name->text(), colour.name());
}

// ---- Typing

void LinedScriptPanel::setTyping(bool on) {
    {
        const QSignalBlocker block(typeButton_);
        typeButton_->setChecked(on);
    }
    if (!on) {
        commitTyping();
        editor_->hide();
        return;
    }
    editor_->show();
    loadTyping();
    editor_->setFocus();
}

bool LinedScriptPanel::typing() const { return !editor_->isHidden(); }

void LinedScriptPanel::loadTyping() {
    const ProjectScript& s = state_->project().script;
    typedFrom_ = s.text;
    typedPending_ = false;
    commitTimer_->stop();
    layingOut_ = true;
    // (Final Draft's XML is edited as the Fountain it reads as, and kept so)
    editor_->setPlainText(QString::fromStdString(s.format == "fdx" ? fdxToFountain(s.text) : s.text));
    layingOut_ = false;
    // (formats set as the text comes in are not edits to undo)
    editor_->document()->setUndoRedoEnabled(false);
    layOutTyping();
    editor_->document()->setUndoRedoEnabled(true);
}

bool LinedScriptPanel::commitTyping() {
    commitTimer_->stop();
    if (!typedPending_) return false;
    typedPending_ = false;
    const std::string text = editor_->toPlainText().toStdString();
    if (text == state_->project().script.text) return false;
    bool ok = false;
    if (QString::fromStdString(text).trimmed().isEmpty()) {
        ok = removeScript();
    } else {
        // (a pause in the typing ends an undo step: one typed without stopping long is merged into the last)
        ok = state_->edit(
            tr("Type Script"),
            [&](Project& p, Sequence&) {
                if (p.script.text.empty()) {
                    setProjectScript(p, tr("Script").toStdString(), "fountain", text);
                } else {
                    reviseProjectScript(p, text);
                }
                return true;
            },
            QStringLiteral("scriptTyping"));
    }
    typedFrom_ = state_->project().script.text;
    refresh();
    return ok;
}

void LinedScriptPanel::layOutTyping() {
    QTextDocument* doc = editor_->document();
    const std::vector<TypedLine> kinds = fountainLineKinds(editor_->toPlainText().toStdString());
    const double ch = QFontMetricsF(editor_->font()).horizontalAdvance(QLatin1Char('M'));
    layingOut_ = true;
    QTextCursor cursor(doc);
    bool editing = false;
    size_t i = 0;
    for (QTextBlock b = doc->begin(); b.isValid(); b = b.next(), ++i) {
        const TypedLine kind = i < kinds.size() ? kinds[i] : TypedLine::Blank;
        if (b.userState() == int(kind)) continue;
        if (!editing) {
            cursor.joinPreviousEditBlock();  // (with the typing that changed it, one step of the editor's undo)
            editing = true;
        }
        QTextBlockFormat bf;
        QTextCharFormat cf;
        double indent = 0;
        switch (kind) {
            case TypedLine::Heading:
                cf.setFontWeight(QFont::Bold);
                cf.setFontCapitalization(QFont::AllUppercase);
                break;
            case TypedLine::Character:
                cf.setFontCapitalization(QFont::AllUppercase);
                indent = 22;
                break;
            case TypedLine::Parenthetical: indent = 15; break;
            case TypedLine::Dialogue: indent = 10; break;
            case TypedLine::Lyric:
                cf.setFontItalic(true);
                indent = 10;
                break;
            case TypedLine::Transition:
                cf.setFontCapitalization(QFont::AllUppercase);
                bf.setAlignment(Qt::AlignRight);
                break;
            case TypedLine::Centered: bf.setAlignment(Qt::AlignHCenter); break;
            case TypedLine::Title:
            case TypedLine::Section:
            case TypedLine::Synopsis:
            case TypedLine::Note:
            case TypedLine::Boneyard:
            case TypedLine::PageBreak: cf.setForeground(palette().color(QPalette::PlaceholderText)); break;
            default: break;
        }
        // (indents in characters at a third of a page's, so a speech fits a narrow panel; a line with none keeps the plain
        // format, as Return on an empty line in any other format only takes that format off it instead of starting a line)
        if (indent > 0) bf.setLeftMargin(indent * ch / 2);
        cursor.setPosition(b.position());
        cursor.setBlockFormat(bf);
        cursor.setPosition(b.position() + b.length() - 1, QTextCursor::KeepAnchor);
        cursor.setCharFormat(cf);
        cursor.clearSelection();
        b.setUserState(int(kind));
    }
    if (editing) cursor.endEditBlock();
    // What is typed next on a line takes its look.
    const QTextBlock current = editor_->textCursor().block();
    if (current.isValid() && current.length() > 1) {
        QTextCursor at(current);
        at.setPosition(current.position() + current.length() - 1);
        editor_->setCurrentCharFormat(at.charFormat());
    }
    layingOut_ = false;
}

}  // namespace montage
