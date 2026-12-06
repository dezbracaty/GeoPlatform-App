#include "Printer/PrinterQtFacade.hpp"
#include "Printer/PrinterRegistration.hpp"

#include "Foundation/Log.h"
#include "Printer/IPrinterAgent.hpp"
#include "FixturePrinterAgent.hpp"
#include "MoonrakerEndpointInput.hpp"
#include "Flashforge/FlashforgePrinterAgent.hpp"
#include "Moonraker/MoonrakerPrinterAgent.hpp"
#if defined(GPLATFORM_HAS_BAMBU_WEBENGINE)
#include "Bambu/BambuPrinterAgent.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QStandardPaths>
#endif

#include <QFileInfo>
#include <QFile>
#include <QPointer>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <QUrl>
#include <stdexcept>
#include <utility>

namespace GPlatform::Printer {

namespace {

QString fromStd(const std::string& value) {
    return QString::fromUtf8(value.data(), static_cast<qsizetype>(value.size()));
}

PrinterDevice fromCore(const PrinterCore::Device& value) {
    PrinterDevice device;
    device.deviceId = fromStd(value.deviceId);
    device.name = fromStd(value.name);
    device.model = fromStd(value.model);
    device.state = fromStd(value.state);
    device.ip = fromStd(value.ip);
    device.online = value.online;
    device.route = static_cast<int>(value.route);
    return device;
}

PrinterCore::Device toCore(const PrinterDevice& value) {
    PrinterCore::Device device;
    device.deviceId = value.nativeId.toStdString();
    device.name = value.name.toStdString();
    device.model = value.model.toStdString();
    device.state = value.state.toStdString();
    device.ip = value.ip.toStdString();
    device.online = value.online;
    device.route = static_cast<PrinterCore::DeviceRoute>(value.route);
    return device;
}

PrinterStatus fromCore(const PrinterCore::Status& value) {
    PrinterStatus status;
    status.deviceId = fromStd(value.deviceId);
    status.name = fromStd(value.name);
    status.ip = fromStd(value.ip);
    status.state = fromStd(value.state);
    status.jobId = fromStd(value.jobId);
    status.fileName = fromStd(value.fileName);
    status.errorCode = fromStd(value.errorCode);
    status.cameraStreamUrl = fromStd(value.cameraStreamUrl);
    status.progress = value.progress;
    status.nozzleTemperature = value.nozzleTemperature;
    status.targetNozzleTemperature = value.targetNozzleTemperature;
    status.bedTemperature = value.bedTemperature;
    status.targetBedTemperature = value.targetBedTemperature;
    status.estimatedTimeSeconds = value.estimatedTimeSeconds;
    status.printDurationSeconds = value.printDurationSeconds;
    status.currentLayer = value.currentLayer;
    status.totalLayers = value.totalLayers;
    status.cameraAvailable = value.cameraAvailable;
    status.controls = value.controls;
    status.nozzleName = fromStd(value.nozzleName);
    status.firmware = fromStd(value.firmware);
    std::copy(std::begin(value.position), std::end(value.position), status.position);
    status.positionAvailable = value.positionAvailable;
    status.lightOn = value.lightOn;
    status.lightCloseRecheck = value.lightCloseRecheck;
    status.fanSpeed = value.fanSpeed;
    return status;
}

} // namespace

PrinterQtFacade* PrinterQtFacade::instance() {
    static auto* facade = new PrinterQtFacade();
    return facade;
}

PrinterQtFacade* PrinterQtFacade::create(QQmlEngine* qmlEngine, QJSEngine* jsEngine) {
    Q_UNUSED(qmlEngine)
    Q_UNUSED(jsEngine)
    auto* facade = instance();
    QJSEngine::setObjectOwnership(facade, QJSEngine::CppOwnership);
    return facade;
}

PrinterQtFacade::PrinterQtFacade(QObject* parent)
    : QObject(parent), m_devices(this) {
    const auto fixtureProfile = qEnvironmentVariableIntValue("GPLATFORM_JOURNAL_SESSION") == 1
        ? qEnvironmentVariable("GPLATFORM_JOURNAL_PRINTER_FIXTURE").trimmed() : QString();
    m_simulated = !fixtureProfile.isEmpty();
    m_qualifiedDeviceIds = !m_simulated;
    initialize();
    std::unique_ptr<PrinterCore::IPrinterAgent> primary;
    if (m_simulated)
        primary = std::make_unique<FixturePrinterAgent>(fixtureProfile.toStdString());
    else
        primary = std::make_unique<FlashforgePrinterAgent>();
    installSource(m_currentSource, QStringLiteral("Flashforge"), std::move(primary));
#if defined(GPLATFORM_HAS_BAMBU_WEBENGINE)
    if (qEnvironmentVariableIntValue("GPLATFORM_JOURNAL_SESSION") != 1) {
        const auto appData = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        if (!appData.isEmpty()) {
            auto bambu = BambuPrinterAgent::fromInstallation(QDir(appData).filePath(QStringLiteral("bambu")));
            if (bambu) {
                QJSEngine::setObjectOwnership(bambu.get(), QJSEngine::CppOwnership);
                installSource(QStringLiteral("bambu"), QStringLiteral("Bambu Lab"), std::move(bambu));
                connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, this,
                        [this] { removeSource(QStringLiteral("bambu")); });
            }
        }
    }
#endif
}

PrinterQtFacade::PrinterQtFacade(std::unique_ptr<PrinterCore::IPrinterAgent> agent, QObject* parent)
    : PrinterQtFacade(std::move(agent), {}, parent) {}

PrinterQtFacade::PrinterQtFacade(std::unique_ptr<PrinterCore::IPrinterAgent> agent,
                                 std::unique_ptr<PrinterCore::IPrinterAgent> bambu, QObject* parent)
    : QObject(parent), m_qualifiedDeviceIds(bool(bambu)), m_devices(this) {
    if (!agent) throw std::invalid_argument("PrinterQtFacade requires one printer agent");
    initialize();
    installSource(m_currentSource, QStringLiteral("Flashforge"), std::move(agent));
    if (bambu)
        installSource(QStringLiteral("bambu"), QStringLiteral("Bambu Lab"), std::move(bambu));
}

void PrinterQtFacade::initialize() {
    initializeCameraSession();
    connect(this, &PrinterQtFacade::jobChanged, this, &PrinterQtFacade::connectionChanged);
    m_eventContext = std::shared_ptr<QObject>(new QObject(), [](QObject* object) {
        object->deleteLater();
    });
    m_statusFreshnessTimer.setSingleShot(true);
    connect(&m_statusFreshnessTimer, &QTimer::timeout, this, [this] {
        if (!m_hasStatus) return;
        m_hasStatus = false;
        emit statusChanged();
        emit jobChanged();
    });
    m_connectionTimer.setParent(this);
    m_connectionTimer.setSingleShot(true);
    m_connectionTimer.setObjectName(QStringLiteral("printerConnectionDeadline"));
    connect(&m_connectionTimer, &QTimer::timeout, this, [this] {
        finishConnectionAttempt(tr("Connection timed out. Try again."));
    });
    m_startConfirmationTimer.setParent(this);
    m_startConfirmationTimer.setObjectName(QStringLiteral("printStartConfirmationTimer"));
    m_startConfirmationTimer.setSingleShot(true);
    m_startConfirmationTimer.setInterval(30000);
    disconnect(&m_startConfirmationTimer, nullptr, this, nullptr);
    connect(&m_startConfirmationTimer, &QTimer::timeout, this, [this] {
        if (m_transferState == TransferStarting) {
            markTransferUnknown(tr("Waiting for the printer to report its current state."));
            m_agent->refreshStatus();
        }
    });
    disconnect(&m_deviceCommandTimer, nullptr, this, nullptr);
    m_deviceCommandTimer.setSingleShot(true);
    m_deviceCommandTimer.setInterval(30000);
    connect(&m_deviceCommandTimer, &QTimer::timeout, this, [this] {
        if (!m_deviceRequestId) return;
        m_deviceRequestId = 0;
        m_deviceOutcomeUnknown = true;
        m_deviceControlError = tr("Command outcome is unknown. Check the printer before retrying.");
        emit deviceControlChanged();
        emit jobChanged();
    });
    connect(this, &PrinterQtFacade::connectionChanged, this, &PrinterQtFacade::deviceControlChanged, Qt::UniqueConnection);
    connect(this, &PrinterQtFacade::statusChanged, this, &PrinterQtFacade::deviceControlChanged, Qt::UniqueConnection);
    connect(this, &PrinterQtFacade::jobChanged, this, &PrinterQtFacade::deviceControlChanged, Qt::UniqueConnection);
}

