#include "InterpretFootageDialog.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QRadioButton>
#include <QVBoxLayout>
#include <cctype>
#include <cmath>

#include "media/Decoder.h"
#include "media/FrameTiming.h"
#include "media/ImageSequence.h"
#include "media/Interpret.h"
#include "media/Pulldown.h"
#include "render/ColorSpace.h"

namespace montage {

namespace {

QString rateText(double fps) { return QString::number(fps, 'f', std::fabs(fps - std::round(fps)) < 1e-6 ? 0 : 3); }

struct ParPreset {
    const char* name;
    double par;
};
const ParPreset kParPresets[] = {
    {QT_TRANSLATE_NOOP("montage::InterpretFootageDialog", "Square Pixels (1.0)"), 1.0},
    {QT_TRANSLATE_NOOP("montage::InterpretFootageDialog", "D1/DV NTSC (0.9091)"), 10.0 / 11.0},
    {QT_TRANSLATE_NOOP("montage::InterpretFootageDialog", "D1/DV NTSC Widescreen 16:9 (1.2121)"), 40.0 / 33.0},
    {QT_TRANSLATE_NOOP("montage::InterpretFootageDialog", "D1/DV PAL (1.0940)"), 59.0 / 54.0},
    {QT_TRANSLATE_NOOP("montage::InterpretFootageDialog", "D1/DV PAL Widescreen 16:9 (1.4587)"), 118.0 / 81.0},
    {QT_TRANSLATE_NOOP("montage::InterpretFootageDialog", "HDV 1080 / DVCPRO HD 720 (1.3333)"), 4.0 / 3.0},
    {QT_TRANSLATE_NOOP("montage::InterpretFootageDialog", "DVCPRO HD 1080 (1.5)"), 1.5},
    {QT_TRANSLATE_NOOP("montage::InterpretFootageDialog", "Anamorphic 1.33x"), 1.33},
    {QT_TRANSLATE_NOOP("montage::InterpretFootageDialog", "Anamorphic 1.5x"), 1.5},
    {QT_TRANSLATE_NOOP("montage::InterpretFootageDialog", "Anamorphic 1.65x"), 1.65},
    {QT_TRANSLATE_NOOP("montage::InterpretFootageDialog", "Anamorphic 1.8x"), 1.8},
    {QT_TRANSLATE_NOOP("montage::InterpretFootageDialog", "Anamorphic 2x"), 2.0},
};

}  // namespace

InterpretFootageDialog::InterpretFootageDialog(const MediaItem& first, int count, QWidget* parent) : QDialog(parent) {
    setObjectName(QStringLiteral("interpretFootageDialog"));
    setWindowTitle(count > 1 ? tr("Interpret Footage (%1 items)").arg(count) : tr("Interpret Footage: %1").arg(QString::fromStdString(first.name)));
    const Interpretation now = interpretationOf(first);
    const bool video = first.kind == MediaKind::Video;
    const bool sequence = isImageSequencePath(first.path);
    auto* lay = new QVBoxLayout(this);

    // Frame rate.
    auto* rateBox = new QGroupBox(tr("Frame Rate"), this);
    auto* rateLay = new QVBoxLayout(rateBox);
    const double fileFps = fileFrameRate(first).toDouble();
    std::string slowest, fastest;
    const bool varies = !sequence && variableRateText(first, slowest, fastest);
    fileRate_ = new QRadioButton(sequence ? tr("Keep the sequence's frame rate: %1 fps").arg(rateText(fileFps))
                                 : varies ? tr("Use frame rate from file: %1 fps (variable, %2 to %3)")
                                                .arg(rateText(fileFps), QString::fromStdString(slowest), QString::fromStdString(fastest))
                                          : tr("Use frame rate from file: %1 fps").arg(rateText(fileFps)), rateBox);
    fileRate_->setObjectName(QStringLiteral("interpretFileRate"));
    assumeRate_ = new QRadioButton(tr("Assume this frame rate:"), rateBox);
    assumeRate_->setObjectName(QStringLiteral("interpretAssumeRate"));
    rate_ = new QComboBox(rateBox);
    rate_->setObjectName(QStringLiteral("interpretRate"));
    rate_->setEditable(true);
    for (const char* r : {"23.976", "24", "25", "29.97", "30", "48", "50", "59.94", "60"}) rate_->addItem(QString::fromLatin1(r));
    rate_->setCurrentText(rateText(now.conformed() ? now.fps.toDouble() : fileFps > 0 ? fileFps : 24));
    auto* assumeRow = new QHBoxLayout;
    assumeRow->addWidget(assumeRate_);
    assumeRow->addWidget(rate_);
    assumeRow->addStretch();
    keepPitch_ = new QCheckBox(tr("Keep the audio's pitch"), rateBox);
    keepPitch_->setObjectName(QStringLiteral("interpretKeepPitch"));
    keepPitch_->setToolTip(tr("Conformed sound is time-stretched to the new length rather than played at the new speed"));
    keepPitch_->setChecked(now.keepPitch);
    rateLay->addWidget(fileRate_);
    rateLay->addLayout(assumeRow);
    rateLay->addWidget(keepPitch_);
    auto* rates = new QButtonGroup(this);
    rates->addButton(fileRate_);
    rates->addButton(assumeRate_);
    (now.conformed() ? assumeRate_ : fileRate_)->setChecked(true);
    auto syncRate = [this, video, sequence] {
        rate_->setEnabled(assumeRate_->isChecked());
        keepPitch_->setEnabled(assumeRate_->isChecked() && video && !sequence);
    };
    connect(assumeRate_, &QRadioButton::toggled, this, syncRate);
    syncRate();
    rateBox->setEnabled(video);
    lay->addWidget(rateBox);

    // Pixel aspect ratio.
    auto* parBox = new QGroupBox(tr("Pixel Aspect Ratio"), this);
    auto* parLay = new QVBoxLayout(parBox);
    filePar_ = new QRadioButton(tr("Use pixel aspect ratio from file"), parBox);
    filePar_->setObjectName(QStringLiteral("interpretFilePar"));
    conformPar_ = new QRadioButton(tr("Conform to:"), parBox);
    conformPar_->setObjectName(QStringLiteral("interpretConformPar"));
    parPreset_ = new QComboBox(parBox);
    parPreset_->setObjectName(QStringLiteral("interpretParPreset"));
    for (const ParPreset& p : kParPresets) parPreset_->addItem(tr(p.name), p.par);
    parPreset_->addItem(tr("Custom"), 0.0);
    par_ = new QDoubleSpinBox(parBox);
    par_->setObjectName(QStringLiteral("interpretPar"));
    par_->setRange(0.1, 10);
    par_->setDecimals(4);
    par_->setSingleStep(0.01);
    par_->setValue(now.par > 0 ? now.par : 1.0);
    auto* parRow = new QHBoxLayout;
    parRow->addWidget(conformPar_);
    parRow->addWidget(parPreset_, 1);
    parRow->addWidget(par_);
    parLay->addWidget(filePar_);
    parLay->addLayout(parRow);
    auto* pars = new QButtonGroup(this);
    pars->addButton(filePar_);
    pars->addButton(conformPar_);
    (now.par > 0 ? conformPar_ : filePar_)->setChecked(true);
    int preset = parPreset_->count() - 1;
    for (int k = 0; k + 1 < parPreset_->count(); ++k)
        if (std::fabs(parPreset_->itemData(k).toDouble() - par_->value()) < 1e-4) {
            preset = k;
            break;
        }
    parPreset_->setCurrentIndex(preset);
    connect(parPreset_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int k) {
        if (const double v = parPreset_->itemData(k).toDouble(); v > 0) par_->setValue(v);
    });
    auto syncPar = [this] {
        parPreset_->setEnabled(conformPar_->isChecked());
        par_->setEnabled(conformPar_->isChecked());
    };
    connect(conformPar_, &QRadioButton::toggled, this, syncPar);
    syncPar();
    lay->addWidget(parBox);

