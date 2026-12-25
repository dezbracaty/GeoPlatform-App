#include "AppInfo.h"
#include "CoreRegistration.hpp"
#include "SettingsHelper.h"
#include "Foundation/Log.h"
#include "GettextBridge.h"
#include "Tr.hpp"
#include <QJSEngine>
#include <QCoreApplication>

#include <QQmlContext>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlEngine>

AppInfo::AppInfo(QObject* parent)
    : QObject{parent} {
    setVersion(QCoreApplication::applicationVersion());
    m_locales << "en_US";
    m_locales << "zh_CN";
    // Load saved locale from settings
    m_locale = SettingsHelper::getInstance()->getLocale();

    // Connect to locale property changes to reload translator
    connect(this, &AppInfo::localeChanged, this, [this]() {
        // Save the new locale to settings
        SettingsHelper::getInstance()->saveLocale(m_locale);
        // Reload the translator with new locale
        initTranslator();
        // Trigger QML retranslation
        if (m_engine) {
            m_engine->setUiLanguage(m_locale);
            m_engine->retranslate();
        }
    });
}

AppInfo* AppInfo::getInstance() {
    static auto* instance = new AppInfo();
    return instance;
}

QString AppInfo::version() const {
    return m_version;
}

void AppInfo::setVersion(const QString& version) {
    if (m_version == version) {
        return;
    }
    m_version = version;
    emit versionChanged();
}

QString AppInfo::locale() const {
    return m_locale;
}

void AppInfo::setLocale(const QString& locale) {
    if (m_locale == locale) {
        return;
    }
    m_locale = locale;
    emit localeChanged();
}

QStringList AppInfo::locales() const {
    return m_locales;
}

qint64 AppInfo::processId() const {
    return QCoreApplication::applicationPid();
}

QObject* AppInfo::journalService() const {
    return m_journalService.data();
}

void AppInfo::setJournalService(QObject* service) {
    if (m_journalService == service) return;
    m_journalService = service;
    if (service) {
        connect(service, &QObject::destroyed, this, [this] {
            if (!m_journalService) emit journalServiceChanged();
        });
    }
    emit journalServiceChanged();
}

void AppInfo::initializeTranslations() {
    if (!m_translationsInitialized) initTranslator();
}

void AppInfo::init(QQmlApplicationEngine* engine) {
    initializeTranslations();
    m_engine = engine;
    engine->setUiLanguage(m_locale);
    if ("ON" == QString(PROJECT_HOTLOAD_ENABLED)) {
        engine->setBaseUrl(QUrl(QString("file:///%1/").arg(PROJECT_SOURCE_DIR)));
    } else {
        engine->setBaseUrl(QUrl("qrc:/qt/qml/GeoPlatform/"));
    }
}

void AppInfo::initTranslator() {
    auto& translator = tr::Translator::instance();
    translator.clear();
    translator.setLanguage(m_locale.toStdString());
    gettext_bridge::install();

    if (m_locale.startsWith(QStringLiteral("zh"), Qt::CaseInsensitive)) {
        const QString basePath = QStringLiteral(":/i18n/zh_CN/");
        const bool appLoaded = gettext_bridge::loadCatalogFromResource(
            basePath + QStringLiteral("geoplatform.mo"));
        const bool libslicerLoaded = gettext_bridge::loadCatalogFromResource(
            basePath + QStringLiteral("libslicer.mo"), "libslicer");
        gettext_bridge::loadCatalogFromResource(basePath + QStringLiteral("calibration.mo"), "calibration");
        if (appLoaded && libslicerLoaded) {
            LOG_DEBUG("Chinese gettext catalogs loaded");
        } else {
            LOG_WARN("Chinese gettext catalogs incomplete: app={}, libslicer={}",
                     appLoaded, libslicerLoaded);
        }
    }

    // Set the default locale
    QLocale::setDefault(QLocale(this->m_locale));
    m_translationsInitialized = true;
}

REGISTER_CORE_QML_SINGLETON(AppInfo, "AppInfo")
