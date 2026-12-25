// Montage — export dialog: at the top what most exports need (what the export is for, as a few plain choices, the file,
// its length and how large it is likely to be), beneath it every other setting in groups that open; then a background
// render with progress, the time left, the size so far and cancel.
#pragma once

#include <QDialog>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QString>
#include <atomic>
#include <utility>
#include <vector>

#include "core/Model.h"
#include "render/CodingRegions.h"
#include "render/ExportEstimate.h"
#include "render/Exporter.h"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QRadioButton;
class QSpinBox;
class QTimer;

namespace montage {

class Disclosure;
class EditorState;
class RenderQueue;

class ExportDialog : public QDialog {
    Q_OBJECT
public:
    explicit ExportDialog(EditorState* state, QWidget* parent = nullptr);
    ~ExportDialog() override;

    bool isExporting() const { return exporting_; }
    // Shows Add to Queue, which hands the export to this queue instead.
    void setQueue(RenderQueue* queue);

public slots:
    // Closing (Close button, Esc, window close) mid-export cancels the render
    // and waits for the worker to stop before the dialog goes away.
    void reject() override;

private:
    struct Result {
        bool ok = false;
        bool keptUnsigned = false;  // failed signing; the export is kept
        QString error;
        QString encoder;  // the video encoder that ran (hardware presets resolve at export time)
        QString hrd;      // the buffer model's check when the export does not keep it (render/HrdCheck.h)
    };

    // One of the plain choices at the top: the preset it stands for (none: any other), and the colour space with it for an
    // HDR sequence (none: the sequence's).
    struct Choice {
        QString key;
        QString preset;
        QString colour;
        QRadioButton* button = nullptr;
    };

    const ExportPreset* currentPreset() const;
    bool prepare(ExportSettings& s, FrameTime& in, FrameTime& out);
    ExportSettings shown(FrameTime in, FrameTime out) const;
    void remember(const ExportSettings& s);
    std::vector<CodingRegion> markedRegions() const;
    void makeChoices(QFormLayout* top);
    void applyChoice(const Choice& c);
    void choose(size_t index);
    void showChoice();
    void groupToggled();
    void saySize();
    void sayGroups(const ExportSettings& s);
    void addToQueue();
    void presetChanged();
    void browse();
    void widthChanged(int w);
    void heightChanged(int h);
    void updateControls();
    void editAs11Metadata();  // the AS-11 metadata, "Name=value" a line
    void updateSummary();
    bool rangeIsInOut() const;
    bool rangeFrames(FrameTime& in, FrameTime& out) const;  // false if empty
    QString defaultOutputPath(const QString& extension) const;

    void startExport();
    void requestCancel();
    void stopAndWait();
    void showProgress();
    void exportFinished();
    void setExporting(bool on);
    void removePartialFile();

    EditorState* state_ = nullptr;

