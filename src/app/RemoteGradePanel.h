// Montage — Playback › Video Output › Remote Grading…: a client's Montage, or a second colourist's, follows this one
// live (render/RemoteGrade.h). Hosting, every change to the project, the Program's playhead and play state, the
// viewer's exposure check and wipe, and the scope shown go to the client, whose notes come back as markers and whose
// pointers show on the Program monitor for a few seconds. Following, this Montage takes the colourist's project in
// place of its own (keeping its own copies of the media), plays as the colourist plays, and shows the viewer as the
// colourist has it; where it lacks a clip's media it shows the colourist's Remote Review stream there instead.
#pragma once

#include <QDialog>
#include <QElapsedTimer>
#include <QImage>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <functional>
#include <future>
#include <memory>
#include <vector>

#include "core/Model.h"
#include "render/RemoteGrade.h"
#include "render/RemoteReview.h"

class QLabel;
class QPainter;
class QLineEdit;
class QPushButton;
class QCheckBox;
class QTabWidget;
class QTimer;

namespace montage {

class EditorState;
class PlaybackController;

// What the controller asks of the window: its viewer's state, and putting a colourist's view on it.
struct RemoteGradeHooks {
    std::function<QJsonObject()> viewer;                 // {"exposure": n, "wipe": bool, "split": 0..1, "scope": n}
    std::function<QImage()> compare;                     // the wipe's reference picture (null: none)
    std::function<void(const QJsonObject&, const QImage&)> applyViewer;
    std::function<void(Id, const std::vector<output::RemoteMarker>&)> notes;
};

class RemoteGradeController : public QObject {
    Q_OBJECT
public:
    RemoteGradeController(EditorState* state, PlaybackController* program, RemoteGradeHooks hooks, QObject* parent = nullptr);
    ~RemoteGradeController() override;

    enum class Mode { Off, Hosting, Following };
    Mode mode() const { return mode_; }
    bool host(const remote::GradeSettings& settings, QString* error = nullptr);
    // Follows the colourist at `settings.address`; `stream`: their Remote Review stream, shown where media is missing
    // ("" none).
    bool join(const remote::GradeSettings& settings, const QString& stream = QString(), QString* error = nullptr);
    // Following: what the colourist sent last is still taken first (and merged with the client's own edits), unless not
    // `take`.
    void stop(bool take = true);
    remote::GradeSettings settings() const { return settings_; }
    QString stream() const { return stream_; }
    QString status() const;
    // Following: a note at the playhead (or at `frame`, where it was begun: the colourist may have moved on since), and
    // a pointer at a place on the picture (0..1 across it).
    void sendNote(const QString& text, int64_t frame = -1);
    // Following: the frame the playhead is on now.
    int64_t playhead() const;
    QString timecode(int64_t frame) const;
    void point(double x, double y);
    // Hosting: the client's pointers of the last few seconds, and how faded each is (1 new, 0 gone).
    struct ShownPointer {
        remote::Pointer pointer;
        double fade = 1;
    };
    std::vector<ShownPointer> pointers() const;
    // Following: whether the frame shown comes from the colourist's stream (its media missing here), and that picture.
    bool showingStream() const { return showingStream_; }
    QImage streamPicture() const { return streamPicture_; }
    // Following: the client's own edits kept in the colourist's project (counted as changes), where the colourist changed
    // the same thing (the client's shown), and those that could not be kept (what they changed was removed), each named
    // by the items it is in.
    int ownChanges() const { return ownEdits_ ? merged_.kept : 0; }
    QStringList ownOverriding() const;
    QStringList ownDropped() const;
    // Following: the client's own edits let go, the colourist's project taken as it is.
    void takeColouristsProject();
    // (Testing: called where the colourist's project is read and merged, before it is.)
    static std::function<void()> mergingForTest;
    // The viewer state the hooks give, as sent (for testing).
    static QJsonObject viewerJson(const QString& text);
    // The Program monitor: following, Alt+click on it points there; drawn over it, the client's pointers (hosting) or
    // the colourist's stream where media is missing (following).
    void watchViewer(QWidget* viewer, std::function<QRectF()> pictureRect);
    void paintOverlay(QPainter& p, const QRectF& picture) const;

