// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "BBLNetworkPlugin.hpp"
#include "OrcaBambuDevice.hpp"
#include "Printer/IPrinterAgent.hpp"

#include <QObject>
#include <QTimer>
#include <atomic>
#include <memory>

namespace GPlatform::Printer {

// Runs on BambuPrinterAgent's existing SDK worker. Native callbacks enqueue work
// here using the session captured at their registration.
class BambuLanSession final : public QObject {
public:
    BambuLanSession(Slic3r::BBLNetworkPlugin& plugin, const std::atomic<uint64_t>& selectedSession,
                    PrinterCore::IPrinterAgent::EventSink sink);

    bool canDiscover() const;
    void scan();
    void selectDevice(const PrinterCore::Device& device);
    void provideDeviceAccess(uint64_t session, const std::string& accessCode);
    void releaseDevice();
    void controlDevice(uint64_t session, const PrinterCore::DeviceCommand& command);
    void stop();

private:
    enum class Connection { WaitingForAccess, Connecting, Connected, Retiring };

    bool start_discovery(bool start, bool sending);
    int connect_printer(const PrinterCore::Device& device, const std::string& password);
    int disconnect_printer();
    int send_message_to_printer(std::string dev_id, std::string json_str, int qos, int flag);
    bool setConnectionCallbacks();
    void clearConnectionCallbacks();
    void onLocalConnect(uint64_t generation, int state, const std::string& devId, const std::string& message);
    void onPrinterConnected(uint64_t generation, std::string devId);
    void onLocalMessage(uint64_t generation, const std::string& devId, std::string message);
    OrcaBambu::Discovery* selectedDiscovery();
    void set_access_code(std::string accessCode);
    void installDeviceCert();
    void publishScan(bool success);
    void publishConnection(bool success, bool accessRequired = false);
    void closeConnection();

    Slic3r::BBLNetworkPlugin& m_plugin;
    const std::atomic<uint64_t>& m_selectedSession;
    const PrinterCore::IPrinterAgent::EventSink m_sink;
    const bool m_canDiscover;
    QTimer m_certificateRefresh{this};
    QTimer m_versionRetry{this};
    std::map<std::string, OrcaBambu::Discovery> m_discovered;
    PrinterCore::Device m_device;
    std::unique_ptr<OrcaBambu::Machine> m_machine;
    std::string m_pendingAccessCode;
    std::chrono::steady_clock::time_point m_lastStatus;
    std::chrono::steady_clock::time_point m_connectStarted;
    Connection m_connection{Connection::WaitingForAccess};
    uint64_t m_callbackGeneration{0};
    int m_sequenceId{20000}; // MachineObject::START_SEQ_ID
    bool m_discovering{false};
    bool m_stopping{false};
};

} // namespace GPlatform::Printer
