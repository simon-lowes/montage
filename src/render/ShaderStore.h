// Montage — the GPU compositor's shaders as the graphics system built them, kept between starts. Direct3D's compiler
// takes seconds over them (the filters' alone fills most of that), so what it made is kept in the cache folder and given
// back at the next start; a shader or Qt that changed has a file of its own name, and a damaged file is made again.
#pragma once

#include <QByteArray>
#include <QString>

namespace montage::shaderstore {

// Where what `backend` built from `shaders` (any bytes that change when they do) is kept, inside `folder`.
QString fileFor(const QString& folder, const QString& backend, const QByteArray& shaders);
// What is kept there: empty when there is nothing, or when it is not whole as it was written.
QByteArray read(const QString& file);
// Kept there from now on (whole or not at all), the backend's files for other shaders let go. False if it cannot be.
bool write(const QString& file, const QByteArray& built);

}  // namespace montage::shaderstore
