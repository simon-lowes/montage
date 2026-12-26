#include "PreferencesDialog.h"
#include "Accessibility.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTableWidget>
#include <QHeaderView>
#include <QToolButton>
#include <QVBoxLayout>

#include "Language.h"
#include "ModelManager.h"
#include "core/Preferences.h"
#include "core/ProposedEdit.h"
#include "media/Inference.h"
#include "media/MediaPool.h"
#include "media/YcbcrExact.h"

namespace montage {

namespace {

QString shown(const char* text) { return text ? QCoreApplication::translate("montage::Preferences", text) : QString(); }

}  // namespace

PreferencesDialog::PreferencesDialog(QWidget* parent) : QDialog(parent) {
    setObjectName(QStringLiteral("preferencesDialog"));
    setWindowTitle(tr("Preferences"));
    auto* layout = new QVBoxLayout(this);
    search_ = new QLineEdit(this);
    search_->setObjectName(QStringLiteral("preferencesSearch"));
    search_->setPlaceholderText(tr("Search the settings"));
    search_->setClearButtonEnabled(true);
    layout->addWidget(search_);
    problem_ = new QLabel(this);
    problem_->setObjectName(QStringLiteral("preferencesProblem"));
    problem_->setWordWrap(true);
    layout->addWidget(problem_);

    auto* middle = new QHBoxLayout;
    pages_ = new QListWidget(this);
    pages_->setObjectName(QStringLiteral("preferencesPages"));
    stack_ = new QStackedWidget(this);
    std::vector<QGridLayout*> grids;
    for (const QString& page : prefs::pages()) {
        auto* item = new QListWidgetItem(shown(page.toLatin1().constData()), pages_);
        item->setData(Qt::UserRole, page);
        auto* scroll = new QScrollArea(stack_);
        // (a pane named by its page, for a screen reader)
        access::describe(scroll, {QAccessible::Pane, [name = item->text()] { return name; }, {}, {}});
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        auto* inner = new QWidget(scroll);
        inner->setObjectName(QStringLiteral("page:") + page);
        auto* grid = new QGridLayout(inner);
        grid->setColumnStretch(1, 1);
        scroll->setWidget(inner);
        stack_->addWidget(scroll);
        grids.push_back(grid);
    }
    pages_->setMaximumWidth(pages_->sizeHintForColumn(0) + 4 * pages_->frameWidth() + 24);
    middle->addWidget(pages_);
    middle->addWidget(stack_, 1);
    layout->addLayout(middle, 1);
    nothing_ = new QLabel(tr("No setting has those words in its name or description."), this);
    nothing_->setObjectName(QStringLiteral("preferencesNothing"));
    nothing_->hide();
    layout->addWidget(nothing_);

    for (const prefs::Setting& s : prefs::all()) {
        const int page = int(prefs::pages().indexOf(QString::fromLatin1(s.page)));
        QGridLayout* grid = grids[size_t(std::max(0, page))];
        Row r;
        r.page = std::max(0, page);
        r.row = grid->parentWidget();
        auto* name = new QLabel(shown(s.label), r.row);
        name->setObjectName(QStringLiteral("name:") + s.key);
        r.editor = makeEditor(s.key);
        r.editor->setParent(r.row);
        r.fallback = new QLabel(r.row);
        r.fallback->setObjectName(QStringLiteral("default:") + s.key);
        r.fallback->setWordWrap(true);
        auto* restore = new QToolButton(r.row);
        restore->setObjectName(QStringLiteral("restore:") + s.key);
        restore->setText(tr("Restore"));
        restore->setToolTip(tr("Use the default again"));
        connect(restore, &QToolButton::clicked, this, [this, key = s.key] {
            prefs::restore(key);
            showRow(key);
            emit changed(key);
        });
        r.restore = restore;
        auto* about = new QLabel(shown(s.description) + (s.restart ? QLatin1Char(' ') + tr("Used from when Montage next starts.") : QString()), r.row);
        about->setObjectName(QStringLiteral("about:") + s.key);
        about->setWordWrap(true);
        about->setEnabled(false);  // (drawn quieter)
        r.note = new QLabel(r.row);
        r.note->setObjectName(QStringLiteral("note:") + s.key);
        r.note->setWordWrap(true);
        const int at = grid->rowCount();
        grid->addWidget(name, at, 0);
        grid->addWidget(r.editor, at, 1);
        grid->addWidget(restore, at, 2);
        grid->addWidget(about, at + 1, 1, 1, 2);
        grid->addWidget(r.fallback, at + 2, 1, 1, 2);
        grid->addWidget(r.note, at + 3, 1, 1, 2);
        // (the row's widgets, so the search can hide them together)
        for (QWidget* w : {static_cast<QWidget*>(name), r.editor, static_cast<QWidget*>(restore), static_cast<QWidget*>(about),
                           static_cast<QWidget*>(r.fallback), static_cast<QWidget*>(r.note)})
            w->setProperty("settingKey", s.key);
        r.words = (shown(s.label) + QLatin1Char(' ') + shown(s.description) + QLatin1Char(' ') + QString::fromUtf8(s.label) +
                   QLatin1Char(' ') + QString::fromUtf8(s.description) + QLatin1Char(' ') + s.key)
                      .toLower();
        rows_[s.key] = r;
    }
    // Proposed edits said no to ("Not this"): this user's own, never offered again until forgotten here.
    {
        QGridLayout* grid = grids[size_t(std::max(0, int(prefs::pages().indexOf(QStringLiteral("Editing")))))];
        QWidget* page = grid->parentWidget();
        auto* name = new QLabel(tr("Dismissed proposed edits"), page);
        dismissed_ = new QListWidget(page);
        dismissed_->setObjectName(QStringLiteral("dismissedEdits"));
        dismissed_->setSelectionMode(QAbstractItemView::ExtendedSelection);
        dismissed_->setMaximumHeight(dismissed_->fontMetrics().lineSpacing() * 8);
        auto* buttons = new QWidget(page);
        auto* v = new QVBoxLayout(buttons);
        v->setContentsMargins(0, 0, 0, 0);
        auto* forget = new QToolButton(buttons);
        forget->setObjectName(QStringLiteral("dismissedForget"));
        forget->setText(tr("Forget"));
        auto* clear = new QToolButton(buttons);
        clear->setObjectName(QStringLiteral("dismissedClear"));
        clear->setText(tr("Forget All"));
        v->addWidget(forget);
        v->addWidget(clear);
        v->addStretch(1);
        auto* about = new QLabel(tr("A proposed edit dismissed with Not this is never offered again; forget it to have it offered again."), page);
        about->setWordWrap(true);
        about->setEnabled(false);  // (drawn quieter)
        const int at = grid->rowCount();
        grid->addWidget(name, at, 0, Qt::AlignTop);
        grid->addWidget(dismissed_, at, 1);
        grid->addWidget(buttons, at, 2);
        grid->addWidget(about, at + 1, 1, 1, 2);
        connect(forget, &QToolButton::clicked, this, [this] {
            for (QListWidgetItem* item : dismissed_->selectedItems()) proposal::forget(item->data(Qt::UserRole).toString().toStdString());
            showDismissed();
        });
        connect(clear, &QToolButton::clicked, this, [this] {
            proposal::clearDismissed();
            showDismissed();
        });
    }
    // Every model Montage can download, with its size, licence and source, downloaded, stopped or removed here.
    {
        QGridLayout* grid = grids[size_t(std::max(0, int(prefs::pages().indexOf(QStringLiteral("Models")))))];
        auto* manager = new ModelManager(grid->parentWidget());
        manager->setObjectName(QStringLiteral("modelManager"));
        grid->addWidget(manager, grid->rowCount(), 0, 1, grid->columnCount() > 0 ? grid->columnCount() : 3);
        connect(this, &PreferencesDialog::changed, manager, [manager](const QString& key) {
            if (key == QLatin1String("models/folder") || key == QLatin1String("models/speech")) manager->refresh();
        });
    }
    for (QGridLayout* grid : grids) grid->setRowStretch(grid->rowCount(), 1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    auto* save = buttons->addButton(tr("Save to File…"), QDialogButtonBox::ActionRole);
    save->setObjectName(QStringLiteral("preferencesSave"));
    auto* load = buttons->addButton(tr("Read from File…"), QDialogButtonBox::ActionRole);
    load->setObjectName(QStringLiteral("preferencesLoad"));
    auto* all = buttons->addButton(tr("Restore All"), QDialogButtonBox::ResetRole);
    all->setObjectName(QStringLiteral("preferencesRestoreAll"));
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::close);
    connect(save, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getSaveFileName(this, tr("Save Settings"), QString(), tr("Montage settings (*.json)"));
        QString why;
        if (!path.isEmpty() && !saveTo(path, &why)) QMessageBox::warning(this, tr("Save Settings"), why);
    });
    connect(load, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Read Settings"), QString(), tr("Montage settings (*.json)"));
        QString why;
        QStringList passed;
        QDialog* review = nullptr;
        if (path.isEmpty()) return;
        if (!loadFrom(path, &passed, &why, &review)) QMessageBox::warning(this, tr("Read Settings"), why);
        else if (!review)
            QMessageBox::information(this, tr("Read Settings"),
                                     passed.isEmpty() ? tr("Nothing in this file changes your settings.")
                                                      : tr("Nothing in this file changes your settings. These were passed over (locked here, "
                                                           "or not Montage's settings): %1")
                                                            .arg(passed.join(QStringLiteral(", "))));
    });
    // A setting that takes effect at once when changed here: where AI models run (the rest are read where they are used,
    // or from the next start).
    connect(this, &PreferencesDialog::changed, this, [](const QString& key) {
        if (key != QLatin1String("ai/inference")) return;
        InferenceMode m = InferenceMode::Auto;
        parseInferenceMode(prefs::text(key).toStdString(), m);
        setInferenceMode(m);
    });
    connect(this, &PreferencesDialog::changed, this, [](const QString& key) {
        if (key != QLatin1String("playback/exactYcbcr")) return;
        setExactYcbcr(prefs::toggle(key));
        MediaPool::instance().clear();  // (frames decoded the other way are not kept)
    });
    connect(all, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, tr("Restore All"), tr("Use every setting's default again?")) != QMessageBox::Yes) return;
        for (const prefs::Setting& s : prefs::all()) {
            prefs::restore(s.key);
            emit changed(s.key);
        }
        refresh();
    });
    connect(pages_, &QListWidget::currentRowChanged, stack_, &QStackedWidget::setCurrentIndex);
    connect(search_, &QLineEdit::textChanged, this, &PreferencesDialog::search);
    pages_->setCurrentRow(0);
    refresh();
    resize(860, 600);
}

