// Montage — the Sequence Index: every clip and marker in the
// sequence as rows of a table, with its colour label, track, timing, source and
// effects. Type to filter (any column matches, so a colour's name finds its markers); click a header to sort; double-click a
// row to select the clip and move the playhead to it; edit a name in place.
#pragma once

#include <QStringList>
#include <QWidget>
#include <array>
#include <map>
#include <tuple>
#include <vector>

#include "core/Model.h"

class QLineEdit;
class QTableWidget;
class QTableWidgetItem;
class QLabel;
class QTimer;

namespace montage {

class EditorState;

class SequenceIndexPanel : public QWidget {
    Q_OBJECT
public:
    explicit SequenceIndexPanel(EditorState* state, QWidget* parent = nullptr);

    void setFilter(const QString& text);
    int rowCount() const;                // rows shown (after the filter)
    QString cell(int row, int column) const;
    void activate(int row);              // as a double-click
    bool rename(int row, const QString& name);  // a clip or marker, as one undo step

    enum Column { Name, Kind, Color, Role, Track, Start, End, Duration, SourceIn, Media, Effects, Columns };

    // Roles: a box per audio role, unticked = the role is muted (one undo step each).
    QStringList roles() const;
    bool roleHeard(const QString& role) const;
    bool setRoleHeard(const QString& role, bool heard);

private:
    struct Row {
        bool marker = false;
        Id clip = 0;
        int markerIndex = -1;
        FrameTime start = 0;
        int color = 0;  // the clip's or marker's colour label, shown as a swatch
        QString role;   // an audio clip's role
    };
    void rebuildRoles();
    // The project changed: the table is made again, at once if it is being looked at, else when it is next shown or
    // asked (a feature's index is ten thousand rows: not made again on each edit while nobody sees it), and while shown
    // once the edits pause (a drag's every move is a change).
    void rebuild();
    void build();
    QTableWidgetItem* makeItem(const Row& row, const QStringList& cells, int column, size_t index) const;
public:
    size_t rowsHeld() const { return rows_.size(); }  // (with those of rows taken out: for tests)

private:
    void filterRow(int row);
    void countShown();
    void ensureBuilt() const;
    void showEvent(QShowEvent* e) override;
    void applyFilter();
    void activateShown(int row);
    bool renameShown(int row, const QString& name);

    EditorState* state_;
    QLineEdit* filter_ = nullptr;
    QTableWidget* table_ = nullptr;
    QLabel* count_ = nullptr;
    QWidget* rolesBar_ = nullptr;
    std::vector<Row> rows_;  // by the table's item data, not position (sorting moves rows)
    // Beside each row: its cells' text and items (none once the row is taken out), and each row by what it shows (a
    // clip, a clip's marker, a sequence marker), for changing the table in place.
    using Key = std::tuple<bool, Id, int>;
    std::vector<QStringList> cells_;
    std::vector<std::array<QTableWidgetItem*, Columns>> items_;
    std::map<Key, size_t> keys_;
    std::vector<size_t> free_;  // places in those of rows taken out, for the next put in
    Id builtFor_ = 0;
    bool building_ = false;
    bool stale_ = false;
    QTimer* soon_ = nullptr;
};

}  // namespace montage
