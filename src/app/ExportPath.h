// Montage — where something of the open project is to be written: the one way the window, its panels and its dialogs ask
// for the file or folder of an export. A project from a newer Montage is open here without what this version does not
// know of it, and whatever is made of it lacks that too: the person is told so and asked before the file dialog
// (EditorState::askBeforeExport, once for a project). test_core's exportsAskWhereToWriteInOneWay finds a file dialog in
// src/app that goes round this. An export that asks for no file calls mayExport itself.
#pragma once

#include <QFileDialog>
#include <QString>

#include "EditorState.h"

namespace montage {

inline bool mayExport(const EditorState* state) { return !state || !state->askBeforeExport || state->askBeforeExport(); }

inline QString exportFileName(const EditorState* state, QWidget* parent, const QString& title, const QString& start, const QString& filter,
                              QString* selected = nullptr) {
    return mayExport(state) ? QFileDialog::getSaveFileName(parent, title, start, filter, selected) : QString();
}

inline QString exportFolder(const EditorState* state, QWidget* parent, const QString& title, const QString& start = {}) {
    return mayExport(state) ? QFileDialog::getExistingDirectory(parent, title, start) : QString();
}

}  // namespace montage