PreferencesDialog* PreferencesDialog::open(QWidget* parent) {
    QWidget* window = parent ? parent->window() : nullptr;
    auto* d = window ? window->findChild<PreferencesDialog*>(QString(), Qt::FindDirectChildrenOnly) : nullptr;
    if (!d) {
        d = new PreferencesDialog(window);
        d->setAttribute(Qt::WA_DeleteOnClose, false);
    }
    d->refresh();
    d->show();
    d->raise();
    d->activateWindow();
    return d;
}

QWidget* PreferencesDialog::makeEditor(const QString& key) {
    const prefs::Setting& s = *prefs::find(key);
    QWidget* w = nullptr;
    switch (s.kind) {
        case prefs::Kind::Toggle: {
            auto* box = new QCheckBox(this);
            connect(box, &QCheckBox::toggled, this, [this, key](bool on) { setFrom(key, on); });
            w = box;
            break;
        }
        case prefs::Kind::Whole: {
            auto* box = new QSpinBox(this);
            box->setRange(int(s.min), int(s.max));
            if (s.unit) box->setSuffix(QLatin1Char(' ') + shown(s.unit));
            box->setKeyboardTracking(false);
            connect(box, &QSpinBox::valueChanged, this, [this, key](int v) { setFrom(key, v); });
            w = box;
            break;
        }
        case prefs::Kind::Number: {
            auto* box = new QDoubleSpinBox(this);
            box->setRange(s.min, s.max);
            box->setDecimals(2);
            box->setSingleStep(0.05);
            if (s.unit) box->setSuffix(QLatin1Char(' ') + shown(s.unit));
            box->setKeyboardTracking(false);
            connect(box, &QDoubleSpinBox::valueChanged, this, [this, key](double v) { setFrom(key, v); });
            w = box;
            break;
        }
        case prefs::Kind::Choice: {
            auto* box = new QComboBox(this);
            if (key == QLatin1String("ui/language")) {
                box->addItem(tr("The system's"), QString());
                for (const language::Language& l : language::available()) box->addItem(l.name, l.code);
            } else {
                for (const prefs::Choice& c : s.choices) box->addItem(c.label ? shown(c.label) : c.value, c.value);
            }
            connect(box, &QComboBox::activated, this, [this, key, box](int i) { setFrom(key, box->itemData(i)); });
            w = box;
            break;
        }
        default: {
            auto* holder = new QWidget(this);
            auto* h = new QHBoxLayout(holder);
            h->setContentsMargins(0, 0, 0, 0);
            auto* line = new QLineEdit(holder);
            line->setObjectName(QStringLiteral("text:") + key);
            line->setPlaceholderText(s.kind == prefs::Kind::Text ? tr("Montage's own") : tr("The one Montage finds"));
            h->addWidget(line, 1);
            connect(line, &QLineEdit::editingFinished, this, [this, key, line] { setFrom(key, line->text().trimmed()); });
            if (s.kind != prefs::Kind::Text) {
                auto* choose = new QToolButton(holder);
                choose->setObjectName(QStringLiteral("choose:") + key);
                choose->setText(tr("Choose…"));
                const prefs::Kind kind = s.kind;
                connect(choose, &QToolButton::clicked, this, [this, key, line, kind] {
                    const QString now = line->text();
                    const QString path = kind == prefs::Kind::Folder ? QFileDialog::getExistingDirectory(this, tr("Choose a Folder"), now)
                                                                     : QFileDialog::getOpenFileName(this, tr("Choose a File"), now);
                    if (path.isEmpty()) return;
                    line->setText(path);
                    setFrom(key, path);
                });
                h->addWidget(choose);
            }
            w = holder;
        }
    }
    w->setObjectName(QStringLiteral("edit:") + key);
    return w;
}

