#pragma once

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>

namespace GPlatform {

inline bool canMigrateDesktopSettings()
{
    return qEnvironmentVariableIsEmpty("GPLATFORM_CONFIG_ROOT") &&
        qEnvironmentVariableIntValue("GPLATFORM_JOURNAL_SESSION") == 0;
}

inline void copyLegacySettingsFile(const QString& source, const QString& destination)
{
    if (destination.isEmpty() || QFileInfo::exists(destination) || !QFileInfo(source).isFile())
        return;

    QFile legacy(source);
    if ((!QDir().mkpath(QFileInfo(destination).absolutePath()) || !legacy.copy(destination)) &&
        !QFileInfo::exists(destination)) {
        qWarning() << "Could not migrate settings from" << source << "to" << destination
                   << legacy.errorString();
    }
}

} // namespace GPlatform
