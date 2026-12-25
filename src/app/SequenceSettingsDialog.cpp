// Montage — sequence settings dialog.
#include "SequenceSettingsDialog.h"
#include "Language.h"
#include "Settings.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPoint>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <numeric>

#include "EditorState.h"
#include "Theme.h"
#include "core/FilmCount.h"
#include "core/History.h"
#include "core/Surround.h"
#include "render/ColorSpace.h"

namespace montage {

namespace {

constexpr int kMinSize = 16;
constexpr int kMaxSize = 8192;

struct SizePreset {
    const char* label;
    int width;
    int height;
};

const SizePreset kSizePresets[] = {
    {QT_TRANSLATE_NOOP("montage::SequenceSettingsDialog", "3840 × 2160  UHD"), 3840, 2160},
    {QT_TRANSLATE_NOOP("montage::SequenceSettingsDialog", "2560 × 1440  QHD"), 2560, 1440},
    {QT_TRANSLATE_NOOP("montage::SequenceSettingsDialog", "1920 × 1080  HD"), 1920, 1080},
    {QT_TRANSLATE_NOOP("montage::SequenceSettingsDialog", "1280 × 720  HD"), 1280, 720},
    {QT_TRANSLATE_NOOP("montage::SequenceSettingsDialog", "1080 × 1920  Vertical"), 1080, 1920},
    {QT_TRANSLATE_NOOP("montage::SequenceSettingsDialog", "1080 × 1080  Square"), 1080, 1080},
};

struct RatePreset {
    const char* label;
    Rational fps;
};

const RatePreset kRatePresets[] = {
    {"23.976", {24000, 1001}}, {"24", {24, 1}}, {"25", {25, 1}},          {"29.97", {30000, 1001}},
    {"30", {30, 1}},           {"50", {50, 1}}, {"59.94", {60000, 1001}}, {"60", {60, 1}},
};

const int kSampleRates[] = {44100, 48000, 96000};

QString fpsLabel(Rational fps) {
    QString s = QString::number(fps.toDouble(), 'f', 3);
    while (s.endsWith('0')) s.chop(1);
    if (s.endsWith('.')) s.chop(1);
    return s;
}

QString aspectLabel(int w, int h) {
    if (w <= 0 || h <= 0) return {};
    const int g = std::gcd(w, h);
    const int aw = w / g, ah = h / g;
    if (aw <= 64 && ah <= 64) return QStringLiteral("%1:%2").arg(aw).arg(ah);
    return QString::number(double(w) / double(h), 'f', 2) + QStringLiteral(":1");
}

int evenClamp(int v, int lo, int hi) {
    v = std::clamp(v, lo, hi);
    if (v % 2 != 0) v = (v + 1 <= hi) ? v + 1 : v - 1;
    return v;
}

}  // namespace

// ---------------------------------------------------------------------------
// EvenSpinBox

EvenSpinBox::EvenSpinBox(QWidget* parent) : QSpinBox(parent) {
    setRange(kMinSize, kMaxSize);
    setSingleStep(2);
    setAccelerated(true);
    setKeyboardTracking(false);
}

QValidator::State EvenSpinBox::validate(QString& input, int& pos) const {
    const QValidator::State st = QSpinBox::validate(input, pos);
    if (st == QValidator::Acceptable && valueFromText(input) % 2 != 0) return QValidator::Intermediate;
    return st;
}

void EvenSpinBox::fixup(QString& input) const {
    QSpinBox::fixup(input);
    bool ok = false;
    const int v = locale().toInt(input.trimmed(), &ok);
    if (ok) input = textFromValue(evenClamp(v, minimum(), maximum()));
}

// ---------------------------------------------------------------------------
// SequenceSettingsDialog

SequenceSettingsDialog::SequenceSettingsDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Sequence Settings"));

    name_ = new QLineEdit(this);
    name_->setMaxLength(200);
    name_->setMinimumWidth(280);