void PreferencesDialog::setFrom(const QString& key, const QVariant& value) {
    if (filling_) return;
    if (prefs::get(key) == value && prefs::isSet(key)) return;
    QString why;
    if (!prefs::set(key, value, &why)) QMessageBox::warning(this, tr("Preferences"), why);
    showRow(key);
    emit changed(key);
}

QString PreferencesDialog::shownValue(const QString& key, const QVariant& value) const {
    const prefs::Setting& s = *prefs::find(key);
    switch (s.kind) {
        case prefs::Kind::Toggle:
            return {};  // (said whole where it is shown)
        case prefs::Kind::Whole:
            return s.unit ? QStringLiteral("%1 %2").arg(value.toInt()).arg(shown(s.unit)) : QString::number(value.toInt());
        case prefs::Kind::Number:
            return s.unit ? QStringLiteral("%1 %2").arg(locale().toString(value.toDouble()), shown(s.unit))
                          : locale().toString(value.toDouble());
        case prefs::Kind::Choice:
            if (key == QLatin1String("ui/language"))
                return value.toString().isEmpty() ? tr("the system's") : language::displayName(value.toString());
            for (const prefs::Choice& c : s.choices)
                if (c.value == value.toString()) return c.label ? shown(c.label) : c.value;
            return value.toString();
        case prefs::Kind::Text:
            return value.toString().isEmpty() ? tr("Montage's own") : value.toString();
        default:
            return value.toString().isEmpty() ? tr("the one Montage finds") : value.toString();
    }
}

