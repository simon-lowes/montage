// Montage — File › Tethered Capture: a stills camera on USB taking shots straight into the project (media/Tether.h,
// through gphoto2 run as a separate program). Each shot, taken here or with the camera's own shutter button, is
// imported into a bin ("Tethered" unless named) as it lands, in order, with what its Exif says (camera, lens, ISO,
// shutter, aperture, focal length, when taken), one undo step each. The camera's live picture is shown where it gives
// one. A camera unplugged mid-session is reported and the session ends; the shots so far stay. The dialog stays open
// beside the editor.
#pragma once

#include <QDialog>
#include <QImage>
#include <QJsonObject>
#include <memory>

#include "core/Model.h"
#include "media/Tether.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;

namespace montage {

class EditorState;

class TetherDialog : public QDialog {
    Q_OBJECT
public:
    TetherDialog(EditorState* state, QWidget* parent = nullptr);
    ~TetherDialog() override;

    void setProgram(const QString& program);  // the gphoto2 to run
    void setFolder(const QString& dir);       // where the shots are saved
    void setBin(const QString& bin);          // the bin they land in
    // The cameras gphoto2 finds, into the list; false (and why, as status) if none. gphoto2 looks (for up to half a
    // minute) off the window's thread, which goes on meanwhile; Detect is unavailable until it is done.
    bool detect();
    bool start();                             // false, and why as status, when it cannot
    void stop();
    void capture();
    void setLiveView(bool on);
    bool running() const { return session_ && session_->running(); }
    int shots() const { return shots_; }
    QString statusText() const;
    QImage liveFrame() const;
    const std::vector<Id>& imported() const { return imported_; }  // the media made, in order

    // The agent link's tool (montage_tethered_capture).
    static QByteArray toolJson();
    QString runTool(const QJsonObject& args, QJsonObject& structured, bool& isError);

signals:
    void shotImported(montage::Id id);
    void sessionEnded(const QString& error);  // "" stopped here
    void liveFrameShown();

private:
    void land(const TetherShot& shot);
    void ended(const QString& error);
    void refresh();

    EditorState* state_;
    std::unique_ptr<TetherSession> session_;
    QLineEdit *program_, *folder_, *bin_;
    QComboBox* camera_;
    QCheckBox* live_;
    QPushButton *start_, *capture_, *detect_;
    QLabel *picture_, *status_, *count_;
    QString binName_;
    bool overLink_ = false;  // a start asked for over the agent link
    QString linkFolder_;     // the folder it named (for that session only: not shown here, nor kept for the next)
    bool detecting_ = false;
    int shots_ = 0;
    std::vector<Id> imported_;
};

}  // namespace montage
