#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace GPlatform::PrinterCore {

enum class DeviceRoute {
    Unknown,
    LocalNetwork,
    Cloud,
};

struct Device {
    std::string deviceId;
    std::string name;
    std::string model;
    std::string state;
    std::string ip;
    bool online{true};
    DeviceRoute route{DeviceRoute::Unknown};
    uint64_t sessionId{0}; // Assigned by the facade on each connection attempt.
};

// Per-device support is populated from device telemetry, not vendor-wide guesses.
struct DeviceControls {
    bool nozzle{false}, bed{false}, motion{false}, homing{false};
    bool extrusion{false}, light{false}, fan{false}, fanPercentage{false};
    double maxNozzleTemperature{280}, maxBedTemperature{110}, minExtrudeTemperature{170};
};

struct DeviceCommand {
    uint64_t requestId{0};
    std::string action; // nozzle, bed, heatersOff, move, home, extrude, light, fan
    std::string axis;
    std::string heater; // Identity shown in the UI when the command was requested.
    double value{0};
    bool confirmed{false};
};

struct Status {
    std::string deviceId;
    std::string name;
    std::string ip;
    std::string state;
    std::string jobId;
    std::string fileName;
    std::string errorCode;
    std::string cameraStreamUrl;
    double progress{0.0};
    double nozzleTemperature{0.0};
    double targetNozzleTemperature{0.0};
    double bedTemperature{0.0};
    double targetBedTemperature{0.0};
    double estimatedTimeSeconds{0.0};
    double printDurationSeconds{0.0};
    int currentLayer{0};
    int totalLayers{0};
    bool cameraAvailable{false};
    DeviceControls controls;
    std::string nozzleName;
    std::string firmware;
    double position[3]{0, 0, 0};
    bool positionAvailable{false};
    bool lightOn{false};
    bool lightCloseRecheck{false};
    double fanSpeed{0};
};

struct PrintJob {
    uint64_t requestId{0};
    std::string formatId;
    std::string filePath;
    std::string destinationName;
    bool printNow{false};
    bool levelingBeforePrint{false};
    bool flowCalibration{false};
    bool firstLayerInspection{false};
    bool timeLapseVideo{false};
    bool useMaterialStation{false};
    std::shared_ptr<const void> sourceLease;
};

struct Capabilities {
    bool discovery{false};
    bool account{false};
    bool upload{false};
    bool start{false};
    bool pauseResume{false};
    bool cancel{false};
    bool camera{false};
    bool vendorOptions{false};
    bool requiresJobId{false};
    bool cancelSubmission{false};
    bool automaticStatusRecovery{false};
    bool webAuthorization{false};
};

enum class EventType {
    CapabilitiesChanged,
    Availability,
    ScanStarted,
    ScanFinished,
    CloudDevicesChanged,
    LoginFinished,
    AccountExpired,
    LogoutFinished,
    ConnectionChanged,
    StatusChanged,
    TransferProgress,
    JobCommandFinished,
    CameraStreamCommandFinished,
    DeviceCommandFinished,
};

struct Event {
    std::string deviceId;
    uint64_t sessionId{0};
    uint64_t requestId{0};
    bool outcomeUnknown{false};
    EventType type{EventType::Availability};
    bool success{false};
    bool available{false};
    std::string version;
    std::string accountName; // Masked display label.
    std::string accountId; // Vendor-issued stable identity, kept in memory.
    std::string accountRegion; // Region of the configured vendor service, when exposed.
    bool refreshing{false};
    std::string error;
    std::string command;
    bool accessRequired{false};
    std::vector<Device> devices;
    Status status;
    double progress{0.0};
    bool cancelled{false}; // The local submission was stopped before dispatching print/start.
};

} // namespace GPlatform::PrinterCore
