// SPDX-License-Identifier: AGPL-3.0-only
// SDK excerpts from OrcaSlicer v2.5.3 (40c05129f566f3aef354ef4f9a6b3761fc678365).
#include "BambuLanSession.hpp"

#include <QUrl>
#include <algorithm>
#include <type_traits>

namespace GPlatform::Printer {
namespace {
using namespace std::chrono_literals;

// Utils/BBLPrinterAgent.cpp, explicitly retype the entry point for the legacy ABI.
template <typename To, typename From>
To as_abi(From fn)
{
    static_assert(std::is_function_v<std::remove_pointer_t<From>>, "as_abi retypes a function pointer");
    return reinterpret_cast<To>(reinterpret_cast<void (*)()>(fn));
}
} // namespace

BambuLanSession::BambuLanSession(Slic3r::BBLNetworkPlugin& plugin, const std::atomic<uint64_t>& selectedSession,
                                 PrinterCore::IPrinterAgent::EventSink sink)
    : m_plugin(plugin), m_selectedSession(selectedSession), m_sink(std::move(sink)),
      m_canDiscover(plugin.get_start_discovery() && plugin.get_set_on_ssdp_msg_fn())
{
    // DevManager.h and DevManager.cpp, DeviceManagerRefresher::on_timer.
    m_certificateRefresh.setInterval(5s);
    connect(&m_certificateRefresh, &QTimer::timeout, this, &BambuLanSession::installDeviceCert);
    m_versionRetry.setSingleShot(true);
    m_versionRetry.setInterval(2s); // MachineObject::RETRY_INTERNAL
    connect(&m_versionRetry, &QTimer::timeout, this, [this] {
        if (m_connection == Connection::Connected && m_machine &&
            m_selectedSession.load() == m_device.sessionId)
            m_machine->command_get_version(false);
    });
}

bool BambuLanSession::canDiscover() const
{
    return m_canDiscover;
}

// Utils/BBLPrinterAgent.cpp.
bool BambuLanSession::start_discovery(bool start, bool sending)
{
    auto agent = m_plugin.get_agent();
    auto func = m_plugin.get_start_discovery();
    if (func && agent)
        return func(agent, start, sending);
    return false;
}

int BambuLanSession::connect_printer(const PrinterCore::Device& device, const std::string& password)
{
    // GUI/DeviceManager.cpp, MachineObject::connect. The SDK receives a bare host.
    // GUI/DeviceManager.hpp defaults local_use_ssl to true for discovered printers.
    // Utils/BBLPrinterAgent.cpp uses the configured cert directory if there is no
    // per-device CA. The app supplies that directory during the existing SDK setup.
    const auto input = QString::fromStdString(device.ip);
    const auto url = QUrl(input.contains(QStringLiteral("//")) ? input : QStringLiteral("http://") + input);
    auto host = url.host(QUrl::FullyEncoded);
    if (host.contains(QLatin1Char(':')))
        host = QLatin1Char('[') + host + QLatin1Char(']');
    auto agent = m_plugin.get_agent();
    auto func = m_plugin.get_connect_printer();
    try {
        if (func && agent && !host.isEmpty())
            return func(agent, device.deviceId, host.toStdString(), "bblp", password, true);
    } catch (...) {
    }
    return -1;
}

int BambuLanSession::disconnect_printer()
{
    auto agent = m_plugin.get_agent();
    auto func = m_plugin.get_disconnect_printer();
    if (func && agent)
        return func(agent);
    return -1;
}

int BambuLanSession::send_message_to_printer(std::string dev_id, std::string json_str, int qos, int flag)
{
    // None of the extracted command builders carries a filament ID.
    auto agent = m_plugin.get_agent();
    auto func = m_plugin.get_send_message_to_printer();
    if (func && agent) {
        switch (m_plugin.network_abi()) {
        case Slic3r::NetworkAbi::Legacy: {
            auto legacy_func = as_abi<Slic3r::func_send_message_to_printer_legacy>(func);
            return legacy_func(agent, std::move(dev_id), std::move(json_str), qos);
        }
        case Slic3r::NetworkAbi::V0203:
        case Slic3r::NetworkAbi::Current:
            return func(agent, std::move(dev_id), std::move(json_str), qos, flag);
        default:
            return -1;
        }
    }
    return -1;
}

void BambuLanSession::scan()
{
    if (m_stopping || !canDiscover())
        return;
    PrinterCore::Event event;
    event.type = PrinterCore::EventType::ScanStarted;
    m_sink(event);
    if (!m_discovering) {
        auto setCallback = m_plugin.get_set_on_ssdp_msg_fn();
        // GUI/GUI_App.cpp starts passive discovery with (true, false).
        m_discovering = setCallback(m_plugin.get_agent(), [this](std::string message) {
            QMetaObject::invokeMethod(this, [this, message = std::move(message)] {
                if (!m_discovering || m_stopping)
                    return;
                OrcaBambu::on_machine_alive(m_discovered, message);
                publishScan(true);
            }, Qt::QueuedConnection);
        }) == 0 && start_discovery(true, false);
    }
    publishScan(m_discovering);
}

void BambuLanSession::publishScan(bool success)
{
    PrinterCore::Event event;
    event.type = PrinterCore::EventType::ScanFinished;
    event.success = success;
    if (success) {
        for (const auto& [id, found] : m_discovered) {
            // GUI/SelectMachinePop.cpp lists free LAN printers for explicit access.
            if (found.is_lan_mode_printer() && found.is_avaliable())
                event.devices.push_back(found.device);
        }
    } else {
        event.error = tr("Unable to start Bambu Lab LAN discovery.").toStdString();
    }
    m_sink(event);
}

void BambuLanSession::selectDevice(const PrinterCore::Device& device)
{
    if (m_stopping || m_selectedSession.load() != device.sessionId)
        return;
    if (m_connection == Connection::Retiring || m_device.sessionId) {
        PrinterCore::Event event;
        event.type = PrinterCore::EventType::ConnectionChanged;
        event.deviceId = device.deviceId;
        event.sessionId = device.sessionId;
        m_sink(event);
        return;
    }
    m_device = device;
    const auto* found = selectedDiscovery();
    const bool allowed = found &&
        m_plugin.get_connect_printer() && m_plugin.get_disconnect_printer() &&
        m_plugin.get_set_on_local_connect_fn() && m_plugin.get_set_on_local_message_fn() &&
        m_plugin.get_send_message_to_printer();
    if (allowed && !found->access_code.empty()) {
        provideDeviceAccess(device.sessionId, found->access_code);
        return;
    }
    publishConnection(false, allowed);
    if (!allowed)
        m_device = {};
}

OrcaBambu::Discovery* BambuLanSession::selectedDiscovery()
{
    const auto found = m_discovered.find(m_device.deviceId);
    if (m_device.route != PrinterCore::DeviceRoute::LocalNetwork ||
        found == m_discovered.end() || !found->second.is_lan_mode_printer() ||
        !found->second.is_avaliable() || found->second.device.ip != m_device.ip)
        return nullptr;
    return &found->second;
}

void BambuLanSession::set_access_code(std::string accessCode)
{
    // Like Orca's LAN binding, this belongs to the device and its printer agent.
    // GPlatform's manual authorization path is process-local.
    if (!accessCode.empty() && m_selectedSession.load() != m_device.sessionId)
        return;
    if (auto* found = selectedDiscovery())
        found->access_code = std::move(accessCode);
}

void BambuLanSession::provideDeviceAccess(uint64_t session, const std::string& accessCode)
{
    if (m_stopping || m_connection != Connection::WaitingForAccess ||
        !session || m_device.sessionId != session || m_selectedSession.load() != session || accessCode.empty())
        return;
    if (!selectedDiscovery()) {
        publishConnection(false);
        return;
    }
    m_connection = Connection::Connecting;
    m_connectStarted = std::chrono::steady_clock::now();
    m_lastStatus = {};
    m_machine = std::make_unique<OrcaBambu::Machine>(m_device, m_sequenceId,
        [this](std::string data, int qos, int flag) {
            return send_message_to_printer(m_device.deviceId, std::move(data), qos, flag);
        });
    if (!setConnectionCallbacks() || connect_printer(m_device, accessCode) != 0) {
        m_connection = Connection::WaitingForAccess;
        clearConnectionCallbacks();
        m_machine.reset();
        publishConnection(false);
    }
}

// GUI/GUI_App.cpp, local connection and message callbacks. Qt queues in place of
// CallAfter. Callbacks kept by the SDK retain the session of their registration.
bool BambuLanSession::setConnectionCallbacks()
{
    const auto generation = ++m_callbackGeneration;
    auto agent = m_plugin.get_agent();
    auto onConnect = m_plugin.get_set_on_local_connect_fn();
    auto onMessage = m_plugin.get_set_on_local_message_fn();
    auto onPrinter = m_plugin.get_set_on_printer_connected_fn();
    if (!onConnect || !onMessage)
        return false;
    if (onPrinter && onPrinter(agent, [this, generation](std::string id) {
        QMetaObject::invokeMethod(this, [this, generation, id = std::move(id)] {
            onPrinterConnected(generation, std::move(id));
        }, Qt::QueuedConnection);
    }) != 0)
        return false;
    return onMessage(agent, [this, generation](std::string id, std::string message) {
        QMetaObject::invokeMethod(this, [this, generation, id = std::move(id), message = std::move(message)]() mutable {
            onLocalMessage(generation, id, std::move(message));
        }, Qt::QueuedConnection);
    }) == 0 && onConnect(agent, [this, generation](int state, std::string id, std::string message) {
        QMetaObject::invokeMethod(this, [this, generation, state, id = std::move(id), message = std::move(message)] {
            onLocalConnect(generation, state, id, message);
        }, Qt::QueuedConnection);
    }) == 0;
}

void BambuLanSession::clearConnectionCallbacks()
{
    ++m_callbackGeneration;
    m_versionRetry.stop();
    m_pendingAccessCode.clear();
    auto agent = m_plugin.get_agent();
    if (auto fn = m_plugin.get_set_on_local_connect_fn()) fn(agent, {});
    if (auto fn = m_plugin.get_set_on_local_message_fn()) fn(agent, {});
    if (auto fn = m_plugin.get_set_on_printer_connected_fn()) fn(agent, {});
}

void BambuLanSession::onLocalConnect(uint64_t generation, int state, const std::string& devId, const std::string& message)
{
    if (m_stopping || m_callbackGeneration != generation || m_device.deviceId != devId)
        return;
    if (m_connection == Connection::Retiring || m_selectedSession.load() != m_device.sessionId) {
        closeConnection();
        return;
    }
    if (!m_machine)
        return;
    if (state == Slic3r::ConnectStatusOk) {
        if (m_connection != Connection::Connecting)
            return;
        m_connection = Connection::Connected;
        if (!m_pendingAccessCode.empty()) {
            set_access_code(std::move(m_pendingAccessCode));
            m_pendingAccessCode.clear();
        }
        m_machine->command_request_push_all(true);
        m_machine->command_get_version();
        if (!m_plugin.get_set_on_printer_connected_fn())
            m_machine->command_get_access_code();
        if (m_plugin.get_install_device_cert())
            m_certificateRefresh.start();
        publishConnection(true);
    } else {
        const bool incorrectPassword = state == Slic3r::ConnectStatusFailed && message == "5";
        const bool retryAccess = m_connection == Connection::Connecting && incorrectPassword;
        if (incorrectPassword)
            set_access_code({});
        m_certificateRefresh.stop();
        clearConnectionCallbacks();
        disconnect_printer();
        m_machine.reset();
        m_connection = Connection::WaitingForAccess;
        publishConnection(false, retryAccess);
        if (!retryAccess)
            m_device = {};
    }
}

void BambuLanSession::onPrinterConnected(uint64_t generation, std::string devId)
{
    if (m_stopping || !m_machine || m_callbackGeneration != generation ||
        m_selectedSession.load() != m_device.sessionId ||
        (m_connection != Connection::Connecting && m_connection != Connection::Connected))
        return;
    const bool tunnel = devId.rfind("tunnel/", 0) == 0;
    if (tunnel || m_device.deviceId != devId)
        return;
    m_machine->command_request_push_all(true);
    m_machine->command_get_version();
    m_machine->command_get_access_code();
    installDeviceCert();
}

void BambuLanSession::installDeviceCert()
{
    if (auto fn = m_plugin.get_install_device_cert())
        fn(m_plugin.get_agent(), m_device.deviceId, true);
}

void BambuLanSession::onLocalMessage(uint64_t generation, const std::string& devId, std::string message)
{
    if (m_stopping || !m_machine || m_callbackGeneration != generation ||
        m_selectedSession.load() != m_device.sessionId)
        return;
    // GUI_App::process_network_msg handles SDK control notifications before printer JSON.
    if (devId.empty() && message == "wait_info") {
        installDeviceCert();
        return;
    }
    if (m_device.deviceId != devId ||
        (m_connection != Connection::Connecting && m_connection != Connection::Connected))
        return;
    std::string accessCode;
    bool retryVersion = false;
    const auto result = m_machine->parse_json(std::move(message), m_connection == Connection::Connected,
                                              accessCode, retryVersion);
    if (!accessCode.empty()) {
        if (m_connection == Connection::Connected)
            set_access_code(std::move(accessCode));
        else
            m_pendingAccessCode = std::move(accessCode);
    }
    if (retryVersion && !m_versionRetry.isActive())
        m_versionRetry.start();
    switch (result) {
    case OrcaBambu::Machine::Message::Ignored:
        return;
    case OrcaBambu::Machine::Message::RequestFull:
        m_machine->command_request_push_all(false);
        return;
    case OrcaBambu::Machine::Message::Disconnected:
        publishConnection(false);
        closeConnection();
        return;
    case OrcaBambu::Machine::Message::Status:
        break;
    }
    m_lastStatus = std::chrono::steady_clock::now();
    PrinterCore::Event event;
    event.type = PrinterCore::EventType::StatusChanged;
    event.sessionId = m_device.sessionId;
    event.deviceId = devId;
    event.status = m_machine->status();
    event.status.lightCloseRecheck = m_machine->light_close_recheck();
    m_sink(event);
}

void BambuLanSession::publishConnection(bool success, bool accessRequired)
{
    PrinterCore::Event event;
    event.type = PrinterCore::EventType::ConnectionChanged;
    event.deviceId = m_device.deviceId;
    event.sessionId = m_device.sessionId;
    event.success = success;
    event.accessRequired = accessRequired;
    m_sink(event);
}

void BambuLanSession::releaseDevice()
{
    if (!m_device.sessionId || m_connection == Connection::Retiring)
        return;
    // DevManager::set_selected_machine guards an in-flight 02.08 SDK connect
    // against teardown. Use its 60-second ceiling if the SDK drops the callback.
    if (m_connection == Connection::Connecting && !m_stopping) {
        m_connection = Connection::Retiring;
        const auto session = m_device.sessionId;
        const auto remaining = m_connectStarted + 60s - std::chrono::steady_clock::now();
        const auto timeout = std::max(0ms, std::chrono::duration_cast<std::chrono::milliseconds>(remaining));
        QTimer::singleShot(timeout, this, [this, session] {
            if (!m_stopping && m_device.sessionId == session && m_connection == Connection::Retiring)
                closeConnection();
        });
        return;
    }
    closeConnection();
}

void BambuLanSession::closeConnection()
{
    m_certificateRefresh.stop();
    if (m_machine) {
        clearConnectionCallbacks();
        disconnect_printer();
    }
    m_machine.reset();
    m_device = {};
    m_connection = Connection::WaitingForAccess;
    m_lastStatus = {};
}

void BambuLanSession::controlDevice(uint64_t session, const PrinterCore::DeviceCommand& command)
{
    if (m_device.sessionId != session || m_selectedSession.load() != session)
        return;
    PrinterCore::Event event;
    event.type = PrinterCore::EventType::DeviceCommandFinished;
    event.deviceId = m_device.deviceId;
    event.sessionId = m_device.sessionId;
    event.requestId = command.requestId;
    event.command = command.action;
    if (!m_stopping && m_connection == Connection::Connected && m_machine &&
        m_lastStatus != std::chrono::steady_clock::time_point{} &&
        std::chrono::steady_clock::now() - m_lastStatus < 12s &&
        command.action == "light" && m_machine->status().controls.light &&
        (command.value == 0 || command.value == 1) &&
        (command.value == 1 || !m_machine->light_close_recheck() || command.confirmed)) {
        event.success = m_machine->CtrlSetChamberLight(command.value == 1, event.outcomeUnknown) == 0;
    }
    if (!event.success)
        event.error = tr("The Bambu Lab light command could not be completed.").toStdString();
    m_sink(event);
}

void BambuLanSession::stop()
{
    m_stopping = true;
    if (auto fn = m_plugin.get_set_on_ssdp_msg_fn())
        fn(m_plugin.get_agent(), {});
    if (m_discovering)
        start_discovery(false, false);
    m_discovering = false;
    closeConnection();
    m_discovered.clear();
}

} // namespace GPlatform::Printer
