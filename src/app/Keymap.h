// Montage — keyboard shortcuts: every menu command can be given any key,
// with conflicts caught, changes kept between sessions, layouts saved to and
// loaded from files, and presets that follow other editors (Premiere Pro,
// Final Cut Pro, DaVinci Resolve, Avid Media Composer).
//
// Commands are known by a stable id, "<menu>/<command>" (as the menus show
// them, without mnemonics or ellipses), set when the menus are built; only
// the keys that differ from Montage's own are stored.
#pragma once

#include <QDialog>
#include <QJsonObject>
#include <QKeySequence>
#include <QList>
#include <QString>
#include <QStringList>

class QAction;
class QComboBox;
class QKeySequenceEdit;
class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;
class QWidget;

namespace montage::keymap {

// Gives an action its id and remembers its own key (call as it is created). The menu and the command by their names as
// written in the source, not as translated, so shortcuts, presets and control surfaces find a command in any language.
void registerAction(QAction* action, const QString& menu, const QString& text);
QString idOf(const QAction* action);
// The command and its menu as the interface shows them, in its language.
QString shownName(const QAction* action);
QString shownMenu(const QAction* action);
QKeySequence defaultKey(const QAction* action);
// The window's commands, in menu order.
QList<QAction*> actions(const QWidget* window);
QAction* find(const QWidget* window, const QString& id);
// The ids a command had before its menu text changed (saved keys and control surface mappings may hold them).
QStringList formerIds(const QString& id);

// Where a key works: the window (its commands, and the keys it keeps for itself, such as 1 to 9 cutting to a multicam
// angle), or a panel while it has the keyboard (keys of its own that win there over the window's commands, as Delete
// removes keyframes in the Keyframes panel). Two uses of a key in one context conflict, and the shortcut editor refuses
// them; a panel's own key only means the command it shadows does not work from that panel, which the editor shows.
struct KeyUse {
    QString context;            // "Window", or the panel's name ("Keyframes panel")
    QString name;               // the command, or what the key does there
    QAction* action = nullptr;  // a command whose key can be changed (null: a key kept for something fixed)
    bool yields = false;        // a fixed key that steps aside for a command given it (the multicam banks)
    bool window() const;        // in the window's own context
    bool conflicts() const { return window() && !yields; }  // with a command given the same key
};
QString windowContext();
// Every use of `key` other than command `except`.
QList<KeyUse> uses(const QWidget* window, const QKeySequence& key, const QAction* except = nullptr);
// The keys the window keeps for itself (its fixed shortcuts) and those panels keep while they have the keyboard.
QList<KeyUse> fixedKeys(const QWidget* window, QList<QKeySequence>* keys);

// Applies the saved keys (at startup).
void load(QWidget* window);
// The command already using `key`, other than `except`; null if none.
QAction* conflict(const QWidget* window, const QKeySequence& key, const QAction* except = nullptr);
// Gives command `id` the key (empty: none) and saves it. A command already
// using that key loses it when `takeOver`, else nothing changes and false. A key the window keeps for something fixed
// is never given (false).
bool assign(QWidget* window, const QString& id, const QKeySequence& key, bool takeOver);
// Gives command `id` Montage's own keys again: the first as assign() does, and with it each other one (some commands
// have two) that nothing else in the window has.
bool restoreDefault(QWidget* window, const QString& id, bool takeOver);
void resetAll(QWidget* window);

// Presets: Montage's own keys, then layouts in the style of other editors on top of them.
QStringList presets();
// The keys a preset changes from Montage's own (id -> key, "" for none). A preset's old name ("Montage (Premiere Pro)",
// "Final Cut Pro"...) finds it too, here and in applyPreset().
QJsonObject presetKeys(const QString& preset);
bool applyPreset(QWidget* window, const QString& preset);

// The whole layout as JSON ({"montage-keymap": 1, "keys": {id: key}, "more": {id: its other keys}}), and back.
QJsonObject save(const QWidget* window);
bool restore(QWidget* window, const QJsonObject& json, QString* error = nullptr);

// Edit › Keyboard Shortcuts: search, set, reset, presets, import and export.
class Dialog : public QDialog {
    Q_OBJECT
public:
    explicit Dialog(QWidget* window);

    void setFilter(const QString& text);
    // Selects command `id` for editing; false if it is not shown.
    bool select(const QString& id);
    // What the key field would do: the command it would take the key from, or "".
    QString pendingConflict() const;
    // Sets the selected command's key as the key field does: refused (false, the conflict said) when another command
    // or a fixed key of the window has it, unless `takeOver` (Take It Over: the other command loses it; never a fixed
    // key's).
    bool setSelectedKey(const QKeySequence& key, bool takeOver = false);
    // What the dialog says of the key being set, or of what was just done.
    QString status() const;

private:
    // As setSelectedKey; `toDefault`: the key is the command's own, and its other own keys come back with it.
    bool giveSelected(const QKeySequence& key, bool takeOver, bool toDefault);
    void rebuild();
    void showPending();  // what the key in the field would conflict with, said as it is typed
    void updateRow(QTreeWidgetItem* item);
    QAction* selected() const;

    QWidget* window_;
    QLineEdit* filter_;
    QComboBox* preset_;
    QTreeWidget* tree_;
    QKeySequenceEdit* edit_;
    QLabel* status_;
    QPushButton* takeOver_;
    bool pendingDefault_ = false;  // the key refused in the field is the command's own (Default)
};

}  // namespace montage::keymap
