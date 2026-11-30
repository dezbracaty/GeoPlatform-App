#pragma once

#include <QFileInfo>

enum class ImportFileFormat { Unsupported, Stl, GCode, ThreeMf, Step };

// Product import policy only; callers validate local paths and readability.
inline ImportFileFormat classifyImportFile(const QString& path) {
    const QString suffix = QFileInfo(path).suffix();
    if (suffix.compare(QStringLiteral("stl"), Qt::CaseInsensitive) == 0)
        return ImportFileFormat::Stl;
    if (suffix.compare(QStringLiteral("gcode"), Qt::CaseInsensitive) == 0)
        return ImportFileFormat::GCode;
    if (suffix.compare(QStringLiteral("3mf"), Qt::CaseInsensitive) == 0)
        return ImportFileFormat::ThreeMf;
    if (suffix.compare(QStringLiteral("step"), Qt::CaseInsensitive) == 0 ||
        suffix.compare(QStringLiteral("stp"), Qt::CaseInsensitive) == 0)
        return ImportFileFormat::Step;
    return ImportFileFormat::Unsupported;
}