void PrinterQtFacade::installSource(const QString& key, const QString& label,
                                    std::unique_ptr<PrinterCore::IPrinterAgent> agent) {
    auto& source = m_sources[key];
    source.agent = std::move(agent);
    source.label = label;
    const uint64_t generation = source.generation = ++m_adapterGeneration;
    source.authTimer = new QTimer(this);
    source.authTimer->setSingleShot(true);
    connect(source.authTimer, &QTimer::timeout, this, [this, key] {
        auto& source = m_sources.at(key);
        if (source.auth != SigningIn) return;
        source.authRequest = 0;
        source.auth = AuthError;
        source.authError = tr("Sign-in timed out. Try again.");
        source.agent->cancelLogin();
        emit authChanged();
    });

    // The relay retains queued callbacks. Resolve source and adapter identity on the GUI thread.
    const QPointer<PrinterQtFacade> receiver(this);
    source.agent->setEventSink([receiver, key, generation, relay = m_eventContext](const PrinterCore::Event& event) {
        auto deliver = [receiver, key, generation, event] {
            if (!receiver) return;
            const auto it = receiver->m_sources.find(key);
            if (it != receiver->m_sources.end() && it->second.generation == generation)
                receiver->handleSourceEvent(key, event);
        };
        if (QThread::currentThread() == relay->thread()) deliver();
        else QMetaObject::invokeMethod(relay.get(), std::move(deliver), Qt::QueuedConnection);
    });
    if (key == m_currentSource) updateAgentProperties();
    source.agent->initialize();
#if defined(GPLATFORM_HAS_BAMBU_WEBENGINE)
    if (key == QStringLiteral("bambu")) {
        QMetaObject::invokeMethod(this, [this, key, generation] {
            const auto it = m_sources.find(key);
            if (it == m_sources.end() || it->second.generation != generation)
                return;
            auto& source = it->second;
            auto* bambu = dynamic_cast<BambuPrinterAgent*>(source.agent.get());
            if (!bambu || !source.available || source.auth != SignedOut || source.logoutPending)
                return;

            source.auth = SigningIn;
            source.authRequest = ++m_nextRequestId;
            if (!bambu->restoreAccount(source.authRequest)) {
                source.auth = SignedOut;
                source.authRequest = 0;
            }
        }, Qt::QueuedConnection);
    }
#endif
    emit authChanged();
}

void PrinterQtFacade::removeSource(const QString& key) {
    auto node = m_sources.extract(key);
    if (node.empty()) return;
    auto& source = node.mapped();
    delete source.authTimer;
    source.agent->setEventSink({});
    source.agent->releaseDevice();
    source.agent->shutdown();
    updateDevices();
}

bool PrinterQtFacade::canConfigureBackend() const {
    return !m_attempt.session && m_configuringMoonraker.isEmpty() && !transferBusy()
        && !activeJob() && (!connected() || jobStatusFresh());
}

void PrinterQtFacade::refreshCapabilities() {
    m_capabilities = m_agent->capabilities();
    emit capabilitiesChanged();
    emit authChanged();
    emit jobChanged();
}

void PrinterQtFacade::updateAgentProperties() {
    auto& source = m_sources.at(m_currentSource);
    m_agent = source.agent.get();
    m_backendName = source.label;
    m_agentAvailable = source.available;
    m_agentVersion = source.version;
    m_agentError = source.error;
    refreshCapabilities();
    emit agentChanged();
}

bool PrinterQtFacade::connectMoonraker(const QString& endpoint, const QString& apiKey) {
    if (m_simulated || !canConfigureBackend()) return false;
    const MoonrakerConfig config{normalizeMoonrakerEndpointInput(endpoint).toStdString(), apiKey.toStdString()};
    if (!MoonrakerPrinterAgent::validConfig(config)) {
        m_connectionError = tr("Enter an HTTP(S) Moonraker URL without credentials, query, or fragment, and a valid API key.");
        emit connectionChanged();
        return false;
    }
    // The endpoint is session-local. A newly configured route is staged alongside the active route.
    const QString key = QStringLiteral("moonraker-%1").arg(++m_adapterGeneration);
    m_configuringMoonraker = key;
    m_connectionError.clear();
    emit connectionChanged();
    installSource(key, QStringLiteral("Moonraker"), std::make_unique<MoonrakerPrinterAgent>(config));
    QMetaObject::invokeMethod(this, [this, key] {
        m_sources.at(key).agent->refreshDevices();
    }, Qt::QueuedConnection);
    return true;
}

QStringList PrinterQtFacade::supportedPrintFormats() const {
    QStringList formats;
    for (const auto& format : m_agent->supportedPrintFormats()) formats.append(fromStd(format));
    return formats;
}

void PrinterQtFacade::failTransfer(const QString& error) {
    m_startConfirmationTimer.stop();
    m_jobNoticeDismissed = false;
    m_submissionNotice = true;
    m_transferState = TransferFailed;
    m_transferRequestId = 0;
    m_jobError = error;
    emit jobChanged();
}

void PrinterQtFacade::markTransferUnknown(const QString& error) {
    m_startConfirmationTimer.stop();
    m_jobNoticeDismissed = false;
    m_submissionNotice = true;
    m_transferState = TransferUnknown;
    m_jobError = error;
    emit jobChanged();
}

PrinterQtFacade::~PrinterQtFacade() {
    m_startConfirmationTimer.stop();
    m_cameraRetryTimer.stop();
    m_cameraOpenTimeout.stop();
    if (cameraSessionActive() || m_cameraSessionState == CameraError)
        m_agent->setCameraStreamEnabled(false);
    while (!m_sources.empty()) removeSource(m_sources.begin()->first);
}

QList<PrinterDevice> PrinterQtFacade::sourceDevices(const QString& key, const Source& source,
                                                    const std::vector<PrinterCore::Device>& devices) const {
    QList<PrinterDevice> result;
    for (const auto& value : devices) {
        if (value.deviceId.empty()) continue;
        auto device = fromCore(value);
        device.nativeId = device.deviceId;
        device.source = key;
        device.accountSession = device.route == Cloud ? source.accountSession : 0;
        if (m_qualifiedDeviceIds) {
            device.deviceId = key + (device.route == Cloud
                ? QStringLiteral("/cloud/%1/").arg(source.accountIdentity) : QStringLiteral("/lan/"))
                + device.nativeId;
        }
        result.push_back(std::move(device));
    }
    return result;
}

void PrinterQtFacade::updateDevices() {
    QList<PrinterDevice> devices;
    bool scanning = false;
    bool failed = false;
    QStringList errors;
    for (const auto& [key, source] : m_sources) {
        devices.append(source.localDevices);
        devices.append(source.cloudDevices);
        scanning |= source.discovery == DiscoveryScanning;
        failed |= source.discovery == DiscoveryError || source.discovery == DiscoveryWarning;
        if (!source.discoveryError.isEmpty()) errors.append(source.discoveryError);
    }
    m_devices.replaceDevices(devices);
    if (const auto* current = m_devices.findById(m_selectedDevice.deviceId);
        current && current->online != m_selectedDevice.online) {
        m_selectedDevice.online = current->online;
        emit selectedDeviceChanged();
        emit connectionChanged();
    }
    m_discoveryError = errors.join(QLatin1Char('\n'));
    m_discoveryState = scanning ? DiscoveryScanning : failed
        ? (devices.isEmpty() ? DiscoveryError : DiscoveryWarning)
        : (devices.isEmpty() ? DiscoveryEmpty : DiscoveryReady);
    emit discoveryChanged();
}

