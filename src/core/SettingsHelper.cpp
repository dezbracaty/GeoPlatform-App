#include "SettingsHelper.h"
#include "../AppConfigPaths.hpp"
#include "CoreRegistration.hpp"
#include "SettingsMigration.hpp"
#include <QQmlEngine>
#include <QJSEngine>

#include <QDataStream>
#include <QFileInfo>
#include <QStandardPaths>
#include <QUrl>
#ifdef Q_OS_MACOS
#include <QQuickWindow>
#endif

SettingsHelper* SettingsHelper::m_instance = nullptr;

SettingsHelper::SettingsHelper(QObject* parent)
    : QObject(parent) {
    // This process singleton must survive QML engine reloads. The application
    // owns its lifetime and flushes its QSettings during normal destruction.
    QQmlEngine::setObjectOwnership(this, QQmlEngine::CppOwnership);
}

SettingsHelper::~SettingsHelper() = default;

void SettingsHelper::save(const QString& key, QVariant val) {
    m_settings->setValue(key, val);
}

QVariant SettingsHelper::get(const QString& key, QVariant def) {
    QVariant data = m_settings->value(key);
    if (!data.isNull() && data.isValid()) {
        return data;
    }
    return def;
}

void SettingsHelper::init(char* argv[]) {
    const auto iniFilePath = GPlatform::ApplicationSettingsFile().configPath();
    if (GPlatform::canMigrateDesktopSettings()) {
        const auto previousName = QFileInfo(QString::fromLocal8Bit(argv[0])).completeBaseName() + ".ini";
        GPlatform::copyLegacySettingsFile(QDir(GPlatform::SettingsBase::configRoot()).filePath(previousName),
                                          iniFilePath);
        const auto previousRoot = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        if (!previousRoot.isEmpty())
            GPlatform::copyLegacySettingsFile(QDir(previousRoot).filePath(previousName), iniFilePath);
    }
    m_settings.reset(new QSettings(iniFilePath, QSettings::IniFormat));
}

bool SettingsHelper::displaySyncCompatibilityAvailable() const {
#ifdef Q_OS_MACOS
    return QQuickWindow::graphicsApi() == QSGRendererInterface::OpenGL;
#else
    return false;
#endif
}

bool SettingsHelper::displaySyncCompatibility() {
    return get("rendering/displaySyncCompatibility", false).toBool();
}

void SettingsHelper::setDisplaySyncCompatibility(bool enabled) {
    if (enabled == displaySyncCompatibility())
        return;
    save("rendering/displaySyncCompatibility", enabled);
    m_settings->sync();
    emit displaySyncCompatibilityChanged();
}

namespace {
bool validImportFolder(const QUrl& url) {
    const QFileInfo folder(url.toLocalFile());
    return url.isLocalFile() && folder.isDir() && folder.isReadable();
}
bool validSortKey(const QString& key) {
    return key == "name" || key == "modified" || key == "size" || key == "type";
}
}

QVariantMap SettingsHelper::getImportFileDialogState() {
    QUrl folder = get("importFile/currentFolder").toUrl();
    if (!validImportFolder(folder)) folder = QUrl::fromLocalFile(QDir::homePath());
    QString sortKey = get("importFile/sortKey", "name").toString();
    if (!validSortKey(sortKey)) sortKey = "name";
    return {{"currentFolder", folder}, {"sortKey", sortKey},
            {"sortReversed", get("importFile/sortReversed", false).toBool()}};
}

void SettingsHelper::saveImportFileDialogState(const QVariantMap& state) {
    const QUrl folder = state.value("currentFolder").toUrl();
    if (validImportFolder(folder)) save("importFile/currentFolder", folder);
    const QString sortKey = state.value("sortKey").toString();
    if (validSortKey(sortKey)) save("importFile/sortKey", sortKey);
    if (state.contains("sortReversed"))
        save("importFile/sortReversed", state.value("sortReversed").toBool());
    m_settings->sync();
}

REGISTER_CORE_QML_SINGLETON(SettingsHelper, "SettingsHelper")
