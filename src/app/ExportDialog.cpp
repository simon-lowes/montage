// Montage — export dialog.
#include "ExportDialog.h"
#include "DialogFit.h"
#include "Disclosure.h"
#include "FittedScroll.h"
#include "FlowLayout.h"
#include "Language.h"
#include "Settings.h"
#include "WorkThreads.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointF>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QSettings>
#include <QStorageInfo>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <cmath>
#include <exception>
#include <set>

#include "EditorState.h"
#include "ExportPath.h"
#include "render/Av1GrainExport.h"
#include "render/CodingRegions.h"
#include "RenderQueue.h"
#include "core/AudioDescription.h"
#include "core/Surround.h"
#include "media/ContentCredentials.h"
#include "media/Exr.h"
#include "media/Av2.h"
#include "media/Jxl.h"
#include "media/JpegXs.h"
#include "SequenceSettingsDialog.h"
#include "Theme.h"
#include "core/History.h"
#include "render/BroadcastMxf.h"
#include "render/ColorSpace.h"
#include "render/SpatialVideo.h"
#include "render/Stereo.h"

namespace montage {

namespace {

constexpr const char* kSharePreset = "H.264 - YouTube / Vimeo";

const QString kSettingsDir = QStringLiteral("export/lastDirectory");
const QString kSettingsPreset = QStringLiteral("export/preset");
const QString kSettingsOpen = QStringLiteral("export/openGroups");  // the groups left open
const QString kSettingsChoice = QStringLiteral("export/choice");    // the plain choice the last export was made by

bool hasVideo(const ExportSettings& s) { return !s.videoCodec.empty() && s.videoCodec != "none"; }
bool hasAudio(const ExportSettings& s) { return !s.audioCodec.empty() && s.audioCodec != "none"; }

// Whether an export's video can state an HRD: x264's and x265's (not AVC-Intra, whose class fixes its rate),
// MPEG-2's VBV (which it always states: the row sets it), and libaom's AV1 decoder model.
bool statesHrd(const ExportSettings& s) {
    return ((s.videoCodec == "libx264" || s.videoCodec == "libx265") && s.profile != "avci100") || s.videoCodec == "mpeg2video" ||
           s.videoCodec == "libaom-av1";
}

bool usesCrf(const std::string& codec) {
    return codec == "libx264" || codec == "libx265" || codec == "libvpx-vp9" || codec == "libsvtav1" || codec == "liboapv" || codec == "av2" ||
           codec == "libvvenc";
}
// VP9, SVT-AV1, AV2 (AVM's quantiser, scaled), APV and VVC (whose numbers are their QPs) use a 0-63 quantiser scale,
// x264 / x265 0-51.
int maxCrf(const std::string& codec) {
    return (codec == "libvpx-vp9" || codec == "libsvtav1" || codec == "liboapv" || codec == "av2" || codec == "libvvenc") ? 63 : 51;
}

QString videoCodecName(const ExportSettings& s) {
    const std::string& c = s.videoCodec;
    const bool tenBit = s.pixFmt.find("10") != std::string::npos;
    if (c == "libx264") return QStringLiteral("H.264");
    if (c == "libx265") return tenBit ? QStringLiteral("H.265 10-bit") : QStringLiteral("H.265");
    if (c == "prores_ks") {
        if (s.profile == "hq") return QStringLiteral("ProRes 422 HQ");
        if (s.profile == "lt") return QStringLiteral("ProRes 422 LT");
        if (s.profile == "proxy") return QStringLiteral("ProRes 422 Proxy");
        if (s.profile == "4444xq") return QStringLiteral("ProRes 4444 XQ");
        if (s.profile.rfind("4444", 0) == 0) return QStringLiteral("ProRes 4444");
        return QStringLiteral("ProRes 422");
    }
    if (c == "dnxhd") {
        if (s.profile.rfind("dnxhr_", 0) == 0) return QStringLiteral("DNxHR ") + QString::fromStdString(s.profile.substr(6)).toUpper();
        return QStringLiteral("DNxHD");
    }
    if (c == "libvpx-vp9") return QStringLiteral("VP9");
    if (c == "libsvtav1") return QStringLiteral("AV1");
    if (c == "libvvenc") return QStringLiteral("VVC 10-bit");
    if (c == "av2") return s.pixFmt.find("10") != std::string::npos ? QStringLiteral("AV2 10-bit") : QStringLiteral("AV2");
    if (c == "mjpeg") return QStringLiteral("Motion JPEG");
    if (c == "jpegxs") return QStringLiteral("JPEG XS");
    if (c == "cfhd") return s.alpha ? QStringLiteral("CineForm RGBA") : QStringLiteral("CineForm");
    if (c == "ffv1") return QStringLiteral("FFV1 (lossless)");
    if (c == "v210") return QStringLiteral("Uncompressed 10-bit");
    if (c == "liboapv") return s.alpha ? QStringLiteral("APV 4:4:4:4 12-bit") : s.profile == "4444" ? QStringLiteral("APV 4:4:4 12-bit")
                               : s.pixFmt.find("12") != std::string::npos ? QStringLiteral("APV 4:2:2 12-bit")
                                                                         : QStringLiteral("APV 4:2:2 10-bit");
    return QString::fromStdString(c);
}

QString audioCodecName(const ExportSettings& s) {
    const std::string& c = s.audioCodec;
    const QString kbps = QString::number(s.audioBitrate / 1000);
    if (c == "aac") return QStringLiteral("AAC %1 kb/s").arg(kbps);
    if (c == "libopus") return QStringLiteral("Opus %1 kb/s").arg(kbps);
    if (c == "ac3") return QStringLiteral("AC-3");
    if (c == "eac3") return QStringLiteral("E-AC-3");
    if (c == "pcm_s16le") return QStringLiteral("PCM 16-bit");
    if (c == "pcm_s24le") return QStringLiteral("PCM 24-bit");
    if (c == "flac") return QStringLiteral("FLAC (lossless)");
    return QString::fromStdString(c);
}

QString fpsLabel(Rational fps) {
    QString s = QString::number(fps.toDouble(), 'f', 3);
    while (s.endsWith('0')) s.chop(1);
    if (s.endsWith('.')) s.chop(1);
    return s;
}

// "m:ss" or "h:mm:ss".
QString clockString(qint64 ms) {
    const qint64 total = std::max<qint64>(0, (ms + 500) / 1000);
    const qint64 h = total / 3600, m = (total / 60) % 60, s = total % 60;
    if (h > 0) return QStringLiteral("%1:%2:%3").arg(h).arg(m, 2, 10, QChar('0')).arg(s, 2, 10, QChar('0'));
    return QStringLiteral("%1:%2").arg(m).arg(s, 2, 10, QChar('0'));
}

QString withExtension(const QString& path, const QString& ext) {
    const int slash = std::max(path.lastIndexOf('/'), path.lastIndexOf('\\'));
    const int dot = path.lastIndexOf('.');
    const QString base = dot > slash + 1 ? path.left(dot) : path;
    return ext.isEmpty() ? base : base + '.' + ext;
}

QString safeFileName(QString name) {
    static const QRegularExpression invalid(QStringLiteral(R"([\\/:*?"<>|\x00-\x1f])"));
    name.replace(invalid, QStringLiteral("_"));
    return name.trimmed();
}

// "3.2 GB", "410 MB": a size to as many figures as are known of it.
QString sizeWords(double bytes, int figures) {
    if (bytes <= 0) bytes = 0;
    else {
        const double step = std::pow(10.0, std::floor(std::log10(bytes)) + 1 - figures);
        if (step > 1) bytes = std::round(bytes / step) * step;
    }
    double first = bytes;
    while (first >= 1000) first /= 1000;
    return QLocale().formattedDataSize(qint64(bytes), first < 10 && bytes >= 1000 ? 1 : 0, QLocale::DataSizeSIFormat);
}

int roundEven(double v) { return std::clamp(int(std::lround(v / 2.0)) * 2, 16, 8192); }

}  // namespace

ExportDialog::ExportDialog(EditorState* state, QWidget* parent) : QDialog(parent), state_(state) {
    setWindowTitle(tr("Export"));
    const Sequence* seq = state_ ? state_->sequence() : nullptr;
    QPalette dim = palette();
    dim.setColor(QPalette::WindowText, theme::kTextDim);

    form_ = new QWidget(this);

    preset_ = new QComboBox(form_);
    preset_->setObjectName(QStringLiteral("exportPreset"));
    for (const ExportPreset& p : exportPresets()) preset_->addItem(language::engine(p.name), QString::fromStdString(p.name));
    presetDescription_ = new QLabel(form_);
    presetDescription_->setPalette(dim);

    path_ = new QLineEdit(form_);
    path_->setObjectName(QStringLiteral("exportPath"));
    path_->setMinimumWidth(340);
    path_->setClearButtonEnabled(true);
    browse_ = new QPushButton(tr("Browse..."), form_);
    auto* pathRow = new QHBoxLayout;
    pathRow->setContentsMargins(0, 0, 0, 0);
    pathRow->addWidget(path_, 1);
    pathRow->addWidget(browse_);

    range_ = new QComboBox(form_);
    range_->addItem(tr("Entire Sequence"));
    range_->addItem(tr("In to Out"));
    const bool hasMarks = seq && (seq->inPoint >= 0 || seq->outPoint >= 0);
    range_->setEnabled(hasMarks);
    range_->setCurrentIndex(hasMarks ? 1 : 0);
    if (!hasMarks) range_->setToolTip(tr("Set In and Out points in the timeline to export part of the sequence"));

    const int seqW = seq ? seq->width : 1920;
    const int seqH = seq ? seq->height : 1080;
    matchSize_ = new QCheckBox(tr("Match sequence resolution (%1 × %2)").arg(seqW).arg(seqH), form_);
    matchSize_->setChecked(true);
    width_ = new EvenSpinBox(form_);
    height_ = new EvenSpinBox(form_);
    width_->setValue(roundEven(seqW));
    height_->setValue(roundEven(seqH));
    auto* sizeRow = new QHBoxLayout;
    sizeRow->setContentsMargins(0, 0, 0, 0);
    sizeRow->addWidget(width_);
    sizeRow->addWidget(new QLabel(QStringLiteral("×"), form_));
    sizeRow->addWidget(height_);
    sizeRow->addStretch(1);

    quality_ = new QSpinBox(form_);
    quality_->setObjectName(QStringLiteral("exportQuality"));
    quality_->setRange(0, 51);
    quality_->setToolTip(tr("Constant rate factor: lower values give higher quality and larger files"));

    summary_ = new QLabel(form_);
    summary_->setObjectName(QStringLiteral("exportSummary"));
    summary_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    summary_->setFrameShape(QFrame::StyledPanel);
    summary_->setMargin(6);

    // At the top what most exports need: what it is for, where it goes, how long and how large it will be. Everything
    // else is beneath in groups, each closed until wanted (and open again the next time if it was left open).
    auto* rows = new QVBoxLayout(form_);
    rows->setContentsMargins(0, 0, 0, 0);
    auto* top = new QFormLayout;
    top->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    rows->addLayout(top);
    makeChoices(top);
    top->addRow(tr("Output file:"), pathRow);
    length_ = new QLabel(form_);
    length_->setObjectName(QStringLiteral("exportLength"));
    auto* rangeRow = new QHBoxLayout;
    rangeRow->setContentsMargins(0, 0, 0, 0);
    rangeRow->addWidget(range_);
    rangeRow->addWidget(length_, 1);
    top->addRow(tr("Range:"), rangeRow);
    fileSize_ = new QLabel(form_);
    fileSize_->setObjectName(QStringLiteral("exportFileSize"));
    fileSize_->setWordWrap(true);
    QSizePolicy across(QSizePolicy::Expanding, QSizePolicy::Preferred);  // (as wide as the row, then as tall as it needs)
    across.setHeightForWidth(true);
    fileSize_->setSizePolicy(across);
    top->addRow(tr("File size:"), fileSize_);
    top->addRow(tr("Summary:"), summary_);
    rows->addSpacing(4);

    const QStringList open = appSettings().value(kSettingsOpen).toStringList();
    auto group = [&](const char* key, const QString& title) {
        auto* g = new Disclosure(title, QStringLiteral("exportGroup") + QLatin1String(key), form_);
        g->setNotePalette(dim);
        g->setOpen(open.contains(QLatin1String(key)));
        rows->addWidget(g);
        groups_.push_back({QLatin1String(key), g});
        g->toggled = [this](bool) { groupToggled(); };
        return g->form();
    };
    QFormLayout* format = group("Format", tr("Format and quality"));
    QFormLayout* colour = group("Colour", tr("Colour and HDR"));
    QFormLayout* sound = group("Sound", tr("Sound"));
    QFormLayout* words = group("Captions", tr("Captions and chapters"));
    QFormLayout* burnIns = group("BurnIns", tr("Burn-ins and watermark"));
    QFormLayout* broadcast = group("Broadcast", tr("Broadcast"));
    QFormLayout* pictures = group("Pictures", tr("Picture files"));
    QFormLayout* depth = seq && seq->stereo3d ? group("Stereo", tr("Stereo 3D")) : nullptr;
    QFormLayout* credentials = group("Credentials", tr("Content Credentials"));
    rows->addStretch(1);

    format->addRow(tr("Preset:"), preset_);
    format->addRow(QString(), presetDescription_);
    format->addRow(tr("Size:"), matchSize_);
    format->addRow(QString(), sizeRow);
    format->addRow(tr("Quality (CRF):"), quality_);
    // A stated buffer model, as broadcast ingest checks it: the stream says the rate its bits arrive at and the buffer
    // a decoder needs, and keeps to them.
    hrd_ = new QComboBox(form_);
    hrd_->setObjectName(QStringLiteral("exportHrd"));
    hrd_->addItem(tr("Not stated"), QString());
    hrd_->addItem(tr("Constant bit rate (CBR)"), QStringLiteral("cbr"));
    hrd_->addItem(tr("Variable bit rate (VBR)"), QStringLiteral("vbr"));
    hrd_->setToolTip(tr("States a buffer model (HRD) in H.264 or H.265 video, AV1's decoder model, or sets MPEG-2's (its VBV), "
                        "as broadcast ingest checks it. Constant: exactly this rate, padded where the pictures need fewer bits. Variable: never more than this "
                        "rate, at the quality set above. The export is checked against it when it is written."));
    hrdRate_ = new QSpinBox(form_);
    hrdRate_->setObjectName(QStringLiteral("exportHrdRate"));
    hrdRate_->setRange(100, 800000);
    hrdRate_->setSingleStep(500);
    hrdRate_->setSuffix(tr(" kbit/s"));
    hrdRate_->setToolTip(tr("The rate the stream states: its bit rate when constant, its highest when variable"));
    hrdBuffer_ = new QSpinBox(form_);
    hrdBuffer_->setObjectName(QStringLiteral("exportHrdBuffer"));
    hrdBuffer_->setRange(0, 800000);
    hrdBuffer_->setSingleStep(500);
    hrdBuffer_->setSuffix(tr(" kbit"));
    hrdBuffer_->setSpecialValueText(tr("A second's buffer"));
    hrdBuffer_->setToolTip(tr("The decoder buffer the stream states. The lowest setting is a second at the rate."));
    {
        const QSettings stored = appSettings();
        hrd_->setCurrentIndex(std::max(0, hrd_->findData(stored.value("export/hrd").toString())));
        hrdRate_->setValue(stored.value("export/hrdRate", 8000).toInt());
        hrdBuffer_->setValue(stored.value("export/hrdBuffer", 0).toInt());
    }
    auto* hrdRow = new QHBoxLayout;
    hrdRow->setContentsMargins(0, 0, 0, 0);
    hrdRow->addWidget(hrd_);
    hrdRow->addWidget(hrdRate_);
    hrdRow->addWidget(hrdBuffer_);
    hrdRow->addStretch(1);
    broadcast->addRow(tr("Buffer model (HRD):"), hrdRow);
    captions_ = new QComboBox(form_);
    captions_->addItem(tr("None"), 0);
    captions_->addItem(tr("Burn into the picture"), 1);
    captions_->addItem(tr("Embed as a subtitle track"), 2);
    captions_->addItem(tr("Burn in and embed"), 3);
    // Pictures drawn in the track's style, as Blu-ray and broadcast deliveries take them (Matroska; DVB in MPEG-TS too).
    captions_->addItem(tr("Embed as subtitle pictures (PGS)"), 2 | 4);
    captions_->addItem(tr("Embed as DVB subtitle pictures"), 2 | 8);
    captions_->setCurrentIndex(std::clamp(appSettings().value("export/captions", 0).toInt(), 0, captions_->count() - 1));
    words->addRow(tr("Captions:"), captions_);
    allCaptions_ = new QCheckBox(tr("Every caption track (a stream each)"), form_);
    allCaptions_->setObjectName(QStringLiteral("exportAllCaptions"));
    allCaptions_->setToolTip(tr("Embed each caption track as its own subtitle stream, tagged with its language, so players offer them all"));
    allCaptions_->setChecked(appSettings().value("export/allCaptions", false).toBool());
    words->addRow(QString(), allCaptions_);
    cea608_ = new QCheckBox(tr("Closed captions in the video, CEA-608 and CTA-708 (broadcast, streaming platforms)"), form_);
    cea608_->setObjectName(QStringLiteral("exportCea608"));
    cea608_->setToolTip(tr("The caption track as A/53 captions inside H.264 or HEVC video, as US broadcast and streaming "
                           "deliveries ask: line-21 (CEA-608, players show it as CC1) and digital (CTA-708 service 1, placed "
                           "and coloured as the track shows it)"));
    cea608_->setChecked(appSettings().value("export/cea608", false).toBool());
    words->addRow(QString(), cea608_);
    streams_ = new QComboBox(form_);
    streams_->setObjectName(QStringLiteral("exportAudioStreams"));
    streams_->addItem(tr("The mix only"));
    streams_->addItem(tr("The mix, then one per role"));
    streams_->addItem(tr("The mix, then one per track"));
    streams_->addItem(tr("The mix, then dialogue and M&E"));
    streams_->setToolTip(tr("A master with more audio streams after the mix (Dialogue, Music, Effects, or each track and dub), "
                            "each named and tagged with its language"));
    streams_->setCurrentIndex(std::clamp(appSettings().value("export/audioStreams", 0).toInt(), 0, 3));
    sound->addRow(tr("Audio streams:"), streams_);
    described_ = new QCheckBox(tr("Audio description: the programme with its descriptions as a stream after the mix"), form_);
    described_->setObjectName(QStringLiteral("exportDescribed"));
    described_->setToolTip(tr("The mix without the descriptions (clips of the role Description), then a stream with them, as "
                              "broadcasters and streaming services ask for described video"));
    described_->setChecked(appSettings().value("export/described", true).toBool());
    sound->addRow(QString(), described_);
    chapters_ = new QCheckBox(tr("From chapter markers"), form_);
    chapters_->setObjectName(QStringLiteral("exportChapters"));
    chapters_->setChecked(appSettings().value("export/chapters", true).toBool());
    words->addRow(tr("Chapters:"), chapters_);
    startTc_ = new QLineEdit(form_);
    startTc_->setObjectName(QStringLiteral("exportStartTimecode"));
    startTc_->setPlaceholderText(QStringLiteral("00:00:00:00"));
    startTc_->setToolTip(tr("The file's starting timecode, as broadcasters ask (often 10:00:00:00); MXF and MOV keep it"));
    startTc_->setText(appSettings().value("export/startTimecode").toString());
    broadcast->addRow(tr("Start timecode:"), startTc_);
    {
        // Delivered at another frame rate (render/RateConversion.h): pulldown, a speed change or a standards conversion.
        auto* row = new QWidget(form_);
        auto* h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        rate_ = new QComboBox(row);
        rate_->setObjectName(QStringLiteral("exportRate"));
        rate_->setToolTip(tr("Pulldown for 29.97 interlaced or 59.94 deliveries of a 23.976 cut; a speed change (PAL's 25 from "
                             "24, 4 % shorter, the sound sped with it); or a standards conversion, each new frame made from the "
                             "two nearest by optical flow, never across a cut"));
        ratePitch_ = new QCheckBox(tr("Keep pitch"), row);
        ratePitch_->setObjectName(QStringLiteral("exportRatePitch"));
        ratePitch_->setToolTip(tr("A speed change's sound keeps its pitch (time-stretched); off, it plays faster and higher (varispeed), "
                                  "as a telecine's PAL speed-up does"));
        ratePitch_->setChecked(appSettings().value("export/ratePitch", true).toBool());
        h->addWidget(rate_, 1);
        h->addWidget(ratePitch_);
        format->addRow(tr("Frame rate:"), row);
        const Rational own = seq ? seq->fps : Rational{25, 1};
        auto name = [](Rational r) {
            const double v = r.toDouble();
            return std::fabs(v - std::round(v)) < 1e-6 ? QString::number(int(std::lround(v))) : QString::number(v, 'f', 3).remove(QRegularExpression(QStringLiteral("0+$")));
        };
        auto add = [&](const QString& label, const QString& mode, Rational r, const QString& cadence = {}) {
            rate_->addItem(label, QStringLiteral("%1|%2/%3|%4").arg(mode).arg(r.num).arg(r.den).arg(cadence));
        };
        rate_->addItem(tr("As the sequence (%1)").arg(name(own)), QString());
        const bool ntscFilm = std::fabs(own.toDouble() - 24000.0 / 1001.0) < 1e-3, film = ntscFilm || std::fabs(own.toDouble() - 24) < 1e-3;
        if (film) {
            const Rational i = ntscFilm ? Rational{30000, 1001} : Rational{30, 1}, pp = ntscFilm ? Rational{60000, 1001} : Rational{60, 1};
            add(tr("%1 interlaced, 2:3 pulldown").arg(name(i)), QStringLiteral("pulldown"), i, QStringLiteral("2:3"));
            add(tr("%1 interlaced, 2:3:3:2 pulldown").arg(name(i)), QStringLiteral("pulldown"), i, QStringLiteral("2:3:3:2"));
            add(tr("%1 interlaced, 2:2:2:4 pulldown").arg(name(i)), QStringLiteral("pulldown"), i, QStringLiteral("2:2:2:4"));
            add(tr("%1, 2:3 pulldown").arg(name(pp)), QStringLiteral("pulldown"), pp, QStringLiteral("2:3"));
            add(tr("%1, 2:3:3:2 pulldown").arg(name(pp)), QStringLiteral("pulldown"), pp, QStringLiteral("2:3:3:2"));
            add(tr("%1, 2:2:2:4 pulldown").arg(name(pp)), QStringLiteral("pulldown"), pp, QStringLiteral("2:2:2:4"));
            add(tr("25, sped up (PAL)"), QStringLiteral("speed"), Rational{25, 1});
        }
        if (std::fabs(own.toDouble() - 24) < 1e-3) {
            // Euro pulldown: 24 pictures in 25 frames, the 12th and 24th held a field longer, the running time kept
            add(tr("25 interlaced, Euro pulldown"), QStringLiteral("pulldown"), Rational{25, 1}, QStringLiteral("euro"));
            add(tr("50, Euro pulldown"), QStringLiteral("pulldown"), Rational{50, 1}, QStringLiteral("euro"));
        }
        if (std::fabs(own.toDouble() - 25) < 1e-3) {
            add(tr("24, slowed down"), QStringLiteral("speed"), Rational{24, 1});
            add(tr("23.976, slowed down"), QStringLiteral("speed"), Rational{24000, 1001});
        }
        for (Rational r : {Rational{24000, 1001}, Rational{24, 1}, Rational{25, 1}, Rational{30000, 1001}, Rational{30, 1}, Rational{50, 1},
                           Rational{60000, 1001}, Rational{60, 1}})
            if (std::fabs(r.toDouble() - own.toDouble()) > 1e-3) add(tr("%1, converted (motion compensated)").arg(name(r)), QStringLiteral("convert"), r);
        // (always as the sequence to start with: a programme 4 % shorter, or converted, is never a surprise)
        rate_->setCurrentIndex(0);
        connect(rate_, &QComboBox::currentIndexChanged, this, [this] { updateControls(); });
    }
    interlaced_ = new QCheckBox(tr("Interlaced, top field first"), form_);
    interlaced_->setObjectName(QStringLiteral("exportInterlaced"));
    interlaced_->setToolTip(tr("Coded as two fields, the top first, each rendered at its own moment half a frame apart, as 1080i deliveries ask"));
    interlaced_->setChecked(appSettings().value("export/interlaced", false).toBool());
    broadcast->addRow(QString(), interlaced_);
    bottomFieldFirst_ = new QCheckBox(tr("Bottom field first"), form_);
    bottomFieldFirst_->setObjectName(QStringLiteral("exportBottomFieldFirst"));
    bottomFieldFirst_->setToolTip(tr("The lower field shown first and flagged so, as DV and some standard definition deliveries ask; "
                                     "it applies to interlaced exports and to pulldown at an interlaced rate"));
    bottomFieldFirst_->setChecked(appSettings().value("export/bottomFieldFirst", false).toBool());
    broadcast->addRow(QString(), bottomFieldFirst_);
    segmentedFields_ = new QCheckBox(tr("Both fields from one picture (PsF)"), form_);
    segmentedFields_->setObjectName(QStringLiteral("exportSegmentedFields"));
    segmentedFields_->setToolTip(tr("Each frame's two halves as its fields, as progressive pictures are carried in 1080i, instead of each field rendered at its own moment"));
    segmentedFields_->setChecked(appSettings().value("export/segmentedFields", false).toBool());
    broadcast->addRow(QString(), segmentedFields_);
    proResBits_ = new QComboBox(form_);
    proResBits_->setObjectName(QStringLiteral("exportProResBits"));
    proResBits_->addItem(tr("12 bits a sample"), 12);
    proResBits_->addItem(tr("10 bits a sample"), 10);
    proResBits_->setCurrentIndex(std::max(0, proResBits_->findData(appSettings().value("export/proResBits", 12).toInt())));
    proResBits_->setToolTip(tr("ProRes 4444 and 4444 XQ hold 12 bits a sample; choose 10 for tools that read no more"));
    format->addRow(tr("ProRes depth:"), proResBits_);
    connect(interlaced_, &QCheckBox::toggled, this, [this] { updateControls(); });
    {
        auto* row = new QWidget(form_);
        auto* h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        mxfDelivery_ = new QComboBox(row);
        mxfDelivery_->setObjectName(QStringLiteral("exportMxfDelivery"));
        mxfDelivery_->setToolTip(tr("MXF as broadcasters' ingest checks it: RDD 9 for MPEG-2 HD 4:2:2, or AMWA AS-11 with its "
                                    "programme metadata and parts (from markers named Part 1, Part 2... with a duration)"));
        as11Metadata_ = new QPushButton(tr("AS-11 Metadata..."), row);
        as11Metadata_->setObjectName(QStringLiteral("exportAs11Metadata"));
        h->addWidget(mxfDelivery_, 1);
        h->addWidget(as11Metadata_);
        broadcast->addRow(tr("MXF delivery:"), row);
        as11Text_ = appSettings().value("export/as11Metadata").toString();
        connect(mxfDelivery_, &QComboBox::currentIndexChanged, this, [this] { updateControls(); });
        connect(as11Metadata_, &QPushButton::clicked, this, [this] { editAs11Metadata(); });
    }
    {
        auto* row = new QWidget(form_);
        auto* h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        ancCaptions_ = new QCheckBox(tr("CEA-708 captions"), row);
        ancCaptions_->setObjectName(QStringLiteral("exportAncCaptions"));
        ancCaptions_->setToolTip(tr("The caption track as caption distribution packets (CEA-708 with the 608 bytes) in the file's "
                                    "ancillary data track (ST 436), as North American broadcasters take them"));
        ancCaptions_->setChecked(appSettings().value("export/ancCaptions", false).toBool());
        ancTeletext_ = new QCheckBox(tr("Teletext subtitles, page"), row);
        ancTeletext_->setObjectName(QStringLiteral("exportAncTeletext"));
        ancTeletext_->setToolTip(tr("The caption track as OP-47 teletext subtitles in the ancillary data track, as UK, European "
                                    "and Australian broadcasters take them"));
        ancTeletext_->setChecked(appSettings().value("export/ancTeletext", false).toBool());
        teletextPage_ = new QSpinBox(row);
        teletextPage_->setObjectName(QStringLiteral("exportTeletextPage"));
        teletextPage_->setRange(100, 899);
        teletextPage_->setValue(appSettings().value("export/teletextPage", 888).toInt());
        h->addWidget(ancCaptions_);
        h->addWidget(ancTeletext_);
        h->addWidget(teletextPage_);
        h->addStretch(1);
        broadcast->addRow(tr("Ancillary data:"), row);
    }
    smart_ = new QCheckBox(tr("Copy untouched footage (smart render)"), form_);
    smart_->setObjectName(QStringLiteral("exportSmartRender"));
    smart_->setChecked(appSettings().value("export/smartRender", true).toBool());
    format->addRow(QString(), smart_);
    exact_ = new QCheckBox(tr("Exact Y′CbCr conversion (slower)"), form_);
    exact_->setObjectName(QStringLiteral("exportExactYcbcr"));
    exact_->setToolTip(tr("Every Y′CbCr code worked out from the matrix and range formulas in double precision and rounded,\n"
                          "rather than by the scaler's faster fixed-point arithmetic (planar Y′CbCr formats, 8 to 16 bits)"));
    exact_->setChecked(appSettings().value("export/exactYcbcr", false).toBool());
    colour->addRow(QString(), exact_);
    color_ = new QComboBox(form_);
    color_->setObjectName(QStringLiteral("exportColor"));
    color_->addItem(tr("Same as sequence (%1)").arg(language::engine(seq ? sequenceColorSpace(*seq).label : "Rec.709")),
                    QString());
    for (const ColorSpace* cs : displayColorSpaces())
        color_->addItem(language::engine(cs->label), QString::fromStdString(cs->id));
    color_->setToolTip(tr("Deliver in another colour space: an HDR sequence delivered in Rec.709 is tone mapped.\n"
                          "HDR output is 10-bit and tagged; PQ carries HDR10 metadata."));
    colour->addRow(tr("Colour:"), color_);
    // An HDR sequence delivered in SDR: Montage's roll-off, or a BT.2446 method.
    toneMapping_ = new QComboBox(form_);
    toneMapping_->setObjectName(QStringLiteral("exportToneMapping"));
    toneMapping_->addItem(tr("Montage (highlights rolled off)"), QString());
    toneMapping_->addItem(tr("BT.2446 Method A"), QStringLiteral("bt2446a"));
    toneMapping_->addItem(tr("BT.2446 Method C"), QStringLiteral("bt2446c"));
    toneMapping_->setToolTip(tr("How an HDR sequence is made into SDR (a sequence graded scene-referred goes through its output transform)"));
    colour->addRow(tr("Tone mapping:"), toneMapping_);
    hdr10Plus_ = new QCheckBox(tr("Dynamic HDR metadata (ST 2094-40, scene by scene)"), form_);
    hdr10Plus_->setObjectName(QStringLiteral("exportHdr10Plus"));
    hdr10Plus_->setToolTip(tr("Each scene's light measured (SMPTE ST 2094-40) so televisions that read dynamic HDR metadata tone map it scene by scene: "
                              "carried in HEVC and AV1 video, and written beside the file as .hdr10plus.json for other formats. "
                              "Uses Analyse HDR Light Levels' measurements while the cut still matches them, else measures first."));
    hdr10Plus_->setChecked(appSettings().value("export/hdr10Plus", false).toBool());
    colour->addRow(QString(), hdr10Plus_);
    filmGrain_ = new QCheckBox(tr("Carry grain as parameters (AV1)"), form_);
    filmGrain_->setObjectName(QStringLiteral("exportFilmGrain"));
    filmGrain_->setToolTip(tr("Each shot's grain measured, as Measure Grain measures it, and taken out of the picture before it is encoded, "
                              "then written beside it as AV1 film grain parameters, which the player's decoder puts back: the bits go "
                              "to the picture instead of the grain"));
    filmGrain_->setChecked(appSettings().value("export/filmGrain", false).toBool());
    // Which grain: each shot's own, measured, or a profile Measure Grain saved by name (the project's, then the library's).
    filmGrainProfile_ = new QComboBox(form_);
    filmGrainProfile_->setObjectName(QStringLiteral("exportFilmGrainProfile"));
    filmGrainProfile_->setToolTip(tr("The grain carried: each shot's own, measured, or a profile saved by name for every shot"));
    filmGrainProfile_->addItem(tr("Each shot's own, measured"), QStringLiteral("measure"));
    {
        std::set<std::string> listed;
        for (const auto& [name, text] : state_->project().grainProfiles)
            if (listed.insert(name).second) filmGrainProfile_->addItem(tr("%1 (this project)").arg(QString::fromStdString(name)), QString::fromStdString(name));
        for (const auto& [name, text] : userGrainProfiles())
            if (listed.insert(name).second) filmGrainProfile_->addItem(tr("%1 (library)").arg(QString::fromStdString(name)), QString::fromStdString(name));
    }
    {
        const int was = filmGrainProfile_->findData(appSettings().value("export/filmGrainProfile").toString());
        if (was > 0) filmGrainProfile_->setCurrentIndex(was);
    }
    auto* grainRow = new QHBoxLayout;
    grainRow->addWidget(filmGrain_);
    grainRow->addWidget(filmGrainProfile_, 1);
    format->addRow(QString(), grainRow);
    connect(filmGrain_, &QCheckBox::toggled, this, [this] { updateControls(); });
    {
        // Regions coded finer: faces found in the picture, the clips' masks as they are tracked, and a box, given more
        // of the bits (the encoder's regions of interest), as remembered from the last export.
        regions_ = new QCheckBox(tr("Code regions finer"), form_);
        regions_->setObjectName(QStringLiteral("exportRegions"));
        regions_->setToolTip(tr("Parts of the picture given more of the bits than the rest, each frame's passed to the encoder: "
                                "H.264, HEVC and VP9 (VP9 then codes in its real-time mode)"));
        regionFaces_ = new QCheckBox(tr("Faces"), form_);
        regionFaces_->setObjectName(QStringLiteral("exportRegionFaces"));
        regionFaces_->setToolTip(tr("Each face found in the picture, a little larger than the face"));
        regionMasks_ = new QCheckBox(tr("Clip masks"), form_);
        regionMasks_->setObjectName(QStringLiteral("exportRegionMasks"));
        regionMasks_->setToolTip(tr("The bounds of every clip's effect masks, as their keys and trackers move them"));
        regionBox_ = new QCheckBox(tr("Box"), form_);
        regionBox_->setObjectName(QStringLiteral("exportRegionBox"));
        regionBox_->setToolTip(tr("A rectangle of the frame: its left, top, width and height in percent of the frame"));
        regionStrength_ = new QSpinBox(form_);
        regionStrength_->setObjectName(QStringLiteral("exportRegionStrength"));
        regionStrength_->setRange(5, 100);
        regionStrength_->setSuffix(QStringLiteral(" %"));
        regionStrength_->setToolTip(tr("How much finer than the rest: at 100 %, a fifth of the encoder's quantiser range"));
        const char* edgeNames[4] = {"exportRegionLeft", "exportRegionTop", "exportRegionWidth", "exportRegionHeight"};
        for (int i = 0; i < 4; ++i) {
            regionBoxEdges_[i] = new QDoubleSpinBox(form_);
            regionBoxEdges_[i]->setObjectName(QLatin1String(edgeNames[i]));
            regionBoxEdges_[i]->setRange(i < 2 ? 0 : 1, 100);
            regionBoxEdges_[i]->setDecimals(1);
            regionBoxEdges_[i]->setSuffix(QStringLiteral(" %"));
        }
        std::vector<CodingRegion> was;
        codingRegionsFromJson(appSettings().value("export/regions").toString().toStdString(), was);
        double strength = 0.5;
        CodingRegion box;
        box.w = box.h = 0.5, box.x = box.y = 0.25;
        for (const CodingRegion& r : was) {
            strength = r.strength;
            if (r.kind == "faces") regionFaces_->setChecked(true);
            if (r.kind == "mask") regionMasks_->setChecked(true);
            if (r.kind == "box") regionBox_->setChecked(true), box = r;
        }
        regionStrength_->setValue(int(std::lround(strength * 100)));
        const double edges[4] = {box.x, box.y, box.w, box.h};
        for (int i = 0; i < 4; ++i) regionBoxEdges_[i]->setValue(edges[i] * 100);
        regions_->setChecked(appSettings().value("export/regionsOn", false).toBool());
        auto* row = new FlowLayout;
        row->addWidget(regions_);
        row->addWidget(regionStrength_);
        row->addWidget(regionFaces_);
        row->addWidget(regionMasks_);
        format->addRow(QString(), row);
        auto* boxRow = new FlowLayout;
        boxRow->addWidget(regionBox_);
        for (QDoubleSpinBox* e : regionBoxEdges_) boxRow->addWidget(e);
        format->addRow(QString(), boxRow);
        for (QCheckBox* b : {regions_, regionFaces_, regionMasks_, regionBox_}) connect(b, &QCheckBox::toggled, this, [this] { updateControls(); });
    }
    adaptiveHdr_ = new QCheckBox(tr("Adaptive HDR metadata (ST 2094-50, any display's headroom)"), form_);
    adaptiveHdr_->setObjectName(QStringLiteral("exportAdaptiveHdr"));
    adaptiveHdr_->setToolTip(tr("Each scene's reference white, headroom and the gain curve to its SDR rendition (the sequence's SDR trim, "
                                "else Montage's own mapping), so phones, browsers and displays of any brightness tone it down as the "
                                "grade did: carried in HEVC and AV1 video. Uses Analyse HDR Light Levels' fit while the cut still matches it."));
    adaptiveHdr_->setChecked(appSettings().value("export/adaptiveHdr", false).toBool());
    colour->addRow(QString(), adaptiveHdr_);
    // OpenEXR frames: any of OpenEXR's compressions (HTJ2K and zstd through the OpenEXR library).
    exrCompression_ = new QComboBox(form_);
    exrCompression_->setObjectName(QStringLiteral("exportExrCompression"));
    for (const std::string& c : exrCompressions()) exrCompression_->addItem(language::engine(exrCompressionLabel(c)), QString::fromStdString(c));
    exrCompression_->setCurrentIndex(std::max(0, exrCompression_->findData(appSettings().value("export/exrCompression", "zip").toString())));
    exrCompression_->setToolTip(tr("How OpenEXR frames are compressed: ZIP, PIZ, Zstandard and HTJ2K keep every value; PXR24, B44 and DWA are smaller and lossy"));
    if (exrAvailable()) pictures->addRow(tr("OpenEXR compression:"), exrCompression_);
    else exrCompression_->hide();
    // PNG frames: the compression level (every level keeps every value) and the bits a channel.
    pngCompression_ = new QComboBox(form_);
    pngCompression_->setObjectName(QStringLiteral("exportPngCompression"));
    pngCompression_->addItem(tr("Fastest (largest files)"), 1);
    pngCompression_->addItem(tr("Balanced"), 6);
    pngCompression_->addItem(tr("Smallest (slowest)"), 9);
    pngCompression_->addItem(tr("None (not compressed)"), 0);
    pngCompression_->setCurrentIndex(std::max(0, pngCompression_->findData(appSettings().value("export/pngCompression", 6).toInt())));
    pngCompression_->setToolTip(tr("How hard PNG frames are compressed: always lossless; a higher level takes longer and makes smaller files"));
    pictures->addRow(tr("PNG compression:"), pngCompression_);
    pngBits_ = new QComboBox(form_);
    pngBits_->setObjectName(QStringLiteral("exportPngBits"));
    pngBits_->addItem(tr("8 bits a channel"), 8);
    pngBits_->addItem(tr("16 bits a channel"), 16);
    pngBits_->setCurrentIndex(std::max(0, pngBits_->findData(appSettings().value("export/pngBits", 8).toInt())));
    pictures->addRow(tr("PNG depth:"), pngBits_);
    jxlQuality_ = new QComboBox(form_);
    jxlQuality_->setObjectName(QStringLiteral("exportJxlQuality"));
    jxlQuality_->addItem(tr("Lossless"), 0.0);
    jxlQuality_->addItem(tr("Visually lossless (distance 1)"), 1.0);
    jxlQuality_->addItem(tr("Smaller (distance 2)"), 2.0);
    jxlQuality_->setCurrentIndex(std::max(0, jxlQuality_->findData(appSettings().value("export/jxlDistance", 0.0).toDouble())));
    jxlQuality_->setToolTip(tr("How JPEG XL frames are coded: lossless keeps every value; a distance trades a little for much smaller files"));
    if (jxlAvailable()) pictures->addRow(tr("JPEG XL:"), jxlQuality_);
    else jxlQuality_->hide();
    jxlDepth_ = new QComboBox(form_);
    jxlDepth_->setObjectName(QStringLiteral("exportJxlDepth"));
    jxlDepth_->addItem(tr("The preset's (16-bit, or half floats in linear light)"), QString());
    jxlDepth_->addItem(tr("8-bit"), QStringLiteral("8"));
    jxlDepth_->addItem(tr("16-bit"), QStringLiteral("16"));
    jxlDepth_->addItem(tr("Half float"), QStringLiteral("half"));
    jxlDepth_->addItem(tr("Float"), QStringLiteral("float"));
    jxlDepth_->setCurrentIndex(std::max(0, jxlDepth_->findData(appSettings().value("export/jxlDepth", QString()).toString())));
    jxlDepth_->setToolTip(tr("JPEG XL frames' samples: integers, or half floats and floats that keep light past white"));
    jxlPremultiplied_ = new QCheckBox(tr("JPEG XL alpha premultiplied"), form_);
    jxlPremultiplied_->setObjectName(QStringLiteral("exportJxlPremultiplied"));
    jxlPremultiplied_->setChecked(appSettings().value("export/jxlPremultiplied", false).toBool());
    jxlPremultiplied_->setToolTip(jxlWritesPremultiplied() ? tr("Colour written multiplied by alpha, as compositing programs keep it; else straight")
                                                           : tr("Needs libjxl 0.9 or later: alpha is written straight"));
    if (jxlAvailable()) {
        pictures->addRow(tr("JPEG XL depth:"), jxlDepth_);
        pictures->addRow(QString(), jxlPremultiplied_);
    } else {
        jxlDepth_->hide();
        jxlPremultiplied_->hide();
    }
    jpegXsRate_ = new QComboBox(form_);
    jpegXsRate_->setObjectName(QStringLiteral("exportJpegXsRate"));
    jpegXsRate_->addItem(tr("The preset's"), 0.0);
    for (double bpp : {2.0, 3.0, 4.0, 5.0, 6.0, 8.0, 10.0, 12.0}) jpegXsRate_->addItem(tr("%1 bits a pixel").arg(bpp), bpp);
    // (each picture exactly as it was, as many bytes as it takes)
    jpegXsRate_->addItem(tr("Lossless"), -1.0);
    jpegXsRate_->setCurrentIndex(std::max(0, jpegXsRate_->findData(appSettings().value("export/jpegXsBpp", 0.0).toDouble())));
    jpegXsRate_->setToolTip(tr("JPEG XS's rate: each picture the same number of bytes, its width times its height times this, over 8; or lossless, each picture as many bytes as it takes"));
    if (jpegXsAvailable()) format->addRow(tr("JPEG XS:"), jpegXsRate_);
    else jpegXsRate_->hide();
    // A stereoscopic 3D sequence: how its eyes are delivered (render/Stereo.h).
    stereo_ = new QComboBox(form_);
    stereo_->setObjectName(QStringLiteral("exportStereo"));
    stereo_->addItem(tr("Side by side, full size (both eyes)"), QStringLiteral("sbs"));
    stereo_->addItem(tr("Side by side, squeezed into one frame (3D TV)"), QStringLiteral("sbs_half"));
    stereo_->addItem(tr("Top and bottom, full size (VR players)"), QStringLiteral("tb"));
    stereo_->addItem(tr("Top and bottom, squeezed into one frame"), QStringLiteral("tb_half"));
    stereo_->addItem(tr("Left eye only (2D)"), QStringLiteral("left"));
    stereo_->addItem(tr("Right eye only (2D)"), QStringLiteral("right"));
    stereo_->addItem(tr("Anaglyph (red-cyan)"), QStringLiteral("anaglyph"));
    if (spatialVideoAvailable()) stereo_->addItem(tr("Spatial video (MV-HEVC, for Vision Pro)"), QStringLiteral("mv"));
    stereo_->setCurrentIndex(std::max(0, stereo_->findData(appSettings().value("export/stereo", "sbs").toString())));
    stereo_->setToolTip(tr("Packed exports say how their eyes are packed (MP4 st3d, Matroska StereoMode; MOV keeps none), so 3D "
                           "players, headsets and YouTube show them in depth"));
    if (depth) depth->addRow(tr("Stereo 3D:"), stereo_);
    else stereo_->hide();
    connect(stereo_, &QComboBox::currentIndexChanged, this, &ExportDialog::updateSummary);
    // Spatial video states the cameras that shot it: how far apart and how wide they see (Vision Pro sizes the
    // picture by them).
    spatialBaseline_ = new QDoubleSpinBox(form_);
    spatialBaseline_->setObjectName(QStringLiteral("exportSpatialBaseline"));
    spatialBaseline_->setRange(1, 1000);
    spatialBaseline_->setDecimals(1);
    spatialBaseline_->setSuffix(tr(" mm"));
    spatialBaseline_->setValue(appSettings().value("export/spatialBaseline", 64.0).toDouble());
    spatialBaseline_->setToolTip(tr("The distance between the two cameras' lenses (64 mm is about the distance between a person's eyes)"));
    spatialFov_ = new QDoubleSpinBox(form_);
    spatialFov_->setObjectName(QStringLiteral("exportSpatialFov"));
    spatialFov_->setRange(1, 180);
    spatialFov_->setDecimals(1);
    spatialFov_->setSuffix(tr("°"));
    spatialFov_->setValue(appSettings().value("export/spatialFov", 60.0).toDouble());
    spatialFov_->setToolTip(tr("How wide the cameras see, across the picture"));
    if (depth) {
        depth->addRow(tr("Camera baseline:"), spatialBaseline_);
        depth->addRow(tr("Field of view:"), spatialFov_);
        auto showSpatial = [this, depth] {
            const bool on = stereo_->currentData().toString() == QLatin1String("mv");
            depth->setRowVisible(spatialBaseline_, on);
            depth->setRowVisible(spatialFov_, on);
        };
        showSpatial();
        connect(stereo_, &QComboBox::currentIndexChanged, this, showSpatial);
    } else {
        spatialBaseline_->hide();
        spatialFov_->hide();
    }
    // Loudness for where it is going: (target LUFS, true peak ceiling dBTP).
    loudness_ = new QComboBox(form_);
    loudness_->setObjectName(QStringLiteral("exportLoudness"));
    loudness_->addItem(tr("As mixed"), QPointF(0, 0));
    loudness_->addItem(tr("-14 LUFS, -1 dBTP (YouTube, Spotify, TikTok)"), QPointF(-14, -1));
    loudness_->addItem(tr("-16 LUFS, -1 dBTP (Apple Podcasts, Amazon Music)"), QPointF(-16, -1));
    loudness_->addItem(tr("-23 LUFS, -1 dBTP (EBU R128 broadcast)"), QPointF(-23, -1));
    loudness_->addItem(tr("-24 LKFS, -2 dBTP (ATSC A/85, US broadcast)"), QPointF(-24, -2));
    // Netflix measures the dialogue (render/DialogueLoudness.h): the item says so in its second role.
    loudness_->addItem(tr("-27 LKFS dialogue, -2 dBTP (Netflix)"), QPointF(-27, -2));
    loudness_->setItemData(loudness_->count() - 1, true, Qt::UserRole + 1);
    loudness_->setItemData(loudness_->count() - 1,
                           tr("Measures the mix over its speech (speech-gated loudness, from Montage's own speech detection; over everything "
                              "when speech is under 15 %), then sets its level to the target"),
                           Qt::ToolTipRole);
    loudness_->setCurrentIndex(std::clamp(appSettings().value("export/loudness", 0).toInt(), 0, loudness_->count() - 1));
    loudness_->setToolTip(tr("Measures the whole mix first, then sets its level to the target, with a limiter "
                             "keeping peaks under the ceiling"));
    sound->addRow(tr("Loudness:"), loudness_);
    // A report of the sound as delivered (render/LoudnessReport.h): none, or a PDF and CSV, with a cinema Leq(M) limit
    // (the data; -1 for no report).
    loudnessReport_ = new QComboBox(form_);
    loudnessReport_->setObjectName(QStringLiteral("exportLoudnessReport"));
    loudnessReport_->addItem(tr("None"), -1.0);
    loudnessReport_->addItem(tr("PDF and CSV"), 0.0);
    loudnessReport_->addItem(tr("PDF and CSV, cinema trailer: 85 Leq(M)"), 85.0);
    loudnessReport_->addItem(tr("PDF and CSV, cinema advertising: 82 Leq(M)"), 82.0);
    loudnessReport_->setCurrentIndex(std::clamp(appSettings().value("export/loudnessReport", 0).toInt(), 0, loudnessReport_->count() - 1));
    loudnessReport_->setToolTip(tr("Writes name.loudness.pdf and name.loudness.csv beside the file: integrated and dialogue loudness, "
                                   "loudness range, true peak, Leq(M), the readings every 100 ms and every stretch over a limit"));
    sound->addRow(tr("Loudness report:"), loudnessReport_);
    // Surround sequences: every channel, or the stereo fold-down.
    {
        const Sequence* sq = state_->sequence();
        const std::string layout = sq ? sq->audioLayout : "stereo";
        audioOut_ = new QComboBox(form_);
        audioOut_->setObjectName(QStringLiteral("exportAudioChannels"));
        audioOut_->addItem(tr("%1 (%n channels)", "", layoutChannels(layout)).arg(QString::fromStdString(layout)));
        audioOut_->addItem(tr("Stereo (folded down)"));
        if (layoutChannels(layout) > 2) sound->addRow(tr("Audio channels:"), audioOut_);
        else audioOut_->hide();
        connect(audioOut_, &QComboBox::currentIndexChanged, this, &ExportDialog::updateSummary);
    }
    stems_ = new QComboBox(form_);
    stems_->setObjectName(QStringLiteral("exportStems"));
    stems_->addItem(tr("None"));
    stems_->addItem(tr("Also one WAV per audio track"));
    stems_->addItem(tr("Also one WAV per bus (and Main)"));
    stems_->addItem(tr("Also one WAV per role (Dialogue, Music, Effects...)"));
    stems_->setToolTip(tr("Stems for delivery: each track's, bus's or role's part of the mix, exactly as it plays in it,\n"
                          "written beside the export as \"<name> - <track>.wav\". Together they add up to the mix."));
    sound->addRow(tr("Stems:"), stems_);
    // Burn-ins: what a review copy carries in the picture.
    {
        QSettings st = appSettings();
        const QStringList corners = {tr("Top left"), tr("Top centre"), tr("Top right"), tr("Bottom left"), tr("Bottom centre"), tr("Bottom right")};
        auto* row = new QWidget(form_);
        auto* rl = new FlowLayout(row);
        burnTimecode_ = new QCheckBox(tr("Timecode"), row);
        burnTimecode_->setObjectName(QStringLiteral("burnTimecode"));
        burnTimecode_->setChecked(st.value("export/burnTimecode", false).toBool());
        burnClipName_ = new QCheckBox(tr("Clip name"), row);
        burnClipName_->setObjectName(QStringLiteral("burnClipName"));
        burnClipName_->setChecked(st.value("export/burnClipName", false).toBool());
        // Film: feet and frames, and the key and ink numbers of the frame on screen.
        burnFootage_ = new QCheckBox(tr("Feet+frames"), row);
        burnFootage_->setObjectName(QStringLiteral("burnFootage"));
        burnFootage_->setChecked(st.value("export/burnFootage", false).toBool());
        burnFootage_->setToolTip(tr("In the sequence's film gauge (Sequence Settings)"));
        burnKeyNumber_ = new QCheckBox(tr("Key number"), row);
        burnKeyNumber_->setObjectName(QStringLiteral("burnKeyNumber"));
        burnKeyNumber_->setChecked(st.value("export/burnKeyNumber", false).toBool());
        burnKeyNumber_->setToolTip(tr("The negative's key number of the frame on screen (from film scans' headers and logs)"));
        burnInkNumber_ = new QCheckBox(tr("Ink number"), row);
        burnInkNumber_->setObjectName(QStringLiteral("burnInkNumber"));
        burnInkNumber_->setChecked(st.value("export/burnInkNumber", false).toBool());
        burnFrameLines_ = new QCheckBox(tr("Frame lines"), row);
        burnFrameLines_->setObjectName(QStringLiteral("burnFrameLines"));
        burnFrameLines_->setChecked(st.value("export/burnFrameLines", false).toBool());
        burnFrameLines_->setToolTip(tr("The framing of the footage on screen, from its Framing Decision List (FDL)"));
        burnCorner_ = new QComboBox(row);
        burnCorner_->setObjectName(QStringLiteral("burnCorner"));
        burnCorner_->addItems(corners);
        burnCorner_->setCurrentIndex(std::clamp(st.value("export/burnCorner", 0).toInt(), 0, 5));
        rl->addWidget(burnTimecode_);
        rl->addWidget(burnClipName_);
        rl->addWidget(burnFootage_);
        rl->addWidget(burnKeyNumber_);
        rl->addWidget(burnInkNumber_);
        rl->addWidget(burnFrameLines_);
        rl->addWidget(burnCorner_);
        burnIns->addRow(tr("Burn in:"), row);
        burnText_ = new QLineEdit(form_);
        burnText_->setObjectName(QStringLiteral("burnText"));
        burnText_->setPlaceholderText(tr("Text, e.g. \"DRAFT - not for broadcast\""));
        burnText_->setText(st.value("export/burnText").toString());
        burnIns->addRow(QString(), burnText_);
        auto* wrow = new QWidget(form_);
        auto* wl = new QHBoxLayout(wrow);
        wl->setContentsMargins(0, 0, 0, 0);
        watermark_ = new QLineEdit(wrow);
        watermark_->setObjectName(QStringLiteral("watermark"));
        watermark_->setPlaceholderText(tr("Logo or watermark image (optional)"));
        watermark_->setText(st.value("export/watermark").toString());
        auto* pick = new QPushButton(tr("Choose…"), wrow);
        watermarkCorner_ = new QComboBox(wrow);
        watermarkCorner_->setObjectName(QStringLiteral("watermarkCorner"));
        watermarkCorner_->addItems(corners);
        watermarkCorner_->setCurrentIndex(std::clamp(st.value("export/watermarkCorner", 5).toInt(), 0, 5));
        wl->addWidget(watermark_, 1);
        wl->addWidget(pick);
        wl->addWidget(watermarkCorner_);
        burnIns->addRow(tr("Watermark:"), wrow);
        connect(pick, &QPushButton::clicked, this, [this] {
            const QString f = QFileDialog::getOpenFileName(this, tr("Watermark Image"), QString(), tr("Images (*.png *.jpg *.jpeg *.webp *.bmp)"));
            if (!f.isEmpty()) watermark_->setText(f);
        });
    }
    {
        // Content Credentials (media/ContentCredentials.h): a signed record of how the file was made, AI included.
        auto* crow = new QWidget(form_);
        auto* cl = new QHBoxLayout(crow);
        cl->setContentsMargins(0, 0, 0, 0);
        credentials_ = new QCheckBox(tr("Sign with Content Credentials"), crow);
        credentials_->setObjectName(QStringLiteral("exportCredentials"));
        credentials_->setChecked(appSettings().value("export/credentials", false).toBool());
        credentialIdentity_ = new QPushButton(crow);
        credentialIdentity_->setObjectName(QStringLiteral("exportCredentialIdentity"));
        cl->addWidget(credentials_);
        cl->addWidget(credentialIdentity_);
        cl->addStretch(1);
        credentials->addRow(tr("Credentials:"), crow);
        aiTraining_ = new QCheckBox(tr("Allow AI models to train on it"), form_);
        aiTraining_->setObjectName(QStringLiteral("exportAllowAiTraining"));
        aiTraining_->setToolTip(tr("Unticked, its credentials ask that it not be used to train AI models (CAWG training and mining)"));
        aiTraining_->setChecked(appSettings().value("export/allowAiTraining", false).toBool());
        credentials->addRow(QString(), aiTraining_);
        redactCredentials_ = new QCheckBox(tr("Leave out the names of people in the sources' credentials"), form_);
        redactCredentials_->setObjectName(QStringLiteral("exportRedactCredentials"));
        redactCredentials_->setToolTip(tr("The sources' assertions that name their authors or signers are redacted from the new credentials"));
        redactCredentials_->setChecked(appSettings().value("export/redactCredentials", false).toBool());
        credentials->addRow(QString(), redactCredentials_);
        connect(credentials_, &QCheckBox::toggled, this, [this] { updateControls(); });
        connect(credentialIdentity_, &QPushButton::clicked, this, [this] { chooseSigningIdentity(); });
        showSigningIdentity();
    }
    progress_ = new QProgressBar(this);
    progress_->setRange(0, 1000);
    progress_->setTextVisible(true);
    progress_->setFormat(QStringLiteral("%p%"));
    progress_->hide();
    eta_ = new QLabel(this);
    eta_->setPalette(dim);
    eta_->hide();

    auto* buttons = new QDialogButtonBox(this);
    exportButton_ = buttons->addButton(tr("Export"), QDialogButtonBox::AcceptRole);
    exportButton_->setObjectName(QStringLiteral("exportButton"));
    queueButton_ = buttons->addButton(tr("Add to Queue"), QDialogButtonBox::ActionRole);
    queueButton_->setObjectName(QStringLiteral("addToQueue"));
    queueButton_->setToolTip(tr("Render it later from the Render Queue panel, and keep editing"));
    queueButton_->hide();  // until there is a queue (setQueue)
    connect(queueButton_, &QPushButton::clicked, this, &ExportDialog::addToQueue);
    closeButton_ = buttons->addButton(QDialogButtonBox::Close);
    exportButton_->setDefault(true);
    connect(exportButton_, &QPushButton::clicked, this, [this] { exporting_ ? requestCancel() : startExport(); });
    connect(buttons, &QDialogButtonBox::rejected, this, &ExportDialog::reject);

    auto* layout = new QVBoxLayout(this);
    auto* scroll = new FittedScroll(form_, this);
    scroll->setObjectName(QStringLiteral("exportRows"));
    layout->addWidget(scroll, 1);
    layout->addSpacing(4);
    layout->addWidget(progress_);
    layout->addWidget(eta_);
    layout->addWidget(buttons);

    // Restore the last preset; the path is derived from it in presetChanged().
    // Looked up by name, so a preset saved under its old name ("Apple ProRes 422 HQ") comes back as it is now called.
    // (the first time: a file to share)
    const ExportPreset* lastPreset = findExportPreset(
        appSettings().contains(kSettingsPreset) ? appSettings().value(kSettingsPreset).toString().toStdString() : kSharePreset);
    if (const int i = lastPreset ? preset_->findData(QString::fromStdString(lastPreset->name)) : -1; i >= 0) preset_->setCurrentIndex(i);

    connect(preset_, &QComboBox::currentIndexChanged, this, [this] { presetChanged(); });
    connect(browse_, &QPushButton::clicked, this, [this] { browse(); });
    connect(path_, &QLineEdit::textChanged, this, [this] { updateControls(); });
    connect(captions_, &QComboBox::currentIndexChanged, this, [this] { updateControls(); });
    connect(range_, &QComboBox::currentIndexChanged, this, [this] {
        updateControls();
        updateSummary();
    });
    connect(matchSize_, &QCheckBox::toggled, this, [this, seqW, seqH](bool on) {
        if (on) {
            updatingSize_ = true;
            width_->setValue(roundEven(seqW));
            height_->setValue(roundEven(seqH));
            updatingSize_ = false;
        }
        updateControls();
        updateSummary();
    });
    connect(width_, &QSpinBox::valueChanged, this, [this](int w) { widthChanged(w); });
    connect(height_, &QSpinBox::valueChanged, this, [this](int h) { heightChanged(h); });
    connect(quality_, &QSpinBox::valueChanged, this, [this] { updateSummary(); });
    connect(hrd_, &QComboBox::currentIndexChanged, this, [this] {
        updateControls();
        updateSummary();
    });
    connect(hrdRate_, &QSpinBox::valueChanged, this, [this] { updateSummary(); });
    connect(hrdBuffer_, &QSpinBox::valueChanged, this, [this] { updateSummary(); });
    connect(color_, &QComboBox::currentIndexChanged, this, [this] {
        showChoice();
        updateSummary();
        updateControls();
    });
    connect(&watcher_, &QFutureWatcher<Result>::finished, this, [this] { exportFinished(); });

    // The last export's plain choice again, its colour with it (a file to share from an HDR sequence is Rec.709).
    if (const QString key = appSettings().value(kSettingsChoice).toString(); !key.isEmpty())
        for (const Choice& c : choices_)
            if (c.key == key && !c.preset.isEmpty() && preset_->currentData().toString() == c.preset) applyChoice(c);
    presetChanged();

    // Whatever changes in the dialog, its size and what its closed groups say follow.
    sayTimer_ = new QTimer(this);
    sayTimer_->setSingleShot(true);
    connect(sayTimer_, &QTimer::timeout, this, [this] { saySize(); });
    for (QComboBox* c : form_->findChildren<QComboBox*>()) connect(c, &QComboBox::currentIndexChanged, sayTimer_, qOverload<>(&QTimer::start));
    for (QCheckBox* c : form_->findChildren<QCheckBox*>()) connect(c, &QCheckBox::toggled, sayTimer_, qOverload<>(&QTimer::start));
    for (QSpinBox* c : form_->findChildren<QSpinBox*>()) connect(c, &QSpinBox::valueChanged, sayTimer_, qOverload<>(&QTimer::start));
    for (QDoubleSpinBox* c : form_->findChildren<QDoubleSpinBox*>()) connect(c, &QDoubleSpinBox::valueChanged, sayTimer_, qOverload<>(&QTimer::start));
    for (QLineEdit* c : form_->findChildren<QLineEdit*>()) connect(c, &QLineEdit::textChanged, sayTimer_, qOverload<>(&QTimer::start));
    saySize();
    // (as wide as its widest group, so opening one does not change its width)
    int widest = 0;
    for (const auto& [key, g] : groups_) widest = std::max(widest, g->rows()->minimumSizeHint().width());
    form_->setMinimumWidth(widest);
}

// ---- What the export is for ------------------------------------------------------------------------------------------

void ExportDialog::makeChoices(QFormLayout* top) {
    const Sequence* seq = state_ ? state_->sequence() : nullptr;
    const bool hdr = seq && sequenceColorSpace(*seq).hdr();
    auto* box = new QWidget(form_);
    box->setObjectName(QStringLiteral("exportChoices"));
    box->setAccessibleName(tr("What the export is for"));
    auto* rows = new QVBoxLayout(box);
    rows->setContentsMargins(0, 0, 0, 4);
    rows->setSpacing(3);
    const QString rec709 = hdr ? QStringLiteral("rec709") : QString();
    auto add = [&](const char* key, const QString& preset, const QString& colour, const QString& text, const QString& tip) {
        // (a preset this build does not have is not offered)
        if (!preset.isEmpty() && preset_->findData(preset) < 0) return;
        auto* b = new QRadioButton(text, box);
        b->setObjectName(QStringLiteral("exportChoice-") + QLatin1String(key));
        b->setToolTip(tip);
        rows->addWidget(b);
        choices_.push_back({QLatin1String(key), preset, colour, b});
        connect(b, &QRadioButton::clicked, this, [this, i = choices_.size() - 1] { choose(i); });
    };
    add("share", QLatin1String(kSharePreset), rec709, tr("Share it (H.264, plays everywhere)"),
        hdr ? tr("For the web, a phone or a television: H.264 in good quality, tone mapped to Rec.709") : tr("For the web, a phone or a television: H.264 in good quality"));
    add("smaller", QStringLiteral("H.265 / HEVC"), rec709, tr("Share it, smaller (H.265, about half the size)"),
        tr("As good a picture in about half the bytes; most devices of the last years play it"));
    if (hdr) add("hdr", QStringLiteral("H.265 / HEVC 10-bit"), QString(), tr("Share it in HDR (H.265, 10-bit)"), tr("The sequence's HDR colour as it is, for HDR screens"));
    add("prores", QStringLiteral("ProRes 422 HQ"), QString(), tr("Hand it over for more work (ProRes 422 HQ)"),
        tr("A large file that loses next to nothing, for another editor, a colourist or an archive"));
    add("dnxhr", QStringLiteral("DNxHR HQX (10-bit)"), QString(), tr("Hand it over for more work (DNxHR HQX)"),
        tr("A large 10-bit file that loses next to nothing, for programs that work with DNxHR"));
    add("sound", QStringLiteral("Audio - WAV 24-bit"), QString(), tr("Sound only (WAV, 24-bit)"), tr("The mix without the picture"));
    add("other", QString(), QString(), tr("Something else"), tr("Every other preset, under Format and quality"));
    top->addRow(tr("Export to:"), box);
}

void ExportDialog::applyChoice(const Choice& c) {
    if (c.preset.isEmpty()) return;
    preset_->setCurrentIndex(preset_->findData(c.preset));
    if (const Sequence* seq = state_ ? state_->sequence() : nullptr; seq && sequenceColorSpace(*seq).hdr())
        color_->setCurrentIndex(std::max(0, color_->findData(c.colour)));
}

void ExportDialog::choose(size_t index) {
    const Choice& c = choices_[index];
    if (!c.preset.isEmpty()) {
        otherAsked_ = false;
        applyChoice(c);
    } else {
        // The presets, opened and ready to be gone through; the one there was stays until another is chosen.
        otherAsked_ = true;
        for (const auto& [key, g] : groups_)
            if (key == QLatin1String("Format")) g->setOpen(true);
        preset_->setFocus(Qt::OtherFocusReason);
    }
    showChoice();
}

// Which of the plain choices the dialog's settings are, if any.
void ExportDialog::showChoice() {
    if (choices_.empty() || !color_) return;
    const Sequence* seq = state_ ? state_->sequence() : nullptr;
    const bool hdr = seq && sequenceColorSpace(*seq).hdr();
    const Choice* now = &choices_.back();
    if (!otherAsked_)
        for (const Choice& c : choices_)
            if (!c.preset.isEmpty() && preset_->currentData().toString() == c.preset && (!hdr || c.preset.startsWith(QLatin1String("Audio")) || color_->currentData().toString() == c.colour)) {
                now = &c;
                break;
            }
    now->button->setChecked(true);
    const Choice& other = choices_.back();
    other.button->setText(now == &other ? tr("Something else: %1").arg(preset_->currentText()) : tr("Something else"));
}

// ---- What it will come to --------------------------------------------------------------------------------------------

void ExportDialog::groupToggled() {
    QStringList open;
    for (const auto& [key, g] : groups_)
        if (g->isOpen()) open << key;
    appSettings().setValue(kSettingsOpen, open);
    // As tall as its rows are now, as far as the screen goes (never shorter: a dialog does not jump about).
    if (!isVisible()) return;
    QTimer::singleShot(0, this, [this] {
        const int wanted = std::min(sizeHint().height(), dialogfit::roomFor(this).height());
        if (wanted > height()) resize(width(), wanted);
    });
}

void ExportDialog::saySize() {
    const Sequence* seq = state_ ? state_->sequence() : nullptr;
    FrameTime in = 0, out = 0;
    if (!seq || !currentPreset() || !rangeFrames(in, out)) {
        length_->clear();
        fileSize_->setText(QStringLiteral("–"));
        return;
    }
    const ExportSettings s = shown(in, out);
    const ExportSize size = estimateExportSize(*seq, s);
    length_->setText(tr("%1 long").arg(clockString(qint64(size.seconds * 1000))));
    QString text = size.exact ? tr("About %1").arg(sizeWords(size.bytes, 3))
                              : (hasVideo(s) ? tr("About %1 (%2 to %3, by how much is in the pictures)") : tr("About %1 (%2 to %3, by how much is in the sound)"))
                                    .arg(sizeWords(size.bytes, 2), sizeWords(size.low, 2), sizeWords(size.high, 2));
    if (stems_->currentIndex() > 0 && hasAudio(s)) text += tr(", and its stems");
    // Whether there is room for it where it goes.
    const QString folder = QFileInfo(path_->text().trimmed()).absolutePath();
    if (folder != roomIn_) {
        roomIn_ = folder;
        const QStorageInfo disk(folder);
        roomLeft_ = disk.isValid() && disk.isReady() ? disk.bytesAvailable() : -1;
    }
    if (roomLeft_ >= 0 && double(roomLeft_) < size.high)
        text += QLatin1Char('\n') + (double(roomLeft_) < size.low ? tr("There is no room for it there: %1 is free.") : tr("There may not be room for it there: %1 is free."))
                                        .arg(sizeWords(double(roomLeft_), 2));
    fileSize_->setText(text);
    sayGroups(s);
}

// What is set in each group, beside its heading while it is closed: nothing in the export comes as a surprise.
void ExportDialog::sayGroups(const ExportSettings& s) {
    const ExportPreset* p = currentPreset();
    const bool video = hasVideo(s), audio = hasAudio(s);
    for (const auto& [key, g] : groups_) {
        QStringList said;
        auto ticked = [&](const QCheckBox* b) {
            if (b->isEnabled() && b->isChecked()) said << b->text();
        };
        auto chosen = [&](const QComboBox* b) {
            if (b->isEnabled() && !b->isHidden() && b->currentIndex() > 0) said << b->currentText();
        };
        if (key == QLatin1String("Format")) {
            said << preset_->currentText();
            if (video && !matchSize_->isChecked()) said << QStringLiteral("%1 × %2").arg(width_->value()).arg(height_->value());
            if (quality_->isEnabled() && p && quality_->value() != p->settings.crf) said << tr("quality %1").arg(quality_->value());
            chosen(rate_);
            ticked(regions_);
            ticked(filmGrain_);
            if (proResBits_->isEnabled()) said << proResBits_->currentText();
            chosen(jpegXsRate_);
        } else if (key == QLatin1String("Colour")) {
            if (video) {
                said << (color_->currentIndex() > 0 ? color_->currentText() : tr("As the sequence"));
                chosen(toneMapping_);
                ticked(hdr10Plus_);
                ticked(adaptiveHdr_);
                if (exact_->isChecked()) said << exact_->text();
            }
        } else if (key == QLatin1String("Sound")) {
            if (audio) {
                said << loudness_->currentText();
                chosen(streams_);
                ticked(described_);
                if (loudnessReport_->currentIndex() > 0) said << tr("Loudness report");
                chosen(audioOut_);
                chosen(stems_);
            }
        } else if (key == QLatin1String("Captions")) {
            chosen(captions_);
            ticked(allCaptions_);
            if (cea608_->isEnabled() && cea608_->isChecked()) said << QStringLiteral("CEA-608, CTA-708");
            if (chapters_->isEnabled() && chapters_->isChecked()) said << tr("Chapters");
        } else if (key == QLatin1String("BurnIns")) {
            if (video) {
                for (const QCheckBox* b : {burnTimecode_, burnClipName_, burnFootage_, burnKeyNumber_, burnInkNumber_, burnFrameLines_}) ticked(b);
                if (const QString t = burnText_->text().trimmed(); !t.isEmpty()) said << QStringLiteral("“%1”").arg(t);
                if (const QString f = watermark_->text().trimmed(); !f.isEmpty()) said << QFileInfo(f).fileName();
            }
        } else if (key == QLatin1String("Broadcast")) {
            chosen(mxfDelivery_);
            if (!s.startTimecode.empty()) said << QString::fromStdString(s.startTimecode);
            chosen(hrd_);
            ticked(interlaced_);
            ticked(segmentedFields_);
            ticked(bottomFieldFirst_);
            ticked(ancCaptions_);
            if (ancTeletext_->isEnabled() && ancTeletext_->isChecked()) said << tr("Teletext %1").arg(teletextPage_->value());
        } else if (key == QLatin1String("Pictures")) {
            for (const QComboBox* b : {exrCompression_, pngCompression_, pngBits_, jxlQuality_})
                if (b->isEnabled()) said << b->currentText();
        } else if (key == QLatin1String("Stereo")) {
            if (video) said << stereo_->currentText();
        } else if (key == QLatin1String("Credentials")) {
            ticked(credentials_);
        }
        g->setNote(said.join(QStringLiteral(" · ")));
    }
}

ExportDialog::~ExportDialog() {
    // The worker references this dialog (progress, cancel flag): stop it first.
    stopAndWait();
}

const ExportPreset* ExportDialog::currentPreset() const {
    const auto& presets = exportPresets();
    const int i = preset_->currentIndex();
    return i >= 0 && i < int(presets.size()) ? &presets[size_t(i)] : nullptr;
}

void ExportDialog::presetChanged() {
    const ExportPreset* p = currentPreset();
    if (!p) return;
    otherAsked_ = false;
    presetDescription_->setText(language::engine(p->description));

    const QString ext = QString::fromStdString(p->extension);
    const QString path = path_->text().trimmed();
    path_->setText(path.isEmpty() ? defaultOutputPath(ext) : withExtension(path, ext));

    if (usesCrf(p->settings.videoCodec)) {
        quality_->setMaximum(maxCrf(p->settings.videoCodec));
        quality_->setValue(p->settings.crf);
        quality_->setToolTip(p->settings.videoCodec == "liboapv"    ? tr("APV's quantiser (QP): lower values give higher quality and larger files")
                             : p->settings.videoCodec == "libvvenc" ? tr("VVC's quantiser (QP): lower values give higher quality and larger files")
                                                                    : tr("Constant rate factor: lower values give higher quality and larger files"));
    }
    updateControls();
    updateSummary();
    showChoice();
}

QString ExportDialog::defaultOutputPath(const QString& extension) const {
    QString dir = appSettings().value(kSettingsDir).toString();
    if (dir.isEmpty() || !QDir(dir).exists()) dir = QDir::homePath();

    QString base;
    if (state_) {
        const std::string& projectName = state_->project().name;
        if (!projectName.empty() && projectName != "Untitled") base = safeFileName(QString::fromStdString(projectName));
        if (base.isEmpty() && state_->sequence()) base = safeFileName(QString::fromStdString(state_->sequence()->name));
    }
    if (base.isEmpty()) base = tr("Export");
    return QDir(dir).filePath(extension.isEmpty() ? base : base + '.' + extension);
}

void ExportDialog::browse() {
    const ExportPreset* p = currentPreset();
    const QString ext = p ? QString::fromStdString(p->extension) : QString();
    const QString filter = ext.isEmpty() ? tr("All Files (*)")
                                         : tr("%1 Files (*.%2);;All Files (*)").arg(ext.toUpper(), ext);
    QString start = path_->text().trimmed();
    if (start.isEmpty()) start = defaultOutputPath(ext);

    QString chosen = exportFileName(state_, this, tr("Export To"), start, filter);
    if (chosen.isEmpty()) return;
    if (QFileInfo(chosen).suffix().isEmpty() && !ext.isEmpty()) {
        chosen += '.' + ext;  // overwrite of the new name was not confirmed by the file dialog
        confirmedPath_.clear();
    } else {
        confirmedPath_ = chosen;
    }
    path_->setText(chosen);
    appSettings().setValue(kSettingsDir, QFileInfo(chosen).absolutePath());
}

void ExportDialog::chooseSigningIdentity() {
    QSettings st = appSettings();
    const QString cert = QFileDialog::getOpenFileName(
        this, tr("Signing Certificate (the certificate chain, yours first)"), st.value("credentials/certificate").toString(),
        tr("Certificates (*.pem *.crt *.cer);;All Files (*)"));
    if (cert.isEmpty()) return;
    const QString key = QFileDialog::getOpenFileName(this, tr("Its Private Key"), QFileInfo(cert).absolutePath(),
                                                     tr("Private Keys (*.pem *.key);;All Files (*)"));
    if (key.isEmpty()) return;
    std::string why;
    if (!checkCredentialSigner({cert.toStdString(), key.toStdString(), {}}, &why)) {
        QMessageBox::warning(this, tr("Signing Certificate"),
                             tr("This certificate and key cannot sign Content Credentials: %1\n\nThe certificate must be issued "
                                "by a certificate authority (not signed by itself), for digital signatures with e-mail "
                                "protection or document signing use.")
                                 .arg(QString::fromStdString(why)));
        return;
    }
    st.setValue("credentials/certificate", cert);
    st.setValue("credentials/key", key);
    credentials_->setChecked(true);
    showSigningIdentity();
}

void ExportDialog::showSigningIdentity() {
    const QString cert = appSettings().value("credentials/certificate").toString();
    credentialIdentity_->setText(cert.isEmpty() ? tr("Choose Certificate…") : QFileInfo(cert).fileName());
    credentialIdentity_->setToolTip(cert.isEmpty() ? tr("The certificate and private key you sign with")
                                                   : tr("Signs with %1 (click to choose another)").arg(QDir::toNativeSeparators(cert)));
    if (exportButton_) updateControls();  // (built: the constructor's own call comes once every control is)
}

void ExportDialog::widthChanged(int w) {
    const Sequence* seq = state_ ? state_->sequence() : nullptr;
    if (!updatingSize_ && seq && seq->width > 0) {
        updatingSize_ = true;
        height_->setValue(roundEven(double(w) * seq->height / seq->width));
        updatingSize_ = false;
    }
    updateSummary();
}

void ExportDialog::heightChanged(int h) {
    const Sequence* seq = state_ ? state_->sequence() : nullptr;
    if (!updatingSize_ && seq && seq->height > 0) {
        updatingSize_ = true;
        width_->setValue(roundEven(double(h) * seq->width / seq->height));
        updatingSize_ = false;
    }
    updateSummary();
}

bool ExportDialog::rangeIsInOut() const { return range_->isEnabled() && range_->currentIndex() == 1; }

bool ExportDialog::rangeFrames(FrameTime& in, FrameTime& out) const {
    const Sequence* seq = state_ ? state_->sequence() : nullptr;
    in = 0;
    out = seq ? seq->duration() : 0;
    if (seq && rangeIsInOut()) {
        // In / Out marks are inclusive; the export range end is exclusive.
        if (seq->inPoint >= 0) in = seq->inPoint;
        if (seq->outPoint >= 0) out = seq->outPoint + 1;
    }
    return out > in;
}

void ExportDialog::editAs11Metadata() {
    QDialog d(this);
    d.setWindowTitle(tr("AS-11 Metadata"));
    d.setObjectName(QStringLiteral("as11MetadataDialog"));
    auto* layout = new QVBoxLayout(&d);
    auto* help = new QLabel(tr("One property a line, as Name=value, by the names AS-11 and the DPP give them. What is left out "
                               "comes from the sequence: its name as the titles, the languages, captions, loudness standard, "
                               "the line-up and clock from markers named Line-up and Clock, and the parts from markers with a "
                               "duration named Part 1, Part 2... The DPP also needs ProductionNumber, Synopsis, Originator, "
                               "ContactEmail and ContactTelephoneNumber."),
                            &d);
    help->setWordWrap(true);
    layout->addWidget(help);
    auto* edit = new QPlainTextEdit(&d);
    edit->setObjectName(QStringLiteral("as11MetadataText"));
    QString text = as11Text_;
    if (text.trimmed().isEmpty()) {
        // A start: the DPP's properties that have no default, then the titles.
        for (const char* k : {"SeriesTitle", "ProgrammeTitle", "EpisodeTitleNumber", "ProductionNumber", "Synopsis", "Originator",
                              "ContactEmail", "ContactTelephoneNumber"})
            text += QString::fromLatin1(k) + QStringLiteral("=\n");
    }
    edit->setPlainText(text);
    QStringList names;
    for (const std::string& n : as11CoreProperties()) names << QString::fromStdString(n);
    for (const std::string& n : ukDppProperties()) names << QString::fromStdString(n);
    edit->setToolTip(names.join(QStringLiteral(", ")));
    layout->addWidget(edit, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
    connect(buttons, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    layout->addWidget(buttons);
    d.resize(560, 420);
    if (d.exec() != QDialog::Accepted) return;
    // Lines with nothing after the = are left out (their defaults apply).
    QStringList kept;
    for (const QString& line : edit->toPlainText().split(QLatin1Char('\n'))) {
        const int eq = line.indexOf(QLatin1Char('='));
        if (line.trimmed().isEmpty()) continue;
        if (eq > 0 && line.mid(eq + 1).trimmed().isEmpty()) continue;
        kept << line.trimmed();
    }
    as11Text_ = kept.join(QLatin1Char('\n'));
}

void ExportDialog::updateControls() {
    const ExportPreset* p = currentPreset();
    const bool video = p && hasVideo(p->settings);
    matchSize_->setEnabled(video);
    if (rate_) {
        rate_->setEnabled(video && p->settings.videoCodec != "gif");
        ratePitch_->setEnabled(rate_->isEnabled() && rate_->currentData().toString().startsWith(QLatin1String("speed|")));
    }
    width_->setEnabled(video && !matchSize_->isChecked());
    height_->setEnabled(video && !matchSize_->isChecked());
    color_->setEnabled(video);
    // (with a rate change or Content Credentials too: the parameters go in after the one and before the other)
    filmGrain_->setEnabled(video && (p->settings.videoCodec == "libsvtav1" || p->settings.videoCodec == "libaom-av1" || p->settings.videoCodec == "librav1e"));
    filmGrainProfile_->setEnabled(filmGrain_->isEnabled() && filmGrain_->isChecked());
    regions_->setEnabled(video && encoderTakesRegions(p->settings.videoCodec));
    {
        const bool on = regions_->isEnabled() && regions_->isChecked();
        for (QCheckBox* b : {regionFaces_, regionMasks_, regionBox_}) b->setEnabled(on);
        for (QDoubleSpinBox* e : regionBoxEdges_) e->setEnabled(on && regionBox_->isChecked());
        regionStrength_->setEnabled(on);
    }
    {
        // HDR10+ is HDR10's: PQ output only.
        const Sequence* sq = state_ ? state_->sequence() : nullptr;
        const ColorSpace* chosen = findColorSpace(color_->currentData().toString().toStdString());
        const ColorSpace* out = chosen ? chosen : sq ? &sequenceColorSpace(*sq) : nullptr;
        const std::string vc = p ? p->settings.videoCodec : std::string();
        hdr10Plus_->setEnabled(video && out && out->transfer == Transfer::Pq && vc != "exr" && vc != "gif" && vc != "jxl");
        toneMapping_->setEnabled(video && sq && out && !out->hdr() && !out->sceneReferred && sequenceColorSpace(*sq).hdr() &&
                                 !sceneReferredWorking(*sq) && vc != "exr");
        adaptiveHdr_->setEnabled(video && out && out->hdr() && vc != "exr" && vc != "gif" && vc != "jxl");
        exrCompression_->setEnabled(video && vc == "exr" && exrAvailable());
        pngCompression_->setEnabled(video && vc == "png");
        pngBits_->setEnabled(pngCompression_->isEnabled());
        jxlQuality_->setEnabled(video && vc == "jxl" && jxlAvailable());
        jxlDepth_->setEnabled(jxlQuality_->isEnabled());
        jpegXsRate_->setEnabled(video && vc == "jpegxs" && jpegXsAvailable());
        jxlPremultiplied_->setEnabled(jxlQuality_->isEnabled() && p->settings.alpha && jxlWritesPremultiplied());
    }
    loudness_->setEnabled(p && hasAudio(p->settings));
    loudnessReport_->setEnabled(p && hasAudio(p->settings));
    {
        // A stated HRD: x264's and x265's (not AVC-Intra, whose rate its class fixes). At a constant rate the bits are
        // the rate's, so the quality setting does not apply.
        const bool states = p && statesHrd(p->settings);
        const QString mode = states ? hrd_->currentData().toString() : QString();
        hrd_->setEnabled(states);
        // (MPEG-2 always states a VBV: without one set, XDCAM HD422's)
        const bool mpeg2 = p && p->settings.videoCodec == "mpeg2video";
        hrd_->setItemText(0, mpeg2 ? tr("XDCAM HD422's own") : tr("Not stated"));
        hrdBuffer_->setSpecialValueText(mpeg2 ? tr("XDCAM HD422's buffer") : tr("A second's buffer"));
        hrdRate_->setEnabled(!mode.isEmpty());
        hrdBuffer_->setEnabled(!mode.isEmpty());
        quality_->setEnabled(p && usesCrf(p->settings.videoCodec) && mode != QLatin1String("cbr"));
    }
    const Sequence* seq = state_ ? state_->sequence() : nullptr;
    const CaptionTrack* ct = seq ? captionTrackFor(*seq) : nullptr;
    captions_->setEnabled(video && ct && !ct->captions.empty());
    captions_->setToolTip(captions_->isEnabled() ? tr("Uses the caption track \"%1\"").arg(QString::fromStdString(ct->name))
                                                 : tr("Add a visible caption track (Captions panel) to export captions"));
    allCaptions_->setEnabled(captions_->isEnabled() && (captions_->currentData().toInt() & 2) && seq && seq->captionTracks.size() > 1);
    {
        const std::string vc = p ? p->settings.videoCodec : std::string();
        const bool avc = vc == "libx264" || vc == "libx265" || vc == "hw_h264" || vc == "hw_hevc";
        cea608_->setEnabled(video && ct && !ct->captions.empty() && avc);
    }
    {
        const QString e = p ? QString::fromStdString(p->extension).toLower() : QString();
        const bool container = e == QLatin1String("mp4") || e == QLatin1String("mov") || e == QLatin1String("mkv") || e == QLatin1String("mxf");
        streams_->setEnabled(p && hasAudio(p->settings) && container && p->settings.videoCodec != "av2");
        described_->setEnabled(p && hasAudio(p->settings) && container && p->settings.videoCodec != "av2" && state_ &&
                               state_->sequence() && hasDescriptionClips(*state_->sequence()));
    }
    const QString ext = p ? QString::fromStdString(p->extension).toLower() : QString();
    const bool chapterFile = ext == QLatin1String("mp4") || ext == QLatin1String("mov") || ext == QLatin1String("m4v") ||
                             ext == QLatin1String("mkv") || ext == QLatin1String("webm");
    const bool anyChapters = seq && std::any_of(seq->markers.begin(), seq->markers.end(), [](const Marker& m) { return m.chapter; });
    chapters_->setEnabled(chapterFile && anyChapters && (!p || p->settings.videoCodec != "av2"));  // (AV2's own MP4 writer has none)
    startTc_->setEnabled(ext == QLatin1String("mxf") || ext == QLatin1String("mov"));
    {
        // The deliveries the preset's codec can make: RDD 9 and X8 for MPEG-2 HD, the DPP's and X2 for AVC-Intra.
        const std::string vc = p ? p->settings.videoCodec : std::string();
        const bool mpeg2 = vc == "mpeg2video", avci = vc == "libx264" && p && p->settings.profile == "avci100";
        const QString was = mxfDelivery_->currentData().toString();
        QList<QPair<QString, QString>> items = {{tr("OP1a as encoded"), QString()}};
        if (mpeg2) items += {{tr("RDD 9 (MPEG-2 HD 4:2:2)"), QStringLiteral("rdd9")}, {tr("AS-11 X8 (NABA, MPEG-2 HD)"), QStringLiteral("as11-x8")}};
        if (avci) items += {{tr("AS-11 UK DPP HD (1080i25)"), QStringLiteral("as11-dpp")}, {tr("AS-11 X2 (AVC-Intra HD)"), QStringLiteral("as11-x2")}};
        bool same = mxfDelivery_->count() == items.size();
        for (int i = 0; same && i < items.size(); ++i) same = mxfDelivery_->itemData(i).toString() == items[i].second;
        if (!same) {
            const QSignalBlocker block(mxfDelivery_);
            mxfDelivery_->clear();
            for (const auto& [label, key] : items) mxfDelivery_->addItem(label, key);
            const QString wanted = was.isEmpty() && !initialisedMxf_ ? appSettings().value("export/mxfDelivery").toString() : was;
            mxfDelivery_->setCurrentIndex(std::max(0, mxfDelivery_->findData(wanted)));
            initialisedMxf_ = true;
        }
        const bool deliverable = ext == QLatin1String("mxf") && (mpeg2 || avci) && broadcastMxfAvailable();
        mxfDelivery_->setEnabled(deliverable);
        const QString d = deliverable ? mxfDelivery_->currentData().toString() : QString();
        as11Metadata_->setEnabled(d.startsWith(QLatin1String("as11")));
        const bool anyCaptions = ct && !ct->captions.empty();
        ancCaptions_->setEnabled(!d.isEmpty() && anyCaptions);
        ancTeletext_->setEnabled(!d.isEmpty() && anyCaptions);
        teletextPage_->setEnabled(ancTeletext_->isEnabled());
        if (!mxfDelivery_->isEnabled())
            mxfDelivery_->setToolTip(!broadcastMxfAvailable() ? tr("This build of Montage has no broadcast MXF writer (bmx)")
                                                               : tr("For the MPEG-2 HD and AVC-Intra 100 MXF presets"));
        // The DPP's HD is 1080i: coded interlaced whatever the box says.
        // (pulldown into fields is interlaced anyway)
        // (pulldown into fields: 29.97 or 30, not 59.94 or 60)
        const QStringList r = rate_->currentData().toString().split(QLatin1Char('|'));
        const QStringList nd = r.size() == 3 ? r[1].split(QLatin1Char('/')) : QStringList{};
        const bool fields = r.size() == 3 && r[0] == QLatin1String("pulldown") && nd.size() == 2 && nd[1].toDouble() > 0 &&
                            nd[0].toDouble() / nd[1].toDouble() < 40;
        interlaced_->setEnabled(video && (vc == "mpeg2video" || vc == "libx264" || vc == "prores_ks" || vc == "ffv1") && d != "as11-dpp" && !fields);
        if (segmentedFields_) segmentedFields_->setEnabled((interlaced_->isEnabled() && interlaced_->isChecked()) || (video && d == "as11-dpp"));
        if (bottomFieldFirst_) bottomFieldFirst_->setEnabled((interlaced_->isEnabled() && interlaced_->isChecked()) || (video && fields));
        if (proResBits_) proResBits_->setEnabled(video && p && vc == "prores_ks" && p->settings.profile.rfind("4444", 0) == 0);
    }
    if (credentials_) {
        ExportSettings would = p ? p->settings : ExportSettings{};
        would.path = ("x." + ext).toStdString();
        const bool can = contentCredentialsAvailable() && p && exportCarriesCredentials(would);
        credentials_->setEnabled(can);
        credentials_->setToolTip(!contentCredentialsAvailable() ? tr("This build of Montage cannot sign (no C2PA library)")
                                 : !can ? tr("Content Credentials cannot go in %1 exports").arg(ext.toUpper())
                                        : tr("A signed record in the file of who made it, with what, and each AI model that "
                                             "generated or changed it, with the credentials its sources carried; checked at "
                                             "contentcredentials.org/verify."));
        // Ticked but not possible here: said, so the export is not taken for signed.
        credentials_->setText(can || !credentials_->isChecked() ? tr("Sign with Content Credentials")
                                                                : tr("Sign with Content Credentials (not possible here: exported unsigned)"));
        credentialIdentity_->setEnabled(can);
        aiTraining_->setEnabled(can && credentials_->isChecked());
        redactCredentials_->setEnabled(can && credentials_->isChecked());
    }
    const QString vc = p ? QString::fromStdString(p->settings.videoCodec) : QString();
    const bool intra = vc == "prores_ks" || vc == "dnxhd";
    const bool longGop = vc == "libx264" || vc == "libx265" || vc == "mpeg2video" || vc == "libsvtav1" || vc == "libvpx-vp9";
    smart_->setEnabled(intra || longGop);
    smart_->setToolTip(intra ? tr("Frames that are one untouched clip already in this ProRes or DNxHR flavour, size and rate are copied from "
                                  "the source instead of being encoded again: faster, and exactly the original pictures")
                       : longGop ? tr("Untouched footage already coded as this export is (H.264, HEVC, AV1, VP9 or XDCAM's MPEG-2 at this "
                                      "size, rate and sampling) is copied a GOP at a time; only the GOPs around edits, effects and titles "
                                      "are encoded again")
                                 : tr("Smart rendering works with ProRes, DNxHR, H.264, HEVC, AV1, VP9 and XDCAM HD422"));
    chapters_->setToolTip(!chapterFile ? tr("Chapters can be written into MP4, MOV and MKV files")
                          : anyChapters ? tr("Players and YouTube show the chapter markers as chapters")
                                        : tr("Add chapter markers (Sequence > Add Chapter Marker) to export chapters"));

    FrameTime in = 0, out = 0;
    const bool canExport = p && state_ && state_->sequence() && rangeFrames(in, out) && !path_->text().trimmed().isEmpty();
    exportButton_->setEnabled(exporting_ ? !cancel_.load() : canExport);
    queueButton_->setEnabled(!exporting_ && canExport);
}

void ExportDialog::setQueue(RenderQueue* queue) {
    queue_ = queue;
    queueButton_->setVisible(queue != nullptr);
}

void ExportDialog::updateSummary() {
    const Sequence* seq = state_ ? state_->sequence() : nullptr;
    const ExportPreset* p = currentPreset();
    if (!seq || !p) {
        summary_->setText(tr("No sequence is open."));
        return;
    }
    const ExportSettings& s = p->settings;
    QStringList lines;

    if (hasVideo(s)) {
        int w = matchSize_->isChecked() ? seq->width : width_->value();
        int h = matchSize_->isChecked() ? seq->height : height_->value();
        StereoView view = StereoView::Left;
        if (seq->stereo3d) {
            stereoViewFromName(stereo_->currentData().toString().toStdString(), view);
            int across = 1, down = 1;
            stereoPacking(view, across, down);
            w *= across, h *= down;
        }
        QString line = tr("Video: %1 (%2), %3 × %4, %5 fps")
                           .arg(videoCodecName(s), QString::fromStdString(s.videoCodec))
                           .arg(w)
                           .arg(h)
                           .arg(fpsLabel(seq->fps));
        const QString hrdMode = statesHrd(s) ? hrd_->currentData().toString() : QString();
        if (usesCrf(s.videoCodec) && hrdMode != QLatin1String("cbr"))
            line += (s.videoCodec == "liboapv" || s.videoCodec == "libvvenc" ? tr(", QP %1") : tr(", CRF %1")).arg(quality_->value());
        if (s.videoCodec == "mpeg2video") {
            // The VBV its sequence headers will state, as they count it (exportMpeg2Vbv).
            ExportSettings stated = s;
            stated.hrd = hrdMode.toStdString();
            stated.vbvMaxrate = int64_t(hrdRate_->value()) * 1000;
            stated.vbvBuffer = int64_t(hrdBuffer_->value()) * 1000;
            const Mpeg2Vbv vbv = exportMpeg2Vbv(stated);
            const QString rate = QString::number(double(vbv.rate) / 1000, 'f', vbv.rate % 1000 ? 1 : 0);
            const QString buffer = QString::number(double(vbv.buffer) / 1000, 'f', 0);
            if (!vbv.valid) line += tr(", a VBV buffer MPEG-2 cannot state at this rate (16 to %1 kbit)").arg(vbv.most / 1000);
            else
                line += (vbv.cbr ? tr(", a constant %1 kbit/s with its VBV stated (%2 kbit)") : tr(", no more than %1 kbit/s with its VBV stated (%2 kbit)"))
                            .arg(rate, buffer);
        } else if (!hrdMode.isEmpty() && s.videoCodec == "libaom-av1") {
            // (AV1's decoder model states the level's buffer: the rate is the one asked)
            line += (hrdMode == QLatin1String("cbr") ? tr(", a constant %1 kbit/s with its decoder model stated")
                                                     : tr(", no more than %1 kbit/s with its decoder model stated"))
                        .arg(hrdRate_->value());
        } else if (!hrdMode.isEmpty()) {
            const int buffer = hrdBuffer_->value() > 0 ? hrdBuffer_->value() : hrdRate_->value();
            line += (hrdMode == QLatin1String("cbr") ? tr(", a constant %1 kbit/s with its buffer model stated (%2 kbit)")
                                                     : tr(", no more than %1 kbit/s with its buffer model stated (%2 kbit)"))
                        .arg(hrdRate_->value())
                        .arg(buffer);
        }
        // (AV2's ISO BMFF binding is not final: a player may read its MP4 differently later; IVF and OBU are settled)
        if (s.videoCodec == "av2") {
            const QString suffix = QFileInfo(path_->text()).suffix().toLower();
            if (suffix != QLatin1String("ivf") && suffix != QLatin1String("obu"))
                line += tr(" (in MP4 by AV2's draft binding, which may still change: name the file .ivf or .obu for a settled form, without sound)");
        }
        if (s.alpha && !seq->stereo3d) line += tr(", with alpha");
        if (seq->stereo3d) line += ", " + stereo_->currentText();
        if (seq->stereo3d && stereo_->currentData().toString() == QLatin1String("mv") && s.videoCodec != "libx265" && s.videoCodec != "hw_hevc")
            line += tr(" (choose H.265: spatial video is MV-HEVC)");
        const ColorSpace* out = findColorSpace(color_->currentData().toString().toStdString());
        const ColorSpace& space = out ? *out : sequenceColorSpace(*seq);
        line += ", " + language::engine(space.label);
        if (&space != &sequenceColorSpace(*seq) && sequenceColorSpace(*seq).hdr() && !space.hdr()) line += tr(" (tone mapped)");
        lines << line;
        // FFmpeg writes stereo and spherical metadata into MP4 and Matroska only.
        const bool packed = seq->stereo3d && view != StereoView::Left && view != StereoView::Right && view != StereoView::Anaglyph;
        if ((packed || seq->spherical) && p->extension == "mov")
            lines << tr("MOV keeps no 3D or 360° metadata: choose MP4 or MKV for players and YouTube to recognise it");
    } else {
        lines << tr("Video: none");
    }

    const bool av2Bare = s.videoCodec == "av2" && av2ContainerForPath(path_->text().toStdString()) != Av2Container::Mp4;  // (no sound)
    if (hasAudio(s) && !av2Bare) {
        int rate = s.sampleRate > 0 ? s.sampleRate : seq->sampleRate;
        if (s.audioCodec == "libopus") rate = 48000;  // Opus always encodes at 48 kHz
        // The mix's layout: stereo when folded, else the sequence's, or what the codec can carry of it (an immersive mix
        // in AAC folds its heights into 7.1).
        const bool fold = audioOut_ && !audioOut_->isHidden() && audioOut_->currentIndex() == 1;
        const std::string layout = fold                      ? std::string("stereo")
                                   : s.monoAudioTracks > 0 ? seq->audioLayout
                                                           : exportAudioLayout(seq->audioLayout, s.audioCodec);
        QString line = tr("Audio: %1, %2 kHz %3").arg(audioCodecName(s), QString::number(rate / 1000.0, 'g', 4), QString::fromStdString(layout));
        if (!fold && layout != seq->audioLayout)
            line += tr(" (%1 cannot carry %2: the mix folds down; WAV, MOV with PCM, or File › Export Immersive Master keep "
                       "every channel)")
                        .arg(audioCodecName(s), QString::fromStdString(seq->audioLayout));
        lines << line;
    } else {
        lines << tr("Audio: none");
    }

    FrameTime in = 0, out = 0;
    if (rangeFrames(in, out)) {
        const FrameTime frames = out - in;
        lines << tr("Range: %1 to %2")
                     .arg(QString::fromStdString(formatTimecode(in, seq->fps)),
                          QString::fromStdString(formatTimecode(out, seq->fps)));
        lines << tr("Frames: %1, duration %2")
                     .arg(frames)
                     .arg(QString::fromStdString(formatTimecode(frames, seq->fps)));
    } else {
        lines << tr("Nothing to export: the range is empty.");
    }
    summary_->setText(lines.join('\n'));
}

// The regions ticked to be coded finer, whether or not this export codes them so.
std::vector<CodingRegion> ExportDialog::markedRegions() const {
    std::vector<CodingRegion> regions;
    const double strength = regionStrength_->value() / 100.0;
    auto with = [&](const char* kind) {
        CodingRegion r;
        r.kind = kind, r.strength = strength;
        return r;
    };
    if (regionFaces_->isChecked()) regions.push_back(with("faces"));
    if (regionMasks_->isChecked()) regions.push_back(with("mask"));
    if (regionBox_->isChecked()) {
        CodingRegion r = with("box");
        r.x = regionBoxEdges_[0]->value() / 100, r.y = regionBoxEdges_[1]->value() / 100;
        r.w = std::min(regionBoxEdges_[2]->value() / 100, 1 - r.x), r.h = std::min(regionBoxEdges_[3]->value() / 100, 1 - r.y);
        if (r.w > 0 && r.h > 0) regions.push_back(r);
    }
    return regions;
}

// The settings the dialog shows, for a range of its sequence: nothing is checked, asked or remembered here.
ExportSettings ExportDialog::shown(FrameTime in, FrameTime out) const {
    const ExportPreset* p = currentPreset();
    if (!p) return {};
    ExportSettings s = p->settings;
    s.path = path_->text().trimmed().toStdString();
    if (hasVideo(s) && !matchSize_->isChecked()) {
        s.width = width_->value();
        s.height = height_->value();
    }
    if (usesCrf(s.videoCodec)) s.crf = quality_->value();
    if (statesHrd(s)) {
        // The stated HRD: its rate and buffer (0: a second at the rate). At a constant rate the rate is the bit rate.
        // (Not stated here, a preset that states one itself keeps its own.)
        if (const std::string mode = hrd_->currentData().toString().toStdString(); !mode.empty()) {
            s.hrd = mode;
            s.vbvMaxrate = int64_t(hrdRate_->value()) * 1000;
            s.vbvBuffer = int64_t(hrdBuffer_->value()) * 1000;
        }
    }
    if (s.videoCodec == "av2" && av2ContainerForPath(s.path) != Av2Container::Mp4) s.audioCodec = "none";  // (IVF and OBU hold no sound)
    if (s.videoCodec == "jpegxs" && jxsContainerForPath(s.path) != JxsContainer::Mxf) s.audioCodec = "none";  // (nor do raw codestreams)
    if (captions_->isEnabled()) {
        const int mode = captions_->currentData().toInt();
        s.burnInCaptions = mode & 1;
        s.embedCaptions = mode & 2;
        s.captionImages = mode & 4 ? "pgs" : mode & 8 ? "dvb" : "";
    }
    if (allCaptions_->isEnabled() && allCaptions_->isChecked() && state_->sequence())
        for (const CaptionTrack& t : state_->sequence()->captionTracks)
            if (t.name != kDescriptionTrackName) s.extraCaptions.push_back(t.id);  // descriptions are spoken, not subtitles
    s.cea608 = cea608_->isEnabled() && cea608_->isChecked();
    s.filmGrain = filmGrain_->isEnabled() && filmGrain_->isChecked() ? filmGrainProfile_->currentData().toString().toStdString() : "";
    // (a name: the profile's text, so the job renders the grain chosen whatever is saved later)
    if (!s.filmGrain.empty() && !resolveFilmGrainSetting(state_->project(), s.filmGrain)) s.filmGrain = "measure";
    if (regions_->isEnabled() && regions_->isChecked()) s.regions = markedRegions();
    s.hdr10Plus = hdr10Plus_->isEnabled() && hdr10Plus_->isChecked();
    s.adaptiveHdr = adaptiveHdr_->isEnabled() && adaptiveHdr_->isChecked();
    if (exrCompression_->isEnabled()) {
        const std::string c = exrCompression_->currentData().toString().toStdString();
        s.exrCompression = c == "zip" ? std::string() : c;  // (ZIP: FFmpeg's writer, as before)
    }
    if (pngCompression_->isEnabled()) {
        s.pngCompression = pngCompression_->currentData().toInt();
        s.pngBits = pngBits_->currentData().toInt();
    }
    if (jxlQuality_->isEnabled()) {
        s.jxlDistance = jxlQuality_->currentData().toDouble();
        s.jxlDepth = jxlDepth_->currentData().toString().toStdString();
    }
    if (jpegXsRate_->isEnabled()) {
        if (const double bpp = jpegXsRate_->currentData().toDouble(); bpp > 0) s.jpegXsBpp = bpp;
        else if (bpp < 0) s.jpegXsLossless = true;
    }
    if (jxlPremultiplied_->isEnabled()) {
        s.jxlPremultiplied = jxlPremultiplied_->isChecked();
    }
    if (streams_->isEnabled() && streams_->currentIndex() > 0 && state_->sequence()) {
        const int index = streams_->currentIndex();
        s.extraAudio = stemStreams(*state_->sequence(), index == 1 ? StemsByRole : index == 3 ? StemsDialogueAndME : StemsByTrack);
        s.audioName = "Mix";
        if (!state_->sequence()->captionTracks.empty()) s.audioLanguage = state_->sequence()->captionTracks.front().language;
    }
    s.describedStream = described_->isEnabled() && described_->isChecked();
    s.chapters = chapters_->isChecked() && s.videoCodec != "av2";  // (AVM's writer makes no chapters)
    if (startTc_->isEnabled() && !startTc_->text().trimmed().isEmpty() && state_->sequence()) {
        FrameTime t = 0;
        // (in the delivered rate's frames)
        Rational fps = state_->sequence()->fps;
        if (const QStringList r = rate_->currentData().toString().split(QLatin1Char('|')); rate_->isEnabled() && r.size() == 3)
            if (const QStringList nd = r[1].split(QLatin1Char('/')); nd.size() == 2 && nd[0].toInt() > 0 && nd[1].toInt() > 0)
                fps = Rational{nd[0].toInt(), nd[1].toInt()};
        if (parseTimecode(startTc_->text().trimmed().toStdString(), fps, t) && t >= 0) s.startTimecode = formatTimecode(t, fps);
    }
    s.interlaced = interlaced_->isEnabled() && interlaced_->isChecked();
    s.segmentedFields = segmentedFields_->isEnabled() && segmentedFields_->isChecked();
    s.bottomFieldFirst = bottomFieldFirst_->isEnabled() && bottomFieldFirst_->isChecked();
    if (proResBits_->isEnabled()) {
        // (4:4:4 Y'CbCr at the depth chosen, with alpha where the preset keeps it: 12 bits is Montage's own encoder)
        const int bits = proResBits_->currentData().toInt();
        s.pixFmt = std::string(s.alpha ? "yuva444p" : "yuv444p") + (bits == 10 ? "10le" : "12le");
    }
    if (const QStringList r = rate_->currentData().toString().split(QLatin1Char('|')); rate_->isEnabled() && r.size() == 3) {
        s.rateChange = r[0].toStdString();
        const QStringList nd = r[1].split(QLatin1Char('/'));
        if (nd.size() == 2) s.rate = Rational{nd[0].toInt(), nd[1].toInt()};
        if (!r[2].isEmpty()) s.cadence = r[2].toStdString();
        s.rateKeepPitch = ratePitch_->isChecked();
    }
    if (mxfDelivery_->isEnabled()) {
        s.mxfDelivery = mxfDelivery_->currentData().toString().toStdString();
        if (s.mxfDelivery.rfind("as11", 0) == 0)
            for (const QString& line : as11Text_.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) s.as11Metadata.push_back(line.trimmed().toStdString());
        s.ancCaptions = ancCaptions_->isEnabled() && ancCaptions_->isChecked();
        s.ancTeletext = ancTeletext_->isEnabled() && ancTeletext_->isChecked();
        s.teletextPage = teletextPage_->value();
    }
    s.smartRender = smart_->isChecked();
    s.exactYcbcr = exact_->isChecked();
    if (hasVideo(s)) s.colorSpace = color_->currentData().toString().toStdString();
    if (hasVideo(s) && toneMapping_->isEnabled()) s.toneMapping = toneMapping_->currentData().toString().toStdString();
    if (hasVideo(s) && state_->sequence() && state_->sequence()->stereo3d) {
        s.stereo = stereo_->currentData().toString().toStdString();
        s.spatialBaseline = spatialBaseline_->value();
        s.spatialFieldOfView = spatialFov_->value();
    }
    if (hasAudio(s) && loudness_->currentIndex() > 0) {
        const QPointF target = loudness_->currentData().toPointF();
        s.loudnessTarget = target.x();
        s.peakCeiling = target.y();
        s.dialogueGated = loudness_->currentData(Qt::UserRole + 1).toBool();
    }
    if (hasAudio(s) && loudnessReport_->currentIndex() > 0) {
        s.loudnessReport = true;
        s.leqmLimit = loudnessReport_->currentData().toDouble();
    }
    if (hasAudio(s)) s.downmixStereo = !audioOut_->isHidden() && audioOut_->currentIndex() == 1;
    if (hasVideo(s)) {
        s.burnIn.timecode = burnTimecode_->isChecked();
        s.burnIn.clipName = burnClipName_->isChecked();
        s.burnIn.footage = burnFootage_->isChecked();
        s.burnIn.keyNumber = burnKeyNumber_->isChecked();
        s.burnIn.inkNumber = burnInkNumber_->isChecked();
        s.burnIn.frameLines = burnFrameLines_->isChecked();
        s.burnIn.text = burnText_->text().trimmed().toStdString();
        s.burnIn.corner = burnCorner_->currentIndex();
        s.burnIn.watermark = watermark_->text().trimmed().toStdString();
        s.burnIn.watermarkCorner = watermarkCorner_->currentIndex();
    }
    if (rangeIsInOut()) {
        s.in = in;
        s.out = out;
    }
    return s;
}

// The dialog's choices, for the next time it opens.
void ExportDialog::remember(const ExportSettings& s) {
    QSettings settings = appSettings();
    if (statesHrd(s)) {
        settings.setValue("export/hrd", hrd_->currentData().toString());
        settings.setValue("export/hrdRate", hrdRate_->value());
        settings.setValue("export/hrdBuffer", hrdBuffer_->value());
    }
    settings.setValue("export/captions", captions_->currentIndex());
    settings.setValue("export/allCaptions", allCaptions_->isChecked());
    settings.setValue("export/cea608", cea608_->isChecked());
    settings.setValue("export/filmGrain", filmGrain_->isChecked());
    settings.setValue("export/filmGrainProfile", filmGrainProfile_->currentData().toString());
    settings.setValue("export/regionsOn", regions_->isChecked());
    settings.setValue("export/regions", QString::fromStdString(codingRegionsToJson(markedRegions())));
    settings.setValue("export/hdr10Plus", hdr10Plus_->isChecked());
    settings.setValue("export/adaptiveHdr", adaptiveHdr_->isChecked());
    // (what does not apply to this preset stays as it was left)
    if (exrCompression_->isEnabled()) settings.setValue("export/exrCompression", exrCompression_->currentData());
    if (pngCompression_->isEnabled()) {
        settings.setValue("export/pngCompression", s.pngCompression);
        settings.setValue("export/pngBits", s.pngBits);
    }
    if (jxlQuality_->isEnabled()) {
        settings.setValue("export/jxlDistance", s.jxlDistance);
        settings.setValue("export/jxlDepth", jxlDepth_->currentData());
    }
    if (jpegXsRate_->isEnabled()) settings.setValue("export/jpegXsBpp", jpegXsRate_->currentData());
    if (jxlPremultiplied_->isEnabled()) settings.setValue("export/jxlPremultiplied", s.jxlPremultiplied);
    settings.setValue("export/audioStreams", streams_->currentIndex());
    settings.setValue("export/described", described_->isChecked());
    settings.setValue("export/chapters", chapters_->isChecked());
    settings.setValue("export/startTimecode", startTc_->text().trimmed());
    settings.setValue("export/interlaced", interlaced_->isChecked());
    settings.setValue("export/segmentedFields", segmentedFields_->isChecked());
    settings.setValue("export/bottomFieldFirst", bottomFieldFirst_->isChecked());
    if (proResBits_->isEnabled()) settings.setValue("export/proResBits", proResBits_->currentData().toInt());
    settings.setValue("export/ratePitch", ratePitch_->isChecked());
    if (mxfDelivery_->isEnabled()) settings.setValue("export/mxfDelivery", mxfDelivery_->currentData());
    settings.setValue("export/ancCaptions", ancCaptions_->isChecked());
    settings.setValue("export/ancTeletext", ancTeletext_->isChecked());
    settings.setValue("export/teletextPage", teletextPage_->value());
    settings.setValue("export/as11Metadata", as11Text_);
    settings.setValue("export/smartRender", smart_->isChecked());
    settings.setValue("export/exactYcbcr", exact_->isChecked());
    if (hasVideo(s) && state_->sequence() && state_->sequence()->stereo3d) {
        settings.setValue("export/stereo", stereo_->currentData().toString());
        settings.setValue("export/spatialBaseline", spatialBaseline_->value());
        settings.setValue("export/spatialFov", spatialFov_->value());
    }
    settings.setValue("export/loudness", loudness_->currentIndex());
    settings.setValue("export/loudnessReport", loudnessReport_->currentIndex());
    settings.setValue("export/burnTimecode", burnTimecode_->isChecked());
    settings.setValue("export/burnClipName", burnClipName_->isChecked());
    settings.setValue("export/burnFootage", burnFootage_->isChecked());
    settings.setValue("export/burnKeyNumber", burnKeyNumber_->isChecked());
    settings.setValue("export/burnInkNumber", burnInkNumber_->isChecked());
    settings.setValue("export/burnFrameLines", burnFrameLines_->isChecked());
    settings.setValue("export/burnText", burnText_->text());
    settings.setValue("export/burnCorner", burnCorner_->currentIndex());
    settings.setValue("export/watermark", watermark_->text());
    settings.setValue("export/watermarkCorner", watermarkCorner_->currentIndex());
    settings.setValue("export/credentials", credentials_->isChecked());
    settings.setValue("export/allowAiTraining", aiTraining_->isChecked());
    settings.setValue("export/redactCredentials", redactCredentials_->isChecked());
    settings.setValue(kSettingsPreset, preset_->currentData());
    for (const Choice& c : choices_)
        if (c.button->isChecked()) settings.setValue(kSettingsChoice, c.key);
}

// The settings the dialog shows, with the output path checked (and an existing file confirmed).
bool ExportDialog::prepare(ExportSettings& s, FrameTime& in, FrameTime& out) {
    const Sequence* seq = state_ ? state_->sequence() : nullptr;
    const ExportPreset* p = currentPreset();
    in = out = 0;
    if (!seq || !p || exporting_ || !rangeFrames(in, out)) return false;

    QSettings settings = appSettings();
    const QString ext = QString::fromStdString(p->extension);
    QString path = path_->text().trimmed();
    if (path.isEmpty()) return false;
    if (QFileInfo(path).isRelative()) {
        QString dir = settings.value(kSettingsDir).toString();
        if (dir.isEmpty()) dir = QDir::homePath();
        path = QDir(dir).absoluteFilePath(path);
    }
    if (QFileInfo(path).suffix().isEmpty() && !ext.isEmpty()) path += '.' + ext;
    path = QDir::cleanPath(path);
    if (path != path_->text()) {
        const bool confirmed = path_->text() == confirmedPath_;
        path_->setText(path);
        if (confirmed) confirmedPath_ = path;
    }

    const QFileInfo fi(path);
    if (fi.isDir()) {
        QMessageBox::warning(this, tr("Export"), tr("%1 is a folder. Choose a file name.").arg(QDir::toNativeSeparators(path)));
        return false;
    }
    if (!fi.absoluteDir().exists()) {
        QMessageBox::warning(this, tr("Export"),
                             tr("The folder %1 does not exist.").arg(QDir::toNativeSeparators(fi.absolutePath())));
        return false;
    }
    if (fi.exists() && path != confirmedPath_) {
        const auto answer = QMessageBox::question(
            this, tr("Export"), tr("%1 already exists.\nDo you want to replace it?").arg(fi.fileName()),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (answer != QMessageBox::Yes) return false;
        confirmedPath_ = path;
    }

    s = shown(in, out);
    s.path = path.toStdString();
    if (startTc_->isEnabled() && !startTc_->text().trimmed().isEmpty() && s.startTimecode.empty()) {
        QMessageBox::warning(this, tr("Export"), tr("The start timecode should look like 10:00:00:00."));
        return false;
    }
    if (!s.burnIn.watermark.empty() && !QFileInfo::exists(watermark_->text().trimmed())) {
        QMessageBox::warning(this, tr("Export"), tr("The watermark image %1 does not exist.").arg(watermark_->text().trimmed()));
        return false;
    }
    if (credentials_->isEnabled() && credentials_->isChecked()) {
        const CredentialSigner signer{settings.value("credentials/certificate").toString().toStdString(),
                                      settings.value("credentials/key").toString().toStdString(), {}};
        std::string why;
        if (signer.certificatePath.empty() || signer.keyPath.empty())
            why = tr("Choose your signing certificate and key first.").toStdString();
        else if (!checkCredentialSigner(signer, &why))
            why = tr("Your signing certificate cannot sign: %1").arg(QString::fromStdString(why)).toStdString();
        if (!why.empty()) {
            QMessageBox::warning(this, tr("Export"), QString::fromStdString(why));
            return false;
        }
        s.credentialCertificate = signer.certificatePath;
        s.credentialKey = signer.keyPath;
        s.credentialAllowAiTraining = aiTraining_->isChecked();
        s.credentialRedact = redactCredentials_->isChecked();
    }
    stemsMode_ = hasAudio(s) ? stems_->currentIndex() : 0;
    remember(s);
    settings.setValue(kSettingsDir, fi.absolutePath());
    return true;
}

void ExportDialog::addToQueue() {
    ExportSettings s;
    FrameTime in = 0, out = 0;
    if (!queue_ || !prepare(s, in, out)) return;
    const Sequence* seq = state_->sequence();
    const QString preset = preset_->currentText();
    queue_->add(QString::fromStdString(seq->name), preset, state_->project(), seq->id, s, stemsMode_);
    state_->message(tr("Added %1 to the render queue").arg(QFileInfo(QString::fromStdString(s.path)).fileName()), 5000);
    accept();
}

void ExportDialog::startExport() {
    ExportSettings s;
    FrameTime in = 0, out = 0;
    if (!prepare(s, in, out)) return;
    s.gpu = exportsOnGpu();
    const Sequence* seq = state_->sequence();
    const QString path = QString::fromStdString(s.path);
    const QFileInfo fi(path);

    exportPath_ = path;
    exportIn_ = in;
    exportFrames_ = out - in;
    fileExisted_ = fi.exists();
    fileModified_ = fileExisted_ ? fi.lastModified().toMSecsSinceEpoch() : 0;
    cancel_ = false;
    progressFraction_ = 0.0;
    progressFrame_ = in;
    progressQueued_ = false;
    setExporting(true);
    elapsed_.start();

    // Called on the worker thread: publish the latest values and post one
    // queued update to the UI thread unless one is already pending.
    timeLeft_.start(state_->project(), *seq, in, out);
    size_ = estimateExportSize(*seq, shown(in, out));
    writtenBytes_ = 0;
    writtenSeconds_ = 0;
    stemsShare_ = stemsMode_ > 0 ? 0.5 : 1.0;
    s.written = [this](int64_t bytes, double seconds) {
        writtenBytes_ = bytes;
        writtenSeconds_ = seconds;
    };
    ExportProgress onProgress = [this](double fraction, FrameTime frame) {
        progressFraction_ = fraction;
        progressFrame_ = frame;
        if (!progressQueued_.exchange(true))
            QMetaObject::invokeMethod(this, [this] { showProgress(); }, Qt::QueuedConnection);
    };
    const std::atomic<bool>* cancel = &cancel_;
    Project snap = state_->project();
    const Id seqId = seq->id;
    const int stems = stemsMode_;
    watcher_.setFuture(QtConcurrent::run(longWork(), [snap = std::move(snap), seqId, s, onProgress, cancel, stems]() -> Result {
        Result r;
        try {
            const Sequence* sq = snap.findSequence(seqId);
            if (!sq) {
                r.error = tr("The sequence no longer exists");
                return r;
            }
            std::string error, encoder;
            // With stems, the export fills the first half of the bar and the stems the second.
            const double share = stems > 0 ? 0.5 : 1.0;
            HrdReport hrd;
            r.ok = exportSequence(
                snap, *sq, s, [&](double f, FrameTime t) { onProgress(f * share, t); }, cancel, &error, &encoder, nullptr,
                nullptr, &r.keptUnsigned, &hrd);
            if (r.ok && hrd.checked && hrd.signalled && !hrd.conforms()) r.hrd = QString::fromStdString(hrd.summary());
            if (r.ok && stems > 0)
                r.ok = exportStems(
                    snap, *sq, s, stems, nullptr, [&](double f, FrameTime t) { onProgress(0.5 + f * 0.5, t); }, cancel, &error);
            r.error = QString::fromStdString(error);
            r.encoder = QString::fromStdString(encoder);
        } catch (const std::exception& e) {
            r.ok = false;
            r.error = QString::fromLocal8Bit(e.what());
        }
        return r;
    }));
}

void ExportDialog::requestCancel() {
    if (!exporting_) return;
    cancel_ = true;
    exportButton_->setEnabled(false);
    eta_->setText(tr("Cancelling..."));
}

void ExportDialog::showProgress() {
    progressQueued_ = false;
    if (!exporting_) return;
    const double fraction = std::clamp(progressFraction_.load(), 0.0, 1.0);
    progress_->setValue(int(std::lround(fraction * 1000)));
    if (cancel_) return;

    const qint64 ms = elapsed_.elapsed();
    const FrameTime frame = progressFrame_.load();
    const FrameTime done = std::clamp<FrameTime>(frame - exportIn_ + 1, 0, exportFrames_);
    // The time left: each stretch of the programme at its own speed (render/ExportEstimate.h). The stems after it are
    // sound alone, and are timed as they go.
    double left = -1;
    if (fraction < stemsShare_ || stemsShare_ >= 1) {
        timeLeft_.at(fraction / stemsShare_, frame, double(ms) / 1000);
        left = timeLeft_.left();
        stemsFrom_ = ms;
    } else if (fraction > stemsShare_ + 0.01) {
        left = double(ms - stemsFrom_) / 1000 * (1 - fraction) / (fraction - stemsShare_);
    }
    QString text = tr("Frame %1 of %2  ·  Elapsed %3").arg(done).arg(exportFrames_).arg(clockString(ms));
    if (left >= 0 && ms > 1000) {
        text += tr("  ·  About %1 remaining").arg(clockString(qint64(left * 1000)));
        text += tr("  ·  %1 fps").arg(QString::number(double(done) * 1000.0 / double(ms), 'f', 1));
    }
    // How large it is so far, and what that makes of the whole.
    if (const double bytes = double(writtenBytes_.load()); bytes > 0) {
        text += tr("  ·  %1 so far").arg(sizeWords(bytes, 3));
        if (const double seconds = writtenSeconds_.load(); seconds > 1 || seconds > size_.seconds / 10)
            text += tr(", about %1 in all").arg(sizeWords(size_.corrected(bytes, seconds), 2));
    }
    eta_->setText(text);
}

void ExportDialog::exportFinished() {
    if (!exporting_) return;
    const Result r = watcher_.result();
    const bool cancelled = cancel_.load();
    setExporting(false);
    if (r.ok) {
        const QString where = QDir::toNativeSeparators(exportPath_);
        if (!r.hrd.isEmpty())
            // (the file plays; only a receiver that holds to the buffer model strictly may refuse it)
            state_->message(tr("Exported %1, but it does not keep its buffer model (%2). A strict ingest check may refuse it; "
                               "Quality Check's Buffer model lists the frames.")
                                .arg(where, r.hrd),
                            20000);
        else
            state_->message(r.encoder.isEmpty() ? tr("Exported %1").arg(where)
                                                : tr("Exported %1 (video encoder: %2)").arg(where, r.encoder),
                            8000);
        accept();
        return;
    }
    if (!r.keptUnsigned) removePartialFile();
    if (cancelled) {
        eta_->setText(tr("Export cancelled."));
        eta_->show();
        return;
    }
    QMessageBox::warning(this, tr("Export Failed"),
                         tr("Could not export %1.\n\n%2").arg(QDir::toNativeSeparators(exportPath_), r.error));
}

void ExportDialog::stopAndWait() {
    if (!exporting_) return;
    cancel_ = true;
    watcher_.waitForFinished();
    setExporting(false);  // the queued finished() then finds nothing to do
    const Result r = watcher_.result();
    if (r.ok)
        state_->message(tr("Exported %1").arg(QDir::toNativeSeparators(exportPath_)));
    else if (r.keptUnsigned)
        state_->message(r.error, 10000);
    else
        removePartialFile();
}

void ExportDialog::reject() {
    stopAndWait();
    QDialog::reject();
}

void ExportDialog::setExporting(bool on) {
    exporting_ = on;
    form_->setEnabled(!on);
    progress_->setVisible(on);
    eta_->setVisible(on);
    if (on) {
        progress_->setValue(0);
        eta_->setText(tr("Starting..."));
    }
    exportButton_->setText(on ? tr("Cancel") : tr("Export"));
    updateControls();
}

void ExportDialog::removePartialFile() {
    // Only delete what this export wrote: a file that is new, or one it has already overwritten.
    const QFileInfo fi(exportPath_);
    if (exportPath_.isEmpty() || !fi.exists() || fi.isDir()) return;
    if (!fileExisted_ || fi.lastModified().toMSecsSinceEpoch() != fileModified_) QFile::remove(exportPath_);
}

}  // namespace montage