void PrinterQtFacade::handleSourceEvent(const QString& key, const PrinterCore::Event& event) {
    using PrinterCore::EventType;
    auto& source = m_sources.at(key);
    switch (event.type) {
    case EventType::Availability:
        source.initialized = true;
        source.available = event.available;
        source.version = fromStd(event.version);
        source.error = fromStd(event.error);
        if (key == m_currentSource) {
            m_agentAvailable = source.available;
            m_agentVersion = source.version;
            m_agentError = source.error;
            emit agentChanged();
        }
        if (source.scanWhenReady) {
            source.scanWhenReady = false;
            if (source.available) source.agent->scan();
            else {
                source.discovery = DiscoveryEmpty;
                updateDevices();
            }
        }
        emit authChanged();
        return;
    case EventType::ScanStarted:
        source.discovery = DiscoveryScanning;
        m_discoveryState = DiscoveryScanning;
        emit discoveryChanged();
        emit authChanged();
        return;
    case EventType::ScanFinished: {
        auto devices = sourceDevices(key, source, event.devices);
        // Legacy fixtures and injected agents may report devices together.
        if (event.success || !devices.isEmpty()) source.localDevices = devices;
        source.discoveryError = source.available ? fromStd(event.error) : QString();
        source.discovery = !source.discoveryError.isEmpty()
            ? (event.success ? DiscoveryWarning : DiscoveryError)
            : (devices.isEmpty() ? DiscoveryEmpty : DiscoveryReady);
        updateDevices();
        if (key == m_configuringMoonraker) {
            m_configuringMoonraker.clear();
            if (!devices.isEmpty() && devices.first().online)
                startConnection(devices.first());
            else {
                m_connectionError = tr("Unable to read the configured Moonraker device.");
                emit connectionChanged();
            }
        }
        return;
    }
    case EventType::CloudDevicesChanged:
        if (source.auth != SignedIn || event.requestId != source.authRequest) return;
        if (event.refreshing) {
            source.cloudState = DiscoveryScanning;
        } else if (event.success) {
            source.cloudDevices = sourceDevices(key, source, event.devices);
            source.cloudState = source.cloudDevices.isEmpty() ? DiscoveryEmpty : DiscoveryReady;
            updateDevices();
        } else {
            source.cloudState = DiscoveryError;
            for (auto& device : source.cloudDevices) device.online = false;
            updateDevices();
        }
        emit authChanged();
        return;
    case EventType::LoginFinished:
        if (source.auth != SigningIn || event.requestId != source.authRequest) return;
        source.authTimer->stop();
        source.auth = event.success && !event.accountId.empty() ? SignedIn : AuthError;
        source.authError = source.auth == SignedIn ? QString()
            : source.agent->capabilities().webAuthorization ? tr("Sign-in failed. Please try again.")
            : tr("Sign-in failed. Check your credentials and try again.");
        if (source.auth == SignedIn) {
            const auto accountKey = key + QChar(0) + fromStd(event.accountRegion)
                + QChar(0) + fromStd(event.accountId);
            auto& identity = m_accountIdentities[accountKey];
            if (!identity) identity = ++m_nextSessionId;
            source.accountIdentity = identity;
            source.accountName = fromStd(event.accountName);
            source.accountSession = ++m_nextSessionId;
            source.cloudState = DiscoveryScanning;
        } else {
            source.authRequest = 0;
        }
        emit authChanged();
        return;
    case EventType::AccountExpired:
        if (source.auth != SignedIn || event.requestId != source.authRequest) return;
        source.auth = AuthExpired;
        clearAccountDevices(key, source);
        return;
    case EventType::LogoutFinished:
        if (!source.logoutPending) return;
        source.logoutPending = false;
        if (key == QStringLiteral("bambu")) {
            const auto region = std::exchange(source.pendingLoginRegion, QString{});
            if (!event.success) {
                source.authError = tr("Bambu Lab could not sign out. You are still signed in.");
                emit authChanged();
                return;
            }
            source.auth = SignedOut;
            clearAccountDevices(key, source);
            if (!region.isEmpty())
                setBambuLoginRegion(region);
            return;
        }
        if (!event.success) source.authError = tr("Signed out locally. The service could not confirm sign-out.");
        emit authChanged();
        return;
    default:
        break;
    }
    const QString nativeId = fromStd(event.deviceId);
    if (key == m_attempt.device.source && m_attempt.session && event.sessionId == m_attempt.session
        && nativeId == m_attempt.device.nativeId) {
        if (event.type != EventType::ConnectionChanged) return;
        if (!event.success) {
            if (event.accessRequired) {
                m_connectionTimer.stop();
                m_deviceAccessRequired = true;
                m_connectionError = tr("Enter the access code shown on your printer.");
                emit connectionChanged();
            } else {
                finishConnectionAttempt(key.startsWith(QStringLiteral("moonraker-"))
                    ? tr("Unable to connect to Moonraker. Check the address and API key.")
                    : tr("Unable to connect to this device. Try again."));
            }
            return;
        }
        const auto device = m_attempt.device;
        if (device.accountSession && device.accountSession != source.accountSession) return;
        // Another source can start printing while its connection is still live.
        if (connected() && (!jobStatusFresh() || printing() || transferBusy())) {
            finishConnectionAttempt(tr("The current device is busy."));
            return;
        }
        const bool sameDevice = device.deviceId == m_selectedDevice.deviceId;
        if (m_sessionId) invalidateCurrentConnection();
        if (!sameDevice) resetCurrentJob();
        m_sessionId = m_attempt.session;
        if (sameDevice && m_displayDeviceId == device.deviceId) m_displaySessionId = m_sessionId;
        m_selectedDevice = device;
        m_currentSource = key;
        m_attempt = {};
        m_connectionTimer.stop();
        m_connectionState = Connected;
        m_connectionError.clear();
        m_deviceAccessRequired = false;
        updateAgentProperties();
        emit selectedDeviceChanged();
        emit connectionChanged();
        emit statusChanged();
        return;
    }
    if (key != m_currentSource || !m_sessionId || event.sessionId != m_sessionId
        || nativeId != m_selectedDevice.nativeId
        || (m_selectedDevice.accountSession && m_selectedDevice.accountSession != source.accountSession)) return;
    handleAgentEvent(event);
}

