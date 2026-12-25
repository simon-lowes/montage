#include "CaptionsPanel.h"
#include "SpellUi.h"
#include "WorkThreads.h"
#include "core/SpellCheck.h"
#include "Settings.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QEventLoop>
#include <QFutureWatcher>
#include <QProgressDialog>
#include <QtConcurrent>
#include <atomic>
#include <functional>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QSettings>
#include <QSpinBox>
#include <QTableWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

#include "DialogJobs.h"
#include "EditorState.h"
#include "Language.h"
#include "core/ProjectIO.h"
#include "ModelPacks.h"
#include "media/SoundSearch.h"
#include "media/TextReader.h"
#include "render/ImageSubtitles.h"
#include "media/LipSync.h"
#include "SpeechDialog.h"
#include "core/EditOps.h"
#include "media/AutoDuck.h"
#include "media/TextToSpeech.h"
#include "media/VoiceClone.h"
#include "media/Translator.h"
#include "media/Analysis.h"
#include "media/Proxy.h"
#include "TranscribeDialog.h"
#include "core/History.h"

namespace montage {

namespace {

constexpr int kIndexRole = Qt::UserRole;

QToolButton* button(QWidget* parent, const QString& text, const QString& tip) {
    auto* b = new QToolButton(parent);
    b->setText(text);
    b->setToolTip(tip);
    b->setAutoRaise(true);
    return b;
}

}  // namespace

CaptionsPanel::CaptionsPanel(EditorState* state, QWidget* parent) : QWidget(parent), state_(state) {
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(4, 4, 4, 4);
    auto* top = new QHBoxLayout;
    tracks_ = new QComboBox(this);
    tracks_->setToolTip(tr("Caption track"));
    tracks_->setMinimumContentsLength(10);
    top->addWidget(tracks_, 1);
    visible_ = new QCheckBox(tr("Show"), this);
    visible_->setToolTip(tr("Show this track in the viewer and use it for burn-in and embedded captions"));
    top->addWidget(visible_);
    auto* generate = button(this, tr("Generate"), tr("Make captions from the transcripts of the clips in this sequence"));
    auto* more = button(this, tr("More"), tr("Import, export, style and track options"));
    more->setPopupMode(QToolButton::InstantPopup);
    auto* menu = new QMenu(more);
    menu->addAction(tr("New Caption Track"), this, &CaptionsPanel::addTrack);
    menu->addAction(tr("Import Captions..."), this, &CaptionsPanel::importDialog);
    menu->addAction(tr("Export Captions..."), this, &CaptionsPanel::exportDialog);
    menu->addAction(tr("Translate Track..."), this, &CaptionsPanel::translateDialog)->setObjectName(QStringLiteral("translateCaptions"));
    menu->addAction(tr("Dub into English..."), this, &CaptionsPanel::dubDialog)->setObjectName(QStringLiteral("dubCaptions"));
    menu->addSeparator();
    menu->addAction(tr("Style..."), this, &CaptionsPanel::styleDialog);
    menu->addSeparator();
    menu->addAction(tr("Fix Timing"), this, [this] {
        const int n = fixTiming();
        state_->message(n ? tr("Retimed %1 captions").arg(n) : tr("No caption needed retiming"), 3000);
    })->setObjectName(QStringLiteral("fixCaptionTiming"));
    menu->addAction(tr("Shift Captions..."), this, &CaptionsPanel::shiftDialog)->setObjectName(QStringLiteral("shiftCaptions"));
    menu->addAction(tr("Sync to Two Points..."), this, &CaptionsPanel::syncDialog)->setObjectName(QStringLiteral("syncCaptions"));
    menu->addAction(tr("Find and Replace..."), this, &CaptionsPanel::findReplaceDialog)->setObjectName(QStringLiteral("replaceCaptions"));
    menu->addAction(tr("Reading Limits..."), this, &CaptionsPanel::limitsDialog)->setObjectName(QStringLiteral("captionLimits"));
    menu->addAction(tr("Detect Shot Changes"), this, &CaptionsPanel::detectShotChangesWanted)->setObjectName(QStringLiteral("detectShotChanges"));
    menu->addSeparator();
    menu->addAction(tr("Rename Track..."), this, [this] {
        const CaptionTrack* t = track();
        if (!t) return;
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Rename Track"), tr("Name:"), QLineEdit::Normal,
                                                   QString::fromStdString(t->name), &ok);
        if (ok && !name.trimmed().isEmpty())
            editTrack(tr("Rename Caption Track"), [name](CaptionTrack& tr) {
                tr.name = name.trimmed().toStdString();
                return true;
            });
    });
    menu->addAction(tr("Language..."), this, [this] {
        const CaptionTrack* t = track();
        if (!t) return;
        bool ok = false;
        const QString code = QInputDialog::getText(this, tr("Caption Language"), tr("Language code (en, fr, de...):"),
                                                   QLineEdit::Normal, QString::fromStdString(t->language), &ok);
        if (ok && !code.trimmed().isEmpty())
            editTrack(tr("Caption Language"), [code](CaptionTrack& tr) {
                tr.language = code.trimmed().toLower().toStdString();
                return true;
            });
    });
    menu->addAction(tr("Delete Track"), this, [this] {
        const Id id = track_;
        if (!id) return;
        state_->edit(tr("Delete Caption Track"), [id](Project&, Sequence& s) {
            auto it = std::find_if(s.captionTracks.begin(), s.captionTracks.end(), [id](const CaptionTrack& t) { return t.id == id; });
            if (it == s.captionTracks.end()) return false;
            s.captionTracks.erase(it);
            return true;
        });
    });
    more->setMenu(menu);
    top->addWidget(generate);
    top->addWidget(more);
    lay->addLayout(top);

    table_ = new QTableWidget(this);
    table_->setColumnCount(5);
    table_->setHorizontalHeaderLabels({tr("In"), tr("Out"), tr("Text"), QString(), QString()});
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    table_->horizontalHeaderItem(3)->setToolTip(tr("Captions that break the reading limits (More › Reading Limits)"));
    table_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    table_->horizontalHeaderItem(4)->setToolTip(tr("Where a caption sits when not at the bottom in the middle (Place)"));
    table_->verticalHeader()->hide();
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
    table_->setWordWrap(true);
    lay->addWidget(table_, 1);
    summary_ = new QLabel(this);
    summary_->setObjectName(QStringLiteral("captionCheckSummary"));
    lay->addWidget(summary_);

    auto* bottom = new QHBoxLayout;
    auto* add = button(this, tr("Add"), tr("Add a caption at the playhead"));
    auto* split = button(this, tr("Split"), tr("Split the caption under the playhead"));
    auto* merge = button(this, tr("Merge"), tr("Join the selected caption with the next one"));
    auto* del = button(this, tr("Delete"), tr("Delete the selected captions"));
    auto* place = button(this, tr("Place"), tr("Move the selected captions to the top or middle, or line them up left or right"));
    place->setObjectName(QStringLiteral("placeCaptions"));
    place->setPopupMode(QToolButton::InstantPopup);
    auto* placeMenu = new QMenu(place);
    const struct {
        const char* name;
        QString text;
        int vertical, align;
    } places[] = {{"placeBottom", tr("Bottom"), kCaptionBottom, -1}, {"placeTop", tr("Top"), kCaptionTop, -1},
                  {"placeMiddle", tr("Middle"), kCaptionMiddle, -1},  {nullptr, {}, 0, 0},
                  {"placeLeft", tr("Left"), -1, kCaptionLeft},        {"placeCentre", tr("Centre"), -1, kCaptionCentre},
                  {"placeRight", tr("Right"), -1, kCaptionRight}};
    for (const auto& pl : places) {
        if (!pl.name) {
            placeMenu->addSeparator();
            continue;
        }
        const int v = pl.vertical, a = pl.align;
        placeMenu->addAction(pl.text, this, [this, v, a] { placeCaptions(v, a); })->setObjectName(QString::fromLatin1(pl.name));
    }
    placeMenu->addSeparator();
    placeMenu->addAction(tr("Move Above Titles"), this, [this] {
        const int n = raiseOverTitles();
        state_->message(n ? tr("Moved %1 captions to the top, clear of titles").arg(n) : tr("No caption is over a low title"), 3000);
    })->setObjectName(QStringLiteral("raiseCaptions"));
    place->setMenu(placeMenu);
    auto* italic = button(this, tr("Italic"), tr("Put the selected captions in italics (a voice off screen, a song), or back upright"));
    italic->setObjectName(QStringLiteral("italicCaptions"));
    connect(italic, &QToolButton::clicked, this, [this] { toggleItalic(); });
    for (QToolButton* b : {add, split, merge, del, place, italic}) bottom->addWidget(b);
    bottom->addStretch();
    lay->addLayout(bottom);

    connect(generate, &QToolButton::clicked, this, &CaptionsPanel::generateDialog);
    connect(add, &QToolButton::clicked, this, &CaptionsPanel::addAtPlayhead);
    connect(split, &QToolButton::clicked, this, &CaptionsPanel::splitAtPlayhead);
    connect(merge, &QToolButton::clicked, this, &CaptionsPanel::mergeWithNext);
    connect(del, &QToolButton::clicked, this, &CaptionsPanel::deleteSelected);
    connect(tracks_, &QComboBox::activated, this, [this](int i) { setCurrentTrack(tracks_->itemData(i).toULongLong()); });
    connect(visible_, &QCheckBox::clicked, this, [this](bool on) {
        editTrack(on ? tr("Show Captions") : tr("Hide Captions"), [on](CaptionTrack& t) {
            t.visible = on;
            return true;
        });
    });
    connect(table_, &QTableWidget::itemChanged, this, &CaptionsPanel::itemChanged);
    // Spelling: misspelt words underlined in the text, and on right-click the suggestions for each.
    table_->setItemDelegateForColumn(2, new SpellDelegate(state_, [this](const QModelIndex&) {
        const CaptionTrack* t = track();
        return t ? QString::fromStdString(t->language) : QString();
    }, table_));
    table_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(table_, &QWidget::customContextMenuRequested, this, [this](const QPoint& pt) {
        const QModelIndex at = table_->indexAt(pt);
        if (QMenu* menu = spellingMenu(at.row())) {
            menu->setAttribute(Qt::WA_DeleteOnClose);
            menu->popup(table_->viewport()->mapToGlobal(pt));
        }
    });
    connect(table_, &QTableWidget::cellClicked, this, [this](int row, int) {
        const CaptionTrack* t = track();
        if (t && row >= 0 && size_t(row) < t->captions.size()) state_->setPlayhead(t->captions[size_t(row)].start);
    });
    connect(state_, &EditorState::projectChanged, this, &CaptionsPanel::rebuild);
    connect(state_, &EditorState::sequenceSwitched, this, &CaptionsPanel::rebuild);
    connect(state_, &EditorState::playheadChanged, this, &CaptionsPanel::followPlayhead);
    rebuild();
}

