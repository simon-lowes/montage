#include "Keymap.h"
#include "Settings.h"

#include <QAction>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QShortcut>
#include <QCoreApplication>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QWidget>

namespace montage::keymap {

namespace {

const char* const kId = "keymapId";
const char* const kDefault = "keymapDefault";
const char* const kShown = "keymapShown";  // the command and its menu in the interface's language
const char* const kShownMenu = "keymapShownMenu";
const char* const kGroup = "keymap/";

QString clean(QString s) {
    s.remove('&');
    s.remove(QStringLiteral("…"));
    s.remove(QStringLiteral("..."));
    return s.trimmed();
}

QString keyText(const QKeySequence& k) { return k.toString(QKeySequence::PortableText); }

QString keysText(const QList<QKeySequence>& keys) {
    QStringList out;
    for (const QKeySequence& k : keys) out << keyText(k);
    return out.join(QStringLiteral("; "));
}
QList<QKeySequence> keysFrom(const QString& text) {
    QList<QKeySequence> out;
    for (const QString& k : text.split(QStringLiteral("; "), Qt::SkipEmptyParts)) out << QKeySequence::fromString(k, QKeySequence::PortableText);
    return out;
}

// Every key Montage gives the action (some have two, as Redo has Ctrl+Shift+Z and Ctrl+Y).
QList<QKeySequence> defaultKeys(const QAction* a) { return keysFrom(a->property(kDefault).toString()); }

// The ids commands had before their menu text changed (an id is its menu and text): keys saved under them, and
// controller and Speed Editor mappings naming them, still reach the command.
const std::pair<const char*, const char*> kRenamedIds[] = {
    {"File/Export Final Cut Pro 7 XML (Premiere, Resolve)", "File/Export Final Cut Pro 7 XML"},
    {"File/Export FCPXML (Final Cut Pro)", "File/Export FCPXML"},
    {"File/Export AAF (Pro Tools, Fairlight, Media Composer)", "File/Export AAF"},
    {"File/Export AAF, Sound Only (Pro Tools, Fairlight)", "File/Export AAF, Sound Only"},
    {"File/Export AAF with Media (Media Composer)", "File/Export AAF with Media"},
};

// An id as commands are named now.
QString currentId(const QString& id) {
    for (const auto& [was, is] : kRenamedIds)
        if (id == QLatin1String(was)) return QString::fromLatin1(is);
    return id;
}

// Saves the action's key if it differs from its own, else forgets it.
void persist(const QAction* a) {
    QSettings s = appSettings();
    const QString id = idOf(a);
    // (a key saved under the command's former id is this one's now: gone with it, so it cannot come back at the next
    // start once this key is cleared or given to another command)
    for (const auto& [was, is] : kRenamedIds)
        if (id == QLatin1String(is)) s.remove(kGroup + QString::fromLatin1(was));
    if (a->shortcuts() == defaultKeys(a)) s.remove(kGroup + id);
    else s.setValue(kGroup + id, a->shortcut().isEmpty() ? QStringLiteral("none") : keysText(a->shortcuts()));
}

void setKeys(QAction* a, const QList<QKeySequence>& keys) {
    a->setShortcuts(keys);
    const QKeySequence k = keys.isEmpty() ? QKeySequence() : keys.front();
    // Tool buttons show their key in the tooltip.
    QString tip = a->toolTip();
    const int open = tip.lastIndexOf(QStringLiteral(" ("));
    if (open > 0 && tip.endsWith(')') && a->isCheckable()) tip = tip.left(open);
    if (a->isCheckable() && !tip.isEmpty() && tip != clean(a->text()))
        a->setToolTip(k.isEmpty() ? tip : QStringLiteral("%1 (%2)").arg(tip, k.toString(QKeySequence::NativeText)));
}

// Other editors' layouts, as changes from Montage's own (which follows Premiere Pro).
// Keys are Qt's portable text; "Ctrl" is Cmd on macOS. "" removes a key.
struct Preset {
    const char* name;
    std::vector<std::pair<const char*, const char*>> keys;
};

const std::vector<Preset>& presetTable() {
    static const std::vector<Preset> table = {
        {"Montage", {}},
        {"Final Cut Pro-style",
         {
             {"Tools/Select", "A"},
             {"Tools/Razor", "B"},
             {"Tools/Ripple", "T"},
             {"Tools/Roll", ""},
             {"Tools/Slip", ""},
             {"Tools/Slide", ""},
             {"Tools/Hand", "H"},
             {"Clip/Insert from Source", "W"},
             {"Clip/Overwrite from Source", "D"},
             {"Clip/Add Edit", "Ctrl+B"},
             {"Sequence/Snapping", "N"},
             {"Clip/Add Frame Hold", "Alt+F"},
             {"Clip/Match Frame", "Shift+F"},
             {"Sequence/Extend Edit", "Shift+X"},
             {"Sequence/Select Clips After Playhead", ""},
             {"Sequence/Select Clips After Playhead on Target Track", ""},
             {"Sequence/Ripple Trim Previous Edit to Playhead", ""},
             {"Sequence/Ripple Trim Next Edit to Playhead", ""},
             {"Sequence/Zoom In", "Ctrl+="},
             {"Sequence/Zoom Out", "Ctrl+-"},
             {"Sequence/Zoom to Fit", "Shift+Z"},
             {"File/Export Media", "Ctrl+E"},
             {"Edit/Paste Attributes", "Ctrl+Shift+V"},
             {"Clip/Nudge Left", ","},
             {"Clip/Nudge Right", "."},
             {"Clip/Auto Colour", "Ctrl+Alt+B"},
         }},
        {"DaVinci Resolve-style",
         {
             {"Tools/Select", "A"},
             {"Tools/Razor", "B"},
             {"Tools/Ripple", "T"},
             {"Tools/Roll", ""},
             {"Tools/Slip", ""},
             {"Tools/Slide", ""},
             {"Tools/Hand", ""},
             {"Clip/Add Edit", "Ctrl+B"},
             {"Clip/Insert from Source", "F9"},
             {"Clip/Overwrite from Source", "F10"},
             {"Clip/Replace with Source Clip", "F11"},
             {"Clip/Fit to Fill", "Shift+F11"},
             {"Clip/Add Frame Hold", "Shift+R"},
             {"Clip/Reverse Match Frame", ""},
             {"Sequence/Snapping", "N"},
             {"Sequence/Select Clips After Playhead", "Alt+Y"},
             {"Sequence/Select Clips After Playhead on Target Track", "Y"},
             {"Sequence/Ripple Trim Previous Edit to Playhead", "Ctrl+Shift+["},
             {"Sequence/Ripple Trim Next Edit to Playhead", "Ctrl+Shift+]"},
             {"Sequence/Zoom In", "Ctrl+="},
             {"Sequence/Zoom Out", "Ctrl+-"},
             {"Sequence/Zoom to Fit", "Shift+Z"},
         }},
        {"Avid Media Composer-style",
         {
             {"Tools/Select", ""},
             {"Tools/Razor", ""},
             {"Tools/Ripple", ""},
             {"Tools/Roll", ""},
             {"Tools/Slip", ""},
             {"Tools/Slide", ""},
             {"Tools/Hand", ""},
             {"Clip/Insert from Source", "V"},
             {"Clip/Overwrite from Source", "B"},
             {"Sequence/Lift", "Z"},
             {"Sequence/Extract", "X"},
             {"Sequence/Mark In", "E"},
             {"Sequence/Extend Edit", ""},
             {"Sequence/Mark Out", "R"},
             {"Sequence/Mark Clip", "T"},
             {"Sequence/Clear In and Out", "G"},
             {"Sequence/Go to In", "Q"},
             {"Sequence/Go to Out", "W"},
             {"Clip/Add Edit", "H"},
             {"Sequence/Ripple Trim Previous Edit to Playhead", ""},
             {"Sequence/Ripple Trim Next Edit to Playhead", ""},
             {"Sequence/Select Clips After Playhead", ""},
             {"Sequence/Select Clips After Playhead on Target Track", ""},
             {"Sequence/Snapping", ""},
             {"Clip/Match Frame", ""},
             {"Sequence/Add Marker", "F5"},
         }},
    };
    return table;
}

// A preset by its name, or by the name it had before ("Montage (Premiere Pro)", "Final Cut Pro"...), which saved
// settings and scripts may still hold; null if there is none.
const Preset* findPreset(const QString& name) {
    static const std::pair<const char*, const char*> renamed[] = {{"Montage (Premiere Pro)", "Montage"},
                                                                   {"Final Cut Pro", "Final Cut Pro-style"},
                                                                   {"DaVinci Resolve", "DaVinci Resolve-style"},
                                                                   {"Avid Media Composer", "Avid Media Composer-style"}};
    QString now = name;
    for (const auto& [was, is] : renamed)
        if (name == QLatin1String(was)) now = QLatin1String(is);
    for (const Preset& p : presetTable())
        if (now == QLatin1String(p.name)) return &p;
    return nullptr;
}

}  // namespace

QStringList formerIds(const QString& id) {
    QStringList out;
    for (const auto& [was, is] : kRenamedIds)
        if (id == QLatin1String(is)) out << QString::fromLatin1(was);
    return out;
}

void setKey(QAction* a, const QKeySequence& k) { setKeys(a, k.isEmpty() ? QList<QKeySequence>{} : QList<QKeySequence>{k}); }

void registerAction(QAction* action, const QString& menu, const QString& text) {
    action->setProperty(kId, clean(menu) + '/' + clean(text));
    action->setProperty(kShown, clean(action->text()));  // (as it is made: Undo's says later what it undoes)
    for (const QObject* o : action->associatedObjects())
        if (const auto* in = qobject_cast<const QMenu*>(o); in && in->property("sourceTitle").toString() == menu)
            action->setProperty(kShownMenu, clean(in->title()));
}

QString idOf(const QAction* action) { return action ? action->property(kId).toString() : QString(); }

QString shownName(const QAction* action) {
    const QString shown = action ? action->property(kShown).toString() : QString();
    return shown.isEmpty() ? idOf(action).section('/', 1) : shown;
}

QString shownMenu(const QAction* action) {
    const QString shown = action ? action->property(kShownMenu).toString() : QString();
    return shown.isEmpty() ? idOf(action).section('/', 0, 0) : shown;
}

QKeySequence defaultKey(const QAction* action) {
    const auto keys = defaultKeys(action);
    return keys.isEmpty() ? QKeySequence() : keys.front();
}

QList<QAction*> actions(const QWidget* window) {
    QList<QAction*> out;
    for (QAction* a : window->actions())
        if (!idOf(a).isEmpty()) out.push_back(a);
    return out;
}

QAction* find(const QWidget* window, const QString& id) {
    const QString now = currentId(id);
    for (QAction* a : actions(window))
        if (idOf(a) == now) return a;
    return nullptr;
}

void load(QWidget* window) {
    QSettings s = appSettings();
    for (QAction* a : actions(window)) {
        // Montage's own keys, as the menus left them.
        if (!a->property(kDefault).isValid()) {
            a->setProperty(kDefault, keysText(a->shortcuts()));
        }
        QVariant v = s.value(kGroup + idOf(a));
        // (a key saved under the id the command had before it was renamed: moved to the id it has now, once)
        for (const auto& [was, is] : kRenamedIds)
            if (idOf(a) == QLatin1String(is) && s.contains(kGroup + QString::fromLatin1(was))) {
                if (!v.isValid()) {
                    v = s.value(kGroup + QString::fromLatin1(was));
                    s.setValue(kGroup + idOf(a), v);
                }
                s.remove(kGroup + QString::fromLatin1(was));
            }
        if (!v.isValid()) continue;
        const QString text = v.toString();
        setKeys(a, text == QStringLiteral("none") ? QList<QKeySequence>{} : keysFrom(text));
    }
}

QString windowContext() { return QCoreApplication::translate("montage::keymap", "Window"); }

bool KeyUse::window() const { return context == windowContext(); }

namespace {

// The keys panels keep for themselves while they have the keyboard (their keyPressEvent and event filters).
struct PanelKey {
    const char* panel;
    QKeySequence key;
    const char* does;
};
const std::vector<PanelKey>& panelKeyTable() {
    static const std::vector<PanelKey> table = {
        {QT_TRANSLATE_NOOP("montage::keymap", "Keyframes panel"), QKeySequence(Qt::Key_Delete), QT_TRANSLATE_NOOP("montage::keymap", "Delete the selected keys")},
        {QT_TRANSLATE_NOOP("montage::keymap", "Keyframes panel"), QKeySequence(Qt::Key_Backspace), QT_TRANSLATE_NOOP("montage::keymap", "Delete the selected keys")},
        {QT_TRANSLATE_NOOP("montage::keymap", "Keyframes panel"), QKeySequence(Qt::Key_Left), QT_TRANSLATE_NOOP("montage::keymap", "Move the selected keys a frame earlier")},
        {QT_TRANSLATE_NOOP("montage::keymap", "Keyframes panel"), QKeySequence(Qt::Key_Right), QT_TRANSLATE_NOOP("montage::keymap", "Move the selected keys a frame later")},
        {QT_TRANSLATE_NOOP("montage::keymap", "Keyframes panel"), QKeySequence(Qt::SHIFT | Qt::Key_Left), QT_TRANSLATE_NOOP("montage::keymap", "Move the selected keys ten frames earlier")},
        {QT_TRANSLATE_NOOP("montage::keymap", "Keyframes panel"), QKeySequence(Qt::SHIFT | Qt::Key_Right), QT_TRANSLATE_NOOP("montage::keymap", "Move the selected keys ten frames later")},
        {QT_TRANSLATE_NOOP("montage::keymap", "Keyframes panel"), QKeySequence(Qt::ALT | Qt::Key_Left), QT_TRANSLATE_NOOP("montage::keymap", "The key before")},
        {QT_TRANSLATE_NOOP("montage::keymap", "Keyframes panel"), QKeySequence(Qt::ALT | Qt::Key_Right), QT_TRANSLATE_NOOP("montage::keymap", "The key after")},
        {QT_TRANSLATE_NOOP("montage::keymap", "Keyframes panel"), QKeySequence(Qt::Key_Up), QT_TRANSLATE_NOOP("montage::keymap", "The row above")},
        {QT_TRANSLATE_NOOP("montage::keymap", "Keyframes panel"), QKeySequence(Qt::Key_Down), QT_TRANSLATE_NOOP("montage::keymap", "The row below")},
        {QT_TRANSLATE_NOOP("montage::keymap", "Keyframes panel"), QKeySequence(Qt::Key_Insert), QT_TRANSLATE_NOOP("montage::keymap", "Add a key at the playhead")},
        {QT_TRANSLATE_NOOP("montage::keymap", "Keyframes panel"), QKeySequence(Qt::Key_Return), QT_TRANSLATE_NOOP("montage::keymap", "Add a key at the playhead")},
        {QT_TRANSLATE_NOOP("montage::keymap", "Media panel"), QKeySequence(Qt::Key_Up), QT_TRANSLATE_NOOP("montage::keymap", "Move in the bin")},
        {QT_TRANSLATE_NOOP("montage::keymap", "Media panel"), QKeySequence(Qt::Key_Down), QT_TRANSLATE_NOOP("montage::keymap", "Move in the bin")},
        {QT_TRANSLATE_NOOP("montage::keymap", "Media panel"), QKeySequence(Qt::Key_Left), QT_TRANSLATE_NOOP("montage::keymap", "Move in the bin")},
        {QT_TRANSLATE_NOOP("montage::keymap", "Media panel"), QKeySequence(Qt::Key_Right), QT_TRANSLATE_NOOP("montage::keymap", "Move in the bin")},
        {QT_TRANSLATE_NOOP("montage::keymap", "Media panel"), QKeySequence(Qt::Key_Home), QT_TRANSLATE_NOOP("montage::keymap", "The first item")},
        {QT_TRANSLATE_NOOP("montage::keymap", "Media panel"), QKeySequence(Qt::Key_End), QT_TRANSLATE_NOOP("montage::keymap", "The last item")},
        {QT_TRANSLATE_NOOP("montage::keymap", "Media panel"), QKeySequence(Qt::Key_PageUp), QT_TRANSLATE_NOOP("montage::keymap", "A page up")},
        {QT_TRANSLATE_NOOP("montage::keymap", "Media panel"), QKeySequence(Qt::Key_PageDown), QT_TRANSLATE_NOOP("montage::keymap", "A page down")},
        {QT_TRANSLATE_NOOP("montage::keymap", "Media panel"), QKeySequence(Qt::Key_Return), QT_TRANSLATE_NOOP("montage::keymap", "Open in the Source monitor")},
    };
    return table;
}

QString translated(const char* text) { return QCoreApplication::translate("montage::keymap", text); }

// The window's own shortcuts that are not commands (each named by its "keymapName", else its object name).
QList<QShortcut*> windowShortcuts(const QWidget* window) {
    QList<QShortcut*> out;
    for (QShortcut* sc : window->findChildren<QShortcut*>())
        if (sc->context() == Qt::WindowShortcut || sc->context() == Qt::ApplicationShortcut) out.push_back(sc);
    return out;
}

QString shortcutName(const QShortcut* sc) {
    const QString name = sc->property("keymapName").toString();
    return name.isEmpty() ? sc->objectName() : name;
}

}  // namespace

QList<KeyUse> uses(const QWidget* window, const QKeySequence& key, const QAction* except) {
    QList<KeyUse> out;
    if (key.isEmpty()) return out;
    for (QAction* a : actions(window))
        if (a != except && a->shortcuts().contains(key)) out.push_back({windowContext(), shownName(a), a});
    for (QShortcut* sc : windowShortcuts(window))
        if (sc->key() == key) out.push_back({windowContext(), shortcutName(sc), nullptr, sc->property("keymapYields").toBool()});
    for (const PanelKey& k : panelKeyTable())
        if (k.key == key) out.push_back({translated(k.panel), translated(k.does), nullptr});
    return out;
}

QList<KeyUse> fixedKeys(const QWidget* window, QList<QKeySequence>* keys) {
    QList<KeyUse> out;
    for (QShortcut* sc : windowShortcuts(window)) {
        out.push_back({windowContext(), shortcutName(sc), nullptr, sc->property("keymapYields").toBool()});
        keys->push_back(sc->key());
    }
    for (const PanelKey& k : panelKeyTable()) {
        out.push_back({translated(k.panel), translated(k.does), nullptr});
        keys->push_back(k.key);
    }
    return out;
}

QAction* conflict(const QWidget* window, const QKeySequence& key, const QAction* except) {
    if (key.isEmpty()) return nullptr;
    for (QAction* a : actions(window))
        if (a != except && a->shortcuts().contains(key)) return a;
    return nullptr;
}

bool assign(QWidget* window, const QString& id, const QKeySequence& key, bool takeOver) {
    QAction* a = find(window, id);
    if (!a) return false;
    for (const KeyUse& u : uses(window, key, a))
        if (u.conflicts() && !u.action) return false;  // (kept for something fixed)
    if (QAction* other = conflict(window, key, a)) {
        if (!takeOver) return false;
        QList<QKeySequence> rest = other->shortcuts();
        rest.removeAll(key);
        setKeys(other, rest);
        persist(other);
    }
    setKey(a, key);
    persist(a);
    return true;
}

namespace {
// Gives the command, beside the keys it has, those of `keys` that nothing else in the window has.
void addFree(QWidget* window, QAction* a, const QList<QKeySequence>& keys) {
    QList<QKeySequence> all = a->shortcuts();
    for (const QKeySequence& k : keys) {
        const QList<KeyUse> others = uses(window, k, a);
        if (!k.isEmpty() && !all.contains(k) && std::none_of(others.begin(), others.end(), [](const KeyUse& u) { return u.conflicts(); })) all << k;
    }
    if (all == a->shortcuts()) return;
    setKeys(a, all);
    persist(a);
}
}  // namespace

bool restoreDefault(QWidget* window, const QString& id, bool takeOver) {
    QAction* a = find(window, id);
    if (!a || !assign(window, id, defaultKey(a), takeOver)) return false;
    addFree(window, a, defaultKeys(a));
    return true;
}

void resetAll(QWidget* window) {
    appSettings().remove(QStringLiteral("keymap"));
    for (QAction* a : actions(window)) setKeys(a, defaultKeys(a));
}

QStringList presets() {
    QStringList out;
    for (const Preset& p : presetTable()) out << QString::fromLatin1(p.name);
    return out;
}

QJsonObject presetKeys(const QString& preset) {
    QJsonObject out;
    if (const Preset* p = findPreset(preset))
        for (const auto& [id, key] : p->keys) out[QString::fromUtf8(id)] = QString::fromLatin1(key);
    return out;
}

bool applyPreset(QWidget* window, const QString& preset) {
    const Preset* p = findPreset(preset);
    if (!p) return false;
    resetAll(window);
    const QJsonObject keys = presetKeys(preset);
    // Keys first taken away, then given, so a preset can move a key from one command to another.
    for (auto it = keys.begin(); it != keys.end(); ++it)
        if (QAction* a = find(window, it.key())) {
            setKey(a, QKeySequence());
            persist(a);
        }
    for (auto it = keys.begin(); it != keys.end(); ++it)
        if (!it.value().toString().isEmpty())
            assign(window, it.key(), QKeySequence::fromString(it.value().toString(), QKeySequence::PortableText), true);
    appSettings().setValue(QStringLiteral("keymapPreset"), QString::fromLatin1(p->name));
    return true;
}

QJsonObject save(const QWidget* window) {
    QJsonObject keys, more;
    for (QAction* a : actions(window)) {
        keys[idOf(a)] = keyText(a->shortcut());
        if (a->shortcuts().size() > 1) more[idOf(a)] = keysText(a->shortcuts().mid(1));
    }
    return QJsonObject{{"montage-keymap", 1}, {"keys", keys}, {"more", more}};
}

bool restore(QWidget* window, const QJsonObject& json, QString* error) {
    if (json.value("montage-keymap").toInt() != 1 || !json.value("keys").isObject()) {
        if (error) *error = QObject::tr("This is not a Montage keyboard layout");
        return false;
    }
    resetAll(window);
    const QJsonObject keys = json.value("keys").toObject();
    for (auto it = keys.begin(); it != keys.end(); ++it)
        if (QAction* a = find(window, it.key())) {
            setKey(a, QKeySequence());
            persist(a);
        }
    for (auto it = keys.begin(); it != keys.end(); ++it)
        if (!it.value().toString().isEmpty())
            assign(window, it.key(), QKeySequence::fromString(it.value().toString(), QKeySequence::PortableText), true);
    // The other keys of a command that has several (in a file from before they were in it: Montage's own, of a command
    // left on its own key), where nothing else in the layout has them.
    const bool said = json.value("more").isObject();
    const QJsonObject more = json.value("more").toObject();
    for (auto it = keys.begin(); it != keys.end(); ++it) {
        QAction* a = find(window, it.key());
        if (!a || a->shortcut().isEmpty()) continue;
        addFree(window, a, said ? keysFrom(more.value(it.key()).toString()) : a->shortcut() == defaultKey(a) ? defaultKeys(a) : QList<QKeySequence>{});
    }
    return true;
}

// ---------------------------------------------------------------------------
// Dialog

Dialog::Dialog(QWidget* window) : QDialog(window), window_(window) {
    setWindowTitle(tr("Keyboard Shortcuts"));
    auto* lay = new QVBoxLayout(this);
    auto* top = new QHBoxLayout;
    filter_ = new QLineEdit(this);
    filter_->setObjectName(QStringLiteral("keymapFilter"));
    filter_->setPlaceholderText(tr("Search commands or keys"));
    filter_->setClearButtonEnabled(true);
    preset_ = new QComboBox(this);
    preset_->setObjectName(QStringLiteral("keymapPreset"));
    preset_->addItem(tr("Layout…"));
    preset_->addItems(presets());
    preset_->setToolTip(tr("Start from another editor's keys"));
    top->addWidget(filter_, 1);
    top->addWidget(preset_);
    lay->addLayout(top);
    tree_ = new QTreeWidget(this);
    tree_->setObjectName(QStringLiteral("keymapTree"));
    tree_->setColumnCount(4);
    tree_->setHeaderLabels({tr("Command"), tr("Shortcut"), tr("Default"), tr("Also Used")});
    tree_->setAccessibleName(tr("Commands and their shortcuts"));
    tree_->setRootIsDecorated(true);
    tree_->setUniformRowHeights(true);
    tree_->header()->setStretchLastSection(false);
    tree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    lay->addWidget(tree_, 1);
    auto* row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("Shortcut:"), this));
    edit_ = new QKeySequenceEdit(this);
    edit_->setObjectName(QStringLiteral("keymapEdit"));
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    edit_->setMaximumSequenceLength(1);
#endif
    auto* clear = new QPushButton(tr("None"), this);
    clear->setObjectName(QStringLiteral("keymapNone"));
    auto* reset = new QPushButton(tr("Default"), this);
    reset->setObjectName(QStringLiteral("keymapDefault"));
    edit_->setAccessibleName(tr("Shortcut"));
    takeOver_ = new QPushButton(tr("Take It Over"), this);
    takeOver_->setObjectName(QStringLiteral("keymapTakeOver"));
    takeOver_->setToolTip(tr("Give the key to this command, taking it from the command that has it"));
    takeOver_->setEnabled(false);
    row->addWidget(edit_, 1);
    row->addWidget(takeOver_);
    row->addWidget(clear);
    row->addWidget(reset);
    lay->addLayout(row);
    status_ = new QLabel(this);
    status_->setObjectName(QStringLiteral("keymapStatus"));
    status_->setWordWrap(true);
    lay->addWidget(status_);
    auto* bottom = new QHBoxLayout;
    auto* resetAllBtn = new QPushButton(tr("Reset All"), this);
    auto* importBtn = new QPushButton(tr("Import…"), this);
    auto* exportBtn = new QPushButton(tr("Export…"), this);
    bottom->addWidget(resetAllBtn);
    bottom->addWidget(importBtn);
    bottom->addWidget(exportBtn);
    bottom->addStretch();
    auto* close = new QDialogButtonBox(QDialogButtonBox::Close, this);
    bottom->addWidget(close);
    lay->addLayout(bottom);
    resize(640, 680);

    connect(close, &QDialogButtonBox::rejected, this, &QDialog::accept);
    connect(filter_, &QLineEdit::textChanged, this, [this] { rebuild(); });
    connect(tree_, &QTreeWidget::currentItemChanged, this, [this] {
        QAction* a = selected();
        edit_->setEnabled(a);
        edit_->setKeySequence(a ? a->shortcut() : QKeySequence());
        status_->clear();
        takeOver_->setEnabled(false);
        pendingDefault_ = false;
    });
    connect(edit_, &QKeySequenceEdit::keySequenceChanged, this, [this] {
        pendingDefault_ = false;
        showPending();
    });
    connect(edit_, &QKeySequenceEdit::editingFinished, this, [this] {
        if (selected() && edit_->keySequence() != selected()->shortcut()) giveSelected(edit_->keySequence(), false, pendingDefault_);
    });
    connect(takeOver_, &QPushButton::clicked, this, [this] { giveSelected(edit_->keySequence(), true, pendingDefault_); });
    connect(clear, &QPushButton::clicked, this, [this] { setSelectedKey(QKeySequence()); });
    connect(reset, &QPushButton::clicked, this, [this] {
        if (QAction* a = selected()) giveSelected(defaultKey(a), false, true);
    });
    connect(resetAllBtn, &QPushButton::clicked, this, [this] {
        resetAll(window_);
        rebuild();
        status_->setText(tr("Every command has Montage's own key again."));
    });
    connect(preset_, &QComboBox::activated, this, [this](int i) {
        if (i <= 0) return;
        applyPreset(window_, preset_->itemText(i));
        rebuild();
        status_->setText(tr("Keys now follow the %1 layout.").arg(preset_->itemText(i)));
        preset_->setCurrentIndex(0);
    });
    connect(exportBtn, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getSaveFileName(this, tr("Export Keyboard Layout"), QStringLiteral("montage-keys.json"),
                                                          tr("Keyboard layouts (*.json)"));
        if (path.isEmpty()) return;
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly) || f.write(QJsonDocument(save(window_)).toJson()) < 0)
            QMessageBox::warning(this, tr("Export Keyboard Layout"), tr("Could not write %1").arg(path));
    });
    connect(importBtn, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Import Keyboard Layout"), QString(), tr("Keyboard layouts (*.json)"));
        if (path.isEmpty()) return;
        QFile f(path);
        QString err;
        if (!f.open(QIODevice::ReadOnly) || !restore(window_, QJsonDocument::fromJson(f.readAll()).object(), &err)) {
            QMessageBox::warning(this, tr("Import Keyboard Layout"), err.isEmpty() ? tr("Could not read %1").arg(path) : err);
            return;
        }
        rebuild();
    });
    rebuild();
}

