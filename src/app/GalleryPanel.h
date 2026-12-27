// Montage — the Gallery panel: stills of the Program monitor with their clips' grades, in albums
// (render/Gallery.h). Grab Still takes one at the playhead; Wipe compares the picture with a still in the Program
// monitor; Split Screen shows the selected stills at once, each in its part of the frame; Apply Grade puts a still's
// grade on the selected clips (one undo step). Shared albums, listed by every project, sit after the project's own.
#pragma once

#include <QImage>
#include <QWidget>

#include "core/Model.h"

class QComboBox;
class QListWidget;
class QPushButton;

namespace montage {

class EditorState;
struct GalleryStill;

class GalleryPanel : public QWidget {
    Q_OBJECT
public:
    explicit GalleryPanel(EditorState* state, QWidget* parent = nullptr);

    // The album shown's folder (the project's gallery, or the shared albums' folder) and the project's own.
    QString folder() const;
    QString projectFolder() const;
    QString album() const;
    bool albumShared() const;
    void setAlbum(const QString& name, bool shared = false);
    // Reads the album again (another window or MCP may have changed it).
    void refresh();
    // The edits; false (with a message) when they cannot be made.
    bool grab();
    bool applyToSelection();
    bool wipe(bool on);
    bool removeSelected();
    bool addAlbum(const QString& name, bool shared = false);
    // The selected stills (2 to 16) at once in the Program monitor, each whole in its cell; off, the monitor as it was.
    bool splitScreen(bool on);
    bool splitting() const { return splitting_; }
    // A copy of the still picked in another album (shared or the project's).
    bool copySelected(const QString& album, bool shared);
    // The stills selected, in the order listed.
    QStringList selectedStills() const;
    void selectStills(const QStringList& ids);
    // The still picked (its id), or "".
    QString selectedStill() const;
    void selectStill(const QString& id);
    // Turns Wipe off without asking the viewer (another comparison took its place).
    void wipeEnded();

signals:
    void compareRequested(const QImage& still, const QString& label);
    void compareCleared();
    // Where the Program monitor's divider should go (1: the comparison over the whole picture).
    void dividerRequested(double at);

protected:
    void showEvent(QShowEvent* e) override;

private:
    // Puts the pictures still to be read on the stills listed.
    void showPictures();
    bool still(const QString& id, GalleryStill& out) const;

    EditorState* state_;
    QComboBox* albums_;
    QListWidget* list_;
    QPushButton* wipe_;
    QPushButton* split_;
    bool splitting_ = false;
    QString wiping_;  // the still being wiped against
    QString shownFolder_;
    uint64_t shownProject_ = 0;  // EditorState::projectGeneration when it was shown
};

}  // namespace montage
