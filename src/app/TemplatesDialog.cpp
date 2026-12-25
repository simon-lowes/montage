#include "TemplatesDialog.h"

#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QTextDocument>
#include <QVBoxLayout>

namespace montage {

QString TemplatesDialog::shownName(const templates::Template& t) {
    return t.shipped ? QCoreApplication::translate("montage::Templates", t.name.toUtf8().constData()) : t.name;
}

QString TemplatesDialog::shownDescription(const templates::Template& t) {
    if (t.newer) return tr("A newer version of Montage saved this template: update Montage to use it.");
    return t.shipped ? QCoreApplication::translate("montage::Templates", t.description.toUtf8().constData()) : t.description;
}

TemplatesDialog::TemplatesDialog(bool forSequence, QWidget* parent) : QDialog(parent) {
    setObjectName(QStringLiteral("templatesDialog"));
    setWindowTitle(forSequence ? tr("New Sequence from Template") : tr("New Project from Template"));
    auto* v = new QVBoxLayout(this);
    auto* intro = new QLabel(forSequence ? tr("The template's sequence is added to this project, with its settings, tracks and titles.")
                                         : tr("A new project starts with the template's sequences, tracks, bins, titles and settings."),
                             this);
    intro->setWordWrap(true);
    v->addWidget(intro);
    list_ = new QListWidget(this);
    list_->setObjectName(QStringLiteral("templateList"));
    v->addWidget(list_, 1);
    about_ = new QLabel(this);
    about_->setObjectName(QStringLiteral("templateAbout"));
    about_->setWordWrap(true);
    about_->setTextFormat(Qt::PlainText);  // (a template's own words are text, never markup)
    about_->setMinimumHeight(about_->fontMetrics().lineSpacing() * 3);
    v->addWidget(about_);
    auto* where = new QLabel(tr("Your templates are kept in %1 (Edit › Preferences › Libraries).").arg(QDir::toNativeSeparators(templates::userFolder())), this);
    where->setWordWrap(true);
    where->setEnabled(false);  // (drawn quieter)
    v->addWidget(where);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    create_ = buttons->addButton(tr("Create"), QDialogButtonBox::AcceptRole);
    create_->setObjectName(QStringLiteral("templateCreate"));
    delete_ = buttons->addButton(tr("Delete"), QDialogButtonBox::DestructiveRole);
    delete_->setObjectName(QStringLiteral("templateDelete"));
    v->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(delete_, &QPushButton::clicked, this, [this] { deletePicked(); });
    connect(list_, &QListWidget::currentRowChanged, this, [this] { showPicked(); });
    connect(list_, &QListWidget::itemDoubleClicked, this, [this] {
        if (create_->isEnabled()) accept();
    });
    reload();
    resize(520, 420);
}

void TemplatesDialog::reload() {
    all_ = templates::all();
    list_->clear();
    for (const templates::Template& t : all_) {
        auto* item = new QListWidgetItem(t.shipped ? shownName(t) : tr("%1 (yours)").arg(t.name), list_);
        item->setToolTip(Qt::convertFromPlainText(shownDescription(t)));  // (its words as text, never markup)
    }
    list_->setCurrentRow(all_.empty() ? -1 : 0);
    showPicked();
}

const templates::Template* TemplatesDialog::picked() const {
    const int row = list_->currentRow();
    return row >= 0 && row < int(all_.size()) ? &all_[size_t(row)] : nullptr;
}

void TemplatesDialog::pick(int row) { list_->setCurrentRow(row); }

void TemplatesDialog::showPicked() {
    const templates::Template* t = picked();
    QString text;
    if (t) {
        text = shownDescription(*t);
        if (const Sequence* s = t->project.active())
            text += (text.isEmpty() ? QString() : QStringLiteral("\n")) +
                    tr("%1 × %2 at %3 fps, %4 video and %5 audio tracks")
                        .arg(s->width)
                        .arg(s->height)
                        .arg(s->fpsValue(), 0, 'f', s->fps.den == 1 ? 0 : 3)
                        .arg(s->videoTracks.size())
                        .arg(s->audioTracks.size());
    }
    about_->setText(text);
    create_->setEnabled(t && !t->newer);
    delete_->setEnabled(t && !t->shipped);
}

bool TemplatesDialog::deletePicked(bool ask) {
    const templates::Template* t = picked();
    if (!t || t->shipped) return false;
    if (ask && QMessageBox::question(this, tr("Delete Template"), Qt::convertFromPlainText(tr("Delete the template “%1”?").arg(t->name))) != QMessageBox::Yes) return false;
    QString why;
    if (!templates::remove(*t, &why)) {
        QMessageBox::warning(this, tr("Delete Template"), why);
        return false;
    }
    reload();
    return true;
}

std::optional<templates::Template> TemplatesDialog::choose(QWidget* parent, bool forSequence) {
    TemplatesDialog d(forSequence, parent);
    if (d.exec() != QDialog::Accepted || !d.picked()) return std::nullopt;
    return *d.picked();
}

}  // namespace montage
