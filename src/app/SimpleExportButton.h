// Montage — Simple mode's one-button export (render/SimpleExport.h): an Export button whose menu offers Phone
// (vertical), Widescreen and Square. Choosing one asks where to save the file (the folder used last is offered again,
// kept apart from the Export dialog's), then reframes the cut when the shape asks for it and renders it, behind a
// progress dialog that can cancel. The project is not changed, and Full mode's Export dialog and its remembered
// export and preset are left as they were.
#pragma once

#include <QString>
#include <QToolButton>
#include <functional>

#include "render/SimpleExport.h"

namespace montage {

class EditorState;

class SimpleExportButton : public QToolButton {
    Q_OBJECT
public:
    explicit SimpleExportButton(EditorState* state, QWidget* parent = nullptr);

    // Asks where to save the active cut in that shape, then exports it there. False when there is nothing to export,
    // the question is cancelled, or the export fails (the reason shown).
    bool exportShape(ExportShape shape);
    // Exports the active cut in that shape to `path`, behind the progress dialog, without asking. False with the reason
    // shown (and in `error`) when it fails or is cancelled.
    bool exportTo(ExportShape shape, const QString& path, QString* error = nullptr);

    // The folder the save question opens in: the one used last, else the user's videos folder.
    static QString lastFolder();

    // Asked before exportShape asks where to save: false, and nothing is exported (unset: goes on).
    std::function<bool()> before;

signals:
    // A file was written.
    void exported(const QString& path);

private:
    EditorState* state_;
};

}  // namespace montage