    static remote::GradeSettings loadSettings(bool hosting);
    static void saveSettings(const remote::GradeSettings& s, bool hosting, const QString& stream = QString());
    static QString loadStream();

    // The agent link's montage_remote_grade (app/LiveLink.h): status, host, join, note or stop.
    static QByteArray toolJson();
    QString runTool(const QJsonObject& args, QJsonObject& structured, bool& isError);

signals:
    void modeChanged();
    void pointersChanged();  // (the Program monitor draws them)

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void tick();
    void hostTick();
    void followTick();
    // The colourist's next project, read and merged with the client's own edits on another thread than the window's (a
    // long project's takes a while), and then taken here.
    struct Arrived;
    static std::shared_ptr<Arrived> read(remote::GradeClient& client, const Project& local, remote::FootageSeen& seen, const std::string& base,
                                         const std::shared_ptr<const Project>& mine);
    // The project here when it holds edits of the client's own to merge with the colourist's next (null: none).
    std::shared_ptr<const Project> ownEdits() const;
    void takeArrived(Arrived& a);
    void dropArriving();

    EditorState* state_;
    QPointer<PlaybackController> program_;
    RemoteGradeHooks hooks_;
    Mode mode_ = Mode::Off;
    remote::GradeSettings settings_;
    QString stream_;
    remote::GradeHost host_;
    remote::GradeClient client_;
    std::unique_ptr<output::ReviewReceiver> receiver_;
    QTimer* timer_;
    QPointer<QWidget> viewer_;
    std::function<QRectF()> pictureRect_;
    bool projectDirty_ = false;  // (following: edited since the project being merged was looked at)
    std::future<std::shared_ptr<Arrived>> arriving_;
    // Hosting: the wipe's picture as sent.
    qint64 compareKey_ = -1;
    std::string compareBytes_;
    struct Seen {
        remote::Pointer pointer;
        QElapsedTimer since;
    };
    std::vector<Seen> pointers_;
    // Following.
    Project local_;  // the project as it was here, for its media
    remote::FootageSeen seen_;  // an older colourist's footage as it is read there (one read() at a time uses it)
    std::string base_;  // the colourist's project as last taken (JSON), the base the client's own edits are made on
    bool ownEdits_ = false;  // the client has edited the project since following began (or last took the colourist's)
    remote::MergedEdits merged_;  // the last merge (its json not kept)
    std::vector<std::string> dropped_;  // the client's edits that could not be kept since then
    uint64_t revision_ = 0;
    std::string viewerShown_, compareShown_;
    int drift_ = 0;
    QString followError_;
    QString followNewer_;  // the colourist's Montage is newer than this one: what is not shown here ("" it is not)
    bool showingStream_ = false;
    QImage streamPicture_;
    int64_t streamSerial_ = 0;
};

class RemoteGradePanel : public QDialog {
    Q_OBJECT
public:
    RemoteGradePanel(RemoteGradeController* controller, QWidget* parent = nullptr);

private:
    void refresh();
    RemoteGradeController* controller_;
    QTabWidget* tabs_;
    QLineEdit* hostAddress_;
    QLineEdit* hostPassphrase_;
    QLineEdit* joinAddress_;
    QLineEdit* joinPassphrase_;
    QLineEdit* name_;
    QLineEdit* stream_;
    QLineEdit* note_;
    QLabel* noteAt_;          // the frame the note being written is on
    int64_t noteFrame_ = -1;  // (pinned when it was begun; -1 none begun)
    QPushButton* send_;
    QLabel* own_;            // the client's own edits kept
    QPushButton* theirs_;    // takes the colourist's project as it is
    QLabel* status_;
    QPushButton* start_;
    QTimer* timer_;
};

}  // namespace montage
