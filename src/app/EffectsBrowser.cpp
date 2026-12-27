// Montage — effects browser.
#include "EffectsBrowser.h"
#include "Language.h"
#include "render/Ofx.h"

#include "EffectPresetStore.h"

#include <QDesktopServices>
#include <QDrag>
#include <QFileDialog>
#include <QMenu>
#include <QMessageBox>
#include <QUrl>
#include <QFontMetrics>
#include <QHash>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QStyle>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <functional>
#include <utility>

#include "Theme.h"
#include "audio/PluginEffect.h"

namespace montage {

namespace {

constexpr int kTypeRole = Qt::UserRole;
constexpr int kCategoryRole = Qt::UserRole + 1;
constexpr int kSearchRole = Qt::UserRole + 2;  // text the search matches against (leaves only)

bool isLeaf(const QTreeWidgetItem* item) { return item && !item->data(0, kTypeRole).toString().isEmpty(); }

// Small swatch: square for effects and generators, diagonally split for transitions.
QIcon categoryIcon(EffectCategory c) {
    QColor color = theme::kVideoClip;
    bool transition = false;
    switch (c) {
        case EffectCategory::VideoFilter: color = theme::kVideoClip; break;
        case EffectCategory::AudioFilter: color = theme::kAudioClip; break;
        case EffectCategory::VideoTransition: color = theme::kVideoClip; transition = true; break;
        case EffectCategory::AudioTransition: color = theme::kAudioClip; transition = true; break;
        case EffectCategory::Generator: color = theme::kGeneratorClip; break;
        case EffectCategory::Fixed: break;
    }
    QIcon icon;
    for (int scale = 1; scale <= 2; ++scale) {
        QPixmap pm(14 * scale, 14 * scale);
        pm.setDevicePixelRatio(scale);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF r(2.5, 2.5, 9, 9);
        QPainterPath box;
        box.addRoundedRect(r, 2, 2);
        p.fillPath(box, transition ? color.darker(160) : color);
        if (transition) {
            QPainterPath half;
            half.moveTo(r.topLeft());
            half.lineTo(r.topRight());
            half.lineTo(r.bottomLeft());
            half.closeSubpath();
            p.fillPath(half.intersected(box), color);
        }
        p.setPen(QPen(color.lighter(140), 1));
        p.drawPath(box);
        p.end();
        icon.addPixmap(pm);
    }
    return icon;
}

QString tooltipFor(const EffectInfo& info) {
    QStringList lines;
    lines << language::engine(info.displayName);
    if (!info.group.empty()) lines << language::engine(info.group);
    QStringList params;
    for (const ParamInfo& p : info.params) params << language::engine(p.label);
    for (const StringParamInfo& s : info.strings) params << language::engine(s.label);
    if (params.size() > 6) {
        params = params.mid(0, 6);
        params << QStringLiteral("…");
    }
    if (!params.isEmpty()) lines << EffectsBrowser::tr("Parameters: %1").arg(params.join(QStringLiteral(", ")));
    lines << EffectsBrowser::tr("Drag into the timeline, or double-click to apply");
    return lines.join('\n');
}

QPixmap dragPixmap(const QTreeWidgetItem* item, const QWidget* widget) {
    const QString text = item->text(0);
    const QFontMetrics fm(widget->font());
    const QSize size(fm.horizontalAdvance(text) + 34, fm.height() + 12);
    const qreal dpr = widget->devicePixelRatioF();
    QPixmap pm(size * dpr);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(theme::kAccent, 1));
    p.setBrush(theme::kPanelAlt);
    p.drawRoundedRect(QRectF(0.5, 0.5, size.width() - 1, size.height() - 1), 4, 4);
    item->icon(0).paint(&p, QRect(6, (size.height() - 14) / 2, 14, 14));
    p.setPen(theme::kText);
    p.setFont(widget->font());
    p.drawText(QRect(26, 0, size.width() - 30, size.height()), Qt::AlignVCenter | Qt::AlignLeft, text);
    return pm;
}

// Hides leaves not matching `needle` and folders left empty; expands folders with matches.
bool filterItem(QTreeWidgetItem* item, const QString& needle) {
    if (isLeaf(item)) {
        const bool match = needle.isEmpty() || item->data(0, kSearchRole).toString().contains(needle, Qt::CaseInsensitive);
        item->setHidden(!match);
        return match;
    }
    bool any = false;
    for (int i = 0; i < item->childCount(); ++i) any = filterItem(item->child(i), needle) || any;
    item->setHidden(!needle.isEmpty() && !any);
    if (!needle.isEmpty() && any) item->setExpanded(true);
    return any;
}

QTreeWidgetItem* firstVisibleLeaf(QTreeWidgetItem* item) {
    if (item->isHidden()) return nullptr;
    if (isLeaf(item)) return item;
    for (int i = 0; i < item->childCount(); ++i)
        if (QTreeWidgetItem* leaf = firstVisibleLeaf(item->child(i))) return leaf;
    return nullptr;
}

void forEachFolder(QTreeWidgetItem* item, const std::function<void(QTreeWidgetItem*)>& fn) {
    if (isLeaf(item)) return;
    fn(item);
    for (int i = 0; i < item->childCount(); ++i) forEachFolder(item->child(i), fn);
}

// Tree with a custom drag payload and Enter-to-apply.
class EffectTree : public QTreeWidget {
public:
    using QTreeWidget::QTreeWidget;
    std::function<void(QTreeWidgetItem*)> onApply;

protected:
    void startDrag(Qt::DropActions) override {
        QTreeWidgetItem* item = currentItem();
        if (!isLeaf(item)) return;
        const QString type = item->data(0, kTypeRole).toString();
        auto* mime = new QMimeData;
        mime->setData(QString::fromLatin1(kEffectMimeType), type.toUtf8());
        mime->setText(type);
        auto* drag = new QDrag(this);
        drag->setMimeData(mime);
        const QPixmap pm = dragPixmap(item, this);
        drag->setPixmap(pm);
        drag->setHotSpot(QPoint(8, int(pm.deviceIndependentSize().height() / 2)));
        drag->exec(Qt::CopyAction, Qt::CopyAction);
    }