const CaptionTrack* CaptionsPanel::track() const {
    const Sequence* s = state_->sequence();
    if (!s) return nullptr;
    for (const auto& t : s->captionTracks)
        if (t.id == track_) return &t;
    return nullptr;
}

void CaptionsPanel::setCurrentTrack(Id id) {
    track_ = id;
    rebuild();
}

bool CaptionsPanel::editTrack(const QString& label, const std::function<bool(CaptionTrack&)>& fn, const QString& mergeKey) {
    const Id id = track_;
    return state_->edit(label, [id, fn](Project&, Sequence& s) {
        for (auto& t : s.captionTracks)
            if (t.id == id) {
                if (!fn(t)) return false;
                normalizeCaptions(t.captions);
                return true;
            }
        return false;
    }, mergeKey);
}

void CaptionsPanel::rebuild() {
    rebuilding_ = true;
    const Sequence* s = state_->sequence();
    tracks_->clear();
    if (s) {
        if (!track() && !s->captionTracks.empty()) track_ = s->captionTracks.front().id;
        for (const auto& t : s->captionTracks) {
            tracks_->addItem(QString::fromStdString(t.name) + QStringLiteral(" (%1)").arg(QString::fromStdString(t.language)),
                             QVariant::fromValue<qulonglong>(t.id));
            if (t.id == track_) tracks_->setCurrentIndex(tracks_->count() - 1);
        }
    }
    const CaptionTrack* t = track();
    if (!t) track_ = 0;
    tracks_->setEnabled(t != nullptr);
    visible_->setEnabled(t != nullptr);
    visible_->setChecked(t && t->visible);
    const int keepRow = table_->currentRow();
    table_->setRowCount(0);
    const CaptionLimits lim = limits();
    const std::vector<unsigned> problems = t && s ? checkCaptions(t->captions, s->fps, lim, shotChanges()) : std::vector<unsigned>();
    const int flagged = int(std::count_if(problems.begin(), problems.end(), [](unsigned v) { return v != 0; }));
    // Misspelt words, caption by caption (in the track's language).
    std::vector<std::vector<Misspelling>> spelling(t ? t->captions.size() : 0);
    int misspelt = 0;
    if (const SpellChecker* sc = t ? activeChecker(QString::fromStdString(t->language)) : nullptr)
        for (size_t i = 0; i < t->captions.size(); ++i) {
            spelling[i] = sc->check(t->captions[i].text, state_->project().vocabulary);
            misspelt += !spelling[i].empty();
        }
    QString summary = !t || t->captions.empty() ? QString()
                      : flagged                 ? tr("%1 of %2 captions break the reading limits").arg(flagged).arg(t->captions.size())
                                                : tr("All %1 captions are within the reading limits").arg(t->captions.size());
    if (misspelt) summary += tr("; %n with spelling mistakes", "", misspelt);
    // (the shot changes inside its clips are looked for as the check runs, and the check runs again when found)
    if (t && s && !t->captions.empty() && lookForShotChanges(false) > 0)
        summary += tr("; looking for shot changes in %n clip(s)", "", shotChangeLooks());
    summary_->setText(summary);
    if (t && s) {
        table_->setRowCount(int(t->captions.size()));
        for (size_t i = 0; i < t->captions.size(); ++i) {
            const Caption& c = t->captions[i];
            auto* in = new QTableWidgetItem(QString::fromStdString(formatTimecode(c.start, s->fps)));
            auto* out = new QTableWidgetItem(QString::fromStdString(formatTimecode(c.end, s->fps)));
            auto* text = new QTableWidgetItem(QString::fromStdString(c.text));
            if (c.italic) {
                QFont f = text->font();
                f.setItalic(true);
                text->setFont(f);
            }
            // What it breaks, if anything: a warning sign with the details as its tooltip.
            auto* check = new QTableWidgetItem(problems[i] || !spelling[i].empty() ? QStringLiteral("\u26A0") : QString());
            check->setFlags(check->flags() & ~Qt::ItemIsEditable);
            if (problems[i] || !spelling[i].empty()) {
                QStringList tip;
                if (problems[i]) tip << QString::fromStdString(describeCaptionIssues(problems[i], c, s->fps, lim, [](const std::string& t) { return language::engine(t).toStdString(); }));
                if (!spelling[i].empty()) {
                    QStringList words;
                    for (const Misspelling& m : spelling[i]) words << QString::fromStdString(m.word);
                    tip << tr("Spelling: %1").arg(words.join(", "));
                }
                check->setToolTip(tip.join('\n'));
                check->setForeground(QColor(230, 160, 40));
            }
            // Its place, when not the usual: arrows up or to the middle, and to a side.
            QString where = c.vertical == kCaptionTop ? QStringLiteral("\u2191") : c.vertical == kCaptionMiddle ? QStringLiteral("\u2195") : QString();
            where += c.align == kCaptionLeft ? QStringLiteral("\u2190") : c.align == kCaptionRight ? QStringLiteral("\u2192") : QString();
            auto* placeItem = new QTableWidgetItem(where);
            placeItem->setFlags(placeItem->flags() & ~Qt::ItemIsEditable);
            if (!where.isEmpty()) placeItem->setToolTip(language::engine(captionPlaceName(c)));
            for (auto* item : {in, out, text, check, placeItem}) item->setData(kIndexRole, int(i));
            table_->setItem(int(i), 0, in);
            table_->setItem(int(i), 1, out);
            table_->setItem(int(i), 2, text);
            table_->setItem(int(i), 3, check);
            table_->setItem(int(i), 4, placeItem);
        }
        table_->resizeRowsToContents();
        if (keepRow >= 0 && keepRow < table_->rowCount()) table_->setCurrentCell(keepRow, 2);
    }
    rebuilding_ = false;
    followPlayhead(state_->playhead());
}

void CaptionsPanel::followPlayhead(FrameTime t) {
    const CaptionTrack* tr = track();
    if (!tr) return;
    const QBrush now = palette().brush(QPalette::Highlight);
    const int at = [&] {
        const Caption* c = captionAt(*tr, t);
        return c ? int(c - tr->captions.data()) : -1;
    }();
    // (not an edit: a font changed on an item reports it as changed, which would retime the caption and end a drag on
    // the timeline in its first move)
    const bool was = rebuilding_;
    rebuilding_ = true;
    for (int r = 0; r < table_->rowCount(); ++r)
        if (QTableWidgetItem* item = table_->item(r, 0); item && item->font().bold() != (r == at)) {
            QFont f = item->font();
            f.setBold(r == at);
            item->setFont(f);
        }
    rebuilding_ = was;
}

QMenu* CaptionsPanel::spellingMenu(int row) {
    const CaptionTrack* t = track();
    const SpellChecker* sc = t ? activeChecker(QString::fromStdString(t->language)) : nullptr;
    if (!sc || row < 0 || size_t(row) >= t->captions.size()) return nullptr;
    const std::vector<Misspelling> bad = sc->check(t->captions[size_t(row)].text, state_->project().vocabulary);
    if (bad.empty()) return nullptr;
    auto* menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("captionSpellingMenu"));
    for (const Misspelling& m : bad) {
        const QString word = QString::fromStdString(m.word);
        QMenu* sub = menu->addMenu(word);
        const std::vector<std::string> suggestions = sc->suggest(m.word);
        for (const std::string& sug : suggestions) {
            const QString with = QString::fromStdString(sug);
            const int start = m.start, len = m.length;
            sub->addAction(with, this, [this, row, start, len, word, with] {
                editTrack(tr("Correct Spelling"), [row, start, len, word, with](CaptionTrack& tr) {
                    if (size_t(row) >= tr.captions.size()) return false;
                    QString text = QString::fromStdString(tr.captions[size_t(row)].text);
                    if (text.mid(start, len).replace(QChar(0x2019), '\'') != QString(word).replace(QChar(0x2019), '\'')) return false;
                    text.replace(start, len, with);
                    tr.captions[size_t(row)].text = text.toStdString();
                    return true;
                });
            });
        }
        if (suggestions.empty()) sub->addAction(tr("No suggestions"))->setEnabled(false);
        sub->addSeparator();
        sub->addAction(tr("Add to Dictionary"), this, [this, word] { learnSpelling(state_, word); })->setObjectName(QStringLiteral("learnSpelling"));
    }
    return menu;
}

void CaptionsPanel::editCaption(Id track, int index) {
    setCurrentTrack(track);
    if (index < 0 || index >= table_->rowCount()) return;
    table_->setCurrentCell(index, 2);
    table_->scrollToItem(table_->item(index, 2));
    table_->editItem(table_->item(index, 2));
}

