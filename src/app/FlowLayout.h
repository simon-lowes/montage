// Montage — a layout that lines widgets up left to right and wraps them onto further rows when the room runs out
// (Qt's flow layout example), so a panel full of buttons can still be docked narrow.
#pragma once

#include <QLayout>
#include <QStyle>
#include <QList>

class FlowLayout : public QLayout {
public:
    explicit FlowLayout(QWidget* parent = nullptr, int spacing = -1);
    ~FlowLayout() override;

    void addItem(QLayoutItem* item) override;
    void addPair(QWidget* label, QWidget* field);  // kept on the same row
    // Each row's widgets share its whole width, wider than they need by their stretch, and the rows the height (a
    // panel of large parts beside each other, which go under each other when it is docked narrow).
    // `wants`: the width it is given, where there is that much, before the rest is shared.
    void addFilling(QWidget* w, int stretch, int wants = 0);
    int count() const override { return int(items_.size()); }
    QLayoutItem* itemAt(int index) const override { return items_.value(index); }
    QLayoutItem* takeAt(int index) override;
    Qt::Orientations expandingDirections() const override { return {}; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override { return arrange(QRect(0, 0, width, 0), true); }
    QSize minimumSize() const override;
    QSize sizeHint() const override;
    void setGeometry(const QRect& rect) override;

private:
    int arrange(const QRect& rect, bool measureOnly) const;
    int fill(const QRect& area, bool measureOnly) const;
    int gap(QStyle::PixelMetric metric) const;

    QList<QLayoutItem*> items_;
    QList<int> stretch_, wants_;  // of those added with addFilling (all or none)
    int spacing_;
};
