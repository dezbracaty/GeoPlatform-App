// Standalone focused test. Includes the real implementation so no SDK library,
// printer, generated Qt moc files, or complete application build is required.
#include "Printer/IPrinterAgent.hpp"
#include <memory>
#define private public
#include "FlashforgePrinterAgent.hpp"
#undef private
#include "FlashforgePrinterAgent.cpp"

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <thread>

// Logging is not initialized in this standalone executable.
bool Log::g_initialized = false;

namespace {
using namespace GeoPlatform::Printer;
using namespace GeoPlatform::PrinterCore;
std::mutex gateMutex;
std::condition_variable gate;
int calls = 0;
int released = 0;
std::atomic_int controlCalls{0};
std::vector<std::pair<fnet_progress_callback_t, void*>> callbacks;

void require(bool value, const char* message) {
    if (!value) {
        std::cerr << "FAIL: " << message << '\n';
        std::abort();
    }
}

int fakeSend(const char*, unsigned short, const char*, const char*,
             const fnet_send_gcode_data_t* data, int) {
    std::unique_lock<std::mutex> lock(gateMutex);
    const int thisCall = ++calls;
    callbacks.emplace_back(data->callback, data->callbackData);
    gate.notify_all();
    gate.wait(lock, [thisCall] { return released >= thisCall; });
    return FNET_ERROR;
}

int fakeControl(const char*, unsigned short, const char*, const char*,
                const fnet_job_ctrl_t*, int) {
    ++controlCalls;
    return FNET_ERROR;
}

void awaitCalls(int count) {
    std::unique_lock<std::mutex> lock(gateMutex);
    require(gate.wait_for(lock, std::chrono::seconds(3), [count] { return calls >= count; }),
            "worker entered fake SDK");
}

void releaseCalls(int count) {
    std::lock_guard<std::mutex> lock(gateMutex);
    released = count;
    gate.notify_all();
}

template<class Predicate>
void pumpUntil(Predicate predicate) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!predicate() && std::chrono::steady_clock::now() < deadline) {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        std::this_thread::yield();
    }
    require(predicate(), "owner/worker event delivery completed");
}
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    using Agent = GeoPlatform::Printer::FlashforgePrinterAgent;
    auto agent = std::make_unique<Agent>();
    auto* impl = agent->m_impl.get();
    std::weak_ptr<Agent::Impl> lifetime = agent->m_impl;
    auto registrySize = [] {
        auto& registry = Agent::Impl::SdkState::uploads();
        std::lock_guard<std::mutex> lock(registry.mutex);
        return registry.callbacks.size();
    };
    const auto registryBaseline = registrySize();
    std::atomic_bool threadDestroyed{false};
    QObject::connect(impl->workerThread, &QObject::destroyed,
                     [&] { threadDestroyed = true; });
    impl->sdkState->initialized = true;
    impl->sdkState->api.sendLanGcode = &fakeSend;
    impl->connected = true;
    impl->device.deviceId = "printer-A";
    impl->device.sessionId = 42;
    impl->sessionGeneration = 7;
    std::vector<Event> events;
    agent->setEventSink([&](const Event& event) { events.push_back(event); });
    require(agent->supportedPrintFormats() == std::vector<std::string>{"gcode-3mf"},
            "only supported format advertised");

    impl->connected = false;
    FlashforgeStatusResult status;
    status.success = true;
    status.value.jobId = "active-job";
    impl->handleStatusResult(status, true, 7, impl->device);
    require(events.size() == 2 && events[0].type == EventType::ConnectionChanged
                && events[1].type == EventType::StatusChanged
                && events[0].sessionId == 42 && events[1].sessionId == 42
                && events[0].deviceId == "printer-A" && events[1].deviceId == "printer-A",
            "connection and status events carry selected session identity");
    events.clear();
    agent->setCameraStreamEnabled(false);
    pumpUntil([&] { return events.size() == 1; });
    require(events.back().type == EventType::CameraStreamCommandFinished
                && events.back().sessionId == 42 && events.back().deviceId == "printer-A",
            "camera completion carries selected identity");
    events.clear();
    impl->sdkState->api.controlLanJob = &fakeControl;
    agent->controlJob("pause", 99);
    pumpUntil([&] { return events.size() == 1; });
    require(events.back().requestId == 99 && events.back().command == "pause"
                && events.back().sessionId == 42 && events.back().deviceId == "printer-A",
            "control completion retains originating request identity");
    events.clear();

    PrintJob job;
    job.requestId = 100;
    job.formatId = "unsupported";
    agent->submitJob(job);
    require(events.size() == 1 && events.back().requestId == 100
                && !events.back().outcomeUnknown && !events.back().success,
            "unsupported format fails definitively with request identity");
    QTemporaryFile file;
    require(file.open(), "temporary package exists");
    job.filePath = file.fileName().toStdString();
    job.formatId = "gcode-3mf";
    events.clear();
    agent->submitJob(job);
    awaitCalls(1);
    auto oldCallback = callbacks.front();
    require(registrySize() == registryBaseline + 1, "only active SDK call owns registry entry");
    oldCallback.first(1, 2, oldCallback.second);
    pumpUntil([&] { return events.size() == 1; });
    require(events.back().type == EventType::TransferProgress
                && events.back().requestId == 100 && events.back().deviceId == "printer-A"
                && events.back().sessionId == 42 && events.back().progress == 0.5,
            "progress retains submitted identity");
    releaseCalls(1);
    pumpUntil([&] { return events.size() == 2; });
    require(events.back().type == EventType::JobCommandFinished
                && events.back().requestId == 100 && events.back().deviceId == "printer-A"
                && events.back().sessionId == 42 && events.back().outcomeUnknown,
            "SDK error completion retains identity and uncertain outcome");

    require(registrySize() == registryBaseline, "SDK return retires callback storage");
    job.requestId = 101;
    agent->submitJob(job);
    awaitCalls(2);
    auto activeCallback = callbacks.back();
    require(activeCallback.second != oldCallback.second, "callback IDs are never reused");
    require(oldCallback.first(3, 4, oldCallback.second) == 1,
            "retired upload callback cannot borrow newer job identity");
    activeCallback.first(3, 4, activeCallback.second);
    pumpUntil([&] { return events.size() == 3; });
    require(events.back().requestId == 101, "active upload retains its own request identity");
    ++impl->sessionGeneration;
    activeCallback.first(1, 1, activeCallback.second);
    QCoreApplication::processEvents();
    require(events.size() == 3, "old generation progress is discarded");

    // Queue another upload and independent work while the second call is blocked.
    job.requestId = 102;
    agent->submitJob(job);
    std::atomic_bool queuedRan{false};
    impl->enqueue([&] { queuedRan = true; });
    oldCallback.first(1, 1, oldCallback.second);
    std::atomic_bool stopCallbacks{false};
    std::atomic_bool callbackStarted{false};
    std::thread callbackThread([&] {
        callbackStarted = true;
        while (!stopCallbacks) {
            activeCallback.first(1, 1, activeCallback.second);
            std::this_thread::yield();
        }
    });
    while (!callbackStarted) std::this_thread::yield();
    const auto start = std::chrono::steady_clock::now();
    agent->shutdown();
    agent->shutdown();
    agent.reset();
    require(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(100),
            "shutdown/destruction does not wait for blocked SDK");
    stopCallbacks = true;
    callbackThread.join();
    require(!lifetime.expired(), "running SDK retains implementation");
    require(activeCallback.first(1, 1, activeCallback.second) == 1,
            "callback aborts after shutdown while worker remains active");
    releaseCalls(2);
    pumpUntil([&] { return lifetime.expired() && threadDestroyed.load(); });
    require(registrySize() == registryBaseline, "shutdown drains all per-upload callback storage");
    require(!queuedRan && calls == 2, "queued work skips SDK and drains before worker cleanup");
    require(events.size() == 3, "no event delivery after shutdown");
    require(oldCallback.first(1, 1, oldCallback.second) == 1
                && activeCallback.first(1, 1, activeCallback.second) == 1,
            "SDK callback remains safe after agent and worker destruction");
    // A changed selection cancels queued physical actions before they reach
    // the SDK, not merely their eventual completion events.
    auto staleAgent = std::make_unique<Agent>();
    auto* staleImpl = staleAgent->m_impl.get();
    std::weak_ptr<Agent::Impl> staleLifetime = staleAgent->m_impl;
    staleImpl->sdkState->initialized = true;
    staleImpl->sdkState->api.sendLanGcode = &fakeSend;
    staleImpl->sdkState->api.controlLanJob = &fakeControl;
    staleImpl->connected = true;
    staleImpl->device.deviceId = "printer-B";
    staleImpl->device.sessionId = 43;
    staleImpl->jobId = QStringLiteral("stale-job");
    job.requestId = 200;
    staleAgent->submitJob(job);
    awaitCalls(3);
    job.requestId = 201;
    staleAgent->submitJob(job);
    staleAgent->controlJob("cancel", 202);
    staleImpl->resetConnectionSession();
    std::atomic_bool drained{false};
    staleImpl->enqueue([&] { drained = true; });
    releaseCalls(3);
    pumpUntil([&] { return drained.load(); });
    require(calls == 3 && controlCalls == 1,
            "stale queued upload and control never reach vendor SDK");
    staleAgent.reset();
    pumpUntil([&] { return staleLifetime.expired(); });
    require(registrySize() == registryBaseline, "stale generation leaves no callback storage");
    std::cout << "Flashforge lifecycle and identity checks passed\n";
}
