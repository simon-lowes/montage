#include "ShaderStore.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

namespace montage::shaderstore {

namespace {

constexpr qsizetype kSum = 32;                  // (a SHA-256 of what follows it comes first)
constexpr qint64 kMost = qint64(256) << 20;     // (no such file is near this: another's, or damaged)

QByteArray sumOf(const QByteArray& bytes) { return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256); }

}  // namespace

QString fileFor(const QString& folder, const QString& backend, const QByteArray& shaders) {
    QCryptographicHash h(QCryptographicHash::Sha256);
    h.addData(QByteArray(qVersion()) + '\n');
    h.addData(shaders);
    return folder + QStringLiteral("/shaders/") + backend.toLower() + QLatin1Char('-') + QString::fromLatin1(h.result().toHex().left(24)) +
           QStringLiteral(".bin");
}

QByteArray read(const QString& file) {
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly) || f.size() <= kSum || f.size() > kMost) return {};
    const QByteArray all = f.readAll();
    const QByteArray built = all.mid(kSum);
    return !built.isEmpty() && all.left(kSum) == sumOf(built) ? built : QByteArray();
}

bool write(const QString& file, const QByteArray& built) {
    const QFileInfo info(file);
    if (built.isEmpty() || !QDir().mkpath(info.path())) return false;
    QSaveFile f(file);
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write(sumOf(built));
    f.write(built);
    if (!f.commit()) return false;
    const QString kind = info.fileName().section(QLatin1Char('-'), 0, 0) + QStringLiteral("-*.bin");
    QDir dir(info.path());
    for (const QString& other : dir.entryList({kind}, QDir::Files))
        if (other != info.fileName()) dir.remove(other);
    return true;
}

}  // namespace montage::shaderstore