    sizePreset_ = new QComboBox(this);
    for (const SizePreset& p : kSizePresets) sizePreset_->addItem(tr(p.label), QSize(p.width, p.height));
    sizePreset_->addItem(tr("Custom"), QSize());

    width_ = new EvenSpinBox(this);
    height_ = new EvenSpinBox(this);
    width_->setToolTip(tr("Frame width in pixels (even numbers only)"));
    height_->setToolTip(tr("Frame height in pixels (even numbers only)"));
    auto* sizeRow = new QHBoxLayout;
    sizeRow->setContentsMargins(0, 0, 0, 0);
    sizeRow->addWidget(width_);
    sizeRow->addWidget(new QLabel(QStringLiteral("×"), this));
    sizeRow->addWidget(height_);
    sizeRow->addWidget(new QLabel(tr("pixels"), this));
    sizeRow->addStretch(1);

    frameRate_ = new QComboBox(this);
    for (const RatePreset& r : kRatePresets)
        frameRate_->addItem(tr("%1 fps").arg(QString::fromLatin1(r.label)), QPoint(r.fps.num, r.fps.den));

    sampleRate_ = new QComboBox(this);
    for (int sr : kSampleRates) sampleRate_->addItem(tr("%1 Hz").arg(sr), sr);

    colorSpace_ = new QComboBox(this);
    colorSpace_->setObjectName(QStringLiteral("colorSpace"));
    for (const ColorSpace* cs : displayColorSpaces())
        colorSpace_->addItem(language::engine(cs->label), QString::fromStdString(cs->id));
    colorSpace_->setToolTip(tr("The space clips are converted into, effects work in and exports deliver.\n"
                               "HDR sequences are previewed tone mapped to SDR."));
    hdrPeak_ = new QSpinBox(this);
    hdrPeak_->setObjectName(QStringLiteral("hdrPeak"));
    hdrPeak_->setRange(100, 10000);
    hdrPeak_->setSingleStep(100);
    hdrPeak_->setSuffix(tr(" nits"));
    hdrPeak_->setToolTip(tr("Mastering display peak: the brightest level exported, written into HDR10 metadata"));
    workingSpace_ = new QComboBox(this);
    workingSpace_->setObjectName(QStringLiteral("workingSpace"));
    workingSpace_->addItem(tr("As delivered (the colour space)"), QString());
    for (const ColorSpace* cs : workingColorSpaces())
        workingSpace_->addItem(language::engine(cs->label), QString::fromStdString(cs->id));
    workingSpace_->setToolTip(tr("Grade scene-referred: clips are graded in this space and composited in its light, and the\n"
                                 "viewer, each export and each trim target reach their display through an output transform.\n"
                                 "Titles and graphics come in through it, so they look as designed on every display."));
    outputTransform_ = new QComboBox(this);
    outputTransform_->setObjectName(QStringLiteral("outputTransform"));
    outputTransform_->addItem(tr("Filmic (Montage)"), QString());
    if (aces2Renders(rec709Space())) outputTransform_->addItem(tr("ACES 2.0"), QStringLiteral("aces2"));
    outputTransform_->setToolTip(tr("How scene light is shown on a display: Montage's filmic curve on each channel, or\n"
                                    "ACES 2.0 through OpenColorIO (2.5 and later)"));

