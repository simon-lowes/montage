// Montage — the start window: shown the first time Montage starts (and at every start when the editor asks), and from
// Help › Start Window. It offers the projects opened lately, a new project from a template (core/ProjectTemplates.h),
// the sample project Montage makes itself (render/SampleProject.h), another project from disk, or an empty one.
// Above those it holds a place, empty for now, for a question about how the editor wants to start; choosing anything
// does what the window's own commands do.
#pragma once

#include <QDialog>
#include <QString>

#include "core/ProjectTemplates.h"

class QCheckBox;
class QListWidget;
class QPushButton;

namespace montage {

class StartWindow : public QDialog {
    Q_OBJECT
public:
    explicit StartWindow(QWidget* parent = nullptr);

    // Whether it is shown as Montage starts: the first time, then only if the editor keeps it on.
    static bool showAtStart();
    // Remembers that it has been seen (and whether to show it at every start).
    static void setSeen(bool everyStart);

    QListWidget* recentList() const { return recent_; }
    QListWidget* templateList() const { return templates_; }
    // The place held for the question of how to start (an empty, hidden widget until something fills it).
    QWidget* startChoice() const { return startChoice_; }

signals:
    void openRecent(const QString& path);
    void newFromTemplate(const montage::templates::Template& t);
    void openSample();
    void openOther();
    void newEmpty();

private:
    std::vector<templates::Template> all_;
    QListWidget* recent_ = nullptr;
    QListWidget* templates_ = nullptr;
    QWidget* startChoice_ = nullptr;
    QCheckBox* everyStart_ = nullptr;
};

}  // namespace montage
