#include "QualityCheckDialog.h"
#include "SpellUi.h"
#include "WorkThreads.h"
#include "render/Intelligibility.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QEventLoop>
#include <QFileDialog>
#include <QFileInfo>
#include <QLineEdit>
#include <QMessageBox>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QProgressDialog>
#include <QPushButton>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent>
#include <atomic>
#include <cmath>
#include <memory>

#include "EditorState.h"
#include "ExportPath.h"
#include "Settings.h"
#include "core/History.h"

namespace montage {

namespace {

QDoubleSpinBox* seconds(double value, QWidget* parent) {
    auto* s = new QDoubleSpinBox(parent);
    s->setRange(0.1, 600);
    s->setDecimals(1);
    s->setSingleStep(0.5);
    s->setSuffix(QObject::tr(" s"));
    s->setValue(value);
    return s;
}

}  // namespace

QualityCheckDialog::QualityCheckDialog(EditorState* state, QWidget* parent) : QDialog(parent), state_(state) {
    setWindowTitle(tr("Quality Check"));
    auto* layout = new QVBoxLayout(this);
    auto* form = new QFormLayout;
    range_ = new QComboBox(this);
    range_->setObjectName(QStringLiteral("qcRange"));
    range_->addItem(tr("Whole sequence"));
    range_->addItem(tr("In to Out"));
    const Sequence* s = state_->sequence();
    if (s && s->inPoint >= 0 && s->outPoint >= 0) range_->setCurrentIndex(1);
    else range_->setItemData(1, 0, Qt::UserRole - 1);  // disabled without In and Out
    form->addRow(tr("Range:"), range_);

    flashing_ = new QCheckBox(tr("Flashing that can trigger seizures (ITU-R BT.1702, Ofcom, WCAG)"), this);
    flashing_->setObjectName(QStringLiteral("qcFlashing"));
    flashing_->setChecked(true);
    levels_ = new QCheckBox(tr("Levels outside EBU R103"), this);
    levels_->setObjectName(QStringLiteral("qcLevels"));
    levels_->setChecked(true);
    form->addRow(tr("Picture:"), flashing_);
    form->addRow(QString(), levels_);
    auto row = [&](QCheckBox*& box, QDoubleSpinBox*& spin, const QString& text, const char* name, double value, bool on) {
        auto* w = new QWidget(this);
        auto* h = new QHBoxLayout(w);
        h->setContentsMargins(0, 0, 0, 0);
        box = new QCheckBox(text, w);
        box->setObjectName(QString::fromLatin1(name));
        box->setChecked(on);
        spin = seconds(value, w);
        spin->setObjectName(QString::fromLatin1(name) + QStringLiteral("Seconds"));
        connect(box, &QCheckBox::toggled, spin, &QWidget::setEnabled);
        h->addWidget(box);
        h->addWidget(spin);
        h->addStretch();
        return w;
    };
    form->addRow(QString(), row(black_, blackSeconds_, tr("Black for at least"), "qcBlack", 1.0, true));
    form->addRow(QString(), row(freeze_, freezeSeconds_, tr("Frozen for at least"), "qcFreeze", 5.0, true));
    focus_ = new QCheckBox(tr("Soft focus and motion blur"), this);
    focus_->setObjectName(QStringLiteral("qcFocus"));
    focus_->setToolTip(tr("Stretches of a shot well under its own best, shots well under the other angles of their scene (from "
                          "Group Shots, else the media's scene and camera), and blur that ran one way. Each frame is measured at up "
                          "to 960 pixels wide, so this takes longer than the other picture checks."));
    form->addRow(QString(), focus_);
    form->addRow(tr("Sound:"), row(silence_, silenceSeconds_, tr("Silent for at least"), "qcSilence", 2.0, true));
    clipping_ = new QCheckBox(tr("Clipping (sound at full scale)"), this);
    clipping_->setObjectName(QStringLiteral("qcClipping"));
    clipping_->setChecked(true);
    form->addRow(QString(), clipping_);
    phase_ = new QCheckBox(tr("Out of phase or a channel inverted (lost in a mono fold-down)"), this);
    phase_->setObjectName(QStringLiteral("qcPhase"));
    phase_->setChecked(true);
    form->addRow(QString(), phase_);
    dcOffset_ = new QCheckBox(tr("DC offset (above -40 dBFS)"), this);
    dcOffset_->setObjectName(QStringLiteral("qcDcOffset"));
    dcOffset_->setChecked(true);
    form->addRow(QString(), dcOffset_);
    loudness_ = new QComboBox(this);
    loudness_->setObjectName(QStringLiteral("qcLoudness"));
    loudness_->addItem(tr("Not checked"), QPointF(0, 0));
    loudness_->addItem(tr("Streaming: -14 LUFS, -1 dBTP"), QPointF(-14, -1));
    loudness_->addItem(tr("Podcast: -16 LUFS, -1 dBTP"), QPointF(-16, -1));
    loudness_->addItem(tr("EBU R128: -23 LUFS, -1 dBTP"), QPointF(-23, -1));
    loudness_->addItem(tr("ATSC A/85: -24 LKFS, -2 dBTP"), QPointF(-24, -2));
    loudness_->addItem(tr("Netflix: -27 ±2 LKFS dialogue, -2 dBTP"), QPointF(-27, -2));
    loudness_->setItemData(loudness_->count() - 1, true, Qt::UserRole + 1);  // (measured on the dialogue, within 2 LU)
    // Cinema: Leq(M) (ISO 21727) under the trailer and advertising limits.
    loudness_->addItem(tr("Cinema trailer: 85 Leq(M)"), QPointF(0, 0));
    loudness_->setItemData(loudness_->count() - 1, 85.0, Qt::UserRole + 2);
    loudness_->addItem(tr("Cinema advertising: 82 Leq(M)"), QPointF(0, 0));
    loudness_->setItemData(loudness_->count() - 1, 82.0, Qt::UserRole + 2);
    form->addRow(tr("Loudness:"), loudness_);
    {
        // Dialogue intelligibility (render/Intelligibility.h): under the chosen preset's red line for at least a time.
        QWidget* w = row(intelligibility_, intelligibilitySeconds_, tr("Dialogue hard to follow for at least"), "qcIntelligibility", 2.0, false);
        intelligibilityPreset_ = new QComboBox(w);
        intelligibilityPreset_->setObjectName(QStringLiteral("qcIntelligibilityPreset"));
        for (const std::string& name : intelligibilityPresetNames()) {
            IntelligibilityLimits l;
            intelligibilityPreset(name, l);
            intelligibilityPreset_->addItem(tr("%1 (under %2)").arg(QString::fromStdString(name)).arg(l.poor, 0, 'f', 2), l.poor);
        }
        intelligibilityPreset_->setEnabled(false);
        intelligibilitySeconds_->setEnabled(false);
        connect(intelligibility_, &QCheckBox::toggled, intelligibilityPreset_, &QWidget::setEnabled);
        static_cast<QHBoxLayout*>(w->layout())->insertWidget(2, intelligibilityPreset_);
        intelligibility_->setToolTip(tr("Where the music and effects make the dialogue hard to follow (the Speech Intelligibility Index). "
                                        "The dialogue is what the Dialogue clips play"));
        form->addRow(tr("Dialogue:"), w);
    }
    spelling_ = new QCheckBox(tr("Spelling in captions and titles"), this);
    spelling_->setObjectName(QStringLiteral("qcSpelling"));
    spelling_->setChecked(true);
    form->addRow(tr("Text:"), spelling_);
    {
        // For captions for the deaf and hard of hearing: loud sound outside speech that no caption describes.
        QWidget* w = row(uncaptioned_, uncaptionedSeconds_, tr("Sound without a caption for at least"), "qcUncaptioned", 3.0, false);
        uncaptionedSeconds_->setEnabled(false);
        uncaptioned_->setToolTip(tr("For captions for the deaf and hard of hearing (SDH): sound louder than -40 dBFS, outside the "
                                    "transcribed speech, that no caption of the shown track describes"));
        form->addRow(QString(), w);
    }
    sync_ = new QCheckBox(tr("Linked clips out of sync"), this);
    sync_->setObjectName(QStringLiteral("qcSync"));
    sync_->setChecked(true);
    form->addRow(tr("Sync:"), sync_);
    {
        // Compare Encode (render/EncodeCompare.h): a delivered file against the sequence's own render.
        auto* w = new QWidget(this);
        auto* h = new QHBoxLayout(w);
        h->setContentsMargins(0, 0, 0, 0);
        compareFile_ = new QLineEdit(w);
        compareFile_->setObjectName(QStringLiteral("qcCompareFile"));
        compareFile_->setPlaceholderText(tr("A delivered file to compare with the sequence (optional)"));
        auto* browse = new QPushButton(tr("Browse…"), w);
        browse->setObjectName(QStringLiteral("qcCompareBrowse"));
        connect(browse, &QPushButton::clicked, this, [this] {
            const QString f = QFileDialog::getOpenFileName(this, tr("Compare Encode"), QFileInfo(compareFile_->text()).absolutePath(),
                                                           tr("Video (*.mp4 *.mov *.mxf *.mkv *.m4v *.ts *.y4m *.webm);;All files (*)"));
            if (!f.isEmpty()) compareFile_->setText(f);
        });
        h->addWidget(compareFile_, 1);
        h->addWidget(browse);
        // (as the export made it: its Exact Y′CbCr conversion, remembered from the Export dialog)
        exactYcbcr_ = new QCheckBox(tr("Exact Y′CbCr"), w);
        exactYcbcr_->setObjectName(QStringLiteral("qcExactYcbcr"));
        exactYcbcr_->setChecked(appSettings().value("export/exactYcbcr", false).toBool());
        exactYcbcr_->setToolTip(tr("Make the sequence's render into the encode's Y′CbCr by the exact formula, as an export with "
                                   "Exact Y′CbCr conversion does, instead of by the export's scaler, so an encode made that way is "
                                   "measured against what it was made from"));
        h->addWidget(exactYcbcr_);
        compareFile_->setToolTip(tr("Set the encode against the sequence's own render, aligned and compared frame by frame: PSNR, "
                                    "SSIM, MS-SSIM and the colour difference ΔICtCp (ITU-R BT.2124)%1")
                                     .arg(vmafAvailable() ? tr(", and VMAF") : QString()));
        form->addRow(tr("Encode:"), w);
        {
            // The buffer model (render/HrdCheck.h): an H.264, HEVC or MPEG-2 file against its HRD or VBV.
            auto* bw = new QWidget(this);
            auto* bh = new QHBoxLayout(bw);
            bh->setContentsMargins(0, 0, 0, 0);
            hrdFile_ = new QLineEdit(bw);
            hrdFile_->setObjectName(QStringLiteral("qcHrdFile"));
            hrdFile_->setPlaceholderText(tr("An H.264, HEVC or MPEG-2 file to check against its buffer model (optional)"));
            hrdFile_->setToolTip(tr("Runs the file's pictures through the buffer its stream states (the HRD of H.264 and HEVC, the VBV of "
                                    "MPEG-2), at a constant or a variable rate, and reports each frame where it would run dry or overflow, "
                                    "as broadcast ingest checks. A stream that states none is checked against its level's limits."));
            auto* hb = new QPushButton(tr("Browse…"), bw);
            hb->setObjectName(QStringLiteral("qcHrdBrowse"));
            connect(hb, &QPushButton::clicked, this, [this] {
                const QString start = hrdFile_->text().isEmpty() ? compareFile_->text() : hrdFile_->text();
                const QString f = QFileDialog::getOpenFileName(this, tr("Buffer Model"), QFileInfo(start).absolutePath(),
                                                               tr("Video (*.mp4 *.mov *.mxf *.mkv *.m4v *.ts *.264 *.265 *.m2v);;All files (*)"));
                if (!f.isEmpty()) hrdFile_->setText(f);
            });
            bh->addWidget(hrdFile_, 1);
            bh->addWidget(hb);
            form->addRow(tr("Buffer model:"), bw);
        }

        auto* lw = new QWidget(this);
        auto* lh = new QHBoxLayout(lw);
        lh->setContentsMargins(0, 0, 0, 0);
        auto spin = [&](const char* name, const QString& prefix, double max, int decimals, const QString& suffix) {
            auto* sp = new QDoubleSpinBox(lw);
            sp->setObjectName(QString::fromLatin1(name));
            sp->setRange(0, max);
            sp->setDecimals(decimals);
            sp->setPrefix(prefix);
            sp->setSuffix(suffix);
            sp->setSpecialValueText(prefix + tr("off"));
            return sp;
        };
        qualityPreset_ = new QComboBox(lw);
        qualityPreset_->setObjectName(QStringLiteral("qcQualityPreset"));
        // Limits: lowest worst-frame PSNR (dB), largest ΔICtCp, lowest VMAF.
        struct Preset { const char* name; double psnr, itp, vmaf; };
        const Preset presets[] = {{QT_TR_NOOP("No limits"), 0, 0, 0},
                                  {QT_TR_NOOP("Mezzanine: PSNR 45 dB, ΔICtCp 1"), 45, 1, 0},
                                  {QT_TR_NOOP("Broadcast: PSNR 38 dB, ΔICtCp 2"), 38, 2, 0},
                                  {QT_TR_NOOP("Streaming: PSNR 33 dB, ΔICtCp 3, VMAF 80"), 33, 3, 80}};
        for (const Preset& pr : presets) {
            if (pr.vmaf > 0 && !vmafAvailable()) continue;
            qualityPreset_->addItem(tr(pr.name), QVariantList{pr.psnr, pr.itp, pr.vmaf});
        }
        minPsnr_ = spin("qcMinPsnr", tr("PSNR ≥ "), 100, 1, tr(" dB"));
        maxDeltaItp_ = spin("qcMaxDeltaItp", tr("ΔICtCp ≤ "), 100, 1, QString());
        minVmaf_ = spin("qcMinVmaf", tr("VMAF ≥ "), 100, 1, QString());
        vmaf_ = new QCheckBox(tr("VMAF"), lw);
        vmaf_->setObjectName(QStringLiteral("qcVmaf"));
        vmaf_->setChecked(vmafAvailable());
        vmaf_->setToolTip(tr("VMAF (libvmaf %1, its v1 model) as well; HDR encodes only where libvmaf has an HDR model").arg(QString::fromStdString(vmafVersion())));
        vmafQuick_ = new QCheckBox(tr("Quick"), lw);
        vmafQuick_->setObjectName(QStringLiteral("qcVmafQuick"));
        vmafQuick_->setToolTip(tr("VMAF scored on every fourth frame only, which takes less time; the frames between still count towards "
                                  "its motion, and the other measures are of every frame"));
        vmafEstimate_ = new QLabel(lw);
        vmafEstimate_->setObjectName(QStringLiteral("qcVmafEstimate"));
        if (!vmafAvailable()) {
            vmaf_->setEnabled(false);
            minVmaf_->setEnabled(false);
            vmaf_->setToolTip(tr("This copy of Montage was built without libvmaf"));
        }
        vmafQuick_->setEnabled(vmaf_->isEnabled() && vmaf_->isChecked());
        connect(vmaf_, &QCheckBox::toggled, this, [this](bool on) {
            vmafQuick_->setEnabled(on && vmaf_->isEnabled());
            updateVmafEstimate();
        });
        connect(vmafQuick_, &QCheckBox::toggled, this, [this] { updateVmafEstimate(); });
        connect(compareFile_, &QLineEdit::textChanged, this, [this] { updateVmafEstimate(); });
        connect(range_, &QComboBox::currentIndexChanged, this, [this] { updateVmafEstimate(); });
        connect(qualityPreset_, &QComboBox::currentIndexChanged, this, [this] {
            const QVariantList v = qualityPreset_->currentData().toList();
            if (v.size() != 3) return;
            minPsnr_->setValue(v[0].toDouble());
            maxDeltaItp_->setValue(v[1].toDouble());
            minVmaf_->setValue(v[2].toDouble());
            if (v[2].toDouble() > 0) vmaf_->setChecked(true);
        });
        lh->addWidget(qualityPreset_);
        lh->addWidget(minPsnr_);
        lh->addWidget(maxDeltaItp_);
        lh->addWidget(minVmaf_);
        lh->addWidget(vmaf_);
        lh->addWidget(vmafQuick_);
        lh->addWidget(vmafEstimate_);
        lh->addStretch();
        form->addRow(tr("Limits:"), lw);
    }
    layout->addLayout(form);

    auto* check = new QPushButton(tr("Check"), this);
    check->setObjectName(QStringLiteral("qcRun"));
    check->setDefault(true);
    connect(check, &QPushButton::clicked, this, [this] { runCheck(); });
    layout->addWidget(check, 0, Qt::AlignLeft);

    table_ = new QTableWidget(0, 3, this);
    table_->setObjectName(QStringLiteral("qcIssues"));
    table_->setHorizontalHeaderLabels({tr("Start"), tr("End"), tr("Problem")});
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->verticalHeader()->hide();
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setMinimumSize(560, 180);
    connect(table_, &QTableWidget::cellDoubleClicked, this, [this](int r, int) { activate(r); });
    layout->addWidget(table_, 1);
    summary_ = new QLabel(tr("Choose the checks and press Check."), this);
    summary_->setObjectName(QStringLiteral("qcSummary"));
    summary_->setWordWrap(true);
    layout->addWidget(summary_);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    markers_ = buttons->addButton(tr("Add Markers"), QDialogButtonBox::ActionRole);
    markers_->setObjectName(QStringLiteral("qcMarkers"));
    markers_->setEnabled(false);
    connect(markers_, &QPushButton::clicked, this, [this] { addMarkers(); });
    report_ = buttons->addButton(tr("Save Quality Report…"), QDialogButtonBox::ActionRole);
    report_->setObjectName(QStringLiteral("qcQualityReport"));
    report_->setEnabled(false);
    connect(report_, &QPushButton::clicked, this, [this] {
        QString base = exportFileName(state_, this, tr("Save Quality Report"), QFileInfo(compareFile_->text()).completeBaseName() + "-quality",
                                      tr("Quality report (*.pdf)"));
        if (base.isEmpty()) return;
        if (base.endsWith(".pdf", Qt::CaseInsensitive) || base.endsWith(".csv", Qt::CaseInsensitive)) base.chop(4);
        saveQualityReport(base);
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
}

// About how long VMAF will take over the sequence's frames (or In to Out) at the encode's size (the sequence's when the
// file cannot be read), worked out in the background (the first time, libvmaf runs for a moment) and shown beside the box.
void QualityCheckDialog::updateVmafEstimate() {
    const Sequence* seq = state_->sequence();
    const int asked = ++estimateAsked_;
    vmafEstimate_->clear();
    if (!seq || !vmafAvailable() || !vmaf_->isChecked() || compareFile_->text().trimmed().isEmpty()) return;
    const bool range = range_->currentIndex() == 1 && seq->inPoint >= 0 && seq->outPoint >= 0;
    const int64_t frames = range ? seq->outPoint + 1 - seq->inPoint : seq->duration();
    const int w = seq->width, h = seq->height, every = vmafQuick_->isChecked() ? 4 : 1;
    auto* watcher = new QFutureWatcher<double>(this);
    connect(watcher, &QFutureWatcher<double>::finished, this, [this, watcher, asked] {
        watcher->deleteLater();
        const double seconds = watcher->result();
        if (asked != estimateAsked_ || seconds <= 0) return;
        vmafEstimate_->setText(seconds < 90 ? tr("VMAF: about %1 s").arg(std::max(1, int(std::lround(seconds))))
                                            : tr("VMAF: about %1 min").arg(int(std::lround(seconds / 60))));
    });
    const std::string file = compareFile_->text().trimmed().toStdString();
    watcher->setFuture(QtConcurrent::run([file, w, h, frames, every] {
        QualityPicture pic;
        const bool read = QFileInfo::exists(QString::fromStdString(file)) && probePictureFile(file, pic, CompareOptions{});
        return vmafSecondsEstimate(read ? pic.width : w, read ? pic.height : h, frames, every);
    }));
}

QcSettings QualityCheckDialog::settings() const {
    QcSettings q;
    q.flashing = flashing_->isChecked();
    q.levels = levels_->isChecked();
    q.blackSeconds = black_->isChecked() ? blackSeconds_->value() : 0;
    q.freezeSeconds = freeze_->isChecked() ? freezeSeconds_->value() : 0;
    q.focus = focus_->isChecked();
    q.silenceSeconds = silence_->isChecked() ? silenceSeconds_->value() : 0;
    q.clipping = clipping_->isChecked();
    q.phase = phase_->isChecked();
    q.dcOffsetDb = dcOffset_->isChecked() ? -40 : 0;
    const QPointF target = loudness_->currentData().toPointF();
    q.loudnessTarget = target.x();
    q.peakCeiling = target.y();
    q.dialogueGated = loudness_->currentData(Qt::UserRole + 1).toBool();
    if (q.dialogueGated) q.loudnessTolerance = 2;
    q.leqmLimit = loudness_->currentData(Qt::UserRole + 2).toDouble();
    q.spelling = spelling_->isChecked();
    q.uncaptionedSeconds = uncaptioned_->isChecked() ? uncaptionedSeconds_->value() : 0;
    q.sync = sync_->isChecked();
    q.intelligibility = intelligibility_->isChecked() ? intelligibilityPreset_->currentData().toDouble() : 0;
    q.intelligibilitySeconds = intelligibilitySeconds_->value();
    q.titleLanguage = titleSpellingLanguage().toStdString();
    q.compareFile = compareFile_->text().trimmed().toStdString();
    q.hrdFile = hrdFile_->text().trimmed().toStdString();
    if (!vmaf_->isChecked() || !vmafAvailable()) q.compareMetrics &= ~unsigned(MetricVmaf);
    q.compareVmafEvery = vmafQuick_->isChecked() ? 4 : 1;
    q.compareExactYcbcr = exactYcbcr_->isChecked();
    q.qualityLimits.minPsnr = minPsnr_->value();
    q.qualityLimits.maxDeltaItp = maxDeltaItp_->value();
    q.qualityLimits.minVmaf = vmafAvailable() ? minVmaf_->value() : 0;
    return q;
}

bool QualityCheckDialog::runCheck() {
    const Sequence* seq = state_->sequence();
    if (!seq) return false;
    const bool range = range_->currentIndex() == 1 && seq->inPoint >= 0 && seq->outPoint >= 0;
    const FrameTime in = range ? seq->inPoint : 0, out = range ? seq->outPoint + 1 : -1;
    const QcSettings q = settings();
    const Project project = state_->project();
    const Sequence sequence = *seq;
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    auto done = std::make_shared<std::atomic<int>>(0);
    QProgressDialog progress(tr("Checking the sequence…"), tr("Cancel"), 0, 1000, this);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(400);
    connect(&progress, &QProgressDialog::canceled, &progress, [cancel] { *cancel = true; });
    QTimer tick;
    connect(&tick, &QTimer::timeout, &progress, [&progress, done] { progress.setValue(done->load()); });
    tick.start(100);
    QFutureWatcher<std::vector<QcIssue>> watcher;
    QEventLoop wait;
    connect(&watcher, &QFutureWatcher<std::vector<QcIssue>>::finished, &wait, &QEventLoop::quit);
    const uint64_t revision = state_->history().revision();
    auto comparison = std::make_shared<EncodeComparison>();
    auto hrd = std::make_shared<HrdReport>();
    watcher.setFuture(QtConcurrent::run(longWork(), [project, sequence, in, out, q, cancel, done, comparison, hrd] {
        return qualityCheck(project, sequence, in, out, q, [done](double f) { *done = int(f * 999); }, cancel.get(), comparison.get(), hrd.get());
    }));
    if (!watcher.isFinished()) wait.exec();
    tick.stop();
    disconnect(&progress, &QProgressDialog::canceled, nullptr, nullptr);
    progress.close();
    if (*cancel) return false;
    issues_ = watcher.result();

    const Rational fps = sequence.fps;
    auto tc = [&](FrameTime f) { return QString::fromStdString(formatTimecode(f, fps)); };
    table_->setRowCount(int(issues_.size()));
    for (int r = 0; r < int(issues_.size()); ++r) {
        const QcIssue& i = issues_[size_t(r)];
        table_->setItem(r, 0, new QTableWidgetItem(tc(i.start)));
        table_->setItem(r, 1, new QTableWidgetItem(tc(i.end)));
        table_->setItem(r, 2, new QTableWidgetItem(QString::fromStdString(i.text)));
    }
    comparison_ = *comparison;
    QString text = issues_.empty() ? tr("No problems found.") : tr("%n problem(s) found. Double-click one to go to it.", nullptr, int(issues_.size()));
    if (comparison_.ok) {
        auto num = [](double v, int d) { return std::isinf(v) ? QStringLiteral("∞") : QString::number(v, 'f', d); };
        text += ' ' + tr("Encode (%1): PSNR %2 dB, worst %3 dB; SSIM %4; MS-SSIM %5; ΔICtCp %6")
                          .arg(QString::fromStdString(comparison_.format), num(comparison_.mean.psnrY, 2), num(comparison_.worst.psnrY, 2),
                               num(comparison_.mean.ssim, 4), num(comparison_.mean.msSsim, 4), num(comparison_.mean.deltaItp, 2));
        if (comparison_.vmafScored) text += tr("; VMAF %1").arg(num(comparison_.mean.vmaf, 1));
        else if (!comparison_.vmafNote.empty()) text += tr("; VMAF not measured: no HDR VMAF model");
        if (comparison_.offset) text += ' ' + tr("(the encode is %n frame(s) off the sequence)", nullptr, std::abs(comparison_.offset));
        emit compared(sequence.id, revision);
    }
    if (!q.hrdFile.empty()) text += ' ' + tr("Buffer model: %1.").arg(QString::fromStdString(hrd->summary()));
    summary_->setText(text);
    markers_->setEnabled(!issues_.empty() || (comparison_.ok && !comparison_.worstFrames.empty()));
    report_->setEnabled(comparison_.ok);
    return true;
}

int QualityCheckDialog::addMarkers() {
    const bool worst = comparison_.ok && !comparison_.worstFrames.empty();
    if (issues_.empty() && !worst) return 0;
    const std::vector<QcIssue> issues = issues_;
    const EncodeComparison c = comparison_;
    int added = 0;
    state_->edit(tr("Quality Check Markers"), [&](Project&, Sequence& s) {
        added = addQcMarkers(s, issues);
        if (worst) added += addWorstFrameMarkers(s, c);
        return true;
    });
    state_->message(tr("Marked %n problem(s) on the timeline", nullptr, added), 5000);
    return added;
}

bool QualityCheckDialog::saveQualityReport(const QString& base) {
    if (!comparison_.ok) return false;
    const Sequence* s = state_->sequence();
    std::string e;
    if (!writeQualityCsv((base + ".csv").toStdString(), comparison_, s, &e) ||
        !writeQualityPdf((base + ".pdf").toStdString(), comparison_, s ? s->name : std::string(), settings().qualityLimits, s, &e)) {
        QMessageBox::warning(this, tr("Save Quality Report"), QString::fromStdString(e));
        return false;
    }
    state_->message(tr("Wrote %1.pdf and .csv").arg(base), 5000);
    return true;
}

void QualityCheckDialog::activate(int row) {
    if (row < 0 || row >= int(issues_.size())) return;
    state_->setPlayhead(issues_[size_t(row)].start);
}

}  // namespace montage
