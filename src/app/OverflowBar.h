// Montage — a row of controls that keeps to one line however narrow its panel is docked: those there is no room for
// go, the least needed first, into a panel the "»" button at its end opens, where they work as they do in the row.
#pragma once

#include <QWidget>
#include <vector>

class FlowLayout;
class QFrame;
class QToolButton;

namespace montage {

class OverflowBar : public QWidget {
    Q_OBJECT
public:
    explicit OverflowBar(QWidget* parent = nullptr);

    // How soon a control gives up its place: 0 never, 1 last, higher sooner. Controls of the same number go together.
    void add(QWidget* w, int givesWay = 0);
    void addSpace(int px);
    void addStretch();
    void setGap(int px);

    bool overflowing() const;                // some control is in the "»" panel now
    bool isAside(const QWidget* w) const;    // this one is
    QToolButton* moreButton() const { return more_; }
    void openMore();

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    bool event(QEvent* e) override;
    bool eventFilter(QObject* watched, QEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;

private:
    struct Item {
        QWidget* widget = nullptr;  // (null: space, or a stretch)
        int givesWay = 0;
        int space = 0;
        bool stretch = false;
        bool aside = false;
    };
    static bool takesRoom(const QWidget* w);
    static QSize sizeOf(const QWidget* w);
    int widthKeeping(int level, bool withMore) const;  // the row's width with the controls that give way at `level` or later
    bool anyAside(int level) const;
    int highest() const;
    void arrange();
    void setAside(Item& i, bool aside);

    std::vector<Item> items_;
    QToolButton* more_;
    QFrame* panel_;
    FlowLayout* panelRows_;
    int gap_ = 1;
    bool arranging_ = false;
};

}  // namespace montage