    audioLayout_ = new QComboBox(this);
    audioLayout_->setObjectName(QStringLiteral("audioLayout"));
    audioLayout_->addItem(tr("Stereo"), QStringLiteral("stereo"));
    audioLayout_->addItem(tr("5.1 surround (L R C LFE Ls Rs)"), QStringLiteral("5.1"));
    audioLayout_->addItem(tr("7.1 surround (L R C LFE Lb Rb Ls Rs)"), QStringLiteral("7.1"));
    audioLayout_->addItem(tr("5.1.2 immersive (5.1 and two overhead)"), QStringLiteral("5.1.2"));
    audioLayout_->addItem(tr("5.1.4 immersive (5.1 and four overhead)"), QStringLiteral("5.1.4"));
    audioLayout_->addItem(tr("7.1.2 immersive (7.1 and two overhead at the sides)"), QStringLiteral("7.1.2"));
    audioLayout_->addItem(tr("7.1.4 immersive (7.1 and four overhead)"), QStringLiteral("7.1.4"));
    audioLayout_->addItem(tr("Ambisonics (first order AmbiX, for 360° video)"), QStringLiteral("ambix"));
    audioLayout_->addItem(tr("Ambisonics (second order, 9 channels)"), QStringLiteral("ambix2"));
    audioLayout_->addItem(tr("Ambisonics (third order, 16 channels)"), QStringLiteral("ambix3"));
    audioLayout_->addItem(tr("Ambisonics (fourth order, 25 channels)"), QStringLiteral("ambix4"));
    audioLayout_->addItem(tr("Ambisonics (fifth order, 36 channels)"), QStringLiteral("ambix5"));
    audioLayout_->setToolTip(tr("The speakers the sequence mixes to. Surround mixes are heard folded down to stereo,\n"
                                "and each track and bus gets a surround panner in the mixer."));

    summary_ = new QLabel(this);
    QPalette dim = summary_->palette();
    dim.setColor(QPalette::WindowText, theme::kTextDim);
    summary_->setPalette(dim);

