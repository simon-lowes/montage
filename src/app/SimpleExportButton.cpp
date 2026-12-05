#include "SimpleExportButton.h"

#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMenu>
#include <QStandardPaths>
#include <atomic>

#include "EditorState.h"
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
    const QString suggested = QString::fromStdString(simpleExportPath(lastFolder().toStdString(), *s, shape));
    const QString path = QFileDialog::getSaveFileName(window(), tr("Save the video"), suggested, tr("Video (*.mp4)"));
    if (path.isEmpty()) return false;
    appSettings().setValue(QString::fromLatin1(kFolderKey), QFileInfo(path).absolutePath());
    return exportTo(shape, path.endsWith(QStringLiteral(".mp4"), Qt::CaseInsensitive) ? path : path + QStringLiteral(".mp4"));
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
    const bool ok = withProgress<bool>(window(), tr("Saving the video..."), [&project, cut, shape, file, &why](const auto& progress) {
        std::atomic<bool> cancel{false};
        return simpleExport(project, cut, shape, file, [&](double f) { cancel = !progress(f, QString()); }, &cancel, &why);
    });
    if (!ok)
        return fail(why.empty() ? tr("The video could not be saved") : tr("The video could not be saved: %1").arg(QString::fromStdString(why)));
    state_->message(tr("Saved %1").arg(QDir::toNativeSeparators(path)), 8000);
    emit exported(path);
    return true;
}

}  // namespace montage