void PrinterQtFacade::handleAgentEvent(const PrinterCore::Event& event) {
    using PrinterCore::EventType;
    Q_ASSERT(QThread::currentThread() == thread());
    QString error = fromStd(event.error);
    if (m_backendName == QStringLiteral("Moonraker") && !error.isEmpty()) {
        if (event.error == "Invalid Moonraker endpoint or API key") error = tr("Invalid Moonraker endpoint or API key");
        else if (event.error == "Moonraker uses the configured API key, not a cloud account") error = tr("Moonraker uses the configured API key, not a cloud account");
        else if (event.error == "Moonraker authorization failed. Check the API key.") error = tr("Moonraker authorization failed. Check the API key.");
        else if (event.error == "Klipper is not ready") error = tr("Klipper is not ready");
        else if (event.error == "Invalid printer object list") error = tr("Invalid printer object list");
        else if (event.error == "Klipper readiness status is unavailable") error = tr("Klipper readiness status is unavailable");
        else if (event.error == "Klipper is not ready or returned invalid status") error = tr("Klipper is not ready or returned invalid status");
        else if (event.error == "Invalid print status") error = tr("Invalid print status");
        else if (event.error == "Moonraker submission is unavailable or unsupported") error = tr("Moonraker submission is unavailable or unsupported");
        else if (event.error == "Cannot snapshot the G-code file") error = tr("Cannot snapshot the G-code file");
        else if (event.error == "Cannot snapshot the G-code file, or the source changed") error = tr("Cannot snapshot the G-code file, or the source changed");
        else if (event.error == "Invalid Moonraker destination filename") error = tr("Use a filename without directories, quotes, or control characters.");
        else if (event.error == "Upload outcome is unexpected. Check the printer before retrying.") error = tr("Upload outcome is unexpected. Check the printer before retrying.");
        else if (event.error == "File uploaded, but readiness could not be confirmed. Printing was not requested.") error = tr("File uploaded, but readiness could not be confirmed. Printing was not requested.");
        else if (event.error == "Print start could not be confirmed") error = tr("Print start could not be confirmed");
        else if (event.error == "Print control is unavailable. Check the printer state.") error = tr("Print control is unavailable. Check the printer state.");
        else if (event.error == "Print control outcome is unknown") error = tr("Print control outcome is unknown");
        else if (event.error == "Moonraker camera is not supported") error = tr("Moonraker camera is not supported");
        else error = tr("Moonraker HTTP request failed. Check the printer before retrying.");
    }
    switch (event.type) {
    case EventType::CapabilitiesChanged:
        refreshCapabilities();
        break;
    case EventType::ConnectionChanged: {
        const bool wasConnected = connected();
        m_connectionError = error;
        m_deviceAccessRequired = event.accessRequired;
        m_connectionState = event.success ? Connected
            : (error.isEmpty() ? Disconnected : ConnectionError);
        if (!event.success) {
            resetCameraSession(false);
            m_statusFreshnessTimer.stop();
            m_hasStatus = false; // Keep the last job for context, but never treat it as live telemetry.
            if (m_controlRequestId) m_controlOutcomeUnknown = true;
            if (m_deviceRequestId) {
                m_deviceOutcomeUnknown = true;
                m_deviceRequestId = 0;
                m_deviceCommandTimer.stop();
                m_deviceControlError = tr("Connection lost. Check the printer before retrying the operation.");
            }
            m_controlRequestId = 0;
            if (m_transferState == TransferUploading || m_transferState == TransferStarting)
                markTransferUnknown(tr("The connection was lost. Reconnecting to read the current printer state."));
            if (wasConnected && !m_capabilities.automaticStatusRecovery) m_sessionId = 0; // Late events cannot revive a lost connection.
            emit statusChanged();
            emit jobChanged();
        }
        LOG_INFO("Printer connection success={} error={}", event.success, event.error);
        emit connectionChanged();
        break;
    }
    case EventType::StatusChanged:
        if (!connected() || event.status.deviceId != event.deviceId) break;
        {
            auto status = fromCore(event.status);
            status.deviceId = m_selectedDevice.deviceId;
            applyStatus(status);
        }
        if (event.status.state == "error" && !event.error.empty()) {
            m_jobError = fromStd(event.error); emit jobChanged();
        }
        break;
    case EventType::TransferProgress:
        if (!connected() || m_transferState != TransferUploading
            || event.requestId == 0 || event.requestId != m_transferRequestId
            || !std::isfinite(event.progress)) break;
        if (!event.status.fileName.empty()) {
            m_submittedFileName = m_displayRemotePath = fromStd(event.status.fileName);
        }
        if (event.command == "start") {
            m_transferState = TransferStarting; m_startConfirmationTimer.start();
        }
        m_transferProgress = std::max(m_transferProgress, std::clamp(event.progress, 0.0, 1.0));
        emit jobChanged();
        break;
    case EventType::JobCommandFinished:
        if (!connected()) break;
        if (event.command == "send") {
            if ((m_transferState != TransferUploading && m_transferState != TransferStarting && m_transferState != TransferUnknown) || event.requestId == 0
                || event.requestId != m_transferRequestId) break;
            if (!event.status.fileName.empty()) {
                m_submittedFileName = m_displayRemotePath = fromStd(event.status.fileName);
            }
            if (event.cancelled) {
                m_startConfirmationTimer.stop(); m_transferState = TransferCancelled;
                m_transferRequestId = 0; m_jobError.clear(); emit jobChanged(); break;
            }
            if (!event.success) {
                if (event.outcomeUnknown)
                    markTransferUnknown(tr("Submission is not confirmed. Reading the current printer state.")
                                        + (error.isEmpty() ? QString() : QStringLiteral("\n") + error));
                else failTransfer(error);
                break;
            }
            m_submissionNotice = true;
            m_transferProgress = 1.0;
            m_transferState = m_printNow ? TransferStarting : TransferUploaded;
            if (m_printNow) m_startConfirmationTimer.start();
            else m_transferRequestId = 0;
        } else {
            if (event.requestId == 0 || event.requestId != m_controlRequestId
                || fromStd(event.command) != m_controlCommand) break;
            m_controlRequestId = 0;
            m_controlOutcomeUnknown = event.outcomeUnknown;
            m_jobError = event.outcomeUnknown
                ? tr("Command is not confirmed. Reading the current printer state.") : error;
            if (!event.success) setJobStateFromPrinter(m_status.state);
            // Commands were already marked pending when dispatched. A newer
            // device status is authoritative; late success must not regress it.
        }
        emit jobChanged();
        break;
    case EventType::DeviceCommandFinished:
        if (!connected() || !m_deviceRequestId || event.requestId != m_deviceRequestId
            || fromStd(event.command) != m_deviceAction) break;
        m_deviceCommandTimer.stop();
        m_deviceRequestId = 0;
        m_deviceOutcomeUnknown = event.outcomeUnknown;
        m_deviceControlError = event.outcomeUnknown
            ? tr("Command outcome is unknown. Check the printer before retrying.")
            : (event.success ? QString() : tr("The device operation failed. See connection diagnostics for details."));
        m_deviceControlMessage = event.success ? tr("Command accepted. Waiting for device feedback.") : QString();
        LOG_INFO("Printer device command completed action={} request={} success={} unknown={}", event.command, event.requestId, event.success, event.outcomeUnknown);
        if (!event.error.empty()) LOG_WARN("Printer device command failed: {}", event.error);
        emit deviceControlChanged();
        emit jobChanged();
        break;
    case EventType::CameraStreamCommandFinished:
        if (event.command == "open") {
            if (m_cameraSessionState != CameraOpening
                && m_cameraSessionState != CameraLoading) {
                break;
            }
            if (!event.success) {
                scheduleCameraRetry(error);
            } else {
                // The detail available before open may contain an expired HLS
                // URL. Wait for the post-open status refresh before exposing a
                // source to the media player, even if the old URL was nonempty.
                m_cameraSessionState = CameraLoading;
                emit cameraChanged();
            }
        } else if (event.command == "close" && m_cameraSessionState == CameraClosing) {
            m_cameraSessionState = event.success ? CameraIdle : CameraError;
            m_cameraSessionError = event.success ? QString() : error;
            emit cameraChanged();
        }
        break;
    default:
        break;
    }
}

void PrinterQtFacade::initializeCameraSession() {
    m_cameraRetryTimer.setSingleShot(true);
    m_cameraOpenTimeout.setSingleShot(true);
    connect(&m_cameraRetryTimer, &QTimer::timeout, this, [this] {
        if (connected() && (m_cameraSessionState == CameraOpening
                            || m_cameraSessionState == CameraLoading)) {
            beginCameraOpen();
        }
    });
    connect(&m_cameraOpenTimeout, &QTimer::timeout, this, [this] {
        scheduleCameraRetry(tr("Timed out waiting for the camera stream"));
    });
}

void PrinterQtFacade::beginCameraOpen() {
    if (!connected() || !m_capabilities.camera || !m_status.cameraAvailable) {
        m_cameraSessionState = CameraError;
        m_cameraSessionError = tr("Video is unavailable for this printer");
        emit cameraChanged();
        return;
    }
    m_cameraSessionState = CameraOpening;
    m_cameraSessionError.clear();
    m_cameraOpenTimeout.start(15000);
    emit cameraChanged();
    m_agent->setCameraStreamEnabled(true);
}

