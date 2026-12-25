#pragma once
#include "Printer/IPrinterAgent.hpp"
#include <memory>

namespace GeoPlatform::Printer {
struct MoonrakerConfig {
    std::string endpoint;
    std::string apiKey;
    int requestTimeoutMs{15000};
    int pollIntervalMs{2000};
    int uploadTimeoutMs{600000}; // Independent total deadline for large G-code transfers.
};

// Construct, call, and destroy on one owner thread with a running Qt event loop.
// Events are delivered on that thread. Configuration is memory-only. No discovery
// broadcasts, mutation retries, or persistent credentials. Status recovery reconnects read-only.
// Qt remains a private implementation dependency, not part of this contract.
class MoonrakerPrinterAgent final : public PrinterCore::IPrinterAgent {
public:
    explicit MoonrakerPrinterAgent(MoonrakerConfig config);
    ~MoonrakerPrinterAgent() override;
    static bool validConfig(const MoonrakerConfig& config);
    void setEventSink(EventSink sink) override;
    void initialize() override;
    void shutdown() override;
    void scan() override;
    void refreshDevices() override;
    void login(const std::string&, const std::string&) override;
    void logout() override;
    void selectDevice(const PrinterCore::Device&) override;
    void provideDeviceAccess(const std::string&) override;
    void releaseDevice() override;
    std::vector<std::string> supportedPrintFormats() const override;
    PrinterCore::Capabilities capabilities() const override;
    void submitJob(const PrinterCore::PrintJob&) override;
    bool cancelSubmission(uint64_t requestId) override;
    void acknowledgeDeviceControlOutcome() override;
    bool refreshStatus() override;
    void controlJob(const std::string&, uint64_t) override;
    void setCameraStreamEnabled(bool) override;
    void controlDevice(const PrinterCore::DeviceCommand& command) override;
private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace GeoPlatform::Printer