    auto* form = new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    form->addRow(tr("Name:"), name_);
    form->addRow(tr("Frame size:"), sizePreset_);
    form->addRow(QString(), sizeRow);
    form->addRow(tr("Frame rate:"), frameRate_);
    form->addRow(tr("Sample rate:"), sampleRate_);
    form->addRow(tr("Audio channels:"), audioLayout_);
    // The stereo fold-down of a surround mix, as it is heard and as AC-3 and E-AC-3 tell decoders to make it.
    {
        auto* row = new QWidget(this);
        auto* rl = new QHBoxLayout(row);
        rl->setContentsMargins(0, 0, 0, 0);
        downmixCentre_ = new QComboBox(row);
        downmixCentre_->setObjectName(QStringLiteral("downmixCentre"));
        for (double db : {-3.0, -4.5, -6.0}) downmixCentre_->addItem(tr("Centre %1 dB").arg(db), db);
        downmixCentre_->addItem(tr("Centre off"), -99.0);
        downmixSurround_ = new QComboBox(row);
        downmixSurround_->setObjectName(QStringLiteral("downmixSurround"));
        for (double db : {-3.0, -6.0}) downmixSurround_->addItem(tr("Surrounds %1 dB").arg(db), db);
        downmixSurround_->addItem(tr("Surrounds off"), -99.0);
        preferredDownmix_ = new QComboBox(row);
        preferredDownmix_->setObjectName(QStringLiteral("preferredDownmix"));
        preferredDownmix_->addItem(tr("Downmix not stated"), QString());
        preferredDownmix_->addItem(tr("Lo/Ro preferred"), QStringLiteral("loro"));
        preferredDownmix_->addItem(tr("Lt/Rt preferred"), QStringLiteral("ltrt"));
        rl->addWidget(downmixCentre_);
        rl->addWidget(downmixSurround_);
        rl->addWidget(preferredDownmix_);
        row->setToolTip(tr("How a surround mix folds down to stereo: as Montage plays it in stereo, and as AC-3 and E-AC-3\n"
                           "exports tell decoders to (with the downmix a decoder should prefer)"));
        form->addRow(tr("Stereo downmix:"), row);
        auto* production = new QWidget(this);
        auto* pl = new QHBoxLayout(production);
        pl->setContentsMargins(0, 0, 0, 0);
        mixingLevel_ = new QSpinBox(production);
        mixingLevel_->setObjectName(QStringLiteral("mixingLevel"));
        mixingLevel_->setRange(79, 111);
        mixingLevel_->setSpecialValueText(tr("Mix level not stated"));
        mixingLevel_->setSuffix(tr(" dB SPL"));
        roomType_ = new QComboBox(production);
        roomType_->setObjectName(QStringLiteral("roomType"));
        roomType_->addItem(tr("Room not stated"), QString());
        roomType_->addItem(tr("Large room (dubbing stage)"), QStringLiteral("large"));
        roomType_->addItem(tr("Small room (flat monitor)"), QStringLiteral("small"));
        connect(mixingLevel_, &QSpinBox::valueChanged, roomType_, [this](int v) { roomType_->setEnabled(v >= 80); });
        pl->addWidget(mixingLevel_);
        pl->addWidget(roomType_);
        production->setToolTip(tr("Stated in AC-3 and E-AC-3 exports: the peak level the mix was monitored at, and the room it was mixed in"));
        form->addRow(tr("Production:"), production);
        auto surroundOnly = [this] {
            const bool surround = layoutChannels(audioLayout_->currentData().toString().toStdString()) > 2 &&
                                  !ambisonicLayout(audioLayout_->currentData().toString().toStdString());
            downmixCentre_->setEnabled(surround);
            downmixSurround_->setEnabled(surround);
            preferredDownmix_->setEnabled(surround);
        };
        connect(audioLayout_, &QComboBox::currentIndexChanged, this, surroundOnly);
        surroundOnly();
    }
    form->addRow(tr("Colour space:"), colorSpace_);
    form->addRow(tr("HDR peak:"), hdrPeak_);
    form->addRow(tr("Working space:"), workingSpace_);
    form->addRow(tr("Output transform:"), outputTransform_);
    spherical_ = new QCheckBox(tr("360° video (equirectangular)"), this);
    spherical_->setObjectName(QStringLiteral("sphericalSequence"));
    spherical_->setToolTip(tr("Exports say they are 360° to players and YouTube; 360° footage comes in whole, not as a view.\n"
                              "Use a 2:1 frame size such as 3840 x 1920 or 5760 x 2880."));
    form->addRow(tr("Projection:"), spherical_);
    vr180_ = new QCheckBox(tr("VR180 (the front half of the sphere)"), this);
    vr180_->setObjectName(QStringLiteral("vr180Sequence"));
    vr180_->setToolTip(tr("For VR180 cameras: each eye covers the half of the sphere in front. Use a 1:1 frame per eye."));
    vr180_->setEnabled(false);
    connect(spherical_, &QCheckBox::toggled, vr180_, [this](bool on) {
        vr180_->setEnabled(on);
        if (!on) vr180_->setChecked(false);
    });
    form->addRow(QString(), vr180_);
    stereo3d_ = new QCheckBox(tr("Stereoscopic 3D (a picture for each eye)"), this);
    stereo3d_->setObjectName(QStringLiteral("stereoSequence"));
    stereo3d_->setToolTip(tr("Stereo footage gives each eye its own picture and the Stereo 3D effect sets a clip's depth.\n"
                             "View › Stereo 3D chooses what the viewer shows; exports are side by side unless chosen otherwise."));
    form->addRow(tr("Stereo:"), stereo3d_);
    filmGauge_ = new QComboBox(this);
    filmGauge_->setObjectName(QStringLiteral("filmGauge"));
    filmGauge_->addItem(tr("None"), QString());
    for (const FilmGauge& g : filmGauges()) filmGauge_->addItem(language::engine(g.name), QString::fromLatin1(g.id));
    filmGauge_->setToolTip(tr("For a cut that goes back to film: the gauge its feet and frames, key numbers and film lists\n"
                              "(File › Export Film Lists) are counted in."));
    form->addRow(tr("Film:"), filmGauge_);
    shutter_ = new QSpinBox(this);
    shutter_->setObjectName(QStringLiteral("shutterAngle"));
    shutter_->setRange(0, 720);
    shutter_->setSingleStep(45);
    shutter_->setSuffix(QStringLiteral("°"));
    shutter_->setToolTip(tr("The shutter new transforms, Motion Blurs and titles' letters are blurred through, in degrees\n"
                            "of a frame (180° is open for half of it)"));
    form->addRow(tr("Shutter angle:"), shutter_);
    form->addRow(QString(), summary_);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    okButton_ = buttons->button(QDialogButtonBox::Ok);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addStretch(1);
    layout->addWidget(buttons);

