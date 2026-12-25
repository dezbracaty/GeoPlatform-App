#include <NotificationManager.h>
#include <SlicingHandler.hpp>
#include <GCodeImportHandler.hpp>
#include <SlicingBackend.hpp>
#include <SlicingPreviewBridge.hpp>
#include <SliceSettingsBridge.hpp>
#include <ToolpathResultPublication.hpp>
#include <ApplicationHelper.h>
#include <GettextBridge.h>
#include <ActionManager.hpp>
#include <ActionHandlerRegistry.hpp>
#include <DocumentManager.hpp>
#include <TransactionManager.hpp>
#include <PrintBedDB.hpp>
#include "TestModelGraphFixture.hpp"
#include <QGuiApplication>
#include <QTemporaryDir>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>
#include <QFile>
#include <thread>
#include <iostream>
#include <stdexcept>

using namespace GeoPlatform;
namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void write(const QString& path) {
    QFile file(path); require(file.open(QIODevice::WriteOnly), "create output fixture");
    file.write("G90\nM83\nG1 Z0.2 F3000\n;TYPE:Sparse infill\nG1 X10 E1 F600\nG1 X20 E1\n");
}
template<class Predicate> void until(Predicate ready, const char* message) {
    for (int i = 0; i < 500 && !ready(); ++i) QTest::qWait(10);
    require(ready(), message);
}
class NotificationBackend final : public GeoPlatform::Notifications::IDesktopNotificationBackend {
public:
    QList<GeoPlatform::Notifications::Notification> sent;
    void start() override {}
    void stop() override {}
    bool isAvailable() const override { return true; }
    bool send(const GeoPlatform::Notifications::Notification& request) override {
        sent.append(request);
        return true;
    }
};
struct HandlerFixture {
    QTemporaryDir dir;
    std::shared_ptr<PrintBedDB> bed = trans::TransDB::create<PrintBedDB>();
    SlicingPreviewBridge* bridge = SlicingPreviewBridge::instance();
    TestModelGraphFixture source = createTestModelGraph();
    HandlerFixture() { source.instance->setParentPrintBedDBId(bed->getDBInstanceID()); }

    std::shared_ptr<SliceOutputRecord> record(const QString& name) const {
        const auto path = dir.filePath(name + ".gcode"); write(path);
        auto output = std::make_shared<SliceOutputRecord>();
        output->setArtifacts(path, true, {}, false, bridge->currentOutput());
        output->name = name;
        output->sourceScope = ToolpathPreviewSourceScope::Plate;
        output->printBedId = bed->getDBInstanceID();
        output->sourceModelIds = {source.instance->getDBInstanceID()};
        return output;
    }
};
}

// Inject a completed SDK result at the App worker boundary, then exercise the
// production completion, revision, environment and shutdown paths unchanged.
struct ToolpathHandlerTestAccess {
    static void beginRejectedSlice(SlicingHandler& handler) {
        QString error;
        handler.startSliceTaskForModel({}, &error);
    }
    static void fail(SlicingHandler& handler) {
        handler.m_success = false;
        handler.m_errorMessage = QStringLiteral("Injected slicing failure");
    }
    static void cancel(SlicingHandler& handler) { handler.m_taskWatcher->cancel(); }
    static void obsoleteLocalProcessSnapshot(SlicingHandler& handler) { ++handler.m_localProcessRevision; }
    static bool reslice(SlicingHandler& handler, QStringList& targets) {
        QString error; return handler.resolveResliceTargets(targets, &error);
    }
    static void start(SlicingHandler& handler, std::shared_ptr<SliceOutputRecord> output,
                      PreparedToolpathPreview prepared, std::uint64_t revision, bool waitForShutdown = false,
                      std::atomic_bool* started = nullptr, std::atomic_bool* exited = nullptr,
                      ActionContext::EventReporter reporter = {}) {
        handler.m_state = SlicingHandler::State::Processing;
        handler.m_mode = SlicingHandler::Mode::Slice;
        handler.m_slicePending = true;
        handler.m_sliceContext = std::make_shared<ActionContext>(std::move(reporter));
        handler.m_publicationEpoch = SlicingPreviewBridge::instance()->beginOutputTask();
        handler.m_pendingOutput = std::move(output);
        handler.m_gcodePath = handler.m_pendingOutput->gcode.path;
        handler.m_preparedPreview = std::move(prepared);
        handler.m_success = true;
        handler.m_localProcessRevision = SliceSettingsBridge::instance()->localProcessRevision();
        handler.m_taskStartTime = std::chrono::steady_clock::now();
        auto session = std::make_shared<SliceSession>(); session->profileRevision = revision;
        handler.m_sliceSession = session;
        const auto epoch = handler.m_publicationEpoch;
        QObject::connect(handler.m_taskWatcher.get(), &QFutureWatcher<void>::finished,
                         &handler, &SlicingHandler::onTaskCompleted, Qt::UniqueConnection);
        handler.m_taskWatcher->setFuture(QtConcurrent::run([=] {
            if (started) started->store(true);
            if (waitForShutdown) while (SlicingPreviewBridge::instance()->acceptsPublication(epoch))
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (exited) exited->store(true);
        }));
    }
};

