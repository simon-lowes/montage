#include "TranscriptPanel.h"
#include "SpellUi.h"
#include "FlowLayout.h"
#include "Settings.h"

#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QListWidget>
#include <QMenu>
#include <QMouseEvent>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSettings>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextEdit>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <map>
#include <thread>

#include "DialogJobs.h"
#include "EditorState.h"
#include "ModelPacks.h"
#include "SpeechDialog.h"
#include "Theme.h"
#include "core/History.h"
#include "core/Bleep.h"
#include "core/Captions.h"
#include "core/TranscriptEdit.h"
#include "core/TranscriptCorrect.h"
#include "media/Translator.h"
#include "media/Transcriber.h"
#include "media/VoiceClone.h"
#include "media/WordAlign.h"
#include "WorkProgress.h"

namespace montage {

namespace {

QToolButton* button(QWidget* parent, const QString& text, const QString& tip) {
    auto* b = new QToolButton(parent);
    b->setText(text);
    b->setToolTip(tip);
    b->setAutoRaise(true);
    return b;
}

QString normalized(const QString& s) {
    static const QRegularExpression re(QStringLiteral("[^\\w']"));
    return s.toLower().remove(re);
}

bool endsSentence(const std::string& w) { return !w.empty() && (w.back() == '.' || w.back() == '?' || w.back() == '!'); }

}  // namespace

TranscriptPanel::TranscriptPanel(EditorState* state, QWidget* parent) : QWidget(parent), state_(state) {
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(4, 4, 4, 4);
    auto* top = new QHBoxLayout;
    modeBox_ = new QComboBox(this);
    modeBox_->addItem(tr("Sequence"), int(Mode::Sequence));
    modeBox_->addItem(tr("Source Clip"), int(Mode::Source));
    modeBox_->setToolTip(tr("Show what the sequence says, or the transcript of the clip in the Source monitor"));
    top->addWidget(modeBox_);
    search_ = new QLineEdit(this);
    search_->setPlaceholderText(tr("Find in transcript"));
    search_->setClearButtonEnabled(true);
    top->addWidget(search_, 1);
    matches_ = new QLabel(this);
    top->addWidget(matches_);
    lay->addLayout(top);

    text_ = new QTextEdit(this);
    text_->setReadOnly(true);
    text_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    text_->viewport()->installEventFilter(this);
    text_->installEventFilter(this);
    text_->viewport()->setCursor(Qt::IBeamCursor);
    // Misspelt words underlined (English transcripts in the dictionary chosen for titles).
    new SpellHighlighter(text_->document(), state_, [this] {
        return language_.empty() || language_ == "en" ? titleSpellingLanguage() : QString::fromStdString(language_);
    });
    lay->addWidget(text_, 1);

    // The buttons wrap onto more rows when the panel is docked narrow.
    auto* bottom = new FlowLayout;
    deleteBtn_ = button(this, tr("Delete"), tr("Cut the selected words out of the sequence and close the gap (Delete)"));
    fillersBtn_ = button(this, tr("Remove Fillers"), tr("Cut out um, uh, er and similar filler words, in the transcript's language"));
    fillersBtn_->setObjectName(QStringLiteral("removeFillers"));
    {
        // Options: discourse fillers, and the project's own filler words.
        auto* menu = new QMenu(fillersBtn_);
        QAction* discourse = menu->addAction(tr("Include \u201clike\u201d, \u201cyou know\u201d, \u201cI mean\u201d\u2026"));
        discourse->setObjectName(QStringLiteral("discourseFillers"));
        discourse->setCheckable(true);
        discourse->setToolTip(tr("Words that fill only when set off by commas or pauses, in the transcript's language"));
        discourse_ = appSettings().value(QStringLiteral("transcript/discourseFillers"), false).toBool();
        discourse->setChecked(discourse_);
        connect(discourse, &QAction::toggled, this, &TranscriptPanel::setDiscourseFillers);
        menu->addAction(tr("Custom Filler Words\u2026"), this, [this] {
            bool ok = false;
            QStringList now;
            for (const std::string& w : state_->project().fillerWords) now << QString::fromStdString(w);
            const QString text = QInputDialog::getMultiLineText(this, tr("Custom Filler Words"),
                                                                tr("Words or phrases to remove as fillers, one per line:"), now.join('\n'), &ok);
            if (!ok) return;
            std::vector<std::string> words;
            for (const QString& line : text.split('\n'))
                if (!line.trimmed().isEmpty()) words.push_back(line.trimmed().toStdString());
            state_->edit(tr("Custom Filler Words"), [words](Project& p, Sequence&) {
                if (p.fillerWords == words) return false;
                p.fillerWords = words;
                return true;
            });
        })->setObjectName(QStringLiteral("customFillers"));
        fillersBtn_->setMenu(menu);
        fillersBtn_->setPopupMode(QToolButton::MenuButtonPopup);
    }
    retakesBtn_ = button(this, tr("Remove Retakes"), tr("Where the speaker broke off and started again, keep only the last take"));
    retakesBtn_->setObjectName(QStringLiteral("removeRetakes"));
    pausesBtn_ = button(this, tr("Shorten Pauses..."), tr("Shorten silences between words"));
    bleepBtn_ = button(this, tr("Bleep"), tr("Cover words with a bleep tone, and mask them in the captions"));
    bleepBtn_->setObjectName(QStringLiteral("bleepButton"));
    {
        auto* menu = new QMenu(bleepBtn_);
        QAction* sel = menu->addAction(tr("Bleep Selected Words"), this, &TranscriptPanel::bleepSelection);
        sel->setObjectName(QStringLiteral("bleepSelection"));
        QAction* swear = menu->addAction(tr("Bleep Profanity"), this, &TranscriptPanel::bleepProfanity);
        swear->setObjectName(QStringLiteral("bleepProfanity"));
        connect(menu, &QMenu::aboutToShow, this, [this, sel, swear] {
            sel->setEnabled(selectedWords().first >= 0);
            const int n = int(profanity(words_).size());
            swear->setText(n ? tr("Bleep Profanity (%n word(s))", "", n) : tr("Bleep Profanity (none found)"));
            swear->setEnabled(n > 0);
        });
        bleepBtn_->setMenu(menu);
        bleepBtn_->setPopupMode(QToolButton::InstantPopup);
    }
    // Correcting what speech-to-text got wrong (core/TranscriptCorrect.h).
    correctBtn_ = button(this, tr("Correct"), tr("Fix misheard words, names and terms in the transcripts"));
    correctBtn_->setObjectName(QStringLiteral("correctButton"));
    {
        auto* menu = new QMenu(correctBtn_);
        QAction* fix = menu->addAction(tr("Correct Selected Words\u2026"), this, [this] {
            const auto [a, b] = selectedWords();
            if (a < 0) return;
            QStringList now;
            for (int i = a; i <= b; ++i) now << QString::fromStdString(words_[size_t(i)].text);
            bool ok = false;
            const QString text = QInputDialog::getText(this, tr("Correct"), tr("What was said:"), QLineEdit::Normal, now.join(' '), &ok);
            if (ok) correctSelection(text);
        });
        fix->setObjectName(QStringLiteral("correctSelection"));
        QAction* revert = menu->addAction(tr("Revert to What Was Heard"), this, [this] { revertSelection(); });
        revert->setObjectName(QStringLiteral("revertCorrection"));
        menu->addAction(tr("Replace in All Transcripts\u2026"), this, [this] {
            bool ok = false;
            const QString find = QInputDialog::getText(this, tr("Replace in All Transcripts"), tr("Find (whole words):"), QLineEdit::Normal,
                                                       QString(), &ok);
            if (!ok || find.trimmed().isEmpty()) return;
            const QString with = QInputDialog::getText(this, tr("Replace in All Transcripts"), tr("Replace with:"), QLineEdit::Normal, QString(), &ok);
            if (!ok) return;
            const int n = replaceInAllTranscripts(find, with);
            state_->message(n ? tr("Replaced %n time(s)", "", n) : tr("\u201c%1\u201d is not in any transcript").arg(find));
        })->setObjectName(QStringLiteral("replaceInTranscripts"));
        menu->addSeparator();
        menu->addAction(tr("Vocabulary\u2026"), this, [this] {
            bool ok = false;
            QStringList now;
            for (const std::string& w : state_->project().vocabulary) now << QString::fromStdString(w);
            const QString text = QInputDialog::getMultiLineText(this, tr("Vocabulary"),
                                                                tr("Names and terms speech-to-text should expect, one per line\n"
                                                                   "(used when transcribing, and to fix near misses):"),
                                                                now.join('\n'), &ok);
            if (!ok) return;
            std::vector<std::string> words;
            for (const QString& line : text.split('\n'))
                if (!line.trimmed().isEmpty()) words.push_back(line.trimmed().toStdString());
            state_->edit(tr("Vocabulary"), [words](Project& p, Sequence&) {
                if (p.vocabulary == words) return false;
                p.vocabulary = words;
                return true;
            });
        })->setObjectName(QStringLiteral("vocabulary"));
        QAction* near = menu->addAction(tr("Fix Near Misses of the Vocabulary"), this, [this] {
            const int n = applyVocabulary();
            state_->message(n ? tr("Corrected %n near miss(es)", "", n) : tr("No near misses of the vocabulary"));
        });
        near->setObjectName(QStringLiteral("applyVocabulary"));
        // Overdub: the selected words said again in the speaker's own (cloned) voice.
        menu->addSeparator();
        QAction* regen = menu->addAction(tr("Regenerate Selected Words in This Voice…"), this, [this] {
            const auto [a, b] = selectedWords();
            if (mode_ != Mode::Sequence || a < 0) return;
            QStringList now;
            for (int i = a; i <= b; ++i) now << QString::fromStdString(words_[size_t(i)].text);
            QDialog dlg(this);
            dlg.setWindowTitle(tr("Regenerate Words"));
            dlg.setObjectName(QStringLiteral("regenerateWordsDialog"));
            auto* lay = new QVBoxLayout(&dlg);
            auto* about = new QLabel(tr("The words are said again in the speaker's own voice, cloned from the clip heard there, made to fit "
                                        "their time and put over them. The new file notes that it is generated speech."),
                                     &dlg);
            about->setWordWrap(true);
            lay->addWidget(about);
            auto* form = new QFormLayout;
            auto* text = new QLineEdit(now.join(' '), &dlg);
            text->setObjectName(QStringLiteral("regenerateText"));
            text->setMinimumWidth(360);
            form->addRow(tr("Say:"), text);
            auto* language = new QComboBox(&dlg);
            for (const CloneLanguage& l : voiceCloneLanguages()) language->addItem(QString::fromUtf8(l.name), QString::fromUtf8(l.code));
            const CloneLanguage* spoken = findCloneLanguage(sequenceTranscriptLanguage(state_->project(), *state_->sequence()));
            language->setCurrentIndex(std::max(0, language->findData(QString::fromUtf8(spoken ? spoken->code : "en"))));
            form->addRow(tr("Language:"), language);
            lay->addLayout(form);
            auto* consent = new QCheckBox(tr("I have this person's consent to clone their voice (or it is my own)"), &dlg);
            lay->addWidget(consent);
            auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
            buttons->button(QDialogButtonBox::Ok)->setText(tr("Regenerate"));
            buttons->button(QDialogButtonBox::Ok)->setEnabled(false);
            connect(consent, &QCheckBox::toggled, buttons->button(QDialogButtonBox::Ok), &QPushButton::setEnabled);
            connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
            connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
            lay->addWidget(buttons);
            if (dlg.exec() != QDialog::Accepted || !consent->isChecked() || text->text().trimmed().isEmpty()) return;
            QString err;
            if (!regenerateSelection(text->text().trimmed(), language->currentData().toString().toStdString(), &err) && !err.isEmpty() &&
                err != QLatin1String("Cancelled"))
                state_->message(err, 6000);
        });
        regen->setObjectName(QStringLiteral("regenerateWords"));
        // The transcript in another language: a caption to each sentence, timed to the words said.
        QAction* translate = menu->addAction(tr("Translate Transcript…"), this, [this] {
            const Sequence* s = state_->sequence();
            if (mode_ != Mode::Sequence || !s) return;
            const std::string spoken = transcriptSentenceTrack(state_->project(), *s).language, from = spoken.empty() ? "en" : spoken;
            QStringList names;
            std::vector<std::string> codes;
            for (const TranslationLanguage& l : translationLanguages())
                if (l.code != from && !translationRoute(from, l.code).empty()) {
                    names << QString::fromStdString(l.name);
                    codes.push_back(l.code);
                }
            if (codes.empty()) {
                state_->message(tr("There is no translation from %1").arg(QString::fromStdString(translationLanguageName(from))));
                return;
            }
            bool ok = false;
            const QString pick = QInputDialog::getItem(this, tr("Translate Transcript"),
                                                       tr("Translate what is said (%1) into:").arg(QString::fromStdString(translationLanguageName(from))),
                                                       names, 0, false, &ok);
            if (!ok) return;
            const std::string to = codes[size_t(names.indexOf(pick))];
            for (const ModelPack* pack : translationRoute(from, to))
                if (!ensureModelPack(window(), *pack, tr("Translate Transcript"),
                                     tr("Translation runs on this computer with Opus-MT (University of Helsinki, CC-BY-4.0), one model per language pair.")))
                    return;
            QString err;
            if (!translateTranscript(to, &err) && !err.isEmpty() && err != QLatin1String("Cancelled")) state_->message(err, 6000);
        });
        translate->setObjectName(QStringLiteral("translateTranscript"));
        connect(menu, &QMenu::aboutToShow, this, [this, fix, revert, near, regen, translate] {
            translate->setEnabled(mode_ == Mode::Sequence && !words_.empty() && translatorAvailable());
            const bool source = mode_ == Mode::Source && selectedWords().first >= 0;
            fix->setEnabled(source);
            revert->setEnabled(source);
            near->setEnabled(!state_->project().vocabulary.empty());
            regen->setEnabled(mode_ == Mode::Sequence && selectedWords().first >= 0 && voiceCloneAvailable());
        });
        correctBtn_->setMenu(menu);
        correctBtn_->setPopupMode(QToolButton::InstantPopup);
    }
    insertBtn_ = button(this, tr("Insert"), tr("Insert the selected words into the timeline at the playhead"));
    overwriteBtn_ = button(this, tr("Overwrite"), tr("Overwrite the timeline at the playhead with the selected words"));
    smoothBtn_ = button(this, tr("Smooth Cuts"),
                        tr("Put a Smooth Cut at each join that Delete, Remove Fillers and Shorten Pauses leave,\n"
                           "so the jump in the picture morphs across instead of cutting"));
    smoothBtn_->setObjectName(QStringLiteral("smoothCuts"));
    smoothBtn_->setCheckable(true);
    smoothBtn_->setChecked(appSettings().value(QStringLiteral("transcript/smoothCuts"), false).toBool());
    connect(smoothBtn_, &QToolButton::toggled, this, [](bool on) { appSettings().setValue(QStringLiteral("transcript/smoothCuts"), on); });
    paperAddBtn_ = button(this, tr("Add to Paper Edit"), tr("Add the selected words to the Paper Edit list below; lines can come from any clip"));
    paperAddBtn_->setObjectName(QStringLiteral("paperAdd"));
    paperBuildBtn_ = button(this, tr("Assemble"), tr("Lay the Paper Edit's lines out, in the list's order, as a new sequence"));
    paperBuildBtn_->setObjectName(QStringLiteral("paperAssemble"));
    for (QToolButton* b : {deleteBtn_, fillersBtn_, retakesBtn_, pausesBtn_, bleepBtn_, correctBtn_, insertBtn_, overwriteBtn_, paperAddBtn_, paperBuildBtn_})
        bottom->addWidget(b);
    bottom->addWidget(smoothBtn_);
    lay->addLayout(bottom);
    // The Paper Edit: lines in order, dragged to reorder, Delete to remove.
    paperList_ = new QListWidget(this);
    paperList_->setObjectName(QStringLiteral("paperEdit"));
    paperList_->setDragDropMode(QAbstractItemView::InternalMove);
    paperList_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    paperList_->setMaximumHeight(120);
    paperList_->setToolTip(tr("Paper Edit: drag lines to reorder them, Delete removes them"));
    paperList_->installEventFilter(this);
    lay->addWidget(paperList_);
    status_ = new QLabel(this);
    status_->setStyleSheet(QStringLiteral("color: palette(mid);"));
    status_->setWordWrap(true);
    lay->addWidget(status_);

    connect(modeBox_, &QComboBox::activated, this, [this](int i) { setMode(Mode(modeBox_->itemData(i).toInt())); });
    connect(search_, &QLineEdit::textChanged, this, [this](const QString& t) { find(t); });
    connect(search_, &QLineEdit::returnPressed, this, [this] {
        find(search_->text(), QGuiApplication::keyboardModifiers() & Qt::ShiftModifier);
    });
    connect(deleteBtn_, &QToolButton::clicked, this, &TranscriptPanel::deleteSelection);
    connect(fillersBtn_, &QToolButton::clicked, this, &TranscriptPanel::removeFillerWords);
    connect(retakesBtn_, &QToolButton::clicked, this, &TranscriptPanel::removeRetakes);
    connect(pausesBtn_, &QToolButton::clicked, this, [this] {
        QDialog dlg(this);
        dlg.setWindowTitle(tr("Shorten Pauses"));
        dlg.setObjectName(QStringLiteral("shortenPausesDialog"));
        auto* form = new QFormLayout(&dlg);
        auto* longer = new QDoubleSpinBox(&dlg);
        longer->setRange(0.2, 10);
        longer->setSingleStep(0.1);
        longer->setSuffix(tr(" s"));
        longer->setValue(1.0);
        auto* keep = new QDoubleSpinBox(&dlg);
        keep->setRange(0, 5);
        keep->setSingleStep(0.05);
        keep->setSuffix(tr(" s"));
        keep->setValue(0.3);
        form->addRow(tr("Pauses longer than:"), longer);
        form->addRow(tr("Shorten them to:"), keep);
        auto* box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
        connect(box, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        connect(box, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        form->addRow(box);
        if (dlg.exec() == QDialog::Accepted) removePauses(longer->value(), std::min(keep->value(), longer->value()));
    });
    connect(paperAddBtn_, &QToolButton::clicked, this, [this] { addToPaperEdit(); });
    connect(paperBuildBtn_, &QToolButton::clicked, this, [this] { assemblePaperEdit(); });
    connect(insertBtn_, &QToolButton::clicked, this, [this] { insertSelection(false); });
    connect(overwriteBtn_, &QToolButton::clicked, this, [this] { insertSelection(true); });
    connect(text_, &QTextEdit::selectionChanged, this, [this] {
        if (mode_ == Mode::Source) {
            const auto [a, b] = selectedWords();
            insertBtn_->setEnabled(a >= 0);
            overwriteBtn_->setEnabled(a >= 0);
        } else {
            deleteBtn_->setEnabled(selectedWords().first >= 0);
        }
    });
    connect(state_, &EditorState::projectChanged, this, &TranscriptPanel::rebuild);
    connect(state_, &EditorState::sequenceSwitched, this, &TranscriptPanel::rebuild);
    connect(state_, &EditorState::sourceChanged, this, [this] {
        if (mode_ == Mode::Source) rebuild();
    });
    connect(state_, &EditorState::playheadChanged, this, [this](FrameTime t) {
        if (mode_ != Mode::Sequence) return;
        const double sec = double(t) / fps();
        int cur = -1;
        for (size_t i = 0; i < words_.size(); ++i)
            if (sec >= words_[i].start && sec < std::max(words_[i].end, words_[i].start + 0.05)) cur = int(i);
        if (cur != current_) {
            current_ = cur;
            refreshHighlights();
        }
    });
    setMode(Mode::Sequence);
}

double TranscriptPanel::fps() const {
    const Sequence* s = state_->sequence();
    return s && s->fpsValue() > 0 ? s->fpsValue() : 30.0;
}

void TranscriptPanel::setMode(Mode m) {
    mode_ = m;
    modeBox_->setCurrentIndex(m == Mode::Sequence ? 0 : 1);
    const bool seq = m == Mode::Sequence;
    // Hide one mode's buttons before showing the other's: with both rows showing for a moment, the dock would widen
    // to fit them all and keep that width, squeezing the timeline.
    const std::vector<QToolButton*> sequenceButtons = {deleteBtn_, fillersBtn_, retakesBtn_, pausesBtn_, bleepBtn_},
                                    sourceButtons = {insertBtn_, overwriteBtn_, paperAddBtn_, paperBuildBtn_};
    for (QToolButton* b : seq ? sourceButtons : sequenceButtons) b->setVisible(false);
    for (QToolButton* b : seq ? sequenceButtons : sourceButtons) b->setVisible(true);
    paperList_->setVisible(!seq && paperList_->count() > 0);
    signature_.clear();
    current_ = -1;
    rebuild();
}

void TranscriptPanel::rebuild() {
    std::vector<TranscriptWord> words;
    QString empty;
    std::string language;
    if (mode_ == Mode::Sequence) {
        if (const Sequence* s = state_->sequence()) {
            words = sequenceTranscriptWords(state_->project(), *s);
            language = sequenceTranscriptLanguage(state_->project(), *s);
        }
        empty = tr("Nothing in this sequence has been transcribed. Right-click clips in the Media panel and choose "
                   "Transcribe..., then edit the cut by editing its text here.");
    } else {
        const MediaItem* m = state_->project().findMedia(state_->sourceMedia());
        if (m && m->transcript) language = m->transcript->language;
        if (m && m->transcript)
            for (const auto& seg : m->transcript->segments)
                for (TranscriptWord w : seg.words) {
                    w.speaker = speakerName(*m->transcript, seg.speaker);
                    words.push_back(std::move(w));
                }
        empty = !m ? tr("Open a clip in the Source monitor to see its transcript.")
                   : tr("\"%1\" has not been transcribed. Right-click it in the Media panel and choose Transcribe...")
                         .arg(QString::fromStdString(m->name));
    }
    // Rebuild the text only when the words or their timing changed.
    QString sig = QString::number(int(mode_)) + QString::number(qulonglong(words.size())) + QString::fromStdString(language) +
                  QString::number(int(discourse_));
    for (const std::string& w : state_->project().fillerWords) sig += QString::fromStdString(w) + QLatin1Char('|');
    for (const auto& w : words) sig += QString::fromStdString(w.text + w.speaker) + QString::number(std::lround(w.start * 100));
    if (sig == signature_) return;
    signature_ = sig;
    words_ = std::move(words);
    language_ = language;
    const std::vector<bool> fillerMask = fillerWordMask(words_, fillerOptions());
    spans_.clear();
    found_.clear();
    const int scroll = text_->verticalScrollBar()->value();
    text_->clear();
    text_->setPlaceholderText(empty);
    QTextCursor cur(text_->document());
    QTextCharFormat normal, label, filler, unsure, who;
    label.setForeground(palette().color(QPalette::Disabled, QPalette::Text));
    who.setFontWeight(QFont::Bold);
    who.setFontPointSize(text_->font().pointSizeF() * 0.85);
    label.setFontPointSize(text_->font().pointSizeF() * 0.85);
    filler.setForeground(palette().color(QPalette::Disabled, QPalette::Text));
    filler.setFontItalic(true);
    unsure.setUnderlineStyle(QTextCharFormat::DotLine);
    unsure.setUnderlineColor(QColor(0xd9, 0x9a, 0x2b));
    QTextCharFormat corrected;  // fixed by hand: underlined in green
    corrected.setUnderlineStyle(QTextCharFormat::SingleUnderline);
    corrected.setUnderlineColor(QColor(0x4c, 0xaf, 0x50));
    int paragraphChars = 0, fillers = 0, uncertain = 0;
    Rational rate{int(std::lround(fps() * 1000)), 1000};
    if (const Sequence* s = state_->sequence()) rate = s->fps;
    for (size_t i = 0; i < words_.size(); ++i) {
        const TranscriptWord& w = words_[i];
        const bool newSpeaker = i > 0 && w.speaker != words_[i - 1].speaker;
        const bool newParagraph = i == 0 || newSpeaker || w.start - words_[i - 1].end > 1.5 ||
                                  (endsSentence(words_[i - 1].text) && paragraphChars > 320);
        if (newParagraph) {
            if (i > 0) cur.insertBlock();
            // Who speaks, at each change of speaker.
            if (!w.speaker.empty() && (i == 0 || newSpeaker)) {
                cur.insertText(QString::fromStdString(w.speaker), who);
                cur.insertText(QStringLiteral("  "), normal);
            }
            const QString tc = QString::fromStdString(formatTimecode(FrameTime(std::llround(w.start * fps())), rate));
            spans_.push_back({cur.position(), int(tc.size()), -1, w.start});
            cur.insertText(tc, label);
            cur.insertText(QStringLiteral("  "), normal);
            paragraphChars = 0;
        } else {
            cur.insertText(QStringLiteral(" "), normal);
        }
        const QString t = QString::fromStdString(w.text);
        const bool isFiller = fillerMask[i];
        fillers += isFiller ? 1 : 0;
        uncertain += w.probability < 0.4f ? 1 : 0;
        spans_.push_back({cur.position(), int(t.size()), int(i), w.start});
        cur.insertText(t, isFiller ? filler : !w.original.empty() ? corrected : w.probability < 0.4f ? unsure : normal);
        paragraphChars += int(t.size()) + 1;
    }
    text_->verticalScrollBar()->setValue(scroll);
    if (words_.empty()) status_->clear();
    else if (mode_ == Mode::Sequence)
        status_->setText(tr("%n word(s)", "", int(words_.size())) +
                         (fillers ? tr(", %n filler word(s)", "", fillers) : QString()) +
                         (uncertain ? tr(", %n uncertain (dotted)", "", uncertain) : QString()) +
                         tr(". Click a word to go there; select words and press Delete to cut them."));
    else
        status_->setText(tr("Select words, then Insert or Overwrite them into the timeline."));
    deleteBtn_->setEnabled(false);
    insertBtn_->setEnabled(false);
    overwriteBtn_->setEnabled(false);
    fillersBtn_->setEnabled(fillers > 0);
    retakesBtn_->setEnabled(mode_ == Mode::Sequence && !retakeRanges(words_, fps()).empty());
    pausesBtn_->setEnabled(words_.size() > 1);
    if (!search_->text().isEmpty()) find(search_->text());
    refreshHighlights();
}

void TranscriptPanel::refreshHighlights() {
    QList<QTextEdit::ExtraSelection> sel;
    auto wordRange = [this](int first, int last, const QColor& bg) {
        QTextEdit::ExtraSelection es;
        QTextCursor c(text_->document());
        int a = -1, b = -1;
        for (const Span& s : spans_)
            if (s.word == first) a = s.pos;
        for (const Span& s : spans_)
            if (s.word == last) b = s.pos + s.len;
        if (a < 0 || b < 0) return es;
        c.setPosition(a);
        c.setPosition(b, QTextCursor::KeepAnchor);
        es.cursor = c;
        es.format.setBackground(bg);
        return es;
    };
    for (const auto& [a, b] : found_) sel << wordRange(a, b, QColor(0xd9, 0x9a, 0x2b, 110));
    if (current_ >= 0) sel << wordRange(current_, current_, QColor(theme::kAccent.red(), theme::kAccent.green(), theme::kAccent.blue(), 120));
    text_->setExtraSelections(sel);
}

int TranscriptPanel::wordAtPosition(int pos) const {
    auto it = std::upper_bound(spans_.begin(), spans_.end(), pos, [](int p, const Span& s) { return p < s.pos; });
    if (it == spans_.begin()) return -2;
    --it;
    if (pos > it->pos + it->len) return -2;
    return int(it - spans_.begin());
}

void TranscriptPanel::selectWords(int first, int last) {
    if (first < 0 || last < first || size_t(last) >= words_.size()) return;
    int a = -1, b = -1;
    for (const Span& s : spans_) {
        if (s.word == first) a = s.pos;
        if (s.word == last) b = s.pos + s.len;
    }
    if (a < 0 || b < 0) return;
    QTextCursor c(text_->document());
    c.setPosition(a);
    c.setPosition(b, QTextCursor::KeepAnchor);
    text_->setTextCursor(c);
    text_->ensureCursorVisible();
}

std::pair<int, int> TranscriptPanel::selectedWords() const {
    const QTextCursor c = text_->textCursor();
    if (!c.hasSelection()) return {-1, -1};
    const int a = c.selectionStart(), b = c.selectionEnd();
    int first = -1, last = -1;
    for (const Span& s : spans_) {
        if (s.word < 0 || s.pos + s.len <= a || s.pos >= b) continue;
        if (first < 0) first = s.word;
        last = s.word;
    }
    return {first, last};
}

int TranscriptPanel::find(const QString& textIn, bool backwards) {
    found_.clear();
    QStringList want;
    for (const QString& p : textIn.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts))
        if (const QString n = normalized(p); !n.isEmpty()) want << n;
    if (!want.isEmpty()) {
        std::vector<QString> norm;
        norm.reserve(words_.size());
        for (const auto& w : words_) norm.push_back(normalized(QString::fromStdString(w.text)));
        for (size_t i = 0; i + size_t(want.size()) <= norm.size(); ++i) {
            bool match = true;
            for (int k = 0; k < want.size() && match; ++k) {
                // The last word may be partly typed.
                const QString& n = norm[i + size_t(k)];
                match = k + 1 == want.size() ? n.startsWith(want[k]) : n == want[k];
            }
            if (match) found_.emplace_back(int(i), int(i) + int(want.size()) - 1);
        }
    }
    matches_->setText(want.isEmpty() ? QString() : tr("%n match(es)", "", int(found_.size())));
    refreshHighlights();
    if (found_.empty()) return 0;
    // Select the next (or previous) match after the current selection.
    const int from = selectedWords().first;
    auto pick = found_.front();
    if (backwards) {
        pick = found_.back();
        for (auto it = found_.rbegin(); it != found_.rend(); ++it)
            if (it->first < from) {
                pick = *it;
                break;
            }
    } else {
        for (const auto& f : found_)
            if (f.first > from) {
                pick = f;
                break;
            }
    }
    selectWords(pick.first, pick.second);
    return int(found_.size());
}

bool TranscriptPanel::renameSpeaker(const QString& from, const QString& to) {
    const Id media = state_->sourceMedia();
    const std::string a = from.toStdString(), b = to.trimmed().toStdString();
    if (mode_ != Mode::Source || !media || b.empty() || a == b) return false;
    return state_->edit(tr("Rename Speaker"), [media, a, b](Project& p, Sequence&) {
        MediaItem* m = p.findMedia(media);
        if (!m || !m->transcript) return false;
        for (int i = 0; i < speakerCount(*m->transcript); ++i)
            if (speakerName(*m->transcript, i) == a) {
                auto t = std::make_shared<Transcript>(*m->transcript);
                t->speakerNames.resize(std::max(t->speakerNames.size(), size_t(i) + 1));
                t->speakerNames[size_t(i)] = b;
                m->transcript = t;
                return true;
            }
        return false;
    });
}

bool TranscriptPanel::eventFilter(QObject* obj, QEvent* e) {
    if (obj == paperList_ && e->type() == QEvent::KeyPress) {
        const int key = static_cast<QKeyEvent*>(e)->key();
        if (key == Qt::Key_Delete || key == Qt::Key_Backspace) {
            for (QListWidgetItem* item : paperList_->selectedItems()) delete item;
            if (paperList_->count() == 0) paperList_->setVisible(false);
            return true;
        }
    }
    if (obj == text_->viewport() && e->type() == QEvent::ContextMenu && mode_ == Mode::Source) {
        auto* ce = static_cast<QContextMenuEvent*>(e);
        const int i = wordAtPosition(text_->cursorForPosition(ce->pos()).position());
        const int w = i >= 0 ? spans_[size_t(i)].word : -1;
        if (w >= 0 && !words_[size_t(w)].speaker.empty()) {
            const QString name = QString::fromStdString(words_[size_t(w)].speaker);
            QMenu menu(this);
            QAction* rename = menu.addAction(tr("Rename Speaker \u201c%1\u201d…").arg(name));
            if (menu.exec(ce->globalPos()) == rename) {
                bool ok = false;
                const QString to = QInputDialog::getText(this, tr("Rename Speaker"), tr("Name:"), QLineEdit::Normal, name, &ok);
                if (ok) renameSpeaker(name, to);
            }
            return true;
        }
    }
    if (obj == text_->viewport() && e->type() == QEvent::MouseButtonRelease) {
        auto* me = static_cast<QMouseEvent*>(e);
        if (me->button() == Qt::LeftButton && !text_->textCursor().hasSelection()) {
            const int i = wordAtPosition(text_->cursorForPosition(me->pos()).position());
            if (i >= 0) {
                const double sec = spans_[size_t(i)].seconds;
                const FrameTime f = FrameTime(std::llround(sec * fps()));
                if (mode_ == Mode::Sequence) state_->setPlayhead(f);
                else emit sourceSeekRequested(f);
            }
        }
    } else if (obj == text_ && e->type() == QEvent::KeyPress && mode_ == Mode::Sequence) {
        auto* ke = static_cast<QKeyEvent*>(e);
        if (ke->key() == Qt::Key_Delete || ke->key() == Qt::Key_Backspace) {
            deleteSelection();
            return true;
        }
    }
    return QWidget::eventFilter(obj, e);
}

void TranscriptPanel::deleteSelection() {
    if (mode_ != Mode::Sequence) return;
    const auto [first, last] = selectedWords();
    if (first < 0) return;
    const double f = fps();
    // From the first word to the next word, so the pause after the cut goes too
    // (unless that pause is long; then up to just after the last word).
    const double a = words_[size_t(first)].start;
    double b = words_[size_t(last)].end + 0.1;
    if (size_t(last) + 1 < words_.size()) {
        const double next = words_[size_t(last) + 1].start;
        b = next - b < 0.5 ? next : std::min(b, next);
    }
    const FrameRange range{FrameTime(std::llround(a * f)), FrameTime(std::llround(b * f))};
    const int n = last - first + 1;
    if (state_->apply(tr("Delete Words"), [range, smooth = smoothCutFrames()](Project& p, Sequence& s) { return rippleDeleteRanges(p, s, {range}, smooth); }))
        state_->message(tr("Cut %n word(s)", "", n));
}

void TranscriptPanel::bleepSelection() {
    if (mode_ != Mode::Sequence) return;
    const auto [first, last] = selectedWords();
    if (first < 0) return;
    const std::vector<TranscriptWord> chosen(words_.begin() + first, words_.begin() + last + 1);
    QString why;
    if (state_->apply(tr("Bleep Words"), [chosen, &why](Project& p, Sequence& s) {
            edit::Result r = bleepWords(p, s, chosen);
            if (!r.ok) why = QString::fromStdString(r.error);
            return r;
        }))
        state_->message(tr("Bleeped %n word(s)", "", int(chosen.size())));
    else if (!why.isEmpty())
        state_->message(why);
}

void TranscriptPanel::bleepProfanity() {
    if (mode_ != Mode::Sequence) return;
    const std::vector<TranscriptWord> chosen = profanity(words_);
    if (chosen.empty()) {
        state_->message(tr("No profanity found"));
        return;
    }
    if (state_->apply(tr("Bleep Profanity"), [chosen](Project& p, Sequence& s) { return bleepWords(p, s, chosen); }))
        state_->message(tr("Bleeped %n word(s)", "", int(chosen.size())));
}

FrameTime TranscriptPanel::smoothCutFrames() const {
    return smoothBtn_->isChecked() ? std::max<FrameTime>(2, FrameTime(std::lround(fps() * 0.2))) : 0;
}

bool TranscriptPanel::correctSelection(const QString& text) {
    const auto [a, b] = selectedWords();
    const MediaItem* m = state_->project().findMedia(state_->sourceMedia());
    if (mode_ != Mode::Source || a < 0 || !m || !m->transcript || text.trimmed().isEmpty()) return false;
    const Id id = m->id;
    const std::string typed = text.toStdString();
    return state_->edit(tr("Correct Transcript"), [id, a, b, typed](Project& p, Sequence&) {
        MediaItem* media = p.findMedia(id);
        auto t = std::make_shared<Transcript>(*media->transcript);
        if (!correctWords(*t, size_t(a), size_t(b), typed)) return false;
        media->transcript = t;
        return true;
    });
}

bool TranscriptPanel::revertSelection() {
    const auto [a, b] = selectedWords();
    const MediaItem* m = state_->project().findMedia(state_->sourceMedia());
    if (mode_ != Mode::Source || a < 0 || !m || !m->transcript) return false;
    const Id id = m->id;
    return state_->edit(tr("Revert Correction"), [id, a](Project& p, Sequence&) {
        MediaItem* media = p.findMedia(id);
        auto t = std::make_shared<Transcript>(*media->transcript);
        if (!revertCorrection(*t, size_t(a))) return false;
        media->transcript = t;
        return true;
    });
}

Id TranscriptPanel::regenerateSelection(const QString& text, const std::string& language, QString* error) {
    const auto [a, b] = selectedWords();
    const Sequence* s = state_->sequence();
    if (mode_ != Mode::Sequence || a < 0 || !s || text.trimmed().isEmpty()) return 0;
    const double fps = s->fpsValue();
    const FrameTime from = FrameTime(std::floor(words_[size_t(a)].start * fps + 1e-6)), to = FrameTime(std::ceil(words_[size_t(b)].end * fps - 1e-6));
    if (to <= from) return 0;
    // Whose words they are: the heard (unmuted, soloed if any are) transcribed clips whose own words fall there, as
    // the panel lists them. The voice and the new clip's track come from the one with most of the selected words;
    // every track carrying them is cleared, so the old words are not heard under the new ones.
    std::vector<std::string> chosen;
    for (int i = a; i <= b; ++i) chosen.push_back(words_[size_t(i)].text);
    const bool anySolo = std::any_of(s->audioTracks.begin(), s->audioTracks.end(), [](const Track& t) { return t.solo; });
    int track = -1, best = 0;
    Id clip = 0;
    std::vector<TrackRef> carrying;
    for (int i = 0; i < int(s->audioTracks.size()); ++i) {
        const Track& t = s->audioTracks[size_t(i)];
        if (t.muted || (anySolo && !t.solo)) continue;
        for (const Clip& c : t.clips) {
            if (!c.enabled || c.end() <= from || c.start >= to) continue;
            const MediaItem* m = state_->project().findMedia(c.mediaId);
            if (!m || !m->hasAudio || !m->transcript) continue;
            Sequence only = *s;  // this clip alone, read as the panel reads the sequence
            for (Track& o : only.audioTracks) o.clips.clear();
            for (Track& o : only.videoTracks) o.clips.clear();
            only.audioTracks[size_t(i)].clips = {c};
            only.audioTracks[size_t(i)].solo = false;
            int matched = 0;
            for (const TranscriptWord& w : sequenceTranscriptWords(state_->project(), only))
                if (w.end * fps > double(from) && w.start * fps < double(to) && std::find(chosen.begin(), chosen.end(), w.text) != chosen.end())
                    ++matched;
            if (!matched) continue;
            if (std::none_of(carrying.begin(), carrying.end(), [i](const TrackRef& r) { return r.index == i; }))
                carrying.push_back({TrackKind::Audio, i});
            if (matched > best) best = matched, track = i, clip = c.id;
        }
    }
    ClonedVoice voice;
    if (track < 0 || !clipVoice(state_->project(), *s, clip, voice, error)) {
        if (error && error->isEmpty()) *error = tr("No clip with sound is heard under those words");
        return 0;
    }
    voice.language = findCloneLanguage(language) ? findCloneLanguage(language)->code : "en";
    voice.replace = true;
    const std::vector<Id> made = generateSpeech(state_, {{text.toStdString(), from, to - from}}, {}, 1.0, track, window(), error, &voice);
    if (made.empty()) return 0;
    // The same words on the other tracks (a linked copy of the channels, the next clip's speech) go too, in the same step.
    carrying.erase(std::remove_if(carrying.begin(), carrying.end(), [track](const TrackRef& r) { return r.index == track; }), carrying.end());
    if (!carrying.empty()) state_->amend([&](Project& p, Sequence& sq) { return edit::liftRange(p, sq, from, to, carrying).ok; });
    // The new words in its transcript, so the transcript still reads: each at the time it is said in the new sound
    // (media/WordAlign.h: the pauses heard, and speech-to-text where there is none, when its model is here), or, if
    // that cannot be read, spread over its length by their letters.
    const Clip* c = edit::clipById(*state_->sequence(), made.front());
    if (!c) return made.front();
    const Id media = c->mediaId;
    const QStringList said = text.simplified().split(' ');
    Transcript aligned;
    if (const MediaItem* m = state_->project().findMedia(media)) aligned = alignSaid(m->path, text, voice.language);
    state_->amend([&](Project& p, Sequence&) {
        MediaItem* m = p.findMedia(media);
        if (!m || said.isEmpty()) return false;
        if (!aligned.segments.empty() && aligned.segments.front().words.size() == size_t(said.size())) {
            m->transcript = std::make_shared<Transcript>(aligned);
            return true;
        }
        auto t = std::make_shared<Transcript>();
        t->language = voice.language;
        t->model = "typed";
        TranscriptSegment seg;
        seg.end = m->duration;
        seg.text = text.simplified().toStdString();
        double letters = 0;
        for (const QString& w : said) letters += w.size() + 1;
        double at = 0;
        for (const QString& w : said) {
            TranscriptWord word;
            word.text = w.toStdString();
            word.start = at;
            at += m->duration * (w.size() + 1) / letters;
            word.end = at;
            seg.words.push_back(word);
        }
        t->segments.push_back(seg);
        m->transcript = t;
        return true;
    });
    return made.front();
}

Transcript TranscriptPanel::alignSaid(const std::string& file, const QString& text, const std::string& language) {
    WordAlignOptions o;
    bool checking = false;
    o.model = transcriptionModelPathChecked(&checking);
    const std::string said = text.simplified().toStdString();
    // Off the window's thread, which goes on meanwhile, behind a progress dialog with a Cancel; cancelled (or not read),
    // nothing is placed.
    return withProgress<Transcript>(window(), tr("Placing the new words in their sound…"), [file, said, language, o](const auto& progress) {
        // (no steps to count: the dialog's Cancel looked at every 50 ms, and passed on as the flag alignTextToFile reads
        // as it works)
        std::atomic<bool> cancel{false}, done{false};
        std::thread watch([&] {
            while (!done.load() && !cancel.load()) {
                if (!progress(0.0, QString())) cancel = true;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        });
        Transcript t;
        if (!alignTextToFile(file, said, language, t, o, &cancel) || cancel.load()) t = Transcript();
        done = true;
        watch.join();
        return t;
    });
}

Id TranscriptPanel::translateTranscript(const std::string& to, QString* error) {
    const Sequence* s = state_->sequence();
    if (mode_ != Mode::Sequence || !s) return 0;
    const CaptionTrack sentences = transcriptSentenceTrack(state_->project(), *s);
    if (sentences.captions.empty()) {
        if (error) *error = tr("Nothing in the sequence is transcribed");
        return 0;
    }
    const std::string from = sentences.language.empty() ? "en" : sentences.language;
    if (translationRoute(from, to).empty()) {
        if (error)
            *error = tr("There is no translation from %1 to %2")
                         .arg(QString::fromStdString(translationLanguageName(from)), QString::fromStdString(translationLanguageName(to)));
        return 0;
    }
    // A background job ("captions-translate" reading the transcript, DialogTasks.cpp), the new track one undo step.
    const QJsonObject input{{"sequence", QString::number(s->id)}, {"transcript", true}, {"to", QString::fromStdString(to)}};
    const TaskOutcome r = DialogJobs::of(this)->run(state_, QStringLiteral("captions-translate"), tr("Translating the transcript…"), input, this);
    if (r.how == TaskOutcome::Failed && error) *error = r.error;
    if (!r.done() || !r.applied.value("changed").toBool()) return 0;
    return Id(r.applied.value("track").toString().toULongLong());
}

int TranscriptPanel::replaceInAllTranscripts(const QString& find, const QString& with) {
    int n = 0;
    const std::string f = find.toStdString(), w = with.toStdString();
    state_->edit(tr("Replace in Transcripts"), [&](Project& p, Sequence&) { return (n = replaceInTranscripts(p, f, w)) > 0; });
    return n;
}

int TranscriptPanel::applyVocabulary() {
    int n = 0;
    state_->edit(tr("Fix Near Misses"), [&](Project& p, Sequence&) {
        return (n = applyVocabularySuggestions(p, vocabularySuggestions(p, p.vocabulary))) > 0;
    });
    return n;
}

FillerOptions TranscriptPanel::fillerOptions() const {
    FillerOptions o;
    o.language = language_;
    o.discourse = discourse_;
    o.custom = state_->project().fillerWords;
    return o;
}

void TranscriptPanel::setDiscourseFillers(bool on) {
    if (discourse_ == on) return;
    discourse_ = on;
    appSettings().setValue(QStringLiteral("transcript/discourseFillers"), on);
    if (auto* a = findChild<QAction*>(QStringLiteral("discourseFillers")); a && a->isChecked() != on) a->setChecked(on);
    signature_.clear();
    rebuild();
}

void TranscriptPanel::removeFillerWords() {
    if (mode_ != Mode::Sequence) return;
    const FillerOptions o = fillerOptions();
    const auto ranges = fillerWordRanges(words_, fps(), o);
    if (ranges.empty()) {
        state_->message(tr("No filler words found"));
        return;
    }
    const std::vector<bool> mask = fillerWordMask(words_, o);
    const int n = int(std::count(mask.begin(), mask.end(), true));
    if (state_->apply(tr("Remove Filler Words"), [ranges, smooth = smoothCutFrames()](Project& p, Sequence& s) { return rippleDeleteRanges(p, s, ranges, smooth); }))
        state_->message(tr("Removed %n filler word(s)", "", n));
}

void TranscriptPanel::removeRetakes() {
    if (mode_ != Mode::Sequence) return;
    std::vector<std::pair<size_t, size_t>> takes;
    const auto ranges = retakeRanges(words_, fps(), 3, 30, &takes);
    if (ranges.empty()) {
        state_->message(tr("No retakes found"));
        return;
    }
    if (state_->apply(tr("Remove Retakes"), [ranges, smooth = smoothCutFrames()](Project& p, Sequence& s) { return rippleDeleteRanges(p, s, ranges, smooth); }))
        state_->message(tr("Removed %n broken-off take(s)", "", int(takes.size())));
}

void TranscriptPanel::removePauses(double minPause, double keep) {
    if (mode_ != Mode::Sequence) return;
    const auto ranges = pauseRanges(words_, fps(), minPause, keep);
    if (ranges.empty()) {
        state_->message(tr("No pauses longer than %1 s").arg(minPause));
        return;
    }
    FrameTime total = 0;
    for (const auto& r : ranges) total += r.second - r.first;
    if (state_->apply(tr("Shorten Pauses"), [ranges, smooth = smoothCutFrames()](Project& p, Sequence& s) { return rippleDeleteRanges(p, s, ranges, smooth); }))
        state_->message(tr("Shortened %n pause(s), %1 s shorter", "", int(ranges.size())).arg(double(total) / fps(), 0, 'f', 1));
}

void TranscriptPanel::markSelection() {
    if (mode_ != Mode::Source) return;
    const auto [first, last] = selectedWords();
    if (first < 0) return;
    const double f = fps();
    const FrameTime in = FrameTime(std::floor(words_[size_t(first)].start * f));
    const FrameTime out = std::max(in, FrameTime(std::ceil(words_[size_t(last)].end * f)) - 1);
    state_->setSourceOut(-1);
    state_->setSourceIn(in);
    state_->setSourceOut(out);
    emit sourceSeekRequested(in);
}

void TranscriptPanel::insertSelection(bool overwrite) {
    if (mode_ != Mode::Source || selectedWords().first < 0) return;
    markSelection();
    state_->insertFromSource(overwrite);
}

int TranscriptPanel::addToPaperEdit() {
    if (mode_ != Mode::Source) return paperList_->count();
    const auto [first, last] = selectedWords();
    const Id media = state_->sourceMedia();
    const MediaItem* m = state_->project().findMedia(media);
    if (first < 0 || !m) {
        state_->message(tr("Select the words to add in the source clip's transcript"));
        return paperList_->count();
    }
    QString text;
    for (int i = first; i <= last; ++i) text += (i > first ? " " : "") + QString::fromStdString(words_[size_t(i)].text);
    auto* item = new QListWidgetItem(QStringLiteral("%1 — %2").arg(QString::fromStdString(m->name), text), paperList_);
    item->setData(Qt::UserRole, QVariant::fromValue<qlonglong>(qlonglong(media)));
    item->setData(Qt::UserRole + 1, words_[size_t(first)].start);
    item->setData(Qt::UserRole + 2, words_[size_t(last)].end);
    item->setData(Qt::UserRole + 3, text);
    item->setToolTip(text);
    paperList_->setVisible(true);
    status_->setText(tr("Paper Edit: %n line(s). Drag to reorder, then Assemble.", "", paperList_->count()));
    return paperList_->count();
}

std::vector<PaperLine> TranscriptPanel::paperEdit() const {
    std::vector<PaperLine> lines;
    for (int i = 0; i < paperList_->count(); ++i) {
        const QListWidgetItem* item = paperList_->item(i);
        PaperLine l;
        l.media = Id(item->data(Qt::UserRole).toLongLong());
        l.in = item->data(Qt::UserRole + 1).toDouble();
        l.out = item->data(Qt::UserRole + 2).toDouble();
        l.text = item->data(Qt::UserRole + 3).toString().toStdString();
        lines.push_back(l);
    }
    return lines;
}

void TranscriptPanel::clearPaperEdit() {
    paperList_->clear();
    paperList_->setVisible(false);
}

Id TranscriptPanel::assemblePaperEdit(const QString& name) {
    const std::vector<PaperLine> lines = paperEdit();
    if (lines.empty()) {
        state_->message(tr("Add lines to the Paper Edit first: select words in a source clip's transcript"));
        return 0;
    }
    Id made = 0;
    const std::string title = (name.isEmpty() ? tr("Paper Edit") : name).toStdString();
    state_->edit(tr("Assemble Paper Edit"), [&](Project& p, Sequence&) {
        made = makePaperEdit(p, lines, title);
        return made != 0;
    });
    if (made) {
        state_->setActiveSequence(made);
        state_->message(tr("Assembled %n line(s) into a new sequence", "", int(lines.size())));
    }
    return made;
}

void TranscriptPanel::setSourcePosition(FrameTime frame) {
    sourcePosition_ = frame;
    if (mode_ != Mode::Source) return;
    const double sec = double(frame) / fps();
    int cur = -1;
    for (size_t i = 0; i < words_.size(); ++i)
        if (sec >= words_[i].start && sec < std::max(words_[i].end, words_[i].start + 0.05)) cur = int(i);
    if (cur != current_) {
        current_ = cur;
        refreshHighlights();
    }
}

}  // namespace montage