    connect(name_, &QLineEdit::textChanged, this, [this] { updateSummary(); });
    connect(sizePreset_, &QComboBox::currentIndexChanged, this, [this] { applyPreset(); });
    connect(width_, &QSpinBox::valueChanged, this, [this] { selectPresetForSize(); });
    connect(height_, &QSpinBox::valueChanged, this, [this] { selectPresetForSize(); });
    connect(frameRate_, &QComboBox::currentIndexChanged, this, [this] { updateSummary(); });
    connect(sampleRate_, &QComboBox::currentIndexChanged, this, [this] { updateSummary(); });
    connect(colorSpace_, &QComboBox::currentIndexChanged, this, [this] { updateSummary(); });
    connect(colorSpace_, &QComboBox::activated, this, [this] { colorSpaceChosen_ = true; });  // (Rec.709 picked again is chosen too)
    connect(workingSpace_, &QComboBox::currentIndexChanged, this, [this] { updateSummary(); });

    setSpec(NewSequenceSpec{tr("Sequence 1")});
}

void SequenceSettingsDialog::setSpec(const NewSequenceSpec& spec) {
    updating_ = true;
    name_->setText(spec.name);
    width_->setValue(evenClamp(spec.width, kMinSize, kMaxSize));
    height_->setValue(evenClamp(spec.height, kMinSize, kMaxSize));
    updating_ = false;
    selectPresetForSize();
    selectFrameRate(spec.fps.valid() ? spec.fps : Rational{30, 1});
    selectSampleRate(spec.sampleRate > 0 ? spec.sampleRate : 48000);
    const int cs = colorSpace_->findData(QString::fromStdString(spec.colorSpace));
    colorSpace_->setCurrentIndex(cs >= 0 ? cs : 0);
    colorSpaceGiven_ = colorSpace_->currentData().toString().toStdString();
    colorSpaceChosen_ = spec.colorSpaceChosen;
    hdrPeak_->setValue(int(std::lround(spec.hdrPeakNits)));
    const int ws = workingSpace_->findData(QString::fromStdString(spec.workingSpace));
    workingSpace_->setCurrentIndex(ws >= 0 ? ws : 0);
    int ot = outputTransform_->findData(QString::fromStdString(spec.outputTransform));
    if (ot < 0 && !spec.outputTransform.empty()) {
        // (a project graded through ACES 2.0 where this OpenColorIO has not got it: kept, shown with the filmic curve)
        outputTransform_->addItem(tr("ACES 2.0 (needs OpenColorIO 2.5; filmic here)"), QString::fromStdString(spec.outputTransform));
        ot = outputTransform_->count() - 1;
    }
    outputTransform_->setCurrentIndex(ot >= 0 ? ot : 0);
    const int al = audioLayout_->findData(QString::fromStdString(spec.audioLayout));
    audioLayout_->setCurrentIndex(al >= 0 ? al : 0);
    auto pick = [](QComboBox* c, const QVariant& v) {
        int i = c->findData(v);
        if (i < 0 && v.typeId() == QMetaType::Double) {
            // (a level set another way, through MCP or a script: kept, shown as it is)
            c->addItem(QString::number(v.toDouble()) + QStringLiteral(" dB"), v);
            i = c->count() - 1;
        }
        c->setCurrentIndex(std::max(0, i));
    };
    pick(downmixCentre_, spec.downmixCentreDb <= -99 ? -99.0 : spec.downmixCentreDb);
    pick(downmixSurround_, spec.downmixSurroundDb <= -99 ? -99.0 : spec.downmixSurroundDb);
    pick(preferredDownmix_, QString::fromStdString(spec.preferredDownmix));
    mixingLevel_->setValue(spec.mixingLevel >= 80 ? spec.mixingLevel : 79);
    pick(roomType_, QString::fromStdString(spec.roomType));
    roomType_->setEnabled(spec.mixingLevel >= 80);
    spherical_->setChecked(spec.spherical);
    vr180_->setChecked(spec.spherical && spec.vr180);
    stereo3d_->setChecked(spec.stereo3d);
    const int fg = filmGauge_->findData(QString::fromStdString(spec.filmGauge));
    filmGauge_->setCurrentIndex(fg >= 0 ? fg : 0);
    shutter_->setValue(int(std::lround(std::clamp(spec.shutterAngle, 0.0, 720.0))));
    updateSummary();
}

