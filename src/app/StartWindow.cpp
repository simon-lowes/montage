#include "StartWindow.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QDir>
#include <QFileDialog>
#include <QGridLayout>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QTextDocument>
#include <QVBoxLayout>

#include "Language.h"
#include "Settings.h"
#include "TemplatesDialog.h"
#include "core/Folders.h"
#include "core/Preferences.h"
#include "media/ModelFiles.h"

namespace montage {

namespace {

QString folderFor(const QString& key) {
    if (key == QLatin1String("projects/folder")) return projectsFolder();
    if (key == QLatin1String("cache/folder")) return cacheFolder();
    return QString::fromStdString(modelsDirectory());
}

}  // namespace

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

    // The first run: where things are kept, and the optional models.
    if (!appSettings().value(QStringLiteral("welcome/seen"), false).toBool()) {
        firstRun_ = new QWidget(this);
        firstRun_->setObjectName(QStringLiteral("firstRun"));
        auto* f = new QGridLayout(firstRun_);
        f->setContentsMargins(0, 0, 0, 0);
        auto* title = new QLabel(tr("Before you start"), firstRun_);
        QFont heading = title->font();
        heading.setBold(true);
        title->setFont(heading);
        f->addWidget(title, 0, 0, 1, 3);
        const struct {
            const char* key;
            const char* label;
            const char* button;
        } rows[] = {
            {"projects/folder", QT_TR_NOOP("New projects are saved in"), "firstRunProjects"},
            {"cache/folder", QT_TR_NOOP("What Montage can make again is kept in"), "firstRunCache"},
            {"models/folder", QT_TR_NOOP("Downloaded models are kept in"), "firstRunModels"},
        };
        int at = 1;
        for (const auto& r : rows) {
            const QString key = QString::fromLatin1(r.key);
            f->addWidget(new QLabel(tr(r.label), firstRun_), at, 0);
            auto* shown = new QLabel(firstRun_);
            shown->setObjectName(QString::fromLatin1(r.button) + QStringLiteral("Folder"));
            shown->setTextInteractionFlags(Qt::TextSelectableByMouse);
            shown->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);  // (a long path cut short, whole in its tip)
            folders_.insert(key, shown);
            f->addWidget(shown, at, 1);
            auto* change = new QPushButton(tr("Change…"), firstRun_);
            change->setObjectName(QString::fromLatin1(r.button));
            f->addWidget(change, at, 2);
            connect(change, &QPushButton::clicked, this, [this, key] {
                const QString chosen = QFileDialog::getExistingDirectory(this, tr("Choose a Folder"), folderShown(key));
                if (chosen.isEmpty()) return;
                QString why;
                if (!setFolder(key, chosen, &why)) QMessageBox::warning(this, tr("Choose a Folder"), why);
            });
            showFolder(key);
            ++at;
        }
        auto* models = new QLabel(tr("Montage works without downloading anything. Some features use a model (for "
                                     "masks, speech, sound, translation…): each offers to download its own the first "
                                     "time, or download them all now, see their sizes and licences, and remove them "
                                     "from the model manager. Everything you change here is in Preferences too."),
                                  firstRun_);
        models->setWordWrap(true);
        f->addWidget(models, at, 0, 1, 2);
        auto* manage = new QPushButton(tr("Manage Models…"), firstRun_);
        manage->setObjectName(QStringLiteral("firstRunManageModels"));
        f->addWidget(manage, at, 2, Qt::AlignTop);
        f->setColumnStretch(1, 1);
        connect(manage, &QPushButton::clicked, this, &StartWindow::manageModels);
        v->addWidget(firstRun_);
    }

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
        if (t.newer) item->setFlags(item->flags() & ~Qt::ItemIsEnabled);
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

QString StartWindow::folderShown(const QString& key) const {
    const QLabel* shown = folders_.value(key);
    return shown ? shown->property("folder").toString() : folderFor(key);
}

bool StartWindow::setFolder(const QString& key, const QString& folder, QString* why) {
    if (!prefs::set(key, QDir::cleanPath(folder), why)) return false;
    showFolder(key);
    return true;
}

void StartWindow::showFolder(const QString& key) {
    QLabel* shown = folders_.value(key);
    if (!shown) return;
    const QString folder = folderFor(key);
    shown->setProperty("folder", folder);
    shown->setText(QDir::toNativeSeparators(folder));
    shown->setToolTip(key == QLatin1String("cache/folder")
                          ? QDir::toNativeSeparators(folder) + QLatin1Char('\n') + tr("A change is used from the next time Montage starts")
                          : QDir::toNativeSeparators(folder));
}

}  // namespace montage