    QWidget* form_ = nullptr;
    std::vector<Choice> choices_;  // the last: any other preset
    bool otherAsked_ = false;      // it was pressed, and the preset not changed since
    std::vector<std::pair<QString, Disclosure*>> groups_;
    QLabel* length_ = nullptr;
    QLabel* fileSize_ = nullptr;
    QTimer* sayTimer_ = nullptr;
    QString roomIn_;         // the folder the room was asked of
    qint64 roomLeft_ = -1;   // and what it has free (-1: not known)
    QComboBox* preset_ = nullptr;
    QLabel* presetDescription_ = nullptr;
    QLineEdit* path_ = nullptr;
    QPushButton* browse_ = nullptr;
    QComboBox* range_ = nullptr;
    QCheckBox* matchSize_ = nullptr;
    QSpinBox* width_ = nullptr;
    QSpinBox* height_ = nullptr;
    QSpinBox* quality_ = nullptr;
    QCheckBox* filmGrain_ = nullptr;  // AV1: each shot's grain carried as film grain parameters (render/Av1GrainExport.h)
    QComboBox* filmGrainProfile_ = nullptr;  // which grain: each shot's measured, or a profile saved by name
    // Regions Coded Finer (render/CodingRegions.h; H.264, HEVC and VP9): faces, the clips' masks, a box, at a strength.
    QCheckBox* regions_ = nullptr;
    QCheckBox* regionFaces_ = nullptr;
    QCheckBox* regionMasks_ = nullptr;
    QCheckBox* regionBox_ = nullptr;
    QDoubleSpinBox* regionBoxEdges_[4] = {};  // left, top, width, height: percent of the frame
    QSpinBox* regionStrength_ = nullptr;      // percent
    // A stated HRD (H.264, H.265): none, a constant or a variable rate, with the buffer's rate and size (render/HrdCheck.h).
    QComboBox* hrd_ = nullptr;
    QSpinBox* hrdRate_ = nullptr;    // kbit/s
    QSpinBox* hrdBuffer_ = nullptr;  // kbit; 0: a second at the rate
    QComboBox* captions_ = nullptr;
    QCheckBox* chapters_ = nullptr;
    QComboBox* streams_ = nullptr;      // more audio streams after the mix: none, per role, per track
    QCheckBox* allCaptions_ = nullptr;  // every caption track as its own subtitle stream
    QCheckBox* cea608_ = nullptr;       // the caption track as CEA-608 inside H.264/HEVC
    QCheckBox* hdr10Plus_ = nullptr;    // HDR10+ dynamic metadata (PQ)
    QCheckBox* adaptiveHdr_ = nullptr;  // adaptive HDR metadata (PQ and HLG)
    QComboBox* exrCompression_ = nullptr;  // OpenEXR frames' compression
    QComboBox* pngCompression_ = nullptr;  // PNG frames: how hard the compressor works (always lossless)
    QComboBox* pngBits_ = nullptr;         // and 8 or 16 bits a channel
    QComboBox* jxlQuality_ = nullptr;      // JPEG XL frames: lossless or a distance
    QComboBox* jpegXsRate_ = nullptr;      // JPEG XS: bits a pixel (0: the preset's; -1: lossless)
    QComboBox* jxlDepth_ = nullptr;        // and their depth (the preset's, 8 or 16-bit, half or float)
    QCheckBox* jxlPremultiplied_ = nullptr;  // and alpha written premultiplied
    QCheckBox* smart_ = nullptr;
    QCheckBox* exact_ = nullptr;  // (Y′CbCr by the formula)
    QLineEdit* startTc_ = nullptr;   // the file's starting timecode (MXF, MOV)
    // Broadcast MXF by the book (render/BroadcastMxf.h): the delivery, its AS-11 metadata, captions as ancillary
    // data, interlaced coding.
    QComboBox* mxfDelivery_ = nullptr;
    QPushButton* as11Metadata_ = nullptr;
    QCheckBox* ancCaptions_ = nullptr;
    QCheckBox* ancTeletext_ = nullptr;
    QSpinBox* teletextPage_ = nullptr;
    QCheckBox* interlaced_ = nullptr;
    QCheckBox* segmentedFields_ = nullptr;  // (interlaced: both fields the halves of one picture)
    QCheckBox* bottomFieldFirst_ = nullptr;  // (interlaced or pulldown into fields: the bottom field first)
    QComboBox* proResBits_ = nullptr;       // (ProRes 4444 and 4444 XQ: 12 or 10 bits a sample)
    QComboBox* rate_ = nullptr;      // the frame rate delivered (render/RateConversion.h)
    QCheckBox* ratePitch_ = nullptr;
    QString as11Text_;  // "Name=value" lines
    bool initialisedMxf_ = false;
    QComboBox* color_ = nullptr;
    QComboBox* toneMapping_ = nullptr;
    QComboBox* stereo_ = nullptr;  // a stereoscopic sequence: how its eyes are delivered
    QDoubleSpinBox* spatialBaseline_ = nullptr;  // spatial video: the cameras' baseline (mm)
    QDoubleSpinBox* spatialFov_ = nullptr;       // and horizontal field of view (degrees)
    QComboBox* loudness_ = nullptr;
    QComboBox* loudnessReport_ = nullptr;
    QCheckBox* described_ = nullptr;  // an audio description stream after the mix
    QComboBox* audioOut_ = nullptr;  // a surround sequence: all its channels, or folded to stereo
    QComboBox* stems_ = nullptr;     // also write stems: none, per track, per bus
    int stemsMode_ = 0;
    // Burn-ins for review copies.
    QCheckBox* burnTimecode_ = nullptr;
    QCheckBox* burnClipName_ = nullptr;
    QCheckBox* burnFootage_ = nullptr;
    QCheckBox* burnKeyNumber_ = nullptr;
    QCheckBox* burnInkNumber_ = nullptr;
    QCheckBox* burnFrameLines_ = nullptr;
    QLineEdit* burnText_ = nullptr;
    QComboBox* burnCorner_ = nullptr;
    QLineEdit* watermark_ = nullptr;
    QComboBox* watermarkCorner_ = nullptr;
    // Content Credentials: signed with the editor's certificate (Settings "credentials/certificate" and "/key").
    QCheckBox* credentials_ = nullptr;
    QPushButton* credentialIdentity_ = nullptr;
    QCheckBox* aiTraining_ = nullptr;
    QCheckBox* redactCredentials_ = nullptr;
    void chooseSigningIdentity();
    void showSigningIdentity();
    QPushButton* queueButton_ = nullptr;
    RenderQueue* queue_ = nullptr;
    QLabel* summary_ = nullptr;
    QProgressBar* progress_ = nullptr;
    QLabel* eta_ = nullptr;
    QPushButton* exportButton_ = nullptr;
    QPushButton* closeButton_ = nullptr;

    bool updatingSize_ = false;
    QString confirmedPath_;  // chosen in the file dialog, so overwriting is already confirmed

    // Export job. The worker publishes progress through the atomics and posts
    // at most one queued update at a time.
    QFutureWatcher<Result> watcher_;
    std::atomic<bool> cancel_{false};
    std::atomic<double> progressFraction_{0.0};
    std::atomic<FrameTime> progressFrame_{0};
    std::atomic<bool> progressQueued_{false};
    bool exporting_ = false;
    QElapsedTimer elapsed_;
    ExportTimeLeft timeLeft_;
    ExportSize size_;                      // as estimated when it started
    std::atomic<int64_t> writtenBytes_{0};  // and what was written of it so far, with the seconds in it
    std::atomic<double> writtenSeconds_{0.0};
    double stemsShare_ = 1;  // how much of the bar the file itself takes (the stems the rest)
    qint64 stemsFrom_ = 0;   // when they began
    QString exportPath_;
    FrameTime exportIn_ = 0;
    FrameTime exportFrames_ = 0;
    bool fileExisted_ = false;
    qint64 fileModified_ = 0;
};

}  // namespace montage