void Dialog::rebuild() {
    const QString want = filter_->text().trimmed();
    const QString current = idOf(selected());
    tree_->clear();
    QMap<QString, QTreeWidgetItem*> menus;
    QTreeWidgetItem* pick = nullptr;
    for (QAction* a : keymap::actions(window_)) {
        const QString id = idOf(a);
        const QString menu = id.section('/', 0, 0), name = shownName(a), title = shownMenu(a);
        const QString keys = a->shortcut().toString(QKeySequence::NativeText);
        if (!want.isEmpty() && !id.contains(want, Qt::CaseInsensitive) && !(title + '/' + name).contains(want, Qt::CaseInsensitive) &&
            !keys.contains(want, Qt::CaseInsensitive))
            continue;
        QTreeWidgetItem*& parent = menus[menu];
        if (!parent) {
            parent = new QTreeWidgetItem(tree_, {title});
            parent->setFirstColumnSpanned(true);
            parent->setFlags(Qt::ItemIsEnabled);
        }
        auto* item = new QTreeWidgetItem(parent, {name});
        item->setData(0, Qt::UserRole, id);
        updateRow(item);
        if (id == current) pick = item;
    }
    // The keys kept for something fixed: the window's, and each panel's own while it has the keyboard (not editable).
    QList<QKeySequence> keys;
    const QList<KeyUse> fixed = fixedKeys(window_, &keys);
    QMap<QString, QTreeWidgetItem*> contexts;
    for (int i = 0; i < fixed.size(); ++i) {
        const QString text = keys[i].toString(QKeySequence::NativeText);
        if (!want.isEmpty() && !fixed[i].name.contains(want, Qt::CaseInsensitive) && !text.contains(want, Qt::CaseInsensitive)) continue;
        QTreeWidgetItem*& parent = contexts[fixed[i].context];
        if (!parent) {
            parent = new QTreeWidgetItem(tree_, {tr("%1 (fixed keys)").arg(fixed[i].context)});
            parent->setFirstColumnSpanned(true);
            parent->setFlags(Qt::ItemIsEnabled);
        }
        auto* item = new QTreeWidgetItem(parent, {fixed[i].name, text, text});
        item->setFlags(Qt::ItemIsEnabled);
    }
    tree_->expandAll();
    tree_->resizeColumnToContents(1);
    tree_->resizeColumnToContents(2);
    if (pick) tree_->setCurrentItem(pick);
}