void PreferencesDialog::showRow(const QString& key) {
    const auto it = rows_.find(key);
    if (it == rows_.end()) return;
    const Row& r = it->second;
    const prefs::Setting& s = *prefs::find(key);
    const QVariant v = prefs::get(key);
    filling_ = true;
    switch (s.kind) {
        case prefs::Kind::Toggle:
            static_cast<QCheckBox*>(r.editor)->setChecked(v.toBool());
            break;
        case prefs::Kind::Whole:
            static_cast<QSpinBox*>(r.editor)->setValue(v.toInt());
            break;
        case prefs::Kind::Number:
            static_cast<QDoubleSpinBox*>(r.editor)->setValue(v.toDouble());
            break;
        case prefs::Kind::Choice: {
            auto* box = static_cast<QComboBox*>(r.editor);
            box->setCurrentIndex(std::max(0, box->findData(v.toString())));
            break;
        }
        default:
            r.editor->findChild<QLineEdit*>()->setText(v.toString());
    }
    filling_ = false;
    // (a toggle's said whole: a lone "on" or "off" is too short a text to translate well)
    if (prefs::find(key)->kind == prefs::Kind::Toggle) r.fallback->setText(prefs::defaultFor(key).toBool() ? tr("Default: on") : tr("Default: off"));
    else r.fallback->setText(tr("Default: %1").arg(shownValue(key, prefs::defaultFor(key))));
    const QString by = prefs::overriddenBy(key);
    const QString lockedBy = prefs::lockedBy(key);
    QStringList notes;
    if (!by.isEmpty()) notes << tr("Overridden by %1 in the environment: that is used, whatever is set here.").arg(by);
    if (!lockedBy.isEmpty()) notes << tr("Locked by the facility's settings file %1, so it cannot be changed here.").arg(lockedBy);
    r.note->setText(notes.join(QLatin1Char(' ')));
    r.note->setVisible(!notes.isEmpty() && r.matched);
    r.editor->setEnabled(by.isEmpty() && lockedBy.isEmpty());
    r.restore->setEnabled(lockedBy.isEmpty() && prefs::isSet(key));
}