NewSequenceSpec SequenceSettingsDialog::spec() const {
    NewSequenceSpec s;
    s.name = name_->text().trimmed();
    s.width = evenClamp(width_->value(), kMinSize, kMaxSize);
    s.height = evenClamp(height_->value(), kMinSize, kMaxSize);
    const QPoint r = frameRate_->currentData().toPoint();
    s.fps = Rational{r.x(), r.y()};
    s.sampleRate = sampleRate_->currentData().toInt();
    s.colorSpace = colorSpace_->currentData().toString().toStdString();
    s.colorSpaceChosen = colorSpaceChosen_ || s.colorSpace != colorSpaceGiven_;
    s.hdrPeakNits = hdrPeak_->value();
    s.workingSpace = workingSpace_->currentData().toString().toStdString();
    s.outputTransform = outputTransform_->currentData().toString().toStdString();
    s.audioLayout = audioLayout_->currentData().toString().toStdString();
    s.spherical = spherical_->isChecked();
    s.vr180 = s.spherical && vr180_->isChecked();
    s.stereo3d = stereo3d_->isChecked();
    s.filmGauge = filmGauge_->currentData().toString().toStdString();
    s.downmixCentreDb = downmixCentre_->currentData().toDouble();
    s.downmixSurroundDb = downmixSurround_->currentData().toDouble();
    s.preferredDownmix = preferredDownmix_->currentData().toString().toStdString();
    s.mixingLevel = mixingLevel_->value() >= 80 ? mixingLevel_->value() : 0;
    s.roomType = s.mixingLevel ? roomType_->currentData().toString().toStdString() : std::string();
    s.shutterAngle = shutter_->value();
    return s;
}

void SequenceSettingsDialog::setFrameRateLocked(bool locked, const QString& reason) {
    frameRate_->setEnabled(!locked);
    frameRate_->setToolTip(locked ? reason : QString());
}

void SequenceSettingsDialog::selectPresetForSize() {
    if (updating_) return;
    const QSize size(width_->value(), height_->value());
    int index = sizePreset_->count() - 1;  // Custom
    for (int i = 0; i < sizePreset_->count() - 1; ++i)
        if (sizePreset_->itemData(i).toSize() == size) index = i;
    updating_ = true;
    sizePreset_->setCurrentIndex(index);
    updating_ = false;
    updateSummary();
}

void SequenceSettingsDialog::applyPreset() {
    if (updating_) return;
    const QSize size = sizePreset_->currentData().toSize();
    if (size.isValid()) {
        updating_ = true;
        width_->setValue(size.width());
        height_->setValue(size.height());
        updating_ = false;
    }
    updateSummary();
}

void SequenceSettingsDialog::selectFrameRate(Rational fps) {
    for (int i = 0; i < frameRate_->count(); ++i) {
        const QPoint r = frameRate_->itemData(i).toPoint();
        // Compare by value so 48/2 matches 24/1.
        if (int64_t(r.x()) * fps.den == int64_t(fps.num) * r.y()) {
            frameRate_->setCurrentIndex(i);
            return;
        }
    }
    // Rates outside the standard list (e.g. from an imported project) are kept as an extra entry.
    frameRate_->addItem(tr("%1 fps").arg(fpsLabel(fps)), QPoint(fps.num, fps.den));
    frameRate_->setCurrentIndex(frameRate_->count() - 1);
}