    void keyPressEvent(QKeyEvent* event) override {
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
            if (QTreeWidgetItem* item = currentItem()) {
                if (isLeaf(item)) {
                    if (onApply) onApply(item);
                } else {
                    item->setExpanded(!item->isExpanded());
                }
            }
            event->accept();
            return;
        }
        QTreeWidget::keyPressEvent(event);
    }
};

}  // namespace

// populate() shows these and Montage's own effects, and reads nothing else: what is equal here makes the same tree.
struct EffectsBrowser::Listed {
    struct VideoPlugin {
        std::string id, label, group, description;
        int versionMajor = 1, versionMinor = 0;
        bool transition = false, generator = false, temporal = false, overlay = false, gpu = false;
        bool operator==(const VideoPlugin&) const = default;
    };
    struct Preset {
        QString file, name;
        bool video = true;
        std::vector<std::string> effects;  // their types
        bool operator==(const Preset&) const = default;
    };
    QString language;  // the names are written in it
    std::vector<plugins::Descriptor> audio;
    std::vector<VideoPlugin> video;
    std::vector<Preset> presets;
    bool operator==(const Listed&) const = default;
};

EffectsBrowser::EffectsBrowser(QWidget* parent) : QWidget(parent) {
    search_ = new QLineEdit(this);
    search_->setPlaceholderText(tr("Search effects"));
    search_->setClearButtonEnabled(true);

    auto* tree = new EffectTree(this);
    tree->onApply = [this](QTreeWidgetItem* item) { requestApply(item); };
    tree_ = tree;
    tree_->setHeaderHidden(true);
    tree_->setColumnCount(1);
    tree_->setSelectionMode(QAbstractItemView::SingleSelection);
    tree_->setDragEnabled(true);
    tree_->setDragDropMode(QAbstractItemView::DragOnly);
    tree_->setUniformRowHeights(true);
    tree_->setAnimated(true);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(4);
    layout->addWidget(search_);
    layout->addWidget(tree_, 1);

    reload();

    // What the pointer rests on is shown on the Program monitor (the main window does that), until it moves off.
    tree_->setMouseTracking(true);
    tree_->viewport()->installEventFilter(this);
    rest_ = new QTimer(this);
    rest_->setSingleShot(true);
    rest_->setInterval(200);
    connect(rest_, &QTimer::timeout, this, [this] { point(resting_, restingCategory_); });
    connect(tree_, &QTreeWidget::itemEntered, this, [this](QTreeWidgetItem* item) {
        const QString type = isLeaf(item) ? item->data(0, kTypeRole).toString() : QString();
        if (type == resting_) return;
        resting_ = type;
        restingCategory_ = EffectCategory(item->data(0, kCategoryRole).toInt());
        if (type.isEmpty()) {
            rest_->stop();
            point(QString(), restingCategory_);
        } else {
            rest_->start();
        }
    });

    connect(search_, &QLineEdit::textChanged, this, [this](const QString& text) { applyFilter(text); });
    connect(search_, &QLineEdit::returnPressed, this, [this] { focusFirstMatch(); });
    // Presets: delete one, import a preset file, or show the folder they are kept in.
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(tree_, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        QTreeWidgetItem* item = tree_->itemAt(pos);
        const QString type = item ? item->data(0, kTypeRole).toString() : QString();
        QMenu menu(this);
        if (type.startsWith(QStringLiteral("preset:"))) {
            const QString file = type.mid(7);
            menu.addAction(tr("Delete Preset"), this, [this, file] {
                presets::remove(file);
                reload();
            });
        }
        menu.addAction(tr("Import Preset..."), this, [this] {
            const QString file = QFileDialog::getOpenFileName(this, tr("Import Preset"), QString(), tr("Montage presets (*.montagepreset)"));
            EffectPreset p;
            QString error;
            if (file.isEmpty()) return;
            if (!presets::load(file, p, &error) || presets::save(p, &error).isEmpty())
                QMessageBox::warning(this, tr("Import Preset"), error);
            reload();
        });
        menu.addAction(tr("Show Presets Folder"), this, [] { QDesktopServices::openUrl(QUrl::fromLocalFile(presets::folder())); });
        menu.exec(tree_->viewport()->mapToGlobal(pos));
    });
    connect(tree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item) {
        if (isLeaf(item)) requestApply(item);
    });
}

