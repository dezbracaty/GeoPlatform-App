#pragma once

#include "SettingsHelper.h"
#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUuid>

// Declare before QGuiApplication so the application flushes QSettings before cleanup.
class IsolatedSettingsFixture {
public:
    IsolatedSettingsFixture() {
        QStandardPaths::setTestModeEnabled(true);
        if (!m_configRoot.isValid()) qFatal("Could not isolate the settings fixture");
        qputenv("GEOPLATFORM_CONFIG_ROOT", m_configRoot.path().toUtf8());
    }

    ~IsolatedSettingsFixture() {
        if (!m_appDataPath.isEmpty()) {
            QDir(m_appDataPath).removeRecursively();
        }
        if (m_previousRoot.isNull()) qunsetenv("GEOPLATFORM_CONFIG_ROOT");
        else qputenv("GEOPLATFORM_CONFIG_ROOT", m_previousRoot);
    }

    void initialize(const QString& testName) {
        const QString instanceName = testName + '-' + QUuid::createUuid().toString(QUuid::WithoutBraces);
        QCoreApplication::setOrganizationName("GeoPlatformTests");
        QCoreApplication::setApplicationName(instanceName);
        m_appDataPath = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        if (!m_appDataPath.isEmpty()) {
            QDir().mkpath(m_appDataPath);
        }
    }

    SettingsHelper* reopen() {
        auto* settings = SettingsHelper::getInstance();
        settings->init();
        return settings;
    }

private:
    Q_DISABLE_COPY(IsolatedSettingsFixture)

    const QTemporaryDir m_configRoot;
    const QByteArray m_previousRoot = qgetenv("GEOPLATFORM_CONFIG_ROOT");
    QString m_appDataPath;
};