    // Alpha and fields.
    auto* form = new QFormLayout;
    alpha_ = new QComboBox(this);
    alpha_->setObjectName(QStringLiteral("interpretAlpha"));
    alpha_->addItem(tr("As in the file (straight)"), QString());
    alpha_->addItem(tr("Premultiplied"), QStringLiteral("premultiplied"));
    alpha_->addItem(tr("Ignore alpha"), QStringLiteral("ignore"));
    alpha_->addItem(tr("Invert alpha"), QStringLiteral("invert"));
    alpha_->setCurrentIndex(std::max(0, alpha_->findData(QString::fromStdString(now.alpha))));
    fields_ = new QComboBox(this);
    fields_->setObjectName(QStringLiteral("interpretFields"));
    fields_->addItem(tr("As the frames are flagged"), QString());
    fields_->addItem(tr("No fields (progressive)"), QStringLiteral("progressive"));
    fields_->addItem(tr("Upper field first"), QStringLiteral("upper"));
    fields_->addItem(tr("Lower field first"), QStringLiteral("lower"));
    fields_->setCurrentIndex(std::max(0, fields_->findData(QString::fromStdString(now.fields))));
    fields_->setEnabled(video);
    // Pulldown removed (media/Pulldown.h): 29.97 or 30 frame video carrying 23.976 or 24 frame pictures (2:3, 2:3:3:2 or
    // 2:2:2:4), or 25 frame video carrying 24 (Euro pulldown).
    pulldown_ = new QComboBox(this);
    pulldown_->setObjectName(QStringLiteral("interpretPulldown"));
    pulldown_->addItem(tr("None"), QString());
    if (!now.pulldown.empty()) {
        std::vector<PulldownStretch> st;
        parsePulldown(now.pulldown, st);
        pulldown_->addItem(st.size() > 1 ? tr("Removed (%1 stretches of cadence)").arg(st.size()) : tr("Removed"), QStringLiteral("keep"));
    }
    pulldown_->addItem(tr("Remove pulldown: find the cadence"), QStringLiteral("auto"));
    const Rational fileRate = fileFrameRate(first);
    if (!pulldownRateValid(fileRate, PulldownCadence::Euro)) {
        pulldown_->addItem(tr("Remove 2:3 pulldown: starts on A (A A)"), QStringLiteral("A"));
        pulldown_->addItem(tr("Remove 2:3 pulldown: starts on B (B B)"), QStringLiteral("B"));
        pulldown_->addItem(tr("Remove 2:3 pulldown: starts on C (B C)"), QStringLiteral("C"));
        pulldown_->addItem(tr("Remove 2:3 pulldown: starts on D (C D)"), QStringLiteral("D"));
        pulldown_->addItem(tr("Remove 2:3:3:2 pulldown: starts on A (A A)"), QStringLiteral("2:3:3:2"));
        pulldown_->addItem(tr("Remove 2:2:2:4 pulldown: starts on A (A A)"), QStringLiteral("2:2:2:4"));
    } else {
        pulldown_->addItem(tr("Remove Euro pulldown: starts on its first picture"), QStringLiteral("euro"));
    }
    pulldown_->setCurrentIndex(now.pulldown.empty() ? 0 : 1);
    pulldown_->setToolTip(tr("Video made from 23.976 or 24 frame pictures: 29.97 or 30 frame video through 2:3, 2:3:3:2 or "
                             "2:2:2:4 pulldown, or 25 frame video through Euro pulldown (a field repeated twice a second). "
                             "Its fields are woven back into those frames, so it plays at 23.976 or 24 with no combed or "
                             "repeated frames. Finding the cadence reads the whole file, and starts again wherever an edit "
                             "made after the pulldown broke it"));
    pulldown_->setEnabled(video && !sequence && (pulldownRateValid(fileRate) || pulldownRateValid(fileRate, PulldownCadence::Euro)));
    form->addRow(tr("Alpha:"), alpha_);
    form->addRow(tr("Field order:"), fields_);
    form->addRow(tr("Pulldown:"), pulldown_);
    // Stereoscopic 3D: how the two eyes are packed in each frame, for files whose metadata says nothing (or is wrong).
    stereo_ = new QComboBox(this);
    stereo_->setObjectName(QStringLiteral("interpretStereo"));
    const QString detected = first.stereo.empty() || !now.stereo.empty() ? QString() : QStringLiteral(" (%1)").arg(tr("detected"));
    stereo_->addItem(tr("As the file says") + detected, QString());
    stereo_->addItem(tr("Not stereo (one picture)"), QStringLiteral("none"));
    stereo_->addItem(tr("Side by side, full width eyes"), QStringLiteral("sbs"));
    stereo_->addItem(tr("Side by side, squeezed (half width)"), QStringLiteral("sbs_half"));
    stereo_->addItem(tr("Top and bottom, full height eyes"), QStringLiteral("tb"));
    stereo_->addItem(tr("Top and bottom, squeezed (half height)"), QStringLiteral("tb_half"));
    stereo_->addItem(tr("Two views (MV-HEVC spatial video)"), QStringLiteral("mv"));
    stereo_->setCurrentIndex(std::max(0, stereo_->findData(QString::fromStdString(now.stereo))));
    stereo_->setToolTip(tr("In a stereoscopic 3D sequence each eye reads its own half of the frame; elsewhere the left eye is shown"));
    stereo_->setEnabled(video);
    swapEyes_ = new QCheckBox(tr("Swap left and right eyes"), this);
    swapEyes_->setObjectName(QStringLiteral("interpretSwapEyes"));
    swapEyes_->setChecked(now.swapEyes);
    swapEyes_->setEnabled(video);
    form->addRow(tr("Stereo 3D:"), stereo_);
    form->addRow(QString(), swapEyes_);
    // SDR pictures in an HDR sequence: at HDR reference white, or brought up by a BT.2446 method.
    const ColorSpace& space = mediaColorSpace(first);
    if (!space.hdr() && !space.sceneReferred) {
        sdrExpand_ = new QComboBox(this);
        sdrExpand_->setObjectName(QStringLiteral("interpretSdrInHdr"));
        sdrExpand_->addItem(tr("At HDR Reference White (203 nits)"), QString());
        sdrExpand_->addItem(tr("Expanded, BT.2446 Method A (SDR white at 1000 nits)"), QStringLiteral("bt2446a"));
        sdrExpand_->addItem(tr("Expanded, BT.2446 Method C (SDR white at about 330 nits)"), QStringLiteral("bt2446c"));
        sdrExpand_->setCurrentIndex(std::max(0, sdrExpand_->findData(QString::fromStdString(first.sdrExpand))));
        sdrExpand_->setToolTip(tr("How the picture is shown in an HDR sequence. Expanded brings its highlights up so they look like HDR; "
                                  "titles and graphics made in Montage stay at reference white."));
        form->addRow(tr("SDR in HDR:"), sdrExpand_);
    }
    // Filmed mirrored: a selfie camera's file asks for its picture to be mirrored again (older projects show it as it is).
    if (first.kind != MediaKind::Audio && (!now.orientation.empty() || askedMirrored(first.path))) {
        orientation_ = new QComboBox(this);
        orientation_->setObjectName(QStringLiteral("interpretOrientation"));
        orientation_->addItem(tr("As the file asks (mirrored)"), QString());
        orientation_->addItem(tr("Turned, not mirrored"), QStringLiteral("turned"));
        orientation_->setCurrentIndex(std::max(0, orientation_->findData(QString::fromStdString(now.orientation))));
        orientation_->setToolTip(tr("The file asks for its picture to be mirrored. Projects made before Montage did that keep showing it as it was"));
        form->addRow(tr("Orientation:"), orientation_);
    }
    // Sound with gaps, overlaps or a clock of its own.
    if (first.hasAudio && !sequence && (!now.sound.empty() || soundPlacing(first.path, true) != SoundPlacing::Same)) {
        soundTiming_ = new QComboBox(this);
        soundTiming_->setObjectName(QStringLiteral("interpretSoundTiming"));
        soundTiming_->addItem(tr("At the times the file gives"), QString());
        soundTiming_->addItem(tr("End to end from its start"), QStringLiteral("joined"));
        soundTiming_->setCurrentIndex(std::max(0, soundTiming_->findData(QString::fromStdString(now.sound))));
        soundTiming_->setToolTip(tr("Where a recording has gaps, its sound stays with the picture at the file's times, or closes up when laid end to end. "
                                    "Projects made before Montage read those times keep it end to end"));
        form->addRow(tr("Sound timing:"), soundTiming_);
    }
    lay->addLayout(form);