EffectsBrowser::~EffectsBrowser() = default;

void EffectsBrowser::setFilterText(const QString& text) { search_->setText(text); }

QString EffectsBrowser::filterText() const { return search_->text(); }

EffectsBrowser::Listed EffectsBrowser::listedNow() {
    Listed now;
    now.language = language::installed();
    // The audio plugins this build can run, those turned off left out.
    const plugins::Registry& installed = plugins::Registry::instance();
    for (plugins::Descriptor& d : installed.plugins())
        if (plugins::canHost(d.format) && !d.instrument && !installed.isPluginDisabled(d.id)) now.audio.push_back(std::move(d));
    for (const ofx::PluginDesc& d : ofx::Registry::instance().plugins())
        now.video.push_back({d.id, d.label, d.group, d.description, d.versionMajor, d.versionMinor, d.transition(), d.generator(), d.temporal,
                             d.overlay != 0, d.openGL != "false" || d.openCL});
    for (const auto& [file, preset] : presets::all()) {
        Listed::Preset p{file, QString::fromStdString(preset.name), preset.video, {}};
        for (const Effect& e : preset.effects) p.effects.push_back(e.type);
        now.presets.push_back(std::move(p));
    }
    return now;
}

void EffectsBrowser::reload() {
    auto now = std::make_unique<Listed>(listedNow());
    if (listed_ && *now == *listed_) return;
    listed_ = std::move(now);
    populate(*listed_);
}

