#include "Folders.h"

#include <QDir>
#include <QStandardPaths>

#include "Preferences.h"

namespace montage {

QString projectsFolder() {
    if (const QString chosen = prefs::text(QStringLiteral("projects/folder")); !chosen.isEmpty()) return chosen;
    QString documents = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    if (documents.isEmpty()) documents = QDir::homePath();
    return documents + QStringLiteral("/Montage");
}

QString cacheFolder() {
    if (const QString chosen = prefs::text(QStringLiteral("cache/folder")); !chosen.isEmpty()) return chosen;
    return QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
}

}  // namespace montage