void Dialog::updateRow(QTreeWidgetItem* item) {
    QAction* a = keymap::find(window_, item->data(0, Qt::UserRole).toString());
    if (!a) return;
    item->setText(1, a->shortcut().toString(QKeySequence::NativeText));
    item->setText(2, defaultKey(a).toString(QKeySequence::NativeText));
    QFont f = item->font(1);
    f.setBold(a->shortcuts() != defaultKeys(a));
    item->setFont(1, f);
    // Where else its keys work: a panel's own key shadows the command there; another use in the window conflicts.
    QStringList also;
    bool conflicts = false;
    for (const QKeySequence& k : a->shortcuts())
        for (const KeyUse& u : uses(window_, k, a)) {
            conflicts = conflicts || u.conflicts();
            also << (u.conflicts() ? tr("Conflicts with %1").arg(u.name) : QStringLiteral("%1: %2").arg(u.context, u.name));
        }
    item->setText(3, also.join(QStringLiteral("; ")));
    item->setForeground(3, conflicts ? QBrush(QColor(220, 60, 60)) : QBrush());
}

void Dialog::showPending() {
    QAction* a = selected();
    const QKeySequence key = edit_->keySequence();
    takeOver_->setEnabled(false);
    if (!a || key.isEmpty() || a->shortcuts().contains(key)) {
        status_->clear();
        return;
    }
    const QString text = key.toString(QKeySequence::NativeText);
    QStringList lines;
    for (const KeyUse& u : uses(window_, key, a)) {
        if (u.conflicts() && u.action) {
            lines << tr("%1 is already the shortcut for “%2”: choose another key, or Take It Over.").arg(text, u.name);
            takeOver_->setEnabled(true);
        } else if (u.conflicts()) {
            lines << tr("%1 is kept for %2: choose another key.").arg(text, u.name);
        } else if (u.window()) {
            lines << tr("%1 is used for %2 until a command is given it.").arg(text, u.name);
        } else {
            lines << tr("In the %1, %2 does something of its own (%3): there it will not run this command.").arg(u.context, text, u.name);
        }
    }
    // (a fixed key can never be taken over)
    for (const KeyUse& u : uses(window_, key, a))
        if (u.conflicts() && !u.action) takeOver_->setEnabled(false);
    status_->setText(lines.join('\n'));
}