class ShutdownSlice final : public SlicingHandler {
public:
    std::shared_ptr<SliceOutputRecord> output;
    std::atomic_bool* started = nullptr;
    std::atomic_bool* exited = nullptr;
    ActionState onEnter(std::shared_ptr<ActionContext> context) override {
        StandardActionHandler::activate(context);
        ToolpathHandlerTestAccess::start(*this, std::move(output), {}, 1, true, started, exited);
        reportInvocationState(context, "running");
        return ActionState::Pending;
    }
};

void checkToolpathHandlerCompletion() {
    gettext_bridge::install();
    require(gettext_bridge::loadCatalogFromResource(QStringLiteral(":/i18n/zh_CN/geoplatform.mo")),
        "load the Chinese catalog used by the notification checks");
    HandlerFixture fixture;
    auto backend = std::make_unique<NotificationBackend>();
    auto* notifications = backend.get();
    auto* notifier = NotificationManager::instance();
    notifier->configureDesktopNotifications(std::move(backend), [] { return false; });
    notifier->setDesktopNotificationsEnabled(true);
    const auto& bed = fixture.bed;
    auto* bridge = fixture.bridge;
    auto* settings = SliceSettingsBridge::instance();
    const auto active = SlicingBackend::instance().activeProfileSnapshot();
    require(bool(active), "active SDK configuration");
    const auto record = [&](const QString& name) { return fixture.record(name); };
    // A03/A11: real handler notifications/environment and SDK revision check,
    // including output-only success; configuration changes must remain dirty.
    for (int mismatch : {0, 1}) {
        SlicingHandler handler;
        bool notificationReentered = false;
        QObject::connect(notifier, &NotificationManager::successOccurred, &handler,
            [&](const QString&, const QString&) {
                // Synchronous observers can start another invocation. Its session
                // reset must happen after the previous completion's final cleanup.
                notificationReentered = true;
                ToolpathHandlerTestAccess::beginRejectedSlice(handler);
            });
        QSignalSpy completed(&handler, &SlicingHandler::sliceCompleted);
        QStringList events;
        auto output = record(QString("completed-%1").arg(mismatch));
        const auto path = output->gcode.path;
        PreparedToolpathPreview unavailable; unavailable.error = "Injected incompatible schema";
        settings->markNeedsReslice();
        ToolpathHandlerTestAccess::start(handler, std::move(output), unavailable, active->revision + mismatch, false, nullptr, nullptr,
            [&](const QString& event) { events.append(event); });
        until([&] { return completed.count() == 1; }, "slice completion was not delivered");
        require(completed.at(0).at(1).toBool(), qPrintable(QStringLiteral("output-only slice failed: %1")
            .arg(completed.at(0).at(2).toString())));
        require(bridge->printOutputPath() == path && !bridge->geometryAvailable(), "output-only preview publication changed");
        require(ActionManager::getInstance()->currentEnvironment() == "preview", "output-only result did not enter preview");
        require(settings->hasPendingReslice() == bool(mismatch), "handler used the wrong configuration revision");
        require(events == (mismatch ? QStringList{"completed"} : QStringList{"outputReady", "completed"}),
            "export readiness did not follow the current clean publication");
        until([&] { return notifications->sent.size() == mismatch + 1; }, "slice desktop completion missing");
        require(notifications->sent.last().severity == GeoPlatform::Notifications::Severity::Success
            && notifications->sent.last().title == QStringLiteral("切片完成"), "wrong desktop completion event");
        require(notificationReentered, "notification observer did not run");
    }
    {
        SlicingHandler handler;
        QSignalSpy completed(&handler, &SlicingHandler::sliceCompleted);
        QStringList events;
        ToolpathHandlerTestAccess::start(handler, record("failed-worker"), {}, active->revision, false, nullptr, nullptr,
            [&](const QString& event) { events.append(event); });
        ToolpathHandlerTestAccess::fail(handler);
        until([&] { return completed.count() == 1 && notifications->sent.size() == 3; }, "slice failure notification missing");
        require(!completed.at(0).at(1).toBool()
            && events == QStringList{"failed"}
            && notifications->sent.last().severity == GeoPlatform::Notifications::Severity::Error
            && notifications->sent.last().body == "Injected slicing failure"
            && notifications->sent.last().title == QStringLiteral("切片失败"), "wrong desktop failure event");
    }
    {
        SlicingHandler handler;
        QStringList events;
        ToolpathHandlerTestAccess::start(handler, record("cancelled-worker"), {}, active->revision, false, nullptr, nullptr,
            [&](const QString& event) { events.append(event); });
        ToolpathHandlerTestAccess::cancel(handler);
        until([&] { return handler.currentState() == SlicingHandler::State::Ready; }, "cancelled worker did not finish");
        QCoreApplication::processEvents();
        require(events == QStringList{"cancelled"} && notifications->sent.size() == 3,
            "cancelled task emitted export readiness or desktop failure");
    }
    // Reslice resolves retained source identities even without a preview DB.
    {
        const auto& graph = fixture.source; require(bool(graph), "reslice source model");
        graph.instance->setParentPrintBedDBId(bed->getDBInstanceID()); graph.instance->setPrintable(true);
        SlicingHandler handler; QStringList targets;
        require(bridge->resliceAvailable() && ToolpathHandlerTestAccess::reslice(handler, targets) && targets.size() == 1,
            "output-only plate cannot be resliced");
        auto single = record("reslice-single"); single->sourceScope = ToolpathPreviewSourceScope::SingleModel;
        single->sourceModelIds = {graph.instance->getDBInstanceID()}; single->sourceModelId = graph.instance->getDBInstanceID(); single->displayModelId = int(single->sourceModelId.getValue());
        require(publishToolpathResult(single, {}, bridge->beginOutputTask()).accepted, "install output-only single model"); single.reset();
        require(bridge->resliceAvailable() && ToolpathHandlerTestAccess::reslice(handler, targets) &&
            targets == QStringList{QString::fromStdString(graph.instance->getDBInstanceID().toString())}, "output-only single model lost reslice source");
        graph.instance->setPrintable(false);
        require(!bridge->resliceAvailable() && !ToolpathHandlerTestAccess::reslice(handler, targets), "unprintable source allowed reslice");
    }
    // A05: a queued completion from a superseded worker cannot emit a slice
    // success/failure notification, change the environment or clear dirtiness.
    {
        SlicingHandler handler;
        QSignalSpy completed(&handler, &SlicingHandler::sliceCompleted);
        QStringList events;
        const auto current = bridge->currentOutput();
        auto stale = record("stale-worker"); const auto stalePath = stale->gcode.path;
        ToolpathHandlerTestAccess::start(handler, std::move(stale), {}, active->revision, false, nullptr, nullptr,
            [&](const QString& event) { events.append(event); });
        bridge->beginOutputTask(); settings->markNeedsReslice();
        until([&] { return handler.currentState() == SlicingHandler::State::Ready; }, "stale worker did not finish");
        require(completed.isEmpty() && events == QStringList{"cancelled"} && bridge->currentOutput() == current &&
            settings->hasPendingReslice() && !QFile::exists(stalePath), "stale completion changed current state");
        QCoreApplication::processEvents();
        require(notifications->sent.size() == 3, "stale task emitted desktop notification");
    }
    // Actual deferred import: pin the current generated input before delay;
    // publication reuses its lease and import does not clear settings state.
    auto startImport = [&](GCodeImportHandler& importer, const QString& path) {
        QObject::connect(&importer, &IActionHandlerBase::requestBackgroundExecution, &importer, [&importer] { importer.onSuspend(); });
        QObject::connect(&importer, &IActionHandlerBase::requestResume, &importer, [&importer] { importer.onResume(); });
        auto context = std::make_shared<ActionContext>(); context->setActionCode("load_gcode_file");
        context->setParams({{"filePath", path}, {"confirm", true}}); importer.onEnter(context);
    };
    {
        auto owned = record("import-owned"); const auto path = owned->gcode.path;
        require(publishToolpathResult(owned, {}, bridge->beginOutputTask()).accepted, "install import input"); owned.reset();
        GCodeImportHandler importer; QSignalSpy completed(&importer, &GCodeImportHandler::importCompleted);
        settings->markNeedsReslice(); startImport(importer, path);
        until([&] { return completed.count() == 1; }, "import did not complete");
        require(completed.at(0).at(1).toBool() && bridge->geometryAvailable() && QFile::exists(path) &&
            settings->hasPendingReslice() && !bridge->resliceAvailable(), "actual import lost input lease or changed configuration state");
        require(bridge->currentModelId() >= 0 &&
            bridge->currentModelId() == int(bridge->currentToolpathPreview()->getDBInstanceID().getValue()) &&
            completed.at(0).at(0).toString() == QString::number(bridge->currentModelId()), "import lost its display identity");
        importer.onExit();
    }
    {
        GCodeImportHandler importer; QSignalSpy completed(&importer, &GCodeImportHandler::importCompleted);
        const auto before = bridge->currentOutput(); const auto path = before->gcode.path;
        startImport(importer, path); bridge->beginOutputTask();
        until([&] { return completed.count() == 1; }, "superseded deferred import hung");
        require(!completed.at(0).at(1).toBool() && bridge->currentOutput() == before && QFile::exists(path), "superseded import replaced its input");
        importer.onExit();
    }
    {
        GCodeImportHandler importer; QSignalSpy completed(&importer, &GCodeImportHandler::importCompleted);
        QObject::connect(&importer, &IActionHandlerBase::requestBackgroundExecution, &importer, [&] { importer.onSuspend(); });
        QObject::connect(&importer, &IActionHandlerBase::requestResume, &importer, [&] {
            // A newer action starts after acceptance but before completion delivery.
            bridge->beginOutputTask(); importer.onResume();
        });
        auto context = std::make_shared<ActionContext>(); context->setActionCode("load_gcode_file");
        context->setParams({{"filePath", bridge->printOutputPath()}, {"confirm", true}}); importer.onEnter(context);
        until([&] { return completed.count() == 1; }, "superseded accepted import hung");
        require(!completed.at(0).at(1).toBool(), "accepted import emitted a late success after supersession");
        importer.onExit();
    }
    {
        SlicingHandler handler;
        QSignalSpy completed(&handler, &SlicingHandler::sliceCompleted);
        const auto before = bridge->currentOutput();
        const auto sentBefore = notifications->sent.size();
        ToolpathHandlerTestAccess::start(handler, record("stale-local-settings"), {}, active->revision);
        ToolpathHandlerTestAccess::obsoleteLocalProcessSnapshot(handler);
        until([&] { return completed.count() == 1 && notifications->sent.size() == sentBefore + 1; },
            "stale local settings completion missing");
        require(!completed.at(0).at(1).toBool() && bridge->currentOutput() == before
            && completed.at(0).at(2).toString() == SlicingHandler::tr("Model or modifier settings changed during slicing. Slice again.")
            && notifications->sent.last().severity == GeoPlatform::Notifications::Severity::Error,
            "stale local settings were accepted or replaced the current output");
    }
    bridge->clearAllDBReferences();
    auto* document = DocumentManager::instance();
    document->unregisterDBInstance(bed->getDBInstanceID());
    document->flushPendingChanges();
    TransactionManager::instance().clear();
    notifier->configureDesktopNotifications(nullptr, {});
    std::cout << "Handler completion and import checks passed\n";
}

