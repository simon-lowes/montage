// Montage — File › Multiviewer: up to 16 live inputs watched side by side, each any feed File › Capture records (SMPTE
// ST 2110 streams from their SDP files, SRT, RIST or UDP streams, an Open Media Transport source, a camera or capture
// card). Each tile shows its picture with its label, its tally (red while it records, green while it is on the Source
// monitor), its sound's meters and its timecode. The inputs chosen are recorded while Record is on, each into the
// capture folder and the Captures bin as File › Capture records them (growing there as they record), from the
// reception it is watched by (its feed is not opened again to record it, nor when its recording ends); a tile
// double-clicked is watched on the Source monitor, where In and Out are marked live and the range cut in. An input
// whose feed stops is waited for again. A tile clicked is the focused one: while the HDR viewer is on (Playback › HDR
// Viewer), the focused tile's picture, when its feed is BT.2100 PQ or HLG, is shown on an HDR surface of its own as
// the light it asks for (as the monitors show HDR), its label, tally and meters drawn over it at SDR white.
#pragma once

#include <QImage>
#include <QJsonObject>
#include <QWidget>
#include <functional>
#include <memory>
#include <vector>

#include "core/Model.h"
#include "render/HdrView.h"

class QCheckBox;
class QComboBox;
class QGridLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QTimer;

namespace montage {

class EditorState;
class HdrSurface;
class LiveFeed;
class MultiviewTile;

class Multiviewer : public QWidget {
    Q_OBJECT
public:
    static constexpr int kMaxInputs = 16;
    struct Input {
        QString label;    // "" its address
        QString kind;     // as File › Capture's feeds: "" a URL, "st2110" (SDP files apart by ';', or SDP text), "omt", a device kind
        QString url;
        QString options;  // "name=value" apart by spaces (FFmpeg's input options; for st2110 interface= and interface2=)
        bool record = false;  // chosen: recorded while Record is on
    };
    // An input as it is now.
    struct Tile {
        Input input;
        bool running = false;    // its pictures coming
        bool recording = false;  // being recorded
        bool onSource = false;   // on the Source monitor
        QString timecode;        // the picture shown's
        int64_t pictures = 0;    // seen since it was (re)opened
        int width = 0, height = 0;
        std::vector<float> peaks;
        QString path;            // being or last recorded
        int64_t repeated = 0;    // pictures the recording holds again for frames that did not come
        int opened = 0;          // times its feed was opened (recording an input being watched does not open it again)
        bool focused = false;    // the focused tile
        Id media = 0;            // its media item, once imported
        int finishing = 0;       // its recordings ended while the feed is received, still being finished
        QString error;           // why it is not showing
    };

    explicit Multiviewer(EditorState* state, QWidget* parent = nullptr);
    ~Multiviewer() override;

    // An input added and watched at once (recorded too when chosen while Record is on). False with why at 16 inputs, or
    // with options that are not name=value.
    bool addInput(const Input& in, QString* error = nullptr);
    bool removeInput(int i);
    void clear();
    int inputCount() const { return int(inputs_.size()); }
    Tile tile(int i) const;
    std::shared_ptr<LiveFeed> feed(int i) const;
    MultiviewTile* tileWidget(int i) const;
    // Recording: the chosen inputs, each to "<label> 001.mov" (the next number free) in the folder, in the codec,
    // imported into the Captures bin a second in. Choosing an input or not while Record is on starts or ends its
    // recording (the feed opened again for it).
    void setChosen(int i, bool record);
    bool startRecording(QString* error = nullptr);
    void stopRecording();
    bool isRecording() const { return recording_; }
    void setFolder(const QString& dir);
    QString folder() const;
    void setCodec(const QString& id);
    // The input shown on the Source monitor (-1: none): its tally green.
    void setOnSource(int i);
    int onSource() const { return onSource_; }
    // What the Source monitor shows now (one of these inputs' feeds, or another): the tallies follow.
    void sourceShowing(const std::shared_ptr<LiveFeed>& feed);
    // The focused tile (-1: none; a tile clicked is focused), and the HDR viewer, which shows the focused tile's
    // PQ or HLG picture as HDR where the build and display can (as the monitors' setHdrViewer).
    void setFocused(int i);
    int focused() const { return focused_; }
    void setHdrViewer(bool on);
    bool hdrViewer() const { return hdrViewer_; }
    QString statusText() const;