void PreferencesDialog::refresh() {
    prefs::reloadFacility();
    const QString problem = prefs::facilityProblem();
    problem_->setText(problem);
    problem_->setVisible(!problem.isEmpty());
    for (const auto& [key, row] : rows_) showRow(key);
    showDismissed();
    // (models downloaded by a feature's own question since this window was last open)
    if (auto* manager = findChild<ModelManager*>(QStringLiteral("modelManager"))) manager->refresh();
    search(search_->text());
}

void PreferencesDialog::showDismissed() {
    dismissed_->clear();
    for (const proposal::Dismissed& d : proposal::dismissed()) {
        const QString title = d.title.empty() ? tr("A proposed edit") : QString::fromStdString(d.title);
        auto* item = new QListWidgetItem(tr("%1 (%2)").arg(title, locale().toString(d.when.toLocalTime(), QLocale::ShortFormat)), dismissed_);
        item->setData(Qt::UserRole, QString::fromStdString(d.fingerprint));
        item->setToolTip(QString::fromStdString(d.fingerprint));
    }
    if (dismissed_->count() == 0) {
        auto* none = new QListWidgetItem(tr("None"), dismissed_);
        none->setFlags(Qt::NoItemFlags);
    }
}

void PreferencesDialog::search(const QString& words) {
    const QStringList each = words.toLower().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    std::vector<int> found(size_t(pages_->count()), 0);
    for (auto& [key, r] : rows_) {
        bool match = true;
        for (const QString& w : each) match = match && r.words.contains(w);
        r.matched = match;
        if (match) ++found[size_t(r.page)];
        for (QWidget* w : r.row->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly)) {
            if (w->property("settingKey").toString() != key) continue;
            w->setVisible(match && (w != r.note || !r.note->text().isEmpty()));
        }
    }
    int first = -1;
    for (int i = 0; i < pages_->count(); ++i) {
        pages_->item(i)->setHidden(found[size_t(i)] == 0);
        if (found[size_t(i)] > 0 && first < 0) first = i;
    }
    nothing_->setVisible(first < 0);
    if (first >= 0 && (pages_->currentRow() < 0 || pages_->item(pages_->currentRow())->isHidden())) pages_->setCurrentRow(first);
}

QString PreferencesDialog::currentPage() const {
    const QListWidgetItem* item = pages_->currentItem();
    return item ? item->data(Qt::UserRole).toString() : QString();
}

void PreferencesDialog::showPage(const QString& page) {
    for (int i = 0; i < pages_->count(); ++i)
        if (pages_->item(i)->data(Qt::UserRole).toString() == page) pages_->setCurrentRow(i);
}

