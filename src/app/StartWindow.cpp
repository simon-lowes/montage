#include "StartWindow.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QDir>
#include <QGridLayout>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QTextDocument>
#include <QVBoxLayout>

#include "Language.h"
#include "Settings.h"
#include "TemplatesDialog.h"

namespace montage {

bool StartWindow::showAtStart() {
    const QSettings s = appSettings();
    return !s.value(QStringLiteral("welcome/seen"), false).toBool() || s.value(QStringLiteral("welcome/everyStart"), false).toBool();
}

void StartWindow::setSeen(bool everyStart) {
    QSettings s = appSettings();
    s.setValue(QStringLiteral("welcome/seen"), true);
    s.setValue(QStringLiteral("welcome/everyStart"), everyStart);
}

StartWindow::StartWindow(QWidget* parent) : QDialog(parent) {
    setObjectName(QStringLiteral("startWindow"));
    setWindowTitle(tr("Welcome to Montage"));
    auto* v = new QVBoxLayout(this);
    // The place held for how the editor wants to start (filled by a later version; nothing in it yet).
    startChoice_ = new QWidget(this);
    startChoice_->setObjectName(QStringLiteral("startChoice"));
    new QVBoxLayout(startChoice_);
    startChoice_->hide();
    v->addWidget(startChoice_);

    auto* grid = new QGridLayout;
    auto* recentTitle = new QLabel(tr("Open a recent project"), this);
    QFont bold = recentTitle->font();
    bold.setBold(true);
    recentTitle->setFont(bold);
    grid->addWidget(recentTitle, 0, 0);
    recent_ = new QListWidget(this);
    recent_->setObjectName(QStringLiteral("startRecent"));
    for (const QString& p : appSettings().value(QStringLiteral("recentProjects")).toStringList()) {
        auto* item = new QListWidgetItem(QFileInfo(p).completeBaseName(), recent_);
        item->setToolTip(QDir::toNativeSeparators(p));
        item->setData(Qt::UserRole, p);
        if (!QFileInfo::exists(p)) item->setFlags(item->flags() & ~Qt::ItemIsEnabled);
    }
    if (recent_->count() == 0) {
        auto* none = new QListWidgetItem(tr("None yet"), recent_);
        none->setFlags(Qt::NoItemFlags);
    }
    grid->addWidget(recent_, 1, 0);
    auto* templateTitle = new QLabel(tr("Start a new project from a template"), this);
    templateTitle->setFont(bold);
    grid->addWidget(templateTitle, 0, 1);
    templates_ = new QListWidget(this);
    templates_->setObjectName(QStringLiteral("startTemplates"));
    all_ = templates::all();
    for (const templates::Template& t : all_) {
        auto* item = new QListWidgetItem(TemplatesDialog::shownName(t), templates_);
        item->setToolTip(Qt::convertFromPlainText(TemplatesDialog::shownDescription(t)));  // (its words as text, never markup)
    }
    grid->addWidget(templates_, 1, 1);
    v->addLayout(grid, 1);

    auto* row = new QHBoxLayout;
    auto* sample = new QPushButton(tr("Open the Sample Project"), this);
    sample->setObjectName(QStringLiteral("startSample"));
    sample->setToolTip(tr("A short project Montage makes on this computer from its own generators, titles and music, free to use"));
    auto* other = new QPushButton(tr("Open Another Project…"), this);
    other->setObjectName(QStringLiteral("startOpen"));
    auto* empty = new QPushButton(tr("New Empty Project"), this);
    empty->setObjectName(QStringLiteral("startEmpty"));
    for (QPushButton* b : {sample, other, empty}) row->addWidget(b);
    row->addStretch(1);
    v->addLayout(row);
    everyStart_ = new QCheckBox(tr("Show this window when Montage starts"), this);
    everyStart_->setObjectName(QStringLiteral("startEveryTime"));
    everyStart_->setChecked(appSettings().value(QStringLiteral("welcome/everyStart"), false).toBool());
    v->addWidget(everyStart_);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    v->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(everyStart_, &QCheckBox::toggled, this, [](bool on) { setSeen(on); });

    auto chosen = [this](auto&& fn) {
        return [this, fn] {
            setSeen(everyStart_->isChecked());
            accept();
            fn();
        };
    };
    connect(recent_, &QListWidget::itemActivated, this, [this, chosen](QListWidgetItem* item) {
        const QString path = item->data(Qt::UserRole).toString();
        if (!path.isEmpty()) chosen([this, path] { emit openRecent(path); })();
    });
    connect(templates_, &QListWidget::itemActivated, this, [this, chosen](QListWidgetItem* item) {
        const int row = templates_->row(item);
        if (row >= 0 && row < int(all_.size())) chosen([this, t = all_[size_t(row)]] { emit newFromTemplate(t); })();
    });
    connect(sample, &QPushButton::clicked, this, chosen([this] { emit openSample(); }));
    connect(other, &QPushButton::clicked, this, chosen([this] { emit openOther(); }));
    connect(empty, &QPushButton::clicked, this, chosen([this] { emit newEmpty(); }));
    connect(this, &QDialog::rejected, this, [this] { setSeen(everyStart_->isChecked()); });
    resize(720, 440);
}

}  // namespace montage