void EffectsBrowser::populate(const Listed& now) {
    struct Section {
        EffectCategory category;
        QString title;
        bool grouped;  // sub-folders by EffectInfo::group
    };
    const Section sections[] = {
        {EffectCategory::VideoFilter, tr("Video Effects"), true},
        {EffectCategory::AudioFilter, tr("Audio Effects"), true},
        {EffectCategory::VideoTransition, tr("Video Transitions"), false},
        {EffectCategory::AudioTransition, tr("Audio Transitions"), false},
        {EffectCategory::Generator, tr("Generators & Titles"), false},
    };
    const QIcon folderIcon = style()->standardIcon(QStyle::SP_DirIcon);
    const Qt::ItemFlags folderFlags = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
    const Qt::ItemFlags leafFlags = Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled;

    tree_->clear();
    savedExpansion_.clear();
    for (const Section& section : sections) {
        auto* top = new QTreeWidgetItem(tree_, QStringList{section.title});
        top->setIcon(0, folderIcon);
        top->setFlags(folderFlags);
        const QIcon leafIcon = categoryIcon(section.category);
        QHash<QString, QTreeWidgetItem*> groups;  // catalogue order is kept for groups and leaves

        for (const EffectInfo* info : effectsInCategory(section.category)) {
            QTreeWidgetItem* parent = top;
            const QString group = info->group.empty() ? tr("Other") : language::engine(info->group);
            if (section.grouped) {
                parent = groups.value(group);
                if (!parent) {
                    parent = new QTreeWidgetItem(top, QStringList{group});
                    parent->setIcon(0, folderIcon);
                    parent->setFlags(folderFlags);
                    groups.insert(group, parent);
                }
            }
            const QString name = language::engine(info->displayName);
            const QString type = QString::fromStdString(info->type);
            auto* leaf = new QTreeWidgetItem(parent, QStringList{name});
            leaf->setFlags(leafFlags);
            leaf->setIcon(0, leafIcon);
            leaf->setToolTip(0, tooltipFor(*info));
            leaf->setData(0, kTypeRole, type);
            leaf->setData(0, kCategoryRole, int(info->category));
            // (found by its name as written too)
            leaf->setData(0, kSearchRole, QStringList{name, group, QString::fromStdString(info->displayName), QString::fromStdString(info->group), type}.join(' '));
        }
        top->setExpanded(true);
    }
    // Installed audio plugins, by vendor, after "Audio Effects".
    QTreeWidgetItem* pluginsTop = nullptr;
    QHash<QString, QTreeWidgetItem*> vendors;
    const QIcon pluginIcon = categoryIcon(EffectCategory::AudioFilter);
    for (const plugins::Descriptor& d : now.audio) {
        if (!pluginsTop) {
            pluginsTop = new QTreeWidgetItem(QStringList{tr("Audio Plugins")});
            pluginsTop->setIcon(0, folderIcon);
            pluginsTop->setFlags(folderFlags);
            tree_->insertTopLevelItem(2, pluginsTop);
        }
        const QString vendor = d.vendor.empty() ? tr("Other") : QString::fromStdString(d.vendor);
        QTreeWidgetItem*& folder = vendors[vendor];
        if (!folder) {
            folder = new QTreeWidgetItem(pluginsTop, QStringList{vendor});
            folder->setData(0, language::kUntranslatedRole, !d.vendor.empty());
            folder->setIcon(0, folderIcon);
            folder->setFlags(folderFlags);
        }
        const QString name = QString::fromStdString(d.name);
        auto* leaf = new QTreeWidgetItem(folder, QStringList{name});
        leaf->setData(0, language::kUntranslatedRole, true);
        leaf->setFlags(leafFlags);
        leaf->setIcon(0, pluginIcon);
        QStringList details{QString::fromLatin1(plugins::formatName(d.format)), vendor};
        if (!d.category.empty()) details << QString::fromStdString(d.category);
        if (!d.version.empty()) details << tr("version %1").arg(QString::fromStdString(d.version));
        leaf->setToolTip(0, QStringLiteral("<b>%1</b><br>%2").arg(name.toHtmlEscaped(), details.join(QStringLiteral(" · ")).toHtmlEscaped()));
        leaf->setData(0, kTypeRole, QString::fromStdString(plugins::pluginType(d)));
        leaf->setData(0, kCategoryRole, int(EffectCategory::AudioFilter));
        leaf->setData(0, kSearchRole, QStringList{name, vendor, QString::fromStdString(d.category), tr("plugin")}.join(' '));
    }
    if (pluginsTop) pluginsTop->setExpanded(true);
    // Installed OpenFX video plugins, by the plugin's own grouping, after the video effects.
    QTreeWidgetItem* ofxTop = nullptr;
    QHash<QString, QTreeWidgetItem*> ofxGroups;
    for (const Listed::VideoPlugin& d : now.video) {
        if (!ofxTop) {
            ofxTop = new QTreeWidgetItem(QStringList{tr("Video Plugins")});
            ofxTop->setIcon(0, folderIcon);
            ofxTop->setFlags(folderFlags);
            tree_->insertTopLevelItem(1, ofxTop);
        }
        const QString group = d.group.empty() ? tr("Other") : QString::fromStdString(d.group).replace('/', QStringLiteral(" › "));
        QTreeWidgetItem*& folder = ofxGroups[group];
        if (!folder) {
            folder = new QTreeWidgetItem(ofxTop, QStringList{group});
            folder->setData(0, language::kUntranslatedRole, !d.group.empty());
            folder->setIcon(0, folderIcon);
            folder->setFlags(folderFlags);
        }
        const QString name = QString::fromStdString(d.label);
        auto* leaf = new QTreeWidgetItem(folder, QStringList{name});
        leaf->setData(0, language::kUntranslatedRole, true);
        leaf->setFlags(leafFlags);
        // (a transition goes among the transitions' kind, a generator makes a clip)
        const EffectCategory kind = d.transition ? EffectCategory::VideoTransition : d.generator ? EffectCategory::Generator : EffectCategory::VideoFilter;
        leaf->setIcon(0, categoryIcon(kind));
        QStringList details{QStringLiteral("OpenFX"), group, tr("version %1.%2").arg(d.versionMajor).arg(d.versionMinor)};
        if (d.transition) details << tr("transition");
        if (d.generator) details << tr("generator");
        if (d.temporal) details << tr("uses neighbouring frames");
        if (d.overlay) details << tr("on-screen controls");
        if (d.gpu) details << tr("renders on the GPU");
        leaf->setToolTip(0, QStringLiteral("<b>%1</b><br>%2%3")
                                .arg(name.toHtmlEscaped(), details.join(QStringLiteral(" · ")).toHtmlEscaped(),
                                     d.description.empty() ? QString() : "<br>" + QString::fromStdString(d.description).toHtmlEscaped()));
        leaf->setData(0, kTypeRole, QString::fromStdString(ofx::kTypePrefix + d.id));
        leaf->setData(0, kCategoryRole, int(kind));
        leaf->setData(0, kSearchRole, QStringList{name, group, QStringLiteral("openfx ofx plugin"), d.transition ? tr("transition") : QString(),
                                                  d.generator ? tr("generator") : QString()}
                                          .join(' '));
    }
    if (ofxTop) ofxTop->setExpanded(true);
    // Effect presets saved on this computer, first.
    if (!now.presets.empty()) {
        auto* top = new QTreeWidgetItem(QStringList{tr("Presets")});
        top->setIcon(0, folderIcon);
        top->setFlags(folderFlags);
        tree_->insertTopLevelItem(0, top);
        for (const Listed::Preset& preset : now.presets) {
            const QString& name = preset.name;
            auto* leaf = new QTreeWidgetItem(top, QStringList{name});
            leaf->setData(0, language::kUntranslatedRole, true);
            leaf->setFlags(leafFlags);
            leaf->setIcon(0, categoryIcon(preset.video ? EffectCategory::VideoFilter : EffectCategory::AudioFilter));
            QStringList inside;
            for (const std::string& type : preset.effects)
                if (const EffectInfo* info = findEffectInfo(type)) inside << language::engine(info->displayName);
            leaf->setToolTip(0, QStringLiteral("<b>%1</b><br>%2").arg(name.toHtmlEscaped(), inside.join(QStringLiteral(", ")).toHtmlEscaped()));
            leaf->setData(0, kTypeRole, QStringLiteral("preset:") + preset.file);
            leaf->setData(0, kCategoryRole, int(preset.video ? EffectCategory::VideoFilter : EffectCategory::AudioFilter));
            leaf->setData(0, kSearchRole, QStringList{name, tr("preset"), inside.join(' ')}.join(' '));
        }
        top->setExpanded(true);
    }
    if (!activeFilter_.isEmpty()) {
        const QString filter = activeFilter_;
        activeFilter_.clear();
        applyFilter(filter);
    }
}