void CaptionsPanel::itemChanged(QTableWidgetItem* item) {
    if (rebuilding_ || !item) return;
    const int i = item->data(kIndexRole).toInt();
    const Sequence* s = state_->sequence();
    if (!s) return;
    const QString value = item->text();
    if (item->column() >= 3) return;
    if (item->column() == 2) {
        editTrack(tr("Edit Caption"), [i, value](CaptionTrack& t) {
            if (size_t(i) >= t.captions.size()) return false;
            t.captions[size_t(i)].text = value.toStdString();
            return true;
        }, QStringLiteral("caption-text-%1").arg(i));
        return;
    }
    FrameTime f = 0;
    if (!parseTimecode(value.toStdString(), s->fps, f)) {
        state_->message(tr("Not a timecode: %1").arg(value));
        QMetaObject::invokeMethod(this, &CaptionsPanel::rebuild, Qt::QueuedConnection);
        return;
    }
    const bool in = item->column() == 0;
    const bool ok = editTrack(in ? tr("Caption In") : tr("Caption Out"), [i, f, in](CaptionTrack& t) {
        if (size_t(i) >= t.captions.size()) return false;
        Caption& c = t.captions[size_t(i)];
        if (in) c.start = std::min(f, c.end - 1);
        else c.end = std::max(f, c.start + 1);
        return true;
    });
    if (!ok) QMetaObject::invokeMethod(this, &CaptionsPanel::rebuild, Qt::QueuedConnection);
}

Id CaptionsPanel::translateTrack(const std::string& to, QString* error) {
    const CaptionTrack* src = track();
    if (!src || src->captions.empty()) {
        if (error) *error = tr("There are no captions to translate");
        return 0;
    }
    const std::string from = src->language.empty() ? "en" : src->language;
    if (translationRoute(from, to).empty()) {
        if (error)
            *error = tr("There is no translation from %1 to %2")
                         .arg(language::engine(translationLanguageName(from)), language::engine(translationLanguageName(to)));
        return 0;
    }
    // Translating takes a while: a background job (DialogJobs.h, "captions-translate" in DialogTasks.cpp), watched
    // behind its progress dialog or left to run; the new track is added as one undo step when it ends.
    const QJsonObject input{{"sequence", QString::number(state_->sequence()->id)}, {"track", QString::number(src->id)}, {"to", QString::fromStdString(to)}};
    const TaskOutcome r = DialogJobs::of(this)->run(state_, QStringLiteral("captions-translate"), tr("Translating captions…"), input, this);
    if (r.how == TaskOutcome::Failed && error) *error = r.error;
    if (!r.done() || !r.applied.value("changed").toBool()) return 0;
    const Id created = Id(r.applied.value("track").toString().toULongLong());
    if (created) setCurrentTrack(created);
    return created;
}

void CaptionsPanel::translateDialog() {
    const CaptionTrack* src = track();
    if (!src || src->captions.empty()) {
        state_->message(tr("There are no captions to translate"));
        return;
    }
    if (!translatorAvailable()) {
        QMessageBox::information(this, tr("Translate Captions"), tr("This build of Montage cannot translate: it was built without ONNX Runtime."));
        return;
    }
    const std::string from = src->language.empty() ? "en" : src->language;
    QStringList names;
    std::vector<std::string> codes;
    for (const TranslationLanguage& l : translationLanguages())
        if (l.code != from && !translationRoute(from, l.code).empty()) {
            names << language::engine(l.name);
            codes.push_back(l.code);
        }
    if (codes.empty()) {
        state_->message(tr("There is no translation from %1").arg(language::engine(translationLanguageName(from))));
        return;
    }
    bool ok = false;
    const QString pick = QInputDialog::getItem(this, tr("Translate Captions"),
                                               tr("Translate \"%1\" (%2) into:").arg(QString::fromStdString(src->name),
                                                                                   language::engine(translationLanguageName(from))),
                                               names, 0, false, &ok);
    if (!ok) return;
    const std::string to = codes[size_t(names.indexOf(pick))];
    for (const ModelPack* pack : translationRoute(from, to))
        if (!ensureModelPack(window(), *pack, tr("Translate Captions"),
                             tr("Translation runs on this computer with Opus-MT (University of Helsinki, CC-BY-4.0), one model per language pair.")))
            return;
    QString error;
    if (!translateTrack(to, &error) && !error.isEmpty()) QMessageBox::warning(this, tr("Translate Captions"), error);
}

CaptionsPanel::DubResult CaptionsPanel::dub(const std::string& voice, double duckDb, QString* error, const ClonedVoice* clone, bool lipSync) {
    DubResult r;
    const CaptionTrack* src = track();
    if (!src || src->captions.empty()) {
        if (error) *error = tr("There are no captions to dub");
        return r;
    }
    const std::string from = src->language.empty() ? "en" : src->language, to = clone ? clone->language : "en";
    r.captions = from == to ? src->id : translateTrack(to, error);
    if (!r.captions) return r;
    const Sequence* s = state_->sequence();
    int index = -1;
    for (int i = 0; i < int(s->captionTracks.size()); ++i)
        if (s->captionTracks[size_t(i)].id == r.captions) index = i;
    r.clips = generateSpeech(state_, captionLines(*s, index), voice, 1.0, -1, window(), error, clone);
    if (r.clips.empty()) return r;
    const auto at = edit::locate(*state_->sequence(), r.clips.front());
    if (!at) return r;
    r.audioTrack = at->track.index;
    // Part of the same undo step as the speech.
    state_->amend([&](Project& p, Sequence& sq) {
        const CloneLanguage* lang = findCloneLanguage(to);
        sq.audioTracks[size_t(r.audioTrack)].name =
            (clone && lang ? tr("Dub (%1)").arg(QString::fromUtf8(lang->name)) : tr("Dub (English)")).toStdString();
        if (duckDb < 0) {
            DuckOptions o;
            o.amountDb = std::max(-60.0, duckDb);
            const Spans spans = clipSpans(sq, r.audioTrack, o.minPause);
            for (int i = 0; i < int(sq.audioTracks.size()); ++i)
                if (i != r.audioTrack)
                    for (Clip& c : sq.audioTracks[size_t(i)].clips) r.ducked += duckClip(c, sq, spans, o) ? 1 : 0;
        }
        if (lipSync) r.lipSynced = edit::lipSyncToTrack(p, sq, r.audioTrack);
        return true;
    });
    return r;
}

void CaptionsPanel::dubDialog() {
    const CaptionTrack* src = track();
    if (!src || src->captions.empty()) {
        state_->message(tr("There are no captions to dub"));
        return;
    }
    if (!translatorAvailable() || !ttsAvailable()) {
        QMessageBox::information(this, tr("Dub into English"), tr("This build of Montage cannot dub: it was built without ONNX Runtime."));
        return;
    }
    const std::string from = src->language.empty() ? "en" : src->language;
    // In the speaker's own voice, into any language voice cloning speaks that the track can be translated into.
    std::vector<const CloneLanguage*> cloneTargets;
    if (voiceCloneAvailable())
        for (const CloneLanguage& l : voiceCloneLanguages())
            // (Not Japanese: translations come in kanji, and the voice model reads Japanese in kana.)
            if (std::string(l.code) != "ja" && (l.code == from || !translationRoute(from, l.code).empty())) cloneTargets.push_back(&l);
    const auto toEnglish = from == "en" ? std::vector<const ModelPack*>{} : translationRoute(from, "en");
    if (from != "en" && toEnglish.empty() && cloneTargets.empty()) {
        state_->message(tr("There is no translation from %1 to English").arg(language::engine(translationLanguageName(from))));
        return;
    }
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Dub"));
    dlg.setObjectName(QStringLiteral("dubDialog"));
    auto* lay = new QVBoxLayout(&dlg);
    auto* about = new QLabel(tr("Speaks \"%1\" (%2) with an AI voice on a new audio track, each caption at its time, translated first "
                                "where it is in another language, and lowers the other audio under it. The voice is an English "
                                "one, or the speaker's own, cloned, in any of the languages listed under Into.")
                                 .arg(QString::fromStdString(src->name), language::engine(translationLanguageName(from))),
                             &dlg);
    about->setWordWrap(true);
    lay->addWidget(about);
    auto* form = new QFormLayout;
    auto* voice = new QComboBox(&dlg);
    voice->setObjectName(QStringLiteral("dubVoice"));
    if (from == "en" || !toEnglish.empty())
        for (const TtsVoice& v : ttsVoices()) voice->addItem(QString::fromStdString(v.name) + tr(" (English)"), QString::fromStdString(v.id));
    if (!cloneTargets.empty()) {
        if (voice->count()) voice->insertSeparator(voice->count());
        voice->addItem(tr("The speaker's own voice (cloned)"), QStringLiteral("clone"));
    }
    form->addRow(tr("Voice:"), voice);
    auto* language = new QComboBox(&dlg);
    language->setObjectName(QStringLiteral("dubLanguage"));
    for (const CloneLanguage* l : cloneTargets) language->addItem(language::engine(l->name), QString::fromUtf8(l->code));
    language->setCurrentIndex(std::max(0, language->findData(QStringLiteral("en"))));
    form->addRow(tr("Into:"), language);
    // The picture under the dub with its speaker's mouth redrawn to say it (Lip Sync on those clips).
    auto* lips = new QCheckBox(tr("Lip-sync the speaker's picture to the dub"), &dlg);
    lips->setObjectName(QStringLiteral("dubLipSync"));
    lips->setVisible(lipSyncAvailable());
    form->addRow(QString(), lips);
    auto* consent = new QCheckBox(&dlg);
    consent->setObjectName(QStringLiteral("dubConsent"));
    form->addRow(QString(), consent);
    auto* duck = new QDoubleSpinBox(&dlg);
    duck->setObjectName(QStringLiteral("dubDuck"));
    duck->setRange(-60, 0);
    duck->setValue(-18);
    duck->setSuffix(tr(" dB"));
    duck->setToolTip(tr("How far the original audio is lowered while the dub speaks (0 leaves it as it is)"));
    form->addRow(tr("Lower the original by:"), duck);
    lay->addLayout(form);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Dub"));
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(buttons);
    auto update = [&] {
        const bool clone = voice->currentData().toString() == QLatin1String("clone"), synced = lips->isChecked();
        language->setVisible(clone);
        if (QWidget* label = form->labelForField(language)) label->setVisible(clone);
        consent->setVisible(clone || synced);
        consent->setText(clone && synced ? tr("I have the speaker's consent to clone their voice and redraw their mouth")
                         : clone         ? tr("I have the speaker's consent to clone their voice")
                                         : tr("I have the speaker's consent to redraw their mouth"));
        buttons->button(QDialogButtonBox::Ok)->setEnabled(!(clone || synced) || consent->isChecked());
    };
    connect(voice, &QComboBox::currentIndexChanged, &dlg, update);
    connect(lips, &QCheckBox::toggled, &dlg, update);
    connect(consent, &QCheckBox::toggled, &dlg, update);
    update();
    if (dlg.exec() != QDialog::Accepted) return;
    const bool cloning = voice->currentData().toString() == QLatin1String("clone");
    const bool lipSync = lips->isChecked();
    if ((cloning || lipSync) && !consent->isChecked()) return;
    if (lipSync && !ensureLipSyncModels(window())) return;
    const std::string to = cloning ? language->currentData().toString().toStdString() : "en";
    for (const ModelPack* pack : from == to ? std::vector<const ModelPack*>{} : translationRoute(from, to))
        if (!ensureModelPack(window(), *pack, tr("Dub"),
                             tr("Translation runs on this computer with Opus-MT (University of Helsinki, CC-BY-4.0), one model per language pair.")))
            return;
    QString error;
    ClonedVoice clone;
    if (cloning) {
        // The voice heard under the first caption.
        if (!voiceAt(state_->project(), *state_->sequence(), src->captions.front().start, clone, &error)) {
            QMessageBox::warning(this, tr("Dub"), error);
            return;
        }
        clone.language = to;
    }
    const DubResult r = dub(voice->currentData().toString().toStdString(), duck->value(), &error, cloning ? &clone : nullptr, lipSync);
    if (r.clips.empty()) {
        if (!error.isEmpty() && error != QLatin1String("Cancelled")) QMessageBox::warning(this, tr("Dub"), error);
        return;
    }
    const QString name = QString::fromStdString(state_->sequence()->audioTracks[size_t(r.audioTrack)].name);
    state_->message(lipSync ? tr("Dubbed %1 captions onto %2, with Lip Sync on %3 picture clip(s) (shown once rendered)")
                                  .arg(r.clips.size())
                                  .arg(name)
                                  .arg(r.lipSynced)
                            : tr("Dubbed %1 captions onto %2").arg(r.clips.size()).arg(name));
}

