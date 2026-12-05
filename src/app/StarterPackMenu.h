// Montage — the starter pack (core/StarterPack.h) in the app: a menu of its music, sounds and titles. Picking a piece
// of music or a sound copies it out of the pack into the user's data folder (checked against its SHA-256) and adds it
// to the project's media, once (picked again, the item already there is given); picking a title gives its style for
// the shell to place.
#pragma once

#include <QMenu>
#include <QPointer>
#include <QString>
#include <vector>

#include "core/Model.h"
#include "core/StarterPack.h"

namespace montage {

class EditorState;

// Where the pack's media are copied to: "<app data>/Starter pack".
QString starterMediaFolder();
// The media item for the pack's file, copied out and imported when the project has none for it yet (0 with why when
// it cannot be: the file is damaged or the folder cannot be written).
Id addStarterMedia(EditorState* state, const starter::MediaFile& f, QString* error = nullptr);

// "Starter pack": Music › each piece, Sounds › each sound, Titles › each title style.
class StarterPackMenu : public QMenu {
    Q_OBJECT
public:
    StarterPackMenu(EditorState* state, QWidget* parent = nullptr);

signals:
    // A piece of music or a sound was picked and is in the project's media (to be put on the music row, say).
    void mediaAdded(montage::Id media, bool music);
    // A title style was picked (starter::titleEffect makes its Title).
    void titleChosen(const montage::starter::TitleStyle& style);

private:
    QPointer<EditorState> state_;
};

}  // namespace montage