bool PreferencesDialog::saveTo(const QString& path, QString* why) { return prefs::saveTo(path, why); }

bool PreferencesDialog::loadFrom(const QString& path, QStringList* passed, QString* why, QDialog** review) {
    if (review) *review = nullptr;
    std::vector<prefs::FileChange> changes;
    QStringList skipped;
    if (!prefs::changesIn(path, &changes, &skipped, why)) return false;
    if (passed) *passed = skipped;
    if (changes.empty()) return true;
    // What it changes, setting by setting, ticked to be set; one that runs a program, uses an address or lets others
    // drive Montage unticked until it is ticked here.
    auto* dlg = new QDialog(this);
    dlg->setObjectName(QStringLiteral("preferencesReview"));
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setWindowTitle(tr("Read Settings"));
    auto* lay = new QVBoxLayout(dlg);
    auto* intro = new QLabel(tr("%1 changes these settings. Only those ticked are set.").arg(QFileInfo(path).fileName()), dlg);
    intro->setWordWrap(true);
    lay->addWidget(intro);
    auto* table = new QTableWidget(int(changes.size()), 3, dlg);
    table->setObjectName(QStringLiteral("preferencesReviewChanges"));
    table->setHorizontalHeaderLabels({tr("Setting"), tr("Now"), tr("From the file")});
    table->verticalHeader()->hide();
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionMode(QAbstractItemView::NoSelection);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    bool anyRisky = false;
    const auto value = [this](const QString& key, const QVariant& v) {
        return prefs::find(key)->kind == prefs::Kind::Toggle ? (v.toBool() ? tr("On") : tr("Off")) : shownValue(key, v);
    };
    for (int i = 0; i < int(changes.size()); ++i) {
        const prefs::FileChange& c = changes[size_t(i)];
        const prefs::Setting& s = *prefs::find(c.key);
        auto* name = new QTableWidgetItem(shown(s.label));
        name->setData(Qt::UserRole, c.key);
        name->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
        name->setCheckState(s.risky ? Qt::Unchecked : Qt::Checked);
        name->setToolTip(s.risky ? tr("Names a program Montage runs or an address it uses, or lets other programs drive Montage: "
                                      "tick it only if you trust where this file came from.")
                                 : shown(s.description));
        if (s.risky) {
            QFont bold = name->font();
            bold.setBold(true);
            name->setFont(bold);
            anyRisky = true;
        }
        table->setItem(i, 0, name);
        table->setItem(i, 1, new QTableWidgetItem(value(c.key, c.now)));
        auto* to = new QTableWidgetItem(value(c.key, c.value));
        to->setToolTip(to->text());
        table->setItem(i, 2, to);
    }
    lay->addWidget(table, 1);
    if (anyRisky) {
        auto* warn = new QLabel(tr("Settings in bold name a program Montage runs or an address it uses, or let other programs drive "
                                   "Montage. They are set only if you tick them."),
                                dlg);
        warn->setObjectName(QStringLiteral("preferencesReviewRisky"));
        warn->setWordWrap(true);
        lay->addWidget(warn);
    }
    if (!skipped.isEmpty()) {
        auto* over = new QLabel(tr("Passed over (locked here, or not Montage's settings): %1").arg(skipped.join(QStringLiteral(", "))), dlg);
        over->setWordWrap(true);
        lay->addWidget(over);
    }
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, dlg);
    QPushButton* apply = buttons->addButton(tr("Apply"), QDialogButtonBox::AcceptRole);
    apply->setObjectName(QStringLiteral("preferencesReviewApply"));
    lay->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, dlg, &QDialog::reject);
    connect(dlg, &QDialog::accepted, this, [this, table, changes] {
        QStringList set;
        for (int i = 0; i < table->rowCount(); ++i)
            if (table->item(i, 0)->checkState() == Qt::Checked && prefs::set(changes[size_t(i)].key, changes[size_t(i)].value))
                set << changes[size_t(i)].key;
        refresh();
        for (const QString& key : set) emit changed(key);
    });
    dlg->resize(720, std::min(560, dlg->sizeHint().height() + table->rowCount() * table->fontMetrics().lineSpacing()));
    dlg->open();
    if (review) *review = dlg;
    return true;
}

}  // namespace montage