void CaptionsPanel::addTrack() {
    const Sequence* s = state_->sequence();
    if (!s) return;
    Id created = 0;
    const int n = int(s->captionTracks.size()) + 1;
    state_->edit(tr("New Caption Track"), [&created, n, this](Project& p, Sequence& sq) {
        CaptionTrack t;
        t.id = p.newId();
        t.name = (n == 1 ? tr("Subtitles") : tr("Subtitles %1").arg(n)).toStdString();
        sq.captionTracks.push_back(t);
        created = t.id;
        return true;
    });
    if (created) setCurrentTrack(created);
}

int CaptionsPanel::generateFromTranscripts(const CaptionRules& rules) {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    const std::vector<Caption> caps = captionsFromTranscripts(state_->project(), *s, rules);
    if (caps.empty()) return 0;
    Id id = track_;
    state_->edit(tr("Generate Captions"), [&id, &caps, this](Project& p, Sequence& sq) {
        CaptionTrack* t = nullptr;
        for (auto& tr : sq.captionTracks)
            if (tr.id == id) t = &tr;
        if (!t) {
            sq.captionTracks.push_back(CaptionTrack{});
            t = &sq.captionTracks.back();
            t->id = id = p.newId();
            t->name = tr("Subtitles").toStdString();
            // Label the track with the transcripts' language.
            for (const auto& m : p.media)
                if (m.transcript && !m.transcript->language.empty()) {
                    t->language = m.transcript->language;
                    break;
                }
        }
        t->captions = caps;
        return true;
    });
    setCurrentTrack(id);
    return int(caps.size());
}

