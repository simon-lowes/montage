#include "SimpleExportButton.h"

#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMenu>
#include <QMessageBox>
#include <QStandardPaths>
#include <atomic>
#include <memory>

#include "EditorState.h"
#include "ExportPath.h"
#include "Settings.h"
#include "WorkProgress.h"

namespace montage {

namespace {

const char* const kFolderKey = "simple/exportFolder";

struct ShapeEntry {
    ExportShape shape;
    const char* name;  // objectName
};
constexpr ShapeEntry kShapes[] = {{ExportShape::Phone, "simpleExportPhone"},
                                  {ExportShape::Widescreen, "simpleExportWidescreen"},
                                  {ExportShape::Square, "simpleExportSquare"}};

}  // namespace

SimpleExportButton::SimpleExportButton(EditorState* state, QWidget* parent) : QToolButton(parent), state_(state) {
    setObjectName(QStringLiteral("simpleExport"));
    setText(tr("Export"));
    setToolTip(tr("Save the video as a file for a phone, a wide screen or a square frame"));
    setAccessibleName(tr("Export"));
    setAccessibleDescription(toolTip());
    setPopupMode(QToolButton::InstantPopup);
    setToolButtonStyle(Qt::ToolButtonTextOnly);
    auto* menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("simpleExportMenu"));
    const QString labels[] = {tr("Phone (vertical)"), tr("Widescreen"), tr("Square")};
    const QString tips[] = {tr("A tall 9:16 video, framed round each shot's subject"), tr("A wide 16:9 video"),
                            tr("A square 1:1 video, framed round each shot's subject")};
    for (int i = 0; i < 3; ++i) {
        QAction* a = menu->addAction(labels[i]);
        a->setObjectName(QString::fromLatin1(kShapes[i].name));
        a->setToolTip(tips[i]);
        a->setStatusTip(tips[i]);
        const ExportShape shape = kShapes[i].shape;
        connect(a, &QAction::triggered, this, [this, shape] { exportShape(shape); });
    }
    setMenu(menu);
}

QString SimpleExportButton::lastFolder() {
    const QString kept = appSettings().value(QString::fromLatin1(kFolderKey)).toString();
    if (!kept.isEmpty() && QDir(kept).exists()) return kept;
    const QString movies = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    return movies.isEmpty() ? QDir::homePath() : movies;
}

bool SimpleExportButton::exportShape(ExportShape shape) {
    const Sequence* s = state_->sequence();
    if (!s || s->duration() == 0) {
        state_->message(tr("There is nothing in the story to export yet"), 6000);
        return false;
    }
    if (!mayExport(state_)) return false;
    const QString suggested = QString::fromStdString(simpleExportPath(lastFolder().toStdString(), *s, shape));
    // (no default suffix: Qt adds one to a platform dialog's answer after it closes, and a GTK or portal dialog has then
    // asked only about the name typed; whoever adds ".mp4" asks about the file it names)
    QFileDialog dialog(window(), tr("Save the video"), suggested, tr("Video (*.mp4)"));
    dialog.setObjectName(QStringLiteral("simpleExportSave"));
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setFileMode(QFileDialog::AnyFile);
    if (dialog.exec() != QDialog::Accepted || dialog.selectedFiles().isEmpty()) return false;
    QString path = dialog.selectedFiles().constFirst();
    if (path.isEmpty()) return false;
    if (!path.endsWith(QStringLiteral(".mp4"), Qt::CaseInsensitive)) {
        // (a name typed without ".mp4", or with another ending: the file is written as .mp4, so asked about here)
        path += QStringLiteral(".mp4");
        if (QFileInfo::exists(path) &&
            QMessageBox::question(window(), tr("Save the video"), tr("%1 already exists. Replace it?").arg(QFileInfo(path).fileName()),
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return false;
    }
    appSettings().setValue(QString::fromLatin1(kFolderKey), QFileInfo(path).absolutePath());
    return exportTo(shape, path);
}

bool SimpleExportButton::exportTo(ExportShape shape, const QString& path, QString* error) {
    const Sequence* s = state_->sequence();
    auto fail = [&](const QString& why) {
        state_->message(why, 8000);
        if (error) *error = why;
        return false;
    };
    if (!s || s->duration() == 0) return fail(tr("There is nothing in the story to export yet"));
    const Project project = state_->project();  // (the render works on its own copy; editing can carry on)
    const Id cut = s->id;
    const std::string file = path.toStdString();
    std::string why;
    auto cancelled = std::make_shared<std::atomic<bool>>(false);
    const bool ok = withProgress<bool>(window(), tr("Saving the video..."), [&project, cut, shape, file, &why, cancelled](const auto& progress) {
        return simpleExport(project, cut, shape, file, [&](double f) { *cancelled = !progress(f, QString()); }, cancelled.get(), &why);
    });
    if (!ok && cancelled->load()) return fail(tr("The export was cancelled"));
    if (!ok)
        return fail(why.empty() ? tr("The video could not be saved") : tr("The video could not be saved: %1").arg(QString::fromStdString(why)));
    state_->message(tr("Saved %1").arg(QDir::toNativeSeparators(path)), 8000);
    emit exported(path);
    return true;
}

}  // namespace montage