    // montage_capture's "multiview".
    QString runTool(const QJsonObject& args, QJsonObject& structured, bool& isError);

signals:
    // An input to watch on the Source monitor (on), or no longer (off: its feed, if it is the one shown).
    void showOnSource(std::shared_ptr<montage::LiveFeed> feed, montage::Id media, const QString& label, bool recording, bool on);
    void changed();

private:
    struct Slot;
    bool startSlot(Slot& s, bool record, QString* error = nullptr);
    void importSlot(Slot& s);
    void slotFinished(quint64 id, int generation, bool ok, const QString& message);
    Slot* find(quint64 id) const;
    int indexOf(const Slot* s) const;
    void tick();
    void relayout();
    void announce(Slot& s);  // the Source monitor told what it shows of `s` now
    QString nextPath(const QString& label) const;
    bool addInteractive();
    void say(const QString& text);  // in the status line for a few seconds
    void showFocusedHdr();          // the focused tile's HDR picture made ready (off this thread, one at a time)

    EditorState* state_;
    std::vector<std::unique_ptr<Slot>> inputs_;
    quint64 nextId_ = 1;
    bool recording_ = false;
    int onSource_ = -1;
    QGridLayout* grid_;
    QWidget* wall_;
    QPushButton* record_;
    QLineEdit* folder_;
    QComboBox* codec_;
    QLabel* status_;
    QTimer* timer_;
    int ticks_ = 0;
    qint64 messageUntil_ = 0;
    int focused_ = -1;
    bool hdrViewer_ = false;
    bool hdrConverting_ = false;
    std::shared_ptr<LiveFeed> hdrFeed_;  // (the feed the focused tile's HDR picture is of)
    int64_t hdrShown_ = 0;               // (its picture number, LiveFeed::Full::pictures)
};

// One input's tile: its picture, label, tally, meters and timecode (drawn from Multiviewer::Tile).
class MultiviewTile : public QWidget {
public:
    explicit MultiviewTile(QWidget* parent = nullptr);
    void show(const Multiviewer::Tile& t, const QImage& picture);
    const Multiviewer::Tile& state() const { return tile_; }
    QCheckBox* chooser() const { return choose_; }
    QColor tally() const;  // red recording, green on the Source monitor, else none (invalid)
    std::function<void()> onOpen;           // double-clicked
    std::function<void()> onFocus;          // clicked
    std::function<void(QPoint)> onMenu;     // right-clicked, at
    QSize sizeHint() const override { return {320, 200}; }
    // Where its picture is drawn (its shape kept, within the tile above the label's bar).
    QRectF pictureRect() const;

    // Its HDR picture (null: none), shown on an HDR surface of its own over the tile while `on` (the HDR viewer on and
    // the tile focused), the build has the HDR viewer and the display shows HDR; the tile's own drawing over it.
    void setHdr(montage::HdrPicturePtr picture, bool on);
    montage::HdrPicturePtr hdrPicture() const { return hdr_; }
    bool hdrShowing() const;
    QString hdrStatus() const { return hdrStatus_; }  // why HDR is not showing, when asked for
    double hdrSdrWhiteNits() const;                   // as ViewerWidget's: the system's, else 203
    HdrSurface* hdrSurface() const;
    // The tile's drawing without its picture (that area transparent), as the HDR surface draws it over the picture.
    QImage overlayImage();

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void contextMenuEvent(QContextMenuEvent*) override;

private:
    void paintTile(QPainter& p, bool withPicture);
    void updateHdr();
    void dropHdrSurface();

    Multiviewer::Tile tile_;
    QImage picture_;
    QCheckBox* choose_;
    montage::HdrPicturePtr hdr_;
    bool hdrWanted_ = false;
    QString hdrStatus_;
    HdrSurface* surface_ = nullptr;  // (owned by its container)
    QWidget* container_ = nullptr;
    QImage lastOverlay_;
};

}  // namespace montage