void CaptionsPanel::generateDialog() {
    const Sequence* s = state_->sequence();
    if (!s) return;
    // Media in the cut that has sound but no transcript yet.
    std::vector<Id> untranscribed;
    bool anyTranscript = false;
    for (const auto* list : {&s->audioTracks, &s->videoTracks})
        for (const auto& tr : *list)
            for (const auto& c : tr.clips)
                if (const MediaItem* m = state_->project().findMedia(c.mediaId); m && m->hasAudio && !m->path.empty()) {
                    if (m->transcript) anyTranscript = true;
                    else if (std::find(untranscribed.begin(), untranscribed.end(), m->id) == untranscribed.end())
                        untranscribed.push_back(m->id);
                }
    if (!untranscribed.empty()) {
        QMessageBox box(QMessageBox::Question, tr("Generate Captions"),
                        tr("%n clip(s) in this sequence have not been transcribed yet. Transcribe them first? "
                           "Click Generate again when it finishes.",
                           "", int(untranscribed.size())),
                        QMessageBox::NoButton, this);
        auto* transcribe = box.addButton(tr("Transcribe..."), QMessageBox::AcceptRole);
        QPushButton* skip = anyTranscript ? box.addButton(tr("Use Existing Transcripts"), QMessageBox::ActionRole) : nullptr;
        box.addButton(QMessageBox::Cancel);
        box.exec();
        if (box.clickedButton() == transcribe) {
            TranscribeDialog dlg(int(untranscribed.size()), this);
            if (dlg.exec() == QDialog::Accepted) startTranscription(state_, untranscribed, dlg.options(), this);
            return;
        }
        if (!skip || box.clickedButton() != skip) return;
    } else if (!anyTranscript) {
        QMessageBox::information(this, tr("Generate Captions"), tr("There is no speech in this sequence to caption."));
        return;
    }
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Generate Captions"));
    dlg.setObjectName(QStringLiteral("generateCaptionsDialog"));
    auto* form = new QFormLayout(&dlg);
    QSettings settings = appSettings();
    auto* chars = new QSpinBox(&dlg);
    chars->setRange(16, 80);
    chars->setValue(settings.value("captions/lineChars", 42).toInt());
    auto* lines = new QSpinBox(&dlg);
    lines->setRange(1, 3);
    lines->setValue(settings.value("captions/maxLines", 2).toInt());
    auto* secs = new QDoubleSpinBox(&dlg);
    secs->setRange(1, 15);
    secs->setSuffix(tr(" s"));
    secs->setValue(settings.value("captions/maxSeconds", 7.0).toDouble());
    // Subtitles, or captions for the deaf and hard of hearing (with sounds, songs and speakers written in).
    auto* kind = new QComboBox(&dlg);
    kind->setObjectName(QStringLiteral("captionKind"));
    kind->addItem(tr("Subtitles (the dialogue)"));
    kind->addItem(tr("For the deaf and hard of hearing (SDH)"));
    kind->setCurrentIndex(settings.value("captions/sdh", false).toBool() ? 1 : 0);
    auto* style = new QComboBox(&dlg);
    style->setObjectName(QStringLiteral("sdhStyle"));
    style->addItem(tr("Brackets: [Door slams]  [Anna] Over here!"), int(kSdhBrackets));
    style->addItem(tr("Capitals: [DOOR SLAMS]  ANNA: Over here!"), int(kSdhCapitals));
    style->addItem(tr("Colours: DOOR SLAMS, a colour for each speaker"), int(kSdhColours));
    style->setCurrentIndex(std::clamp(settings.value("captions/sdhStyle", 0).toInt(), 0, 2));
    auto* sounds = new QPushButton(tr("Sounds..."), &dlg);
    sounds->setToolTip(tr("The sounds the captions describe, saved with the project"));
    connect(sounds, &QPushButton::clicked, this, [this] { editSoundCaptions(); });
    auto* styleRow = new QWidget(&dlg);
    auto* styleBox = new QHBoxLayout(styleRow);
    styleBox->setContentsMargins(0, 0, 0, 0);
    styleBox->addWidget(style, 1);
    styleBox->addWidget(sounds);
    form->addRow(tr("Captions:"), kind);
    form->addRow(tr("SDH style:"), styleRow);
    form->addRow(tr("Characters per line:"), chars);
    form->addRow(tr("Lines per caption:"), lines);
    form->addRow(tr("Longest caption:"), secs);
    QLabel* note = nullptr;
    if (track()) {
        note = new QLabel(tr("Replaces the captions in \"%1\".").arg(QString::fromStdString(track()->name)), &dlg);
        form->addRow(note);
    }
    auto showKind = [kind, styleRow, note] {
        const bool sdh = kind->currentIndex() == 1;
        styleRow->setEnabled(sdh);
        if (note) note->setVisible(!sdh);  // SDH captions go on a track of their own
    };
    connect(kind, &QComboBox::currentIndexChanged, &dlg, showKind);
    showKind();
    auto* box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(box, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(box, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(box);
    if (dlg.exec() != QDialog::Accepted) return;
    settings.setValue("captions/lineChars", chars->value());
    settings.setValue("captions/maxLines", lines->value());
    settings.setValue("captions/maxSeconds", secs->value());
    settings.setValue("captions/sdh", kind->currentIndex() == 1);
    settings.setValue("captions/sdhStyle", style->currentIndex());
    CaptionRules rules;
    rules.lineChars = chars->value();
    rules.maxLines = lines->value();
    rules.maxSeconds = secs->value();
    if (kind->currentIndex() == 1) {
        // Sounds are heard with What's Heard's model; without it the draft has no sound cues.
        if (soundSearchAvailable())
            ensureModelPack(this, soundModel(), tr("Generate Captions"),
                            tr("Sounds are recognised by CLAP (LAION, Apache-2.0), which runs on this computer. Without it the captions "
                               "describe no sounds."));
        SdhDraftOptions o;
        o.rules = rules;
        o.sdh.style = SdhStyle(style->currentData().toInt());
        QString error;
        const int n = draftSdh(o, &error);
        if (!n && !error.isEmpty()) QMessageBox::warning(this, tr("Generate Captions"), error);
        return;
    }
    const int n = generateFromTranscripts(rules);
    state_->message(n ? tr("Generated %n caption(s)", "", n) : tr("No transcribed speech is heard in this sequence"));
}

int CaptionsPanel::draftSdh(const SdhDraftOptions& options, QString* error) {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    // Listening, looking and reading take a while: a background job (DialogJobs.h, "captions-sdh" in DialogTasks.cpp),
    // watched behind its progress dialog or left to run; the SDH track is added as one undo step when it ends.
    const SdhOptions& sdh = options.sdh;
    const CaptionRules& rules = options.rules;
    const QJsonObject o{{"sdh", QJsonObject{{"style", int(sdh.style)},
                                            {"minSeconds", sdh.minSeconds},
                                            {"maxSeconds", sdh.maxSeconds},
                                            {"gapFrames", sdh.gapFrames},
                                            {"mergeSeconds", sdh.mergeSeconds},
                                            {"speakerLabels", sdh.speakerLabels},
                                            {"lyrics", sdh.lyrics},
                                            {"lineChars", sdh.lineChars},
                                            {"maxLines", sdh.maxLines}}},
                        {"rules", QJsonObject{{"lineChars", rules.lineChars}, {"maxLines", rules.maxLines}, {"maxSeconds", rules.maxSeconds}, {"minSeconds", rules.minSeconds}}},
                        {"threshold", options.threshold},
                        {"loudDb", options.loudDb},
                        {"minSoundSeconds", options.minSoundSeconds},
                        {"sounds", options.sounds},
                        {"faces", options.faces},
                        {"readText", options.readText}};
    const QJsonObject input{{"sequence", QString::number(s->id)}, {"options", o}};
    const TaskOutcome r =
        DialogJobs::of(this)->run(state_, QStringLiteral("captions-sdh"), tr("Drafting captions for the deaf and hard of hearing…"), input, this);
    if (r.how == TaskOutcome::Failed && error) *error = r.error;
    if (!r.done() || !r.applied.value("changed").toBool()) return 0;
    setCurrentTrack(Id(r.applied.value("track").toString().toULongLong()));
    state_->message(r.applied.value("message").toString(), 8000);
    return r.applied.value("captions").toInt();
}

void CaptionsPanel::editSoundCaptions() {
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Sounds to Caption"));
    dlg.setObjectName(QStringLiteral("soundsToCaptionDialog"));
    auto* layout = new QVBoxLayout(&dlg);
    layout->addWidget(new QLabel(tr("One sound a line, as its caption reads (\"Door slams\"), optionally followed by | and what it "
                                    "sounds like (\"Door slams|a door slamming shut\"). The project keeps its own list."),
                                 &dlg));
    auto* edit = new QPlainTextEdit(&dlg);
    edit->setObjectName(QStringLiteral("soundCaptions"));
    QStringList entries;
    for (const std::string& e : soundCaptionsFor(state_->project())) entries << QString::fromStdString(e);
    edit->setPlainText(entries.join('\n'));
    layout->addWidget(edit);
    auto* box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::RestoreDefaults, &dlg);
    connect(box, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(box, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(box->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, edit, [edit] {
        QStringList all;
        for (const std::string& e : defaultSoundCaptions()) all << QString::fromStdString(e);
        edit->setPlainText(all.join('\n'));
    });
    layout->addWidget(box);
    dlg.resize(520, 480);
    if (dlg.exec() != QDialog::Accepted) return;
    std::vector<std::string> list;
    for (const QString& line : edit->toPlainText().split('\n'))
        if (!line.trimmed().isEmpty()) list.push_back(line.trimmed().toStdString());
    if (list == defaultSoundCaptions()) list.clear();  // the ready-made list, which stays current
    if (list == state_->project().soundCaptions) return;
    state_->edit(tr("Sounds to Caption"), [&list](Project& p, Sequence&) {
        p.soundCaptions = list;
        return true;
    });
}

bool CaptionsPanel::importFile(const QString& path, QString* error) {
    const Sequence* s = state_->sequence();
    QFile f(path);
    if (!s || !f.open(QIODevice::ReadOnly)) {
        if (error) *error = tr("Cannot read %1").arg(path);
        return false;
    }
    const QString suffix = QFileInfo(path).suffix().toLower();
    ImageSubtitleFormat pictures;
    // (Containers of pictures, a video perhaps, are not read into memory.)
    if (imageSubtitleFormatFor(suffix.toStdString(), pictures) || suffix == "mks" || suffix == "mkv") return importPictures(path, error);
    const std::string data = f.readAll().toStdString();
    if (isImscImage(data)) return importPictures(path, error);
    std::vector<Caption> caps;
    std::string err;
    if (!parseSubtitles(data, s->fps, caps, &err)) {
        if (error) *error = QString::fromStdString(err);
        return false;
    }
    Id id = 0;
    const QString name = QFileInfo(path).completeBaseName();
    state_->edit(tr("Import Captions"), [&](Project& p, Sequence& sq) {
        CaptionTrack t;
        t.id = id = p.newId();
        t.name = name.toStdString();
        // "film.fr.srt" names its language.
        const QString suffix = name.section('.', -1);
        if (name.contains('.') && suffix.size() == 2) t.language = suffix.toLower().toStdString();
        t.captions = caps;
        sq.captionTracks.push_back(std::move(t));
        return true;
    });
    setCurrentTrack(id);
    return true;
}

bool CaptionsPanel::importPictures(const QString& path, QString* error) {
    const Sequence* s = state_->sequence();
    if (!s) return false;
    if (!ensureModelPack(this, ocrModel(), tr("Import Captions"),
                         tr("Subtitles that are pictures (Blu-ray, DVB, DVD) are read with PP-OCR (PaddlePaddle, Apache-2.0), which runs on this computer.")))
        return false;
    // Reading every picture takes a while: a background job (DialogJobs.h, "captions-read" in DialogTasks.cpp), watched
    // behind its progress dialog or left to run; the track is added as one undo step when it ends.
    const QJsonObject input{{"sequence", QString::number(s->id)}, {"file", path}};
    const TaskOutcome r = DialogJobs::of(this)->run(state_, QStringLiteral("captions-read"), tr("Reading the subtitles…"), input, this);
    if (r.how == TaskOutcome::Failed && error) *error = r.error;
    if (!r.done() || !r.applied.value("changed").toBool()) return false;
    setCurrentTrack(Id(r.applied.value("track").toString().toULongLong()));
    state_->message(r.applied.value("message").toString(), 6000);
    lastReview_.clear();
    for (const QJsonValue& v : r.result.value("review").toArray()) {
        const QJsonObject o = v.toObject();
        OcrReview w;
        w.caption = size_t(o.value("caption").toDouble());
        w.word = o.value("word").toString().toStdString();
        for (const QJsonValue& x : o.value("suggestions").toArray()) w.suggestions.push_back(x.toString().toStdString());
        w.confidence = float(o.value("confidence").toDouble());
        lastReview_.push_back(std::move(w));
    }
    return true;
}

bool CaptionsPanel::exportFile(const QString& path, QString* error, const QString& pictures) const {
    const CaptionTrack* t = track();
    const Sequence* s = state_->sequence();
    if (!t || !s) {
        if (error) *error = tr("There are no captions to export");
        return false;
    }
    const std::string suffix = pictures == QLatin1String("ebu-tt-d") || pictures == QLatin1String("imsc-1.3") ? pictures.toStdString()
                                                                                                          : QFileInfo(path).suffix().toLower().toStdString();
    ImageSubtitleFormat format = ImageSubtitleFormat::Pgs;
    if ((!pictures.isEmpty() && imageSubtitleFormatFromId(pictures.toStdString(), format)) || imageSubtitleFormatFor(suffix, format) || suffix == "mks") {
        std::string err;
        if (!writeImageSubtitles(*t, *s, path.toStdString(), format, &err)) {
            if (error) *error = QString::fromStdString(err);
            return false;
        }
        return true;
    }
    const std::string text = exportCaptions(*t, *s, captionFormatKnown(suffix) ? suffix : "srt");
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(text.data(), qint64(text.size())) != qint64(text.size()) || !f.commit()) {
        if (error) *error = tr("Cannot write %1").arg(path);
        return false;
    }
    return true;
}

void CaptionsPanel::importDialog() {
    QSettings settings = appSettings();
    const QString path = QFileDialog::getOpenFileName(this, tr("Import Captions"), settings.value("captions/dir").toString(),
                                                      tr("Captions (*.srt *.vtt *.scc *.mcc *.ttml *.xml *.dfxp *.stl *.ass *.ssa);;"
                                                         "Subtitle pictures, read by OCR (*.sup *.idx *.mks *.mkv *.ts *.m2ts *.ttml);;All files (*)"));
    if (path.isEmpty()) return;
    settings.setValue("captions/dir", QFileInfo(path).absolutePath());
    QString err;
    if (!importFile(path, &err) && !err.isEmpty()) QMessageBox::warning(this, tr("Import Captions"), err);  // (none when cancelled)
}

void CaptionsPanel::exportDialog() {
    const CaptionTrack* t = track();
    if (!t) return;
    QSettings settings = appSettings();
    // Each format and its extension.
    const QList<QPair<QString, QString>> formats = {{tr("SubRip (*.srt)"), ".srt"},
                                                    {tr("WebVTT (*.vtt)"), ".vtt"},
                                                    {tr("Scenarist SCC, CEA-608 (*.scc)"), ".scc"},
                                                    {tr("MCC captions, CEA-608 and CTA-708 (*.mcc)"), ".mcc"},
                                                    {tr("TTML, IMSC 1.1 (*.ttml *.xml *.dfxp)"), ".ttml"},
                                                    {tr("EBU-TT-D (*.xml)"), ".xml"},
                                                    {tr("TTML, IMSC 1.3 (*.ttml)"), ".ttml"},
                                                    {tr("EBU STL (*.stl)"), ".stl"},
                                                    {tr("Advanced SubStation Alpha (*.ass *.ssa)"), ".ass"},
                                                    {tr("Blu-ray subtitle pictures, PGS (*.sup)"), ".sup"},
                                                    {tr("Blu-ray subtitle pictures in Matroska (*.mks)"), ".mks"},
                                                    {tr("DVB subtitle pictures in MPEG-TS (*.ts)"), ".ts"},
                                                    {tr("DVD subtitle pictures, VobSub (*.idx *.sub)"), ".idx"},
                                                    {tr("IMSC 1.1 Image, TTML with PNGs (*.ttml)"), ".ttml"}};
    QStringList filters;
    for (const auto& f : formats) filters << f.first;
    QString filter = filters.front();
    QString path = QFileDialog::getSaveFileName(this, tr("Export Captions"),
                                                settings.value("captions/dir").toString() + "/" +
                                                    QString::fromStdString(t->name) + ".srt",
                                                filters.join(";;"), &filter);
    if (path.isEmpty()) return;
    if (QFileInfo(path).suffix().isEmpty())
        for (const auto& f : formats)
            if (f.first == filter) path += f.second;
    settings.setValue("captions/dir", QFileInfo(path).absolutePath());
    QString err;
    const QString as = filter == formats.back().first ? QStringLiteral("imsc_image")
                       : filter == formats[5].first ? QStringLiteral("ebu-tt-d")
                       : filter == formats[6].first ? QStringLiteral("imsc-1.3")
                                                    : QString();
    if (!exportFile(path, &err, as))
        QMessageBox::warning(this, tr("Export Captions"), err);
    else state_->message(tr("Exported %1").arg(QFileInfo(path).fileName()));
}

void CaptionsPanel::styleDialog() {
    const CaptionTrack* t = track();
    if (!t) return;
    CaptionStyle st = t->style;
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Caption Style"));
    dlg.setObjectName(QStringLiteral("captionStyleDialog"));
    auto* form = new QFormLayout(&dlg);
    // A ready-made look to start from (or one saved earlier), then any changes.
    auto* look = new QComboBox(&dlg);
    look->setObjectName(QStringLiteral("captionLook"));
    look->addItem(tr("Custom"), QString());
    for (const CaptionLook& l : captionLooks()) look->addItem(language::engine(l.name), QString::fromStdString(l.id));
    for (const QString& name : savedLooks()) look->addItem(name, QStringLiteral("saved:") + name);
    form->addRow(tr("Look:"), look);
    std::vector<std::function<void()>> refresh;  // puts the controls back to `st`
    auto* font = new QFontComboBox(&dlg);
    font->setCurrentFont(QFont(QString::fromStdString(st.font)));
    auto* size = new QDoubleSpinBox(&dlg);
    size->setRange(2, 20);
    size->setSingleStep(0.5);
    size->setSuffix(tr("% of height"));
    size->setValue(st.size * 100);
    auto* bold = new QCheckBox(tr("Bold"), &dlg);
    bold->setChecked(st.bold);
    auto colourButton = [&](double& r, double& g, double& b) {
        auto* btn = new QPushButton(&dlg);
        auto paint = [btn, &r, &g, &b] {
            btn->setStyleSheet(QStringLiteral("background-color: %1;").arg(QColor::fromRgbF(float(r), float(g), float(b)).name()));
        };
        paint();
        refresh.push_back(paint);
        connect(btn, &QPushButton::clicked, &dlg, [&, paint] {
            const QColor c = QColorDialog::getColor(QColor::fromRgbF(float(r), float(g), float(b)), &dlg);
            if (!c.isValid()) return;
            r = c.redF();
            g = c.greenF();
            b = c.blueF();
            paint();
        });
        return btn;
    };
    auto* box = new QSpinBox(&dlg);
    box->setRange(0, 100);
    box->setSuffix(QStringLiteral("%"));
    box->setValue(int(std::lround(st.boxOpacity * 100)));
    auto* outline = new QDoubleSpinBox(&dlg);
    outline->setRange(0, 20);
    outline->setSuffix(tr("% of text"));
    outline->setValue(st.outline * 100);
    auto* position = new QSpinBox(&dlg);
    position->setRange(10, 100);
    position->setSuffix(tr("% down"));
    position->setValue(int(std::lround(st.position * 100)));
    form->addRow(tr("Font:"), font);
    form->addRow(tr("Size:"), size);
    form->addRow(QString(), bold);
    form->addRow(tr("Text colour:"), colourButton(st.textR, st.textG, st.textB));
    form->addRow(tr("Background:"), box);
    form->addRow(tr("Background colour:"), colourButton(st.boxR, st.boxG, st.boxB));
    form->addRow(tr("Outline:"), outline);
    form->addRow(tr("Outline colour:"), colourButton(st.outlineR, st.outlineG, st.outlineB));
    auto* shadow = new QDoubleSpinBox(&dlg);
    shadow->setObjectName(QStringLiteral("captionShadow"));
    shadow->setRange(0, 30);
    shadow->setSuffix(tr("% of text"));
    shadow->setValue(st.shadow * 100);
    form->addRow(tr("Shadow:"), shadow);
    auto* caps = new QCheckBox(tr("All capitals"), &dlg);
    caps->setObjectName(QStringLiteral("captionAllCaps"));
    caps->setChecked(st.allCaps);
    form->addRow(QString(), caps);
    form->addRow(tr("Bottom edge:"), position);
    // Word animation (from the words' timings when the captions came from a transcript).
    auto* animation = new QComboBox(&dlg);
    animation->setObjectName(QStringLiteral("captionAnimation"));
    animation->addItems({tr("None"), tr("Word by Word"), tr("Highlight the Spoken Word"), tr("Pop the Spoken Word"), tr("One Word at a Time")});
    animation->setCurrentIndex(std::clamp(st.animation, 0, 4));
    animation->setToolTip(tr("Animate captions word by word, as social video does"));
    form->addRow(tr("Animation:"), animation);
    form->addRow(tr("Highlight colour:"), colourButton(st.hiR, st.hiG, st.hiB));
    refresh.push_back([&] {
        font->setCurrentFont(QFont(QString::fromStdString(st.font)));
        size->setValue(st.size * 100);
        bold->setChecked(st.bold);
        box->setValue(int(std::lround(st.boxOpacity * 100)));
        outline->setValue(st.outline * 100);
        shadow->setValue(st.shadow * 100);
        caps->setChecked(st.allCaps);
        position->setValue(int(std::lround(st.position * 100)));
        animation->setCurrentIndex(std::clamp(st.animation, 0, 4));
    });
    connect(look, &QComboBox::activated, &dlg, [&](int i) {
        const QString id = look->itemData(i).toString();
        CaptionStyle chosen;
        if (id.startsWith(QStringLiteral("saved:"))) {
            if (!captionStyleFromJsonString(appSettings().value("captions/looks/" + id.mid(6)).toString().toStdString(), chosen)) return;
        } else if (const CaptionLook* l = findCaptionLook(id.toStdString())) {
            chosen = l->style;
        } else {
            return;
        }
        st = chosen;
        for (auto& f : refresh) f();
    });
    auto* save = new QPushButton(tr("Save Look…"), &dlg);
    save->setToolTip(tr("Keep these settings as a look of your own, for other tracks and projects"));
    connect(save, &QPushButton::clicked, &dlg, [&] {
        bool ok = false;
        const QString name = QInputDialog::getText(&dlg, tr("Save Look"), tr("Name:"), QLineEdit::Normal, QString(), &ok).trimmed();
        if (!ok || name.isEmpty()) return;
        CaptionStyle now = st;
        now.font = font->currentFont().family().toStdString();
        now.size = size->value() / 100.0;
        now.bold = bold->isChecked();
        now.boxOpacity = box->value() / 100.0;
        now.outline = outline->value() / 100.0;
        now.shadow = shadow->value() / 100.0;
        now.allCaps = caps->isChecked();
        now.position = position->value() / 100.0;
        now.animation = animation->currentIndex();
        appSettings().setValue("captions/looks/" + name, QString::fromStdString(captionStyleToJsonString(now)));
        look->addItem(name, QStringLiteral("saved:") + name);
    });
    form->addRow(QString(), save);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);
    if (dlg.exec() != QDialog::Accepted) return;
    st.font = font->currentFont().family().toStdString();
    st.size = size->value() / 100.0;
    st.bold = bold->isChecked();
    st.boxOpacity = box->value() / 100.0;
    st.outline = outline->value() / 100.0;
    st.shadow = shadow->value() / 100.0;
    st.allCaps = caps->isChecked();
    st.position = position->value() / 100.0;
    st.animation = animation->currentIndex();
    editTrack(tr("Caption Style"), [st](CaptionTrack& tr) {
        if (tr.style == st) return false;
        tr.style = st;
        return true;
    });
}

void CaptionsPanel::addAtPlayhead() {
    if (!track()) addTrack();
    const Sequence* s = state_->sequence();
    if (!s || !track()) return;
    const FrameTime at = state_->playhead();
    const FrameTime len = FrameTime(std::llround(s->fpsValue() * 2));
    editTrack(tr("Add Caption"), [at, len, this](CaptionTrack& t) {
        if (captionAt(t, at)) return false;
        const size_t next = captionIndexAt(t, at);
        const FrameTime end = next < t.captions.size() ? std::min(at + len, t.captions[next].start) : at + len;
        if (end <= at) return false;
        Caption c;
        c.start = at;
        c.end = end;
        c.text = tr("Caption").toStdString();
        t.captions.push_back(std::move(c));
        return true;
    });
    if (const CaptionTrack* t = track())
        if (const Caption* c = captionAt(*t, at)) {
            const int row = int(c - t->captions.data());
            table_->setCurrentCell(row, 2);
            table_->editItem(table_->item(row, 2));
        }
}

void CaptionsPanel::deleteSelected() {
    std::vector<int> rows;
    for (QTableWidgetItem* item : table_->selectedItems()) rows.push_back(item->data(kIndexRole).toInt());
    if (rows.empty()) return;
    std::sort(rows.begin(), rows.end());
    rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
    editTrack(tr("Delete Captions"), [rows](CaptionTrack& t) {
        for (auto it = rows.rbegin(); it != rows.rend(); ++it)
            if (size_t(*it) < t.captions.size()) t.captions.erase(t.captions.begin() + *it);
        return true;
    });
}

void CaptionsPanel::mergeWithNext() {
    const int row = table_->currentRow();
    if (row < 0) return;
    editTrack(tr("Merge Captions"), [row](CaptionTrack& t) {
        if (size_t(row) + 1 >= t.captions.size()) return false;
        Caption& a = t.captions[size_t(row)];
        const Caption& b = t.captions[size_t(row) + 1];
        a.text = wrapCaptionText(a.text + " " + b.text, 42, 2);
        a.end = b.end;
        t.captions.erase(t.captions.begin() + row + 1);
        return true;
    });
}

void CaptionsPanel::splitAtPlayhead() {
    const FrameTime at = state_->playhead();
    editTrack(tr("Split Caption"), [at](CaptionTrack& t) {
        const Caption* c = captionAt(t, at);
        if (!c || at <= c->start) return false;
        const size_t i = size_t(c - t.captions.data());
        // Divide the words in proportion to the time on each side.
        QStringList words = QString::fromStdString(t.captions[i].text).simplified().split(' ');
        const double frac = double(at - c->start) / double(c->end - c->start);
        const int n = std::clamp(int(std::lround(words.size() * frac)), words.size() > 1 ? 1 : 0, int(words.size()));
        Caption second = *c;  // in the same place
        second.start = at;
        second.text = words.mid(n).join(' ').toStdString();
        second.wordTimes.clear();
        t.captions[i].end = at;
        t.captions[i].text = wrapCaptionText(words.mid(0, n).join(' ').toStdString());
        second.text = wrapCaptionText(second.text);
        if (second.text.empty()) second.text = t.captions[i].text;
        t.captions.insert(t.captions.begin() + long(i) + 1, second);
        return true;
    });
}

// ---- Subtitle tools ---------------------------------------------------------------

CaptionLimits CaptionsPanel::limits() const {
    QSettings st = appSettings();
    CaptionLimits l;
    l.maxCps = st.value("captions/maxCps", l.maxCps).toDouble();
    l.maxLineChars = st.value("captions/maxLineChars", l.maxLineChars).toInt();
    l.maxLines = st.value("captions/maxLines", l.maxLines).toInt();
    l.minSeconds = st.value("captions/minSeconds", l.minSeconds).toDouble();
    l.maxSeconds = st.value("captions/maxSeconds", l.maxSeconds).toDouble();
    l.minGapFrames = st.value("captions/minGapFrames", l.minGapFrames).toInt();
    l.shotZoneSeconds = st.value("captions/shotZoneSeconds", l.shotZoneSeconds).toDouble();
    return l;
}

void CaptionsPanel::setLimits(const CaptionLimits& l) {
    QSettings st = appSettings();
    st.setValue("captions/maxCps", l.maxCps);
    st.setValue("captions/maxLineChars", l.maxLineChars);
    st.setValue("captions/maxLines", l.maxLines);
    st.setValue("captions/minSeconds", l.minSeconds);
    st.setValue("captions/maxSeconds", l.maxSeconds);
    st.setValue("captions/minGapFrames", l.minGapFrames);
    st.setValue("captions/shotZoneSeconds", l.shotZoneSeconds);
    rebuild();
}

std::vector<unsigned> CaptionsPanel::issues() const {
    const CaptionTrack* t = track();
    const Sequence* s = state_->sequence();
    return t && s ? checkCaptions(t->captions, s->fps, limits(), shotChanges()) : std::vector<unsigned>();
}

std::vector<FrameTime> CaptionsPanel::shotChanges() const {
    const Sequence* s = state_->sequence();
    return s && limits().shotZoneSeconds > 0 ? captionShotChanges(*s, &state_->project()) : std::vector<FrameTime>();
}

struct CaptionsPanel::ShotLook {
    std::string path;    // the item's file (what the result is kept for)
    std::string source;  // what is read: its proxy when it has one (quicker, and there when the file is not)
    std::shared_ptr<std::atomic<bool>> cancel = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<std::atomic<double>> done = std::make_shared<std::atomic<double>>(0.0);
    QFutureWatcher<std::pair<std::vector<double>, std::string>>* watcher = nullptr;
};

CaptionsPanel::~CaptionsPanel() {
    // (a look still running stops at its next frame; nothing of the panel's is touched by it)
    for (auto& [id, look] : looking_) {
        *look->cancel = true;
        if (look->watcher) look->watcher->disconnect(this);
    }
}

int CaptionsPanel::lookForShotChanges(bool wait) {
    const Sequence* s = state_->sequence();
    if (s && limits().shotZoneSeconds > 0)
        for (const Id id : footageWantingShotChanges(state_->project(), *s)) {
            if (looking_.count(id)) continue;
            const MediaItem* m = state_->project().findMedia(id);
            if (!m) continue;
            auto look = std::make_shared<ShotLook>();
            look->path = m->path;
            look->source = analysisSource(*m);
            look->watcher = new QFutureWatcher<std::pair<std::vector<double>, std::string>>(this);
            connect(look->watcher, &QFutureWatcherBase::finished, this, [this, id, look] { shotLookFinished(id, look); });
            looking_[id] = look;
            const FramesOf source(*m, look->source);
            const auto cancel = look->cancel;
            const auto done = look->done;
            look->watcher->setFuture(QtConcurrent::run(fileWork(), [source, cancel, done] {
                std::string error;
                std::vector<double> cuts = detectSceneCuts(source, 0.5, [done](double f) { *done = f; }, cancel.get(), &error);
                return std::make_pair(std::move(cuts), std::move(error));
            }));
        }
    if (wait && !looking_.empty()) {
        QProgressDialog progress(tr("Looking for shot changes inside the clips..."), tr("Skip"), 0, 1000, this);
        progress.setWindowModality(Qt::WindowModal);
        progress.setMinimumDuration(300);
        QEventLoop loop;
        QTimer tick;
        bool skipped = false;
        connect(&progress, &QProgressDialog::canceled, &loop, [&] { skipped = true, loop.quit(); });
        connect(&tick, &QTimer::timeout, &loop, [&] {
            if (looking_.empty()) return loop.quit();
            double sum = 0;
            for (const auto& [id, look] : looking_) sum += look->done->load();
            progress.setValue(int(999 * sum / double(looking_.size())));
        });
        tick.start(50);
        loop.exec();
        tick.stop();
        progress.disconnect(&loop);
        progress.close();
        // (skipped: what is found later still shows in the check)
        (void)skipped;
    }
    return int(looking_.size());
}

void CaptionsPanel::shotLookFinished(Id media, const std::shared_ptr<ShotLook>& look) {
    const auto it = looking_.find(media);
    if (it == looking_.end() || it->second != look) return;
    looking_.erase(it);
    look->watcher->deleteLater();
    if (look->cancel->load()) return;  // (looked for again next time)
    auto [cuts, error] = look->watcher->result();
    if (!error.empty()) error = "Its shot changes could not be found: " + error;
    const std::string path = look->path;
    // (on every state, as Simple mode's analyses: undoing an edit does not take away what was found)
    state_->amendFacts([&](Project& p) { return storeShotChanges(p, media, path, cuts, error); });
    rebuild();
}

std::vector<size_t> CaptionsPanel::selectedCaptions() const {
    std::vector<size_t> rows;
    for (const QModelIndex& i : table_->selectionModel()->selectedRows()) rows.push_back(size_t(i.row()));
    std::sort(rows.begin(), rows.end());
    return rows;
}

int CaptionsPanel::fixTiming() {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    const Rational fps = s->fps;
    const CaptionLimits l = limits();
    lookForShotChanges(true);  // (the shot changes inside its clips, found first)
    const std::vector<FrameTime> cuts = shotChanges();
    int changed = 0;
    editTrack(tr("Fix Caption Timing"), [&](CaptionTrack& t) { return (changed = fixCaptionTiming(t.captions, fps, l, cuts)) > 0; });
    return changed;
}

bool CaptionsPanel::shiftCaptions(FrameTime delta) {
    const std::vector<size_t> rows = selectedCaptions();
    return editTrack(tr("Shift Captions"), [&](CaptionTrack& t) { return montage::shiftCaptions(t.captions, rows, delta); });
}

bool CaptionsPanel::syncToTwoPoints(FrameTime first, FrameTime last) {
    const CaptionTrack* t = track();
    if (!t || t->captions.size() < 2) return false;
    std::vector<size_t> rows = selectedCaptions();
    if (rows.size() < 2) rows = {0, t->captions.size() - 1};
    const FrameTime fromA = t->captions[rows.front()].start, fromB = t->captions[rows.back()].start;
    return editTrack(tr("Sync Captions"), [&](CaptionTrack& ct) { return syncCaptions(ct.captions, fromA, first, fromB, last); });
}

int CaptionsPanel::findReplace(const QString& find, const QString& replace, bool caseSensitive, bool wholeWords) {
    const std::vector<size_t> rows = selectedCaptions();
    int n = 0;
    editTrack(tr("Replace in Captions"), [&](CaptionTrack& t) {
        return (n = replaceInCaptions(t.captions, rows, find.toStdString(), replace.toStdString(), caseSensitive, wholeWords)) > 0;
    });
    return n;
}

QStringList CaptionsPanel::savedLooks() const {
    QSettings st = appSettings();
    st.beginGroup(QStringLiteral("captions/looks"));
    QStringList names = st.childKeys();
    names.sort(Qt::CaseInsensitive);
    return names;
}

bool CaptionsPanel::applyLook(const QString& idOrName) {
    CaptionStyle chosen;
    if (const CaptionLook* l = findCaptionLook(idOrName.toStdString())) chosen = l->style;
    else if (!captionStyleFromJsonString(appSettings().value("captions/looks/" + idOrName).toString().toStdString(), chosen) ||
             !savedLooks().contains(idOrName))
        return false;
    return editTrack(tr("Caption Look"), [chosen](CaptionTrack& t) {
        if (t.style == chosen) return false;
        t.style = chosen;
        return true;
    });
}

bool CaptionsPanel::saveLook(const QString& name) {
    const CaptionTrack* t = track();
    if (!t || name.trimmed().isEmpty() || name.contains('/') || findCaptionLook(name.trimmed().toStdString())) return false;
    appSettings().setValue("captions/looks/" + name.trimmed(), QString::fromStdString(captionStyleToJsonString(t->style)));
    return true;
}

bool CaptionsPanel::placeCaptions(int vertical, int align) {
    const CaptionTrack* t = track();
    if (!t) return false;
    std::vector<size_t> rows = selectedCaptions();
    if (rows.empty()) {
        const Caption* at = captionAt(*t, state_->playhead());
        if (!at) return false;
        rows = {size_t(at - t->captions.data())};
    }
    const QString label = vertical == kCaptionTop ? tr("Captions to Top") : vertical >= 0 ? tr("Place Captions") : tr("Line Up Captions");
    return editTrack(label, [&](CaptionTrack& ct) { return montage::placeCaptions(ct.captions, rows, vertical, align); });
}

bool CaptionsPanel::toggleItalic() {
    const CaptionTrack* t = track();
    if (!t) return false;
    std::vector<size_t> rows = selectedCaptions();
    if (rows.empty()) {
        const Caption* at = captionAt(*t, state_->playhead());
        if (!at) return false;
        rows = {size_t(at - t->captions.data())};
    }
    bool all = true;
    for (size_t r : rows) all = all && r < t->captions.size() && t->captions[r].italic;
    return editTrack(all ? tr("Captions Upright") : tr("Captions in Italics"), [&](CaptionTrack& ct) {
        bool changed = false;
        for (size_t r : rows)
            if (r < ct.captions.size() && ct.captions[r].italic == all) ct.captions[r].italic = !all, changed = true;
        return changed;
    });
}

int CaptionsPanel::raiseOverTitles() {
    const Sequence* s = state_->sequence();
    if (!s) return 0;
    const Sequence seq = *s;
    int n = 0;
    editTrack(tr("Move Captions Above Titles"), [&](CaptionTrack& t) { return (n = raiseCaptionsOverTitles(t.captions, seq)) > 0; });
    return n;
}

void CaptionsPanel::shiftDialog() {
    const Sequence* s = state_->sequence();
    if (!track() || !s) return;
    bool ok = false;
    const QString scope = selectedCaptions().empty() ? tr("all captions") : tr("the %1 selected captions").arg(selectedCaptions().size());
    const QString text = QInputDialog::getText(this, tr("Shift Captions"),
                                               tr("Move %1 by (seconds, or frames, negative for earlier):").arg(scope),
                                               QLineEdit::Normal, QStringLiteral("0.5s"), &ok);
    if (!ok || text.trimmed().isEmpty()) return;
    FrameTime delta = 0;
    if (!parseTimecode(text.trimmed().toStdString(), s->fps, delta)) {
        // "-1.5s": parseTimecode takes seconds unsigned.
        const QString t = text.trimmed();
        bool okNum = false;
        const double sec = (t.endsWith('s') ? t.chopped(1) : t).toDouble(&okNum);
        if (!okNum) {
            state_->message(tr("Not a time: %1").arg(text));
            return;
        }
        delta = FrameTime(std::llround(sec * s->fpsValue()));
    }
    if (!shiftCaptions(delta)) state_->message(tr("Nothing to shift"), 3000);
}

void CaptionsPanel::syncDialog() {
    const CaptionTrack* t = track();
    const Sequence* s = state_->sequence();
    if (!t || !s || t->captions.size() < 2) {
        state_->message(tr("Syncing needs at least two captions"), 3000);
        return;
    }
    std::vector<size_t> rows = selectedCaptions();
    if (rows.size() < 2) rows = {0, t->captions.size() - 1};
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Sync to Two Points"));
    dlg.setObjectName(QStringLiteral("syncTwoPointsDialog"));
    auto* form = new QFormLayout(&dlg);
    auto* help = new QLabel(tr("Say where two captions should start; the others are moved and stretched to match "
                               "(subtitles timed for another cut or frame rate). Tip: put the playhead on the line and "
                               "copy the timecode."), &dlg);
    help->setWordWrap(true);
    form->addRow(help);
    const Caption& a = t->captions[rows.front()];
    const Caption& b = t->captions[rows.back()];
    auto* first = new QLineEdit(QString::fromStdString(formatTimecode(a.start, s->fps)), &dlg);
    auto* last = new QLineEdit(QString::fromStdString(formatTimecode(b.start, s->fps)), &dlg);
    auto clip = [](const std::string& text) { return QString::fromStdString(text).replace('\n', ' ').left(40); };
    form->addRow(tr("\"%1\" starts at:").arg(clip(a.text)), first);
    form->addRow(tr("\"%1\" starts at:").arg(clip(b.text)), last);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    if (dlg.exec() != QDialog::Accepted) return;
    FrameTime fa = 0, fb = 0;
    if (!parseTimecode(first->text().toStdString(), s->fps, fa) || !parseTimecode(last->text().toStdString(), s->fps, fb)) {
        state_->message(tr("Give both times as timecodes"));
        return;
    }
    syncToTwoPoints(fa, fb);
}

void CaptionsPanel::findReplaceDialog() {
    if (!track()) return;
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Find and Replace in Captions"));
    dlg.setObjectName(QStringLiteral("findCaptionsDialog"));
    auto* form = new QFormLayout(&dlg);
    auto* find = new QLineEdit(&dlg);
    auto* with = new QLineEdit(&dlg);
    auto* matchCase = new QCheckBox(tr("Match case"), &dlg);
    auto* whole = new QCheckBox(tr("Whole words"), &dlg);
    form->addRow(tr("Find:"), find);
    form->addRow(tr("Replace with:"), with);
    form->addRow(QString(), matchCase);
    form->addRow(QString(), whole);
    form->addRow(new QLabel(selectedCaptions().empty() ? tr("In every caption of the track.")
                                                        : tr("In the %1 selected captions.").arg(selectedCaptions().size()),
                            &dlg));
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Replace All"));
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    if (dlg.exec() != QDialog::Accepted || find->text().isEmpty()) return;
    const int n = findReplace(find->text(), with->text(), matchCase->isChecked(), whole->isChecked());
    state_->message(n ? tr("Replaced %1").arg(n) : tr("\"%1\" was not found").arg(find->text()), 3000);
}

void CaptionsPanel::limitsDialog() {
    CaptionLimits l = limits();
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Reading Limits"));
    dlg.setObjectName(QStringLiteral("readingLimitsDialog"));
    auto* form = new QFormLayout(&dlg);
    auto* preset = new QComboBox(&dlg);
    preset->addItems({tr("Custom"), tr("Netflix (adults)"), tr("Netflix (children)"), tr("BBC")});
    auto* cps = new QDoubleSpinBox(&dlg);
    cps->setRange(5, 40);
    cps->setDecimals(1);
    auto* chars = new QSpinBox(&dlg);
    chars->setRange(10, 80);
    auto* lines = new QSpinBox(&dlg);
    lines->setRange(1, 4);
    auto* minDur = new QDoubleSpinBox(&dlg);
    minDur->setRange(0.1, 5);
    minDur->setDecimals(2);
    minDur->setSuffix(tr(" s"));
    auto* maxDur = new QDoubleSpinBox(&dlg);
    maxDur->setRange(1, 30);
    maxDur->setDecimals(1);
    maxDur->setSuffix(tr(" s"));
    auto* gap = new QSpinBox(&dlg);
    gap->setRange(0, 25);
    gap->setSuffix(tr(" frames"));
    auto* zone = new QDoubleSpinBox(&dlg);
    zone->setObjectName(QStringLiteral("captionShotZone"));
    zone->setRange(0, 2);
    zone->setDecimals(2);
    zone->setSingleStep(0.25);
    zone->setSuffix(tr(" s"));
    zone->setSpecialValueText(tr("Off"));
    zone->setToolTip(tr("No caption starts or ends this close to a shot change, except starting on it or ending the gap "
                        "before it (Netflix: half a second)"));
    auto show = [&](const CaptionLimits& v) {
        cps->setValue(v.maxCps);
        chars->setValue(v.maxLineChars);
        lines->setValue(v.maxLines);
        minDur->setValue(v.minSeconds);
        maxDur->setValue(v.maxSeconds);
        gap->setValue(v.minGapFrames);
        zone->setValue(v.shotZoneSeconds);
    };
    show(l);
    connect(preset, &QComboBox::activated, &dlg, [&](int i) {
        CaptionLimits v;  // Netflix adults by default
        if (i == 2) v.maxCps = 17;
        if (i == 3) v.maxCps = 15, v.maxLineChars = 37, v.minSeconds = 1.0, v.maxSeconds = 8.0;  // about 180 words a minute
        if (i > 0) show(v);
    });
    form->addRow(tr("Preset:"), preset);
    form->addRow(tr("Characters a second:"), cps);
    form->addRow(tr("Characters a line:"), chars);
    form->addRow(tr("Lines:"), lines);
    form->addRow(tr("Shortest on screen:"), minDur);
    form->addRow(tr("Longest on screen:"), maxDur);
    form->addRow(tr("Gap between captions:"), gap);
    form->addRow(tr("Clear of shot changes:"), zone);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    if (dlg.exec() != QDialog::Accepted) return;
    l.maxCps = cps->value();
    l.maxLineChars = chars->value();
    l.maxLines = lines->value();
    l.minSeconds = minDur->value();
    l.maxSeconds = maxDur->value();
    l.minGapFrames = gap->value();
    l.shotZoneSeconds = zone->value();
    setLimits(l);
}

}  // namespace montage
