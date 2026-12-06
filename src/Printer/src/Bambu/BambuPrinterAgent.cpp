#include "BambuPrinterAgent.hpp"
#include "BambuLanSession.hpp"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QSettings>
#include <json.hpp>
#include <limits>
#include <utility>
#include <vector>

namespace GPlatform::Printer {
namespace {

QString httpsOrigin(const QUrl& url)
{
    if (!url.isValid() || url.scheme() != QStringLiteral("https") ||
        url.host().isEmpty() || !url.userInfo().isEmpty())
        return {};

    QUrl origin;
    origin.setScheme(url.scheme());
    origin.setHost(url.host());
    if (url.port() != 443)
        origin.setPort(url.port());
    return origin.toString(QUrl::FullyEncoded);
}

using Json = nlohmann::json;

const Json* jsonField(const Json* object, const char* name)
{
    if (!object || !object->is_object())
        return nullptr;
    const auto found = object->find(name);
    return found != object->end() ? &*found : nullptr;
}

void logDeviceResponseError(const Json& response, unsigned int httpCode)
{
    qWarning("Bambu cloud device response has no usable device list: http_status=%u", httpCode);
    const auto* code = jsonField(&response, "code");
    if (code && code->is_number_integer()) {
        const auto numericCode = code->get<double>();
        if (numericCode >= std::numeric_limits<int>::min() && numericCode <= std::numeric_limits<int>::max())
            qWarning("Bambu cloud device response: business_code=%d", static_cast<int>(numericCode));
    }
}

bool readDevice(const Json& entry, PrinterCore::Device& device)
{
    const auto* id = jsonField(&entry, "dev_id");
    const auto* name = jsonField(&entry, "dev_name");
    const auto* model = jsonField(&entry, "dev_model_name");
    const auto* status = jsonField(&entry, "task_status");
    const auto* online = jsonField(&entry, "dev_online");
    const auto optionalString = [](const Json* field) {
        return !field || field->is_null() || field->is_string();
    };
    if (!id || !id->is_string() || !optionalString(name) || !optionalString(model) ||
        !optionalString(status) || (online && !online->is_null() && !online->is_boolean())) {
        return false;
    }
    device.deviceId = id->get<std::string>();
    if (device.deviceId.empty())
        return false;
    if (name && name->is_string())
        device.name = name->get<std::string>();
    if (model && model->is_string())
        device.model = model->get<std::string>();
    if (status && status->is_string())
        device.state = status->get<std::string>();
    device.online = online && online->is_boolean() && online->get<bool>();
    device.route = PrinterCore::DeviceRoute::Cloud;
    return true;
}

bool readDeviceList(const std::string& body, unsigned int httpCode, std::vector<PrinterCore::Device>& output)
{
    const auto response = Json::parse(body, nullptr, false);
    if (response.is_discarded()) {
        qWarning("Bambu cloud device lookup response is invalid JSON: http_status=%u", httpCode);
        return false;
    }

    // OrcaSlicer v2.5.3 DeviceManager::parse_user_print_info iterates
    // top-level devices from either an array or a keyed collection.
    const auto* devices = jsonField(&response, "devices");
    if (!devices || (!devices->is_array() && !devices->is_object())) {
        logDeviceResponseError(response, httpCode);
        return false;
    }
    for (const auto& entry : *devices) {
        PrinterCore::Device device;
        if (!readDevice(entry, device)) {
            logDeviceResponseError(response, httpCode);
            output.clear();
            return false;
        }
        output.push_back(std::move(device));
    }
    return true;
}

} // namespace

std::unique_ptr<BambuPrinterAgent> BambuPrinterAgent::fromInstallation(const QString& directory)
{
    // The application-specific deployment is supplied by the authorized SDK provider.
    // There is no search of other slicers' application data and no online download.
    const QDir installation(directory);
    QFile config(installation.filePath(QStringLiteral("integration.json")));
    if (!config.open(QIODevice::ReadOnly))
        return {};

    const auto settings = QJsonDocument::fromJson(config.readAll()).object();
    const QString version = settings.value("pluginVersion").toString();
    const QString region = settings.value("region").toString();
    const QString certificate = settings.value("certificate").toString();
    const QString userAgent = settings.value("userAgent").toString();
    const QString origin = settings.value("origin").toString();
    const bool china = region == QStringLiteral("CN");
    const QString globalOrigin = china ? settings.value("globalOrigin").toString() : origin;
    const QString chinaOrigin = china ? origin : settings.value("chinaOrigin").toString();
    const auto headers = settings.value("headers").toObject();
    if (httpsOrigin(QUrl(origin)) != origin || origin.isEmpty() || version.isEmpty() ||
        region.isEmpty() || !userAgent.contains(QStringLiteral("GPlatform")) || certificate.isEmpty() ||
        userAgent.contains(QStringLiteral("BBL-Slicer/"), Qt::CaseInsensitive) ||
        QFileInfo(certificate).fileName() != certificate ||
        (!globalOrigin.isEmpty() && httpsOrigin(QUrl(globalOrigin)) != globalOrigin) ||
        (!chinaOrigin.isEmpty() && httpsOrigin(QUrl(chinaOrigin)) != chinaOrigin) ||
        globalOrigin == chinaOrigin ||
        headers.value("X-BBL-Client-Name").toString() != QStringLiteral("GPlatform"))
        return {};

    const QFileInfo cert(installation.filePath(certificate));
    if (!cert.isFile() || !cert.isReadable())
        return {};

    const auto globalRegion = china ? QStringLiteral("US") : region;
    const QSettings preferences(installation.filePath(QStringLiteral("preferences.ini")), QSettings::IniFormat);
    const auto savedRegion = preferences.value(QStringLiteral("loginRegion"),
        china ? QStringLiteral("china") : QStringLiteral("global")).toString();
    QString activeRegion;
    QString activeOrigin;
    if (savedRegion == QStringLiteral("china") && !chinaOrigin.isEmpty()) {
        activeRegion = QStringLiteral("CN");
        activeOrigin = chinaOrigin;
    } else if (savedRegion == QStringLiteral("global") && !globalOrigin.isEmpty()) {
        activeRegion = globalRegion;
        activeOrigin = globalOrigin;
    } else {
        qWarning("Bambu SDK startup refused a saved region without an approved origin");
        return {};
    }

    std::map<std::string, std::string> sdkHeaders;
    for (auto entry = headers.begin(); entry != headers.end(); ++entry) {
        if (!entry.value().isString())
            return {};
        sdkHeaders.emplace(entry.key().toStdString(), entry.value().toString().toStdString());
    }

    auto agent = std::unique_ptr<BambuPrinterAgent>(
        new BambuPrinterAgent(installation.absolutePath(), activeRegion, activeOrigin, globalRegion,
                              globalOrigin, chinaOrigin, userAgent, std::move(sdkHeaders)));
    if (agent->m_plugin.initialize(version.toStdString()) != 0 ||
        !agent->m_plugin.get_get_my_token() || !agent->m_plugin.get_get_my_profile() ||
        !agent->m_plugin.get_build_login_cmd() || !agent->m_plugin.get_get_bambulab_host() ||
        !agent->m_plugin.get_change_user() || !agent->m_plugin.get_is_user_login() ||
        !agent->m_plugin.get_get_user_id() || !agent->m_plugin.get_get_user_name() ||
        !agent->m_plugin.get_get_user_print_info() || !agent->m_plugin.get_user_logout() ||
        !agent->m_plugin.create_agent(agent->m_directory.toStdString()))
        return {};

    auto& cloud = agent->m_cloud;
    // GUI_App supplies the configured country before starting the SDK.
    if (cloud.set_config_dir(agent->m_directory.toStdString()) != 0 ||
        cloud.init_log() != 0 ||
        cloud.set_cert_file(cert.absolutePath().toStdString(), cert.fileName().toStdString()) != 0 ||
        cloud.set_country_code(activeRegion.toStdString()) != 0 ||
        httpsOrigin(QUrl(QString::fromStdString(cloud.get_cloud_service_host()))) != activeOrigin ||
        cloud.start() != 0 ||
        httpsOrigin(QUrl(QString::fromStdString(cloud.get_cloud_service_host()))) != activeOrigin) {
        qWarning("Bambu SDK startup failed configuration, region, or origin validation");
        return {};
    }

    qInfo("Bambu SDK started on the approved %s origin", activeRegion == QStringLiteral("CN") ? "Mainland China" : "Global");
    return agent;
}

BambuPrinterAgent::BambuPrinterAgent(QString directory, QString region, QString origin,
                                     QString globalRegion, QString globalOrigin, QString chinaOrigin, QString userAgent,
                                     std::map<std::string, std::string> headers)
    : m_plugin(directory.toStdString()), m_cloud(m_plugin, std::move(headers)),
      m_login(this, m_cloud, QDir(directory).filePath(QStringLiteral("pending-browser-session")),
              [this] { closeAuthorization(); },
              [this](const QString& error) {
                  m_error = error.isEmpty() ? tr("Sign-in failed. Please try again.") : error;
                  emit authorizationChanged();
              },
              [this](const QUrl& url) { return allowsAuthorizationUrl(url); },
              [this](bool ready) {
                  if (m_pendingRequest && m_url.isEmpty()) {
                      if (ready)
                          login({}, {}, m_pendingRequest);
                      else
                          finishLogin(m_pendingRequest, false);
                  }
              },
              [this](uint64_t requestId, bool authorized) { finishLogin(requestId, authorized); }),
      m_directory(std::move(directory)), m_region(std::move(region)), m_origin(std::move(origin)),
      m_globalRegion(std::move(globalRegion)),
      m_globalOrigin(std::move(globalOrigin)), m_chinaOrigin(std::move(chinaOrigin)),
      m_userAgent(std::move(userAgent))
{
}

BambuPrinterAgent::~BambuPrinterAgent()
{
    shutdown();
}

void BambuPrinterAgent::setEventSink(EventSink sink) { m_sink = std::move(sink); }

void BambuPrinterAgent::publish(const PrinterCore::Event& event)
{
    if (m_sink)
        m_sink(event);
}

void BambuPrinterAgent::initialize()
{
    if (!m_sdkWorker) {
        m_sdkWorker = new BambuLanSession(m_plugin, m_lanSessionId, [this](const PrinterCore::Event& event) {
            QMetaObject::invokeMethod(this, [this, event] {
                if (m_sdkWorker && (!event.sessionId || event.sessionId == m_lanSessionId.load()))
                    publish(event);
            }, Qt::QueuedConnection);
        });
        m_sdkWorker->moveToThread(&m_sdkThread);
        connect(&m_sdkThread, &QThread::finished, m_sdkWorker, &QObject::deleteLater);
        m_login.setSdkWorker(m_sdkWorker);
        m_sdkThread.start();
    }
    PrinterCore::Event event;
    event.type = PrinterCore::EventType::Availability;
    event.available = event.success = m_plugin.get_agent() != nullptr;
    event.version = m_plugin.get_version();
    publish(event);
}

void BambuPrinterAgent::shutdown()
{
    cancelLogin();
    m_accountRequest = 0;
    ++m_deviceGeneration;
    m_lanSessionId = 0;
    if (m_sdkWorker) {
        // Keep the agent and library alive until already submitted SDK operations finish.
        m_login.drainSdk();
        QMetaObject::invokeMethod(m_sdkWorker, [worker = m_sdkWorker] { worker->stop(); },
                                  Qt::BlockingQueuedConnection);
    }
    // Destroy the native agent while its callback receiver still exists.
    m_plugin.unload();
    if (m_sdkWorker) {
        m_sdkThread.quit();
        m_sdkThread.wait();
        m_sdkWorker = nullptr;
        m_login.setSdkWorker(nullptr);
    }
}

PrinterCore::Capabilities BambuPrinterAgent::capabilities() const
{
    PrinterCore::Capabilities capabilities;
    capabilities.discovery = m_sdkWorker ? m_sdkWorker->canDiscover()
        : m_plugin.get_start_discovery() && m_plugin.get_set_on_ssdp_msg_fn();
    capabilities.account = true;
    capabilities.webAuthorization = true;
    return capabilities;
}

QString BambuPrinterAgent::loginRegion() const
{
    return m_region == QStringLiteral("CN") ? QStringLiteral("china") : QStringLiteral("global");
}

bool BambuPrinterAgent::supportsLoginRegion(const QString& selection) const
{
    return (selection == QStringLiteral("global") && !m_globalOrigin.isEmpty())
        || (selection == QStringLiteral("china") && !m_chinaOrigin.isEmpty());
}

bool BambuPrinterAgent::setLoginRegion(const QString& selection)
{
    if (!supportsLoginRegion(selection) || m_pendingRequest || m_accountRequest || m_signingOut ||
        m_login.externalSdkBusy() || m_login.hasPendingSession() ||
        m_cloud.is_user_login())
        return false;
    if (selection == loginRegion())
        return true;

    // PreferencesDialog::create_item_region_combobox and AppConfig::get_country_code, OrcaSlicer v2.5.3.
    const bool china = selection == QStringLiteral("china");
    const QString region = china ? QStringLiteral("CN") : m_globalRegion;
    const auto& origin = china ? m_chinaOrigin : m_globalOrigin;
    if (m_cloud.set_country_code(region.toStdString()) != 0 ||
        httpsOrigin(QUrl(QString::fromStdString(m_cloud.get_cloud_service_host()))) != origin) {
        m_cloud.set_country_code(m_region.toStdString());
        return false;
    }

    m_region = region;
    m_origin = origin;
    QSettings preferences(QDir(m_directory).filePath(QStringLiteral("preferences.ini")), QSettings::IniFormat);
    preferences.setValue(QStringLiteral("loginRegion"), selection);
    emit authorizationChanged();
    return true;
}

void BambuPrinterAgent::login(const std::string&, const std::string&, uint64_t requestId)
{
    if (m_accountRequest || m_signingOut)
        return;
    m_pendingRequest = requestId;
    if (m_login.externalSdkBusy())
        return;
    if (m_login.hasPendingSession()) {
        m_login.discardPendingSession();
        return;
    }
    if (m_cloud.set_country_code(m_region.toStdString()) != 0) {
        finishLogin(requestId, false);
        return;
    }
    const auto language = QLocale().bcp47Name().toStdString();
    const QUrl url(QString::fromStdString(m_cloud.get_cloud_login_url(language)));
    if (httpsOrigin(url) != m_origin) {
        finishLogin(requestId, false);
        return;
    }
    m_login.begin(requestId);
    m_url = url;
    qInfo("Bambu authorization started on the approved %s origin",
          m_region == QStringLiteral("CN") ? "Mainland China" : "Global");
    emit authorizationChanged();
}

bool BambuPrinterAgent::allowsAuthorizationUrl(const QUrl& url) const
{
    if (m_url.isEmpty())
        return false;
    const bool allowed = httpsOrigin(url) == m_origin;
    if (!allowed)
        qInfo("Bambu authorization rejected a different origin");
    return allowed;
}

QString BambuPrinterAgent::receiveMessage(const QString& pageOrigin, const QString& message,
                                          const QString& requestId)
{
    if (m_url.isEmpty() || pageOrigin != m_origin || requestId != authorizationRequest()) {
        qInfo("Bambu authorization ignored a message outside the active request or origin");
        return {};
    }
    return m_login.OnScriptMessage(m_pendingRequest, message.toStdString());
}

void BambuPrinterAgent::closeAuthorization()
{
    m_url.clear();
    m_error.clear();
    emit authorizationChanged();
}

void BambuPrinterAgent::cancelLogin()
{
    m_pendingRequest = 0;
    m_login.cancel();
    closeAuthorization();
}

void BambuPrinterAgent::finishLogin(uint64_t requestId, bool authorized)
{
    if (requestId != m_pendingRequest)
        return;
    m_pendingRequest = 0;
    publishLoginResult(requestId, authorized ? m_cloud.get_user_id() : std::string{});
}

bool BambuPrinterAgent::restoreAccount(uint64_t requestId)
{
    // GUI_App checks the SDK's current login at startup before requesting the account's machine list.
    if (m_login.hasPendingSession()) {
        m_login.discardPendingSession();
        return false;
    }
    if (m_login.externalSdkBusy() || !m_cloud.is_user_login()) {
        qInfo("Bambu SDK has no active session to restore");
        return false;
    }
    auto accountId = m_cloud.get_user_id();
    if (accountId.empty()) {
        qWarning("Bambu SDK startup session did not supply an account identity");
        return false;
    }
    qInfo("Bambu SDK confirmed an existing session");
    publishLoginResult(requestId, std::move(accountId));
    return true;
}

void BambuPrinterAgent::publishLoginResult(uint64_t requestId, std::string accountId)
{
    PrinterCore::Event event;
    event.type = PrinterCore::EventType::LoginFinished;
    event.requestId = requestId;
    event.success = !accountId.empty();
    if (event.success) {
        event.accountId = std::move(accountId);
        event.accountName = m_cloud.get_user_name();
        event.accountRegion = m_region.toStdString();
    }
    m_accountRequest = event.success ? requestId : 0;
    m_needsConnection = event.success;
    publish(event);
    if (event.success && m_accountRequest == requestId)
        refreshDevices();
}

void BambuPrinterAgent::refreshDevices()
{
    if (!m_sdkWorker || !m_accountRequest || m_refreshing || m_signingOut)
        return;
    m_refreshing = true;
    const bool connect = std::exchange(m_needsConnection, false);
    const auto generation = ++m_deviceGeneration;
    PrinterCore::Event event;
    event.requestId = m_accountRequest;
    event.type = PrinterCore::EventType::CloudDevicesChanged;
    event.refreshing = true;
    QMetaObject::invokeMethod(m_sdkWorker, [this, connect, generation, event]() mutable {
        event.refreshing = false;
        if (!m_cloud.is_user_login()) {
            event.type = PrinterCore::EventType::AccountExpired;
        } else {
            if (connect) {
                // GUI_App::on_user_login_handle connects before requesting the machine list.
                const int result = m_cloud.connect_server();
                qInfo("Bambu cloud connection: sdk_result=%d", result);
            }
            unsigned int httpCode = 0;
            std::string body;
            const int result = m_cloud.get_user_print_info(&httpCode, &body);
            if (result == 0)
                event.success = readDeviceList(body, httpCode, event.devices);
            qInfo("Bambu cloud device lookup: sdk_result=%d http_status=%u valid_list=%d",
                  result, httpCode, event.success);
        }
        QMetaObject::invokeMethod(this, [this, generation, event = std::move(event)] {
            if (generation != m_deviceGeneration || event.requestId != m_accountRequest)
                return;
            m_refreshing = false;
            if (event.type == PrinterCore::EventType::AccountExpired)
                m_accountRequest = 0;
            publish(event);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    publish(event);
}

void BambuPrinterAgent::logout()
{
    if (!m_sdkWorker || m_signingOut)
        return;
    m_signingOut = true;
    const bool interruptedRefresh = m_refreshing || m_needsConnection;
    m_refreshing = false;
    const auto generation = ++m_deviceGeneration;
    QMetaObject::invokeMethod(m_sdkWorker, [this, generation, interruptedRefresh] {
        const int result = m_cloud.user_logout(true);
        const bool stillSignedIn = m_cloud.is_user_login();
        qInfo("Bambu SDK sign-out: sdk_result=%d session_active=%d", result, stillSignedIn);
        QMetaObject::invokeMethod(this, [this, generation, interruptedRefresh, stillSignedIn] {
            if (generation != m_deviceGeneration)
                return;
            m_signingOut = false;
            PrinterCore::Event event;
            event.type = PrinterCore::EventType::LogoutFinished;
            event.success = !stillSignedIn;
            if (event.success) {
                m_accountRequest = 0;
                m_needsConnection = false;
            }
            publish(event);
            if (stillSignedIn && interruptedRefresh)
                refreshDevices();
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void BambuPrinterAgent::scan()
{
    if (m_sdkWorker)
        QMetaObject::invokeMethod(m_sdkWorker, [worker = m_sdkWorker] { worker->scan(); }, Qt::QueuedConnection);
}

void BambuPrinterAgent::selectDevice(const PrinterCore::Device& device)
{
    if (!m_sdkWorker)
        return;
    m_lanSessionId = device.sessionId;
    QMetaObject::invokeMethod(m_sdkWorker, [worker = m_sdkWorker, device] {
        worker->selectDevice(device);
    }, Qt::QueuedConnection);
}

void BambuPrinterAgent::provideDeviceAccess(const std::string& credential)
{
    if (m_sdkWorker)
        QMetaObject::invokeMethod(m_sdkWorker, [worker = m_sdkWorker, session = m_lanSessionId.load(), credential] {
            worker->provideDeviceAccess(session, credential);
        }, Qt::QueuedConnection);
}

void BambuPrinterAgent::releaseDevice()
{
    m_lanSessionId = 0;
    if (m_sdkWorker)
        QMetaObject::invokeMethod(m_sdkWorker, [worker = m_sdkWorker] { worker->releaseDevice(); }, Qt::QueuedConnection);
}

void BambuPrinterAgent::controlDevice(const PrinterCore::DeviceCommand& command)
{
    if (m_sdkWorker)
        QMetaObject::invokeMethod(m_sdkWorker, [worker = m_sdkWorker, session = m_lanSessionId.load(), command] {
            worker->controlDevice(session, command);
        }, Qt::QueuedConnection);
}

} // namespace GPlatform::Printer