void checkToolpathHandlerShutdown(QGuiApplication& app, bool importAtExit, bool helperExit) {
    HandlerFixture fixture;
    auto& dir = fixture.dir;
    auto* bridge = fixture.bridge;
    const auto record = [&](const QString& name) { return fixture.record(name); };
    // A14: cleanupBeforeShutdown must own and destroy the active handler.
    const auto external = dir.filePath("external.gcode"); write(external);
    auto current = record("shutdown-current"); const auto currentPath = current->gcode.path;
    require(publishToolpathResult(current, {}, bridge->beginOutputTask()).accepted, "install shutdown current output"); current.reset();
    bool lateCompletion = false, sawImportWorker = false;
    std::atomic_bool workerStarted{false}, workerExited{false};
    const auto pendingPath = dir.filePath("shutdown-pending.gcode");
    std::weak_ptr<IActionHandlerBase> closingHandler;
    auto finish = [&] {
        if (helperExit) ApplicationHelper::getInstance()->exit(0);
        else app.quit();
    };
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &app, [] { ApplicationHelper::getInstance()->prepareForExit(); }, Qt::DirectConnection);
    if (importAtExit) {
        require(ActionHandlerRegistry::instance().registerFactory("test.import.shutdown", [&] {
            auto handler = std::make_shared<GCodeImportHandler>(); closingHandler = handler;
            QObject::connect(handler.get(), &GCodeImportHandler::importProgress, &app, [&](int progress, const QString&) {
                if (progress == 10) { sawImportWorker = true; QTimer::singleShot(0, &app, finish); }
            });
            QObject::connect(handler.get(), &GCodeImportHandler::importCompleted, &app, [&](auto, bool, auto) { lateCompletion = true; });
            return handler;
        }), "register shutdown import");
        QTimer::singleShot(0, &app, [&] { ActionManager::getInstance()->triggerAction("test.import.shutdown", {{"filePath", currentPath}, {"confirm", true}}); });
    } else {
        require(ActionHandlerRegistry::instance().registerFactory("test.slice.shutdown", [&] {
            auto handler = std::make_shared<ShutdownSlice>(); closingHandler = handler;
            handler->output = record("shutdown-pending"); handler->started = &workerStarted; handler->exited = &workerExited;
            QObject::connect(handler.get(), &SlicingHandler::sliceCompleted, &app, [&](auto, bool, auto) { lateCompletion = true; });
            return handler;
        }), "register shutdown slice");
        QTimer::singleShot(0, &app, [&] {
            ActionManager::getInstance()->triggerAction("test.slice.shutdown");
            until([&] { return workerStarted.load(); }, "slice worker did not start"); finish();
        });
    }
    QTimer::singleShot(10000, &app, &QCoreApplication::quit);
    app.exec();
    ApplicationHelper::getInstance()->prepareForExit();
    require(closingHandler.expired() && !lateCompletion && !bridge->currentOutput(), "shutdown retained handler or accepted late completion");
    require(importAtExit ? sawImportWorker : workerExited.load(), "shutdown did not wait for active worker");
    require(!QFile::exists(currentPath) && !QFile::exists(pendingPath) && QFile::exists(external), "shutdown output ownership");
    std::cout << "Active worker shutdown checks passed\n";
}
