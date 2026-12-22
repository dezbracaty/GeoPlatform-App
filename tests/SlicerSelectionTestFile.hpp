#pragma once

#include "../src/AppConfigPaths.hpp"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

// Tests point the backend at a temporary directory before opening it. Writing
// fixtures directly also lets the tests exercise deleted/invalid presets.
inline QString slicerSelectionTestPath()
{
    return QDir(GeoPlatform::SlicingSettingsDirectory().configPath()).filePath(QStringLiteral("selection.conf"));
}

inline QJsonObject readSlicerSelectionTestFile()
{
    QFile input(slicerSelectionTestPath());
    return input.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(input.readAll()).object() : QJsonObject{};
}

inline bool writeSlicerSelectionTestFile(const QJsonObject& data)
{
    QSaveFile output(slicerSelectionTestPath());
    if (!output.open(QIODevice::WriteOnly)) return false;
    const auto bytes = QJsonDocument(data).toJson();
    return output.write(bytes) == bytes.size() && output.commit();
}
