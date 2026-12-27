#include "GalleryPanel.h"
#include "FlowLayout.h"
#include "Language.h"

#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QIcon>
#include <QInputDialog>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPixmap>
#include <QPushButton>
#include <QShowEvent>
#include <QToolButton>
#include <QVBoxLayout>

#include "EditorState.h"
#include "core/EditOps.h"
#include "render/Compositor.h"
#include "render/Gallery.h"
#include "media/Jxl.h"

namespace montage {

namespace {
// An album's name as shown: the first one's in the interface's language (it is "Stills" on disk and to scripts, so a
// project's gallery and the shared albums are the same in every language).
QString albumTitle(const std::string& name) { return name == kDefaultAlbum ? language::engine(name) : QString::fromStdString(name); }
}  // namespace

GalleryPanel::GalleryPanel(EditorState* state, QWidget* parent) : QWidget(parent), state_(state) {
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(4, 4, 4, 4);
    auto* top = new QHBoxLayout;
    albums_ = new QComboBox(this);
    albums_->setObjectName(QStringLiteral("galleryAlbum"));
    albums_->setToolTip(tr("Album"));
    language::keepUntranslated(albums_);  // (the albums' names)
    auto* newAlbum = new QToolButton(this);
    newAlbum->setObjectName(QStringLiteral("newAlbum"));
    newAlbum->setText(QStringLiteral("+"));
    newAlbum->setToolTip(tr("New Album…"));
    newAlbum->setPopupMode(QToolButton::InstantPopup);
    auto* albumMenu = new QMenu(newAlbum);
    for (const bool shared : {false, true})
        albumMenu->addAction(shared ? tr("New Shared Album…") : tr("New Album…"), this, [this, shared] {
            bool ok = false;
            const QString name = QInputDialog::getText(this, shared ? tr("New Shared Album") : tr("New Album"),
                                                       shared ? tr("Name (every project lists it):") : tr("Name:"), QLineEdit::Normal, QString(), &ok);
            if (ok && !name.trimmed().isEmpty()) addAlbum(name.trimmed(), shared);
        });
    newAlbum->setMenu(albumMenu);
    top->addWidget(albums_, 1);
    top->addWidget(newAlbum);
    v->addLayout(top);

    list_ = new QListWidget(this);
    list_->setObjectName(QStringLiteral("galleryStills"));
    list_->setViewMode(QListView::IconMode);
    list_->setResizeMode(QListView::Adjust);
    list_->setMovement(QListView::Static);
    list_->setIconSize(QSize(160, 90));
    list_->setGridSize(QSize(176, 128));
    list_->setWordWrap(true);
    list_->setContextMenuPolicy(Qt::CustomContextMenu);
    list_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    v->addWidget(list_, 1);

    auto* buttons = new FlowLayout;
    auto* grabButton = new QPushButton(tr("Grab Still"), this);
    grabButton->setObjectName(QStringLiteral("grabStill"));
    grabButton->setToolTip(tr("Keep the Program monitor's picture with the grade of the clip it shows"));
    wipe_ = new QPushButton(tr("Wipe"), this);
    wipe_->setObjectName(QStringLiteral("wipeStill"));
    wipe_->setCheckable(true);
    wipe_->setToolTip(tr("Compare the Program monitor with the still (drag the divider); double-click a still to do the same"));
    split_ = new QPushButton(tr("Split Screen"), this);
    split_->setObjectName(QStringLiteral("splitStills"));
    split_->setCheckable(true);
    split_->setToolTip(tr("Show the selected stills at once in the Program monitor, each in its part of the frame (drag the divider to see the picture)"));
    auto* apply = new QPushButton(tr("Apply Grade"), this);
    apply->setObjectName(QStringLiteral("applyStill"));
    apply->setToolTip(tr("Put the still's grade on the selected clips (or the clip at the playhead), in place of theirs"));
    buttons->addWidget(grabButton);
    buttons->addWidget(wipe_);
    buttons->addWidget(split_);
    buttons->addWidget(apply);
    v->addLayout(buttons);

    connect(albums_, &QComboBox::currentIndexChanged, this, [this] { refresh(); });
    connect(grabButton, &QPushButton::clicked, this, [this] { grab(); });
    connect(apply, &QPushButton::clicked, this, [this] { applyToSelection(); });
    connect(wipe_, &QPushButton::toggled, this, [this](bool on) { wipe(on); });
    connect(split_, &QPushButton::toggled, this, [this](bool on) { splitScreen(on); });
    connect(list_, &QListWidget::itemSelectionChanged, this, [this] {
        // (the split screen follows the selection while it shows two or more)
        if (splitting_ && selectedStills().size() >= 2) splitScreen(true);
    });
    connect(list_, &QListWidget::itemDoubleClicked, this, [this] {
        // (Another still while wiping: wipe against that one.)
        wipe(!(wipe_->isChecked() && wiping_ == selectedStill()));
    });
    connect(list_, &QListWidget::currentItemChanged, this, [this] {
        if (wipe_->isChecked() && !selectedStill().isEmpty() && selectedStill() != wiping_) wipe(true);
    });
    connect(list_, &QListWidget::customContextMenuRequested, this, [this](const QPoint& at) {
        if (!list_->itemAt(at)) return;
        QMenu menu(this);
        menu.addAction(tr("Apply Grade"), this, [this] { applyToSelection(); });
        // Copies in another album: the project's own, then the shared ones.
        QMenu* copyTo = menu.addMenu(tr("Copy to Album"));
        auto offer = [&](const std::string& name, bool shared) {
            const QString n = QString::fromStdString(name);
            if (n == album() && shared == albumShared()) return;
            copyTo->addAction(shared ? tr("%1 (shared)").arg(albumTitle(name)) : albumTitle(name), this, [this, n, shared] { copySelected(n, shared); });
        };
        for (const std::string& a : galleryAlbums(projectFolder().toStdString())) offer(a, false);
        for (const std::string& a : sharedAlbums()) offer(a, true);
        copyTo->setEnabled(!copyTo->isEmpty());
        menu.addAction(tr("Rename…"), this, [this] {
            GalleryStill s;
            if (!still(selectedStill(), s)) return;
            bool ok = false;
            const QString label = QInputDialog::getText(this, tr("Rename Still"), tr("Label:"), QLineEdit::Normal, QString::fromStdString(s.label), &ok);
            if (!ok || label.trimmed().isEmpty()) return;
            std::string err;
            if (renameStill(folder().toStdString(), s, label.trimmed().toStdString(), &err)) refresh();
            else state_->message(QString::fromStdString(err.empty() ? "Cannot rename the still" : err), 4000);
        });
        menu.addAction(tr("Export Picture…"), this, [this] {
            GalleryStill s;
            if (!still(selectedStill(), s)) return;
            QStringList filters{tr("PNG (*.png)"), tr("JPEG (*.jpg)"), tr("TIFF (*.tif)")};
            if (jxlAvailable()) filters.prepend(s.hdrPicture.empty() ? tr("JPEG XL, lossless (*.jxl)") : tr("JPEG XL, 16-bit HDR (*.jxl)"));
            // (an HDR still as it is kept; an SDR one as linear light)
            filters.prepend(s.hdrPicture.empty() ? tr("OpenEXR, half float (*.exr)") : tr("OpenEXR, half float HDR (*.exr)"));
            QString chosen;
            QString path = QFileDialog::getSaveFileName(this, tr("Export Picture"), QString::fromStdString(s.label), filters.join(";;"), &chosen);
            if (path.isEmpty()) return;
            if (const qsizetype open = chosen.lastIndexOf("(*."); open >= 0 && QFileInfo(path).suffix().isEmpty())
                path += chosen.mid(open + 2).chopped(1);
            std::string err;
            if (exportStillPicture(s, path.toStdString(), &err)) state_->message(tr("Saved the still to %1").arg(path), 4000);
            else state_->message(QString::fromStdString(err), 5000);
        });
        menu.addAction(tr("Delete…"), this, [this] {
            if (QMessageBox::question(this, tr("Delete Still"), tr("Delete this still and its grade from the gallery?")) == QMessageBox::Yes)
                removeSelected();
        });
        menu.exec(list_->viewport()->mapToGlobal(at));
    });
    // Another project, another gallery; a project saved for the first time takes the stills grabbed before.
    shownFolder_ = projectFolder();
    shownProject_ = state_->projectGeneration();
    connect(state_, &EditorState::fileStateChanged, this, [this] {
        const bool sameProject = shownProject_ == state_->projectGeneration();
        if (!sameProject) forgetUntitledStills();
        shownProject_ = state_->projectGeneration();
        if (shownFolder_ == projectFolder()) return;
        if (sameProject && shownFolder_ == QString::fromStdString(galleryFolder("")) && !state_->filePath().isEmpty())
            moveUntitledStills(projectFolder().toStdString());
        shownFolder_ = projectFolder();
        if (wipe_->isChecked()) wipe(false);
        if (splitting_) splitScreen(false);
        refresh();
    });
    refresh();
}

namespace {
constexpr int kAlbumShared = Qt::UserRole + 1;
constexpr int kPictureToRead = Qt::UserRole + 1;  // of a still listed: its picture's file, until it is read

int albumIndex(const QComboBox* albums, const QString& name, bool shared) {
    for (int i = 0; i < albums->count(); ++i)
        if (albums->itemData(i).toString() == name && albums->itemData(i, kAlbumShared).toBool() == shared) return i;
    return -1;
}
}  // namespace

QString GalleryPanel::projectFolder() const { return QString::fromStdString(galleryFolder(state_->filePath().toStdString())); }

QString GalleryPanel::folder() const { return albumShared() ? QString::fromStdString(sharedGalleryFolder()) : projectFolder(); }

QString GalleryPanel::album() const {
    const QString name = albums_->currentIndex() >= 0 ? albums_->currentData().toString() : QString();
    return name.isEmpty() ? QString(kDefaultAlbum) : name;
}

bool GalleryPanel::albumShared() const { return albums_->currentIndex() >= 0 && albums_->currentData(kAlbumShared).toBool(); }

void GalleryPanel::setAlbum(const QString& name, bool shared) {
    refresh();
    albums_->setCurrentIndex(std::max(0, albumIndex(albums_, name, shared)));
}

void GalleryPanel::refresh() {
    const QString picked = selectedStill(), keep = album();
    const QStringList pickedAll = selectedStills();
    const bool keepShared = albumShared();
    {
        const QSignalBlocker b(albums_);
        albums_->clear();
        for (const std::string& a : galleryAlbums(projectFolder().toStdString())) {
            albums_->addItem(albumTitle(a), QString::fromStdString(a));
            albums_->setItemData(albums_->count() - 1, false, kAlbumShared);
        }
        const std::vector<std::string> shared = sharedAlbums();
        if (!shared.empty()) albums_->insertSeparator(albums_->count());
        for (const std::string& a : shared) {
            albums_->addItem(tr("%1 (shared)").arg(albumTitle(a)), QString::fromStdString(a));
            albums_->setItemData(albums_->count() - 1, true, kAlbumShared);
            albums_->setItemData(albums_->count() - 1, tr("A shared album: every project's Gallery lists it"), Qt::ToolTipRole);
        }
        albums_->setCurrentIndex(std::max(0, albumIndex(albums_, keep, keepShared)));
    }
    const QSignalBlocker b(list_);
    list_->clear();
    for (const GalleryStill& s : galleryStills(folder().toStdString(), album().toStdString())) {
        auto* item = new QListWidgetItem(QString::fromStdString(s.label + "  " + s.clip), list_);
        item->setData(Qt::UserRole, QString::fromStdString(s.id));
        item->setData(kPictureToRead, QString::fromStdString(s.picture));
        item->setToolTip(tr("%1 at %2 in %3\nGrabbed %4\n%n grade effect(s)", "", int(s.effects.size()))
                             .arg(QString::fromStdString(s.clip), QString::fromStdString(s.timecode), QString::fromStdString(s.sequence),
                                  QString::fromStdString(s.created).left(16).replace('T', ' ')));
        if (!s.hdrPicture.empty()) item->setToolTip(item->toolTip() + tr("\nHDR kept as OpenEXR"));
        if (item->data(Qt::UserRole).toString() == picked) list_->setCurrentItem(item);
    }
    for (int i = 0; i < list_->count(); ++i)
        if (pickedAll.contains(list_->item(i)->data(Qt::UserRole).toString())) list_->item(i)->setSelected(true);
    // (The pictures are kept at full size, so reading an album's takes a while: not before the panel is seen.)
    if (isVisible()) showPictures();
}

void GalleryPanel::showPictures() {
    const QSignalBlocker b(list_);
    bool read = false;
    for (int i = 0; i < list_->count(); ++i) {
        QListWidgetItem* item = list_->item(i);
        const QString file = item->data(kPictureToRead).toString();
        if (file.isEmpty()) continue;
        QPixmap pm(file);
        if (!pm.isNull()) pm = pm.scaled(list_->iconSize(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
        item->setIcon(QIcon(pm));
        item->setData(kPictureToRead, QVariant());
        read = true;
    }
    // (Laid out while the stills were words only: again with their pictures, which take more room.)
    if (read) list_->doItemsLayout();
}

void GalleryPanel::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    showPictures();
}

QStringList GalleryPanel::selectedStills() const {
    QStringList ids;
    for (int i = 0; i < list_->count(); ++i)
        if (list_->item(i)->isSelected()) ids << list_->item(i)->data(Qt::UserRole).toString();
    return ids;
}

void GalleryPanel::selectStills(const QStringList& ids) {
    const QSignalBlocker b(list_);
    list_->clearSelection();
    for (int i = 0; i < list_->count(); ++i)
        if (ids.contains(list_->item(i)->data(Qt::UserRole).toString())) {
            if (!list_->currentItem() || !ids.contains(list_->currentItem()->data(Qt::UserRole).toString()))
                list_->setCurrentItem(list_->item(i), QItemSelectionModel::NoUpdate);
            list_->item(i)->setSelected(true);
        }
    if (splitting_ && selectedStills().size() >= 2) splitScreen(true);
}

bool GalleryPanel::splitScreen(bool on) {
    std::vector<GalleryStill> picked;
    if (on) {
        for (const QString& id : selectedStills())
            if (GalleryStill g; still(id, g)) picked.push_back(std::move(g));
        if (picked.size() < 2) {
            state_->message(tr("Select two or more stills (up to %1) for a split screen").arg(kMaxSplitStills), 4000);
            on = false;
        }
    }
    {
        const QSignalBlocker b(split_);
        split_->setChecked(on);
    }
    if (!on) {
        const bool was = splitting_;
        splitting_ = false;
        if (was) {
            emit dividerRequested(0.5);
            emit compareCleared();
        }
        return false;
    }
    if (picked.size() > size_t(kMaxSplitStills)) picked.resize(size_t(kMaxSplitStills));
    if (wipe_->isChecked()) {
        const QSignalBlocker b(wipe_);
        wipe_->setChecked(false);
        wiping_.clear();
    }
    // The sequence's frame, at most 1920 wide (as stills are grabbed).
    const Sequence* s = state_->sequence();
    int w = s && s->width > 0 ? s->width : 1920, h = s && s->height > 0 ? s->height : 1080;
    if (w > 1920) {
        h = std::max(1, int(int64_t(h) * 1920 / w));
        w = 1920;
    }
    QStringList labels;
    for (const GalleryStill& g : picked) labels << QString::fromStdString(g.label);
    splitting_ = true;
    emit compareRequested(splitScreenPicture(picked, w, h), tr("Stills %1").arg(labels.join(QStringLiteral(", "))));
    emit dividerRequested(1.0);
    return true;
}

bool GalleryPanel::copySelected(const QString& toAlbum, bool shared) {
    const QString to = shared ? QString::fromStdString(sharedGalleryFolder()) : projectFolder();
    int copied = 0;
    std::string err;
    for (const QString& id : selectedStills())
        if (GalleryStill g; still(id, g) && copyStill(folder().toStdString(), g, to.toStdString(), toAlbum.toStdString(), nullptr, &err)) ++copied;
    if (!copied) {
        state_->message(err.empty() ? tr("Pick the stills to copy") : QString::fromStdString(err), 4000);
        return false;
    }
    state_->message(tr("Copied %n still(s) to %1", "", copied).arg(toAlbum), 3000);
    refresh();
    return true;
}

QString GalleryPanel::selectedStill() const {
    const QListWidgetItem* item = list_->currentItem();
    return item ? item->data(Qt::UserRole).toString() : QString();
}

void GalleryPanel::selectStill(const QString& id) {
    for (int i = 0; i < list_->count(); ++i)
        if (list_->item(i)->data(Qt::UserRole).toString() == id) list_->setCurrentRow(i);
}

bool GalleryPanel::still(const QString& id, GalleryStill& out) const {
    return !id.isEmpty() && findStill(folder().toStdString(), album().toStdString(), id.toStdString(), out);
}

bool GalleryPanel::grab() {
    const Sequence* s = state_->sequence();
    if (!s) return false;
    GalleryStill g;
    std::string err;
    if (!grabStill(state_->project(), *s, state_->playhead(), folder().toStdString(), album().toStdString(), g, &err)) {
        state_->message(QString::fromStdString(err), 5000);
        return false;
    }
    refresh();
    selectStill(QString::fromStdString(g.id));
    state_->message(tr("Grabbed still %1 of %2").arg(QString::fromStdString(g.label), QString::fromStdString(g.clip)), 3000);
    return true;
}

bool GalleryPanel::applyToSelection() {
    GalleryStill g;
    if (!still(selectedStill(), g)) {
        state_->message(tr("Pick a still to apply"), 4000);
        return false;
    }
    const Sequence* s = state_->sequence();
    if (!s) return false;
    // The selected picture clips, else the top one at the playhead.
    std::vector<Id> clips;
    for (Id id : state_->selectedClips())
        if (const auto loc = edit::locate(*s, id); loc && loc->track.kind == TrackKind::Video) clips.push_back(id);
    if (clips.empty()) {
        const std::vector<bool> mattes = hiddenMatteTracks(*s, state_->playhead());
        for (int i = int(s->videoTracks.size()) - 1; i >= 0 && clips.empty(); --i)
            if (!s->videoTracks[size_t(i)].muted && !mattes[size_t(i)])  // (the one the picture shows, as Grab Still takes)
                if (const Clip* c = edit::clipAt(*s, TrackRef{TrackKind::Video, i}, state_->playhead()); c && c->enabled) clips.push_back(c->id);
    }
    if (clips.empty()) {
        state_->message(tr("Select the clips to grade"), 4000);
        return false;
    }
    return state_->apply(tr("Apply Still Grade"), [g, clips](Project& p, Sequence& sq) { return edit::applyStillGrade(p, sq, g, clips); });
}

bool GalleryPanel::wipe(bool on) {
    GalleryStill g;
    if (on && !still(selectedStill(), g)) {
        state_->message(tr("Pick a still to wipe against"), 4000);
        on = false;
    }
    {
        const QSignalBlocker b(wipe_);
        wipe_->setChecked(on);
    }
    if (!on) {
        const bool was = !wiping_.isEmpty();
        wiping_.clear();
        if (was) emit compareCleared();
        return false;
    }
    const QImage picture(QString::fromStdString(g.picture));
    if (picture.isNull()) {
        state_->message(tr("The still's picture is missing"), 4000);
        return wipe(false);
    }
    if (splitting_) {
        splitting_ = false;
        const QSignalBlocker b(split_);
        split_->setChecked(false);
        emit dividerRequested(0.5);
    }
    wiping_ = QString::fromStdString(g.id);
    emit compareRequested(picture.convertToFormat(QImage::Format_RGBA8888), tr("Still %1: %2").arg(QString::fromStdString(g.label), QString::fromStdString(g.clip)));
    return true;
}

bool GalleryPanel::removeSelected() {
    GalleryStill g;
    if (!still(selectedStill(), g)) return false;
    if (wiping_ == QString::fromStdString(g.id)) wipe(false);
    const bool ok = removeStill(folder().toStdString(), g);
    refresh();
    return ok;
}

bool GalleryPanel::addAlbum(const QString& name, bool shared) {
    std::string err;
    const std::string where = shared ? sharedGalleryFolder() : projectFolder().toStdString();
    if (!montage::addAlbum(where, name.toStdString(), &err)) {
        state_->message(QString::fromStdString(err), 4000);
        return false;
    }
    setAlbum(name, shared);
    return true;
}

void GalleryPanel::wipeEnded() {
    const QSignalBlocker b(wipe_);
    wipe_->setChecked(false);
    wiping_.clear();
    const QSignalBlocker c(split_);
    split_->setChecked(false);
    if (splitting_) emit dividerRequested(0.5);
    splitting_ = false;
}

}  // namespace montage
