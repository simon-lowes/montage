#include "StarterPackMenu.h"

#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

#include "EditorState.h"

namespace montage {

QString starterMediaFolder() {
    // (where the app keeps its data has no name on some systems: then beside the speech models' folder, never "/")
    QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (dir.isEmpty()) dir = QDir::homePath() + QStringLiteral("/.montage");
    return dir + QStringLiteral("/Starter pack");
}

Id addStarterMedia(EditorState* state, const starter::MediaFile& f, QString* error) {
    if (!state) return 0;
    const QString path = starter::copyMedia(f, starterMediaFolder(), error);
    if (path.isEmpty()) return 0;
    const std::string want = QDir::cleanPath(QFileInfo(path).absoluteFilePath()).toStdString();
    for (const MediaItem& m : state->project().media)
        if (!m.path.empty() && QDir::cleanPath(QFileInfo(QString::fromStdString(m.path)).absoluteFilePath()).toStdString() == want)
            return m.id;
    QStringList errors;
    const std::vector<Id> ids = state->importFiles({path}, &errors);
    if (ids.empty()) {
        if (error) *error = errors.isEmpty() ? QObject::tr("Cannot add %1").arg(f.name) : errors.join(QLatin1Char('\n'));
        return 0;
    }
    return ids.front();
}

StarterPackMenu::StarterPackMenu(EditorState* state, QWidget* parent) : QMenu(tr("Starter pack"), parent), state_(state) {
    setObjectName(QStringLiteral("starterPackMenu"));
    QMenu* music = addMenu(tr("Music"));
    music->setObjectName(QStringLiteral("starterMusic"));
    QMenu* sounds = addMenu(tr("Sounds"));
    sounds->setObjectName(QStringLiteral("starterSounds"));
    QMenu* titles = addMenu(tr("Titles"));
    titles->setObjectName(QStringLiteral("starterTitles"));
    const starter::Pack& pack = starter::pack();
    for (const starter::MediaFile& f : pack.media) {
        const bool isMusic = f.kind == QLatin1String("music");
        QAction* a = (isMusic ? music : sounds)->addAction(f.name);
        a->setObjectName(QStringLiteral("starter-") + QFileInfo(f.file).completeBaseName());
        a->setToolTip(tr("By %1 (public domain, CC0)").arg(f.author));
        connect(a, &QAction::triggered, this, [this, f, isMusic] {
            QString why;
            const Id id = addStarterMedia(state_, f, &why);
            if (!id) {
                if (state_) state_->message(why, 6000);
                return;
            }
            emit mediaAdded(id, isMusic);
        });
    }
    for (const starter::TitleStyle& t : pack.titles) {
        QAction* a = titles->addAction(t.name);
        a->setObjectName(t.id);
        connect(a, &QAction::triggered, this, [this, t] { emit titleChosen(t); });
    }
}

}  // namespace montage