void EffectsBrowser::applyFilter(const QString& text) {
    const QString needle = text.trimmed();
    if (needle == activeFilter_) return;
    const bool wasFiltering = !activeFilter_.isEmpty();
    // Remember the user's folder layout when a search starts, restore it when cleared.
    if (!wasFiltering) {
        savedExpansion_.clear();
        for (int i = 0; i < tree_->topLevelItemCount(); ++i)
            forEachFolder(tree_->topLevelItem(i), [this](QTreeWidgetItem* f) { savedExpansion_.insert(f, f->isExpanded()); });
    }
    activeFilter_ = needle;

    tree_->setUpdatesEnabled(false);
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) filterItem(tree_->topLevelItem(i), needle);
    if (needle.isEmpty()) {
        for (auto it = savedExpansion_.cbegin(); it != savedExpansion_.cend(); ++it) it.key()->setExpanded(it.value());
        savedExpansion_.clear();
        if (QTreeWidgetItem* current = tree_->currentItem()) tree_->scrollToItem(current);
    }
    tree_->setUpdatesEnabled(true);
}

void EffectsBrowser::focusFirstMatch() {
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        if (QTreeWidgetItem* leaf = firstVisibleLeaf(tree_->topLevelItem(i))) {
            tree_->setCurrentItem(leaf);
            tree_->scrollToItem(leaf);
            tree_->setFocus(Qt::ShortcutFocusReason);
            return;
        }
    }
}