void PrinterQtFacade::scheduleCameraRetry(const QString& error) {
    if (m_cameraSessionState != CameraOpening
        && m_cameraSessionState != CameraLoading) {
        return;
    }
    m_cameraOpenTimeout.stop();
    if (m_cameraRetryAttempt >= 2) {
        m_cameraSessionState = CameraError;
        m_cameraSessionError = error.isEmpty()
            ? tr("Unable to open the camera stream") : error;
        emit cameraChanged();
        return;
    }
    const int retryDelayMs = 1000 << m_cameraRetryAttempt;
    ++m_cameraRetryAttempt;
    m_cameraSessionState = CameraOpening;
    m_cameraSessionError = error;
    emit cameraChanged();
    m_cameraRetryTimer.start(retryDelayMs);
}

void PrinterQtFacade::resetCameraSession(bool requestClose) {
    m_cameraRetryTimer.stop();
    m_cameraOpenTimeout.stop();
    if (requestClose && (cameraSessionActive() || m_cameraSessionState == CameraError)) {
        m_agent->setCameraStreamEnabled(false);
    }
    const bool changed = m_cameraSessionState != CameraIdle
        || !m_cameraSessionError.isEmpty();
    m_cameraSessionState = CameraIdle;
    m_cameraSessionError.clear();
    m_cameraRetryAttempt = 0;
    if (changed) {
        emit cameraChanged();
    }
}

QString PrinterQtFacade::remainingTime() const {
    if (m_status.estimatedTimeSeconds < 0 || !std::isfinite(m_status.estimatedTimeSeconds)) return tr("Unknown");
    const double remaining = qMax(0.0, m_status.estimatedTimeSeconds - m_status.printDurationSeconds);
    const int seconds = static_cast<int>(remaining);
    return QStringLiteral("%1:%2")
        .arg(seconds / 3600, 2, 10, QLatin1Char('0'))
        .arg((seconds % 3600) / 60, 2, 10, QLatin1Char('0'));
}

void PrinterQtFacade::refreshDevices() {
    for (auto& [key, source] : m_sources) {
        if (source.available && source.discovery != DiscoveryScanning) {
            if (key == QStringLiteral("bambu")) source.agent->scan();
            source.agent->refreshDevices();
        } else if (!source.initialized && source.agent->capabilities().discovery) {
            source.scanWhenReady = true;
        }
    }
}

void PrinterQtFacade::startDiscovery(bool initialOnly) {
    for (auto& [key, source] : m_sources) {
        if (!source.agent->capabilities().discovery || source.discovery == DiscoveryScanning
            || (initialOnly && source.discovery != DiscoveryIdle)) continue;
        if (source.initialized || !m_qualifiedDeviceIds)
            source.agent->scan();
        else
            source.scanWhenReady = true;
    }
}

bool PrinterQtFacade::supportsAccount() const {
    return m_sources.at(QStringLiteral("flashforge")).agent->capabilities().account;
}

PrinterQtFacade::AuthState PrinterQtFacade::authState() const {
    return m_sources.at(QStringLiteral("flashforge")).auth;
}

bool PrinterQtFacade::signedIn() const {
    return std::any_of(m_sources.begin(), m_sources.end(), [](const auto& entry) {
        return entry.second.auth == SignedIn;
    });
}

QString PrinterQtFacade::accountName() const {
    return m_sources.at(QStringLiteral("flashforge")).accountName;
}

QString PrinterQtFacade::authError() const {
    return m_sources.at(QStringLiteral("flashforge")).authError;
}

QVariantList PrinterQtFacade::printingAccounts() const {
    QVariantList accounts;
    for (const auto& [key, source] : m_sources) {
        const auto capabilities = source.agent->capabilities();
        if (!capabilities.account) continue;
        QVariantMap account{
            {"source", key}, {"label", source.label}, {"available", source.available},
            {"componentError", source.error},
            {"state", source.auth}, {"name", source.accountName}, {"error", source.authError},
            {"cloudState", source.cloudState}, {"logoutPending", source.logoutPending},
            {"webAuthorization", capabilities.webAuthorization},
        };
#if defined(GPLATFORM_HAS_BAMBU_WEBENGINE)
        if (key == QStringLiteral("bambu")) {
            if (const auto* bambu = dynamic_cast<BambuPrinterAgent*>(source.agent.get()))
                account.insert(QStringLiteral("loginRegion"), bambu->loginRegion());
        }
#endif
        accounts.append(account);
    }
    return accounts;
}

QObject* PrinterQtFacade::bambuAuthorization() const {
#if defined(GPLATFORM_HAS_BAMBU_WEBENGINE)
    const auto it = m_sources.find(QStringLiteral("bambu"));
    if (it != m_sources.end())
        return dynamic_cast<BambuPrinterAgent*>(it->second.agent.get());
#endif
    return nullptr;
}

void PrinterQtFacade::login(const QString& username, const QString& password) {
    loginAccount(QStringLiteral("flashforge"), username, password);
}

void PrinterQtFacade::loginAccount(const QString& key, const QString& username, const QString& password) {
    const auto it = m_sources.find(key);
    if (it == m_sources.end()) return;
    auto& source = it->second;
    const auto capabilities = source.agent->capabilities();
    if (!capabilities.account || !source.available || source.logoutPending
        || source.auth == SigningIn || source.auth == SignedIn) return;
    if (!capabilities.webAuthorization && (username.trimmed().isEmpty() || password.isEmpty())) return;
    source.auth = SigningIn;
    source.authError.clear();
    source.authRequest = ++m_nextRequestId;
    // Web authorization waits for interactive input, including vendor verification codes.
    if (!capabilities.webAuthorization)
        source.authTimer->start(45000);
    emit authChanged();
    source.agent->login(username.trimmed().toStdString(), password.toStdString(), source.authRequest);
}

void PrinterQtFacade::cancelAccountLogin(const QString& key) {
    const auto it = m_sources.find(key);
    if (it == m_sources.end() || it->second.auth != SigningIn) return;
    auto& source = it->second;
    source.authTimer->stop();
    source.authRequest = 0;
    source.auth = AuthCancelled;
    source.authError.clear();
    source.agent->cancelLogin();
    emit authChanged();
}

bool PrinterQtFacade::setBambuLoginRegion(const QString& selection) {
#if defined(GPLATFORM_HAS_BAMBU_WEBENGINE)
    const auto key = QStringLiteral("bambu");
    auto* bambu = qobject_cast<BambuPrinterAgent*>(bambuAuthorization());
    if (!bambu) return false;
    auto& source = m_sources.at(key);
    if (!source.available || source.logoutPending) return false;
    if (bambu->loginRegion() == selection) return true;
    if (!bambu->supportsLoginRegion(selection)) {
        source.authError = tr("This Bambu Lab installation does not configure the selected login region.");
        emit authChanged();
        return false;
    }

    if (source.auth == SignedIn) {
        source.pendingLoginRegion = selection;
        logoutAccount(key);
        if (!source.logoutPending) {
            source.pendingLoginRegion.clear();
            return false;
        }
        return true;
    } else {
        cancelAccountLogin(key);
    }

    const bool changed = bambu->setLoginRegion(selection);
    source.auth = changed ? SignedOut : AuthError;
    source.authError = changed ? QString() : tr("The Bambu Lab connection could not switch login regions.");
    emit authChanged();
    return changed;
#else
    Q_UNUSED(selection)
    return false;
#endif
}

void PrinterQtFacade::clearAccountDevices(const QString& key, Source& source) {
    if (m_attempt.session && m_attempt.device.source == key && m_attempt.device.accountSession)
        finishConnectionAttempt(tr("The account session ended."));
    if (m_selectedDevice.source == key && m_selectedDevice.accountSession) {
        invalidateCurrentConnection();
        m_selectedDevice.online = false;
        emit selectedDeviceChanged();
    }
    source.accountSession = 0;
    source.authRequest = 0;
    source.accountName.clear();
    source.accountIdentity = 0;
    source.cloudState = DiscoveryIdle;
    source.cloudDevices.clear();
    updateDevices();
    emit authChanged();
}

void PrinterQtFacade::logout() {
    logoutAccount(QStringLiteral("flashforge"));
}