QString Dialog::status() const { return status_->text(); }

QAction* Dialog::selected() const {
    const QTreeWidgetItem* item = tree_->currentItem();
    return item ? keymap::find(window_, item->data(0, Qt::UserRole).toString()) : nullptr;
}

void Dialog::setFilter(const QString& text) { filter_->setText(text); }

bool Dialog::select(const QString& id) {
    for (int i = 0; i < tree_->topLevelItemCount(); ++i)
        for (int j = 0; j < tree_->topLevelItem(i)->childCount(); ++j) {
            QTreeWidgetItem* item = tree_->topLevelItem(i)->child(j);
            if (item->data(0, Qt::UserRole).toString() == id) {
                tree_->setCurrentItem(item);
                return true;
            }
        }
    return false;
}

QString Dialog::pendingConflict() const {
    QAction* other = conflict(window_, edit_->keySequence(), selected());
    return other ? idOf(other) : QString();
}

bool Dialog::setSelectedKey(const QKeySequence& key, bool takeOver) { return giveSelected(key, takeOver, false); }

bool Dialog::giveSelected(const QKeySequence& key, bool takeOver, bool toDefault) {
    QAction* a = selected();
    if (!a) return false;
    // A conflict in the window is refused (and said, the key left in the field for Take It Over); a panel's own key is
    // only noted.
    for (const KeyUse& u : uses(window_, key, a))
        if (u.conflicts() && (!u.action || !takeOver)) {
            if (edit_->keySequence() != key) {
                const QSignalBlocker quiet(edit_);
                edit_->setKeySequence(key);
            }
            pendingDefault_ = toDefault;
            showPending();
            return false;
        }
    QAction* other = conflict(window_, key, a);
    QString said;
    if (other && other->shortcuts().size() < 2) said = tr("“%1” no longer has a shortcut.").arg(shownName(other));
    if (!(toDefault ? restoreDefault(window_, idOf(a), true) : assign(window_, idOf(a), key, true))) return false;
    edit_->setKeySequence(a->shortcut());
    const QString id = idOf(a);
    rebuild();
    select(id);
    takeOver_->setEnabled(false);
    status_->setText(said);
    return true;
}

}  // namespace montage::keymap