void EffectsBrowser::point(const QString& type, EffectCategory category) {
    if (type == pointed_) return;
    pointed_ = type;
    if (type.isEmpty()) emit previewEnded();
    else emit previewRequested(type, category);
}

bool EffectsBrowser::pointAt(const QString& type) {
    rest_->stop();
    resting_ = type;
    if (type.isEmpty()) {
        point(QString(), EffectCategory::VideoFilter);
        return true;
    }
    for (QTreeWidgetItemIterator it(tree_); *it; ++it)
        if ((*it)->data(0, kTypeRole).toString() == type) {
            restingCategory_ = EffectCategory((*it)->data(0, kCategoryRole).toInt());
            point(type, restingCategory_);
            return true;
        }
    return false;
}

bool EffectsBrowser::eventFilter(QObject* watched, QEvent* event) {
    // The pointer off the list: nothing is pointed at.
    if (watched == tree_->viewport() && event->type() == QEvent::Leave) {
        rest_->stop();
        resting_.clear();
        point(QString(), EffectCategory::VideoFilter);
    }
    return QWidget::eventFilter(watched, event);
}

void EffectsBrowser::requestApply(QTreeWidgetItem* item) {
    if (!isLeaf(item)) return;
    emit applyRequested(item->data(0, kTypeRole).toString(), EffectCategory(item->data(0, kCategoryRole).toInt()));
}

}  // namespace montage