void PrinterQtFacade::logoutAccount(const QString& key) {
    const auto it = m_sources.find(key);
    if (it == m_sources.end()) return;
    auto& source = it->second;
    if (source.auth != SignedIn || source.logoutPending) return;
    if (m_selectedDevice.source == key && m_selectedDevice.accountSession
        && transferBusy()) return;
    source.authError.clear();
    source.logoutPending = true;
    if (key == QStringLiteral("bambu")) {
        emit authChanged();
    } else {
        source.auth = SignedOut;
        clearAccountDevices(key, source);
    }
    source.agent->logout();
}

void PrinterQtFacade::refreshAccountDevices(const QString& key) {
    const auto it = m_sources.find(key);
    if (it == m_sources.end() || it->second.auth != SignedIn || it->second.logoutPending
        || it->second.cloudState == DiscoveryScanning) return;
    it->second.agent->refreshDevices();
}

QVariantMap PrinterQtFacade::deviceInfo(const QString& deviceId) const {
    const auto* device = m_devices.findById(deviceId);
    if (!device && m_selectedDevice.deviceId == deviceId) device = &m_selectedDevice;
    if (!device || deviceId.isEmpty()) return {};
    const auto& source = m_sources.at(device->source);
    const bool cloud = device->route == Cloud;
    const bool authorized = !device->accountSession
        || (source.auth == SignedIn && device->accountSession == source.accountSession);
    return {{"name", device->name}, {"model", device->model}, {"ip", device->ip},
            {"source", source.label}, {"sourceKey", device->source},
            {"account", cloud && authorized ? source.accountName : QString()},
            {"route", device->route}, {"online", device->online && authorized},
            {"authorizationRequired", !authorized}};
}

bool PrinterQtFacade::canDisconnect() const {
    return !m_attempt.session && connected() && !transferBusy();
}

bool PrinterQtFacade::canReconnect() const {
    return !m_attempt.session && !m_selectedDevice.deviceId.isEmpty() && m_selectedDevice.online
        && m_agentAvailable && !printing() && !deviceControlBusy() && !m_deviceOutcomeUnknown
        && (!transferBusy() || (!connected() && (m_transferState == TransferUnknown || m_controlOutcomeUnknown)));
}

void PrinterQtFacade::invalidateCurrentConnection() {
    resetCameraSession(true);
    if (m_deviceRequestId) {
        m_deviceRequestId = 0;
        m_deviceCommandTimer.stop();
        m_deviceOutcomeUnknown = true;
        m_deviceControlError = tr("Connection lost. Check the printer before retrying the operation.");
    }
    if (m_controlRequestId) {
        m_controlRequestId = 0;
        m_controlOutcomeUnknown = true;
    }
    if (m_transferState == TransferUploading || m_transferState == TransferStarting)
        markTransferUnknown(tr("The connection was lost. Reconnecting to read the current printer state."));
    m_sessionId = 0;
    m_agent->releaseDevice();
    m_connectionState = Disconnected;
    m_statusFreshnessTimer.stop();
    m_hasStatus = false;
    emit connectionChanged();
    emit statusChanged();
    emit jobChanged();
}

void PrinterQtFacade::resetCurrentJob() {
    m_transferRequestId = m_controlRequestId = 0;
    m_controlOutcomeUnknown = false;
    m_startConfirmationTimer.stop();
    m_transferState = TransferIdle;
    m_submittedFileName.clear();
    m_submissionDisplayName.clear();
    m_requestedDisplayName.clear();
    m_displayRemotePath.clear();
    m_displayDeviceId.clear();
    m_displaySessionId = 0;
    m_jobError.clear();
    m_status = {};
    m_jobState = JobIdle;
    m_transferProgress = 0.0;
    m_deviceControlError.clear();
    m_deviceControlMessage.clear();
    m_hasStatus = false;
    m_jobNoticeDismissed = false;
    m_submissionNotice = false;
}

bool PrinterQtFacade::disconnectDevice() {
    if (!canDisconnect()) return false;
    invalidateCurrentConnection();
    m_connectionError.clear();
    m_deviceAccessRequired = false;
    emit connectionChanged();
    return true;
}

bool PrinterQtFacade::reconnectDevice() {
    if (!canReconnect()) return false;
    if (const auto* listed = m_devices.findById(m_selectedDevice.deviceId)) return startConnection(*listed);
    return startConnection(m_selectedDevice);
}

QVariantMap PrinterQtFacade::deviceCapabilities() const {
    const auto c = m_currentSource == QStringLiteral("bambu") && !statusFresh()
        ? PrinterCore::DeviceControls{} : m_status.controls;
    return {{"nozzleName", m_status.nozzleName}, {"nozzle", c.nozzle}, {"bed", c.bed}, {"motion", c.motion}, {"homing", c.homing},
        {"extrusion", c.extrusion}, {"light", c.light}, {"fan", c.fan}, {"fanPercentage", c.fanPercentage},
        {"maxNozzleTemperature", c.maxNozzleTemperature}, {"maxBedTemperature", c.maxBedTemperature},
        {"minExtrudeTemperature", c.minExtrudeTemperature}};
}

QVariantMap PrinterQtFacade::deviceDetails() const {
    return {{"firmware", m_status.firmware}, {"x", m_status.position[0]}, {"y", m_status.position[1]},
        {"z", m_status.position[2]}, {"positionAvailable", m_status.positionAvailable},
        {"lightOn", m_status.lightOn}, {"lightCloseRecheck", m_status.lightCloseRecheck}, {"fanSpeed", m_status.fanSpeed}};
}

QString PrinterQtFacade::lightControlTarget() const {
    if (m_currentSource != QStringLiteral("bambu") || !connected() || !m_sessionId || m_attempt.session)
        return {};
    return QString::number(m_sessionId) + QLatin1Char('/') + m_selectedDevice.deviceId;
}

bool PrinterQtFacade::deviceControlsReady() const {
    return statusFresh() && !m_attempt.session && !transferBusy() && m_controlRequestId == 0
        && (m_currentSource != QStringLiteral("bambu") || (!deviceControlBusy() && !m_deviceOutcomeUnknown));
}

bool PrinterQtFacade::movementReady() const {
    const auto s = m_status.state.toLower();
    return deviceControlsReady() && (s == "ready" || s == "completed" || s == "cancel");
}

void PrinterQtFacade::controlDevice(const QString& action, double value, const QString& axis,
                                    const QString& lightConfirmationTarget) {
    const bool confirmed = !lightConfirmationTarget.isEmpty();
    if (confirmed && (action != "light" || value != 0 || lightConfirmationTarget != lightControlTarget()))
        return;
    if (!deviceControlsReady()) return;
    const auto& c = m_status.controls;
    const bool valid = std::isfinite(value) && (
        (action == "nozzle" && c.nozzle && value >= 0 && value <= c.maxNozzleTemperature)
        || (action == "bed" && c.bed && value >= 0 && value <= c.maxBedTemperature)
        || (action == "preheatPLA" && c.nozzle && c.bed && c.maxNozzleTemperature >= 210 && c.maxBedTemperature >= 60)
        || (action == "preheatPETG" && c.nozzle && c.bed && c.maxNozzleTemperature >= 240 && c.maxBedTemperature >= 80)
        || (action == "heatersOff" && (c.nozzle || c.bed))
        || (action == "move" && c.motion && movementReady() && (axis == "x" || axis == "y" || axis == "z") && std::abs(value) <= 10 && value != 0)
        || (action == "home" && c.homing && movementReady())
        || (action == "extrude" && c.extrusion && movementReady() && m_status.nozzleTemperature >= c.minExtrudeTemperature && std::abs(value) <= 100 && value != 0)
        || (action == "light" && c.light && (value == 1 || (value == 0 && (!m_status.lightCloseRecheck || confirmed))))
        || (action == "fan" && c.fan && value >= 0 && value <= 100 && (c.fanPercentage || value == 0 || value == 100)));
    if (!valid) {
        m_deviceControlError = tr("This operation is unavailable or outside the device limits.");
        emit deviceControlChanged();
        return;
    }
    PrinterCore::DeviceCommand command;
    command.requestId = ++m_nextRequestId;
    command.action = action.toStdString();
    command.axis = axis.toStdString();
    command.heater = m_status.nozzleName.toStdString();
    command.value = value;
    command.confirmed = confirmed;
    m_deviceRequestId = command.requestId;
    m_deviceAction = action;
    m_deviceControlError.clear();
    m_deviceControlMessage.clear();
    m_deviceCommandTimer.start();
    emit deviceControlChanged();
    emit jobChanged();
    if (confirmed && lightConfirmationTarget != lightControlTarget()) return;
    LOG_INFO("Printer device command dispatched action={} value={} axis={} request={}", command.action, command.value, command.axis, command.requestId);
    m_agent->controlDevice(command);
}

