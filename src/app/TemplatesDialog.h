// Montage — choosing a project or sequence template (core/ProjectTemplates.h): Montage's own and the user's, each
// with what it holds, the user's own deletable.
#pragma once

#include <QDialog>
#include <optional>
#include <vector>

#include "core/ProjectTemplates.h"

class QLabel;
class QListWidget;
class QPushButton;

namespace montage {

class TemplatesDialog : public QDialog {
    Q_OBJECT
public:
    // For a new sequence (the template's sequence added) or a new project.
    explicit TemplatesDialog(bool forSequence, QWidget* parent = nullptr);

    // The template picked, or none when the dialog was cancelled.
    static std::optional<templates::Template> choose(QWidget* parent, bool forSequence);

    // The templates listed (Montage's, then the user's), and the one picked (null for none).
    const std::vector<templates::Template>& listed() const { return all_; }
    const templates::Template* picked() const;
    void pick(int row);
    // Lists them again from the templates folder.
    void reload();
    // The picked one deleted (a user's own), after asking; false when it was not.
    bool deletePicked(bool ask = true);

    // A template's name and description as shown (Montage's own translated).
    static QString shownName(const templates::Template& t);
    static QString shownDescription(const templates::Template& t);

private:
    void showPicked();

    std::vector<templates::Template> all_;
    QListWidget* list_ = nullptr;
    QLabel* about_ = nullptr;
    QPushButton* create_ = nullptr;
    QPushButton* delete_ = nullptr;
};

}  // namespace montage