void SequenceSettingsDialog::selectSampleRate(int rate) {
    int index = sampleRate_->findData(rate);
    if (index < 0) {
        sampleRate_->addItem(tr("%1 Hz").arg(rate), rate);
        index = sampleRate_->count() - 1;
    }
    sampleRate_->setCurrentIndex(index);
}

void SequenceSettingsDialog::updateSummary() {
    const NewSequenceSpec s = spec();
    QStringList parts;
    parts << tr("Aspect %1").arg(aspectLabel(s.width, s.height));
    parts << (isDropFrameRate(s.fps) ? tr("drop-frame timecode") : tr("non-drop-frame timecode"));
    parts << tr("%1 kHz stereo").arg(QString::number(s.sampleRate / 1000.0, 'g', 4));
    const ColorSpace* cs = findColorSpace(s.colorSpace);
    hdrPeak_->setEnabled(cs && cs->transfer == Transfer::Pq);
    if (cs && cs->hdr()) parts << tr("HDR");
    outputTransform_->setEnabled(!s.workingSpace.empty());
    if (!s.workingSpace.empty()) parts << tr("graded scene-referred");
    summary_->setText(parts.join(QStringLiteral("  ·  ")));
    if (okButton_) okButton_->setEnabled(!s.name.isEmpty());
}

bool SequenceSettingsDialog::editActive(EditorState* state, QWidget* parent) {
    if (!state || !state->sequence()) return false;
    const Sequence& seq = *state->sequence();
    NewSequenceSpec before{QString::fromStdString(seq.name), seq.width, seq.height, seq.fps, seq.sampleRate,
                           seq.colorSpace, seq.colorSpaceChosen, seq.hdrPeakNits, seq.audioLayout, seq.spherical, seq.vr180, seq.stereo3d,
                           seq.filmGauge, seq.workingSpace, seq.outputTransform};
    before.downmixCentreDb = seq.downmixCentreDb, before.downmixSurroundDb = seq.downmixSurroundDb;
    before.preferredDownmix = seq.preferredDownmix;
    before.mixingLevel = seq.mixingLevel, before.roomType = seq.roomType;
    before.shutterAngle = seq.shutterAngle;

    SequenceSettingsDialog dlg(parent);
    dlg.setWindowTitle(tr("Sequence Settings"));
    dlg.setSpec(before);
    const bool hasClips = std::any_of(seq.videoTracks.begin(), seq.videoTracks.end(),
                                      [](const Track& t) { return !t.clips.empty(); }) ||
                          std::any_of(seq.audioTracks.begin(), seq.audioTracks.end(),
                                      [](const Track& t) { return !t.clips.empty(); });
    if (hasClips) dlg.setFrameRateLocked(true, tr("The frame rate cannot be changed once the sequence contains clips"));
    if (dlg.exec() != QDialog::Accepted) return false;

    const NewSequenceSpec after = dlg.spec();
    if (after.name == before.name && after.width == before.width && after.height == before.height &&
        after.fps == before.fps && after.sampleRate == before.sampleRate && after.colorSpace == before.colorSpace &&
        after.colorSpaceChosen == before.colorSpaceChosen &&
        after.hdrPeakNits == before.hdrPeakNits && after.audioLayout == before.audioLayout && after.spherical == before.spherical &&
        after.vr180 == before.vr180 && after.stereo3d == before.stereo3d && after.filmGauge == before.filmGauge &&
        after.workingSpace == before.workingSpace && after.outputTransform == before.outputTransform &&
        after.downmixCentreDb == before.downmixCentreDb && after.downmixSurroundDb == before.downmixSurroundDb &&
        after.preferredDownmix == before.preferredDownmix && after.mixingLevel == before.mixingLevel && after.roomType == before.roomType &&
        (after.shutterAngle == before.shutterAngle || std::lround(before.shutterAngle) == after.shutterAngle))
        return false;

    const std::string name = after.name.toStdString();
    return state->edit(tr("Sequence Settings"), [=](Project& p, Sequence& s) {
        s.name = name;
        s.width = after.width;
        s.height = after.height;
        s.fps = after.fps;
        s.sampleRate = after.sampleRate;
        s.colorSpace = after.colorSpace;
        s.colorSpaceChosen = after.colorSpaceChosen;
        s.hdrPeakNits = after.hdrPeakNits;
        s.audioLayout = after.audioLayout;
        s.spherical = after.spherical;
        s.vr180 = after.vr180;
        s.stereo3d = after.stereo3d;
        s.filmGauge = after.filmGauge;
        s.workingSpace = after.workingSpace;
        s.outputTransform = after.outputTransform;
        s.downmixCentreDb = after.downmixCentreDb, s.downmixSurroundDb = after.downmixSurroundDb;
        s.preferredDownmix = after.preferredDownmix;
        s.mixingLevel = after.mixingLevel, s.roomType = after.roomType;
        // (a shutter set another way, between whole degrees, kept unless it was changed here)
        if (std::lround(before.shutterAngle) != after.shutterAngle) s.shutterAngle = after.shutterAngle;
        // Keep the media item that represents this sequence (for nesting) in sync.
        for (MediaItem& m : p.media) {
            if (m.kind != MediaKind::Sequence || m.sequenceId != s.id) continue;
            m.name = name;
            m.width = after.width;
            m.height = after.height;
            m.fps = after.fps;
        }
        return true;
    });
}