void PrinterQtFacade::selectDevice(const QString& deviceId) {
    connectDevice(deviceId);
}

bool PrinterQtFacade::connectDevice(const QString& deviceId) {
    const auto* device = m_devices.findById(deviceId);
    if (!device) return false;
    if (connected() && m_selectedDevice.deviceId == deviceId) return true;
    if (!canConfigureBackend() && !(m_selectedDevice.deviceId == deviceId && canReconnect())) return false;
    return startConnection(*device);
}

bool PrinterQtFacade::startConnection(const PrinterDevice& device) {
    const auto& source = m_sources.at(device.source);
    if (!source.available || !device.online || m_attempt.session
        || (device.accountSession && device.accountSession != source.accountSession)) return false;
    m_attempt = {device, ++m_nextSessionId};
    // One SDK instance can control one route. Its previous telemetry becomes stale
    // when beginning another connection, while the current target identity is retained.
    if (device.source == m_currentSource && m_sessionId) invalidateCurrentConnection();
    m_connectionError.clear();
    m_deviceAccessRequired = false;
    if (!connected()) m_connectionState = Connecting;
    m_connectionTimer.start(35000);
    emit connectionChanged();
    auto selected = toCore(m_attempt.device);
    selected.sessionId = m_attempt.session;
    source.agent->selectDevice(selected);
    return true;
}

void PrinterQtFacade::finishConnectionAttempt(const QString& error) {
    if (!m_attempt.session) return;
    auto& source = m_sources.at(m_attempt.device.source);
    m_attempt.session = 0;
    m_connectionTimer.stop();
    m_connectionError = error;
    m_deviceAccessRequired = false;
    if (!connected()) m_connectionState = error.isEmpty() ? Disconnected : ConnectionError;
    source.agent->releaseDevice();
    emit connectionChanged();
}

void PrinterQtFacade::cancelConnection() {
    finishConnectionAttempt({});
}

void PrinterQtFacade::provideDeviceAccess(const QString& credential) {
    if (credential.trimmed().isEmpty()) return;
    if (!m_attempt.session && !connected() && !m_capabilities.automaticStatusRecovery
        && (m_transferState == TransferUnknown || m_controlOutcomeUnknown)) {
        reconnectDevice(); // Recover the retained target before passing its credentials.
    }
    if (!m_attempt.session) return;
    auto& source = m_sources.at(m_attempt.device.source);
    if (m_attempt.device.accountSession && m_attempt.device.accountSession != source.accountSession) return;
    m_connectionError.clear();
    m_deviceAccessRequired = false;
    m_connectionTimer.start(35000);
    emit connectionChanged();
    source.agent->provideDeviceAccess(credential.trimmed().toStdString());
}

void PrinterQtFacade::submitJob(const QString& filePath,
                                const QString& destinationName,
                                const QString& formatId,
                                bool printNow,
                                bool levelingBeforePrint,
                                bool flowCalibration,
                                bool firstLayerInspection,
                                bool timeLapseVideo,
                                bool useMaterialStation) {
    submitJobWithSource(filePath, destinationName, formatId, printNow, levelingBeforePrint,
        flowCalibration, firstLayerInspection, timeLapseVideo, useMaterialStation, {});
}

void PrinterQtFacade::submitJobWithSource(const QString& filePath, const QString& destinationName,
        const QString& formatId, bool printNow, bool levelingBeforePrint, bool flowCalibration,
        bool firstLayerInspection, bool timeLapseVideo, bool useMaterialStation,
        std::shared_ptr<const void> sourceLease) {
    if (m_attempt.session || transferBusy()) return; // Never replace a pending or unresolved submission.
    m_jobNoticeDismissed = false;
    m_submissionNotice = true;
    m_submissionDisplayName = destinationName.trimmed();
    m_transferProgress = 0.0;
    m_submittedFileName.clear();
    if (!connected() || printing() || !m_capabilities.upload || (printNow && !m_capabilities.start)) {
        failTransfer(tr("Connect to an idle printer before sending a file."));
        return;
    }
    if (!m_capabilities.vendorOptions && (levelingBeforePrint || flowCalibration
        || firstLayerInspection || timeLapseVideo || useMaterialStation)) {
        failTransfer(tr("The selected printer does not support these print options."));
        return;
    }
    if (!supportedPrintFormats().contains(formatId)
        || (formatId != QStringLiteral("gcode") && formatId != QStringLiteral("gcode-3mf"))) {
        failTransfer(tr("The selected printer does not support this file format."));
        return;
    }
    const QUrl url(filePath);
    const QString localPath = url.isLocalFile() ? url.toLocalFile() : filePath;
    const QFileInfo info(localPath);
    const QString extension = formatId == QStringLiteral("gcode")
        ? QStringLiteral(".gcode") : QStringLiteral(".gcode.3mf");
    QFile source(localPath);
    if (!info.isFile() || info.size() <= 0 || !source.open(QIODevice::ReadOnly)
        || !info.fileName().endsWith(extension, Qt::CaseInsensitive)) {
        failTransfer(tr("The print file is missing, unreadable, or does not match the selected format."));
        return;
    }
    const bool zip = source.peek(4).startsWith("PK\x03\x04");
    if ((formatId == QStringLiteral("gcode-3mf")) != zip) {
        failTransfer(tr("The print file content does not match the selected format."));
        return;
    }
    QString destination = destinationName.trimmed();
    if (destination.isEmpty()) destination = info.fileName();
    if (!destination.endsWith(extension, Qt::CaseInsensitive)) {
        if (!QFileInfo(destination).suffix().isEmpty()) {
            failTransfer(tr("The destination filename does not match the selected format."));
            return;
        }
        destination += extension;
    }
    bool invalidName = destination.contains('/') || destination.contains('\\')
        || destination.toUtf8().size() > 255 || destination.startsWith('.');
    for (const auto ch : destination) invalidName |= ch.unicode() < 32 || ch.unicode() == 127;
    if (invalidName) {
        failTransfer(tr("Use a filename without directories or control characters."));
        return;
    }
    PrinterCore::PrintJob job;
    job.requestId = ++m_nextRequestId;
    job.formatId = formatId.toStdString();
    job.filePath = info.absoluteFilePath().toStdString();
    job.destinationName = destination.toStdString();
    job.printNow = printNow;
    job.levelingBeforePrint = levelingBeforePrint;
    job.flowCalibration = flowCalibration;
    job.firstLayerInspection = firstLayerInspection;
    job.timeLapseVideo = timeLapseVideo;
    job.useMaterialStation = useMaterialStation;
    job.sourceLease = std::move(sourceLease);
    m_requestedDisplayName = destination;
    m_submissionDisplayName = destination;
    m_displayRemotePath.clear();
    m_displayDeviceId = m_selectedDevice.deviceId;
    m_displaySessionId = m_sessionId;
    m_transferRequestId = job.requestId;
    m_submittedFileName = destination;
    m_printNow = printNow;
    m_jobError.clear();
    m_transferState = TransferUploading;
    emit jobChanged();
    m_agent->submitJob(job);
}