    // Camera RAW: how the sensor data is developed.
    auto* rawBox = new QGroupBox(tr("Camera RAW"), this);
    rawBox->setObjectName(QStringLiteral("interpretRawBox"));
    auto* rawForm = new QFormLayout(rawBox);
    exposure_ = new QDoubleSpinBox(rawBox);
    exposure_->setObjectName(QStringLiteral("interpretRawExposure"));
    exposure_->setRange(-5, 5);
    exposure_->setSingleStep(0.1);
    exposure_->setDecimals(2);
    exposure_->setSuffix(tr(" stops"));
    exposure_->setValue(now.rawExposure);
    whiteBalance_ = new QComboBox(rawBox);
    whiteBalance_->setObjectName(QStringLiteral("interpretRawWhiteBalance"));
    whiteBalance_->addItem(tr("As Shot"), 0.0);
    whiteBalance_->addItem(tr("Tungsten (3200 K)"), 3200.0);
    whiteBalance_->addItem(tr("Fluorescent (4000 K)"), 4000.0);
    whiteBalance_->addItem(tr("Daylight (5500 K)"), 5500.0);
    whiteBalance_->addItem(tr("Cloudy (6500 K)"), 6500.0);
    whiteBalance_->addItem(tr("Shade (7500 K)"), 7500.0);
    whiteBalance_->addItem(tr("Custom"), -1.0);
    temperature_ = new QDoubleSpinBox(rawBox);
    temperature_->setObjectName(QStringLiteral("interpretRawTemperature"));
    temperature_->setRange(2000, 25000);
    temperature_->setSingleStep(50);
    temperature_->setDecimals(0);
    temperature_->setSuffix(tr(" K"));
    temperature_->setValue(now.rawTemperature > 0 ? now.rawTemperature : 5500);
    tint_ = new QDoubleSpinBox(rawBox);
    tint_->setObjectName(QStringLiteral("interpretRawTint"));
    tint_->setRange(-150, 150);
    tint_->setDecimals(0);
    tint_->setValue(now.rawTint);
    int wb = now.rawTemperature > 0 ? whiteBalance_->count() - 1 : 0;
    for (int k = 1; k + 1 < whiteBalance_->count() && now.rawTemperature > 0; ++k)
        if (std::fabs(whiteBalance_->itemData(k).toDouble() - now.rawTemperature) < 0.5) wb = k;
    whiteBalance_->setCurrentIndex(wb);
    auto syncWb = [this] {
        const double v = whiteBalance_->currentData().toDouble();
        if (v > 0) temperature_->setValue(v);
        temperature_->setEnabled(v != 0);
    };
    connect(whiteBalance_, qOverload<int>(&QComboBox::currentIndexChanged), this, syncWb);
    syncWb();
    highlights_ = new QComboBox(rawBox);
    highlights_->setObjectName(QStringLiteral("interpretRawHighlights"));
    highlights_->addItem(tr("Clip"), QString());
    highlights_->addItem(tr("Blend"), QStringLiteral("blend"));
    highlights_->addItem(tr("Rebuild"), QStringLiteral("rebuild"));
    highlights_->setCurrentIndex(std::max(0, highlights_->findData(QString::fromStdString(now.rawHighlights))));
    half_ = new QCheckBox(tr("Decode at half size (faster playback)"), rawBox);
    half_->setObjectName(QStringLiteral("interpretRawHalf"));
    half_->setChecked(now.rawHalf);
    opcodes_ = new QCheckBox(tr("Apply the lens and sensor corrections recorded in the DNG"), rawBox);
    opcodes_->setObjectName(QStringLiteral("interpretRawOpcodes"));
    opcodes_->setToolTip(tr("The DNG's opcode lists: lens shading and vignetting, distortion and chromatic aberration, bad pixels"));
    opcodes_->setChecked(!now.rawNoOpcodes);
    rawForm->addRow(tr("Exposure:"), exposure_);
    rawForm->addRow(tr("White balance:"), whiteBalance_);
    rawForm->addRow(tr("Temperature:"), temperature_);
    rawForm->addRow(tr("Tint:"), tint_);
    rawForm->addRow(tr("Highlights:"), highlights_);
    rawForm->addRow(QString(), half_);
    rawForm->addRow(QString(), opcodes_);
    raw_ = isRawMedia(first);
    rawBox->setVisible(raw_);
    {
        const std::string file = uninterpretedPath(first.path);
        const size_t dot = file.find_last_of('.');
        std::string ext = dot == std::string::npos ? std::string() : file.substr(dot + 1);
        for (char& c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
        rawForm->setRowVisible(opcodes_, ext == "dng");
    }
    // ProRes RAW clips its highlights at the sensor's white itself (LibRaw's recovery modes are for stills and DNGs).
    if (first.videoCodec == "prores_raw" || first.videoCodec == "mlv") {
        highlightsShown_ = false;
        rawForm->setRowVisible(highlights_, false);
    }
    lay->addWidget(rawBox);
    if (first.kind == MediaKind::Audio) {
        // (a sound file: only when it is heard)
        rateBox->hide();
        parBox->hide();
        for (int row = 0; row < form->rowCount(); ++row)
            if (QLayoutItem* it = form->itemAt(row, QFormLayout::FieldRole); it && it->widget() != soundTiming_) form->setRowVisible(row, false);
    }

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    lay->addWidget(buttons);
}

QString InterpretFootageDialog::pulldownChoice() const { return pulldown_->isEnabled() ? pulldown_->currentData().toString() : QStringLiteral("keep"); }

std::optional<std::string> InterpretFootageDialog::sdrExpand() const {
    if (!sdrExpand_) return std::nullopt;
    return sdrExpand_->currentData().toString().toStdString();
}

Interpretation InterpretFootageDialog::interpretation() const {
    Interpretation i;
    if (assumeRate_->isChecked()) {
        bool ok = false;
        const double fps = rate_->currentText().trimmed().toDouble(&ok);
        if (ok && fps > 0) i.fps = rateFor(fps);
    }
    i.keepPitch = keepPitch_->isChecked();
    if (conformPar_->isChecked()) i.par = par_->value();
    i.alpha = alpha_->currentData().toString().toStdString();
    i.fields = fields_->currentData().toString().toStdString();
    i.stereo = stereo_->currentData().toString().toStdString();
    i.swapEyes = swapEyes_->isChecked();
    if (orientation_) i.orientation = orientation_->currentData().toString().toStdString();
    if (soundTiming_) i.sound = soundTiming_->currentData().toString().toStdString();
    if (raw_) {
        i.rawExposure = exposure_->value();
        i.rawTemperature = whiteBalance_->currentData().toDouble() == 0 ? 0 : temperature_->value();
        i.rawTint = tint_->value();
        i.rawHighlights = highlights_->currentData().toString().toStdString();
        i.rawHalf = half_->isChecked();
        i.rawNoOpcodes = !opcodes_->isChecked();
    }
    return i;
}

}  // namespace montage