std::optional<NewSequenceSpec> SequenceSettingsDialog::askNew(QWidget* parent, const QString& defaultName) {
    QSettings settings = appSettings();
    NewSequenceSpec spec;
    spec.name = defaultName.isEmpty() ? tr("Sequence") : defaultName;
    spec.width = settings.value(QStringLiteral("newSequence/width"), spec.width).toInt();
    spec.height = settings.value(QStringLiteral("newSequence/height"), spec.height).toInt();
    spec.fps.num = settings.value(QStringLiteral("newSequence/fpsNum"), spec.fps.num).toInt();
    spec.fps.den = settings.value(QStringLiteral("newSequence/fpsDen"), spec.fps.den).toInt();
    spec.sampleRate = settings.value(QStringLiteral("newSequence/sampleRate"), spec.sampleRate).toInt();
    spec.colorSpace = settings.value(QStringLiteral("newSequence/colorSpace"), QStringLiteral("rec709")).toString().toStdString();
    spec.hdrPeakNits = settings.value(QStringLiteral("newSequence/hdrPeakNits"), spec.hdrPeakNits).toDouble();
    spec.audioLayout = settings.value(QStringLiteral("newSequence/audioLayout"), QStringLiteral("stereo")).toString().toStdString();

    SequenceSettingsDialog dlg(parent);
    dlg.setWindowTitle(tr("New Sequence"));
    dlg.setSpec(spec);
    dlg.name_->selectAll();
    if (dlg.exec() != QDialog::Accepted) return std::nullopt;

    spec = dlg.spec();
    settings.setValue(QStringLiteral("newSequence/width"), spec.width);
    settings.setValue(QStringLiteral("newSequence/height"), spec.height);
    settings.setValue(QStringLiteral("newSequence/fpsNum"), spec.fps.num);
    settings.setValue(QStringLiteral("newSequence/fpsDen"), spec.fps.den);
    settings.setValue(QStringLiteral("newSequence/sampleRate"), spec.sampleRate);
    settings.setValue(QStringLiteral("newSequence/colorSpace"), QString::fromStdString(spec.colorSpace));
    settings.setValue(QStringLiteral("newSequence/hdrPeakNits"), spec.hdrPeakNits);
    settings.setValue(QStringLiteral("newSequence/audioLayout"), QString::fromStdString(spec.audioLayout));
    return spec;
}

}  // namespace montage