void PrinterQtFacade::pausePrint() {
    if (!m_capabilities.pauseResume || !jobControllable() || m_controlRequestId != 0 || m_jobState != Printing) return;
    m_jobError.clear();
    m_jobNoticeDismissed = false;
    m_submissionNotice = false;
    m_controlRequestId = ++m_nextRequestId;
    m_controlCommand = QStringLiteral("pause");
    m_controlTargetFile = m_status.fileName;
    m_jobState = Pausing;
    emit jobChanged();
    m_agent->controlJob("pause", m_controlRequestId);
}
void PrinterQtFacade::resumePrint() {
    if (!m_capabilities.pauseResume || !jobControllable() || m_controlRequestId != 0 || m_jobState != Paused) return;
    m_jobError.clear();
    m_jobNoticeDismissed = false;
    m_submissionNotice = false;
    m_controlRequestId = ++m_nextRequestId;
    m_controlCommand = QStringLiteral("continue");
    m_controlTargetFile = m_status.fileName;
    m_jobState = Resuming;
    emit jobChanged();
    m_agent->controlJob("continue", m_controlRequestId);
}
void PrinterQtFacade::cancelPrint() {
    if (!m_capabilities.cancel || !jobControllable() || m_controlRequestId != 0) return;
    m_jobError.clear();
    m_jobNoticeDismissed = false;
    m_submissionNotice = false;
    m_controlRequestId = ++m_nextRequestId;
    m_controlCommand = QStringLiteral("cancel");
    m_controlTargetFile = m_status.fileName;
    m_jobState = Stopping;
    emit jobChanged();
    m_agent->controlJob("cancel", m_controlRequestId);
}

void PrinterQtFacade::cancelSubmission() {
    if (!canCancelSubmission()) return;
    if (!m_agent->cancelSubmission(m_transferRequestId)) {
        m_jobError = tr("The start request has already been sent. Wait for the printer state, then use Stop.");
        emit jobChanged();
    }
}

void PrinterQtFacade::refreshPrinterStatus() {
    if (canRefreshStatus()) m_agent->refreshStatus();
}

void PrinterQtFacade::acknowledgeDeviceControlOutcome() {
    if (!m_deviceOutcomeUnknown || deviceControlBusy()) return;
    m_agent->acknowledgeDeviceControlOutcome();
    m_deviceOutcomeUnknown = false;
    m_deviceControlError.clear();
    emit deviceControlChanged();
    emit jobChanged();
}

void PrinterQtFacade::dismissJobStatus() {
    if (m_transferState == TransferUploading || m_transferState == TransferStarting || m_controlRequestId != 0) return;
    // This closes a presentation only. Fresh device status, not this button,
    // determines readiness and resolves unavailable command outcomes.
    m_jobNoticeDismissed = true;
    emit jobChanged();
}

void PrinterQtFacade::startCameraStream() {
    if (m_cameraSessionState == CameraOpening
        || m_cameraSessionState == CameraLoading
        || m_cameraSessionState == CameraReady
        || m_cameraSessionState == CameraClosing) {
        return;
    }
    m_cameraRetryTimer.stop();
    m_cameraOpenTimeout.stop();
    m_cameraRetryAttempt = 0;
    beginCameraOpen();
}

void PrinterQtFacade::stopCameraStream() {
    if (m_cameraSessionState == CameraIdle || m_cameraSessionState == CameraClosing) {
        return;
    }
    m_cameraRetryTimer.stop();
    m_cameraOpenTimeout.stop();
    m_cameraRetryAttempt = 0;
    if (!connected()) {
        resetCameraSession(false);
        return;
    }
    m_cameraSessionState = CameraClosing;
    m_cameraSessionError.clear();
    emit cameraChanged();
    m_agent->setCameraStreamEnabled(false);
}

QString PrinterQtFacade::jobFileName() const {
    const bool ownRemote = !m_displayRemotePath.isEmpty()
        && m_displayDeviceId == m_selectedDevice.deviceId && m_displaySessionId == m_sessionId
        && m_status.fileName == m_displayRemotePath;
    // An authoritative different physical task must never acquire this submission's title.
    if (printing()) {
        if (ownRemote) return m_requestedDisplayName;
        return m_status.fileName.isEmpty() ? tr("Print Job") : m_status.fileName;
    }
    return ownRemote ? m_requestedDisplayName : m_status.fileName;
}

void PrinterQtFacade::applyStatus(const PrinterStatus& status) {
    const QString state = status.state.trimmed().toLower();
    const bool known = QStringList{"printing", "heating", "busy", "calibrate_doing", "pause", "pausing",
                                  "completed", "canceling", "cancel", "ready", "error"}.contains(state);
    if (known && (state != m_status.state || status.fileName != m_status.fileName)) {
        m_jobNoticeDismissed = false;
        m_submissionNotice = false;
    }
    m_status = status;
    m_status.state = state;
    m_hasStatus = true;
    m_hasKnownJobStatus = known;
    m_statusFreshnessTimer.start(12000);
    if (!m_deviceControlMessage.isEmpty() && !deviceControlBusy()) m_deviceControlMessage.clear();
    if (m_cameraSessionState == CameraLoading
        && !status.cameraStreamUrl.isEmpty()) {
        m_cameraRetryTimer.stop();
        m_cameraOpenTimeout.stop();
        m_cameraRetryAttempt = 0;
        m_cameraSessionState = CameraReady;
        m_cameraSessionError.clear();
        emit cameraChanged();
    } else if ((m_cameraSessionState == CameraOpening
                || m_cameraSessionState == CameraLoading
                || m_cameraSessionState == CameraReady)
               && !status.cameraAvailable) {
        m_cameraRetryTimer.stop();
        m_cameraOpenTimeout.stop();
        m_cameraSessionState = CameraError;
        m_cameraSessionError = tr("The printer camera became unavailable");
        emit cameraChanged();
    }
    const bool sameControlTarget = m_controlTargetFile.isEmpty() || status.fileName.isEmpty()
        || status.fileName == m_controlTargetFile;
    const bool active = state == "printing" || state == "heating" || state == "busy" || state == "calibrate_doing" || state == "pause";
    if (known && !(m_controlRequestId != 0 && sameControlTarget && active))
        setJobStateFromPrinter(state);
    // An unavailable outcome is a request for fresh status, never a human lock.
    if (known) m_controlOutcomeUnknown = false;
    if (known && m_transferState == TransferUnknown) {
        const bool own = !m_submittedFileName.isEmpty() && status.fileName == m_submittedFileName;
        m_transferState = own ? TransferIdle : TransferFailed;
        m_transferRequestId = 0; m_startConfirmationTimer.stop();
        if (!own && m_jobError.isEmpty()) m_jobError = tr("Previous submission was not confirmed. The current printer state is shown.");
    }
    if (known && m_transferState == TransferStarting
        && (printing() || state == "completed" || state == "cancel" || state == "error")
        && status.fileName == m_submittedFileName) {
        m_transferState = TransferIdle;
        m_transferRequestId = 0;
        m_startConfirmationTimer.stop();
    }
    emit statusChanged();
    emit connectionChanged();
    // jobControllable also depends on the status job id, which may change
    // without a printer-state transition.
    emit jobChanged();
}

void PrinterQtFacade::setJobStateFromPrinter(const QString& state) {
    const QString normalized = state.trimmed().toLower();
    JobState next = m_jobState;
    if (normalized == QStringLiteral("printing") || normalized == QStringLiteral("heating")
        || normalized == QStringLiteral("busy")
        || normalized == QStringLiteral("calibrate_doing")) {
        next = Printing;
    } else if (normalized == QStringLiteral("pause")) {
        next = Paused;
    } else if (normalized == QStringLiteral("pausing")) {
        next = Pausing;
    } else if (normalized == QStringLiteral("completed")) {
        next = Completed;
    } else if (normalized == QStringLiteral("canceling")) {
        next = Stopping;
    } else if (normalized == QStringLiteral("cancel")) {
        next = Cancelled;
    } else if (normalized == QStringLiteral("ready")) {
        next = JobIdle;
    } else if (normalized == QStringLiteral("error")) {
        next = JobError;
    }
    if (next != m_jobState) {
        m_jobState = next;
        emit jobChanged();
    }
}

} // namespace GPlatform::Printer

REGISTER_PRINTER_QML_SINGLETON_CUSTOM(
    GPlatform::Printer::PrinterQtFacade,
    "PrinterService",
    &GPlatform::Printer::PrinterQtFacade::create)
