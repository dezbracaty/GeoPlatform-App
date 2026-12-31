#include "AppDBRegistration.hpp"
#include <AppDBTypes.hpp>
#include "BaseID.hpp"
#include "SlicingConfigDB.hpp"
#include "ModelCreationUtil.hpp"
#include "ToolpathPreviewTypes.hpp"
#include "Transform.hpp"
#include <Geometry.hpp>
#include <TransDBSerialization.hpp>
#include <transdb.h>
#include <QCoreApplication>
#include <QColor>
#include <QRgba64>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include "DBRelationsRegistration.hpp"
#include <ModelInstanceDB.hpp>
#include <ModelObjectDB.hpp>
#include <DocumentManager.hpp>
#include <ModelFilamentSlotResolver.hpp>
#include <ModelGraphUtil.hpp>
#include <PrintBedPlacementUtil.hpp>
#include <PlatePreviewView.hpp>
#include <exception>
#include <SliceSessionBuilder.hpp>
#include <PrintBedDefinition.hpp>
#include <PrintBedCollisionDetector.hpp>
#include <PrintBedTemplateDB.hpp>
#include <QScopeGuard>
#include <cmath>
#include <vtkCubeSource.h>
#include <vtkTriangleFilter.h>
#include <GlbDB.hpp>
#include <TempDBScope.hpp>
#include <ModelGeometryDB.hpp>
#include <vtkCellArray.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkSmartPointer.h>
#include <array>
#include <atomic>
#include <limits>
#include <thread>
#include "TestModelGraphFixture.hpp"
#include <MaterialDB.hpp>
#include "ApplicationModuleRegistration.hpp"
#include "ActionHandlerRegistry.hpp"
#include "ActionManager.hpp"
#include "CameraDB.hpp"
#include "InteractionRuntime.hpp"
#include "ModelInteractionHandler.hpp"
#include "TestPickViewport.hpp"
#include "PrintBedDB.hpp"
#include "SelectionBridge.hpp"
#include "ViewportCoordinateSystem.hpp"
#include "ViewportInputRouter.hpp"
#include "WindowDB.hpp"
#include <QDir>
#include <QEventLoop>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTimer>
#include <QUuid>
#include <algorithm>
#include <map>
#include <set>
#include <tuple>
#include <string_view>
#include "ModelWidgetRelations.hpp"
#include <SelectionBoxWidgetDB.hpp>
#include "ModelSurfaceColorDB.hpp"
#include <DBCopyService.hpp>
#include <QString>
#include "ManualSupportDB.hpp"
#include "ManualSupportRelations.hpp"
#include "ExternalOpenRequest.hpp"
#include <QUrlQuery>
#include "LocalInstanceEndpoint.hpp"
#include <QElapsedTimer>
#include <QProcess>
#include <QLocalSocket>
#include <QCryptographicHash>
#include <QFileInfo>
#include <QJsonArray>
#include <DownloadManager.h>
#include <QPointer>
#include <QSignalSpy>
#include <QDateTime>
#include <cstring>
#include <ActionContext.hpp>
#include <IActionHandlerBase.hpp>
#include <Foundation/Log.h>
#include "EnvironmentManager.hpp"
#include "EnvironmentSwitchHandler.hpp"
#include "FileImportHandler.hpp"
#include "MenuData.hpp"
#include <QFile>
#include <QTemporaryDir>
#include <QUrl>
#include "LocalModelLibraryService.h"
#include "ModelPartDB.hpp"
#include "NotificationManager.h"
#include "SlicingBackend.hpp"
#include "SettingsHelper.h"
#include "TaskStateNotifier.hpp"
#include <QTest>
#include "PrinterSwitchTestSupport.hpp"
#include "SliceSettingsBridge.hpp"
#include "AppInfo.h"
#include <QQmlComponent>
#include <QQmlEngine>
#include <QScreen>
#include <QSet>
#include <QQuickItem>
#include <QQuickWindow>
#include <QKeyEvent>
#include <QQuickStyle>
#include <QtQml/QQmlExtensionPlugin>
#include <SlicingPreviewBridge.hpp>
#include <ActionRegistration.hpp>
#include <ToolpathResultPublication.hpp>
#include <DebugActorDB.hpp>
#include <FiberMaskDB.hpp>
#include <ManualSupportHandler.hpp>
#include <ModelTranslateWidgetDB.hpp>
#include <vtkSTLReader.h>
#include <SlicingHandler.hpp>
#include <GCodeImportHandler.hpp>
#include <QPromise>
#include <PrintBedRelations.hpp>
#include <ProjectImportHandler.hpp>
#include <ModelFileController.hpp>
#include <ToolpathPreviewRelations.hpp>
#include <miniz.h>
#include <functional>
#include <QProcessEnvironment>
#include <QTcpServer>
#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

Q_IMPORT_QML_PLUGIN(SmoothUIPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_ControlsPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_implPlugin)

// Exercise the production command bar and SmoothUI controls with in-memory services.
#include <QDir>
#include <QFile>
#include <QFont>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTranslator>
#include <QtQml/QQmlExtensionPlugin>
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>


struct ToolpathHandlerTestAccess {
    static void backendFinished(SlicingHandler& handler, QString task,
        std::shared_ptr<GeoPlatform::SliceOutputRecord> output, ActionContext::SPtr context) {
        handler.m_state = SlicingHandler::State::Processing;
        handler.m_slicePending = true;
        handler.m_publicationEpoch = SlicingPreviewBridge::instance()->beginOutputTask();
        handler.m_taskId = TaskStateNotifier::instance()->beginTask(task, task);
        handler.m_pendingOutput = std::move(output);
        handler.m_sliceContext = std::move(context);
        handler.m_success = true;
        QPromise<void> finished;
        finished.start();
        finished.finish();
        handler.m_taskWatcher->setFuture(finished.future());
        handler.onTaskCompleted();
    }
    static bool waiting(const SlicingHandler& handler) { return handler.m_waitingForDocument; }
    static void action(SlicingHandler& handler, const QString& name) {
        auto context = std::make_shared<ActionContext>();
        context->setActionCode(name);
        handler.onEnter(context);
    }
    static void cancel(SlicingHandler& handler) { handler.onExit(); }
    static QString exportSupport(DBInstanceID modelId) {
        SlicingHandler handler;
        handler.m_modelId = modelId.toQString();
        return handler.getOrExportSupportMeshSTL();
    }
};

struct ManualSupportPlateReplayTestAccess {
    static auto selection(const ManualSupportHandler& handler) { return handler.m_orcaScaffold.snapshot_state().bitstream; }
    static bool down(const ManualSupportHandler& handler) { return handler.m_scaffoldPointerDown; }
    static bool verified(const ManualSupportHandler& handler) { return handler.m_verifyCurrentPosePicks; }
    static auto previewCache(const ManualSupportHandler& handler) { return handler.m_reusablePreviewPick.id; }
    static auto strokeCache(const ManualSupportHandler& handler) { return handler.m_reusableStrokePick.id; }
    static auto beforeStroke(const ManualSupportHandler& handler) { return handler.m_selectionStateBeforeStroke.bitstream; }
    static auto computation(const ManualSupportHandler& handler) {
        ManualSupportHandler::SupportRegionComputationResult result;
        result.generation = handler.m_latestSupportRegionRequestGeneration;
        result.committed = true;
        result.source = handler.m_scaffoldSource;
        result.support = handler.m_manualSupportDB;
        result.sourceRevision = handler.m_manualSupportDB->getRevision();
        return result;
    }
    static void deliver(ManualSupportHandler& handler, const ManualSupportHandler::SupportRegionComputationResult& result) {
        handler.finishSupportRegionComputation(result);
    }
    static auto acceptedPoint(const ManualSupportHandler& handler) { return handler.m_currentStroke.back().worldPos; }
    static bool hasPickFeedback(const ManualSupportHandler& handler) {
        const auto geometry = handler.m_debugActorPick ? handler.m_debugActorPick->getGeometry() : nullptr;
        return geometry && geometry->GetNumberOfCells() != 0;
    }
};


namespace {

namespace external {
int parse(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    auto require = [](bool ok, const char* message) { if (!ok) throw std::runtime_error(message); };
    try {
        ExternalOpenRequest request;
        QString error;
        const QString source = "https://example.com/model%20name.stl?signature=a%2Bb&other=1";
        QUrl link("geoplatform://open"); QUrlQuery query;
        query.addQueryItem("file", QString::fromLatin1(QUrl::toPercentEncoding(source)));
        link.setQuery(query);
        require(parseExternalUrl(link, request, error), "valid encoded URL rejected");
        require(request.downloadUrl.toString(QUrl::FullyEncoded) == source, "signature or encoding changed");
        require(!parseExternalUrl(QUrl("geoplatform://open?file=https%3A%2F%2Fexample.com%2Fa.stl&file=x"), request, error), "duplicate accepted");
        require(!parseExternalUrl(QUrl("geoplatform://open?file=http%3A%2F%2Fexample.com%2Fa.stl"), request, error), "HTTP accepted");
        require(!parseExternalUrl(QUrl("geoplatform://open?file=https%3A%2F%2Fexample.com%2Fa.stl&name=..%2Fa.stl"), request, error), "path filename accepted");
        require(!parseExternalUrl(QUrl("geoplatform://open?file=https%3A%2F%2Fexample.com%2Fa.stl&name=a.3mf"), request, error), "conflicting extension accepted");
        require(!parseExternalUrl(QUrl("geoplatform://open?file=https%3A%2F%2Fexample.com%2Fa.obj&name=a.stl"), request, error), "unsupported URL format disguised by name");
        require(parseExternalUrl(QUrl("geoplatform://open?file=https%3A%2F%2Fexample.com%2F123&name=model.3mf"), request, error), "opaque endpoint rejected");
        const QDir workingDirectory(QDir::tempPath());
        const QString journalName = "中文 回放.GPJOURNAL";
        const QString journalPath = workingDirectory.absoluteFilePath(journalName);
        auto parsed = parseStartupInputs({"app", "中文 model.stl", "project.3mf", "--restart"}, workingDirectory.path());
        require(parsed.errors.isEmpty() && parsed.requests.size() == 2 && parsed.restartArguments == QStringList{"--restart"}, "one-shot inputs leaked to restart");
        require(parsed.requests[0].localPath == workingDirectory.absoluteFilePath("中文 model.stl"), "relative path lost sender cwd");
        const auto sized = parseStartupInputs({"app", "project.3mf", "--window-size", "1382x954"},
                                              workingDirectory.path());
        require(sized.errors.isEmpty() && sized.windowSizeError.isEmpty() && !sized.dedicatedJournal &&
            sized.requests.size() == 1 && sized.windowSize == QSize(1382, 954) &&
            sized.restartArguments.isEmpty(),
            "one-shot startup size entered the external file queue or restart arguments");
        const auto sizedReplay = parseStartupInputs({"app", "--window-size=1280x800", "--ghost-port", "9999"},
                                                    workingDirectory.path());
        require(sizedReplay.errors.isEmpty() && sizedReplay.windowSizeError.isEmpty() &&
            sizedReplay.dedicatedJournal && sizedReplay.windowSize == QSize(1280, 800) &&
            sizedReplay.restartArguments == QStringList{"--ghost-port", "9999"},
            "dedicated startup size was not parsed or leaked to restart");
        for (const auto& arguments : QList<QStringList>{
                {"app", "--window-size"}, {"app", "--window-size", "--ghost-port", "9999"},
                {"app", "--window-size", "1440x9.5"}, {"app", "--window-size", "2147483648x800"},
                {"app", "--window-size", "1280x800", "--window-size", "1382x954"}}) {
            require(!parseStartupInputs(arguments, workingDirectory.path()).windowSizeError.isEmpty(),
                "invalid startup size accepted");
        }
        for (const auto& option : QStringList{"--ghost-port", "--journal-replay-id", "--ghost-file"}) {
            const auto missingValue = parseStartupInputs({"app", option}, workingDirectory.path());
            require(missingValue.errors.isEmpty() && missingValue.dedicatedJournal &&
                missingValue.restartArguments == QStringList{option}, "legacy Journal missing-value handling changed");
            const auto optionValue = parseStartupInputs({"app", option, "--window-size"}, workingDirectory.path());
            require(optionValue.errors.isEmpty() && optionValue.windowSizeError.isEmpty() &&
                !optionValue.windowSize.isValid() && optionValue.restartArguments == QStringList{option, "--window-size"},
                "legacy Journal option no longer consumes its next argument");
        }
        const auto sizeFile = parseStartupInputs({"app", "--", "--window-size.3mf"}, workingDirectory.path());
        require(!sizeFile.windowSize.isValid() && sizeFile.requests.size() == 1 &&
            sizeFile.requests[0].inputError.isEmpty(), "option-like filename after -- was lost");
        const auto journal = parseStartupInputs({"app", "--", journalName}, workingDirectory.path());
        require(journal.requests.size() == 1 && journal.requests[0].inputError.isEmpty() &&
            journal.requests[0].localPath == journalPath && journal.restartArguments.isEmpty(),
            "local Journal path was lost or leaked to restart");
        const QString id = "fa9762ec-4bb7-40ba-8b5e-47d60bf26ca5";
        const auto warm = parseStartupInputs({"app", "--journal-desktop-file", journalPath,
            "--journal-desktop-request", id}, workingDirectory.path());
        require(warm.errors.isEmpty() && warm.dedicatedJournal && warm.requests.isEmpty() &&
            warm.desktopJournal.localPath == journal.requests[0].localPath && warm.desktopJournal.id == id &&
            warm.restartArguments.isEmpty(), "dedicated desktop playback became a normal open or a restart input");
        require(!parseStartupInputs({"app", "--journal-desktop-file", journalPath}, workingDirectory.path()).errors.isEmpty(),
            "desktop playback without its request id accepted");
        require(!parseStartupInputs({"app", "--ghost-port", "9999", "--journal-desktop-file", journalPath,
            "--journal-desktop-request", id}, workingDirectory.path()).errors.isEmpty(), "native and RPC playback inputs mixed");
        require(!parseExternalUrl(QUrl("geoplatform://open?file=https%3A%2F%2Fexample.com%2Fa.gpjournal"), request, error),
            "remote Journal accepted");
        require(!parseExternalUrl(QUrl("geoplatform://open?file=https%3A%2F%2Fexample.com%2F123&name=a.gpjournal"), request, error),
            "remote Journal filename accepted");
        const auto mixed = parseStartupInputs({"app", "one.stl", "bad.obj", "two.stl"}, workingDirectory.path());
        require(mixed.errors.isEmpty() && mixed.requests.size() == 3 &&
            !mixed.requests[1].inputError.isEmpty() && mixed.requests[2].inputError.isEmpty(),
            "invalid file swallowed valid batch members");
        const auto empty = parseStartupInputs({"app", "", "two.stl"}, workingDirectory.path());
        require(empty.errors.isEmpty() && empty.requests.size() == 2 && !empty.requests[0].inputError.isEmpty(), "empty input swallowed valid file");
        auto dedicated = parseStartupInputs({"app", "--ghost-port", "bad", "--journal-replay-id", "owned"}, workingDirectory.path());
        require(dedicated.dedicatedJournal && dedicated.errors.isEmpty() && dedicated.restartArguments.contains("bad"), "dedicated port diagnostic lost");
        require(!parseStartupInputs({"app", "--unknown", "model.stl"}, workingDirectory.path()).errors.isEmpty(), "unknown option ignored");
        std::cout << "PASS external inputs, URL encoding, filename policy, dedicated mode and restart filtering\n";
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    return 0;
}
} // namespace external

namespace ipc {
int forward(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName("GeoPlatformTests");
    QCoreApplication::setApplicationName("LocalInstanceEndpointCheck");
    QStandardPaths::setTestModeEnabled(true);
    const auto args = app.arguments();
    if (args.contains("--raw")) {
        auto executable = QFileInfo(app.applicationFilePath()).canonicalFilePath();
#ifdef Q_OS_WIN
        executable = executable.toCaseFolded();
#endif
        const auto key = QString::fromLatin1(QCryptographicHash::hash((executable + '\n' +
            QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).toUtf8(), QCryptographicHash::Sha256).toHex());
        QString address = "geoplatform-" + key;
#ifdef Q_OS_UNIX
        address = QString("/tmp/geoplatform-%1/").arg(getuid()) + key;
#endif
        QLocalSocket socket; socket.connectToServer(address);
        if (!socket.waitForConnected(3000)) return 3;
        const QJsonObject message{{"version", 1}, {"batchId", "dcad2000-ea4a-4531-a452-03012b6bf59a"},
            {"requests", QJsonArray{QJsonObject{{"id", "c1cab000-ea4a-4531-a452-03012b6bf59d"},
                {"file", "/tmp/lost-ack.stl"}}}}};
        const auto data = QJsonDocument(message).toJson(QJsonDocument::Compact);
        QByteArray bytes;
        for (int shift : {24, 16, 8, 0}) bytes.append(char(quint32(data.size()) >> shift));
        socket.write(bytes + data);
        if (!socket.waitForReadyRead(3000)) return 4;
        if (args.contains("--drop-ack")) { socket.abort(); return 0; }
        QByteArray response = socket.readAll();
        while (response.size() < 4 && socket.waitForReadyRead(3000)) response += socket.readAll();
        if (response.size() < 4) return 5;
        quint32 size = 0; for (int i = 0; i < 4; ++i) size = (size << 8) | quint8(response[i]);
        while (response.size() < size + 4 && socket.waitForReadyRead(3000)) response += socket.readAll();
        return QJsonDocument::fromJson(response.mid(4, size)).object().value("accepted").toBool() ? 0 : 6;
    }
    ExternalOpenRequest request{"c1cab000-ea4a-4531-a452-03012b6bf59a", "/tmp/模型 with space.stl", {}, {}};
    if (args.contains("--client") || args.contains("--crash")) {
        if (args.contains("--conflict")) request.localPath = "/tmp/different.stl";
        if (args.contains("--remote")) {
            request = {"c1cab000-ea4a-4531-a452-03012b6bf59b", {},
                QUrl("https://example.com/123"), "literal%2F.stl"};
        }
        if (args.contains("--full")) request.id = "c1cab000-ea4a-4531-a452-03012b6bf59c";
        LocalInstanceEndpoint endpoint;
        QString error;
        const auto result = endpoint.startOrForward({request}, [](const auto&, QString&) { return true; }, error);
        if (args.contains("--crash") && result == LocalInstanceEndpoint::StartResult::Primary) std::_Exit(99);
        return result == LocalInstanceEndpoint::StartResult::Forwarded ? 0 : 2;
    }
    const auto require = [](bool ok, const char* text) { if (!ok) throw std::runtime_error(text); };
    try {
        LocalInstanceEndpoint endpoint;
        QString error;
        int received = 0;
        bool full = false;
        QString remoteName;
        require(endpoint.startOrForward({}, [&](const auto& requests, QString& error) {
            if (full) { error = "full"; return false; }
            for (const auto& r : requests) if (r.remote()) remoteName = r.downloadFileName;
            received += requests.size(); return true;
        }, error) == LocalInstanceEndpoint::StartResult::Primary, "cannot become primary");
        const auto child = [&](const QStringList& arguments) {
            QProcess process;
            QEventLoop loop;
            QObject::connect(&process, &QProcess::finished, &loop, &QEventLoop::quit);
            QTimer::singleShot(7000, &loop, &QEventLoop::quit);
            process.start(app.applicationFilePath(), QStringList{"ipc"} + arguments);
            loop.exec();
            if (process.state() != QProcess::NotRunning) { process.kill(); process.waitForFinished(); return -1; }
            return process.exitCode();
        };
        require(child({"--client"}) == 0 && received == 1, "handoff lost input");
        require(child({"--client"}) == 0 && received == 1, "request ID duplicated across batches");
        require(child({"--client", "--conflict"}) == 2 && received == 1, "conflicting ID accepted");
        endpoint.markFinished(request.id);
        require(child({"--client"}) == 0 && received == 1, "completed receipt forgotten");
        require(child({"--client", "--remote"}) == 0 && received == 2 && remoteName == "literal%2F.stl", "IPC decoded literal filename twice");
        full = true;
        require(child({"--client", "--full"}) == 2 && received == 2, "rejected queue was acknowledged");
        full = false;
        require(child({"--client", "--full"}) == 0 && received == 3, "rejected request was lost in dedup cache");
        require(child({"--raw", "--drop-ack"}) == 0 && received == 4, "lost-ACK fixture not accepted");
        require(child({"--raw"}) == 0 && received == 4, "same batch retried after lost ACK imported twice");
        endpoint.stop();
        require(child({"--crash"}) == 99, "crash fixture could not own scope");
        LocalInstanceEndpoint recovered;
        require(recovered.startOrForward({}, [](const auto&, QString&) { return true; }, error) ==
            LocalInstanceEndpoint::StartResult::Primary, "crashed lock/socket not recovered");
        std::cout << "PASS native handoff, cross-batch request deduplication, conflict and crashed-owner recovery\n";
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    return 0;
}
} // namespace ipc

namespace download {
class Reply final : public QNetworkReply {
public:
    QByteArray buffer;
    explicit Reply(const QNetworkRequest& request, QObject* parent) : QNetworkReply(parent) {
        setRequest(request); setUrl(request.url()); open(ReadOnly | Unbuffered);
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, 200);
    }
    void abort() override { setError(OperationCanceledError, "cancelled"); setFinished(true); emit finished(); }
    void data(const QByteArray& bytes) { buffer += bytes; emit readyRead(); }
    void complete() { setFinished(true); emit finished(); }
    void fail() { setError(SslHandshakeFailedError, "bad certificate"); complete(); }
    void redirect(const QUrl& target) { setAttribute(QNetworkRequest::RedirectionTargetAttribute, target); complete(); }
    qint64 bytesAvailable() const override { return buffer.size() + QNetworkReply::bytesAvailable(); }
    qint64 readData(char* data, qint64 maximum) override {
        const auto size = qMin(maximum, qint64(buffer.size()));
        if (!size) return -1;
        std::memcpy(data, buffer.constData(), size); buffer.remove(0, size); return size;
    }
};
class Network final : public QNetworkAccessManager {
public:
    QPointer<Reply> current;
protected:
    QNetworkReply* createRequest(Operation, const QNetworkRequest& request, QIODevice*) override {
        current = new Reply(request, this); return current;
    }
};

int transfer(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    auto require = [](bool ok, const char* message) { if (!ok) throw std::runtime_error(message); };
    try {
        Network network;
        const auto id = [] { return QUuid::createUuid().toString(QUuid::WithoutBraces); };
        DownloadItem item(id(), "test", "https://example.com/model.stl");
        item.setExternalFileName(QString(82, QChar(0x4e2d)) + ".stl");
        QSignalSpy done(&item, &DownloadItem::finished);
        item.start(&network);
        require(network.current && network.current->request().attribute(QNetworkRequest::RedirectPolicyAttribute).toInt() == QNetworkRequest::ManualRedirectPolicy, "external redirect policy missing");
        require(!QFile::exists(item.filePath()), "partial file published");
        network.current->data("partial"); item.pause();
        auto old = network.current;
        item.resume(); item.start(&network);
        old->complete();
        require(item.status() == "downloading" && done.isEmpty(), "old attempt ended resumed download");
        network.current->data("complete model"); network.current->complete();
        require(done.size() == 1 && item.status() == "completed", "download completion missing");
        require(QFileInfo(item.filePath()).fileName().toUtf8().size() <= 255, "final filename too long");
        QFile file(item.filePath()); require(file.open(QIODevice::ReadOnly) && file.readAll() == "complete model", "partial bytes leaked to result"); file.close(); QFile::remove(item.filePath());
        item.cancel(); require(done.size() == 1, "completed item terminated twice");

        DownloadItem cancelled(id(), "cancel", "https://example.com/model.stl");
        cancelled.setExternalFileName("cancel.stl"); QSignalSpy cancelDone(&cancelled, &DownloadItem::finished);
        cancelled.start(&network); auto cancelledReply = network.current;
        cancelledReply->data("partial"); cancelled.cancel(); cancelledReply->complete();
        require(cancelled.status() == "cancelled" && cancelDone.size() == 1 && !QFile::exists(cancelled.filePath()), "cancel overwritten or partial published");

        DownloadItem redirect(id(), "redirect", "https://example.com/model.stl");
        redirect.setExternalFileName("redirect.stl"); QSignalSpy redirectDone(&redirect, &DownloadItem::finished);
        redirect.start(&network); network.current->redirect(QUrl("http://example.com/model.stl"));
        require(redirect.status() == "failed" && redirectDone.size() == 1, "HTTPS downgrade accepted");

        DownloadItem secure(id(), "ssl", "https://example.com/model.stl");
        secure.setExternalFileName("ssl.stl"); QSignalSpy secureDone(&secure, &DownloadItem::finished);
        secure.start(&network); network.current->fail();
        require(secure.status() == "failed" && secureDone.size() == 1, "SSL failure did not terminate");

        DownloadItem legacy(id(), "legacy", "http://example.com/test.stl");
        legacy.start(&network); network.current->data("legacy"); network.current->complete();
        require(legacy.status() == "completed", "legacy HTTP source contract changed"); QFile::remove(legacy.filePath());

        const auto base = "geoplatform-readonly-" + id();
        const auto root = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation) + "/GeoPlatform/Models/";
        QStringList protectedFiles{root + base + ".stl"};
        const auto now = QDateTime::currentDateTime();
        for (int i = -2; i <= 2; ++i) protectedFiles << root + base + now.addSecs(i).toString("_yyyyMMdd_HHmmss") + ".stl";
        for (const auto& name : protectedFiles) {
            QFile f(name); require(f.open(QIODevice::WriteOnly | QIODevice::NewOnly), "cannot create isolated readonly fixture");
            f.write("preserve existing bytes"); f.close(); f.setPermissions(QFile::ReadOwner);
        }
        DownloadItem protectedItem(id(), base, "http://example.com/model.stl");
        QSignalSpy protectedDone(&protectedItem, &DownloadItem::finished);
        protectedItem.start(&network);
        require(protectedItem.status() == "failed" && protectedDone.size() == 1, "readonly open did not fail once");
        bool preserved = true;
        for (const auto& name : protectedFiles) {
            QFile f(name); preserved &= f.open(QIODevice::ReadOnly) && f.readAll() == "preserve existing bytes"; f.close();
            f.setPermissions(QFile::ReadOwner | QFile::WriteOwner); f.remove();
        }
        require(preserved, "failed open deleted an existing legacy file");
        std::cout << "PASS atomic external download, long filenames, generations, cancellation, TLS and legacy HTTP\n";
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    return 0;
}
} // namespace download

namespace completion {
class FiniteImport final : public IActionHandlerBase {
public:
    int exits{0};
    bool cleanupReentryRejected{true};
    std::function<void()> cleaned;
    std::shared_ptr<ActionContext> current;
    HandlerType getHandlerType() const override { return HandlerType::Exclusive; }
    ActionState onEnter(std::shared_ptr<ActionContext> context) override {
        current = context;
        if (context->getParams().value("immediate").toBool()) {
            context->setResult(QVariantMap{{"success", true}});
            completeInvocation(context, CompletionDisposition::Exit);
            return ActionState::FinishedAndExit;
        }
        if (context->getParams().value("syncFail").toBool()) {
            context->setError(ActionErrorCode::InvalidParams, "unreadable");
            return ActionState::FinishedAndExit;
        }
        setActive(true);
        reportInvocationState(context, "running");
        emit requestBackgroundExecution();
        return ActionState::Pending;
    }
    void onSuspend() override { setActive(false); }
    void onResume() override {
        setActive(true);
        const auto context = current;
        const auto complete = [this, context] {
            context->setResult(QVariantMap{{"success", !context->getParams().value("cancel").toBool() && !context->getParams().value("failure").toBool()},
                {"cancelled", context->getParams().value("cancel")}, {"diagnostics", "preserve me"}});
            completeInvocation(context, CompletionDisposition::Exit);
            setActive(false);
        };
        if (context->getParams().value("inlineFinish").toBool()) complete();
        else QTimer::singleShot(0, this, complete);
    }
    void finish() { emit requestResume(); }
    void lateFinish(const std::shared_ptr<ActionContext>& context) { completeInvocation(context, CompletionDisposition::Exit); }
    void onExit() override {
        ++exits;
        cleanupReentryRejected &= !ActionManager::getInstance()->invokeTrackedAction("test.native.import").value("accepted").toBool();
        current.reset(); setActive(false);
        if (cleaned) cleaned();
    }
};


class WaitingOperation final : public IActionHandlerBase {
public:
    std::shared_ptr<ActionContext> current;
    int exits{0};
    HandlerType getHandlerType() const override { return HandlerType::Middleware; }
    ActionState onEnter(std::shared_ptr<ActionContext> context) override {
        current = context; setActive(true);
        if (context->getParam("retain").toBool()) return ActionState::FinishedAndKeepActive;
        reportInvocationState(context, "running");
        if (context->getParams().value("unchanged").toBool()) {
            context->setResult(QVariantMap{{"changed", false}});
            completeInvocation(context, CompletionDisposition::Exit); return ActionState::FinishedAndExit;
        }
        reportInvocationState(context, "waiting");
        return ActionState::Pending;
    }
    void onExit() override { ++exits; setActive(false); current.reset(); }
    void exit() { emit requestExit(); }
    QVariantMap respond(const std::shared_ptr<ActionContext>& context, const QVariantMap& value) {
        if (context != current || context->invocationFinished()) return {{"accepted", false}};
        context->setResult(QVariantMap{{"cancelled", value.value("cancel").toBool()}});
        setActive(false); completeInvocation(context, CompletionDisposition::Exit); completeInvocation(context, CompletionDisposition::Exit);
        return {{"accepted", true}};
    }
    void late(const std::shared_ptr<ActionContext>& context) { completeInvocation(context, CompletionDisposition::Exit); }
};

int track(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    Log::setup(argv, "TrackedImportCompletionCheck");
    const auto require = [](bool ok, const char* message) { if (!ok) throw std::runtime_error(message); };
    try {
        auto handler = std::make_shared<FiniteImport>();
        ActionHandlerRegistry::instance().registerFactory("test.native.import", [handler] { return handler; });
        auto* manager = ActionManager::getInstance();
        auto waiting = std::make_shared<WaitingOperation>();
        ActionHandlerRegistry::instance().registerFactory("test.waiting", [waiting] { return waiting; });
        int terminal = 0, waitingStates = 0, journalTerminal = 0;
        manager->setActionEventFactory([&](const QString& code) -> ActionContext::EventReporter {
            return [&, code](const QString& event) {
                if (code == "test.waiting" && (event == "completed" || event == "cancelled" || event == "failed"))
                    ++journalTerminal;
            };
        });
        auto terminalConnection = QObject::connect(manager, &ActionManager::actionCompleted, manager,
            [&](const QString& code, bool) { if (code == "test.waiting") ++terminal; });
        auto stateConnection = QObject::connect(manager, &ActionManager::invocationStateChanged, manager,
            [&](const QString&, const QVariantMap& state) { if (state.value("status") == "waiting") ++waitingStates; });
        const auto operation = manager->invokeActionWithReceipt("test.waiting");
        auto cancelledContext = waiting->current;
        require(operation.value("pending").toBool() && terminal == 0 && journalTerminal == 0, "pending emitted terminal");
        QCoreApplication::processEvents();
        require(waitingStates == 1, "waiting state not published");
        require(!manager->invokeActionWithReceipt("test.waiting").value("accepted").toBool(), "waiting handler reused");
        const auto id = operation.value("invocationId").toString();
        waiting->respond(cancelledContext, {{"cancel", true}});
        QCoreApplication::processEvents();
        require(terminal == 1 && journalTerminal == 1, "cancel duplicated or missed terminal");
        require(!waiting->respond(cancelledContext, {}).value("accepted").toBool(), "settled invocation accepts response");
        waiting->late(cancelledContext); QCoreApplication::processEvents();
        require(terminal == 1 && journalTerminal == 1, "late completion emitted terminal");
        const auto unchanged = manager->invokeActionWithReceipt("test.waiting", {{"unchanged", true}});
        require(!unchanged.value("pending").toBool() && unchanged.value("success").toBool() &&
            !unchanged.value("result").toMap().value("changed").toBool(), "unchanged did not complete");
        QCoreApplication::processEvents();
        require(terminal == 2 && journalTerminal == 2, "unchanged terminal duplicated");
        const auto retained = manager->invokeActionWithReceipt("test.waiting", {{"retain", true}});
        const auto repeated = manager->invokeActionWithReceipt("test.waiting", {{"retain", true}});
        require(!retained.value("pending").toBool() && !repeated.value("pending").toBool() &&
            retained.value("status") == "completed" && repeated.value("status") == "completed" &&
            retained.value("invocationId") != repeated.value("invocationId") && waiting->isActive() &&
            waiting->exits == 2 && terminal == 4 && journalTerminal == 4,
            "Retained activation did not independently complete both invocations");
        waiting->exit();
        require(!waiting->isActive() && waiting->exits == 3 && terminal == 4 && journalTerminal == 4,
            "Resident exit repeated a terminal notification or failed to release routing");
        QObject::disconnect(terminalConnection); QObject::disconnect(stateConnection);
        manager->setActionEventFactory({});
        const auto failed = manager->invokeTrackedAction("test.native.import", {{"syncFail", true}});
        require(!failed.value("pending").toBool() && !failed.value("success").toBool(), "sync failure pending");
        require(handler->exits == 1, "sync failure did not clean exactly once");
        auto first = manager->invokeTrackedAction("test.native.import", {{"cancel", true}});
        auto oldContext = handler->current;
        require(first.value("pending").toBool() && !first.value("isAIInvoke").toBool(), "native call not pending");
        auto blocked = manager->invokeTrackedAction("test.native.import");
        require(!blocked.value("accepted").toBool(), "reentrant importer accepted");
        QEventLoop loop;
        int completions = 0;
        QString secondId;
        const auto connection = QObject::connect(manager, &ActionManager::invocationCompleted, &loop,
            [&](const QString& id, const QVariantMap& outcome) {
                ++completions;
                if (id == first.value("invocationId").toString()) {
                    require(handler->exits == 2 && !handler->current, "completion preceded cleanup");
                    require(outcome.value("status") == "cancelled" && !outcome.value("success").toBool(), "cancel reported success");
                    require(outcome.value("result").toMap().value("diagnostics") == "preserve me", "cleanup erased outcome");
                    auto second = manager->invokeTrackedAction("test.native.import", {{"failure", true}});
                    require(second.value("pending").toBool(), "next import cannot enter released slot");
                    secondId = second.value("invocationId").toString();
                    handler->lateFinish(oldContext);
                    handler->finish();
                } else {
                    require(id == secondId && !outcome.value("success").toBool() && outcome.value("status") == "failed", "business failure reported success");
                    require(handler->exits == 3, "second completion did not clean exactly once");
                    loop.quit();
                }
            });
        handler->finish();
        QTimer::singleShot(3000, &loop, &QEventLoop::quit);
        loop.exec();
        require(completions == 2, "missing or duplicate completion");
        require(handler->cleanupReentryRejected, "onExit allowed reentrant import before cleanup finished");
        const auto immediate = manager->invokeTrackedAction("test.native.import", {{"immediate", true}});
        require(!immediate.value("pending").toBool() && immediate.value("success").toBool(), "immediate completion left pending");
        QCoreApplication::processEvents();
        require(completions == 2 && handler->exits == 4, "immediate or stale callback cleaned twice");
        QObject::disconnect(connection);

        // The old completion is queued, then the registry's same instance is
        // reused by an untracked native caller before that callback arrives.
        const auto old = manager->invokeTrackedAction("test.native.import", {{"inlineFinish", true}});
        handler->finish();
        manager->deactivateActiveHandler();
        const auto legacy = manager->invokeActionWithReceipt("test.native.import");
        auto newerContext = handler->current;
        require(legacy.value("pending").toBool(), "cannot set up registry reuse");
        QEventLoop oldCallback;
        int oldCompletions = 0;
        const auto late = QObject::connect(manager, &ActionManager::invocationCompleted, &oldCallback,
            [&](const QString& id, const QVariantMap&) {
                if (id == old.value("invocationId").toString()) { ++oldCompletions; oldCallback.quit(); }
            });
        QTimer::singleShot(3000, &oldCallback, &QEventLoop::quit);
        oldCallback.exec();
        require(oldCompletions == 1 && handler->current == newerContext && handler->exits == 5,
                "old callback cleaned the registry's newer context");
        QObject::disconnect(late);
        QEventLoop cleanup;
        handler->cleaned = [&] { cleanup.quit(); };
        handler->finish();
        QTimer::singleShot(3000, &cleanup, &QEventLoop::quit);
        cleanup.exec();
        handler->cleaned = {};
        require(handler->exits == 6, "legacy cleanup contract changed");
        manager->cleanupBeforeShutdown();
        std::cout << "PASS native completion identity, rejection, cancellation, cleanup and immediate next import\n";
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    Log::shutdown();
    return 0;
}
} // namespace completion

namespace routing {
namespace {

// Test doubles record dispatch only; they do not parse or validate business DBs.
class ImportProbe final : public StandardActionHandler {
public:
    int calls = 0;
    int exits = 0;
    bool reject = false;
    bool suspended = false;
    QVariantMap params;

    ActionState onEnter(std::shared_ptr<ActionContext> context) override {
        StandardActionHandler::activate(context);
        ++calls;
        params = context->getParams();
        if (reject) {
            context->setError(ActionErrorCode::InvalidParams, "Importer rejected file");
            return ActionState::FinishedAndExit;
        }
        reportInvocationState(context, "running");
        emit requestBackgroundExecution();
        return ActionState::Pending;
    }
    void onSuspend() override { suspended = true; setActive(false); }
    void onResume() override { suspended = false; setActive(true); }
    void onExit() override { ++exits; StandardActionHandler::onExit(); }
    void finish() {
        emit requestResume();
        completeInvocation(m_context, CompletionDisposition::Exit, QVariantMap{{"success", true}});
        QCoreApplication::processEvents();
    }
};

bool require(bool condition, const char* message) {
    if (!condition) std::cerr << "FAIL: " << message << '\n';
    return condition;
}

} // namespace

int dispatch(int argc, char* argv[]) {
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication app(argc, argv);
    MenuData::getInstance()->loadMenusFromFile(QStringLiteral(FILE_IMPORT_MENU_CONFIG));
    auto* manager = ActionManager::getInstance();
    auto& registry = ActionHandlerRegistry::instance();
    auto model = std::make_shared<ImportProbe>();
    auto gcode = std::make_shared<ImportProbe>();
    auto project = std::make_shared<ImportProbe>();
    registry.registerFactory("file.import", [] { return std::make_shared<FileImportHandler>(); });
    registry.registerFactory("import_mesh", [model] { return model; });
    registry.registerFactory("project.import", [project] { return project; });
    registry.registerFactory("load_gcode_file", [gcode] { return gcode; });

    QTemporaryDir directory;
    if (!directory.isValid()) return 1;
    bool valid = true;
    const auto createFile = [&](const QString& name) {
        const auto path = directory.filePath(name);
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly)) return QString();
        file.write("test fixture\n");
        return path;
    };
    const auto invoke = [&](const QVariant& path, QVariantMap params = {}) {
        params.insert("filePath", path);
        return manager->triggerAction("file.import", params);
    };

    valid &= require(!manager->triggerAction("file.import"), "Missing path accepted");
    valid &= require(!invoke(directory.filePath("missing.gcode")), "Missing file accepted");
    valid &= require(manager->lastActionOutcome().value("error_code") == "ERR_TARGET_NOT_FOUND",
                     "Missing-file error code lost");
    valid &= require(!invoke(directory.path()), "Directory accepted");
    valid &= require(!invoke("https://example.invalid/model.stl"), "Remote URL accepted");
    valid &= require(model->calls == 0 && gcode->calls == 0,
                     "Invalid path reached an importer");

    for (const auto& suffix : {"gcode", "GCODE"}) {
        EnvironmentSwitchHandler::switchEnvironment("normal");
        const QString path = createFile(QString::fromUtf8("中文 空格 #%.") + suffix);
        valid &= require(!path.isEmpty(), "Could not create GCode path fixture");
        const int previousCalls = gcode->calls;
        const int previousExits = gcode->exits;
        valid &= require(invoke(QUrl::fromLocalFile(path), {{"name", "custom name"}}),
                         "GCode dispatch rejected");
        valid &= require(gcode->calls == previousCalls + 1 && model->calls == 0,
                         "GCode dispatched to wrong importer or more than once");
        valid &= require(gcode->params.value("filePath") == path &&
                         gcode->params.value("name") == "custom name" &&
                         gcode->params.value("confirm").toBool(), "GCode parameters corrupted");
        valid &= require(gcode->suspended && gcode->exits == previousExits,
                         "Dispatch prematurely cleaned up background importer");
        valid &= require(MenuData::getInstance()->currentEnvironment() == "slicing" &&
                         manager->currentEnvironment() == "slicing", "Preview environment not selected");
        const auto receipt = manager->lastActionOutcome();
        const auto result = receipt.value("result").toMap();
        valid &= require(receipt.value("actionCode") == "file.import" &&
                         result.value("importAccepted").toBool() &&
                         result.value("importOutcome").toMap().value("pending").toBool(),
                         "Dispatch receipt lost importer pending state");
        // The generic dispatcher remains callable, but the concrete exclusive
        // importer must reject another import until background work has finished.
        valid &= require(!invoke(path), "Concurrent import accepted");
        valid &= require(manager->lastActionOutcome().value("error_code") == "ERR_SYSTEM_UNAVAILABLE",
                         "Nested importer error code lost");
        valid &= require(manager->lastActionOutcome().value("result").toMap()
                             .value("importOutcome").toMap().value("accepted") == false,
                         "The dispatcher did not reach the busy concrete importer");
        const auto parentId = receipt.value("invocationId");
        gcode->finish();
        const auto final = manager->lastActionOutcome();
        valid &= require(final.value("invocationId") == parentId && final.value("status") == "completed" &&
            !final.value("pending").toBool() && final.value("result").toMap().value("importOutcome").toMap().value("status") == "completed",
            "Delegated parent did not receive the concrete terminal result");
    }

    EnvironmentSwitchHandler::switchEnvironment("normal");
    for (const auto& suffix : {"stl", "STL"}) {
        const QString path = createFile(QString("model.") + suffix);
        valid &= require(invoke(path, {{"scale", 2.0}}), "Model dispatch rejected");
        valid &= require(model->params.value("filePath") == path &&
                         model->params.value("scale").toDouble() == 2.0,
                         "Model parameters corrupted");
        valid &= require(manager->currentEnvironment() == "normal", "Model import switched to preview");
        model->finish();
    }

    gcode->reject = true;
    valid &= require(!invoke(createFile("rejected.gcode"), {{"confirm", false}}),
                     "Rejected import reported success");
    valid &= require(!gcode->params.value("confirm").toBool(), "Explicit confirmation overwritten");
    valid &= require(manager->lastActionOutcome().value("error_code") == "ERR_INVALID_PARAMS" &&
                     manager->lastActionOutcome().value("error") == "Importer rejected file",
                     "Importer error was not propagated");
    valid &= require(manager->currentEnvironment() == "normal", "Rejected GCode switched environment");

    for (const auto& name : {"model.3mf", "中文 空格.3MF", "print.gcode.3mf"}) {
        const auto path = createFile(QString::fromUtf8(name));
        const int previous = project->calls;
        valid &= require(invoke(path, {{"intent", "geometry"}, {"requestId", "routing"},
                                      {"confirmReplace", false}}),
                         "3MF did not reach project workflow");
        valid &= require(project->calls == previous + 1 && project->params.value("filePath") == path &&
                         project->params.value("intent") == "geometry" &&
                         project->params.value("requestId") == "routing" &&
                         !project->params.value("confirmReplace").toBool(),
                         "3MF intent or explicit decisions lost during dispatch");
        valid &= require(manager->lastActionOutcome().value("result").toMap()
                             .value("importOutcome").toMap().value("pending").toBool(),
                         "3MF pending receipt lost");
        project->finish();
    }
    // The product intentionally exposes STL, 3MF and .gcode. Other suffixes
    // must reject at dispatch rather than reaching a different mesh loader.
    const int calls = model->calls, projectCalls = project->calls, gcodeCalls = gcode->calls;
    for (const auto& suffix : {"txt", "obj", "glb", "gco", "g"})
        valid &= require(!invoke(createFile(QString("unsupported.") + suffix)), "Unsupported suffix accepted");
    valid &= require(model->calls == calls && project->calls == projectCalls && gcode->calls == gcodeCalls,
                     "Unsupported suffix reached an importer");

    gcode->reject = false;
    EnvironmentManager::instance()->setValidationCallback([](const QString&) { return false; });
    valid &= require(!invoke(createFile("switch-rejected.gcode")), "Preview switch rejection ignored");
    valid &= require(manager->lastActionOutcome().value("result").toMap().value("importAccepted").toBool(),
                     "Preview failure lost already-accepted import receipt");
    EnvironmentManager::instance()->setValidationCallback({});
    gcode->finish();

    manager->cleanupBeforeShutdown();
    registry.clearCache();
    if (valid) std::cout << "File import routing checks passed\n";
    return valid ? 0 : 1;
}
} // namespace routing

namespace shared3mf {
namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
QByteArray bytes(const QString& path) {
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "Cannot read controlled 3MF fixture");
    return file.readAll();
}
template<class T> std::vector<std::shared_ptr<T>> objects(trans::TypeID type) {
    std::vector<std::shared_ptr<T>> result;
    for (const auto& value : DocumentManager::instance()->getDBInstancesByType(type))
        if (auto object = std::dynamic_pointer_cast<T>(value)) result.push_back(object);
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        return a->getDBInstanceID().getValue() < b->getDBInstanceID().getValue();
    });
    return result;
}
QString writeSharedModel(const QString& path) {
    // One closed mesh with two build items exercises foreign instance expansion.
    const std::array<std::pair<const char*, QByteArray>, 3> entries{{
        {"[Content_Types].xml", R"xml(<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">
            <Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>
            <Default Extension="model" ContentType="application/vnd.ms-package.3dmanufacturing-3dmodel+xml"/>
        </Types>)xml"},
        {"_rels/.rels", R"xml(<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">
            <Relationship Target="/3D/3dmodel.model" Id="model" Type="http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel"/>
        </Relationships>)xml"},
        {"3D/3dmodel.model", R"xml(<model unit="millimeter" xml:lang="en-US" xmlns="http://schemas.microsoft.com/3dmanufacturing/core/2015/02">
            <resources><object id="1" type="model"><mesh><vertices>
                <vertex x="0" y="0" z="0"/><vertex x="20" y="0" z="0"/><vertex x="20" y="30" z="0"/><vertex x="0" y="30" z="0"/>
                <vertex x="0" y="0" z="40"/><vertex x="20" y="0" z="40"/><vertex x="20" y="30" z="40"/><vertex x="0" y="30" z="40"/>
            </vertices><triangles>
                <triangle v1="0" v2="3" v3="2"/><triangle v1="0" v2="2" v3="1"/><triangle v1="4" v2="5" v3="6"/><triangle v1="4" v2="6" v3="7"/>
                <triangle v1="0" v2="1" v3="5"/><triangle v1="0" v2="5" v3="4"/><triangle v1="1" v2="2" v3="6"/><triangle v1="1" v2="6" v3="5"/>
                <triangle v1="2" v2="3" v3="7"/><triangle v1="2" v2="7" v3="6"/><triangle v1="3" v2="0" v3="4"/><triangle v1="3" v2="4" v3="7"/>
            </triangles></mesh></object></resources>
            <build><item objectid="1" transform="1 0 0 0 1 0 0 0 1 -30 0 0"/><item objectid="1" transform="1 0 0 0 1 0 0 0 1 30 0 0"/></build>
        </model>)xml"},
    }};
    mz_zip_archive archive{};
    require(mz_zip_writer_init_heap(&archive, 0, 0), "Cannot initialize 3MF archive");
    const auto end = qScopeGuard([&] { mz_zip_writer_end(&archive); });
    for (const auto& [name, data] : entries) {
        require(mz_zip_writer_add_mem(&archive, name, data.constData(), data.size(), MZ_DEFAULT_COMPRESSION),
                "Cannot write 3MF archive entry");
    }
    void* buffer = nullptr;
    size_t size = 0;
    require(mz_zip_writer_finalize_heap_archive(&archive, &buffer, &size), "Cannot finalize 3MF archive");
    const auto release = qScopeGuard([&] { mz_free(buffer); });
    QFile file(path);
    require(file.open(QIODevice::WriteOnly) && file.write(static_cast<const char*>(buffer), size) == qint64(size),
            "Cannot save generated 3MF fixture");
    return path;
}

QString importAndWait(const QString& filename, const QString& intent,
                      const QString& action = "file.import") {
    const auto& path = filename;
    const auto source = bytes(path);
    auto* actions = ActionManager::getInstance();
    QStringList warnings;
    const auto warningConnection = QObject::connect(NotificationManager::instance(),
        &NotificationManager::warningOccurred, actions,
        [&](const QString&, const QString& message) { warnings.push_back(message); });
    const auto disconnectWarning = qScopeGuard([&] { QObject::disconnect(warningConnection); });
    int completions=0;
    const auto connection=QObject::connect(actions, &ActionManager::actionCompleted,
        actions, [&](const QString& action, bool) {
            if (action == "project.import" || action == "project.open") ++completions;
        });
    const auto disconnect=qScopeGuard([&]{QObject::disconnect(connection);});
    QVariantMap params{{"filePath",path},{"confirmReplace",true},
        {"requestId",QUuid::createUuid().toString(QUuid::WithoutBraces)}};
    if (!intent.isEmpty()) params.insert("intent",intent);
    auto* library = LocalModelLibraryService::instance();
    const auto libraryId = action == "model.library.import" ? library->registerSessionModel(path) : QString{};
    const auto unregister = qScopeGuard([&] { if (!libraryId.isEmpty()) library->unregisterSessionModel(libraryId); });
    if (action == "model.library.import") {
        require(!libraryId.isEmpty(), "Cannot register the controlled library model");
        params.remove("filePath");
        params.insert("libraryItemId",libraryId);
    }
    const auto receipt=actions->invokeActionWithReceipt(action, params);
    require(receipt.value("accepted").toBool(), "Common file.import rejected controlled 3MF dispatch");
    // Without a window, an undecided import immediately reaches a real
    // rejection. The receipt must reflect that terminal result.
    if (intent.isEmpty()) {
        require(!receipt.value("success").toBool() && !receipt.value("pending").toBool() &&
                receipt.value("status") == "failed", "Undecided import reported a successful or pending receipt");
    } else {
        require(receipt.value("success").toBool(), "Common file.import rejected controlled 3MF input");
    }
    if (!action.startsWith("project.")) {
        const auto routed=receipt.value("result").toMap();
        require(routed.value("importAction").toString()=="project.import" &&
                routed.value("importOutcome").toMap().value("accepted").toBool() &&
                routed.value("importAccepted").toBool() == !intent.isEmpty(),
                "3MF did not route to the real ProjectImportHandler");
    }
    require(QTest::qWaitFor([&]{return completions==1 && !TaskStateNotifier::instance()->isBusy();},20000),
            "Concrete 3MF task did not complete exactly once and release its busy state");
    require(source == bytes(path), "Application import modified its controlled input");
    return warnings.join('\n');
}

void checkSharedInstances() {
    auto* document = DocumentManager::instance();
    const auto models = objects<ModelObjectDB>(AppDBTypes::MODEL_OBJECT_DB);
    const auto instances = objects<ModelInstanceDB>(AppDBTypes::MODEL_INSTANCE_DB);
    require(models.size() == 2 && instances.size() == 2, "Wrong shared 3MF import object or instance count");
    std::vector<std::shared_ptr<ModelGeometryDB>> geometries;
    for (std::size_t i = 0; i < models.size(); ++i) {
        const auto& model = models[i];
        const auto& instance = instances[i];
        const auto parts = model->parts();
        require(parts.size() == 1 && instance->object() == model && instance->getPrintable(),
                "Wrong object, part or printable state for imported instance");
        const auto& part = parts.front();
        const auto geometry = part->geometry();
        const auto material = part->getMaterial();
        require(geometry && material &&
                document->getOwner(instance->getDBInstanceID()) == model->getDBInstanceID() &&
                document->getOwner(part->getDBInstanceID()) == model->getDBInstanceID() &&
                document->getOwner(geometry->getDBInstanceID()) == part->getDBInstanceID() &&
                document->getOwner(material->getDBInstanceID()) == part->getDBInstanceID(),
                "Imported instance or part has the wrong owner");
        const auto read = geometry->read();
        require(bool(read), "Imported part has no immutable geometry");
        auto& mesh = const_cast<vtkPolyData&>(read.polyData());
        require(mesh.GetNumberOfPoints() == 8 && mesh.GetNumberOfPolys() == 12,
                "Imported box does not have the fixture vertex and triangle counts");
        const auto bounds = instance->worldBounds();
        const auto size = bounds.getSize();
        require(bounds.valid && std::abs(size.x - 20) < 1e-4 &&
                std::abs(size.y - 30) < 1e-4 && std::abs(size.z - 40) < 1e-4 &&
                std::abs(bounds.min.z) < 1e-4, "Imported bounds differ from the source box on the bed");
        geometries.push_back(geometry);
    }
    require(geometries[0] != geometries[1], "Foreign instances did not get independent geometry copies");
    const auto delta = instances[1]->worldBounds().getCenter() - instances[0]->worldBounds().getCenter();
    require(std::abs(std::abs(delta.x) - 60) < 1e-4 && std::abs(delta.y) < 1e-4 && std::abs(delta.z) < 1e-4,
            "Geometry append changed the source relative placement");
}
void checkProjectHistorySwitch(const QString& path) {
    auto* document = DocumentManager::instance();
    auto& history = document->transactionDocument();
    auto* actions = ActionManager::getInstance();
    bool saved = false;
    const auto save = QObject::connect(actions, &ActionManager::actionCompleted, actions,
        [&](const QString& action, bool success) { if (action == "project.save") saved = success; });
    const auto stopSave = qScopeGuard([&] { QObject::disconnect(save); });
    const auto receipt = actions->invokeActionWithReceipt("project.save", {{"filePath", path}, {"format", "3mf"}});
    require(receipt.value("accepted").toBool() && QTest::qWaitFor([&] { return saved; }, 15000) && QFile::exists(path),
            "Could not save the real project replacement fixture");

    const auto oldInstances = objects<ModelInstanceDB>(AppDBTypes::MODEL_INSTANCE_DB);
    require(!oldInstances.empty(), "Project replacement needs an existing model");
    auto seed = history.beginTransaction("Previous project redo").value();
    oldInstances.front()->setPosition(oldInstances.front()->getPosition() + Vector3{1, 0, 0});
    seed.commit();
    require(history.undo() && history.getRedoStackSize() == 1, "Could not seed previous project redo");

    auto* bridge = SlicingPreviewBridge::instance();
    const auto oldEpoch = bridge->beginOutputTask();
    std::uint64_t nextEpoch = 0;
    std::optional<TransactionGuard> nextEdit;
    bool historySwitched = false;
    const auto listener = history.addTransactionCommittedListener([&](const auto& event) {
        if (event.summary.description != "Open 3MF Project") return;
        historySwitched = !event.recorded && !history.getUndoStackSize() && !history.getRedoStackSize() &&
            ModelFileController::instance()->projectFile() == QUrl::fromLocalFile(path).toString();
        nextEdit.emplace(history.beginTransaction("First edit in replacement project").value());
        nextEpoch = bridge->beginOutputTask();
        const auto newInstances = objects<ModelInstanceDB>(AppDBTypes::MODEL_INSTANCE_DB);
        if (!newInstances.empty()) {
            const auto& model = newInstances.front();
            model->setPosition(model->getPosition() + Vector3{2, 0, 0});
        }
    });
    const auto stopListening = qScopeGuard([&] { history.removeTransactionCommittedListener(listener); });
    importAndWait(path, "project", "project.open");
    require(historySwitched && nextEdit && nextEdit->isActive() && nextEpoch != oldEpoch &&
            bridge->publicationEpoch() == nextEpoch && !bridge->currentOutput() &&
            !document->getDBInstance(oldInstances.front()->getDBInstanceID()) &&
            !history.getUndoStackSize() && !history.getRedoStackSize(),
            "Project Open touched the new project's edit, pending slice, or history");
    nextEdit->commit();
    require(history.getUndoStackSize() == 1 &&
            history.getNextUndoDescription() == "First edit in replacement project" && !history.canRedo(),
            "Project Open cleared the reentrant edit's history");
}

}

int run(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    app.setOrganizationName("GeoPlatformTests");
    app.setApplicationName("Shared3MF-" + QUuid::createUuid().toString(QUuid::Id128));
    QTemporaryDir settings;
    int status = 0;
    try {
        require(settings.isValid(), "Cannot create isolated 3MF integration settings");
        qputenv("GEOPLATFORM_CONFIG_ROOT", settings.path().toUtf8());
        SettingsHelper::getInstance()->init();
        registerApplicationModules();
        MenuData::getInstance()->loadMenusFromFile(QStringLiteral(SHARED_3MF_MENUS));
        const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
        const auto bed = trans::TransDB::create<PrintBedDB>();
        bed->setTemplateDBId(definition->getDBInstanceID());
        const auto input = writeSharedModel(settings.filePath("shared.3mf"));
        const auto revision = GeoPlatform::SlicingBackend::instance().configurationRevision();
        for (const auto* action : {"file.import", "import_model", "model.library.import"}) {
            const auto warnings = importAndWait(input, {}, action);
            require(warnings.contains("Confirm the import options to continue."),
                    "An interactive 3MF alias silently chose an import mode");
            require(objects<ModelObjectDB>(AppDBTypes::MODEL_OBJECT_DB).empty() &&
                    objects<PrintBedDB>(AppDBTypes::PRINT_BED_DB).size() == 1 &&
                    GeoPlatform::SlicingBackend::instance().configurationRevision() == revision,
                    "An undecided import modified the document or configuration");
        }
        importAndWait(input, "geometry", "model.library.import");
        checkSharedInstances();
        require(ActionManager::getInstance()->triggerAction("edit.undo"), "Cannot undo shared 3MF append");
        require(objects<ModelInstanceDB>(AppDBTypes::MODEL_INSTANCE_DB).empty() &&
                objects<ModelObjectDB>(AppDBTypes::MODEL_OBJECT_DB).empty(), "Undo left a shared 3MF model graph");
        require(ActionManager::getInstance()->triggerAction("edit.redo"), "Cannot redo shared 3MF append");
        checkSharedInstances();
        checkProjectHistorySwitch(settings.filePath("replacement.3mf"));
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        status = 1;
    }
    ActionManager::getInstance()->cleanupBeforeShutdown();
    ActionHandlerRegistry::instance().clearCache();
    return status;
}
} // namespace shared3mf

namespace configuration {

namespace {
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
// These checks need real per-plate state and backend presets, not an archived 3MF.
template<class T> std::vector<std::shared_ptr<T>> plateFixtureObjects(trans::TypeID type) {
    std::vector<std::shared_ptr<T>> result;
    for (const auto& value : DocumentManager::instance()->getDBInstancesByType(type))
        if (auto object = std::dynamic_pointer_cast<T>(value)) result.push_back(object);
    return result;
}

std::shared_ptr<GeoPlatform::SlicingConfigDB> printerFixtureConfig() {
    const auto configs = plateFixtureObjects<GeoPlatform::SlicingConfigDB>(AppDBTypes::SLICING_CONFIG_DB);
    require(configs.size() == 1, "Expected one live slicing configuration");
    return configs.front();
}

bool selectPlateFixturePrinter(SliceSettingsBridge& settings, const QString& model, const QString& variant) {
    return PrinterSwitchTestSupport::selectMachine(model, variant) && !settings.machinePreparationPending() &&
        settings.selectedMachineModelId() == model && settings.selectedMachineVariantId() == variant;
}

std::vector<std::shared_ptr<PrintBedDB>> makePrinterPlateFixture(SliceSettingsBridge& settings, std::size_t count) {
    auto* document = DocumentManager::instance();
    require(PrintBedPlacementUtil::physicalOrder(*document).empty(), "Expected a fresh print workspace");
    const auto machine = PrintBedDefinition::fromMachine(settings.selectedMachine());
    require(machine.valid(), "Active printer has no valid plate definition");
    auto* actions = ActionManager::getInstance();
    const auto first = trans::TransDB::create<PrintBedDB>();
    const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
    machine.apply(*definition);
    first->setTemplateDBId(definition->getDBInstanceID());
    first->setPosition(Vector3(0, 0, 0));
    printerFixtureConfig()->setActivePrintBedDBId(first->getDBInstanceID());
    for (std::size_t i = 1; i < count; ++i)
        require(actions->invokeActionWithReceipt("plate.add", {{"printBedId", first->getDBInstanceID().toQString()}})
            .value("success").toBool(), "Cannot add a fixture plate");
    auto beds = PrintBedPlacementUtil::physicalOrder(*document);
    require(beds.size() == count, "Wrong number of fixture plates");
    return beds;
}

DBInstanceID addPlateFixtureCube(const PrintBedDB& bed, int localX, int localY, int size) {
    const auto offset = PrintBedPlacementUtil::sceneOffset(bed);
    const auto receipt = ActionManager::getInstance()->invokeActionWithReceipt("geometry.create.cube",
        {{"printBedId", bed.getDBInstanceID().toQString()}, {"size", size},
         {"x", offset.x + localX}, {"y", offset.y + localY}, {"z", offset.z + size / 2.0f}});
    const auto id = DBInstanceID(receipt.value("result").toMap().value("modelId").toULongLong());
    require(receipt.value("success").toBool() && id.isValid(), "Cannot create a cube on the fixture plate");
    return id;
}

QByteArray readPlateFixtureGCode(const QString& path) {
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "Cannot read the Alpha500 G-code");
    return file.readAll();
}

void checkPrinterPlateLayout(QObject* decisionOwner) {
    auto* document = DocumentManager::instance();
    auto& settings = *SliceSettingsBridge::instance();
    auto& backend = GeoPlatform::SlicingBackend::instance();
    auto* actions = ActionManager::getInstance();
    auto* preview = SlicingPreviewBridge::instance();
    const QString large = "CFSYS Alpha500 Printer";
    const QString small = "Flashforge AD5X";
    QString response = "discard";
    const auto decision = PrinterSwitchTestSupport::observeDecisions(decisionOwner,
        [&](const QVariantMap&) { PrinterSwitchTestSupport::resolvePrinterSwitch(response); });
    const auto disconnect = qScopeGuard([&] { QObject::disconnect(decision); });
    require(selectPlateFixturePrinter(settings, large, "0.4"), "Select the large printer");
    const auto beds = makePrinterPlateFixture(settings, 3);
    const auto& source = beds.front();
    require(beds.size() == 3 && beds.front()->getWidth() > 220, "Requires three large plates");
    const auto anchor = PrintBedPlacementUtil::sceneOffset(*source);
    const auto active = beds.back()->getDBInstanceID();
    addPlateFixtureCube(*beds[0], 100, 100, 20);
    addPlateFixtureCube(*beds[1], 100, 100, 20);
    addPlateFixtureCube(*beds[2], 350, 180, 20);
    require(actions->invokeActionWithReceipt("plate.activate", {{"printBedId", active.toQString()}})
        .value("success").toBool() && printerFixtureConfig()->getActivePrintBedDBId() == active,
        "Activate the third plate with the out-of-bounds regression model");
    const auto models = plateFixtureObjects<ModelInstanceDB>(AppDBTypes::MODEL_INSTANCE_DB);
    const auto modelOn = [&](DBInstanceID bed) {
        const auto model = std::find_if(models.begin(), models.end(), [&](const auto& entry) {
            return entry->getParentPrintBedDBId() == bed;
        });
        require(model != models.end(), "Missing model for plate layout check");
        return *model;
    };
    const auto supportOwner = modelOn(beds[1]->getDBInstanceID());
    const auto support = trans::TransDB::create<ManualSupportDB>();
    require(document->attachOwnedChild(supportOwner->getDBInstanceID(), support->getDBInstanceID(),
        ManualSupportRelations::ManualSupportRelation), "Create an attached manual support");
    support->setPosition(supportOwner->getPosition() + Vector3(3, 2, 1));
    const auto relative = support->getPosition() - PrintBedPlacementUtil::sceneOffset(*beds[1]);
    std::vector<Transform::Matrix4> locals;
    std::vector<DBInstanceID> owners;
    for (const auto& model : models) {
        locals.push_back(PrintBedPlacementUtil::instancePlateMatrix(*model));
        owners.push_back(model->getParentPrintBedDBId());
    }
    const std::vector<std::string> names{"First", "Middle", "Active"};
    for (std::size_t i = 0; i < beds.size(); ++i) beds[i]->setPlateName(names[i]);

    const auto sameLocal = [](const Vector3& a, const Vector3& b) {
        const auto delta = a - b;
        return std::abs(delta.x) < 0.002f && std::abs(delta.y) < 0.002f && std::abs(delta.z) < 0.002f;
    };
    const auto checkLayout = [&](float width) {
        require(PrintBedPlacementUtil::physicalOrder(*document) == beds &&
                PrintBedPlacementUtil::sceneOffset(*source) == anchor && printerFixtureConfig()->getActivePrintBedDBId() == active,
                "Printer switch changed bed IDs, active selection, order or the first display offset");
        for (std::size_t i = 0; i < beds.size(); ++i) {
            const auto expectedX = anchor.x + i * (width + PrintBedPlacementUtil::defaultGap(width));
            require(std::abs(beds[i]->getPosition().x - expectedX) < 0.002 &&
                    beds[i]->getWidth() == width && beds[i]->getPlateName() == names[i],
                    "Printer was published with the wrong plate width, offset or name");
        }
        for (std::size_t i = 0; i < models.size(); ++i) {
            require(models[i]->getParentPrintBedDBId() == owners[i] &&
                    (PrintBedPlacementUtil::instancePlateMatrix(*models[i]) - locals[i]).cwiseAbs().maxCoeff() < 0.002,
                    "Switch changed a plate-local model matrix");
        }
        require(sameLocal(support->getPosition() - PrintBedPlacementUtil::sceneOffset(*beds[1]), relative),
                "Switch did not preserve the manual support placement");
    };

    const float largeWidth = beds.front()->getWidth();
    settings.setSetting("layer_height", 0.17);
    const auto revisionBeforeCancel = backend.configurationRevision();
    response = "cancel";
    require(PrinterSwitchTestSupport::selectMachine(small, "0.4") && !settings.machinePreparationPending() &&
            settings.selectedMachineModelId() == large && backend.configurationRevision() == revisionBeforeCancel,
            "Cancelling modified the selected machine or configuration revision");
    checkLayout(largeWidth);
    response = "discard";

    QTemporaryDir directory;
    require(directory.isValid(), "Create printer-switch G-code fixture directory");
    const auto path = directory.filePath("old-printer.gcode");
    const QByteArray gcode = "G90\nG1 X20 Y30 E1 F600\n";
    { QFile file(path); require(file.open(QIODevice::WriteOnly) && file.write(gcode) == gcode.size(),
                              "Write old printer G-code fixture"); }
    const auto model = modelOn(active);
    auto output = std::make_shared<GeoPlatform::SliceOutputRecord>();
    output->setArtifacts(path, false, {}, false);
    output->sourceScope = GeoPlatform::ToolpathPreviewSourceScope::Plate;
    output->printBedId = active;
    output->sourceModelIds = {model->getDBInstanceID()};
    output->profileRevision = printerFixtureConfig()->getActiveRevision();
    const auto publication = publishToolpathResult(output, {}, preview->beginOutputTask());
    if (!publication.accepted) throw std::runtime_error(publication.error.toStdString());
    require(preview->canExportPrintOutput("gcode"), "Old printer output was not exportable before switch");

    int publications = 0;
    std::exception_ptr prematurePublication;
    const auto observe = QObject::connect(&settings, &SliceSettingsBridge::machineSelectionChanged, &settings, [&] {
        if (settings.selectedMachineModelId() != small) return;
        ++publications;
        try { checkLayout(220.0f); }
        catch (...) { prematurePublication = std::current_exception(); }
    });
    require(selectPlateFixturePrinter(settings, small, "0.4") && publications == 1, "Switch to smaller printer");
    QObject::disconnect(observe);
    if (prematurePublication) std::rethrow_exception(prematurePublication);
    require(beds.back()->getCollisionMask() & PrintBedDB::CollisionRight,
            "Out-of-bounds model was not marked on the small plate");
    require(!preview->canExportPrintOutput("gcode") &&
            QTest::qWaitFor([&] { return preview->plateResults().value(active.toQString()) == "expired"; }),
            "Old printer output remained exportable");

    require(selectPlateFixturePrinter(settings, large, "0.4"), "Switch back to the large printer");
    checkLayout(largeWidth);
    require(!(beds.back()->getCollisionMask() & PrintBedDB::CollisionRight),
            "Restored width did not re-evaluate the collision warning");

    const auto previousTemplate = beds[1]->getTemplateDBId();
    beds[1]->setTemplateDBId(DBInstanceID{});
    const auto revisionBeforeFailure = backend.configurationRevision();
    QSignalSpy rejected(&settings, &SliceSettingsBridge::settingRejected);
    require(PrinterSwitchTestSupport::selectMachine(small, "0.4") && !settings.machinePreparationPending() &&
            !rejected.isEmpty() && backend.configurationRevision() == revisionBeforeFailure &&
            settings.selectedMachineModelId() == large, "A rejected projection partially changed the printer");
    require(!beds[1]->getTemplateDBId().isValid(), "A failed operation modified its own preexisting input");
    beds[1]->setTemplateDBId(previousTemplate);
    checkLayout(largeWidth);
    std::cout << "Printer layout: large/small/large, atomic publication, cancel/rejection, manual support and stale export\n";
}

void checkAlpha500ToolArea(QObject* decisionOwner) {
    QTemporaryDir directory;
    require(directory.isValid(), "Cannot create Alpha500 tool area fixture directory");
    auto* bridge = SliceSettingsBridge::instance();
    auto& backend = GeoPlatform::SlicingBackend::instance();
    const auto decision = PrinterSwitchTestSupport::observeDecisions(decisionOwner,
        [](const QVariantMap&) { PrinterSwitchTestSupport::resolvePrinterSwitch("discard"); });
    const auto disconnect = qScopeGuard([&] { QObject::disconnect(decision); });
    require(selectPlateFixturePrinter(*bridge, "CFSYS Alpha500 Printer", "0.4") &&
            bridge->selectProcessPreset("0.20mm Standard @CFSYS"),
            "Cannot select the Alpha500 0.4 thermoplastic fixture");
    require(bool(backend.applyConfigPatch({{"enable_prime_tower", "0"}, {"brim_type", "no_brim"},
            {"generate_reinforced_infills", "0"}, {"generate_reinforced_perimeters", "0"}})),
            "Cannot set up the ordinary T0 fixture");

    const auto beds = makePrinterPlateFixture(*bridge, 2);
    const auto& bed = beds[1];
    const auto offset = PrintBedPlacementUtil::sceneOffset(*bed);
    require(std::abs(offset.x) > 1. || std::abs(offset.y) > 1., "Expected a nonzero source plate origin");
    require(QTest::qWaitFor([&] {
        const auto bedTemplate = bed->getTemplateDB();
        if (!bedTemplate) return false;
        const auto regions = bedTemplate->getToolOnlyRegions();
        return !regions[0].empty() && !regions[1].empty();
    }, 5000),
            "Both Alpha500 tool regions must reach the second plate");
    const auto slice = [&](int localX, const QString& filename) {
        const auto id = addPlateFixtureCube(*bed, localX, 175, 8);
        SliceSessionBuilder::Request request;
        request.modelIds = {id};
        const auto prepared = SliceSessionBuilder::build(request);
        if (!prepared) throw std::runtime_error(prepared.error);
        auto native = prepared.session->request;
        native.output_gcode_path = filename.toStdString();
        return backend.slice(native);
    };
    const auto good = directory.filePath("right.gcode");
    const auto success = slice(414, good);
    if (!success.success) {
        std::string diagnostics;
        for (const auto& entry : success.diagnostics) diagnostics += entry.message + '\n';
        throw std::runtime_error(diagnostics);
    }
    const auto previous = readPlateFixtureGCode(good);
    require(previous.contains("TOOL_BINDING filament=0 physical=0") &&
            previous.contains("CENTER=414,175"), "T0 right strip lost its tool or plate-local coordinates");
    const auto rejected = slice(13, good);
    require(!rejected.success && std::any_of(rejected.diagnostics.begin(), rejected.diagnostics.end(), [](const auto& entry) {
        return entry.message.find("T0 deposition is outside the configured printable area") != std::string::npos;
    }), "T0 must reject the other nozzle's exclusive strip on the second plate");
    require(readPlateFixtureGCode(good) == previous && !QFileInfo::exists(good + ".tmp"),
            "Failed tool-area validation replaced the previous G-code or left a temporary file");
}

void waitForMachine(SliceSettingsBridge* settings, const QString& model) {
    require(QTest::qWaitFor([&] {
        return !settings->machinePreparationPending() && settings->selectedMachineModelId() == model &&
            settings->selectedMachineVariantId() == "0.4";
    }, 15000), "Accepted machine selection did not finish");
}
QQuickItem* find(QQuickItem* parent, const QString& name) {
    if (parent->objectName() == name) return parent;
    for (auto* child : parent->childItems())
        if (auto* result = find(child, name)) return result;
    return nullptr;
}
void click(QQuickWindow& window, QQuickItem* root, const QString& name, Qt::MouseButton button = Qt::LeftButton) {
    // Finish pending layout before resolving coordinates. A native window may
    // be occluded on a shared desktop, so frameSwapped is not a layout barrier.
    const auto polish = [](auto&& self, QQuickItem* item) -> void {
        item->ensurePolished();
        for (auto* child : item->childItems()) self(self, child);
        item->ensurePolished();
    };
    QCoreApplication::processEvents();
    polish(polish, window.contentItem());
    auto* target = find(root, name);
    require(target && target->isVisible() && target->isEnabled() && target->width() > 0 && target->height() > 0,
            qPrintable("Unavailable control: " + name));
    QTest::mouseClick(&window, button, Qt::NoModifier,
        target->mapToScene(QPointF(target->width()/2, target->height()/2)).toPoint());
    QCoreApplication::processEvents();
}
void edit(QQuickWindow& window, QQuickItem* root, const QString& name, const char* text) {
    auto* target = find(root, name);
    require(target && target->isVisible() && target->isEnabled(), qPrintable("Unavailable editor: " + name));
    target->forceActiveFocus();
    QTest::keyClick(&window, Qt::Key_A, Qt::ControlModifier);
    QKeyEvent typed(QEvent::KeyPress, 0, Qt::NoModifier, QString::fromLatin1(text));
    QCoreApplication::sendEvent(&window, &typed);
    QTest::keyClick(&window, Qt::Key_Return);
    QCoreApplication::processEvents();
}
}

int run(int argc, char** argv) {
    qputenv("GEOPLATFORM_JOURNAL_SESSION", "1");
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle("SmoothUI");
    QGuiApplication app(argc, argv);
    const bool presetMarkers = app.arguments().contains("--preset-markers");
    app.setOrganizationName("GeoPlatformTests");
    app.setApplicationName("AppCheckConfiguration");
    QTemporaryDir settingsDirectory;
    if (!settingsDirectory.isValid()) return 1;
    qputenv("GEOPLATFORM_CONFIG_ROOT", settingsDirectory.path().toUtf8());
    SettingsHelper::getInstance()->init();
    registerApplicationModules();
    AppInfo::getInstance()->setLocale("zh_CN");
    AppInfo::getInstance()->initializeTranslations();
    qmlRegisterSingletonType(QUrl::fromLocalFile(QStringLiteral(POPUP_QML_ROOT "/global/PrintWorkspaceStyle.qml")),
                             "GeoPlatform", 1, 0, "PrintWorkspaceStyle");
    try {
        if (app.arguments().contains("--printer-plate-layout") || app.arguments().contains("--alpha500-tool-area")) {
            QQmlEngine engine;
            engine.addImportPath(QStringLiteral(POPUP_IMPORTS));
            auto switchWindow = PrinterSwitchTestSupport::ensureWindow(engine);
            if (app.arguments().contains("--printer-plate-layout")) checkPrinterPlateLayout(switchWindow.get());
            else checkAlpha500ToolArea(switchWindow.get());
            return 0;
        }
        auto* settings = SliceSettingsBridge::instance();
        const auto initialLayerHeight = settings->getSetting("layer_height").toDouble();
        require(initialLayerHeight > 0, "No real active configuration");
        auto* document = DocumentManager::instance();
        auto configs = document->getDBInstancesByType(AppDBTypes::SLICING_CONFIG_DB);
        require(configs.size() == 1, "Missing active slicing DB");
        const auto config = std::dynamic_pointer_cast<GeoPlatform::SlicingConfigDB>(configs.front());
        require(config != nullptr, "Invalid slicing DB");
        TestModelGraphFixture model;
        {
            auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("Floating config model fixture").value();
            model = createTestModelGraph(testModelTriangle(), "Popup real model");
            require(static_cast<bool>(model), "Cannot create real model graph");
            transaction.commit();
        }
        QQmlEngine engine;
        auto switchWindow = PrinterSwitchTestSupport::ensureWindow(engine);
        engine.addImportPath(QStringLiteral(POPUP_IMPORTS));
        QQmlComponent component(&engine, QUrl::fromLocalFile(QStringLiteral(POPUP_QML_ROOT "/components/FloatingPrintConfiguration.qml")));
        require(component.isReady(), qPrintable(component.errorString()));
        QQuickWindow window;
        window.setGeometry(0, 0, 1382, 894);
        auto* bounds = window.contentItem();
        // Model the tab row and reserved command-bar space supplied by the print page.
        QQuickItem titleRowAnchor(bounds);
        titleRowAnchor.setY(64);
        std::unique_ptr<QObject> object(component.beginCreate(engine.rootContext()));
        require(object != nullptr, qPrintable(component.errorString()));
        auto* panel = qobject_cast<QQuickItem*>(object.get());
        require(panel != nullptr, "Panel did not create an Item");
        panel->setParentItem(bounds);
        component.setInitialProperties(panel, {
            {"titleRowAnchor", QVariant::fromValue(&titleRowAnchor)},
            {"leftLimit", 292},
            {"rightLimit", bounds->width() - 16},
            {"bottomLimit", bounds->height() - 92},
            {"workspaceReady", true}
        });
        component.completeCreate();
        require(!component.isError(), qPrintable(component.errorString()));
        QObject::connect(bounds, &QQuickItem::widthChanged, panel, [bounds, panel] {
            panel->setProperty("rightLimit", bounds->width() - 16);
        });
        QObject::connect(bounds, &QQuickItem::heightChanged, panel, [bounds, panel] {
            panel->setProperty("bottomLimit", bounds->height() - 92);
        });
        window.show(); window.requestActivate(); QTest::qWait(200);
        if (presetMarkers) {
            QSignalSpy presetRequests(panel, SIGNAL(presetSaveRequested(QString,int,QString,bool)));
            require(presetRequests.isValid(), "Missing preset request signal");
            click(window, panel, "print.configuration.process", Qt::RightButton);
            require(QTest::qWaitFor([&] {
                const auto* menu = panel->findChild<QObject*>("print.configuration.presetMenu");
                auto* action = find(window.contentItem(), "print.configuration.duplicatePreset");
                return menu && menu->property("opened").toBool() && action && action->isVisible();
            }, 2000), "Clean preset has no Copy action in its menu");
            auto* action = find(window.contentItem(), "print.configuration.duplicatePreset");
            const auto local = QPointF(action->width() / 2, action->height() / 2);
            const auto scene = action->mapToScene(local);
            const auto global = action->mapToGlobal(local);
            // Deliver the named item click as Journal does. The offscreen
            // window's synthetic hit test does not reach this popup item.
            QMouseEvent press(QEvent::MouseButtonPress, local, scene, global,
                              Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease, local, scene, global,
                                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(action, &press);
            QCoreApplication::sendEvent(action, &release);
            require(presetRequests.size() == 1 &&
                    presetRequests.front().at(0).toString() == "process" &&
                    !presetRequests.front().at(2).toString().isEmpty() &&
                    presetRequests.front().at(3).toBool(),
                    "Copy should request duplication of the active process preset");
            edit(window, panel, "print.configuration.editor.layer_height", "0.24");
            require(settings->modifiedSettingKeys().contains("layer_height"),
                    "Process edit did not update the modified settings");
            require(settings->savePreset("process", -1, settings->configurationRevisionToken(),
                        true, "Test Process Copy", false).value("valid").toBool() &&
                    settings->modifiedSettingKeys().isEmpty(),
                    "Saving the edited process preset did not establish a new baseline");

            require(settings->setFilamentSlotCount(2), "Cannot open the two-slot fixture");
            const auto session = settings->openFilamentSlotEditor(1);
            const auto revision = session.value("revision").toString();
            const QString filamentKey = QStringLiteral("filament_max_volumetric_speed");
            const auto original = session.value("settings").toMap().value(filamentKey).toMap().value("value").toDouble();
            require(!revision.isEmpty() && original > 0, "Missing editable filament setting");
            const auto issue = settings->saveFilamentSlotSettings(1, revision, {{filamentKey, original + 1}});
            require(issue.isEmpty(), qPrintable(issue));
            require(settings->savePreset("filament", 1, settings->configurationRevisionToken(),
                        true, "Test Filament Copy", false).value("valid").toBool(),
                    "Cannot save the edited filament preset");

            QQmlComponent machineComponent(&engine,
                QUrl::fromLocalFile(QStringLiteral(POPUP_QML_ROOT "/components/MachineSelectionBar.qml")));
            require(machineComponent.isReady(), qPrintable(machineComponent.errorString()));
            std::unique_ptr<QObject> machineObject(machineComponent.create());
            auto* selector = qobject_cast<QQuickItem*>(machineObject.get());
            require(selector, qPrintable(machineComponent.errorString()));
            selector->setParentItem(window.contentItem());
            selector->setPosition(QPointF(12, 12));
            selector->setSize(QSizeF(300, 64));
            const auto visibleNozzleCombo = [&] {
                auto* combo = find(window.contentItem(), "machineNozzleCombo");
                return combo && combo->isVisible() ? combo : nullptr;
            };
            click(window, selector, "machineSelectorButton");
            require(QTest::qWaitFor([&] { return visibleNozzleCombo() != nullptr; }, 2000),
                    "Cannot open the quick nozzle selector");
            const auto nozzleCount = visibleNozzleCombo()->property("count").toInt();
            const auto nozzleName = visibleNozzleCombo()->property("currentText").toString();
            require(nozzleCount > 0 && !nozzleName.isEmpty(), "No nozzle is selected before saving a printer copy");
            require(QMetaObject::invokeMethod(selector, "closePopup"), "Cannot close the quick machine selector");
            require(QTest::qWaitFor([&] { return visibleNozzleCombo() == nullptr; }, 2000),
                    "The quick machine selector did not close");

            const QString printerCopy = QStringLiteral("Test Printer Copy");
            require(settings->savePreset("printer", -1, settings->configurationRevisionToken(),
                        true, printerCopy, false).value("valid").toBool(), "Cannot copy the printer preset");
            auto* printerChooser = find(panel, "print.configuration.machine");
            require(printerChooser && printerChooser->property("displayText").toString() == printerCopy,
                    "The copy is not selected in the printer preset chooser");
            click(window, selector, "machineSelectorButton");
            require(QTest::qWaitFor([&] { return visibleNozzleCombo() != nullptr; }, 2000),
                    "Cannot reopen the quick nozzle selector after copying the printer preset");
            require(visibleNozzleCombo()->property("count").toInt() == nozzleCount,
                    "A printer preset copy added a physical nozzle choice");
            require(visibleNozzleCombo()->property("currentText").toString() == nozzleName &&
                        !selector->property("draftMachineChanged").toBool(),
                    "The active printer preset copy changed the selected physical nozzle");
            std::cout << "Preset copies and physical nozzle selection passed\n";
            return 0;
        }
        PrinterSwitchTestSupport::observeDecisions(&window,
            [settings](const QVariantMap&) { PrinterSwitchTestSupport::resolvePrinterSwitch(QStringLiteral("discard")); });
        const auto verifyRejectedSetting = [&] {
            // Use the production full editor: a genuinely invalid switch edit must
            // restore its checked state without a revision change or a schema reload.
            require(PrinterSwitchTestSupport::selectMachine("CFSYS Alpha500 Printer", "0.4"), "Cannot activate rejection fixture");
            waitForMachine(settings, "CFSYS Alpha500 Printer");
            settings->setSetting("toolchange_z_lift", 10.0);
            settings->markCurrentAsSliced();
            const auto rejectedBefore = GeoPlatform::SlicingBackend::instance().configSnapshot();
            require(rejectedBefore && rejectedBefore->value("toolchange_z_lift") == "10" &&
                        rejectedBefore->value("manual_filament_change") == "0", "Invalid rejection fixture state");
            panel->setVisible(false);
            QQmlComponent fullEditor(&engine, QUrl::fromLocalFile(QStringLiteral(POPUP_QML_ROOT "/components/SlicingSettingsContent.qml")));
            require(fullEditor.isReady(), qPrintable(fullEditor.errorString()));
            std::unique_ptr<QObject> fullObject(fullEditor.create());
            auto* full = qobject_cast<QQuickItem*>(fullObject.get());
            require(full != nullptr, "Full parameter editor did not load");
            full->setParentItem(window.contentItem());
            full->setSize(QSizeF(1000, 700));
            full->setProperty("embedded", true);
            full->setProperty("showAdvancedMode", true);
            full->setProperty("searchText", "manual_filament_change");
            const QString rejectedName = QStringLiteral("sliceSettingSearchEditor_manual_filament_change");
            require(QTest::qWaitFor([&] { return find(full, rejectedName) != nullptr; }, 2000),
                    "Manual-change search did not expose the actual switch");
            auto* rejectedControl = find(full, rejectedName);
            require(!rejectedControl->property("checked").toBool(), "Switch did not reflect the accepted false value");
            QSignalSpy warnings(settings, &SliceSettingsBridge::settingRejected);
            bool notificationReadBack = false;
            const auto observer = QObject::connect(settings, &SliceSettingsBridge::settingRejected,
                full, [&](const QString&, const QString&) {
                    notificationReadBack = !settings->getSetting("manual_filament_change").toBool();
                });
            click(window, full, rejectedName);
            require(QTest::qWaitFor([&] { return warnings.size() == 1; }, 1000), "Rejected edit did not notify the user");
            require(!rejectedControl->property("checked").toBool() && notificationReadBack,
                    "Rejected switch retained the requested value or notified while holding the settings lock");
            require(!warnings.front().at(1).toString().isEmpty(), "Rejection notification omitted the reason");
            require(GeoPlatform::SlicingBackend::instance().configSnapshot()->values() == rejectedBefore->values() &&
                        !settings->hasPendingReslice() && settings->configurationError().isEmpty(),
                    "Rejected edit changed accepted configuration, invalidated slicing, or disabled valid configuration");
            QObject::disconnect(observer);
            std::cout << "Rejected native switch restored its value and reported a reason without configuration mutation\n";
        };
        edit(window, panel, "print.configuration.editor.layer_height", "0.12");
        QTest::qWait(30);
        require(std::abs(settings->getSetting("layer_height").toDouble()-.12)<1e-6,
                "Native parameter editor did not write active library configuration");
        // SlicingConfigDB's historical LayerHeight is not the slicer's source.
        // Exercise the same immutable snapshot captured by the slice session.
        const auto captured = GeoPlatform::SlicingBackend::instance().configSnapshot();
        require(captured && captured->value("layer_height") == "0.12",
                "Native parameter editor did not update captured slicer configuration");
        require(settings->modifiedSettingKeys().contains("layer_height"),
                "Modified field is not reported by the real preset state");
        require(settings->hasPendingReslice(), "Parameter edit did not invalidate slicing output");
        settings->markCurrentAsSliced();
        require(!settings->hasPendingReslice() && settings->modifiedSettingKeys().contains("layer_height"),
                "Slicing incorrectly cleared unsaved process preset edits");
        require(config->getActiveRevision() == GeoPlatform::SlicingBackend::instance().configurationRevision(),
                "Parameter edit left the publication input revision stale");
        require(settings->setFilamentColor(0, QColor("#33aabb")), "Cannot change actual filament color");
        require(settings->modifiedSettingKeys().contains("layer_height"), "Material change lost the process modification baseline");
        const auto colorBeforeReset = GeoPlatform::SlicingBackend::instance().configSnapshot()->value("filament_colour");
        click(window, panel, "print.configuration.reset");
        require(settings->modifiedSettingKeys().isEmpty() &&
                std::abs(settings->getSetting("layer_height").toDouble()-initialLayerHeight)<1e-6,
                qPrintable(QString("Restore did not reactivate the selected preset baseline: initial=%1 actual=%2 modified=%3")
                    .arg(initialLayerHeight).arg(settings->getSetting("layer_height").toDouble())
                    .arg(settings->modifiedSettingKeys().join(','))));
        require(GeoPlatform::SlicingBackend::instance().configSnapshot()->value("filament_colour") == colorBeforeReset,
                "Restoring process edits changed filament color");
        QTest::qWait(30);
        require(find(panel, "print.configuration.editor.layer_height")->property("text").toString() == QString::number(initialLayerHeight, 'f', 2),
                "Restoring process edits left a stale numeric input");
        edit(window, panel, "print.configuration.search", "layer_height");
        const auto visibleLayerHeightSearchResult = [&] {
            const auto* item = find(panel, "print.configuration.sliceSettingSearchEditor_layer_height");
            return item && item->isVisible();
        };
        require(QTest::qWaitFor(visibleLayerHeightSearchResult, 2000),
                "Exact parameter search did not expose the actual editor");
        edit(window, panel, "print.configuration.search", "fiber_width");
        require(QTest::qWaitFor([&] { return !visibleLayerHeightSearchResult(); }, 2000),
                "Changed parameter search did not replace the previous result");
        require(!find(panel, "print.configuration.sliceSettingSearchEditor_fiber_width"),
                "Ordinary-machine search exposed a continuous-fiber editor");
        require(PrinterSwitchTestSupport::selectMachine("CFSYS Alpha500 Printer", "0.4"), "Cannot activate actual continuous-fiber machine");
        waitForMachine(settings, "CFSYS Alpha500 Printer");
        require(panel->property("fiberCapable").toBool(), "Fiber machine did not expose its process category");
        const QString addSlot = QStringLiteral("print.configuration.filaments.add");
        const QString removeSlot = QStringLiteral("print.configuration.filaments.remove");
        require(settings->filamentSlots().size() == 2 && !find(panel, removeSlot)->isVisible(),
                "Alpha500 should start with one required slot per physical tool");
        click(window, panel, addSlot);
        click(window, panel, addSlot);
        require(settings->filamentSlots().size() == 4 && find(panel, removeSlot)->isVisible(),
                "Sidebar add did not expose the extra material slots");
        const auto readSlot = [&](int slot, const QString& key) {
            return settings->filamentSlotSettings(slot).value(key).toMap();
        };
        const QString flowKey = QStringLiteral("filament_flow_ratio");
        const auto initialSlotFlow = readSlot(0, flowKey).value("value").toDouble();
        const auto fiberFlow = readSlot(1, flowKey).value("value");
        const auto siblingFlow = readSlot(2, flowKey).value("value");
        const auto revision = settings->configurationRevisionToken();
        require(readSlot(0, flowKey).value("editable").toBool() &&
                    !readSlot(0, "filament_colour").value("editable").toBool() &&
                    readSlot(0, "filament_fiber_feed_correction").isEmpty() &&
                    readSlot(1, "filament_fiber_feed_correction").value("available").toBool(),
                "Slot editor did not distinguish palette fields and process applicability");
        require(!settings->saveFilamentSlotSettings(0, revision,
                    {{flowKey, initialSlotFlow + .01}, {"nozzle_temperature", -1.0}}).isEmpty() &&
                    readSlot(0, flowKey).value("value").toDouble() == initialSlotFlow &&
                    settings->configurationRevisionToken() == revision,
                "Rejected material patch changed the configuration");
        require(settings->saveFilamentSlotSettings(0, revision, {{flowKey, initialSlotFlow + .01}}).isEmpty() &&
                    std::abs(readSlot(0, flowKey).value("value").toDouble() - initialSlotFlow - .01) < 1e-7 &&
                    readSlot(1, flowKey).value("value") == fiberFlow &&
                    readSlot(2, flowKey).value("value") == siblingFlow,
                "Saving one material did not isolate its value from the other slots");
        require(!settings->saveFilamentSlotSettings(2, revision, {{flowKey, initialSlotFlow + .02}}).isEmpty() &&
                    readSlot(2, flowKey).value("value") == siblingFlow,
                "A stale editor save changed another slot");
        require(settings->saveFilamentSlotSettings(0, settings->configurationRevisionToken(),
                    {{flowKey, initialSlotFlow}}).isEmpty(), "Could not restore the slot fixture value");
        require(settings->setFilamentColor(3, QColor("#419063")), "Cannot color retained slot");
        {
            auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("Assign retained material").value();
            model.object->setDefaultFilamentSlot(4);
            transaction.commit();
        }
        require(settings->removeFilamentSlot(2), "Cannot remove the middle base-material slot");
        const auto afterRemoval = settings->filamentSlots();
        require(afterRemoval.size() == 3 && afterRemoval[1].toMap().value("physicalToolIndex").toInt() == 1 &&
                    afterRemoval[2].toMap().value("color").value<QColor>() == QColor("#419063") &&
                    model.object->getDefaultFilamentSlot() == 3,
                "Removing a middle slot changed a retained material, its owner, or its model assignment");
        require(!settings->removeFilamentSlot(1), "Removed the required continuous-fiber slot");
        click(window, panel, removeSlot);
        require(settings->filamentSlots().size() == 2 && !find(panel, removeSlot)->isVisible() &&
                    model.object->getDefaultFilamentSlot() == 1,
                "Sidebar remove did not restore the minimum or rebind the deleted material");
        require(settings->filamentSlotSettings(1).contains("filament_max_volumetric_speed"),
                "The live filament inspector cannot read the selected slot's parameter values");
        const auto fiberBefore = GeoPlatform::SlicingBackend::instance().configSnapshot();
        require(GeoPlatform::SlicingBackend::instance().configSnapshot()->values() == fiberBefore->values(),
                "Browsing complete fiber parameter categories changed the slicing configuration");
        require(PrinterSwitchTestSupport::selectMachine("P3", "0.4"), "Cannot activate P3");
        waitForMachine(settings, "P3");
        const auto repeatRevision = GeoPlatform::SlicingBackend::instance().configurationRevision();
        const auto repeat = ActionManager::getInstance()->invokeActionWithReceipt("printer.switch",
            {{"modelId", "P3"}, {"variantId", "0.4"}});
        require(repeat.value("success").toBool() && !repeat.value("pending").toBool() &&
                    !repeat.value("result").toMap().value("changed").toBool() &&
                    GeoPlatform::SlicingBackend::instance().configurationRevision() == repeatRevision,
                "Repeated machine selection changed the committed configuration or stayed pending");
        require(panel->property("fiberCapable").toBool(), "Mixed-capability P3 tools hid the fiber settings");
        for (int tool = 0; tool < 6; ++tool) {
            require(settings->selectFilamentPresetForSlot(tool, "CFSYS CCF"),
                    "P3 rejected CCF on an interchangeable tool");
            QCoreApplication::processEvents();
            const auto materialSlots = settings->filamentSlots();
            require(materialSlots.size() == 6, "Selecting CCF changed P3 tool count");
            const auto slot = materialSlots[tool].toMap();
            require(slot.value("processType").toString() == "continuous_fiber" &&
                    slot.value("physicalToolIndex").toInt() == tool,
                    "CCF selection lost its process type or physical tool mapping");
            const auto filaments = config->getFilaments();
            require(filaments.size() == 6 && filaments[tool].presetId == "CFSYS CCF",
                    "P3 CCF selection did not update the real slicing DB");
            require(settings->selectFilamentPresetForSlot(tool, "CFSYS PLA"),
                    "P3 could not switch a fiber tool back to plastic");
            require(settings->filamentSlots()[tool].toMap().value("processType").toString() == "thermoplastic" &&
                    config->getFilaments()[tool].presetId == "CFSYS PLA",
                    "Changing back to plastic left a stale fiber role or DB material");
        }
        // Exercise the full material editor rather than the compact process panel.
        QQmlComponent materialComponent(&engine, QUrl::fromLocalFile(QStringLiteral(POPUP_QML_ROOT "/components/SlicingSettingsContent.qml")));
        require(materialComponent.isReady(), qPrintable(materialComponent.errorString()));
        std::unique_ptr<QObject> materialObject(materialComponent.createWithInitialProperties({
            {"embedded", true}, {"workspaceIndex", 1}}));
        auto* materials = qobject_cast<QQuickItem*>(materialObject.get());
        require(materials != nullptr, qPrintable(materialComponent.errorString()));
        panel->setVisible(false);
        materials->setParentItem(window.contentItem());
        materials->setPosition(QPointF(8, 8));
        materials->setHeight(650);
        materials->setProperty("workspaceIndex", 1);
        materials->setWidth(780);
        QTest::qWait(60);
        const auto colorBeforeCancel = GeoPlatform::SlicingBackend::instance().configSnapshot()->value("filament_colour");
        click(window, materials, "filamentColorButton_1");
        QTest::qWait(30);
        QTest::keyClick(&window, Qt::Key_Escape);
        QTest::qWait(30);
        require(GeoPlatform::SlicingBackend::instance().configSnapshot()->value("filament_colour") == colorBeforeCancel,
                "Canceling the color picker changed filament colors");
        require(!find(materials, "restoreCurrentPresetButton")->isVisible(),
                "The material page must not offer an ambiguous all-presets reset");
        const auto originalFlow = settings->getSetting("filament_max_volumetric_speed").toString().split(',');
        require(originalFlow.size() == 6, "P3 flow values do not match its six slots");
        auto editedFlow = originalFlow;
        editedFlow[4] = QString::number(originalFlow[4].toDouble() + 3);
        editedFlow[5] = QString::number(originalFlow[5].toDouble() + 4);
        settings->setSetting("filament_max_volumetric_speed", editedFlow.join(','));
        require(settings->getSetting("filament_max_volumetric_speed").toString().split(',')[5] == editedFlow[5],
                "Cannot edit two material presets before rollback");
        click(window, materials, "restoreFilamentPresetButton_5");
        require(!find(materials, "restoreFilamentPresetButton_5")->isEnabled(),
                "Restored material must not offer a no-op rollback");
        const auto nativeAfterRestore = *GeoPlatform::SlicingBackend::instance().activeConfigView();
        require(settings->filamentSlots()[4].toMap().value("presetModified").toBool() == nativeAfterRestore.filament_slots[4].preset_modified,
                "Material restore state is not projected from the library");
        const auto restoredFlow = settings->getSetting("filament_max_volumetric_speed").toString().split(',');
        require(restoredFlow[4] == originalFlow[4] && restoredFlow[5] == editedFlow[5],
                "The material card reset changed another preset or failed to restore its own");
        materials->setProperty("workspaceIndex", 0);
        const auto originalSpeed = settings->getSetting("outer_wall_speed");
        settings->setSetting("outer_wall_speed", 97.0);
        require(settings->getSetting("outer_wall_speed").toDouble() == 97.0, "Cannot edit process before reset");
        require(settings->modifiedSettingKeys().contains("outer_wall_speed"), "Native process dirty state was not projected");
        click(window, materials, "restoreCurrentPresetButton");
        require(settings->getSetting("outer_wall_speed") == originalSpeed,
                "Full editor restore button did not restore the actual process preset");
        require(!find(materials, "restoreCurrentPresetButton")->isEnabled(),
                "Restored process must not offer a no-op rollback");
        require(GeoPlatform::SlicingBackend::instance().configSnapshot()->value("filament_colour") == colorBeforeCancel,
                "Full editor process restore changed project colors");
        materials->setVisible(false);
        panel->setVisible(true);
        verifyRejectedSetting();
        std::cout << "Configuration edit, slicing snapshot, restore and rejection passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
} // namespace configuration

namespace plates {
namespace {
void check(bool ok, const QString& message) {
    if (!ok) throw std::runtime_error(message.toStdString());
}
void write(const QString& path, const QString& text) {
    QFile file(path);
    check(file.open(QIODevice::WriteOnly), path);
    file.write(text.toUtf8());
}

class SupportReplayPick final : public GeoPlatform::Rendering::IRenderPickCapability {
public:
    DBInstanceID view;
    std::vector<std::uint64_t> requests;
    GeoPlatform::Rendering::PickFeatures capabilities() const noexcept override {
        using namespace GeoPlatform::Rendering;
        return pickFeature(PickFeature::Object) | pickFeature(PickFeature::Surface) | pickFeature(PickFeature::Primitive);
    }
    void requestPick(const GeoPlatform::Rendering::RenderPickRequest& request) override { requests.push_back(request.requestId); }
    void cancelPick(std::uint64_t) override {}
    void complete(std::uint64_t id, const PickResult& payload) {
        using namespace GeoPlatform::Rendering;
        emit pickCompleted({id, view, payload.objectId.isValid() ? PickStatus::Hit : PickStatus::Miss, payload});
        QCoreApplication::sendPostedEvents(&renderPickService(), QEvent::MetaCall);
    }
};

void checkManualSupportPlateReplay(bool highPoly) {
    using namespace GeoPlatform;
    using namespace GeoPlatform::Rendering;
    using Access = ManualSupportPlateReplayTestAccess;
    auto* document = DocumentManager::instance();
    auto* history = document->getUndoRedoManager();
    registerSharedActionHandler<ProjectControlHandler>({"plate.move_to_front"});
    GeoPlatform::DBRelations::registerModule();
    const auto makeBed = [](float left, float width) {
        const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
        definition->setWidth(width);
        const auto bed = trans::TransDB::create<PrintBedDB>();
        bed->setTemplateDBId(definition->getDBInstanceID());
        bed->setPosition({left, 0, 0});
        return bed;
    };
    const auto first = makeBed(0, 60);
    const auto target = makeBed(80, 110);
    ModelGraphUtil::InstanceCreateInfo modelInfo;
    modelInfo.printBedId = target->getDBInstanceID();
    modelInfo.transform.setPosition({80, 0, 0});
    const auto model = ModelGraphUtil::createSinglePartObject({"Support source"},
        std::vector<GeomTriangle>{{{10,10,20},{230,10,20},{10,170,20}}}, modelInfo);
    check(bool(model) && model.instance, "Create support source triangle");
    const auto higherGeometry = ModelGraphUtil::createSinglePartObject({"Higher geometry"},
        std::vector<GeomTriangle>{{{27,36,35},{64,36,35},{27,68,35}}});
    check(bool(higherGeometry), "Create higher triangle source");
    ModelGraphUtil::PartCreateInfo part;
    part.name = "Visible higher modifier";
    const auto higherMesh = higherGeometry.parts[0]->geometry()->read();
    part.geometry = vtkSmartPointer<vtkPolyData>::New();
    part.geometry->ShallowCopy(const_cast<vtkPolyData*>(&higherMesh.polyData()));
    part.role = ModelPartRole::ParameterModifier;
    part.orderIndex = 1;
    const auto higherPart = ModelGraphUtil::addPart(model.object->getDBInstanceID(), std::move(part));
    check(bool(higherPart), "Add same-model occluder");
    if (highPoly) {
        constexpr int divisions = 224;
        auto points = vtkSmartPointer<vtkPoints>::New();
        auto cells = vtkSmartPointer<vtkCellArray>::New();
        for (int row = 0; row <= divisions; ++row)
            for (int column = 0; column <= divisions; ++column)
                points->InsertNextPoint((column + 1) * 0.75, (row + 1) * 0.75, 2);
        for (int row = 0; row < divisions; ++row) {
            for (int column = 0; column < divisions; ++column) {
                const vtkIdType root = row * (divisions + 1) + column;
                const vtkIdType firstTriangle[] = {root, root + 1, root + divisions + 2};
                const vtkIdType secondTriangle[] = {root, root + divisions + 2, root + divisions + 1};
                cells->InsertNextCell(3, firstTriangle);
                cells->InsertNextCell(3, secondTriangle);
            }
        }
        ModelGraphUtil::PartCreateInfo densePart;
        densePart.name = "Dense lower printable part";
        densePart.geometry = vtkSmartPointer<vtkPolyData>::New();
        densePart.geometry->SetPoints(points);
        densePart.geometry->SetPolys(cells);
        densePart.orderIndex = 2;
        check(bool(ModelGraphUtil::addPart(model.object->getDBInstanceID(), std::move(densePart))),
              "Add 100352-triangle part to the active support source");
        std::cout << "Active model fixture has " << cells->GetNumberOfCells() + 2 << " facets\n";
    }
    ModelGraphUtil::InstanceCreateInfo otherInfo;
    otherInfo.printBedId = first->getDBInstanceID();
    const auto other = ModelGraphUtil::createSinglePartObject({"Other visible instance"},
        std::vector<GeomTriangle>{{{5,39,38},{31,39,38},{5,65,38}}}, otherInfo);
    check(bool(other) && other.instance, "Create other-model occluder");

    const auto view = trans::TransDB::create<WindowDB>();
    const auto camera = trans::TransDB::create<CameraDB>();
    document->registerDBInstance(view, AppDBTypes::WINDOW_DB);
    camera->setOrbitMode(false);
    camera->setPosition({140, 61, 250});
    camera->setTarget({140, 61, 0});
    camera->setUpVector({0, 1, 0});
    camera->setProjectionTypeEnum(CameraDB::ProjectionType::ORTHOGRAPHIC);
    camera->setOrthographicSize(125);
    check(view->bindCameraId(camera->getDBInstanceID()), "Bind fixed support fixture camera");
    view->updateActiveCamera();
    view->getCoordinateSystem()->setLogicalViewportSize({1000, 800});
    auto pick = std::make_shared<SupportReplayPick>();
    pick->view = view->getDBInstanceID();
    TestPickViewport::Attachment attachment;
    attachment.viewId = pick->view;
    attachment.role = RendererRole::Prepare;
    attachment.generation = 1;
    attachment.logicalSize = QSizeF(1000, 800);
    attachment.pickCapability = pick;
    TestPickViewport::attach(attachment);
    const auto detach = qScopeGuard([&] { TestPickViewport::detach(pick->view, 1); });
    const auto position = [&](float x, float y) {
        const auto point = view->getCoordinateSystem()->worldToScreen({x, y, 20});
        return QPoint(qRound(point.x), qRound(point.y));
    };
    const auto cpuHit = [&](const QPoint& point, bool onlyTarget = false) {
        std::vector<DBInstanceID> candidates{model.instance->getDBInstanceID()};
        if (!onlyTarget) candidates.push_back(other.instance->getDBInstanceID());
        const auto hit = interactionPickService().pickCpuForView(pick->view, point, PickDetail::Primitive, &candidates);
        check(hit.status == PickStatus::Hit, "Fixture has no CPU hit at chosen interior point");
        return hit.payload;
    };

    history->clear();
    const auto moved = ActionManager::getInstance()->invokeActionWithReceipt("plate.move_to_front",
        {{"printBedId", target->getDBInstanceID().toQString()}});
    check(moved.value("result").toMap().value("moved").toBool(), "Move target before active support test");
    ActionManager::getInstance()->setEnvironment("slicing");
    ManualSupportHandler handler;
    const auto exit = qScopeGuard([&] { handler.onExit(); });
    auto context = std::make_shared<ActionContext>();
    context->setActionCode("support.manual.enter");
    context->setParam("modelId", model.instance->getDBInstanceID().toQString());
    context->setParam("overhangThresholdDeg", 45);
    context->setParam("clipToOverhang", false);
    context->setParam("switchEnvironment", false);
    handler.onEnter(context);
    check(!context->hasError(), "Enter production manual support session: " + context->getError());
    const auto support = ManualSupportRelations::findForModel(model.instance->getDBInstanceID());
    check(bool(support), "Registered support in active session");
    auto& input = static_cast<IActionHandlerBase&>(handler);
    const auto event = [&](QEvent::Type type, const QPoint& point, bool held = false) {
        const QPointF pos(point);
        QMouseEvent mouse(type, pos, pos, pos, type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
            type == QEvent::MouseButtonRelease || (!held && type == QEvent::MouseMove) ? Qt::NoButton : Qt::LeftButton,
            Qt::NoModifier);
        const MouseInputEvent data{std::uint64_t(pick->view.getValue()), &mouse};
        if (type == QEvent::MouseButtonPress) return input.onMousePressEvent(data);
        if (type == QEvent::MouseButtonRelease) return input.onMouseReleaseEvent(data);
        return input.onMouseMoveEvent(data);
    };
    const auto hovered = position(122, 44);
    const auto oldHit = cpuHit(hovered);
    check(oldHit.partId == model.parts[0]->getDBInstanceID(), "Preview cache fixture starts on lower facet");
    event(QEvent::MouseMove, hovered);
    const auto oldPreview = pick->requests.back();
    pick->complete(oldPreview, oldHit);
    check(Access::previewCache(handler) == oldPreview, "Prewarm completed ToolPreview");
    const auto prior = Access::selection(handler);
    const auto before = support->getSelectionStateBlob();
    const auto revision = support->getRevision();
    check(event(QEvent::MouseButtonPress, hovered) && Access::down(handler), "Press reused original preview cache");
    const auto sampled = position(129, 44);
    event(QEvent::MouseMove, sampled, true);
    const auto oldStroke = pick->requests.back();
    const auto sampledHit = cpuHit(sampled);
    pick->complete(oldStroke, sampledHit);
    check(Access::strokeCache(handler) == oldStroke && Access::beforeStroke(handler) == prior &&
          Access::selection(handler) != prior, "Half stroke and completed ToolStroke cache were not established");
    event(QEvent::MouseButtonRelease, hovered);
    const auto lateRelease = pick->requests.back();
    check(lateRelease != oldStroke, "Half stroke remained open waiting for Release Pick");
    const auto oldComputation = Access::computation(handler);
    history->undo();
    check(Access::verified(handler) && !Access::down(handler) && Access::selection(handler) == prior &&
          Access::previewCache(handler) == 0 && Access::strokeCache(handler) == 0 &&
          history->redoDescription() == "Move Print Plate to Front" &&
          support->getSelectionStateBlob() == before && support->getRevision() == revision,
          "Undo did not cancel the half stroke without writing history or blob");
    pick->complete(lateRelease, oldHit);
    pick->complete(oldStroke, sampledHit);
    pick->complete(oldPreview, oldHit);
    Access::deliver(handler, oldComputation);
    check(Access::selection(handler) == prior && support->getRevision() == revision && history->canRedo(),
          "Old callbacks or generation changed the cancelled stroke");

    const auto currentOccluder = cpuHit(hovered);
    check(currentOccluder.objectId == oldHit.objectId && currentOccluder.partId == higherPart->getDBInstanceID(),
          "Live CPU nearest hit did not detect higher part of the same model");
    const auto oldPointInCurrentPart = *oldHit.worldPosition - model.instance->getPosition();
    const auto currentFacet = model.parts[0]->intersectPartLocalRay(
        oldPointInCurrentPart + Vector3{0, 0, 10}, {0, 0, -1}, 20);
    check(currentFacet && currentFacet->primitiveIndex == oldHit.primitiveIndex,
          "Old world point no longer overlaps the same target facet");
    check(handler.applySettingsCommand({{"paintMode", "erase"}}), "Use empty selection to test old same-pixel release");
    const auto clearPixel = position(101, 50);
    event(QEvent::MouseMove, clearPixel);
    pick->complete(pick->requests.back(), cpuHit(clearPixel));
    const auto countBeforeCachedPress = pick->requests.size();
    check(event(QEvent::MouseButtonPress, clearPixel) && Access::down(handler) &&
          pick->requests.size() == countBeforeCachedPress, "Fresh preview did not start the second stroke");
    const auto untrustedCache = interactionPickService().cachedForView(pick->view, PickChannel::ToolStroke,
        PickDetail::Primitive, sampled);
    check(untrustedCache && untrustedCache->requestId == oldStroke, "Old ToolStroke snapshot was not retained by the service");
    event(QEvent::MouseButtonRelease, sampled);
    check(pick->requests.size() == countBeforeCachedPress + 1, "Same-pixel release re-used a snapshot from before Undo");
    pick->complete(pick->requests.back(), sampledHit);
    check(!Access::down(handler) && !Access::hasPickFeedback(handler) &&
          support->getRevision() == revision && history->canRedo(),
          "Rejected release retained old pick feedback or modified the registered stroke");

    const auto requestCount = pick->requests.size();
    check(event(QEvent::MouseButtonPress, hovered) && pick->requests.size() == requestCount + 1,
          "Same-pixel press re-used a snapshot from before Undo");
    pick->complete(pick->requests.back(), oldHit);
    check(!Access::down(handler) && Access::selection(handler) == prior && !Access::strokeCache(handler) &&
          !Access::hasPickFeedback(handler),
          "Current request accepted a stale frame hidden by a higher part");
    const auto pressWaiting = position(111, 61);
    const auto oldPressHit = cpuHit(pressWaiting);
    check(event(QEvent::MouseButtonPress, pressWaiting) && !Access::down(handler), "Queue old Press before Redo");
    const auto oldPress = pick->requests.back();
    history->redo();
    pick->complete(oldPress, oldPressHit);
    check(history->undoDescription() == "Move Print Plate to Front" && !history->canRedo() &&
          Access::verified(handler) && !Access::down(handler) && support->getRevision() == revision,
          "Redo could not replay the cancelled move or consumed the old Press");
    check(handler.applySettingsCommand({{"paintMode", "enforce"}}), "Restore selection paint mode");
    const auto otherPixel = position(143, 45);
    const auto unobscuredSubject = cpuHit(otherPixel, true);
    check(cpuHit(otherPixel).objectId == other.instance->getDBInstanceID(),
          "Live CPU nearest hit did not detect the other visible model");
    event(QEvent::MouseButtonPress, otherPixel);
    pick->complete(pick->requests.back(), unobscuredSubject);
    check(!Access::down(handler) && !Access::strokeCache(handler) && Access::selection(handler) == prior &&
          !Access::hasPickFeedback(handler),
          "Old hit was accepted through another visible model");

    const auto good = position(101, 45);
    auto staleWorld = cpuHit(good);
    const auto expectedWorld = *staleWorld.worldPosition;
    staleWorld.worldPosition->z -= 7.f;
    event(QEvent::MouseButtonPress, good);
    pick->complete(pick->requests.back(), staleWorld);
    check(Access::down(handler) && Access::acceptedPoint(handler) == expectedWorld,
          "Unobstructed matching facet did not use the current CPU world coordinate");
    const auto previousRequests = pick->requests.size();
    event(QEvent::MouseButtonRelease, good);
    check(pick->requests.size() == previousRequests, "Current accepted same-pixel release did not reuse confirmed ToolStroke");
    check(support->getRevision() == revision + 1 && history->undoDescription() == "Manual Support Stroke",
          "New verified stroke did not persist independently of the move");
    if (!highPoly) {
        check(QTest::qWaitFor([&] {
            return support->hasGeneratedGeometry() && !TaskStateNotifier::instance()->isBusy();
        }, 5000), "New valid stroke did not generate the support mesh");
        const auto generated = support->getGeneratedGeometry();
        const auto firstExport = ToolpathHandlerTestAccess::exportSupport(model.instance->getDBInstanceID());
        const auto cleanFirst = qScopeGuard([&] { if (!firstExport.isEmpty()) QFile::remove(firstExport); });
        check(!firstExport.isEmpty(), "Export original generated support STL");
        const auto movedBack = ActionManager::getInstance()->invokeActionWithReceipt("plate.move_to_front",
            {{"printBedId", first->getDBInstanceID().toQString()}});
        check(movedBack.value("result").toMap().value("moved").toBool(), "Shift the generated mesh to a nonfirst plate");
        QCoreApplication::processEvents();
        check(support->getGeneratedGeometry() == generated && support->getPosition().x == 80,
              "Repositioning changed the generated cache instead of its Actor transform");
        const auto secondExport = ToolpathHandlerTestAccess::exportSupport(model.instance->getDBInstanceID());
        const auto cleanSecond = qScopeGuard([&] { if (!secondExport.isEmpty()) QFile::remove(secondExport); });
        check(!secondExport.isEmpty(), "Export shifted generated support STL");
        const auto readSTL = [](const QString& path) {
            auto reader = vtkSmartPointer<vtkSTLReader>::New();
            reader->SetFileName(QFile::encodeName(path).constData());
            reader->Update();
            const auto* bounds = reader->GetOutput()->GetBounds();
            return std::pair(reader->GetOutput()->GetNumberOfPolys(),
                             std::array{bounds[0], bounds[1], bounds[2], bounds[3], bounds[4], bounds[5]});
        };
        const auto stl = readSTL(firstExport);
        check(stl.first > 0 && stl == readSTL(secondExport) && stl.second[0] < 110,
              "Support STL exported scene offsets after the source plate moved");
        std::cout << "Generated support STL cells=" << stl.first << " local x bounds=" << stl.second[0]
                  << "," << stl.second[1] << " after +80 mm Actor shift\n";
    }
    std::cout << "Active support half stroke, completed caches, stale callbacks, both occluders and current facet passed\n";
}

std::shared_ptr<GeoPlatform::SliceOutputRecord> makePlateSourceOutput(
    const std::shared_ptr<PrintBedDB>& bed, const std::shared_ptr<ModelInstanceDB>& instance,
    const QString& path) {
    using namespace GeoPlatform;
    write(path, QStringLiteral("G90\nG1 X40 E2 F600\n"));
    auto output = std::make_shared<SliceOutputRecord>();
    output->setArtifacts(path, true, {}, false);
    output->sourceScope = ToolpathPreviewSourceScope::Plate;
    output->printBedId = bed->getDBInstanceID();
    output->sourceModelIds = {instance->getDBInstanceID()};
    const auto offset = PrintBedPlacementUtil::sceneOffset(*bed);
    output->sourceBedOffset = std::array<double, 3>{offset.x, offset.y, offset.z};
    const auto local = PrintBedPlacementUtil::instancePlateMatrix(*instance);
    SliceOutputRecord::SourceTransform source{instance->getDBInstanceID(), {}};
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col) source.matrix[row * 4 + col] = local(row, col);
    output->sourceTransforms = {source};
    return output;
}

void checkPreviewPlates(const QTemporaryDir& fixture) {
    using namespace GeoPlatform;
    using namespace GeoPlatform::Rendering;
    auto* document = DocumentManager::instance();
    auto* bridge = SlicingPreviewBridge::instance();
    GeoPlatform::DBRelations::registerModule();
    const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
    definition->setWidth(200);
    definition->setHeight(200);
    const auto config = SlicingConfigDB::createDefault();
    config->setActiveRevision(42);
    const auto makePlate = [&](float offset, float size) {
        auto bed = trans::TransDB::create<PrintBedDB>();
        bed->setTemplateDBId(definition->getDBInstanceID());
        bed->setPosition({offset, 0, 0});
        ModelGraphUtil::InstanceCreateInfo info;
        info.printBedId = bed->getDBInstanceID();
        info.transform.setPosition({offset + 100, 100, 0});
        const Vector3 p{}, q{size,0,0}, r{0,size,0}, s{0,0,size};
        auto graph = ModelGraphUtil::createSinglePartObject(
            {"Preview fixture"}, std::vector<GeomTriangle>{{p,r,q},{p,q,s},{q,r,s},{r,p,s}}, info);
        check(bool(graph), "Create a distinct model on each print bed");
        return std::make_pair(bed, graph.instance);
    };
    const auto [bedA, modelA] = makePlate(0, 10);
    const auto [bedB, modelB] = makePlate(240, 20);
    const auto idA = bedA->getDBInstanceID();
    const auto idB = bedB->getDBInstanceID();
    config->setActivePrintBedDBId(idA);

    const auto view = WindowDB::createForQmlItem("print.viewport.slicing.renderer", QSize(1200, 800));
    const auto viewId = document->registerDBInstance(view, AppDBTypes::WINDOW_DB).getValue();
    const auto drain = [&] {
        document->flushPendingChanges();
        QCoreApplication::sendPostedEvents(bridge, QEvent::MetaCall);
    };
    const auto select = [&](DBInstanceID id) {
        auto action = std::make_shared<ActionContext>();
        action->setActionCode("plate.activate");
        action->setParam("printBedId", id.toQString());
        ProjectControlHandler handler;
        handler.onEnter(action);
        check(!action->hasError() && bridge->currentPrintBedId() == id.toQString(),
              "Plate selection used its stable identity");
    };
    drain();
    auto outputA = makePlateSourceOutput(bedA, modelA, fixture.filePath("first.gcode"));
    auto outputB = makePlateSourceOutput(bedB, modelB, fixture.filePath("second.gcode"));
    outputA->profileRevision = outputB->profileRevision = 42;
    write(outputB->gcode.path, QStringLiteral("G90\nG1 X80 E8 F1000\n"));
    PreparedToolpathPreview geometry;
    geometry.geometryAvailable = true;
    geometry.data.layers.resize(2);
    auto staleOutput = std::make_shared<SliceOutputRecord>(*outputA);
    staleOutput->profileRevision = 41;
    const auto stale = publishToolpathResult(staleOutput, geometry, bridge->beginOutputTask());
    check(!stale.accepted && stale.error.contains("Slice inputs changed") && !bridge->currentOutput(),
          "A result captured before a real configuration revision change was published");
    const auto first = publishToolpathResult(outputA, geometry, bridge->beginOutputTask());
    check(first.accepted && first.preview, "Publish the first plate");
    bridge->updatePlateView(viewId, false, false);
    auto scope = view->platePreview();
    check(includesPlatePreviewObject(scope, *bedA) && includesPlatePreviewObject(scope, *modelA)
          && !includesPlatePreviewObject(scope, *bedB) && !includesPlatePreviewObject(scope, *modelB)
          && includesPlatePreviewObject(scope, *first.preview), "Single preview contains the selected plate");
    bridge->updatePlateView(viewId, true, false);
    scope = view->platePreview();
    check(includesPlatePreviewObject(scope, *bedA) && includesPlatePreviewObject(scope, *bedB)
          && includesPlatePreviewObject(scope, *modelA) && includesPlatePreviewObject(scope, *modelB)
          && bridge->currentOutput() == outputA && bedA->getVisible() && bedB->getVisible(),
          "All plates changes view membership without changing selection or DB visibility");
    select(idB);
    check(!bridge->geometryAvailable() && !bridge->printOutputReady()
          && !bridge->canExportPrintOutput("gcode"), "Pending plate cannot export another plate's output");
    check(publishToolpathResult(outputB, {}, bridge->beginOutputTask()).accepted
          && bridge->printOutputReady() && !bridge->geometryAvailable(), "File-only result remains exportable");
    bridge->updatePlateView(viewId, true, false);
    check(!includesPlatePreviewObject(view->platePreview(), *first.preview), "An inactive preview is excluded");
    select(idA);
    check(bridge->currentToolpathPreview() == first.preview && bridge->printOutputPath() == outputA->gcode.path,
          "Switch back to the original toolpath and file");
    select(idB);
    const auto exported = fixture.filePath("exported.gcode");
    check(bridge->exportCurrentPrintOutputAs("gcode", exported), "Export the selected file-only result");
    QFile bytes(exported);
    check(bytes.open(QIODevice::ReadOnly) && bytes.readAll().contains("X80 E8"), "Export contains the selected plate's distinct G-code");

    modelA->setPosition({110, 100, 0});
    drain();
    check(bridge->currentOutput() == outputB, "Editing an inactive plate preserved the selected output");
    select(idA);
    check(bridge->plateResults().value(idA.toQString()) == QStringLiteral("expired") &&
          !bridge->geometryAvailable() && !bridge->printOutputReady(), "Expired plate exposes neither path nor file");
    bridge->clearPreview();
    drain();
    std::cout << "Preview plate scope, selection, export and invalidation passed\n";
}

void checkMovePrintPlate(const QTemporaryDir& fixture) {
    using namespace GeoPlatform;
    auto* document = DocumentManager::instance();
    auto* actions = ActionManager::getInstance();
    auto* bridge = SlicingPreviewBridge::instance();
    auto* history = document->getUndoRedoManager();
    registerSharedActionHandler<ProjectControlHandler>({"plate.move_to_front"});
    GeoPlatform::DBRelations::registerModule();
    const auto makeBed = [](float left, float width, const Vector3& origin) {
        const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
        definition->setWidth(width);
        definition->setOrigin(origin);
        const auto bed = trans::TransDB::create<PrintBedDB>();
        bed->setTemplateDBId(definition->getDBInstanceID());
        bed->setPosition({left - origin.x, 2, 3});
        return bed;
    };
    const auto a = makeBed(0, 110, {5, 9, 2});
    const auto b = makeBed(131, 150, {-17, 13, 1});
    const auto c = makeBed(313, 90, {23, 7, 4});
    const auto d = makeBed(455, 70, {-23, 19, 4});
    b->setPlateName("Locked plate");
    b->setLocked(true);
    const auto config = SlicingConfigDB::createDefault();
    config->setActivePrintBedDBId(c->getDBInstanceID());

    const Vector3 p{0,0,0}, q{5,0,0}, r{0,5,0}, s{0,0,5};
    const auto mesh = std::vector<GeomTriangle>{{p,r,q},{p,q,s},{p,s,r},{q,r,s}};
    const auto addModel = [&](const auto& bed) {
        ModelGraphUtil::InstanceCreateInfo info;
        info.printBedId = bed->getDBInstanceID();
        info.transform.setPosition(PrintBedPlacementUtil::sceneOffset(*bed) + Vector3{30,38,9});
        info.transform.getMatrix()(0, 0) = -1;
        const auto graph = ModelGraphUtil::createSinglePartObject({"Move fixture"}, mesh, info);
        check(bool(graph), "Create mirrored move model");
        return graph.instance;
    };
    const auto model = addModel(b);
    const auto suffixModel = addModel(d);
    const auto mirroredPart = model->parts().front();
    const auto mirrorMesh = mirroredPart->geometry()->read();
    ModelGraphUtil::PartCreateInfo modifier;
    modifier.name = "Mirrored modifier";
    modifier.role = ModelPartRole::ParameterModifier;
    modifier.orderIndex = 1;
    modifier.localTransform.setPosition({1, 2, 3});
    modifier.geometry = vtkSmartPointer<vtkPolyData>::New();
    modifier.geometry->ShallowCopy(const_cast<vtkPolyData*>(&mirrorMesh.polyData()));
    const auto part = ModelGraphUtil::addPart(model->object()->getDBInstanceID(), std::move(modifier));
    check(bool(part), "Add part to mirrored model");
    const auto partPose = part->getLocalTransform();
    document->registerOwnershipRelation(AppDBTypes::MODEL_INSTANCE_DB, AppDBTypes::FIBER_MASK_DB,
        FiberMaskDB::kOwnerRelation, true, DBRelationDeletePolicy::CascadeDelete);
    const auto mask = trans::TransDB::create<FiberMaskDB>();
    check(document->attachOwnedChild(model->getDBInstanceID(), mask->getDBInstanceID(), FiberMaskDB::kOwnerRelation),
          "Attach fiber mask to moved model");
    mask->setPosition({2, 3, 4});
    mask->setDimensions({8, 9, 5});
    const auto maskPose = mask->getTransform();
    const auto support = trans::TransDB::create<ManualSupportDB>();
    document->attachOwnedChild(model->getDBInstanceID(), support->getDBInstanceID(),
        ManualSupportRelations::ManualSupportRelation);
    support->setPosition(PrintBedPlacementUtil::sceneOffset(*b));
    support->replaceSelectionSnapshot("move fixture blob", 4);
    auto geometry = std::make_shared<IndexedTriangleMesh>();
    geometry->positions = {p, q, r};
    geometry->indices = {0, 1, 2};
    geometry->rebuildVertexNormals();
    check(support->setGeneratedGeometry(geometry, 4), "Install support cache in local coordinates");
    history->clear();

    const auto move = [&](const auto& bed) {
        return actions->invokeActionWithReceipt("plate.move_to_front", {{"printBedId", bed->getDBInstanceID().toQString()}});
    };
    const auto assertLayout = [&](const std::vector<std::shared_ptr<PrintBedDB>>& expected,
                                  const std::array<double, 4>& left) {
        check(PrintBedPlacementUtil::physicalOrder(*document) == expected, "Physical plate order changed");
        for (std::size_t index = 0; index < expected.size(); ++index)
            check(PrintBedPlacementUtil::leftEdge(*expected[index]) == left[index], "Plate left edge or gap changed");
        const auto local = PrintBedPlacementUtil::instancePlateMatrix(*model);
        check(local(0, 0) == -1 && local(0, 3) == 30 && local(1, 3) == 38 && local(2, 3) == 9,
              "Mirrored model lost its plate-local pose");
        check(part->getLocalTransform() == partPose && mask->getTransform() == maskPose &&
              mask->getDimensions() == Vector3{8, 9, 5}, "Move changed a part or fiber-mask local pose");
        check(support->getPosition() == PrintBedPlacementUtil::sceneOffset(*b) &&
              support->getGeneratedGeometry() == geometry && support->getRevision() == 4 &&
              support->getSelectionStateBlob() == "move fixture blob" &&
              b->getLocked() && b->getPlateName() == "Locked plate" &&
              config->getActivePrintBedDBId() == c->getDBInstanceID(),
              "Move changed support cache, plate settings or active plate");
    };
    const auto oldPath = fixture.filePath("source.gcode");
    auto affected = makePlateSourceOutput(b, model, oldPath);
    check(publishToolpathResult(affected, {}, bridge->beginOutputTask()).accepted, "Publish movable output");
    auto held = bridge->findOutputLease(oldPath);
    check(bool(held), "Hold source file for an in-flight consumer");
    const auto suffixPath = fixture.filePath("suffix.gcode");
    auto suffix = makePlateSourceOutput(d, suffixModel, suffixPath);
    assertLayout({a,b,c,d}, {0,131,313,455});
    const auto moved = move(b);
    check(moved.value("success").toBool() && moved.value("result").toMap().value("moved").toBool() &&
          history->undoDescription() == "Move Print Plate to Front", "Move did not commit one ordinary DB transaction");
    assertLayout({b,a,c,d}, {0,171,313,455});
    check(!affected->matchesSourceTransforms() && suffix->matchesSourceTransforms() &&
          !bridge->canExportPrintOutput("gcode"), "Source offset alone did not invalidate the moved result");
    check(!publishToolpathResult(affected, {}, bridge->beginOutputTask()).accepted,
          "Pre-move model slice published after its bed moved");
    check(publishToolpathResult(suffix, {}, bridge->beginOutputTask()).accepted,
          "Source recheck queue prevented replacing an invalid result with the valid suffix");
    QCoreApplication::sendPostedEvents(bridge, QEvent::MetaCall);
    affected.reset();
    check(bridge->currentOutput() == suffix && QFile::exists(oldPath), "Retirement released a held file or the replacement");
    held.reset();
    check(!QFile::exists(oldPath), "Final holder did not release temporary output");

    history->undo();
    assertLayout({a,b,c,d}, {0,131,313,455});
    const auto noOp = move(a);
    check(noOp.value("success").toBool() && !noOp.value("result").toMap().value("moved").toBool() &&
          history->canRedo() && !history->canUndo(), "First-plate no-op consumed Redo");
    const auto waiting = makePlateSourceOutput(b, model, fixture.filePath("captured-between-undo-redo.gcode"));
    history->redo();
    assertLayout({b,a,c,d}, {0,171,313,455});
    check(!publishToolpathResult(waiting, {}, bridge->beginOutputTask()).accepted,
          "Model slice captured between Undo and Redo survived a changed source offset");
    QCoreApplication::sendPostedEvents(bridge, QEvent::MetaCall);
    check(bridge->currentOutput() == suffix && bridge->canExportPrintOutput("gcode"),
          "Layout replay retired a matching suffix");
    for (const auto scope : {ToolpathPreviewSourceScope::ImportedGCode, ToolpathPreviewSourceScope::Calibration}) {
        const auto path = fixture.filePath(scope == ToolpathPreviewSourceScope::ImportedGCode ? "external.gcode" : "calibration.gcode");
        write(path, QStringLiteral("G90\nG1 X40 E2 F600\n"));
        auto anchored = std::make_shared<SliceOutputRecord>();
        anchored->sourceScope = scope;
        anchored->printBedId = b->getDBInstanceID();
        anchored->calibrationValidity = std::make_shared<std::atomic_bool>(true);
        anchored->setArtifacts(path, scope == ToolpathPreviewSourceScope::Calibration, {}, false);
        PreparedToolpathPreview geometry;
        geometry.geometryAvailable = true;
        const auto result = publishToolpathResult(anchored, geometry, bridge->beginOutputTask());
        check(result.accepted && result.preview && result.preview->getPosition() == PrintBedPlacementUtil::sceneOffset(*b),
              "Publish anchored import or calibration");
        history->clear();
        const auto epoch = bridge->publicationEpoch();
        const auto lease = bridge->findOutputLease(path);
        const auto verifyAnchor = [&] {
            QCoreApplication::sendPostedEvents(bridge, QEvent::MetaCall);
            check(document->getDBInstance(result.preview->getDBInstanceID()) == result.preview &&
                  result.preview->getPosition() == PrintBedPlacementUtil::sceneOffset(*b) &&
                  bridge->currentOutput() == anchored && bridge->publicationEpoch() == epoch &&
                  bridge->findOutputLease(path) == lease && anchored->calibrationValidity->load() &&
                  bridge->canExportPrintOutput("gcode") && QFile::exists(path),
                  "Changing preview anchor lost its identity, lease, export qualification or calibration validity");
        };
        check(move(a).value("result").toMap().value("moved").toBool(), "Move adjacent plate to shift preview anchor");
        verifyAnchor();
        history->undo();
        verifyAnchor();
        history->redo();
        verifyAnchor();
        history->undo();
    }
    std::cout << "Move plate transaction, mixed widths and origins, support pose, output source and held file passed\n";
}

void checkCompactPrintPlate(const QTemporaryDir& fixture) {
    using namespace GeoPlatform;
    auto* document = DocumentManager::instance();
    auto* menu = document->getUndoRedoManager();
    auto& history = DocumentManager::instance()->transactionDocument();
    auto* selection = SelectionBridge::instance();
    auto* preview = SlicingPreviewBridge::instance();
    auto* actions = ActionManager::getInstance();
    registerSharedActionHandler<ProjectControlHandler>({"plate.delete"});
    GeoPlatform::DBRelations::registerModule();
    ModelWidgetRelations::registerRelations();

    const auto makeBed = [](float left, float width, Vector3 origin) {
        auto definition = trans::TransDB::create<PrintBedTemplateDB>();
        definition->setWidth(width);
        definition->setOrigin(origin);
        auto bed = trans::TransDB::create<PrintBedDB>();
        bed->setTemplateDBId(definition->getDBInstanceID());
        bed->setPosition({left - origin.x, 2, 3});
        return bed;
    };
    const auto a = makeBed(0, 110, {5, 9, 2});
    const auto b = makeBed(131, 150, {-17, 13, 1});
    const auto c = makeBed(313, 90, {23, 7, 4});
    const auto d = makeBed(455, 70, {-23, 19, 4});
    const auto config = SlicingConfigDB::createDefault();
    config->setActivePrintBedDBId(c->getDBInstanceID());
    c->setLocked(true);
    c->setPlateName("Locked suffix");
    const auto makeModel = [](const std::shared_ptr<PrintBedDB>& bed) {
        const Vector3 p{0,0,0}, q{5,0,0}, r{0,5,0}, s{0,0,5};
        ModelGraphUtil::InstanceCreateInfo info;
        info.printBedId = bed->getDBInstanceID();
        info.transform.setPosition(PrintBedPlacementUtil::sceneOffset(*bed) + Vector3{30,38,9});
        info.transform.getMatrix()(0, 0) = -1;
        const auto graph = ModelGraphUtil::createSinglePartObject({"Compact fixture"},
            std::vector<GeomTriangle>{{p,r,q},{p,q,s},{q,r,s},{r,p,s}}, info);
        check(bool(graph), "Create mirrored model on surviving plate");
        return graph.instance;
    };
    const auto model = makeModel(c);
    const auto modelId = model->getDBInstanceID();
    selection->setSelectedObjects({modelId});
    const auto gizmo = trans::TransDB::create<ModelTranslateWidgetDB>(modelId, model->getPosition());
    const auto support = trans::TransDB::create<ManualSupportDB>();
    check(document->attachOwnedChild(modelId, support->getDBInstanceID(),
        ManualSupportRelations::ManualSupportRelation), "Attach generated support");
    support->setPosition(PrintBedPlacementUtil::sceneOffset(*c));
    support->replaceSelectionSnapshot("compact fixture", 4);
    auto geometry = std::make_shared<IndexedTriangleMesh>();
    geometry->positions = {{0,0,0},{1,0,0},{0,1,0}};
    geometry->indices = {0, 1, 2};
    geometry->rebuildVertexNormals();
    check(support->setGeneratedGeometry(geometry, 4), "Install plate-local generated support");

    const auto tailPose = d->getTransform();
    const auto modelLocal = PrintBedPlacementUtil::instancePlateMatrix(*model);
    const auto bId = b->getDBInstanceID();
    const auto material = b->getMaterial();
    const auto drain = [&] {
        document->flushPendingChanges();
        QCoreApplication::sendPostedEvents(preview, QEvent::MetaCall);
    };
    const auto invoke = [&](const auto& bed, bool succeeds = true) {
        const auto receipt = actions->invokeActionWithReceipt("plate.delete",
            {{"printBedId", bed->getDBInstanceID().toQString()}});
        check(receipt.value("success").toBool() == succeeds, "Unexpected delete receipt: " +
              QJsonDocument::fromVariant(receipt).toJson(QJsonDocument::Compact));
    };
    const auto verifyLayout = [&](const std::vector<std::shared_ptr<PrintBedDB>>& expected,
                                  const std::vector<double>& leftEdges) {
        check(PrintBedPlacementUtil::physicalOrder(*document) == expected, "Unexpected compacted plate order");
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const auto offset = PrintBedPlacementUtil::sceneOffset(*expected[i]);
            check(PrintBedPlacementUtil::leftEdge(*expected[i]) == leftEdges[i] && offset.y == 2 && offset.z == 3,
                  "Compaction changed the reference gap or a non-X offset");
        }
        check(PrintBedPlacementUtil::instancePlateMatrix(*model) == modelLocal &&
              model->getParentPrintBedDBId() == c->getDBInstanceID() &&
              support->getPosition() == PrintBedPlacementUtil::sceneOffset(*c) &&
              support->getGeneratedGeometry() == geometry && support->getRevision() == 4 &&
              support->getSelectionStateBlob() == "compact fixture" && c->getLocked() &&
              c->getPlateName() == "Locked suffix", "Compaction changed local model/support or plate state");
        check(selection->getSelectedIds() == std::vector{modelId} &&
              document->getDBInstance(gizmo->getDBInstanceID()) == gizmo &&
              gizmo->getWidgetCenter() == model->worldBounds().getCenter(),
              "Selected model or linked Gizmo failed to follow the active plate");
    };
    const auto verifyRestored = [&] {
        verifyLayout({a,b,c,d}, {0,131,313,455});
        check(document->getDB<PrintBedDB>(bId) == b && b->getMaterial() == material &&
              document->getOwner(material->getDBInstanceID()) == bId, "Deleted plate material was not restored");
    };
    const auto verifyMiddle = [&] {
        verifyLayout({a,c,d}, {0,131,273});
        check(!document->getDBInstance(bId) && !document->getDBInstance(material->getDBInstanceID()) &&
              config->getActivePrintBedDBId() == c->getDBInstanceID() &&
              history.getUndoStackSize() == 1 && !menu->canRedo() && menu->undoDescription() == "Delete Print Plate",
              "Compaction did not commit one ordinary delete transaction");
    };

    menu->clear();
    invoke(b);
    verifyMiddle();
    menu->undo();
    verifyRestored();
    check(!menu->canUndo() && menu->canRedo(), "One undo must restore the entire row");
    menu->redo();
    verifyMiddle();
    menu->undo();
    menu->clear();
    invoke(a);
    verifyLayout({b,c,d}, {0,182,324});
    menu->undo();
    verifyRestored();
    invoke(d);
    verifyLayout({a,b,c}, {0,131,313});
    check(d->getTransform() == tailPose, "Tail removal prepared an unnecessary transform");
    menu->undo();
    verifyRestored();

    const auto redoCount = history.getRedoStackSize();
    invoke(c, false);
    const auto task = TaskStateNotifier::instance()->beginTask("compact-busy", "Compact busy fixture");
    invoke(b, false);
    TaskStateNotifier::instance()->endTask(task);
    d->setPosition({373, 2, 3}); // Left edge 350 overlaps the preceding 90 mm plate.
    invoke(b, false);
    d->setTransform(tailPose);
    const auto cPose = c->getTransform();
    const auto bPose = b->getTransform();
    c->getTemplateDB()->setOrigin({16777216.0f, 7, 4});
    c->setPosition({313.0f - 16777216.0f, 2, 3});
    b->setPosition({148.25f, 2, 3});
    invoke(b, false); // C's float offset cannot represent the requested left edge 131.25.
    c->getTemplateDB()->setOrigin({23, 7, 4});
    c->setTransform(cPose);
    b->setTransform(bPose);
    verifyRestored();
    check(!menu->canUndo() && history.getRedoStackSize() == redoCount, "Rejected compaction changed history");

    config->setActivePrintBedDBId(bId);
    bool interruptedAfterWrite = false;
    const auto rejectDeletion = document->addChangeListener([&](const auto& change) {
        if (change.changeType == ChangeType::OBJECT_DELETED && change.id == bId) {
            interruptedAfterWrite = PrintBedPlacementUtil::leftEdge(*c) == 131 &&
                config->getActivePrintBedDBId() == c->getDBInstanceID();
            throw std::runtime_error("Injected one-shot lifecycle failure before commit");
        }
    });
    invoke(b, false);
    document->removeChangeListener(rejectDeletion);
    verifyRestored();
    check(interruptedAfterWrite && !(history.transactionState() != GeoPlatform::Document::TransactionState::Idle) && !menu->canUndo() &&
          history.getRedoStackSize() == redoCount && config->getActivePrintBedDBId() == bId,
          "Pre-install failure did not restore history, active plate and graph");
    config->setActivePrintBedDBId(c->getDBInstanceID());
    unsigned lateTransform = 0;
    unsigned lateBounds = 0;
    {
        const auto early = document->addChangeListener([&](const auto& change) {
            if (change.id == modelId && change.propertyName == "Transform")
                throw std::runtime_error("Injected a propagating Transform observer after history installation");
        });
        const auto late = document->addChangeListener([&](const auto& change) {
            if (change.id != modelId) return;
            lateTransform += change.propertyName == "Transform";
            lateBounds += change.propertyName == "WorldBounds";
        });
        const auto remove = qScopeGuard([&] {
            document->removeChangeListener(early);
            document->removeChangeListener(late);
        });
        invoke(b);
        verifyMiddle();
        check(lateTransform == 1 && lateBounds == 1 && !(history.transactionState() != GeoPlatform::Document::TransactionState::Idle),
              "Committed Transform exception lost the late observer or left the transaction open");
    }
    menu->undo();
    verifyRestored();
    {
        const auto throwing = history.addTransactionCommittedListener([](const auto&) {
            throw std::runtime_error("Commit observer failed");
        });
        const auto restore = qScopeGuard([&] { history.removeTransactionCommittedListener(throwing); });
        invoke(b);
        verifyMiddle();
        check(!(history.transactionState() != GeoPlatform::Document::TransactionState::Idle), "Pre-dispatch commit observer left history open");
    }
    menu->undo();
    {
        const auto late = history.addTransactionCommittedListener([](const auto&) {
            throw std::runtime_error("After document dispatch");
        });
        const auto remove = qScopeGuard([&] { history.removeTransactionCommittedListener(late); });
        invoke(b);
        verifyMiddle();
        check(!(history.transactionState() != GeoPlatform::Document::TransactionState::Idle), "Post-dispatch commit observer left history open");
    }
    menu->undo();
    verifyRestored();

    const auto stationaryModel = makeModel(a);
    const auto movingPath = fixture.filePath("compacted-source.gcode");
    auto moving = makePlateSourceOutput(c, model, movingPath);
    const auto stationary = makePlateSourceOutput(a, stationaryModel, fixture.filePath("stationary-source.gcode"));
    check(publishToolpathResult(moving, {}, preview->beginOutputTask()).accepted, "Publish moving plate source");
    auto held = preview->findOutputLease(movingPath);
    check(bool(held), "Acquire lease before compaction");
    invoke(b);
    check(!preview->canExportPrintOutput("gcode") &&
          !publishToolpathResult(moving, {}, preview->beginOutputTask()).accepted,
          "Compaction left a stale source exportable or publishable");
    moving.reset();
    drain();
    check(!preview->currentOutput() && QFile::exists(movingPath), "Compaction lost an in-flight file lease");
    held.reset();
    check(!QFile::exists(movingPath), "Compacted source file remained after its final reader");
    menu->undo();
    check(publishToolpathResult(stationary, {}, preview->beginOutputTask()).accepted, "Publish stationary plate source");
    menu->redo();
    drain();
    check(preview->currentOutput() == stationary && preview->canExportPrintOutput("gcode"),
          "Compaction retired a stationary source");
    menu->undo();

    for (const auto scope : {ToolpathPreviewSourceScope::ImportedGCode, ToolpathPreviewSourceScope::Calibration}) {
        const QString path = fixture.filePath(scope == ToolpathPreviewSourceScope::ImportedGCode
            ? "compact-imported.gcode" : "compact-calibration.gcode");
        write(path, "G90\nG1 X20 E2 F600\n");
        auto anchored = std::make_shared<SliceOutputRecord>();
        anchored->setArtifacts(path, true, {}, false);
        anchored->sourceScope = scope;
        anchored->printBedId = c->getDBInstanceID();
        anchored->calibrationValidity = std::make_shared<std::atomic_bool>(true);
        PreparedToolpathPreview prepared;
        prepared.geometryAvailable = true;
        const auto result = publishToolpathResult(anchored, prepared, preview->beginOutputTask());
        check(result.accepted && bool(result.preview), "Publish anchored preview");
        const auto lease = preview->findOutputLease(path);
        const auto verifyAnchor = [&] {
            drain();
            check(result.preview->getPosition() == PrintBedPlacementUtil::sceneOffset(*c) &&
                  preview->currentOutput() == anchored && preview->findOutputLease(path) == lease &&
                  QFile::exists(path) && preview->canExportPrintOutput("gcode"),
                  "Compaction did not preserve and re-anchor the preview");
        };
        invoke(c, false);
        invoke(b);
        verifyAnchor();
        menu->undo();
        verifyAnchor();
        menu->redo();
        verifyAnchor();
        menu->undo();
        verifyAnchor();
    }
    const auto firstOverlap = makeBed(600, 60, {13, 7, 0});
    const auto secondOverlap = makeBed(600, 40, {-12, 7, 0});
    config->setActivePrintBedDBId(firstOverlap->getDBInstanceID());
    menu->clear();
    const auto secondPose = secondOverlap->getTransform();
    invoke(firstOverlap);
    check(!document->getDBInstance(firstOverlap->getDBInstanceID()) &&
          secondOverlap->getTransform() == secondPose && config->getActivePrintBedDBId() == secondOverlap->getDBInstanceID() &&
          selection->getSelectedIds().empty() && history.getUndoStackSize() == 1,
          "Coincident left edges must retain the old no-movement delete path");
    menu->undo();
    check(document->getDBInstance(firstOverlap->getDBInstanceID()) == firstOverlap &&
          config->getActivePrintBedDBId() == firstOverlap->getDBInstanceID(),
          "Undo did not restore the legacy overlapping plate and active ID");
    std::cout << "Delete compaction, rollback, observer recovery, replay, Gizmo and toolpath sources passed\n";
}

void checkPlateEdit(const QTemporaryDir& fixture, bool rename) {
    using namespace GeoPlatform;
    auto* document = DocumentManager::instance();
    auto* actions = ActionManager::getInstance();
    auto* bridge = SlicingPreviewBridge::instance();
    auto* menu = document->getUndoRedoManager();
    auto& history = DocumentManager::instance()->transactionDocument();
    const auto* action = rename ? "plate.rename" : "plate.toggle_lock";
    registerSharedActionHandler<ProjectControlHandler>({action});
    GeoPlatform::DBRelations::registerModule();
    const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
    const auto active = trans::TransDB::create<PrintBedDB>();
    const auto target = trans::TransDB::create<PrintBedDB>();
    active->setTemplateDBId(definition->getDBInstanceID());
    target->setTemplateDBId(definition->getDBInstanceID());
    const auto id = target->getDBInstanceID();
    const auto config = SlicingConfigDB::createDefault();
    config->setActivePrintBedDBId(active->getDBInstanceID());
    const Vector3 a{0,0,0}, b{5,0,0}, c{0,5,0}, d{0,0,5};
    ModelGraphUtil::InstanceCreateInfo info;
    info.printBedId = active->getDBInstanceID();
    const auto graph = ModelGraphUtil::createSinglePartObject({"Lock fixture"}, {{a,c,b},{a,b,d},{a,d,c},{b,c,d}}, info);
    check(bool(graph), "Create model for locked-plate output fixture");
    const auto modelId = graph.instance->getDBInstanceID();
    const auto matrix = graph.instance->getTransform();
    SelectionBridge::instance()->setSelectedObjects({modelId});
    const auto path = fixture.filePath("lock.gcode");
    const QByteArray contents = "G90\nG1 X40 E2 F600\n";
    write(path, QString::fromLatin1(contents));
    const auto output = std::make_shared<SliceOutputRecord>();
    output->setArtifacts(path, false, {}, false);
    output->printBedId = active->getDBInstanceID();
    output->sourceScope = ToolpathPreviewSourceScope::Plate;
    output->sourceModelIds = {modelId};
    SliceOutputRecord::SourceTransform source{modelId, {}};
    const auto placement = PrintBedPlacementUtil::instancePlateMatrix(*graph.instance);
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col) source.matrix[row * 4 + col] = placement(row, col);
    output->sourceTransforms = {source};
    check(publishToolpathResult(output, {}, bridge->beginOutputTask()).accepted &&
          bridge->canExportPrintOutput("gcode"), "Publish an exportable plate output");

    QStringList terminals;
    actions->setActionEventFactory([&](const QString& code) -> ActionManager::ActionEventFactory::result_type {
        if (code != action) return {};
        return [&](const QString& event) { terminals.push_back(event); };
    });
    const auto resetEvents = qScopeGuard([&] { actions->setActionEventFactory({}); });
    const auto invoke = [&](QVariantMap params, bool success) {
        terminals.clear();
        const auto receipt = actions->invokeActionWithReceipt(action, params);
        check(receipt.value("success").toBool() == success && !receipt.value("pending").toBool() &&
              terminals == QStringList{success ? "completed" : "failed"}, "Wrong or repeated plate Action terminal");
        return receipt.value("result").toMap();
    };
    const QVariantMap params{{"printBedId", id.toQString()}};
    if (rename) {
        const auto edit = [&](const QVariant& name, bool success) {
            return invoke({{"printBedId", id.toQString()}, {"name", name}}, success);
        };
        const auto preserved = [&] {
            QCoreApplication::sendPostedEvents(bridge, QEvent::MetaCall);
            QFile file(path);
            check(config->getActivePrintBedDBId() == active->getDBInstanceID() && active->getPlateName().empty() &&
                  !active->getLocked() && target->getLocked() && graph.instance->getTransform() == matrix &&
                  graph.instance->getParentPrintBedDBId() == active->getDBInstanceID() &&
                  SelectionBridge::instance()->getSelectedIds() == std::vector{modelId} &&
                  bridge->currentOutput() == output && bridge->canExportPrintOutput("gcode") &&
                  file.open(QIODevice::ReadOnly) && file.readAll() == contents,
                  "Rename or history changed active plate, selection, model, lock or toolpath");
        };
        const auto nameIs = [&](const std::string& expected) {
            const auto snapshot = target->plateNameForRendering();
            check(target->getPlateName() == expected && snapshot && *snapshot == expected,
                  "Stored plate name and render projection disagree");
            preserved();
        };
        target->setLocked(true);
        int failures = 0;
        std::vector<std::string> notifications;
        const auto early = document->addChangeListener([&](const auto& change) {
            if (change.id != id || change.propertyName != "PlateName") return;
            ++failures;
            throw std::runtime_error("Injected PlateName observer failure");
        });
        const auto late = document->addChangeListener([&](const auto& change) {
            if (change.id == id && change.propertyName == "PlateName")
                notifications.push_back(*target->plateNameForRendering());
        });
        const auto removeListeners = qScopeGuard([&] {
            document->removeChangeListener(early);
            document->removeChangeListener(late);
        });
        const auto checkNoOp = [&](const std::string& stored, const QString& submitted) {
            target->setPlateName(stored);
            menu->clear();
            { auto previous = DocumentManager::instance()->transactionDocument().beginTransaction("Previous name edit").value(); target->setPlateName("next"); previous.commit(); }
            menu->undo();
            const auto previousNotifications = notifications.size();
            const auto result = edit(submitted, true);
            check(result.value("printBedId") == id.toQString() && result.contains("changed") &&
                  !result.value("changed").toBool() && notifications.size() == previousNotifications &&
                  !menu->canUndo() && menu->canRedo() && menu->redoDescription() == "Previous name edit",
                  "No-op name confirmation wrote a field or discarded redo");
            nameIs(stored);
        };
        checkNoOp(" Legacy Name ", QStringLiteral(" Legacy Name "));
        checkNoOp("Current Name", QStringLiteral("  Current Name "));
        invoke({{"printBedId", QVariant::fromValue<qlonglong>(id.getValue())}, {"name", "valid"}}, false);
        invoke({{"printBedId", definition->getDBInstanceID().toQString()}, {"name", "valid"}}, false);
        for (const QVariant& invalid : {QVariant{}, QVariant(123), QVariant(QString("  ")), QVariant(QString("a\tb")),
                QVariant(QString(QChar(0xD800))), QVariant(QString(QChar(0xFFFF)))})
            edit(invalid, false);
        auto* tasks = TaskStateNotifier::instance();
        const auto busy = tasks->beginTask("name-fixture", "Rename fixture busy");
        edit(QStringLiteral("valid"), false);
        tasks->endTask(busy);
        {
            auto blocked = DocumentManager::instance()->transactionDocument().beginTransaction("Rename fixture active transaction").value();
            edit(QStringLiteral("valid"), false);
            blocked.rollback();
        }
        check(!menu->canUndo() && menu->canRedo(), "Rejected name changed undo or redo");
        nameIs("Current Name");

        const QString literal = QStringLiteral("<b>盘名</b> &amp; 🚀");
        notifications.clear();
        failures = 0;
        unsigned commitFailures = 0;
        const auto commit = history.addTransactionCommittedListener([&](const auto&) {
            ++commitFailures;
            throw std::runtime_error("Injected after installing rename in history");
        });
        const auto removeCommit = qScopeGuard([&] { history.removeTransactionCommittedListener(commit); });
        const auto changed = edit(u' ' + literal + u' ', true);
        check(changed.value("changed").toBool() && changed.value("printBedId") == id.toQString() &&
              history.getUndoTransactionSummary().changeCount == 1 && commitFailures == 1 &&
              !(history.transactionState() != GeoPlatform::Document::TransactionState::Idle) && menu->canUndo() && !menu->canRedo() &&
              menu->undoDescription() == "Rename Print Plate", "Rename did not finish the committed transaction");
        nameIs(literal.toStdString());
        menu->undo();
        nameIs("Current Name");
        menu->redo();
        nameIs(literal.toStdString());
        check(failures == 3 && notifications == std::vector{literal.toStdString(), std::string("Current Name"),
              literal.toStdString()}, "Rename, Undo or Redo did not deliver exactly one settled projection");

        struct FailingSnapshot {
            const PrintBedDB& bed;
            FailingSnapshot(const PrintBedDB& value) : bed(value) {}
            FailingSnapshot(const FailingSnapshot& other) : bed(other.bed) {
                if (*bed.plateNameForRendering() == "rollback")
                    throw std::runtime_error("Injected pre-commit name publication failure");
            }
            void operator()(const DocumentManager::ChangeNotification&) const {}
        };
        const auto failing = document->addChangeListener(FailingSnapshot(*target));
        const auto removeFailing = qScopeGuard([&] { document->removeChangeListener(failing); });
        const auto installed = history.getUndoTransactionSummary().id;
        { ImmediateNotifyGuard immediate; edit(QStringLiteral("rollback"), false); }
        nameIs(literal.toStdString());
        check(!(history.transactionState() != GeoPlatform::Document::TransactionState::Idle) && history.getUndoTransactionSummary().id == installed && commitFailures == 1,
              "Pre-commit failure kept a partially published name or history entry");
        std::cout << "Plate rename Action passed legacy no-op, redo, validation, busy, observers and output invariants\n";
        return;
    }
    menu->clear();
    invoke({}, false);
    const auto removed = trans::TransDB::create<PrintBedDB>();
    check(document->unregisterDBInstance(removed->getDBInstanceID()), "Remove lock fixture target");
    for (const QVariant& value : {QVariant::fromValue<qlonglong>(id.getValue()), QVariant(QString(" 1")), QVariant(QString("+1")),
            QVariant(QString("-1")), QVariant(QString("0")), QVariant(QString("9223372036854775808")),
            QVariant(definition->getDBInstanceID().toQString()), QVariant(removed->getDBInstanceID().toQString())})
        invoke({{"printBedId", value}}, false);
    auto* tasks = TaskStateNotifier::instance();
    const auto busy = tasks->beginTask("lock-fixture", "Lock fixture busy");
    invoke(params, false);
    tasks->endTask(busy);
    {
        auto blocked = DocumentManager::instance()->transactionDocument().beginTransaction("Lock fixture active transaction").value();
        invoke(params, false);
        blocked.rollback();
    }
    check(!menu->canUndo() && !target->getLocked(), "Rejected operations changed lock or history");

    unsigned thrown = 0;
    const auto early = document->addChangeListener([&](const auto& change) {
        if (change.id == id && change.propertyName == "Locked") {
            ++thrown;
            throw std::runtime_error("Injected early Locked observer exception");
        }
    });
    std::array<std::vector<bool>, 2> observed;
    const auto subscribe = [&](std::size_t consumer) {
        return document->addChangeListener([&, consumer](const auto& change) {
            if (change.id == id && change.propertyName == "Locked")
                observed[consumer].push_back(target->lockedForRendering());
        });
    };
    const auto prepare = subscribe(0), preview = subscribe(1);
    const auto removeListeners = qScopeGuard([&] {
        for (auto listener : {early, prepare, preview}) document->removeChangeListener(listener);
    });
    const auto counts = [&](const std::vector<bool>& expected) {
        check(thrown == expected.size() && observed[0] == expected && observed[1] == expected,
              "Locked notifications skipped, duplicated, or arrived before the projection");
    };
    const auto toggled = [&](bool locked) {
        const auto result = invoke(params, true);
        check(result.value("printBedId") == id.toQString() && result.value("locked") == locked &&
              target->getLocked() == locked && history.getUndoTransactionSummary().changeCount == 1,
              "Lock Action returned a different target/value or recorded multiple changes");
    };
    toggled(true);
    counts({true});
    menu->undo();
    check(!menu->canUndo() && menu->canRedo() && !target->getLocked(), "Locked-only Undo did not migrate history");
    menu->redo();
    check(menu->canUndo() && !menu->canRedo() && target->getLocked(), "Locked-only Redo did not migrate history");
    counts({true,false,true});
    toggled(false);
    counts({true,false,true,false});

    menu->clear();
    { auto previous = DocumentManager::instance()->transactionDocument().beginTransaction("Previous lock edit").value(); target->setLocked(true); previous.commit(); }
    menu->undo();
    check(!menu->canUndo() && menu->canRedo() && menu->undoDescription().isEmpty() &&
          menu->redoDescription() == "Previous lock edit", "Prepare a Redo-only menu state");
    unsigned injected = 0;
    const auto commit = history.addTransactionCommittedListener([&](const auto&) {
        ++injected;
        throw std::runtime_error("Injected after document dispatch, before stack notifications");
    });
    auto removeCommit = qScopeGuard([&] { history.removeTransactionCommittedListener(commit); });
    toggled(true);
    check(injected == 1 && !(history.transactionState() != GeoPlatform::Document::TransactionState::Idle) && menu->canUndo() && !menu->canRedo() &&
          menu->undoDescription() == "Toggle Print Plate Lock" && menu->redoDescription().isEmpty(),
          "Committed exception left stale menu state or an open transaction");
    counts({true,false,true,false,true,false,true});
    menu->undo();

    // A snapshot-copy error is outside listener isolation. Deliver immediately
    // for this case so the error happens after the write and before commit.
    struct FailingSnapshot {
        const PrintBedDB& bed;
        bool& armed;
        FailingSnapshot(const PrintBedDB& db, bool& active) : bed(db), armed(active) {}
        FailingSnapshot(const FailingSnapshot& other) : bed(other.bed), armed(other.armed) {
            if (armed && bed.lockedForRendering()) throw std::runtime_error("Injected pre-install notification failure");
        }
        void operator()(const DocumentManager::ChangeNotification&) const {}
    };
    bool armed = false;
    const auto failing = document->addChangeListener(FailingSnapshot(*target, armed));
    const auto removeFailing = qScopeGuard([&] { document->removeChangeListener(failing); });
    {
        ImmediateNotifyGuard immediate;
        armed = true;
        invoke(params, false);
        armed = false;
    }
    counts({true,false,true,false,true,false,true,false,false});
    check(!target->getLocked() && !target->lockedForRendering() && !(history.transactionState() != GeoPlatform::Document::TransactionState::Idle) &&
          injected == 1 && !menu->canUndo() && menu->canRedo(), "Pre-install failure did not roll back cleanly");

    {
        std::optional<TransactionGuard> nextEdit;
        const auto throwing = history.addTransactionCommittedListener([&](const auto&) {
            nextEdit.emplace(history.beginTransaction("Next print plate edit").value());
            document->notifyPropertyChangeIsolatingListeners(target.get(), "NextPlateHint");
            throw std::runtime_error("Injected before subsequent history observers");
        });
        const auto restore = qScopeGuard([&] { history.removeTransactionCommittedListener(throwing); });
        int nextHints = 0;
        const auto hint = document->addChangeListener([&](const auto& change) {
            if (change.id == id && change.propertyName == "NextPlateHint") ++nextHints;
        });
        const auto removeHint = qScopeGuard([&] { document->removeChangeListener(hint); });
        toggled(true);
        counts({true,false,true,false,true,false,true,false,false,true});
        check(injected == 2 && (history.transactionState() != GeoPlatform::Document::TransactionState::Idle) && nextHints == 0 && !menu->canUndo() && !menu->canRedo(),
              "Committed exception interrupted history observers or consumed the next edit");
        nextEdit->commit();
        check(!(history.transactionState() != GeoPlatform::Document::TransactionState::Idle) && nextHints == 1, "The next edit lost its own document batch");
    }

    QCoreApplication::sendPostedEvents(bridge, QEvent::MetaCall);
    QFile file(path);
    check(config->getActivePrintBedDBId() == active->getDBInstanceID() && !active->getLocked() &&
          graph.instance->getTransform() == matrix && SelectionBridge::instance()->getSelectedIds() == std::vector{modelId} &&
          bridge->currentOutput() == output && output->gcode.path == path && bridge->canExportPrintOutput("gcode") &&
          file.open(QIODevice::ReadOnly) && file.readAll() == contents,
          "Lock changed the active plate, selection, model, or existing toolpath and export eligibility");

    // Scope the same legacy Transform exception pattern to this check.
    history.removeTransactionCommittedListener(commit);
    removeCommit.dismiss();
    int earlyTransform = 0, lateTransform = 0;
    const auto observeTransform = [&](bool shouldThrow) {
        return document->addChangeListener([&, shouldThrow](const auto& change) {
            if (change.id != modelId || change.propertyName != "Transform") return;
            if (shouldThrow) {
                ++earlyTransform;
                throw std::runtime_error("Injected Transform observer failure");
            }
            ++lateTransform;
        });
    };
    const auto firstTransform = observeTransform(true), lastTransform = observeTransform(false);
    const auto removeTransform = qScopeGuard([&] {
        document->removeChangeListener(firstTransform);
        document->removeChangeListener(lastTransform);
    });
    auto move = DocumentManager::instance()->transactionDocument().beginTransaction("Fixture Transform observer isolation boundary").value();
    graph.instance->setPosition(graph.instance->getPosition() + Vector3{1,0,0});
    move.commit();
    check(earlyTransform == 1 && lateTransform == 1 &&
          history.transactionState() == GeoPlatform::Document::TransactionState::Idle,
          "A throwing observer interrupted Transform dispatch or left the edit open");
    std::cout << "Plate lock Action admission, isolated replay, committed exception menu refresh, pre-install rollback and output isolation passed\n";
}
void checkOutputChooser(const QTemporaryDir& fixture, SlicingPreviewBridge& bridge,
                        const std::function<void()>& replaceOutput) {
    // Exercise the production file-picker callbacks without creating the print
    // workspace's renderer or the native file picker.
    QFile source(QStringLiteral(POPUP_QML_ROOT "/workspaces/slicing/centralPart.qml"));
    check(source.open(QIODevice::ReadOnly), "Cannot read production export callbacks");
    auto central = QString::fromUtf8(source.readAll());
    central.replace("\r\n", "\n");
    const auto fragment = [&](const QString& first, const QString& next) {
        const auto start = central.indexOf(first);
        const auto end = central.indexOf(next, start + 1);
        check(start >= 0 && end > start, "Production export callback block is missing");
        return central.mid(start, end - start);
    };
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("SlicingPreviewBridge", &bridge);
    QQmlComponent component(&engine);
    auto qml = QStringLiteral(R"(
        import QtQuick
        Item {
            id: centralFragment
            property int exportFileRequestId: 0
            property string exportFormatId: ""
            property string exportSourcePath: ""
            property string exportResult: ""
            property int warnings: 0
            QtObject {
                id: filePicker
                signal accepted(int requestId, var urls)
                signal rejected(int requestId)
                function saveFile(options) { return 17 }
            }
            QtObject { id: taskState; property bool isBusy: false }
            QtObject { id: notifications; function showWarning(title, message) { ++centralFragment.warnings } }
            function accept(url) { filePicker.accepted(exportFileRequestId, [url]) }
            %1
            %2
        }
    )").arg(fragment("    function toLocalFilePath(", "    function buildManualSupportSettingsParams("),
             fragment("    Connections {\n        target: FilePicker", "    anchors.fill: parent"));
    qml.replace("FilePicker", "filePicker").replace("TaskStateNotifier", "taskState")
        .replace("NotificationManager", "notifications");
    component.setData(qml.toUtf8(), QUrl());
    std::unique_ptr<QObject> chooser(component.create());
    check(bool(chooser), component.errorString());
    const auto request = [&] {
        check(QMetaObject::invokeMethod(chooser.get(), "requestPrintOutputExport", Q_ARG(QVariant, "gcode")) &&
                  chooser->property("exportFileRequestId").toInt() == 17,
              "Production export did not open a file request");
    };
    const auto accept = [&](const QString& path) {
        return QMetaObject::invokeMethod(chooser.get(), "accept",
                                        Q_ARG(QVariant, QUrl::fromLocalFile(path).toString()));
    };
    request();
    replaceOutput();
    const auto stale = fixture.filePath("stale-chooser.gcode");
    check(accept(stale) && !QFile::exists(stale) && chooser->property("warnings").toInt() == 1,
          "A same-path replacement revived the stale save dialog");
    request();
    const auto current = fixture.filePath("current-chooser.gcode");
    check(accept(current), "Could not accept a fresh save request");
    QFile saved(current);
    QFile published(bridge.printOutputPath());
    check(saved.open(QIODevice::ReadOnly) && published.open(QIODevice::ReadOnly) &&
              !saved.atEnd() && saved.readAll() == published.readAll(),
          "The fresh save request did not write the published G-code bytes");
}

void checkPlateOutputReplay(const QTemporaryDir& fixture, SlicingPreviewBridge* bridge) {
    using namespace GeoPlatform;
    auto* document = DocumentManager::instance();
    auto& history = DocumentManager::instance()->transactionDocument();
    const auto drain = [&] {
        document->flushPendingChanges();
        QCoreApplication::sendPostedEvents(bridge, QEvent::MetaCall);
    };
    bridge->clearPreview();
    drain();
    DBRelations::PrintBedRelations::registerRelations();
    ToolpathPreviewRelations::registerRelations();
    const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
    definition->setWidth(200);
    definition->setHeight(200);
    const auto a = trans::TransDB::create<PrintBedDB>();
    const auto b = trans::TransDB::create<PrintBedDB>();
    const auto aId = a->getDBInstanceID();
    const auto bId = b->getDBInstanceID();
    a->setTemplateDBId(definition->getDBInstanceID());
    b->setTemplateDBId(definition->getDBInstanceID());
    const auto config = SlicingConfigDB::createDefault();
    config->setActivePrintBedDBId(aId);
    drain();
    history.clearHistory();

    const auto deleteAction = std::make_shared<ActionContext>();
    deleteAction->setActionCode("plate.delete");
    deleteAction->setParam("printBedId", aId.toQString());
    ProjectControlHandler handler;
    handler.onEnter(deleteAction);
    check(!deleteAction->hasError() && !document->getDBInstance(aId) &&
          config->getActivePrintBedDBId() == bId && history.getNextUndoDescription() == "Delete Print Plate",
          "First deletion did not capture the active plate change");
    document->undo();
    check(document->getDB<PrintBedDB>(aId) == a && config->getActivePrintBedDBId() == aId &&
          a->getTemplateDB() == definition && document->canRedo(), "Undo did not restore the source plate");
    drain();

    const auto code = QStringLiteral("G90\nG1 X50 E2 F600\n");
    const auto calibrationPath = fixture.filePath("replayed-calibration.gcode");
    const auto outputFor = [&](DBInstanceID bed, const QString& path, bool temporary = false) {
        auto output = std::make_shared<SliceOutputRecord>();
        output->setArtifacts(path, temporary, {}, false, bridge->currentOutput());
        output->sourceScope = ToolpathPreviewSourceScope::Calibration;
        output->printBedId = bed;
        output->name = "Calibration";
        output->calibrationValidity = std::make_shared<std::atomic_bool>(true);
        return output;
    };
    write(calibrationPath, code);
    check(publishToolpathResult(outputFor(aId, calibrationPath, true), {}, bridge->beginOutputTask()).accepted &&
          !bridge->geometryAvailable() && bridge->canExportPrintOutput("gcode") && document->canRedo(),
          "File-only publication on the restored current plate consumed redo history");
    const auto staleEpoch = bridge->beginOutputTask();
    const auto notifications = QSignalSpy(bridge, &SlicingPreviewBridge::printOutputPathChanged);
    document->redo();
    check(!document->getDBInstance(aId) && config->getActivePrintBedDBId() == bId && !document->canRedo(),
          "Native redo did not consume the deletion and restore its recorded active plate");
    const auto invalidExport = fixture.filePath("removed-plate-export.gcode");
    check(!bridge->currentOutput() && bridge->printOutputPath().isEmpty() &&
          !bridge->printOutputReady() && !bridge->canExportPrintOutput("gcode") &&
          !bridge->exportCurrentPrintOutputAs("gcode", invalidExport) && !QFile::exists(invalidExport),
          "Removed source was readable before the queued deletion callback");
    check(QFile::exists(calibrationPath) && notifications.isEmpty(), "Expected cleanup to be queued");
    const auto latePath = fixture.filePath("late-calibration.gcode");
    write(latePath, code);
    const auto stale = publishToolpathResult(outputFor(aId, latePath), {}, staleEpoch);
    check(!stale.accepted && stale.error.contains("print bed") && bridge->acceptsPublication(staleEpoch),
          "A late result from the removed plate bypassed prepare, or deletion changed the epoch");
    drain();
    check(!QFile::exists(calibrationPath) && notifications.count() == 1, "Redo did not retire and release the old result");
    document->undo();
    drain();
    check(document->getDBInstance(aId) && !bridge->currentOutput() && !QFile::exists(calibrationPath),
          "Undo republished the retired result");
    check(publishToolpathResult(outputFor(bId, latePath), {}, staleEpoch).accepted &&
          bridge->canExportPrintOutput("gcode"), "An unrelated result at the same epoch did not publish");

    const auto previousPath = fixture.filePath("other-plate.gcode");
    const auto candidatePath = fixture.filePath("candidate.gcode");
    write(previousPath, code);
    write(candidatePath, code);
    check(publishToolpathResult(outputFor(bId, previousPath), {}, bridge->beginOutputTask()).accepted,
          "Could not install the other plate's file-only result");
    const auto previousFileOutput = bridge->currentOutput();
    bool noTransactionHook = false;
    const auto fileRejected = publishToolpathResult(outputFor(aId, candidatePath, true), {},
        bridge->beginOutputTask(), [&](auto stage) {
            if (stage != PreviewPublicationStage::AfterRemovePrevious) return;
            noTransactionHook = true;
            check(!(history.transactionState() != GeoPlatform::Document::TransactionState::Idle) && document->unregisterDBInstance(aId),
                  "File-only publication hook did not remove the source outside a transaction");
        });
    drain();
    check(noTransactionHook && !fileRejected.accepted && fileRejected.error.contains("print bed") &&
          !document->getDBInstance(aId) && bridge->currentOutput() == previousFileOutput &&
          bridge->printOutputPath() == previousPath && QFile::exists(previousPath) && !QFile::exists(candidatePath),
          "File-only publication replaced the other plate's output after losing its source");
    check(document->registerDBInstance(a, AppDBTypes::PRINT_BED_DB) == aId, "Restore the hook fixture's plate");
    write(candidatePath, code);

    PreparedToolpathPreview geometry;
    geometry.geometryAvailable = true;
    const auto registered = publishToolpathResult(outputFor(bId, previousPath), geometry, bridge->beginOutputTask());
    check(registered.accepted && registered.preview, "Could not install a registered preview on the other plate");
    const auto previousOutput = bridge->currentOutput();
    const auto previousId = registered.preview->getDBInstanceID();
    const auto previousMaterial = registered.preview->getMaterial();
    bool commitHook = false;
    const auto rejected = publishToolpathResult(outputFor(aId, candidatePath, true), geometry,
        bridge->beginOutputTask(), [&](auto stage) {
            if (stage != PreviewPublicationStage::Commit) return;
            commitHook = true;
            check((history.transactionState() != GeoPlatform::Document::TransactionState::Idle) && !document->getDBInstance(previousId) &&
                  document->unregisterDBInstance(aId), "Commit hook did not remove the source after retiring the prior preview");
        });
    drain();
    check(commitHook && !rejected.accepted && rejected.error.contains("print bed") &&
          document->getDB<PrintBedDB>(aId) == a && bridge->currentOutput() == previousOutput &&
          bridge->currentToolpathPreview() == registered.preview &&
          document->getDBInstance(previousId) == registered.preview && document->getOwner(previousId) == bId &&
          registered.preview->getMaterial() == previousMaterial && bridge->printOutputPath() == previousPath &&
          QFile::exists(previousPath) && !QFile::exists(candidatePath),
          "Commit-time source loss did not roll back the old preview, its material and file");
    const auto previewEpoch = bridge->beginOutputTask();
    {
        auto removal = DocumentManager::instance()->transactionDocument().beginTransaction("Roll back preview plate removal").value();
        check(document->unregisterDBInstance(bId) && !document->getDBInstance(previousId) &&
              !bridge->currentOutput(), "Removing a plate did not cascade to its owned preview");
        removal.rollback();
    }
    drain();
    check(bridge->currentOutput() == previousOutput && bridge->geometryAvailable() &&
          document->getOwner(previousId) == bId && bridge->acceptsPublication(previewEpoch),
          "Queued deletion invalidated the restored plate's current preview");
    {
        auto removal = DocumentManager::instance()->transactionDocument().beginTransaction("Remove preview plate").value();
        check(document->unregisterDBInstance(bId) && !document->getDBInstance(previousId),
              "The preview was not owned by its deleted plate");
        removal.commit();
    }
    drain();
    check(!bridge->currentOutput() && !bridge->geometryAvailable() && QFile::exists(previousPath),
          "Deleting the preview's plate retained the result or removed the external file");

    const auto publishSamePath = [&] {
        check(publishToolpathResult(outputFor(aId, previousPath), {}, bridge->beginOutputTask()).accepted,
              "Cannot publish the file-only result for the export chooser");
    };
    publishSamePath();
    checkOutputChooser(fixture, *bridge, publishSamePath);
    bridge->clearPreview();
    drain();
    std::cout << "Native plate redo and source publication endpoints passed\n";
}
void checkOrientOutputLifecycle(const QTemporaryDir& fixture, SlicingPreviewBridge* bridge,
                               DBInstanceID& throwFor, unsigned& thrown) {
    using namespace GeoPlatform;
    auto* document = DocumentManager::instance();
    auto& history = DocumentManager::instance()->transactionDocument();
    const auto drain = [&] {
        for (int pass = 0; pass < 3; ++pass) QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    };
    const auto bed = trans::TransDB::create<PrintBedDB>();
    const auto otherBed = trans::TransDB::create<PrintBedDB>();
    const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
    bed->setTemplateDBId(definition->getDBInstanceID());
    otherBed->setTemplateDBId(definition->getDBInstanceID());
    bed->setPosition({240, 0, 15});
    const auto bedId = bed->getDBInstanceID();
    const auto otherId = otherBed->getDBInstanceID();
    const auto configs = document->getDBInstancesByType(AppDBTypes::SLICING_CONFIG_DB);
    const auto config = configs.empty() ? SlicingConfigDB::createDefault() :
        std::dynamic_pointer_cast<SlicingConfigDB>(configs.front());
    config->setActivePrintBedDBId(otherId);

    GeoPlatform::DBRelations::registerModule();
    const Vector3 a{0, 0, 0}, b{30, 0, 0}, c{0, 24, 0}, d{0, 0, 10};
    const std::vector<GeomTriangle> mesh{{a,c,b}, {a,b,d}, {a,d,c}, {b,c,d}};
    ModelGraphUtil::InstanceCreateInfo info;
    info.printBedId = bedId;
    auto matrix = Transform::Matrix4(Transform::Matrix4::Identity());
    matrix.block<3, 3>(0, 0) = Eigen::AngleAxisf(0.4f, Eigen::Vector3f::UnitX()).toRotationMatrix() *
        (Eigen::Vector3f{-1.5f, 0.8f, 1.2f}).asDiagonal();
    matrix.block<3, 1>(0, 3) = Eigen::Vector3f{270, 45, 25};
    info.transform.setMatrix(matrix);
    const auto graph = ModelGraphUtil::createSinglePartObject({"Orientation fixture"}, mesh, info);
    check(bool(graph) && graph.instance && graph.instance->isValid(),
        "Create the reflected, scaled model: " + QString::fromStdString(graph.error));
    const auto model = graph.instance;
    const auto id = model->getDBInstanceID();
    info.printBedId = otherId;
    const auto other = ModelGraphUtil::createInstance(graph.object->getDBInstanceID(), info);
    check(bool(other), "Share the same model geometry across print beds");
    const auto otherTransform = other->getTransform();
    drain();
    history.clearHistory();

    const auto output = [&](const QString& name, bool temporary = true, bool sourced = true) {
        const auto path = fixture.filePath(name + ".gcode");
        write(path, "G90\nG1 X40 E2 F600\n");
        auto record = std::make_shared<SliceOutputRecord>();
        record->setArtifacts(path, temporary, {}, false);
        record->printBedId = sourced ? bedId : otherId;
        if (sourced) {
            record->sourceScope = ToolpathPreviewSourceScope::Plate;
            record->sourceModelIds = {id};
            SliceOutputRecord::SourceTransform source{id, {}};
            const auto transform = PrintBedPlacementUtil::instancePlateMatrix(*model);
            for (int row = 0; row < 4; ++row)
                for (int col = 0; col < 4; ++col)
                    source.matrix[row * 4 + col] = transform(row, col);
            record->sourceTransforms = {{source}};
        } else {
            record->sourceScope = ToolpathPreviewSourceScope::Calibration;
            record->calibrationValidity = std::make_shared<std::atomic_bool>(true);
        }
        return record;
    };
    PreparedToolpathPreview geometry;
    geometry.geometryAvailable = true;
    const auto translate = [&] { model->setPosition(model->getPosition() + Vector3{4, 0, 0}); };
    const auto orient = [&] {
        auto context = std::make_shared<ActionContext>();
        context->setActionCode("model.autoOrient");
        context->setParam("printBedId", bedId.toQString());
        ProjectControlHandler handler;
        handler.onEnter(context);
        check(!context->hasError(), context->getError());
        return context->getResult().toMap().value("changedModels").toInt();
    };

    // Throw from a listener registered before Bridge. No later Transform
    // listener can see this batch, so only the explicit action recheck can retire it.
    auto fileOutput = output("orientation-observer");
    const auto file = fileOutput->gcode.path;
    check(publishToolpathResult(fileOutput, {}, bridge->beginOutputTask()).accepted, "Publish file-only source snapshot");
    fileOutput.reset();
    drain();
    const auto before = model->getTransform();
    const auto bounds = model->modelPartBoundsAt(before.getMatrix());
    throwFor = id;
    check(orient() == 1, "Observer failure changed the outcome of orientation");
    throwFor = INVALID_DB_ID;
    check(thrown == 1 && !(history.transactionState() != GeoPlatform::Document::TransactionState::Idle) && history.getNextUndoDescription() == "Auto Orient Print Plate",
          "Observer failure did not leave one installed Transform transaction");
    const auto after = model->getTransform();
    const auto afterBounds = model->modelPartBoundsAt(after.getMatrix());
    const auto center = [](float lo, float hi) { return (lo + hi) * 0.5f; };
    check(after != before && config->getActivePrintBedDBId() == otherId &&
          model->getParentPrintBedDBId() == bedId && other->getTransform() == otherTransform &&
          std::abs(afterBounds.min.z - PrintBedPlacementUtil::plateToScene(*bed, bed->getOrigin()).z) < 0.01f &&
          std::abs(center(bounds.min.x, bounds.max.x) - center(afterBounds.min.x, afterBounds.max.x)) < 0.01f &&
          std::abs(center(bounds.min.y, bounds.max.y) - center(afterBounds.min.y, afterBounds.max.y)) < 0.01f &&
          after.getMatrix().block<3, 3>(0, 0).determinant() < 0, "Orientation lost bounds, scale, reflection or plate identity");
    check(bridge->currentOutput() && !bridge->canExportPrintOutput("gcode") && QFile::exists(file),
          "The stale file was exposed before the GUI recheck");
    drain();
    check(!bridge->currentOutput() && !QFile::exists(file), "Directed orientation recheck did not retire the stale result");
    document->undo();
    check(model->getTransform() == before, "Undo did not restore the original Transform");
    document->redo();
    check(model->getTransform() == after, "Redo did not restore the oriented Transform");
    drain();
    const auto sliceAfter = output("orientation-no-change");
    check(publishToolpathResult(sliceAfter, {}, bridge->beginOutputTask()).accepted, "Publish a matching output");
    const auto undoId = history.getUndoTransactionSummary().id;
    const auto repeated = orient();
    if (repeated != 0)
        std::cerr << "Initial orientation matrix:\n" << after.getMatrix()
                  << "\nRepeated orientation matrix:\n" << model->getTransformMatrix()
                  << "\nDelta:\n" << model->getTransformMatrix() - after.getMatrix() << '\n';
    check(repeated == 0 && history.getUndoTransactionSummary().id == undoId, "Orientation must be a no-op on its own result");
    drain();
    check(bridge->currentOutput() == sliceAfter, "No-op orientation invalidated output");

    // Processing a queued check during the gesture cannot retire a rollback-restored result.
    {
        auto tool = DocumentManager::instance()->transactionDocument().beginTransaction("Rollback transform").value();
        ImmediateNotifyGuard immediate;
        translate();
        bridge->queueDocumentRecheck({id});
        drain();
        check((history.transactionState() != GeoPlatform::Document::TransactionState::Idle) && bridge->currentOutput() == sliceAfter &&
              !bridge->printOutputReady(), "An open tool transaction retired or exposed the source");
        tool.rollback();
    }
    bridge->notifyDocumentEditFinished();
    drain();
    check(bridge->currentOutput() == sliceAfter && bridge->printOutputReady(), "Rollback lost its matching output");

    // Clear and exit detach UI and settle a prepared task before stop callbacks,
    // while the captured DB graph stays registered until the tool is finished.
    SlicingHandler handler;
    for (bool exit : {false, true}) {
        const auto installed = publishToolpathResult(output(exit ? "exit-old" : "clear-old"), geometry, bridge->beginOutputTask());
        check(installed.accepted && installed.preview, "Install an old registered Preview");
        const auto previewId = installed.preview->getDBInstanceID();
        const auto material = installed.preview->getMaterial();
        check(bool(material), "Capture the Preview's owned material");
        const auto materialId = material->getDBInstanceID();
        auto pending = output(exit ? "exit-pending" : "clear-pending");
        const auto pendingPath = pending->gcode.path;
        QStringList terminal;
        auto context = std::make_shared<ActionContext>([&](const QString& event) {
            terminal << event;
            check(!bridge->currentOutput() && !bridge->currentToolpathPreview(),
                  "Candidate completion notified before detaching old Preview");
        });
        auto tool = DocumentManager::instance()->transactionDocument().beginTransaction("Tool remains open across clear").value();
        ToolpathHandlerTestAccess::backendFinished(handler, exit ? "exit-task" : "clear-task", std::move(pending), context);
        check(ToolpathHandlerTestAccess::waiting(handler), "Finished backend did not enter publication wait");
        bool sawStop = false;
        const auto stop = QObject::connect(bridge, &SlicingPreviewBridge::playbackStopRequested, bridge, [&] {
            sawStop = true;
            check(!bridge->currentOutput() && terminal == QStringList{"cancelled"} && (history.transactionState() != GeoPlatform::Document::TransactionState::Idle),
                  "Stop observed an old result, stale task, or closed tool transaction");
        });
        ToolpathHandlerTestAccess::action(handler, exit ? "slicing.exit" : "slicing.clearAllSliceData");
        QObject::disconnect(stop);
        check(sawStop && !QFile::exists(pendingPath) && !TaskStateNotifier::instance()->isBusy() &&
              terminal == QStringList{"cancelled"} && !bridge->currentOutput(),
              "Prepared slice did not settle instantly with clear or exit");
        check(document->getDBInstance(previewId) == installed.preview &&
              document->getDBInstance(materialId) == material && installed.preview->getVisible() &&
              !installed.preview->getPrintGCodePath().empty(), "Clear wrote into the still-open document transaction");
        bridge->clearPreview();
        if (exit) tool.rollback();
        else tool.commit(); // Empty commit, the spanning tool still emits its terminal wakeup.
        bridge->notifyDocumentEditFinished();
        drain();
        check(!document->getDBInstance(previewId) && !document->getDBInstance(materialId) &&
              installed.preview->isRetired() && !installed.preview->getVisible() &&
              installed.preview->getPreviewArtifactPath().empty() && installed.preview->getPrintGCodePath().empty() &&
              installed.preview->getPrintGCode3mfPath().empty() && terminal == QStringList{"cancelled"},
              "Deferred clear did not retire the captured Preview and material");
    }

    for (bool epoch : {false, true}) {
        auto pending = output(epoch ? "epoch-pending" : "cancel-pending");
        const auto path = pending->gcode.path;
        QStringList terminal;
        auto context = std::make_shared<ActionContext>([&](const QString& event) { terminal << event; });
        auto tool = DocumentManager::instance()->transactionDocument().beginTransaction("Wait while cancelling ready backend").value();
        ToolpathHandlerTestAccess::backendFinished(handler, "cancel-wait", std::move(pending), context);
        check(ToolpathHandlerTestAccess::waiting(handler), "Second task did not wait for the tool");
        if (epoch) bridge->beginOutputTask();
        else ToolpathHandlerTestAccess::cancel(handler);
        drain();
        check((history.transactionState() != GeoPlatform::Document::TransactionState::Idle) && terminal == QStringList{"cancelled"} && !QFile::exists(path) &&
              !TaskStateNotifier::instance()->isBusy(), "Cancellation or epoch invalidation waited on the document");
        tool.rollback();
        bridge->notifyDocumentEditFinished();
        drain();
        check(!bridge->currentOutput() && terminal.size() == 1, "A stale wait callback published or completed twice");
    }

    const auto installLegacy = [&](const QString& gcode, const QString& package, bool modelScope = false) {
        auto preview = trans::TransDB::create<ToolpathPreviewDB>();
        check(document->attachOwnedChild(otherId, preview->getDBInstanceID(), ToolpathPreviewRelations::PrintBedPreviewsRelation),
              "Attach compatible fixture Preview");
        preview->setSourceScope(modelScope ? ToolpathPreviewSourceScope::SingleModel : ToolpathPreviewSourceScope::ImportedGCode);
        if (modelScope) preview->setSourceModelDBId(other->getDBInstanceID());
        preview->setPreviewArtifactPath("compatibility-artifact");
        preview->setPrintGCodePath(gcode.toStdString());
        preview->setPrintGCode3mfPath(package.toStdString());
        bridge->addToolpathPreview(7, "Compatibility fixture", preview);
        return preview;
    };
    for (bool legacy : {false, true}) {
        auto source = output(legacy ? "replace-legacy" : "replace-formal");
        const auto sourcePath = source->gcode.path;
        auto original = publishToolpathResult(std::move(source), geometry, bridge->beginOutputTask());
        check(original.accepted && bool(original.preview), "Install matrix-bound Preview A");
        const auto oldPreviewId = original.preview->getDBInstanceID();
        const std::weak_ptr<ToolpathPreviewDB> weakPreview = original.preview;
        const std::weak_ptr<MaterialDB> weakMaterial = original.preview->getMaterial();
        {
            auto motion = DocumentManager::instance()->transactionDocument().beginTransaction("Commit source transform before replacing Preview").value();
            translate();
            motion.commit();
        }
        std::shared_ptr<ToolpathPreviewDB> next;
        const auto replacementPath = fixture.filePath(legacy ? "legacy-independent.gcode" : "formal-independent.gcode");
        write(replacementPath, "G90\nG1 X41 E3 F600\n");
        if (legacy) next = installLegacy(replacementPath, {}, true);
        else {
            auto replacement = output("formal-geometry", false, false);
            next = publishToolpathResult(replacement, geometry, bridge->beginOutputTask()).preview;
        }
        check(next && bridge->currentToolpathPreview() == next && !document->getDBInstance(oldPreviewId) &&
              !QFile::exists(sourcePath), "Replacement kept stale Preview A or its file");
        drain();
        check(bridge->currentToolpathPreview() == next, "A queued source check touched B");
        check(history.getNextUndoDescription() == (legacy ? "Replace legacy toolpath preview" : "Publish toolpath preview"),
              "B did not leave the expected publication history");
        document->undo();
        check(!document->getDBInstance(oldPreviewId), "Undo publication B revived A");
        check(history.getNextUndoDescription() == "Commit source transform before replacing Preview", "Missing source transform history");
        document->undo();
        check(history.getNextUndoDescription() == "Publish toolpath preview", "Missing original A publication history");
        document->undo();
        document->redo();
        const bool restoredSame = document->getDBInstance(oldPreviewId) == original.preview;
        if (!restoredSame || original.preview->getVisible() || !original.preview->getPrintGCodePath().empty())
            std::cerr << "Replay legacy=" << legacy << " same=" << restoredSame
                      << " visible=" << original.preview->getVisible() << " print=" << original.preview->getPrintGCodePath() << '\n';
        check(document->getDBInstance(oldPreviewId) == original.preview && !original.preview->getVisible() &&
              original.preview->getPreviewArtifactPath().empty() && original.preview->getPrintGCodePath().empty() &&
              original.preview->getPrintGCode3mfPath().empty(), "Replay did not restore the same hidden, empty Preview");
        drain();
        check(!document->getDBInstance(oldPreviewId), "Replay queue left a retired Preview registered");
        bridge->addToolpathPreview(7, "Retired fixture", original.preview);
        check(bridge->currentToolpathPreview() != original.preview, "Legacy replacement adopted a retired Preview");
        if (bridge->currentToolpathPreview() != next) {
            // Undo removed B, so publish a new result via the same production API.
            next = publishToolpathResult(output(legacy ? "legacy-successor" : "formal-successor", false, false),
                geometry, bridge->beginOutputTask()).preview;
        }
        const auto nextMaterial = next->getMaterial();
        original.preview.reset();
        history.clearHistory();
        drain();
        check(weakPreview.expired() && weakMaterial.expired() && document->getDBInstance(next->getDBInstanceID()) == next &&
              nextMaterial && document->getDBInstance(nextMaterial->getDBInstanceID()) == nextMaterial,
              "Final old Preview/material release affected the distinct successor");
    }

    auto source = output("lease-reentry");
    const auto gcode = source->gcode.path;
    const QString gcodeAlias = fixture.path() + "/./lease-reentry.gcode";
    const QString package = fixture.filePath("retiring.gcode.3mf");
    const QString packageAlias = fixture.path() + "/./retiring.gcode.3mf";
    const QString miss = fixture.filePath("unrelated.gcode");
    write(package, "fixture package");
    source->setArtifacts(gcode, true, package, true);
    const std::weak_ptr<TemporaryPrintOutput> sourceGcode = source->gcode.lease;
    const std::weak_ptr<TemporaryPrintOutput> sourcePackage = source->package.lease;
    check(publishToolpathResult(source, geometry, bridge->beginOutputTask()).accepted, "Publish the lease-bearing Preview A");
    source.reset();
    {
        auto motion = DocumentManager::instance()->transactionDocument().beginTransaction("Invalidate the lease-bearing A").value();
        translate();
        motion.commit();
    }
    std::shared_ptr<ToolpathPreviewDB> cPreview;
    unsigned callbacks = 0;
    const auto duringStop = QObject::connect(bridge, &SlicingPreviewBridge::playbackStopRequested, bridge, [&] {
        if (callbacks++ != 0) return;
        check(!bridge->currentOutput() && !bridge->canExportPrintOutput("gcode") && !bridge->findOutputLease(miss),
              "Retirement scope leaked old export eligibility or a non-matching path");
        cPreview = installLegacy(gcodeAlias, packageAlias);
    });
    auto bOutput = output("lease-replacement-b", true, false);
    const auto bPath = bOutput->gcode.path;
    const auto bResult = publishToolpathResult(std::move(bOutput), geometry, bridge->beginOutputTask());
    QObject::disconnect(duringStop);
    check(!bResult.accepted && !QFile::exists(bPath) && cPreview && bridge->currentToolpathPreview() == cPreview &&
          bridge->currentOutput()->gcode.lease == sourceGcode.lock() && bridge->currentOutput()->package.lease == sourcePackage.lock(),
          "Reentrant C did not keep A's canonical leases or prevent B");
    auto pinned = bridge->currentOutput();
    bridge->clearPreview();
    drain();
    check(!bridge->findOutputLease(gcodeAlias) && !bridge->findOutputLease(packageAlias) &&
          QFile::exists(gcode) && QFile::exists(package), "Old notification scope outlived cleanup or released held files");
    pinned.reset();
    check(!QFile::exists(gcode) && !QFile::exists(package), "Files outlived their final lease holder");
    // Notifications emitted late in clear may also accept C synchronously.
    for (const auto signal : {&SlicingPreviewBridge::previewPanelVisibleChanged, &SlicingPreviewBridge::isLoadingChanged,
                              &SlicingPreviewBridge::currentToolpathPreviewChanged}) {
        auto old = output("clear-reentry");
        const auto path = old->gcode.path;
        const std::weak_ptr<TemporaryPrintOutput> lease = old->gcode.lease;
        check(publishToolpathResult(std::move(old), geometry, bridge->beginOutputTask()).accepted,
              "Install the source for a reentrant clear");
        bridge->beginPreviewLoad("old-loading-artifact");
        std::shared_ptr<ToolpathPreviewDB> successor;
        bool callback = false;
        const auto connectResult = QObject::connect(bridge, signal, bridge, [&] {
            if (callback) return;
            callback = true;
            check(!bridge->currentOutput() && !bridge->previewPanelVisible() && !bridge->isLoading(),
                  "Clear signalled before detaching its panel or loading state");
            successor = installLegacy(path, {});
        });
        bridge->clearPreview();
        QObject::disconnect(connectResult);
        check(callback && bridge->currentToolpathPreview() == successor && bridge->previewPanelVisible() &&
              bridge->previewArtifactPath() == "compatibility-artifact" &&
              bridge->currentOutput()->gcode.lease == lease.lock(), "Clear overwrote fields installed by a later result");
        bridge->clearPreview();
        drain();
        check(!QFile::exists(path), "Reentrant clear retained a dead file lease");
    }

    auto old = output("import-reentry");
    const auto importPath = old->gcode.path;
    write(importPath, "G90\nM83\nG1 Z0.2 F3000\n;TYPE:Sparse infill\nG1 X10 E1 F600\nG1 X20 E1\n");
    const auto alias = fixture.path() + "/./import-reentry.gcode";
    const std::weak_ptr<TemporaryPrintOutput> importLease = old->gcode.lease;
    check(publishToolpathResult(std::move(old), geometry, bridge->beginOutputTask()).accepted, "Install import source A");
    {
        auto motion = DocumentManager::instance()->transactionDocument().beginTransaction("Invalidate A before G-code import reentry").value();
        translate();
        motion.commit();
    }
    GCodeImportHandler importer;
    QObject::connect(&importer, &IActionHandlerBase::requestResume, &importer, [&] { importer.onResume(); });
    QSignalSpy imported(&importer, &GCodeImportHandler::importCompleted);
    auto importAction = std::make_shared<ActionContext>();
    importAction->setActionCode("load_gcode_file");
    importAction->setParams({{"filePath", alias}, {"confirm", true}});
    bool importStarted = false;
    const auto importDuringStop = QObject::connect(bridge, &SlicingPreviewBridge::playbackStopRequested, bridge, [&] {
        if (importStarted) return;
        importStarted = true;
        importer.onEnter(importAction);
        importer.onSuspend();
    });
    const auto rejectedForImport = publishToolpathResult(output("import-replacement-b", true, false), geometry, bridge->beginOutputTask());
    QObject::disconnect(importDuringStop);
    check(importStarted && !rejectedForImport.accepted && !importAction->hasError() && QFile::exists(importPath),
          "The real G-code handler failed to keep the reentrant input alive");
    for (int attempt = 0; attempt < 200 && imported.isEmpty(); ++attempt) QTest::qWait(10);
    check(imported.count() == 1 && imported.first().at(1).toBool() && bridge->currentOutput() &&
          bridge->currentOutput()->gcode.lease == importLease.lock() && QFile::exists(importPath),
          "G-code reentry did not install file C with the source lease");
    importer.onExit();
    bridge->clearPreview();
    drain();
    check(!QFile::exists(importPath), "Imported input survived its last lease");
    const auto installed = publishToolpathResult(output("material-deletion-reentry"), geometry, bridge->beginOutputTask());
    check(installed.accepted && installed.preview && installed.preview->getMaterial(), "Install reentrant material fixture");
    const auto retiredId = installed.preview->getDBInstanceID();
    const auto materialId = installed.preview->getMaterial()->getDBInstanceID();
    std::unique_ptr<TransactionGuard> reentrantTool;
    const auto observation = document->addChangeListener([&](const auto& change) {
        if (change.changeType == ChangeType::OBJECT_DELETED && change.id == materialId)
            reentrantTool = std::make_unique<TransactionGuard>(history.beginTransaction("Tool opens during material deletion").value());
    });
    bridge->clearPreview();
    document->removeChangeListener(observation);
    check(reentrantTool && (history.transactionState() != GeoPlatform::Document::TransactionState::Idle) && !bridge->currentOutput() &&
          document->getDBInstance(retiredId) == installed.preview && !document->getDBInstance(materialId),
          "Remaining Preview cleanup ran inside a reentrant document transaction");
    reentrantTool->rollback();
    bridge->notifyDocumentEditFinished();
    drain();
    check(!document->getDBInstance(retiredId), "Reentrant tool completion did not resume Preview unregister");

    // Reject stale or malformed input at both production publication boundaries.
    const auto unrelated = output("unrelated-output", false, false);
    check(publishToolpathResult(unrelated, {}, bridge->beginOutputTask()).accepted, "Install unrelated file output");
    auto stale = output("late-candidate");
    const auto latePath = stale->gcode.path;
    const auto staleEpoch = bridge->beginOutputTask();
    {
        auto tool = DocumentManager::instance()->transactionDocument().beginTransaction("Model edit concurrent with a finished backend").value();
        translate();
        check(!publishToolpathResult(stale, {}, staleEpoch).accepted && (history.transactionState() != GeoPlatform::Document::TransactionState::Idle),
              "Direct publication committed an already open model edit");
        tool.commit();
    }
    const auto lateResult = publishToolpathResult(std::move(stale), {}, staleEpoch);
    check(!lateResult.accepted && bridge->acceptsPublication(staleEpoch) && bridge->currentOutput() == unrelated && !QFile::exists(latePath),
          "A late source matrix was accepted or invalidated an unrelated result");
    auto invalid = output("invalid-source-matrix");
    (*invalid->sourceTransforms)[0].matrix[0] = std::numeric_limits<double>::infinity();
    check(!publishToolpathResult(std::move(invalid), {}, staleEpoch).accepted &&
          bridge->currentOutput() == unrelated, "A non-finite source snapshot passed prepare");
    auto changedBeforeCommit = output("final-source-check");
    const auto previousTransform = model->getTransform();
    const auto finalResult = publishToolpathResult(std::move(changedBeforeCommit), geometry, staleEpoch, [&](auto stage) {
        if (stage == PreviewPublicationStage::Commit) translate();
    });
    check(!finalResult.accepted && model->getTransform() == previousTransform && bridge->currentOutput() == unrelated,
          "Final source matrix check did not roll back the candidate publication");
    bridge->clearPreview();
    drain();

    // A shared multipart mesh keeps its local transform, role and instance ownership.
    const auto primary = graph.parts.front();
    const auto read = primary->geometry()->read();
    auto copy = vtkSmartPointer<vtkPolyData>::New();
    copy->DeepCopy(&const_cast<vtkPolyData&>(read.polyData()));
    ModelGraphUtil::PartCreateInfo additionalPart;
    additionalPart.name = "Second printable part";
    additionalPart.geometry = copy;
    additionalPart.orderIndex = 1;
    additionalPart.localTransform.setPosition({7, 4, 0});
    const auto additional = ModelGraphUtil::addPart(graph.object->getDBInstanceID(), additionalPart);
    check(bool(additional), "Could not add a second printable part");
    additionalPart.name = "Support modifier";
    additionalPart.role = ModelPartRole::ParameterModifier;
    additionalPart.orderIndex = 2;
    additionalPart.localTransform.setPosition({0, 0, -50});
    const auto modifier = ModelGraphUtil::addPart(graph.object->getDBInstanceID(), additionalPart);
    check(bool(modifier), "Could not add a nonprinting part");
    info.printBedId = bedId;
    const auto second = ModelGraphUtil::createInstance(graph.object->getDBInstanceID(), info);
    check(bool(second), "Could not add a second instance to the target plate");
    model->setTransform(info.transform);
    history.clearHistory();
    check(orient() == 2, "One orientation action did not update both instances");
    const auto committedTransform = model->getTransform();
    const auto supportZ = PrintBedPlacementUtil::plateToScene(*bed, bed->getOrigin()).z;
    check(committedTransform == second->getTransform() &&
          std::abs(model->modelPartBoundsAt(committedTransform.getMatrix()).min.z - supportZ) < 0.01f &&
          additional->getLocalTransform().getPosition().z == 0 &&
          modifier->getLocalTransform().getPosition().z == -50, "Multipart orientation changed local input or missed the bed");
    document->undo();
    check(model->getTransform() == info.transform && second->getTransform() == info.transform &&
          other->getTransform() == otherTransform && !history.canUndo(), "One Undo did not restore the entire plate");
    document->redo();
    check(model->getTransform() == committedTransform && second->getTransform() == committedTransform,
          "One Redo did not restore both committed placements");
    drain();

    const auto emptyBed = trans::TransDB::create<PrintBedDB>();
    emptyBed->setTemplateDBId(definition->getDBInstanceID());
    const auto tryOrient = [&](DBInstanceID target) {
        ProjectControlHandler handler;
        auto context = std::make_shared<ActionContext>();
        context->setActionCode("model.autoOrient");
        context->setParam("printBedId", target.toQString());
        handler.onEnter(context);
        return context->hasError();
    };
    const auto beforeEmpty = history.getUndoTransactionSummary().id;
    check(tryOrient(emptyBed->getDBInstanceID()) && history.getUndoTransactionSummary().id == beforeEmpty,
          "An empty plate was accepted or changed history");
    const auto flat = ModelGraphUtil::createSinglePartObject({"Flat fixture"}, std::vector<GeomTriangle>{{a,c,b}},
        info);
    check(bool(flat) && bool(flat.instance), "Could not create a valid planar mesh fixture");
    model->setTransform(info.transform);
    const auto beforeFlat = history.getUndoTransactionSummary().id;
    check(tryOrient(bedId) && model->getTransform() == info.transform && second->getTransform() == committedTransform &&
          history.getUndoTransactionSummary().id == beforeFlat, "A degenerate hull partially changed the target plate");
    drain();

    std::cout << "Orientation, source snapshots, deferred settlement, retirement replay and path leases passed\n";
}

}

int run(int argc, char** argv) {
    QQuickStyle::setStyle("SmoothUI");
    QGuiApplication app(argc, argv);
    try {
        QTemporaryDir fixture;
        const bool highSupportFixture = app.arguments().contains("--support-plate-replay-high");
        if (highSupportFixture || app.arguments().contains("--support-plate-replay-only")) {
            if (qEnvironmentVariableIsSet("GEOPLATFORM_MANUAL_SUPPORT_PICK_TIMING"))
                Log::setup(argv, "PrintPlateMoveFrontSupportCheck", static_cast<int>(LogLevel::Info));
            checkManualSupportPlateReplay(highSupportFixture);
            return 0;
        }
        if (app.arguments().contains("--plate-move-front-only")) {
            checkMovePrintPlate(fixture);
            return 0;
        }
        if (app.arguments().contains("--plate-delete-compact-only")) {
            NotificationManager::initialize(app);
            checkCompactPrintPlate(fixture);
            return 0;
        }
        const bool rename = app.arguments().contains("--plate-rename-only");
        if (rename || app.arguments().contains("--plate-lock-only")) {
            checkPlateEdit(fixture, rename);
            return 0;
        }
        DBInstanceID throwFor;
        unsigned thrown = 0;
        auto* document = DocumentManager::instance();
        const auto listener = document->addChangeListener([&](const auto& change) {
            if (throwFor.isValid() && change.id == throwFor && change.propertyName == "Transform") {
                ++thrown;
                throw std::runtime_error("Stop Transform batch before later listeners");
            }
        });
        const auto removeListener = qScopeGuard([&] { document->removeChangeListener(listener); });
        if (app.arguments().contains("--orientation-only")) {
            GeoPlatform::DBRelations::PrintBedRelations::registerRelations();
            ToolpathPreviewRelations::registerRelations();
            checkOrientOutputLifecycle(fixture, SlicingPreviewBridge::instance(), throwFor, thrown);
            return 0;
        }
        if (app.arguments().contains("--preview-plates-only")) {
            checkPreviewPlates(fixture);
            return 0;
        }
        if (app.arguments().contains("--plate-output")) {
            checkPlateOutputReplay(fixture, SlicingPreviewBridge::instance());
            return 0;
        }
        throw std::runtime_error("Unknown plate or output case");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
} // namespace plates

namespace document {
namespace {

void require(bool condition, const char* message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <typename Function>
void requireThrows(Function&& function, const char* message)
{
    try {
        std::forward<Function>(function)();
    } catch (const std::runtime_error&) {
        return;
    }
    throw std::runtime_error(message);
}

class AppDBValueProbe final : public trans::TransDB {
public:
    void populate()
    {
        Transform transform;
        transform.setPosition(Vector3(4.0f, 5.0f, 6.0f));
        transform.rotateZ(30.0f);

        setProperty(vector2Prop(), Vector2(1.0f, 2.0f));
        setProperty(vector3Prop(), Vector3(3.0f, 4.0f, 5.0f));
        setProperty(vector4Prop(), Vector4(6.0f, 7.0f, 8.0f, 9.0f));
        setProperty(colorProp(), Color(0.1f, 0.2f, 0.3f, 0.4f));
        setProperty(polygonProp(), Polygon2{{0.0f, 1.0f}, {2.0f, 3.0f}});
        setProperty(transformProp(), transform);
        setProperty(dbIdProp(), DBInstanceID(42));
        setProperty(dbIdsProp(), std::vector<DBInstanceID>{DBInstanceID(42), DBInstanceID(83)});
        setProperty(colorModeProp(),
                    GeoPlatform::ToolpathPreviewColorMode::Acceleration);
        setProperty(sourceScopeProp(),
                    GeoPlatform::ToolpathPreviewSourceScope::SingleModel);
    }

    void clearDbIds() { setProperty(dbIdsProp(), std::vector<DBInstanceID>{}); }
    Vector2 vector2() const { return getProperty<Vector2>(vector2Prop()); }
    Vector3 vector3() const { return getProperty<Vector3>(vector3Prop()); }
    Vector4 vector4() const { return getProperty<Vector4>(vector4Prop()); }
    Color color() const { return getProperty<Color>(colorProp()); }
    Polygon2 polygon() const { return getProperty<Polygon2>(polygonProp()); }
    Transform transform() const { return getProperty<Transform>(transformProp()); }
    DBInstanceID dbId() const { return getProperty<DBInstanceID>(dbIdProp()); }
    std::vector<DBInstanceID> dbIds() const { return getProperty<std::vector<DBInstanceID>>(dbIdsProp()); }
    GeoPlatform::ToolpathPreviewColorMode colorMode() const
    {
        return getProperty<GeoPlatform::ToolpathPreviewColorMode>(colorModeProp());
    }
    GeoPlatform::ToolpathPreviewSourceScope sourceScope() const
    {
        return getProperty<GeoPlatform::ToolpathPreviewSourceScope>(sourceScopeProp());
    }

private:
    static const trans::Prop& vector2Prop()
    {
        static const trans::Prop value(typeid(AppDBValueProbe), "vector2");
        return value;
    }
    static const trans::Prop& vector3Prop()
    {
        static const trans::Prop value(typeid(AppDBValueProbe), "vector3");
        return value;
    }
    static const trans::Prop& vector4Prop()
    {
        static const trans::Prop value(typeid(AppDBValueProbe), "vector4");
        return value;
    }
    static const trans::Prop& colorProp()
    {
        static const trans::Prop value(typeid(AppDBValueProbe), "color");
        return value;
    }
    static const trans::Prop& polygonProp()
    {
        static const trans::Prop value(typeid(AppDBValueProbe), "polygon");
        return value;
    }
    static const trans::Prop& transformProp()
    {
        static const trans::Prop value(typeid(AppDBValueProbe), "transform");
        return value;
    }
    static const trans::Prop& dbIdProp()
    {
        static const trans::Prop value(typeid(AppDBValueProbe), "dbId");
        return value;
    }
    static const trans::Prop& dbIdsProp()
    {
        static const trans::Prop value(typeid(AppDBValueProbe), "dbIds");
        return value;
    }
    static const trans::Prop& colorModeProp()
    {
        static const trans::Prop value(typeid(AppDBValueProbe), "colorMode");
        return value;
    }
    static const trans::Prop& sourceScopeProp()
    {
        static const trans::Prop value(typeid(AppDBValueProbe), "sourceScope");
        return value;
    }
};

} // namespace

int serialization(int argc, char* argv[])
{
    QCoreApplication application(argc, argv);

    try {
        const auto slicingConfig = GeoPlatform::SlicingConfigDB::createDefault();
        requireThrows(
            [&] { (void)trans::serializeState(*slicingConfig); },
            "SlicingConfigDB construction must not implicitly register codecs");

        GeoPlatform::AppDB::registerModule();
        GeoPlatform::AppDB::registerModule();

        const QColor preciseColor = QColor::fromRgba64(
            QRgba64::fromRgba64(0x1234, 0x5678, 0x9abc, 0xdef0));
        const std::vector<GeoPlatform::SlicingConfigDB::Filament> filaments{
            {3, "preset-a", "Preset A", "Vendor", "PLA", preciseColor, 1.75},
            {7, "preset-b", "Preset B", "Vendor", "PETG", QColor{}, 2.85}};
        slicingConfig->setFilaments(filaments);

        const trans::SerializedState slicingState =
            trans::serializeState(*slicingConfig);
        const auto restoredConfig = GeoPlatform::SlicingConfigDB::createDefault();
        trans::deserializeState(*restoredConfig, slicingState);
        require(restoredConfig->getFilaments() == filaments,
                "Filament FIELD value did not survive round trip");
        require(trans::serializeState(*restoredConfig) == slicingState,
                "Restored SlicingConfigDB bytes are not deterministic");

        const auto probe = trans::TransDB::create<AppDBValueProbe>();
        probe->populate();
        const trans::SerializedState probeState = trans::serializeState(*probe);

        const auto restoredProbe = trans::TransDB::create<AppDBValueProbe>();
        restoredProbe->populate();
        restoredProbe->clearDbIds();
        trans::deserializeState(*restoredProbe, probeState);

        require(restoredProbe->vector2() == probe->vector2(),
                "Vector2 codec failed");
        require(restoredProbe->vector3() == probe->vector3(),
                "Vector3 codec failed");
        require(restoredProbe->vector4() == probe->vector4(),
                "Vector4 codec failed");
        require(restoredProbe->color() == probe->color(), "Color codec failed");
        require(restoredProbe->polygon() == probe->polygon(),
                "Polygon2 codec failed");
        require(restoredProbe->transform() == probe->transform(),
                "Transform codec failed");
        require(restoredProbe->dbId() == probe->dbId(),
                "DBInstanceID codec failed");
        require(restoredProbe->dbIds() == probe->dbIds(), "DBInstanceID vector codec failed");
        require(restoredProbe->colorMode() == probe->colorMode(),
                "ToolpathPreviewColorMode codec failed");
        require(restoredProbe->sourceScope() == probe->sourceScope(),
                "ToolpathPreviewSourceScope codec failed");
        require(trans::serializeState(*restoredProbe) == probeState,
                "Restored AppDB FIELD value bytes are not deterministic");

        std::cout << "AppDB serialization registration checks passed\n";
        return EXIT_SUCCESS;
    } catch (const std::exception& exception) {
        std::cerr << exception.what() << '\n';
        return EXIT_FAILURE;
    }
}
} // namespace document

namespace project {
namespace {
void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
ModelGraphUtil::CreateResult createTestBoxModel() {
    auto cube = vtkSmartPointer<vtkCubeSource>::New();
    cube->SetXLength(2); cube->SetYLength(2); cube->SetZLength(2);
    auto triangles = vtkSmartPointer<vtkTriangleFilter>::New();
    triangles->SetInputConnection(cube->GetOutputPort());
    triangles->Update();
    return ModelGraphUtil::createSinglePartObject(
        {"test model", "test://project", "test", true}, triangles->GetOutput(),
        ModelGraphUtil::InstanceCreateInfo{});
}
void checkSemantics() {
    auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("semantic fixture").value();
    auto graph = createTestBoxModel();
    require(bool(graph), "cannot create model fixture");
    graph.object->setDefaultFilamentSlot(2);
    graph.object->setProjectSemantics("{\"version\":1,\"scope\":\"object\",\"settings\":{}}");
    graph.parts.front()->setRole(static_cast<int>(ModelPartRole::ParameterModifier));
    graph.parts.front()->setProjectSemantics("part settings retained");
    graph.parts.front()->setSurfaceAnnotations("facet data");
    graph.parts.front()->setAnnotationsTopologyFingerprint("source topology");
    graph.parts.front()->setAnnotationsSourceTriangleCount(12);
    graph.parts.front()->setFilamentBindingMode(static_cast<int>(ModelFilamentBindingMode::InheritObject));
    auto config = GeoPlatform::SlicingConfigDB::createDefault();
    config->setDefaultFilamentSlot(1);
    require(GeoPlatform::Slicing::resolveModelFilamentSlot(*graph.parts.front(), config.get(), 2).effectiveSlot == 2,
            "part did not inherit object filament");
    graph.parts.front()->setFilamentBindingMode(static_cast<int>(ModelFilamentBindingMode::InheritProjectDefault));
    require(GeoPlatform::Slicing::resolveModelFilamentSlot(*graph.parts.front(), config.get(), 2).effectiveSlot == 1,
            "existing use-project-default behavior changed");
    auto objectCopy = std::dynamic_pointer_cast<ModelObjectDB>(graph.object->clone());
    auto partCopy = std::dynamic_pointer_cast<ModelPartDB>(graph.parts.front()->clone());
    require(objectCopy->getDefaultFilamentSlot() == 2 && objectCopy->getProjectSemantics() == graph.object->getProjectSemantics(),
            "object clone lost project semantics");
    require(partCopy->getSurfaceAnnotations() == "facet data" && partCopy->getRole() == 4,
            "part clone lost annotations or modifier role");
    auto serialized = graph.parts.front()->serialize();
    require(partCopy->deserialize(serialized) && partCopy->getRole() == static_cast<int>(ModelPartRole::ParameterModifier),
            "part property serialization lost project fields");
    const auto rawPart = trans::serializeState(*graph.parts.front());
    partCopy->setProjectSemantics("changed after capture");
    trans::deserializeState(*partCopy, rawPart);
    require(partCopy->getProjectSemantics() == "part settings retained" &&
            partCopy->getSurfaceAnnotations() == "facet data" &&
            partCopy->getRole() == 4,
            "existing raw DB serialization lost imported part state");
    transaction.commit();
}

void checkPublication() {
    auto* doc = DocumentManager::instance();
    auto& history = DocumentManager::instance()->transactionDocument();
    ModelGraphUtil::CreateResult original;
    { auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("old project").value(); original = createTestBoxModel(); transaction.commit(); }
    { auto edit = DocumentManager::instance()->transactionDocument().beginTransaction("old edit").value(); original.object->setDefaultFilamentSlot(2); edit.commit(); }
    require(history.undo(), "cannot prepare redo history");
    doc->flushPendingChanges();
    const auto oldUndo = history.getUndoStackSize(), oldRedo = history.getRedoStackSize();
    const auto originalId = original.object->getDBInstanceID();
    int events = 0, callbacks = 0;
    bool checkingCommit = false, coherent = true;
    ModelGraphUtil::CreateResult published;
    std::shared_ptr<GeoPlatform::SlicingConfigDB> publishedConfig;
    std::shared_ptr<PrintBedDB> publishedBed;
    const auto publishedStateCoherent = [&] {
        return !doc->getDBInstance(originalId) &&
            published.object && published.parts.front()->object() == published.object &&
            published.parts.front()->getProjectSemantics() == "published parameters" &&
            publishedConfig && publishedBed &&
            publishedConfig->getActivePrintBedDBId() == publishedBed->getDBInstanceID() &&
            publishedConfig->getDefaultFilamentSlot() == 2 &&
            published.instance->getSlicingConfigDBId() == publishedConfig->getDBInstanceID();
    };
    const auto listener = doc->addChangeListener([&](const auto&) {
        ++events;
        if (checkingCommit) coherent = coherent && publishedStateCoherent();
    });
    const auto callback = history.addTransactionCommittedListener([&](const auto&) {
        ++callbacks;
        if (checkingCommit) coherent = coherent && publishedStateCoherent();
    });
    {
        auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("rejected project").value();
        original.object->setDefaultFilamentSlot(3);
        require(ModelGraphUtil::removeObject(originalId), "cannot stage old project deletion");
        auto added = createTestBoxModel();
        require(bool(added), "cannot stage project graph");
        require(events > 0 && callbacks == 0, "normal lifecycle notifications were suppressed");
        const auto rejectedId = added.object->getDBInstanceID();
        const std::weak_ptr<ModelObjectDB> rejectedObject = added.object;
        const std::weak_ptr<ModelInstanceDB> rejectedInstance = added.instance;
        const std::weak_ptr<ModelPartDB> rejectedPart = added.parts.front();
        bool deletionNotified = false, obsoletePropertyNotified = false;
        const auto rejectedListener = doc->addChangeListener([&](const auto& change) {
            if (change.id != rejectedId) return;
            deletionNotified |= change.changeType == ChangeType::OBJECT_DELETED;
            obsoletePropertyNotified |= change.changeType == ChangeType::PROPERTY_CHANGED &&
                !doc->getDBInstance(rejectedId);
        });
        const auto stopListening = qScopeGuard([&] { doc->removeChangeListener(rejectedListener); });
        added.object->setDefaultFilamentSlot(4);
        require(ModelGraphUtil::removeObject(rejectedId), "cannot clean up the rejected graph");
        added = {};
        transaction.rollback();
        require(rejectedObject.expired() && rejectedInstance.expired() && rejectedPart.expired(),
                "rollback retained an unregistered graph before the notification queue was drained");
        doc->rebuildRelationsFromReferenceFields();
        doc->flushPendingChanges();
        require(!doc->getDBInstance(rejectedId) && deletionNotified && !obsoletePropertyNotified,
                "rejected graph lost its deletion notice or emitted an obsolete property notice");
    }
    require(callbacks == 0, "rollback emitted a committed transaction");
    require(doc->getDBInstance(originalId) == original.object && original.parts.front()->object() == original.object,
            "rollback did not restore old graph ownership");
    require(original.object->getDefaultFilamentSlot() == 0, "rollback did not restore old property");
    require(history.getUndoStackSize() == oldUndo && history.getRedoStackSize() == oldRedo,
            "rollback changed old undo/redo history");
    {
        auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("committed project").value();
        auto bed = trans::TransDB::create<PrintBedDB>();
        publishedBed = bed;
        publishedConfig = GeoPlatform::SlicingConfigDB::createDefault();
        publishedConfig->setActivePrintBedDBId(bed->getDBInstanceID());
        publishedConfig->setDefaultFilamentSlot(2);
        require((history.transactionState() != GeoPlatform::Document::TransactionState::Idle) && history.getUndoStackSize() == oldUndo,
                "bed initialization prematurely committed the project transaction");
        require(ModelGraphUtil::removeObject(originalId), "cannot replace old project");
        auto graph = createTestBoxModel();
        graph.parts.front()->setProjectSemantics("published parameters");
        published = graph;
        graph.instance->setSlicingConfigDBId(publishedConfig->getDBInstanceID());
        checkingCommit = true;
        transaction.commit();
        require(events > 0 && callbacks == 1, "normal notifications or transaction callback were lost");
        history.clearHistory();
        doc->flushPendingChanges();
        require(!history.canUndo() && !history.canRedo(), "project boundary retained old history");
    }
    require(events > 0 && callbacks == 1, "App publication duplicated transaction callbacks or lost document events");
    require(coherent, "observer saw a mixed project graph/configuration projection");
    history.removeTransactionCommittedListener(callback);
    doc->removeChangeListener(listener);
}

void checkCoordinates() {
    auto* doc = DocumentManager::instance();
    auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("second plate").value();
    auto definition = trans::TransDB::create<PrintBedTemplateDB>();
    definition->setWidth(200); definition->setHeight(200); definition->setOrigin({10,20,0});
    auto bed = trans::TransDB::create<PrintBedDB>();
    bed->setTemplateDBId(definition->getDBInstanceID());
    bed->setDisplayName("Imported plate name");
    bed->setProjectSemantics("plate settings");
    const auto clone = std::dynamic_pointer_cast<PrintBedDB>(bed->clone());
    require(clone && clone->getDisplayName() == "Imported plate name" &&
            clone->getProjectSemantics() == "plate settings",
            "plate clone lost its name or slicing settings");
    const AutoRegisterDB& documentObject = *bed;
    const auto properties = documentObject.serialize();
    require(properties.value("displayName").toString() == "Imported plate name" &&
            !properties.contains("PlateName") && !properties.contains("PlateLocked"),
            "plate state retains duplicate names or an unused lock flag");
    Transform bedTransform; bedTransform.translate({240,0,0}); bed->setTransform(bedTransform);
    auto graph = createTestBoxModel();
    graph.instance->setParentPrintBedDBId(bed->getDBInstanceID());
    Transform pose; pose.translate({270,50,1}); graph.instance->setTransform(pose);
    const auto local = PrintBedPlacementUtil::instancePlateMatrix(*graph.instance);
    require(std::abs(local(0,3)-30) < 1e-5 && std::abs(local(1,3)-50) < 1e-5,
            "slice matrix retained plate display offset");
    require(graph.instance->worldBounds().min.x > 260, "world bounds removed plate display offset");
    auto config = GeoPlatform::SlicingConfigDB::createDefault();
    config->setActivePrintBedDBId(bed->getDBInstanceID());
    doc->flushPendingChanges();
    require(!config->reportRelations().empty(), "active plate reference omitted from copy graph");
    transaction.commit();
}


}
int semantics(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    GeoPlatform::AppDB::registerModule();
    GeoPlatform::DBRelations::registerModule();
    try {
        checkSemantics(); checkPublication(); checkCoordinates();
        std::cout << "Project document semantics, rollback/publication and plate coordinates verified\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; return 1;
    }
}
} // namespace project

namespace temporary {
namespace {

int fail(const char* message) {
    std::cerr << message << '\n';
    return 1;
}

} // namespace

int lifetime() {
    GeoPlatform::DBRelations::registerModule();
    auto* document = DocumentManager::instance();
    auto& transactions = DocumentManager::instance()->transactionDocument();
    transactions.clearHistory();

    auto persistent = AutoRegisterDB::create<GlbDB>();
    if (!persistent || persistent->isTempDB() ||
        persistent->getDBInstanceID().getValue() <= 0) {
        return fail("Persistent GlbDB did not receive a positive instance ID");
    }

    DBInstanceID firstTempId;
    DBInstanceID secondTempId;
    std::vector<DBInstanceID> scopedTempIds;
    bool observedPreviewCreation = false;
    bool previewWasInvisibleAtRegistration = false;
    const auto listenerId = document->addChangeListener(
        [&](const DocumentManager::ChangeNotification& change) {
            if (observedPreviewCreation ||
                change.changeType != ChangeType::OBJECT_CREATED ||
                change.dbType != AppDBTypes::GLB_DB || !change.id.isTemp()) {
                return;
            }
            const auto glb = std::dynamic_pointer_cast<GlbDB>(
                document->getDBInstance(change.id));
            observedPreviewCreation = true;
            previewWasInvisibleAtRegistration =
                glb && !glb->getVisible() && !glb->isPickable();
        });
    {
        TempDBScope scope;
        auto first = scope.create<GlbDB>(
            GlbDB::CreationOptions{false, false});
        auto second = scope.create<GlbDB>();
        if (!first || !second || !first->isTempDB() || !second->isTempDB()) {
            return fail("Temporary GlbDB instances did not report temporary lifetime");
        }
        if (first->getTypeID() != persistent->getTypeID() ||
            second->getTypeID() != persistent->getTypeID()) {
            return fail("Temporary and persistent instances changed DB type");
        }

        firstTempId = first->getDBInstanceID();
        secondTempId = second->getDBInstanceID();
        if (firstTempId.getValue() != -1 ||
            secondTempId.getValue() >= firstTempId.getValue()) {
            return fail("Temporary IDs must start at -1 and decrease");
        }
        if (document->getDBInstance(firstTempId) != first ||
            document->getDBInstance(secondTempId) != second) {
            return fail("Temporary instances were not registered in DocumentManager");
        }
        if (!observedPreviewCreation || !previewWasInvisibleAtRegistration) {
            return fail("Preview GlbDB was visible when OBJECT_CREATED was published");
        }

        transactions.clearHistory();
        first->setVisible(false);
        if (transactions.getUndoStackSize() != 0) {
            return fail("A change outside TransactionGuard entered undo history");
        }
        first->setVisible(true);

        {
            auto guard = DocumentManager::instance()->transactionDocument().beginTransaction("temporary instance visibility").value();
            first->setVisible(false);
            guard.commit();
        }
        if (transactions.getUndoStackSize() != 1 || first->getVisible()) {
            return fail("Temporary instance change was not recorded by TransactionGuard");
        }
        if (!transactions.undo() || !first->getVisible()) {
            return fail("Temporary instance property change could not be undone");
        }
        if (!transactions.redo() || first->getVisible()) {
            return fail("Temporary instance property change could not be redone");
        }

        transactions.clearHistory();
        scopedTempIds = scope.ids();
        if (scopedTempIds.size() != 4) {
            return fail("TempDBScope did not track the temporary DB instances");
        }
        // This test chooses transient teardown explicitly; TempDBScope itself
        // remains neutral and follows whichever guard the caller provides.
        TransientUpdateGuard cleanupGuard;
        scope.clear();
    }
    document->removeChangeListener(listenerId);

    for (const DBInstanceID id : scopedTempIds) {
        if (document->getDBInstance(id)) {
            return fail("TempDBScope did not unregister every temporary instance");
        }
    }

    transactions.clearHistory();
    TempDBScope lifecycleScope;
    DBInstanceID lifecycleId;
    {
        auto guard = DocumentManager::instance()->transactionDocument().beginTransaction("temporary instance creation").value();
        const auto temporary = lifecycleScope.create<GlbDB>();
        if (!temporary) {
            return fail("Could not create temporary DB inside TransactionGuard");
        }
        lifecycleId = temporary->getDBInstanceID();
        guard.commit();
    }
    if (transactions.getUndoStackSize() != 1 ||
        !document->getDBInstance(lifecycleId)) {
        return fail("Temporary DB creation was not recorded by TransactionGuard");
    }
    if (transactions.getUndoTransactionSummary().changeCount < 2) {
        return fail("Temporary DB construction polluted lifecycle history with initial properties");
    }
    if (!transactions.undo() || document->getDBInstance(lifecycleId)) {
        return fail("Temporary DB creation could not be undone while scope was alive");
    }
    if (!transactions.redo() || !document->getDBInstance(lifecycleId)) {
        return fail("Temporary DB creation could not be redone while scope was alive");
    }
    transactions.clearHistory();
    {
        auto guard = transactions.beginTransaction("temporary instance removal").value();
        lifecycleScope.clear();
        guard.commit();
    }
    if (document->getDBInstance(lifecycleId)) {
        return fail("TempDBScope did not unregister the temporary DB");
    }
    if (transactions.getUndoStackSize() != 1 ||
        !transactions.undo() || !document->getDBInstance(lifecycleId)) {
        return fail("Temporary DB removal could not be undone");
    }
    if (!transactions.redo() || document->getDBInstance(lifecycleId)) {
        return fail("Temporary DB removal could not be redone");
    }
    transactions.clearHistory();

    document->unregisterDBInstance(persistent->getDBInstanceID());
    return 0;
}
} // namespace temporary

namespace geometry {
namespace {
int fail(const char* message) {
    std::cerr << message << '\n';
    return EXIT_FAILURE;
}

vtkSmartPointer<vtkPolyData> triangle(double xOffset) {
    auto points = vtkSmartPointer<vtkPoints>::New();
    points->InsertNextPoint(xOffset, 0.0, 0.0);
    points->InsertNextPoint(xOffset + 1.0, 0.0, 0.0);
    points->InsertNextPoint(xOffset, 1.0, 0.0);
    const vtkIdType ids[3]{0, 1, 2};
    auto cells = vtkSmartPointer<vtkCellArray>::New();
    cells->InsertNextCell(3, ids);
    auto data = vtkSmartPointer<vtkPolyData>::New();
    data->SetPoints(points);
    data->SetPolys(cells);
    return data;
}

vtkSmartPointer<vtkPolyData> quad() {
    auto points = vtkSmartPointer<vtkPoints>::New();
    points->InsertNextPoint(0.0, 0.0, 0.0);
    points->InsertNextPoint(1.0, 0.0, 0.0);
    points->InsertNextPoint(1.0, 1.0, 0.0);
    points->InsertNextPoint(0.0, 1.0, 0.0);
    const vtkIdType ids[4]{0, 1, 2, 3};
    auto cells = vtkSmartPointer<vtkCellArray>::New();
    cells->InsertNextCell(4, ids);
    auto data = vtkSmartPointer<vtkPolyData>::New();
    data->SetPoints(points);
    data->SetPolys(cells);
    return data;
}

vtkSmartPointer<vtkPolyData> line() {
    auto points = vtkSmartPointer<vtkPoints>::New();
    points->InsertNextPoint(0.0, 0.0, 0.0);
    points->InsertNextPoint(1.0, 0.0, 0.0);
    const vtkIdType ids[2]{0, 1};
    auto cells = vtkSmartPointer<vtkCellArray>::New();
    cells->InsertNextCell(2, ids);
    auto data = vtkSmartPointer<vtkPolyData>::New();
    data->SetPoints(points);
    data->SetLines(cells);
    return data;
}

vtkSmartPointer<vtkPolyData> invalidIndexTriangle() {
    auto data = triangle(0.0);
    const vtkIdType ids[3]{0, 1, 9};
    auto cells = vtkSmartPointer<vtkCellArray>::New();
    cells->InsertNextCell(3, ids);
    data->SetPolys(cells);
    return data;
}

vtkSmartPointer<vtkPolyData> triangleWithDegenerateFacet() {
    auto data = triangle(0.0);
    vtkPoints* points = data->GetPoints();
    points->InsertNextPoint(2.0, 0.0, 0.0);
    points->InsertNextPoint(3.0, 0.0, 0.0);
    points->InsertNextPoint(4.0, 0.0, 0.0);
    const vtkIdType degenerateIds[3]{3, 4, 5};
    data->GetPolys()->InsertNextCell(3, degenerateIds);
    return data;
}

bool firstPointEquals(const ModelGeometryDB::ReadHandle& handle, double x) {
    if (!handle) return false;
    double point[3]{};
    const_cast<vtkPolyData&>(handle.polyData()).GetPoint(0, point);
    return std::abs(point[0] - x) < 1.0e-9;
}

bool rayHits(const ModelGeometryDB& geometry, float x) {
    return geometry.intersectLocalRay(
        Vector3(x, 0.25f, 1.0f), Vector3(0.0f, 0.0f, -1.0f)).has_value();
}
}

int versioning(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    auto geometry = trans::TransDB::create<ModelGeometryDB>();
    if (!geometry) return fail("unable to create ModelGeometryDB");

    auto source = triangle(0.0);
    std::string error;
    if (!geometry->replacePolyData(source, "initial", &error)) {
        return fail("valid triangle was rejected");
    }
    const auto first = geometry->read();
    if (!first || first.revision() == 0 || !firstPointEquals(first, 0.0)) {
        return fail("initial geometry version is invalid");
    }
    source->GetPoints()->SetPoint(0, 50.0, 50.0, 50.0);
    if (!firstPointEquals(geometry->read(), 0.0)) {
        return fail("published geometry changed with its mutable input");
    }

    if (!geometry->replacePolyData(triangle(10.0), "second", &error)) {
        return fail("second valid triangle was rejected");
    }
    const auto second = geometry->read();
    if (second.revision() != first.revision() + 1 ||
        !firstPointEquals(first, 0.0) || !firstPointEquals(second, 10.0)) {
        return fail("geometry handle lifetime or revision is inconsistent");
    }

    auto nanTriangle = triangle(0.0);
    nanTriangle->GetPoints()->SetPoint(
        0, std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0);
    auto degenerate = triangle(0.0);
    degenerate->GetPoints()->SetPoint(2, 2.0, 0.0, 0.0);
    const std::array<vtkSmartPointer<vtkPolyData>, 5> invalidMeshes{
        quad(), line(), invalidIndexTriangle(), nanTriangle, degenerate};
    for (const auto& invalid : invalidMeshes) {
        error.clear();
        if (geometry->replacePolyData(invalid, "invalid", &error) ||
            error.empty() || geometry->read().revision() != second.revision() ||
            !firstPointEquals(geometry->read(), 10.0)) {
            return fail("invalid geometry changed the published version");
        }
    }

    auto compatibleGeometry = trans::TransDB::create<ModelGeometryDB>();
    error.clear();
    if (!compatibleGeometry ||
        !compatibleGeometry->replacePolyData(
            triangleWithDegenerateFacet(), "mixed", &error) ||
        compatibleGeometry->triangleCount() != 2 ||
        !rayHits(*compatibleGeometry, 0.25f)) {
        return fail(
            "geometry with a usable triangle and a degenerate facet was rejected");
    }

    auto& transactions = DocumentManager::instance()->transactionDocument();
    transactions.clearHistory();
    {
        auto guard = DocumentManager::instance()->transactionDocument().beginTransaction("replace model geometry").value();
        if (!geometry->replacePolyData(triangle(20.0), "third", &error)) {
            return fail("transactional geometry replacement failed");
        }
        guard.commit();
    }
    const std::uint64_t thirdRevision = geometry->read().revision();
    if (transactions.getUndoStackSize() != 1 ||
        thirdRevision != second.revision() + 1 ||
        !firstPointEquals(geometry->read(), 20.0) || !rayHits(*geometry, 20.25f) ||
        geometry->localBounds().min.x != 20.0f) {
        return fail("transactional version was not published atomically");
    }
    if (!transactions.undo() || geometry->read().revision() != thirdRevision + 1 ||
        !firstPointEquals(geometry->read(), 10.0) || !rayHits(*geometry, 10.25f) ||
        geometry->localBounds().min.x != 10.0f) {
        return fail("undo did not restore geometry, bounds, and BVH together");
    }
    const std::uint64_t undoRevision = geometry->read().revision();
    if (!transactions.redo() || geometry->read().revision() != undoRevision + 1 ||
        !firstPointEquals(geometry->read(), 20.0) || !rayHits(*geometry, 20.25f) ||
        geometry->localBounds().min.x != 20.0f) {
        return fail("redo did not restore geometry, bounds, and BVH together");
    }

    transactions.clearHistory();
    const auto concurrentBase = geometry->read();
    std::atomic_bool stop{false};
    std::atomic_bool consistent{true};
    std::vector<std::thread> readers;
    for (int index = 0; index < 4; ++index) {
        readers.emplace_back([&] {
            while (!stop.load(std::memory_order_acquire)) {
                const auto handle = geometry->read();
                if (!handle) {
                    consistent.store(false, std::memory_order_release);
                    break;
                }
                const auto delta = handle.revision() - concurrentBase.revision();
                const double expected = delta == 0
                    ? 20.0
                    : 100.0 + static_cast<double>(delta);
                if (!firstPointEquals(handle, expected)) {
                    consistent.store(false, std::memory_order_release);
                    break;
                }
            }
        });
    }
    for (std::uint64_t index = 1; index <= 64; ++index) {
        if (!geometry->replacePolyData(
                triangle(100.0 + static_cast<double>(index)),
                "concurrent", &error)) {
            stop.store(true, std::memory_order_release);
            for (auto& reader : readers) reader.join();
            return fail("concurrent replacement failed");
        }
    }
    stop.store(true, std::memory_order_release);
    for (auto& reader : readers) reader.join();
    if (!consistent.load(std::memory_order_acquire)) {
        return fail("reader observed mismatched geometry and revision");
    }

    return EXIT_SUCCESS;
}
} // namespace geometry

namespace ownership {
namespace {
int fail(const char* message) {
    std::cerr << message << '\n';
    return EXIT_FAILURE;
}

vtkSmartPointer<vtkPolyData> shiftedTriangle(double x) {
    auto points = vtkSmartPointer<vtkPoints>::New();
    points->InsertNextPoint(x, 0.0, 0.0);
    points->InsertNextPoint(x + 1.0, 0.0, 0.0);
    points->InsertNextPoint(x, 1.0, 0.0);
    const vtkIdType ids[3]{0, 1, 2};
    auto cells = vtkSmartPointer<vtkCellArray>::New();
    cells->InsertNextCell(3, ids);
    auto data = vtkSmartPointer<vtkPolyData>::New();
    data->SetPoints(points);
    data->SetPolys(cells);
    return data;
}

double firstX(const std::shared_ptr<ModelGeometryDB>& geometry) {
    const auto handle = geometry ? geometry->read() : ModelGeometryDB::ReadHandle{};
    double point[3]{};
    if (handle) {
        const_cast<vtkPolyData&>(handle.polyData()).GetPoint(0, point);
    }
    return point[0];
}

void expand(ActorDB::BoundingBox& bounds, const Vector3& point) {
    if (!bounds.valid) {
        bounds.min = bounds.max = point;
        bounds.valid = true;
        return;
    }
    bounds.min.x = std::min(bounds.min.x, point.x);
    bounds.min.y = std::min(bounds.min.y, point.y);
    bounds.min.z = std::min(bounds.min.z, point.z);
    bounds.max.x = std::max(bounds.max.x, point.x);
    bounds.max.y = std::max(bounds.max.y, point.y);
    bounds.max.z = std::max(bounds.max.z, point.z);
}

ActorDB::BoundingBox bruteForceWorldBounds(const ModelInstanceDB& instance) {
    ActorDB::BoundingBox result;
    for (const auto& part : instance.parts()) {
        const auto geometry = part && part->geometry()
            ? part->geometry()->read() : ModelGeometryDB::ReadHandle{};
        if (!geometry) continue;
        const Transform::Matrix4 matrix = instance.getTransform().getMatrix() *
            part->getLocalTransform().getMatrix();
        auto& data = const_cast<vtkPolyData&>(geometry.polyData());
        for (vtkIdType pointId = 0; pointId < data.GetNumberOfPoints(); ++pointId) {
            double point[3]{};
            data.GetPoint(pointId, point);
            const Eigen::Vector4f transformed = matrix * Eigen::Vector4f(
                static_cast<float>(point[0]), static_cast<float>(point[1]),
                static_cast<float>(point[2]), 1.0f);
            expand(result, {transformed.x(), transformed.y(), transformed.z()});
        }
    }
    return result;
}

bool sameBounds(const ActorDB::BoundingBox& lhs,
                const ActorDB::BoundingBox& rhs) {
    const auto close = [](float a, float b) {
        return std::abs(a - b) <= 1.0e-5f;
    };
    return lhs.valid == rhs.valid && (!lhs.valid ||
        (close(lhs.min.x, rhs.min.x) && close(lhs.min.y, rhs.min.y) &&
         close(lhs.min.z, rhs.min.z) && close(lhs.max.x, rhs.max.x) &&
         close(lhs.max.y, rhs.max.y) && close(lhs.max.z, rhs.max.z)));
}
}

int graph(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    GeoPlatform::DBRelations::registerModule();

    auto* document = DocumentManager::instance();
    const auto graph = createTestModelGraph();
    if (!document || !graph) {
        return fail("failed to create a valid relation-backed model graph");
    }

    const auto partId = graph.part->getDBInstanceID();
    const auto geometryId = graph.geometry->getDBInstanceID();
    const auto materialId = graph.material->getDBInstanceID();
    const auto instanceId = graph.instance->getDBInstanceID();
    const auto objectId = graph.object->getDBInstanceID();

    if (graph.instance->getMaterial()) {
        return fail("a model instance must not own an actor-level material");
    }
    if (graph.part->geometry() != graph.geometry ||
        graph.part->getMaterial() != graph.material ||
        document->getOwnedChildren(
            partId, ModelPartDB::kGeometryRelation).size() != 1 ||
        document->getOwner(materialId) != partId) {
        return fail("part geometry or material relation is invalid");
    }

    const auto secondGeometry = trans::TransDB::create<ModelGeometryDB>();
    const auto secondMaterial = trans::TransDB::create<MaterialDB>();
    if (!secondGeometry || !secondMaterial) {
        return fail("unable to create replacement geometry/material");
    }
    document->detachOwnedChild(geometryId);
    document->attachOwnedChild(
        partId, secondGeometry->getDBInstanceID(),
        ModelPartDB::kGeometryRelation);
    document->detachOwnedChild(materialId);
    document->attachOwnedChild(
        partId, secondMaterial->getDBInstanceID(),
        ModelPartDB::kMaterialRelation);
    if (document->getOwner(secondGeometry->getDBInstanceID()) != partId ||
        document->getOwner(secondMaterial->getDBInstanceID()) != partId ||
        document->getOwner(graph.geometry->getDBInstanceID()).isValid() ||
        document->getOwner(graph.material->getDBInstanceID()).isValid()) {
        return fail("part child relations were not replaced consistently");
    }
    document->detachOwnedChild(secondGeometry->getDBInstanceID());
    document->attachOwnedChild(
        partId, geometryId, ModelPartDB::kGeometryRelation);
    document->detachOwnedChild(secondMaterial->getDBInstanceID());
    document->attachOwnedChild(
        partId, materialId, ModelPartDB::kMaterialRelation);
    document->unregisterDBInstance(secondGeometry->getDBInstanceID());
    document->unregisterDBInstance(secondMaterial->getDBInstanceID());

    const auto geometry = graph.geometry->read();
    const std::uint64_t revision = geometry.revision();
    if (!geometry || !graph.geometry->replacePolyData(
                         const_cast<vtkPolyData*>(&geometry.polyData()),
                         "contract-update")) {
        return fail("unable to replace model geometry");
    }
    if (graph.geometry->revision() != revision + 1 ||
        !graph.geometry->localBounds().valid ||
        !graph.geometry->intersectLocalRay(
            Vector3(0.0f, 0.0f, 2.0f), Vector3(0.0f, 0.0f, -1.0f))) {
        return fail("geometry DB did not update its revision, bounds, and BVH together");
    }

    Transform partTransform;
    Transform::Matrix4 partMatrix = Transform::Matrix4::Identity();
    partMatrix.block<3, 3>(0, 0) = Eigen::AngleAxisf(
        0.61f, Eigen::Vector3f::UnitZ()).toRotationMatrix();
    partMatrix.block<3, 1>(0, 3) = Eigen::Vector3f(2.0f, -3.0f, 0.5f);
    partTransform.setMatrix(partMatrix);
    graph.part->setLocalTransform(partTransform);
    Transform instanceTransform;
    Transform::Matrix4 instanceMatrix = Transform::Matrix4::Identity();
    instanceMatrix.block<3, 3>(0, 0) = Eigen::AngleAxisf(
        -0.37f, Eigen::Vector3f::UnitY()).toRotationMatrix() *
        Eigen::DiagonalMatrix<float, 3>(1.7f, 0.65f, 2.2f);
    instanceMatrix.block<3, 1>(0, 3) = Eigen::Vector3f(8.0f, 4.0f, -2.0f);
    instanceTransform.setMatrix(instanceMatrix);
    graph.instance->setTransform(instanceTransform);
    const ActorDB& actorView = *graph.instance;
    const auto acceleratedBounds = actorView.worldBounds();
    const auto referenceBounds = bruteForceWorldBounds(*graph.instance);
    if (!sameBounds(acceleratedBounds, referenceBounds)) {
        std::cerr << "accelerated min=" << acceleratedBounds.min.x << ','
                  << acceleratedBounds.min.y << ',' << acceleratedBounds.min.z
                  << " max=" << acceleratedBounds.max.x << ','
                  << acceleratedBounds.max.y << ',' << acceleratedBounds.max.z
                  << " reference min=" << referenceBounds.min.x << ','
                  << referenceBounds.min.y << ',' << referenceBounds.min.z
                  << " max=" << referenceBounds.max.x << ','
                  << referenceBounds.max.y << ',' << referenceBounds.max.z
                  << '\n';
        return fail("rotated non-uniform instance bounds differ from the exact vertex baseline");
    }
    if (!graph.geometry->replacePolyData(shiftedTriangle(4.0),
                                         "bounds-update") ||
        !sameBounds(actorView.worldBounds(),
                    bruteForceWorldBounds(*graph.instance))) {
        return fail("world bounds stayed stale after a child geometry update");
    }

    const auto dependencyEdges = document->getDependencyRelationEdges();
    const auto hasDependency = [&](DBInstanceID source, DBInstanceID target,
                                   const char* relation) {
        return std::any_of(
            dependencyEdges.begin(), dependencyEdges.end(),
            [&](const auto& edge) {
                return edge.sourceId == source && edge.targetId == target &&
                    edge.relationName == relation;
            });
    };
    if (hasDependency(geometryId, partId, ModelPartDB::kGeometryRelation) ||
        hasDependency(materialId, partId, ModelPartDB::kMaterialRelation) ||
        hasDependency(partId, objectId, ModelPartDB::kObjectRelation) ||
        hasDependency(objectId, instanceId,
                      ModelInstanceDB::kObjectRelation)) {
        return fail("owned model graph relations created duplicate dependency edges");
    }

    int partInvalidations = 0;
    int objectInvalidations = 0;
    int instanceInvalidations = 0;
    const auto listenerId = document->addChangeListener(
        [&](const DocumentManager::ChangeNotification& change) {
            if (change.changeType != ChangeType::PROPERTY_CHANGED) return;
            if (change.id == partId &&
                change.propertyName == ModelPartDB::kMaterialRelation) {
                ++partInvalidations;
            } else if (change.id == objectId &&
                       change.propertyName == ModelPartDB::kObjectRelation) {
                ++objectInvalidations;
            } else if (change.id == instanceId &&
                       change.propertyName == ModelInstanceDB::kObjectRelation) {
                ++instanceInvalidations;
            }
        });
    graph.material->setOpacity(0.42f);
    document->removeChangeListener(listenerId);
    if (partInvalidations == 0 || objectInvalidations == 0 ||
        instanceInvalidations == 0) {
        return fail("child material change did not propagate through Part/Object to Instance");
    }

    const auto replacementMaterial = trans::TransDB::create<MaterialDB>();
    if (!replacementMaterial ||
        !ModelGraphUtil::replacePartMaterial(
            partId, replacementMaterial->getDBInstanceID()) ||
        graph.part->getMaterial() != replacementMaterial ||
        document->getOwner(replacementMaterial->getDBInstanceID()) != partId ||
        document->getDBInstance(materialId)) {
        return fail("part material replacement did not update DBIDs atomically");
    }
    const auto replacementMaterialId = replacementMaterial->getDBInstanceID();

    const auto shared = createTestModelGraph(testModelTriangle(), "shared model");
    Transform identity;
    identity.identity();
    auto sibling = shared
        ? ModelGraphUtil::createInstance(
              shared.object->getDBInstanceID(),
              {identity, DBInstanceID{}, true, 1, DBInstanceID{}})
        : nullptr;
    auto& transactions = DocumentManager::instance()->transactionDocument();
    transactions.clearHistory();
    const DBInstanceID sharedObjectId = shared.object
        ? shared.object->getDBInstanceID()
        : DBInstanceID{};
    const DBInstanceID sharedPartId = shared.part
        ? shared.part->getDBInstanceID()
        : DBInstanceID{};
    if (shared.part) {
        shared.part->setDefaultFilamentSlot(2);
        shared.part->setFilamentBindingMode(
            static_cast<int>(ModelFilamentBindingMode::ExplicitSlot));
    }
    if (!shared || !sibling ||
        !ModelGraphUtil::replaceInstancePartGeometry(
            shared.instance->getDBInstanceID(), sharedPartId,
            shiftedTriangle(25.0)) ||
        transactions.getUndoStackSize() != 1 ||
        shared.instance->object()->getDBInstanceID() == sharedObjectId ||
        sibling->object()->getDBInstanceID() != sharedObjectId ||
        shared.instance->parts().size() != 1 ||
        shared.instance->parts().front()->getDBInstanceID() == sharedPartId ||
        shared.instance->parts().front()->getDefaultFilamentSlot() != 2 ||
        shared.instance->parts().front()->getFilamentBindingMode() !=
            static_cast<int>(ModelFilamentBindingMode::ExplicitSlot) ||
        sibling->parts().front()->getDBInstanceID() != sharedPartId ||
        firstX(shared.instance->parts().front()->geometry()) != 25.0 ||
        firstX(sibling->parts().front()->geometry()) != -1.0) {
        return fail("instance geometry edit did not isolate a shared object atomically");
    }
    if (!transactions.undo() ||
        shared.instance->object()->getDBInstanceID() != sharedObjectId ||
        sibling->object()->getDBInstanceID() != sharedObjectId ||
        !transactions.redo() ||
        shared.instance->object()->getDBInstanceID() == sharedObjectId) {
        return fail("shared-object COW did not undo and redo as one operation");
    }

    const auto lifecycle = createTestModelGraph(
        testModelTriangle(), "lifecycle model");
    auto lifecycleSibling = lifecycle
        ? ModelGraphUtil::createInstance(
              lifecycle.object->getDBInstanceID(),
              {identity, DBInstanceID{}, true, 1, DBInstanceID{}})
        : nullptr;
    if (!lifecycle || !lifecycleSibling) {
        return fail("unable to create lifecycle test graph");
    }
    const DBInstanceID lifecycleObjectId = lifecycle.object->getDBInstanceID();
    const DBInstanceID lifecyclePartId = lifecycle.part->getDBInstanceID();
    const DBInstanceID lifecycleGeometryId = lifecycle.geometry->getDBInstanceID();
    const DBInstanceID lifecycleMaterialId = lifecycle.material->getDBInstanceID();
    const DBInstanceID lifecycleFirstId = lifecycle.instance->getDBInstanceID();
    const DBInstanceID lifecycleSecondId = lifecycleSibling->getDBInstanceID();
    transactions.clearHistory();
    if (!ModelGraphUtil::removeInstance(lifecycleFirstId) ||
        document->getDBInstance(lifecycleFirstId) ||
        !document->getDBInstance(lifecycleSecondId) ||
        !document->getDBInstance(lifecycleObjectId) ||
        !transactions.undo() || !document->getDBInstance(lifecycleFirstId) ||
        !transactions.redo() || document->getDBInstance(lifecycleFirstId)) {
        return fail("removing one shared instance did not preserve or restore its object correctly");
    }
    if (!ModelGraphUtil::removeInstance(lifecycleSecondId) ||
        document->getDBInstance(lifecycleSecondId) ||
        document->getDBInstance(lifecycleObjectId) ||
        document->getDBInstance(lifecyclePartId) ||
        document->getDBInstance(lifecycleGeometryId) ||
        document->getDBInstance(lifecycleMaterialId) ||
        !transactions.undo() || !document->getDBInstance(lifecycleSecondId) ||
        !document->getDBInstance(lifecycleObjectId) ||
        !document->getDBInstance(lifecyclePartId) ||
        !document->getDBInstance(lifecycleGeometryId) ||
        !document->getDBInstance(lifecycleMaterialId)) {
        return fail("last-instance removal did not cascade and undo the complete object graph");
    }

    if (!ModelGraphUtil::removeObject(objectId) ||
        document->getDBInstance(objectId) || document->getDBInstance(partId) ||
        document->getDBInstance(geometryId) ||
        document->getDBInstance(materialId) ||
        document->getDBInstance(replacementMaterialId) ||
        document->getDBInstance(instanceId)) {
        return fail("object deletion did not cascade through the model graph");
    }

    return EXIT_SUCCESS;
}
} // namespace ownership

namespace editing {
namespace {
void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}
auto* document() { return DocumentManager::instance(); }
auto& history() { return DocumentManager::instance()->transactionDocument(); }
void action(const QString& code, const QVariantMap& params = {}, bool expectedSuccess = true) {
    auto* manager = ActionManager::getInstance();
    // Parameter transforms are the production one-shot API. The corresponding
    // menu actions activate interactive widgets and intentionally ignore deltas.
    if (code == "model.translate" || code == "model.rotate" || code == "model.scale") {
        const auto receipt = manager->invokeActionByAI(code, params);
        require(receipt.value("success").toBool() && receipt.value("status") == "completed",
                "Parameter action failed: " + QJsonDocument(QJsonObject::fromVariantMap(receipt)).toJson().toStdString());
        return;
    }
    if (code.startsWith("selection.") || code == "modelInteraction.cancelDrag") {
        // These commands run immediately on a persistent background handler.
        const auto receipt = manager->invokeActionWithReceipt(code, params);
        require(receipt.value("accepted").toBool() && receipt.value("success").toBool(),
                "Background action failed: " + code.toStdString());
        return;
    }
    bool completed = false, success = false;
    QEventLoop loop;
    QTimer deadline; deadline.setSingleShot(true);
    const auto connection = QObject::connect(manager, &ActionManager::actionCompleted, &loop,
        [&](const QString& finished, bool ok) {
            if (finished == code) { completed = true; success = ok; loop.quit(); }
        });
    const auto disconnect = qScopeGuard([&] { QObject::disconnect(connection); });
    QObject::connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);
    const bool accepted = manager->triggerAction(code, params);
    require(accepted || !expectedSuccess, "Action rejected: " + code.toStdString() + " " +
            manager->lastActionOutcome().value("error").toString().toStdString());
    if (!completed) { deadline.start(2000); loop.exec(); }
    require(completed && success == expectedSuccess,
            "Unexpected action result: " + code.toStdString() + " " +
            QJsonDocument(QJsonObject::fromVariantMap(manager->lastActionOutcome())).toJson().toStdString());
}
void pick(const std::vector<DBInstanceID>& ids, bool additive = false) {
    QVariantList values;
    for (auto id : ids) values.append(id.getValue());
    action("selection.pick", {{"modelIds", values}, {"addToSelection", additive}});
}
std::set<qlonglong> ids(trans::TypeID type) {
    std::set<qlonglong> result;
    for (const auto& item : document()->getDBInstancesByType(type)) result.insert(item->getDBInstanceID().getValue());
    return result;
}
using Vertices = std::vector<std::array<double, 3>>;
Vertices vertices(const std::shared_ptr<ModelInstanceDB>& instance, bool world = true) {
    require(instance && instance->isValid(), "Model instance is invalid or has no owned object/geometry");
    Vertices result;
    for (const auto& part : instance->parts()) {
        const auto read = part->geometry()->read();
        require(bool(read), "Missing runtime geometry");
        auto& data = const_cast<vtkPolyData&>(read.polyData());
        Eigen::Matrix4d matrix = Eigen::Matrix4d::Identity();
        if (world) matrix = (instance->getTransformMatrix() * part->getLocalTransform().getMatrix()).cast<double>();
        for (vtkIdType i = 0; i < data.GetNumberOfPoints(); ++i) {
            double p[3]; data.GetPoint(i, p);
            const Eigen::Vector4d point = matrix * Eigen::Vector4d(p[0], p[1], p[2], 1);
            result.push_back({point.x(), point.y(), point.z()});
        }
    }
    require(!result.empty(), "Model has no mesh points");
    return result;
}

struct Snapshot {
    std::map<qlonglong, trans::SerializedState> states;
    std::map<qlonglong, Vertices> meshes;
    std::set<std::tuple<qlonglong, qlonglong, std::string>> ownership, dependencies;
    bool operator==(const Snapshot& rhs) const {
        return states == rhs.states && meshes == rhs.meshes && ownership == rhs.ownership && dependencies == rhs.dependencies;
    }
};
Snapshot snapshot() {
    Snapshot result;
    for (auto type : {AppDBTypes::MODEL_OBJECT_DB, AppDBTypes::MODEL_PART_DB, AppDBTypes::MODEL_GEOMETRY_DB,
                      AppDBTypes::MODEL_INSTANCE_DB, AppDBTypes::PRINT_BED_DB, AppDBTypes::PRINT_BED_TEMPLATE_DB,
                      AppDBTypes::CAMERA_DB, AppDBTypes::WINDOW_DB}) {
        for (const auto& item : document()->getDBInstancesByType(type))
            result.states[item->getDBInstanceID().getValue()] = trans::serializeState(*item);
    }
    for (const auto& item : document()->getDBInstancesByType(AppDBTypes::MODEL_PART_DB)) {
        const auto part = std::dynamic_pointer_cast<ModelPartDB>(item);
        require(part && part->getMaterial(), "Part has no material");
        const auto material = part->getMaterial();
        result.states[material->getDBInstanceID().getValue()] = trans::serializeState(*material);
    }
    for (const auto& item : document()->getDBInstancesByType(AppDBTypes::MODEL_INSTANCE_DB)) {
        const auto instance = std::dynamic_pointer_cast<ModelInstanceDB>(item);
        result.meshes[item->getDBInstanceID().getValue()] = vertices(instance);
    }
    for (const auto& edge : document()->getOwnershipEdges())
        if (result.states.count(edge.childId.getValue()))
            result.ownership.emplace(edge.parentId.getValue(), edge.childId.getValue(), edge.relationName);
    for (const auto& edge : document()->getDependencyRelationEdges())
        if (result.states.count(edge.sourceId.getValue()) && result.states.count(edge.targetId.getValue()))
            result.dependencies.emplace(edge.sourceId.getValue(), edge.targetId.getValue(), edge.relationName);
    return result;
}
void validGraphs() {
    for (auto raw : ids(AppDBTypes::MODEL_OBJECT_DB)) {
        std::string error;
        require(ModelGraphUtil::validateObject(DBInstanceID(raw), &error), "Invalid model ownership graph: " + error);
    }
    for (auto raw : ids(AppDBTypes::MODEL_INSTANCE_DB)) {
        const auto instance = document()->getDB<ModelInstanceDB>(DBInstanceID(raw));
        require(instance && instance->isValid() && instance->object(), "Orphan pasted instance");
        vertices(instance);
    }
    for (auto type : {AppDBTypes::MODEL_PART_DB, AppDBTypes::MODEL_GEOMETRY_DB})
        for (auto raw : ids(type)) require(document()->getDBInstance(document()->getOwner(DBInstanceID(raw))) != nullptr, "Orphan part/geometry");
    for (auto raw : ids(AppDBTypes::MATERIAL_DB))
        require(document()->getDBInstance(document()->getOwner(DBInstanceID(raw))) != nullptr, "Orphan material");
}
void stack(std::size_t undo, std::size_t redo = 0) {
    require(history().getUndoStackSize() == undo && history().getRedoStackSize() == redo,
            "Wrong undo/redo count: " + std::to_string(history().getUndoStackSize()) + "/" + std::to_string(history().getRedoStackSize()));
}
void selection(const std::vector<DBInstanceID>& wanted) {
    const auto& actual = SelectionBridge::instance()->getSelectedIds();
    const std::set<DBInstanceID> a(actual.begin(), actual.end()), b(wanted.begin(), wanted.end());
    require(a == b && actual.size() == b.size(), "Selection set/count differs from expectation");
}
void cycle(const Snapshot& before, const Snapshot& after) {
    action("edit.undo"); stack(0, 1);
    require(snapshot() == before, "Undo did not restore full DB, meshes and ownership"); validGraphs();
    action("edit.redo"); stack(1);
    require(snapshot() == after, "Redo did not restore full DB, meshes and ownership"); validGraphs();
}

struct Fixture {
    TestModelGraphFixture a, b;
    std::shared_ptr<ModelInstanceDB> shared;
    std::shared_ptr<CameraDB> camera;
    std::shared_ptr<WindowDB> view;
    Fixture(bool withShared, bool mirrored) {
        auto setup = DocumentManager::instance()->transactionDocument().beginTransaction("Editing acceptance fixture").value();
        const std::vector<GeomTriangle> mesh{{{0,0,0}, {9,0,2}, {2,7,3}}};
        auto bedTemplate = trans::TransDB::create<PrintBedTemplateDB>();
        bedTemplate->setWidth(200); bedTemplate->setHeight(200);
        auto bed = trans::TransDB::create<PrintBedDB>();
        bed->setTemplateDBId(bedTemplate->getDBInstanceID());
        a = createTestModelGraph(mesh, "subject"); b = createTestModelGraph(mesh, "control");
        require(bool(a) && bool(b), "Cannot create fixture ownership graphs");
        Transform partTransform; partTransform.setPosition({2,3,4});
        a.part->setLocalTransform(partTransform);
        a.material->setDiffuseColor({0.2f,0.4f,0.6f});
        a.material->setRoughness(0.35f);
        Transform transform;
        auto matrix = Transform::Matrix4::Identity().eval();
        matrix << 0, -3, 0, 40,
                  2,  0, 0, 60,
                  0,  0, mirrored ? -1.5f : 1.5f, 5,
                  0,  0, 0, 1;
        transform.setMatrix(matrix); a.instance->setTransform(transform);
        b.instance->setPosition({120,80,0});
        for (const auto& instance : {a.instance, b.instance}) instance->setParentPrintBedDBId(bed->getDBInstanceID());
        if (withShared) {
            ModelGraphUtil::InstanceCreateInfo info; info.transform.setPosition({125,105,0}); info.printBedId = bed->getDBInstanceID();
            shared = ModelGraphUtil::createInstance(a.object->getDBInstanceID(), info);
            require(bool(shared), "Cannot create shared instance fixture"); shared->setDisplayName("shared");
        }
        camera = trans::TransDB::create<CameraDB>(); view = trans::TransDB::create<WindowDB>();
        document()->registerDBInstance(view, AppDBTypes::WINDOW_DB);
        require(document()->getDB<WindowDB>(view->getDBInstanceID()) == view, "Fixture input view is not registered");
        camera->setOrbitMode(false); camera->setPosition({100,100,200}); camera->setTarget({100,100,0}); camera->setUpVector({0,1,0});
        camera->setProjectionTypeEnum(CameraDB::ProjectionType::ORTHOGRAPHIC);
        camera->setOrthographicSize(200);
        require(view->bindCameraId(camera->getDBInstanceID()), "Cannot bind view camera");
        view->getCoordinateSystem()->setLogicalViewportSize({800,600});
        setup.commit(); history().clearHistory();
        // A real view and its center pointer give a deterministic production ray,
        // independent of the user's cursor and desktop visibility.
        ViewportInputRouter::getInstance()->pushMouseEvent(view->getDBInstanceID().getValue(), "move",
            Qt::NoButton, Qt::NoButton, {}, {}, false, 400,300,400,300,400,300);
        const auto ray = view->getCoordinateSystem()->rayFromScreen({400,300});
        require(std::abs(ray.direction.z)>1e-5, "Fixture camera does not face the print bed");
        const auto hit = ray.origin + ray.direction*(-ray.origin.z/ray.direction.z);
        require(std::abs(hit.x-100)<1e-4 && std::abs(hit.y-100)<1e-4, "Fixture pointer does not hit the analytical paste target");
        stack(0); validGraphs();
    }
};

void modifierCase(const Fixture& f) {
    require(bool(f.shared), "Modifier acceptance needs a shared instance");
    std::shared_ptr<ModelPartDB> left, right;
    {
        auto setup = DocumentManager::instance()->transactionDocument().beginTransaction("Modifier fixture").value();
        auto cube = vtkSmartPointer<vtkCubeSource>::New();
        cube->SetXLength(4); cube->SetYLength(4); cube->SetZLength(4);
        auto triangles = vtkSmartPointer<vtkTriangleFilter>::New();
        triangles->SetInputConnection(cube->GetOutputPort()); triangles->Update();
        ModelGraphUtil::PartCreateInfo info;
        info.name = "left modifier"; info.geometry = triangles->GetOutput();
        info.role = ModelPartRole::ParameterModifier;
        info.orderIndex = 1;
        info.localTransform.setPosition({20,5,10});
        left = ModelGraphUtil::addPart(f.a.object->getDBInstanceID(), info);
        info.orderIndex = 2;
        info.name = "right modifier"; info.localTransform.setPosition({40,5,10});
        right = ModelGraphUtil::addPart(f.a.object->getDBInstanceID(), info);
        require(left && right, "Cannot create modifier parts");
        setup.commit();
    }
    history().clearHistory();
    require(startDefaultInteractionHandlers(), "Cannot start production pointer handlers");
    TestPickViewport::Attachment attachment;
    attachment.viewId = f.view->getDBInstanceID(); attachment.generation = 1;
    attachment.logicalSize = QSizeF(800,600);
    TestPickViewport::attach(std::move(attachment));
    const auto before = snapshot();
    const auto parentTransform = f.a.instance->getTransform();
    const auto siblingTransform = right->getLocalTransform();
    const auto owner = f.a.instance->getDBInstanceID();
    const auto sourcePart = left->getDBInstanceID();
    auto* selected = SelectionBridge::instance();
    int targetChanges = 0;
    const auto connection = QObject::connect(selected, &SelectionBridge::activeTargetChanged,
        selected, [&]{ ++targetChanges; });
    const auto disconnect = qScopeGuard([&]{ QObject::disconnect(connection); });
    require(selected->setSelectedModifier(owner, sourcePart), "Cannot select modifier");
    require(selected->hasActiveTarget() && !selected->hasSelection() && selected->getSelectedIds().empty()
        && !selected->selectedId().isValid(), "Modifier leaked into whole-model selection");
    const int previous = targetChanges;
    require(selected->setSelectedModifier(owner, right->getDBInstanceID()) && targetChanges == previous+1,
        "Switching modifiers must publish exactly the final target");
    require(!selected->setSelectedModifier(f.b.instance->getDBInstanceID(), sourcePart),
        "Modifier selection accepted a foreign instance");
    action("edit.copy"); action("edit.delete");
    require(snapshot() == before, "Copy/delete on modifier selection affected a parent or history");
    stack(0);
    const auto bounds = f.a.instance->partWorldBounds(sourcePart);
    require(bounds.valid && std::abs(bounds.min.x-19)<1e-4 && std::abs(bounds.max.x-31)<1e-4
        && std::abs(bounds.min.y-96)<1e-4 && std::abs(bounds.max.y-104)<1e-4,
        "Modifier bounds must include the rotated, nonuniform instance transform");
    const auto center = bounds.getCenter();
    const auto screen = f.view->getCoordinateSystem()->projectionSnapshot().screenFromWorld(center);
    const QPoint press(qRound(screen.x), qRound(screen.y));
    const QPoint moved = press + QPoint(30, -18);
    const auto ray1 = f.view->getCoordinateSystem()->rayFromScreen(press);
    const auto ray2 = f.view->getCoordinateSystem()->rayFromScreen(moved);
    const auto atPlane = [center](const WorldRay& ray) {
        return ray.origin + ray.direction*((center.z-ray.origin.z)/ray.direction.z);
    };
    auto worldDelta = atPlane(ray2)-atPlane(ray1); worldDelta.z = 0;
    worldDelta.x = std::round(worldDelta.x); worldDelta.y = std::round(worldDelta.y);
    auto mouse = [&](const QString& type, QPoint point, Qt::KeyboardModifiers modifiers = Qt::ShiftModifier) {
        ViewportInputRouter::getInstance()->pushMouseEvent(f.view->getDBInstanceID().getValue(), type,
            type == "move" ? Qt::NoButton : Qt::LeftButton,
            type == "release" ? Qt::NoButton : Qt::LeftButton, {}, modifiers, false,
            point.x(),point.y(),point.x(),point.y(),point.x(),point.y());
    };
    const auto hit = interactionPickService().pickCpuForView(f.view->getDBInstanceID(), press,
        GeoPlatform::Rendering::PickDetail::Object);
    require(hit.payload.objectId == owner && hit.payload.partId == sourcePart,
        "CPU object pick must retain the actual modifier ID");
    mouse("press",press);
    require(selected->activePartId() == sourcePart, "Shift press selected the parent instead of modifier");
    mouse("move",moved); mouse("release",moved);
    const auto targetId = selected->activePartId();
    const auto target = document()->getDB<ModelPartDB>(targetId);
    require(target && targetId != sourcePart && f.a.instance->object() != f.shared->object(),
        "First drag must isolate the shared object and retain the mapped modifier target");
    const Eigen::Vector3f delta(worldDelta.x,worldDelta.y,worldDelta.z);
    const Eigen::Vector3f localDelta = f.a.instance->getTransformMatrix().block<3,3>(0,0).inverse()*delta;
    Transform expected = left->getLocalTransform();
    expected.translate({localDelta.x(),localDelta.y(),localDelta.z()});
    require(target->getLocalTransform() == expected, "Modifier drag lost world/local coordinate or Shift snap semantics");
    require(trans::serializeState(*target) != trans::serializeState(*left),
        "Changed modifier LocalTransform is missing from serialized DB state");
    require(f.shared->object() == f.a.object && left->getLocalTransform().getPosition() == Vector3(20,5,10)
        && right->getLocalTransform().getPosition() == Vector3(40,5,10), "Drag changed another shared instance/part");
    require(f.a.instance->getTransform() == parentTransform,
        "Modifier drag moved its parent instance");
    const auto editedParts = f.a.instance->parts();
    const auto sibling = std::find_if(editedParts.begin(), editedParts.end(), [](const auto& part) {
        return part && part->getOrderIndex() == 2;
    });
    require(sibling != editedParts.end() && (*sibling)->getLocalTransform() == siblingTransform,
        "Modifier drag changed the other modifier in the edited instance");
    const auto after = snapshot(); stack(1); validGraphs();
    action("edit.undo"); QCoreApplication::processEvents();
    require(snapshot() == before && !selected->hasActiveTarget(), "Undo failed to restore graph or clear stale clone selection");
    action("edit.redo"); require(snapshot() == after, "Redo did not restore modifier edit");
    action("edit.undo"); QCoreApplication::processEvents(); history().clearHistory();
    // A cancelled first drag must roll back the COW graph as well as its matrix.
    mouse("press",press); mouse("move",moved);
    action("modelInteraction.cancelDrag"); mouse("release",moved);
    require(snapshot() == before && selected->activePartId() == sourcePart,
        "Cancel left a cloned graph or lost the original valid modifier target");
    stack(0); validGraphs();
    action("selection.clear");
    f.a.instance->setDragable(false);
    mouse("press", press); mouse("release", press);
    require(selected->activePartId() == sourcePart,
        "A non-draggable model must still allow modifier selection");
    f.a.instance->setDragable(true);
    action("selection.clear");
    QObject scopeOwner;
    const auto handler = std::dynamic_pointer_cast<ModelInteractionHandler>(
        ActionHandlerRegistry::instance().getOrCreateHandler("interaction.model"));
    require(bool(handler), "Missing ordinary pointer handler");
    ModelInteractionHandler::PointerScope scope;
    scope.viewId = f.view->getDBInstanceID(); scope.candidates = {owner};
    handler->setPointerScope(&scopeOwner, std::move(scope));
    mouse("press", press);
    require(selected->selectedId() == owner && !selected->activePartId().isValid(),
        "Tool-owned PointerScope must preserve whole-Actor selection");
    mouse("move", moved);
    require(f.a.instance->getTransform() != parentTransform &&
        left->getLocalTransform().getPosition() == Vector3(20,5,10),
        "PointerScope must move its actor, not a modifier subtarget");
    action("modelInteraction.cancelDrag"); mouse("release", moved);
    require(snapshot() == before, "Cancelling a scoped gesture failed to restore the original graph");
    handler->clearPointerScope(&scopeOwner);
    action("selection.clear"); stack(0);
    TestPickViewport::detach(f.view->getDBInstanceID(), 1);
}

void selectionCase(const Fixture& f) {
    const auto before = snapshot();
    const auto a = f.a.instance->getDBInstanceID(), b = f.b.instance->getDBInstanceID();
    pick({a});
    selection({a});
    pick({b});
    selection({b});
    for (auto invalid : {DBInstanceID(-123456), f.a.geometry->getDBInstanceID()}) {
        const auto receipt = ActionManager::getInstance()->invokeActionByAI("selection.pick", {{"modelId", invalid.getValue()}});
        require(!receipt.value("success").toBool(), "Invalid selection unexpectedly succeeded");
        selection({b});
    }
    pick({a, a, b}, true);
    selection({a, b});
    action("selection.clear");
    selection({});
    require(snapshot() == before, "Selection changed model data, geometry or persistent ownership");
    stack(0);
}

void deleteCase(const std::vector<DBInstanceID>& selected, std::size_t remainingObjects) {
    pick(selected);
    const auto before = snapshot();
    auto expectedInstances = ids(AppDBTypes::MODEL_INSTANCE_DB);
    for (const auto& id : selected) expectedInstances.erase(id.getValue());
    action("edit.delete");
    require(ids(AppDBTypes::MODEL_INSTANCE_DB) == expectedInstances, "Deletion left the wrong instances");
    require(ids(AppDBTypes::MODEL_OBJECT_DB).size() == remainingObjects, "Deletion left wrong object count");
    selection({});
    validGraphs();
    stack(1);
    cycle(before, snapshot());
}

void clearCase(const Fixture& f) {
    pick({f.a.instance->getDBInstanceID(), f.b.instance->getDBInstanceID()});
    const auto before = snapshot();
    action("geometry.clear");
    require(ids(AppDBTypes::MODEL_INSTANCE_DB).empty() && ids(AppDBTypes::MODEL_OBJECT_DB).empty() && ids(AppDBTypes::MODEL_PART_DB).empty() && ids(AppDBTypes::MODEL_GEOMETRY_DB).empty(), "Clear left model nodes");
    selection({}); stack(1); validGraphs();
    const auto after = snapshot();
    cycle(before, after);
    action("geometry.clear");
    require(snapshot() == after, "Empty clear changed bed/camera");
    stack(1);
}

void copySelection(const std::vector<DBInstanceID>& sources) {
    pick(sources);
    const auto before = snapshot();
    action("edit.copy");
    require(snapshot() == before, "Copy itself mutated DB");
    stack(0);
}

void checkPaste(const std::vector<DBInstanceID>& sources, std::size_t newObjects, bool editCopy = false) {
    const auto before = snapshot(); const auto previousIds = ids(AppDBTypes::MODEL_INSTANCE_DB), previousObjects = ids(AppDBTypes::MODEL_OBJECT_DB);
    std::map<std::string,std::shared_ptr<ModelInstanceDB>> originals;
    for (auto source : sources) { auto model = document()->getDB<ModelInstanceDB>(source); originals[model->getDisplayName()] = model; }
    action("edit.paste");
    const auto all = ids(AppDBTypes::MODEL_INSTANCE_DB); std::vector<DBInstanceID> added;
    for (auto raw : all) if (!previousIds.count(raw)) added.emplace_back(raw);
    require(added.size() == sources.size(), "Paste created wrong instance count");
    stack(sources.empty() ? 0 : 1); validGraphs();
    if (added.empty()) { require(snapshot() == before, "Stale paste changed the document"); return; }
    require(ids(AppDBTypes::MODEL_OBJECT_DB).size() == previousObjects.size() + newObjects, "Paste copied unselected shared instances or failed to clone object graph");
    Eigen::Vector3d shift; bool first = true;
    Eigen::Vector3d low = Eigen::Vector3d::Constant(1e20), high = -low;
    std::set<DBInstanceID> owners;
    for (auto pastedId : added) {
        const auto pasted = document()->getDB<ModelInstanceDB>(pastedId); const auto found = originals.find(pasted->getDisplayName());
        require(found != originals.end(), "Pasted instance identity/name was lost"); const auto source = found->second;
        const auto sourceMatrix = source->getTransformMatrix(), pastedMatrix = pasted->getTransformMatrix();
        require((sourceMatrix.block<3,3>(0,0)-pastedMatrix.block<3,3>(0,0)).cwiseAbs().maxCoeff()<1e-5, "Paste reset source rotation, mirror or nonuniform scale");
        const Eigen::Vector3d delta = (pastedMatrix.block<3,1>(0,3)-sourceMatrix.block<3,1>(0,3)).cast<double>();
        if (first) { shift = delta; first = false; } else require((delta-shift).norm()<1e-4, "Paste destroyed relative placement between selected models");
        require(pasted->object()!=source->object(), "Paste reused source ownership instead of independent copied graph");
        require(pasted->getParentPrintBedDBId()==source->getParentPrintBedDBId(), "Paste lost the print-bed relation");
        const auto pastedParts = pasted->parts(), sourceParts = source->parts(); require(pastedParts.size()==sourceParts.size(), "Copied part count differs");
        for (std::size_t i=0;i<pastedParts.size();++i) {
            require(pastedParts[i]->geometry()!=sourceParts[i]->geometry() && pastedParts[i]->getMaterial()!=sourceParts[i]->getMaterial(), "Paste retained source owned geometry/material IDs");
            require(pastedParts[i]->getLocalTransform()==sourceParts[i]->getLocalTransform(), "Paste changed part-local placement");
            require(pastedParts[i]->getMaterial()->getDiffuseColor()==sourceParts[i]->getMaterial()->getDiffuseColor() &&
                    pastedParts[i]->getMaterial()->getRoughness()==sourceParts[i]->getMaterial()->getRoughness(), "Paste lost material color or roughness");
        }
        require(vertices(source,false)==vertices(pasted,false), "Paste changed mesh coordinates");
        owners.insert(pasted->object()->getDBInstanceID());
        for (const auto& point : vertices(pasted)) { Eigen::Vector3d p(point[0],point[1],point[2]); low=low.cwiseMin(p); high=high.cwiseMax(p); }
    }
    require(owners.size()==newObjects, "Copy did not retain sharing among selected instances");
    const Vector3 target{100,100,0};
    require(std::abs((low.x()+high.x())/2-target.x)<1e-4 && std::abs((low.y()+high.y())/2-target.y)<1e-4 && std::abs(low.z())<1e-4,
            "Pasted group was not centered on the pointer and dropped to the bed: center=" + std::to_string((low.x()+high.x())/2) + "," + std::to_string((low.y()+high.y())/2) + " minZ=" + std::to_string(low.z()));
    const auto after = snapshot();
    for (const auto& [key,value] : before.states) require(after.states.at(key)==value, "Paste modified an existing persistent DB object");
    cycle(before, after);
    if (!editCopy) return;
    const auto sourceState = snapshot();
    action("model.translate", {{"modelId",added.front().getValue()},{"dx",13},{"dy",-7},{"dz",2}});
    const auto edited = snapshot();
    for (const auto& [key,value] : before.states) require(edited.states.at(key)==value, "Editing pasted instance changed the source or control graph");
    for (const auto& [key,value] : before.meshes) require(edited.meshes.at(key)==value, "Editing pasted instance changed source geometry");
    require(!(edited==sourceState), "Copy independence edit had no effect");
    const auto copied = document()->getDB<ModelInstanceDB>(added.front());
    auto geometry = copied->parts().front()->geometry();
    const auto read = geometry->read();
    auto changed = vtkSmartPointer<vtkPolyData>::New();
    changed->DeepCopy(const_cast<vtkPolyData*>(&read.polyData()));
    double point[3]; changed->GetPoint(0,point); point[0]+=5; changed->GetPoints()->SetPoint(0,point);
    auto update = DocumentManager::instance()->transactionDocument().beginTransaction("Edit pasted geometry and material").value();
    copied->parts().front()->getMaterial()->setDiffuseColor({0.8f,0.7f,0.6f});
    require(geometry->replacePolyData(changed), "Cannot edit copied geometry"); update.commit();
    const auto independent = snapshot();
    for (const auto& [key,value] : before.states) require(independent.states.at(key)==value, "Editing pasted material/geometry changed source DB");
    for (const auto& [key,value] : before.meshes) require(independent.meshes.at(key)==value, "Editing pasted geometry changed source mesh");
    require(independent.meshes.at(added.front().getValue())!=edited.meshes.at(added.front().getValue()), "Pasted geometry edit had no effect");
}

void copyAcrossPlates(const Fixture& fixture) {
    const auto source = fixture.a.instance;
    const auto second = fixture.b.instance;
    const auto bOffset = Vector3(240, 0, 7);
    std::shared_ptr<PrintBedDB> target;
    {
        auto setup = DocumentManager::instance()->transactionDocument().beginTransaction("Second print plate").value();
        auto definition = trans::TransDB::create<PrintBedTemplateDB>();
        definition->setWidth(200);
        definition->setHeight(200);
        target = trans::TransDB::create<PrintBedDB>();
        target->setTemplateDBId(definition->getDBInstanceID());
        target->setPosition(bOffset);
        if (document()->getDBInstancesByType(AppDBTypes::SLICING_CONFIG_DB).empty())
            GeoPlatform::SlicingConfigDB::createDefault();
        setup.commit();
    }
    const auto targetId = target->getDBInstanceID();
    const auto activation = ActionManager::getInstance()->invokeActionWithReceipt(
        "plate.activate", {{"printBedId", targetId.toQString()}});
    require(activation.value("success").toBool(), "Fixture could not activate plate B: " +
        activation.value("error").toString().toStdString());
    const auto configId = ModelCreationUtil::activeSlicingConfigId();
    const auto config = document()->getDB<GeoPlatform::SlicingConfigDB>(configId);
    require(config && config->getActivePrintBedDBId() == targetId,
            "Fixture did not activate plate B in the slicing configuration used by paste");
    const auto targetVolume = PrintBedCollisionDetector::buildVolume(*target);
    const auto sourceBed = document()->getDB<PrintBedDB>(source->getParentPrintBedDBId());
    require(bool(sourceBed), "Fixture plate A is missing");
    auto* router = ViewportInputRouter::getInstance();
    const auto viewId = fixture.view->getDBInstanceID().getValue();
    const auto pointer = router->pointerPosition(viewId);
    require(pointer && router->lastInputViewId() == viewId,
            "Fixture lost the pointer in the source viewport after plate activation");
    const auto ray = fixture.view->getCoordinateSystem()->rayFromScreen(*pointer);
    const auto volumeA = PrintBedCollisionDetector::buildVolume(*sourceBed);
    require(std::abs(ray.direction.z) > 1e-5, "Fixture pointer ray is parallel to the plates");
    const auto hitA = ray.origin + ray.direction * ((volumeA.minZ - ray.origin.z) / ray.direction.z);
    const auto hitB = ray.origin + ray.direction * ((targetVolume.minZ - ray.origin.z) / ray.direction.z);
    const auto inside = [](const Vector3& hit, const auto& volume) {
        return hit.x >= volume.minX && hit.x <= volume.maxX &&
               hit.y >= volume.minY && hit.y <= volume.maxY;
    };
    require(inside(hitA, volumeA) && !inside(hitB, targetVolume),
            "Fixture pointer must be over plate A and outside plate B at paste time");
    const auto addedModels = [](const auto& previousIds) {
        std::vector<std::shared_ptr<ModelInstanceDB>> added;
        for (auto id : ids(AppDBTypes::MODEL_INSTANCE_DB))
            if (!previousIds.count(id)) added.push_back(document()->getDB<ModelInstanceDB>(DBInstanceID(id)));
        return added;
    };
    history().clearHistory();

    // The fixture ray still points at (100, 100) on the source plate. The
    // active plate starts at x=240 and has a different scene floor.
    pick({source->getDBInstanceID()});
    action("edit.copy");
    const auto before = snapshot();
    const auto originalIds = ids(AppDBTypes::MODEL_INSTANCE_DB);
    action("edit.paste");
    const auto pasted = addedModels(originalIds);
    require(pasted.size() == 1, "Paste added " + std::to_string(pasted.size()) + " models, expected one");
    require(pasted.front()->getParentPrintBedDBId() == targetId,
            "Pasting with the pointer over plate A did not use active plate B");
    std::cout << "plate.activate set plate B " << targetId.toString()
              << "; the pointer stayed over A and paste added one model on B.\n";
    const auto bounds = pasted.front()->worldBounds();
    require(std::abs(bounds.min.z - 7) < 1e-4 &&
            PrintBedCollisionDetector::detect(bounds, targetVolume) == PrintBedDB::CollisionNone,
            "Copied model did not land within the active plate on its real floor");
    require((source->getTransformMatrix().block<3,3>(0,0) -
             pasted.front()->getTransformMatrix().block<3,3>(0,0)).cwiseAbs().maxCoeff() < 1e-5,
            "Cross-plate paste changed orientation or scale");
    const auto after = snapshot();
    for (const auto& [id, state] : before.states)
        require(after.states.at(id) == state, "Cross-plate paste changed an original DB");
    cycle(before, after);

    action("edit.undo");
    {
        auto setup = DocumentManager::instance()->transactionDocument().beginTransaction("One source on each plate").value();
        second->setPosition(second->getPosition() + bOffset);
        second->setParentPrintBedDBId(target->getDBInstanceID());
        setup.commit();
    }
    history().clearHistory();
    pick({source->getDBInstanceID(), second->getDBInstanceID()});
    action("edit.copy");
    const auto mixedBefore = snapshot();
    action("edit.paste");
    const auto mixed = addedModels(originalIds);
    require(mixed.size() == 2, "A mixed-plate selection was not placed as one paste");
    for (const auto& clone : mixed) {
        require(clone->getParentPrintBedDBId() == target->getDBInstanceID() &&
                PrintBedCollisionDetector::detect(clone->worldBounds(), targetVolume) == PrintBedDB::CollisionNone,
                "A mixed-plate clone retained its original bed or a world plate offset");
    }
    cycle(mixedBefore, snapshot());
    action("edit.undo");
    {
        auto setup = DocumentManager::instance()->transactionDocument().beginTransaction("Fill the active print plate").value();
        auto transform = second->getTransform();
        auto& matrix = transform.getMatrix();
        matrix(0, 0) = 10000;
        matrix(1, 1) = 10000;
        // The generated mesh is in the positive local quadrant, unlike the
        // retired centered asset. Place its minimum outside the active plate.
        transform.setPosition(bOffset + Vector3(-500, -500, 0));
        second->setTransform(transform);
        setup.commit();
    }
    const auto filled = second->worldBounds();
    require(filled.valid && filled.min.x <= targetVolume.minX && filled.min.y <= targetVolume.minY &&
            filled.max.x >= targetVolume.maxX && filled.max.y >= targetVolume.maxY,
            "The generated blocking footprint does not cover the active plate");
    history().clearHistory();
    pick({source->getDBInstanceID()});
    action("edit.copy");
    const auto full = snapshot();
    action("edit.paste", {}, false);
    require(ActionManager::getInstance()->lastActionOutcome().value("error").toString().contains("free space"),
            "Full plate did not explain why paste failed");
    require(snapshot() == full, "Failed paste left a partial copy or used the occupied fallback");
    stack(0);
}

void historyCase(const Fixture& f) {
    const auto a = f.a.instance->getDBInstanceID(), b = f.b.instance->getDBInstanceID();
    std::vector<Snapshot> checkpoints{snapshot()};
    action("model.translate", {{"modelId",a.getValue()},{"dx",10},{"dy",-5},{"dz",7}}); checkpoints.push_back(snapshot());
    action("model.rotate", {{"modelId",a.getValue()},{"axis","z"},{"angleDeg",90}}); checkpoints.push_back(snapshot());
    action("model.scale", {{"modelId",a.getValue()},{"factor",1.5}}); checkpoints.push_back(snapshot()); stack(3);
    pick({a}); action("edit.copy"); action("edit.paste"); checkpoints.push_back(snapshot()); stack(4); validGraphs();
    auto remainingInstances = ids(AppDBTypes::MODEL_INSTANCE_DB);
    remainingInstances.erase(b.getValue());
    auto remainingObjects = ids(AppDBTypes::MODEL_OBJECT_DB);
    remainingObjects.erase(f.b.object->getDBInstanceID().getValue());
    pick({b});
    action("edit.delete");
    require(ids(AppDBTypes::MODEL_INSTANCE_DB) == remainingInstances &&
            ids(AppDBTypes::MODEL_OBJECT_DB) == remainingObjects,
            "Single delete removed an unselected model or retained the selected object");
    selection({});
    const auto afterDelete = snapshot();
    for (const auto& [key, mesh] : afterDelete.meshes) {
        require(checkpoints.back().states.at(key) == afterDelete.states.at(key) &&
                checkpoints.back().meshes.at(key) == mesh, "Delete changed a surviving model");
    }
    checkpoints.push_back(afterDelete);
    stack(5);
    validGraphs();
    for (int i=4;i>=0;--i) { action("edit.undo"); stack(i,5-i); require(snapshot()==checkpoints[i], "History chain undo checkpoint mismatch at " + std::to_string(i)); validGraphs(); }
    for (int i=1;i<=5;++i) { action("edit.redo"); stack(i,5-i); require(snapshot()==checkpoints[i], "History chain redo checkpoint mismatch at " + std::to_string(i)); validGraphs(); }

    action("edit.undo");
    stack(4, 1);
    require(snapshot() == checkpoints[4], "Undo did not reach the branch checkpoint");
    pick({b});
    action("edit.copy");
    action("selection.clear");
    stack(4, 1);
    action("model.translate", {{"modelId", b.getValue()}, {"dx", 3}, {"dy", 4}, {"dz", 0}});
    stack(5);
    const auto branch = snapshot();
    action("edit.redo");
    stack(5);
    require(snapshot() == branch, "Redo resurrected the discarded history branch");
    action("edit.undo");
    require(snapshot() == checkpoints[4], "Branch undo restored the wrong document");
}
}

int run(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen"); QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv); app.setOrganizationName("GeoPlatformTests");
    app.setApplicationName("ModelEditing-"+QUuid::createUuid().toString(QUuid::Id128));
    const auto config = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    const auto cleanup = qScopeGuard([&]{ QDir(config).removeRecursively(); });
    int result=0;
    try {
        require(app.arguments().size()>=2, "Supply an editing scenario ID");
        const auto id = app.arguments().value(2);
        const bool shared = id == "modifier-interaction" || id == "copy-shared" || id == "delete-shared";
        const bool mirrored = id == "copy-single" || id == "copy-cross-plate";
        registerApplicationModules();
        const Fixture f(shared, mirrored);
        const auto a = f.a.instance->getDBInstanceID(), b = f.b.instance->getDBInstanceID();
        if (id == "modifier-interaction") modifierCase(f);
        else if (id == "selection-additive") selectionCase(f);
        else if (id == "copy-cross-plate") copyAcrossPlates(f);
        else if (id == "copy-single") {
            copySelection({a});
            checkPaste({a}, 1, true);
        } else if (id == "copy-shared") {
            const auto peer = f.shared->getDBInstanceID();
            copySelection({a, peer});
            checkPaste({a, peer}, 1);
            action("edit.undo");
            history().clearHistory();
            copySelection({a});
            checkPaste({a}, 1);
        } else if (id == "copy-mixed-stale") {
            copySelection({a, b});
            pick({a});
            action("edit.delete");
            history().clearHistory();
            checkPaste({b}, 1);
            action("edit.undo");
            pick({b});
            action("edit.delete");
            history().clearHistory();
            checkPaste({}, 0);
        } else if (id == "delete-multiple") {
            deleteCase({a, b}, 0);
        } else if (id == "delete-shared") {
            const auto peer = f.shared->getDBInstanceID();
            deleteCase({a}, 2);
            action("edit.undo");
            history().clearHistory();
            deleteCase({a, peer}, 1);
        } else if (id == "clear-models") clearCase(f);
        else if (id == "history-sequence") historyCase(f);
        else require(false, "Unknown editing check");
        std::cout << id.toStdString() << ": DB, ownership, geometry, selection and history checks passed\n";
    } catch (const std::exception& error) { std::cerr<<error.what()<<'\n'; result=1; }
    ActionManager::getInstance()->cleanupBeforeShutdown(); ActionHandlerRegistry::instance().clearCache();
    return result;
}
} // namespace editing

namespace plate {
namespace {
int fail(const char* message) {
    std::cerr << message << std::endl;
    return 1;
}

int checkPlateLock() {
    auto* document = DocumentManager::instance();
    const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
    const auto bed = trans::TransDB::create<PrintBedDB>();
    const auto peer = trans::TransDB::create<PrintBedDB>();
    bed->setTemplateDBId(definition->getDBInstanceID());
    peer->setTemplateDBId(definition->getDBInstanceID());
    auto& record = static_cast<AutoRegisterDB&>(*bed);
    auto legacy = record.serialize();
    if (bed->getLocked() || bed->lockedForRendering() || legacy.remove("Locked") != 1 ||
        definition->hasProperty(PrintBedDB::PROP_Locked()))
        return fail("Locked must default to false and be stored on each real bed");

    {
        auto edit = DocumentManager::instance()->transactionDocument().beginTransaction("Rollback dynamic lock write").value();
        if (!bed->setPropertyAny(PrintBedDB::PROP_Locked(), true) ||
            !bed->getLocked() || !bed->lockedForRendering())
            return fail("Generic property write did not publish Locked");
        edit.rollback();
        document->flushPendingChanges();
    }
    if (bed->getLocked() || bed->lockedForRendering())
        return fail("Rollback did not restore both lock values");
    try {
        bed->setPropertyAny(PrintBedDB::PROP_Locked(), 1);
        return fail("Locked accepted a non-boolean value");
    } catch (const std::bad_any_cast&) {
        if (bed->getLocked() || bed->lockedForRendering()) return fail("Invalid write mutated Locked");
    }

    if (!record.deserialize({{"Locked", true}}) || !bed->getLocked() || !bed->lockedForRendering() ||
        !record.serialize().value("Locked").toBool())
        return fail("Deserialization did not restore both lock values");
    const auto clone = std::dynamic_pointer_cast<PrintBedDB>(bed->clone());
    if (!clone || !clone->getLocked() || !clone->lockedForRendering() ||
        peer->getLocked() || !static_cast<AutoRegisterDB&>(*peer).deserialize(legacy) || peer->lockedForRendering())
        return fail("Clone or legacy load did not preserve per-bed lock semantics");
    std::cout << "Locked default, serialization, generic writes, invalid type, rollback, clone and isolation passed\n";
    return 0;
}

int checkPlateName() {
    auto* document = DocumentManager::instance();
    const auto bed = trans::TransDB::create<PrintBedDB>();
    auto& record = static_cast<AutoRegisterDB&>(*bed);
    const auto nameIs = [&](const std::string& expected) {
        const auto snapshot = bed->plateNameForRendering();
        return snapshot && *snapshot == expected && bed->getPlateName() == expected;
    };
    auto legacy = record.serialize();
    if (!nameIs({}) || record.getDisplayName() != "Object_" + bed->getDBInstanceID().toString() ||
        !legacy.contains("displayName") || legacy.contains("PlateName"))
        return fail("Unnamed plate did not retain the legacy archive key and display fallback");
    if (!record.deserialize({{"PlateName", "internal"}, {"displayName", " raw "}, {"Locked", true}}) ||
        !nameIs(" raw ") || !bed->lockedForRendering())
        return fail("The external key did not take precedence or interfered with Locked");
    {
        auto edit = DocumentManager::instance()->transactionDocument().beginTransaction("Rollback dynamic name write").value();
        if (!bed->setPropertyAny(PrintBedDB::PROP_PlateName(), std::string("dynamic")) || !nameIs("dynamic"))
            return fail("Generic name write did not publish the snapshot");
        edit.rollback();
        document->flushPendingChanges();
    }
    if (!nameIs(" raw ")) return fail("Rollback did not restore the stored name and snapshot");
    try {
        bed->setPropertyAny(PrintBedDB::PROP_PlateName(), true);
        return fail("PlateName accepted a non-string value");
    } catch (const std::bad_any_cast&) {
        if (!nameIs(" raw ")) return fail("Invalid name write changed the stored name");
    }
    if (!record.deserialize({{"PlateName", "internal"}}) || !nameIs("internal") ||
        record.serialize().value("displayName").toString() != "internal" || record.serialize().contains("PlateName"))
        return fail("Internal-only archive did not round-trip under the compatible key");
    const auto clone = std::dynamic_pointer_cast<PrintBedDB>(bed->clone());
    const auto unlabelled = trans::TransDB::create<PrintBedDB>();
    legacy.remove("displayName");
    if (!clone || clone->getPlateName() != "internal" || !clone->getLocked() ||
        !static_cast<AutoRegisterDB&>(*unlabelled).deserialize(legacy) || !unlabelled->getPlateName().empty() ||
        !record.deserialize({{"displayName", ""}}) || !nameIs({}))
        return fail("Clone, missing-name archive, or empty-name archive changed name semantics");
    std::cout << "PlateName stored value and projection passed generic write, rollback, legacy migration and clone\n";
    return 0;
}
}

int run(int argc, char** argv) {
    auto* document = DocumentManager::instance();
    DocumentManager::instance()->transactionDocument().clearHistory();
    GeoPlatform::DBRelations::registerModule();
    if (argc == 2 && std::string_view(argv[1]) == "--plate-lock-only") return checkPlateLock();
    if (argc == 2 && std::string_view(argv[1]) == "--plate-name-only") return checkPlateName();

    auto definition = trans::TransDB::create<PrintBedTemplateDB>();
    auto bed = trans::TransDB::create<PrintBedDB>();
    const auto modelGraph = createTestModelGraph();
    auto mesh = modelGraph.instance;
    if (!document || !definition || !bed || !mesh) {
        return fail("failed to create print bed relation fixture");
    }

    const auto material = bed->getMaterial();
    if (!material ||
        material->getDiffuseColor() != Vector3(PrintBedViewDefaults::BED_COLOR_R,
                                               PrintBedViewDefaults::BED_COLOR_G,
                                               PrintBedViewDefaults::BED_COLOR_B) ||
        material->getAmbient() != 1.0f || material->getDiffuse() != 0.0f) {
        return fail("new print bed did not initialize its owned material");
    }

    definition->setModelId("guider-3-ultra");
    definition->setVariantId("0.4");
    definition->setWidth(300.0f);
    definition->setHeight(330.0f);
    definition->setPrintHeight(600.0f);
    definition->setOrigin(Vector3(-150.0f, -165.0f, 0.0f));

    int templateProjectionChanges = 0;
    int toolRegionChanges = 0;
    const auto listener = document->addChangeListener(
        [&](const DocumentManager::ChangeNotification& change) {
            if (change.id == bed->getDBInstanceID() &&
                change.propertyName == "Width") {
                ++templateProjectionChanges;
            }
            if (change.id == bed->getDBInstanceID() &&
                change.propertyName == PrintBedTemplateDB::ToolOnlyRegionsProperty) {
                ++toolRegionChanges;
            }
        });

    bed->setTemplateDBId(definition->getDBInstanceID());
    mesh->setParentPrintBedDBId(bed->getDBInstanceID());

    if (bed->getTemplateDB() != definition ||
        std::fabs(bed->getWidth() - 300.0f) > 0.001f ||
        std::fabs(bed->getHeight() - 330.0f) > 0.001f) {
        return fail("real print bed did not resolve its template definition");
    }
    PrintBedToolRegions testRegions;
    testRegions[0].push_back({{{0, 0}, {20, 0}, {20, 20}, {0, 20}},
                              {{5, 5}, {5, 10}, {10, 10}, {10, 5}}});
    definition->setToolOnlyRegions(testRegions);
    definition->setToolOnlyRegions(testRegions);
    document->flushPendingChanges();
    if (!(bed->getTemplateDB()->getToolOnlyRegions() == testRegions) || toolRegionChanges != 1) {
        return fail("changing a tool contour did not invalidate its print bed once");
    }
    definition->setToolOnlyRegions({});
    document->flushPendingChanges();
    if (!bed->getTemplateDB()->getToolOnlyRegions()[0].empty() || toolRegionChanges != 2) {
        return fail("clearing tool contours did not invalidate their print bed");
    }
    if (document->getOwner(bed->getDBInstanceID()).isValid()) {
        return fail("template incorrectly owns the real print bed instance");
    }
    if (document->getOwner(mesh->getDBInstanceID()) !=
        modelGraph.object->getDBInstanceID()) {
        return fail("model instance lost its object owner");
    }
    if (mesh->getParentPrintBedDBId() != bed->getDBInstanceID()) {
        return fail("model did not retain its parent print bed DBID");
    }
    const auto bedEdges = document->getDependencyRelationEdges();
    if (std::any_of(bedEdges.begin(), bedEdges.end(), [&](const auto& edge) {
            return edge.sourceId == bed->getDBInstanceID() &&
                edge.targetId == mesh->getDBInstanceID();
        })) {
        return fail("print bed created a no-op dependency to its model");
    }

    mesh->setPosition(Vector3(200.0f, 0.0f, 0.0f));
    if (!bed->isWallCollisionSet(1)) {
        return fail("model transform did not update its print bed collision state");
    }
    mesh->setPosition(Vector3(0.0f, 0.0f, 0.0f));
    if (bed->getCollisionEffectsEnabled()) {
        return fail("returning a model inside the bed did not clear collision state");
    }

    // Non-printing volumes may extend outside the model or below the bed.
    // They remain part of selection bounds, but must not turn the bed red.
    auto modifier = createTestBoxModel({0, 0, -5}, {400, 400, 10});
    modifier.part->setRole(static_cast<int>(ModelPartRole::ParameterModifier));
    if (!document->detachOwnedChild(modifier.part->getDBInstanceID()) ||
        !document->attachOwnedChild(modelGraph.object->getDBInstanceID(),
            modifier.part->getDBInstanceID(), ModelPartDB::kObjectRelation)) {
        return fail("cannot attach an oversized modifier to the printable model");
    }
    for (const auto role : {ModelPartRole::ParameterModifier,
                           ModelPartRole::NegativeVolume,
                           ModelPartRole::SupportEnforcer,
                           ModelPartRole::SupportBlocker}) {
        modifier.part->setRole(static_cast<int>(role));
        document->flushPendingChanges();
        if (bed->getCollisionEffectsEnabled()) {
            return fail("non-printing volume incorrectly collides with the build volume");
        }
    }
    if (mesh->worldBounds().min.z >= 0) {
        return fail("collision filtering changed the model's selection bounds");
    }
    modifier.part->setRole(static_cast<int>(ModelPartRole::Model));
    document->flushPendingChanges();
    if (!(bed->getCollisionMask() & PrintBedDB::CollisionBottom) ||
        !(bed->getCollisionMask() & PrintBedDB::CollisionRight)) {
        return fail("out-of-volume model part did not set the collision mask");
    }
    modifier.part->setRole(static_cast<int>(ModelPartRole::ParameterModifier));
    document->flushPendingChanges();
    if (bed->getCollisionEffectsEnabled()) {
        return fail("changing a part back to modifier did not clear collision state");
    }
    mesh->setPosition({0, 0, -1});
    document->flushPendingChanges();
    if (!(bed->getCollisionMask() & PrintBedDB::CollisionBottom)) {
        return fail("actual model below the bed was not detected");
    }
    mesh->setPosition({0, 0, 0});
    document->flushPendingChanges();

    definition->setWidth(305.0f);
    if (std::fabs(bed->getWidth() - 305.0f) > 0.001f ||
        templateProjectionChanges == 0) {
        return fail("template update did not invalidate the real bed projection");
    }

    const auto serializedBed = std::static_pointer_cast<AutoRegisterDB>(bed)->serialize();
    const auto serializedMesh = std::static_pointer_cast<AutoRegisterDB>(mesh)->serialize();
    if (!serializedBed.contains("TemplateDBId") ||
        serializedBed.value("TemplateDBId").toULongLong() !=
            definition->getDBInstanceID().getValue()) {
        return fail("template relation was not serialized on the real bed");
    }
    if (!serializedMesh.contains("ParentPrintBedDBId") ||
        serializedMesh.value("ParentPrintBedDBId").toULongLong() !=
            bed->getDBInstanceID().getValue()) {
        return fail("real bed relation was not serialized on the model");
    }

    const auto bedClone = std::dynamic_pointer_cast<PrintBedDB>(bed->clone());
    const auto meshClone = std::dynamic_pointer_cast<ModelInstanceDB>(mesh->clone());
    if (!bedClone || bedClone->getTemplateDBId().isValid() ||
        !meshClone || meshClone->getParentPrintBedDBId().isValid()) {
        return fail("node clone retained relation ids before remapping");
    }

    document->removeChangeListener(listener);

    auto config = GeoPlatform::SlicingConfigDB::createDefault();
    auto secondBed = trans::TransDB::create<PrintBedDB>();
    if (!config || !secondBed) return fail("failed to create active plate fixture");
    secondBed->setTemplateDBId(definition->getDBInstanceID());
    if (bed->hasInactiveAppearance(DBInstanceID{}) || secondBed->hasInactiveAppearance(DBInstanceID{}))
        return fail("missing active plate changed normal bed appearance");
    config->setActivePrintBedDBId(bed->getDBInstanceID());
    if (bed->hasInactiveAppearance(config->getActivePrintBedDBId()) ||
        !secondBed->hasInactiveAppearance(config->getActivePrintBedDBId()))
        return fail("initial active plate appearance did not distinguish the two instances");
    const auto secondBedBeforeSwitch = std::static_pointer_cast<AutoRegisterDB>(secondBed)->serialize();
    std::vector<DBInstanceID> appearanceUpdates;
    const auto appearanceListener = document->addChangeListener(
        [&](const DocumentManager::ChangeNotification& change) {
            if (change.propertyName == PrintBedDB::kActivePlateAppearance)
                appearanceUpdates.push_back(change.id);
        });
    config->setActivePrintBedDBId(secondBed->getDBInstanceID());
    document->removeChangeListener(appearanceListener);
    std::sort(appearanceUpdates.begin(), appearanceUpdates.end());
    if (appearanceUpdates != std::vector{bed->getDBInstanceID(), secondBed->getDBInstanceID()}) {
        return fail("switching plates did not invalidate exactly the old and new bed appearances");
    }
    if (!bed->hasInactiveAppearance(config->getActivePrintBedDBId()) ||
        secondBed->hasInactiveAppearance(config->getActivePrintBedDBId()) ||
        std::static_pointer_cast<AutoRegisterDB>(bed)->serialize() != serializedBed ||
        std::static_pointer_cast<AutoRegisterDB>(secondBed)->serialize() != secondBedBeforeSwitch) {
        return fail("switching plates did not derive appearance independently of serialized beds");
    }
    {
        auto deletion = DocumentManager::instance()->transactionDocument().beginTransaction("Remove active print plate").value();
        if (!document->unregisterDBInstance(secondBed->getDBInstanceID()))
            return fail("failed to remove active print plate");
        deletion.commit();
    }
    document->flushPendingChanges();
    if (config->getActivePrintBedDBId() != bed->getDBInstanceID()) {
        return fail("removing the active plate did not activate the remaining usable bed");
    }
    return 0;
}
} // namespace plate

namespace widget {
namespace {

int fail(const char* message) {
    std::cerr << message << std::endl;
    return 1;
}

bool near(float lhs, float rhs) {
    return std::abs(lhs - rhs) < 0.001f;
}

bool sameBounds(const ActorDB::BoundingBox& lhs,
                const ActorDB::BoundingBox& rhs) {
    return lhs.valid == rhs.valid &&
        (!lhs.valid ||
         (near(lhs.min.x, rhs.min.x) && near(lhs.min.y, rhs.min.y) &&
          near(lhs.min.z, rhs.min.z) && near(lhs.max.x, rhs.max.x) &&
          near(lhs.max.y, rhs.max.y) && near(lhs.max.z, rhs.max.z)));
}

ActorDB::BoundingBox transformedVertexBounds(
    const std::vector<GeomTriangle>& triangles,
    const Transform::Matrix4& matrix) {
    ActorDB::BoundingBox result;
    result.min = Vector3(std::numeric_limits<float>::max(),
                         std::numeric_limits<float>::max(),
                         std::numeric_limits<float>::max());
    result.max = Vector3(std::numeric_limits<float>::lowest(),
                         std::numeric_limits<float>::lowest(),
                         std::numeric_limits<float>::lowest());
    const auto expand = [&result, &matrix](const Vector3& point) {
        const Eigen::Vector4f world =
            matrix * Eigen::Vector4f(point.x, point.y, point.z, 1.0f);
        result.min.x = std::min(result.min.x, world.x());
        result.min.y = std::min(result.min.y, world.y());
        result.min.z = std::min(result.min.z, world.z());
        result.max.x = std::max(result.max.x, world.x());
        result.max.y = std::max(result.max.y, world.y());
        result.max.z = std::max(result.max.z, world.z());
        result.valid = true;
    };
    for (const auto& triangle : triangles) {
        expand(triangle.vertex1);
        expand(triangle.vertex2);
        expand(triangle.vertex3);
    }
    return result;
}

} // namespace

int bounds() {
    auto* document = DocumentManager::instance();
    DocumentManager::instance()->transactionDocument().clearHistory();
    GeoPlatform::DBRelations::registerModule();

    const auto cubeGraph = createTestBoxModel({2.0f, 3.0f, 4.0f}, {2.0f, 4.0f, 6.0f});
    const auto cube = cubeGraph.instance;
    cube->setPosition(Vector3(10.0f, 20.0f, 30.0f));
    const ActorDB::BoundingBox expectedCubeLocal{
        Vector3(1.0f, 1.0f, 1.0f), Vector3(3.0f, 5.0f, 7.0f), true};
    const ActorDB::BoundingBox expectedCubeWorld{
        Vector3(11.0f, 21.0f, 31.0f), Vector3(13.0f, 25.0f, 37.0f), true};
    if (!sameBounds(cube->localBounds(), expectedCubeLocal) ||
        !sameBounds(cube->worldBounds(), expectedCubeWorld)) {
        return fail("local bounds and Transform responsibilities are mixed");
    }

    const std::vector<GeomTriangle> triangles{
        GeomTriangle{Vector3(0.0f, 0.0f, 0.0f),
                     Vector3(4.0f, 0.0f, 0.0f),
                     Vector3(0.0f, 2.0f, 3.0f)},
        GeomTriangle{Vector3(4.0f, 0.0f, 0.0f),
                     Vector3(4.0f, 2.0f, 3.0f),
                     Vector3(0.0f, 2.0f, 3.0f)}};
    const auto modelGraph = createTestModelGraph(triangles);
    const auto mesh = modelGraph.instance;
    const auto box = trans::TransDB::create<SelectionBoxWidgetDB>(
        mesh->getDBInstanceID());
    if (!document || !mesh || !box || !box->getHasValidBounds()) {
        return fail("failed to create linked model selection box");
    }

    const auto relationEdges = document->getDependencyRelationEdges();
    const bool attached = std::any_of(
        relationEdges.begin(), relationEdges.end(), [&](const auto& edge) {
            return edge.sourceId == mesh->getDBInstanceID() &&
                   edge.targetId == box->getDBInstanceID() &&
                   edge.relationName == ModelWidgetRelations::SelectionBoxRelation;
        });
    if (!attached) {
        return fail("selection box dependency relation was not attached");
    }

    Transform transformed;
    transformed.rotateWXYZ(45.0f, Vector3(1.0f, 0.0f, 0.0f));
    transformed.setPosition(Vector3(10.0f, 20.0f, 5.0f));
    {
        auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("transform linked model").value();
        mesh->setTransform(transformed);
        transaction.commit();
    }
    const auto rotatedExpected = transformedVertexBounds(
        triangles, mesh->getTransformMatrix());
    const auto rotatedActual = mesh->worldBounds();
    const ActorDB::BoundingBox rotatedBox{
        box->getModelBoundsMin(), box->getModelBoundsMax(),
        box->getHasValidBounds()};
    if (!sameBounds(rotatedActual, rotatedExpected) ||
        !sameBounds(rotatedBox, rotatedExpected)) {
        return fail("rotation did not produce exact model/selection bounds");
    }

    if (!DocumentManager::instance()->transactionDocument().undo()) {
        return fail("failed to undo model rotation");
    }
    const auto undoExpected = transformedVertexBounds(
        triangles, mesh->getTransformMatrix());
    const ActorDB::BoundingBox undoBox{
        box->getModelBoundsMin(), box->getModelBoundsMax(),
        box->getHasValidBounds()};
    if (!sameBounds(mesh->worldBounds(), undoExpected) ||
        !sameBounds(undoBox, undoExpected)) {
        return fail("undo did not restore model/selection bounds");
    }
    if (!DocumentManager::instance()->transactionDocument().redo()) {
        return fail("failed to redo model rotation");
    }
    const auto redoExpected = transformedVertexBounds(
        triangles, mesh->getTransformMatrix());
    const ActorDB::BoundingBox redoBox{
        box->getModelBoundsMin(), box->getModelBoundsMax(),
        box->getHasValidBounds()};
    if (!sameBounds(mesh->worldBounds(), redoExpected) ||
        !sameBounds(redoBox, redoExpected)) {
        return fail("redo did not restore model/selection bounds");
    }

    const Vector3 dragDelta(7.0f, -3.0f, 2.5f);
    mesh->setPosition(mesh->getPosition() + dragDelta);
    const auto draggedExpected = transformedVertexBounds(
        triangles, mesh->getTransformMatrix());
    const auto draggedActual = mesh->worldBounds();
    const ActorDB::BoundingBox draggedBox{
        box->getModelBoundsMin(), box->getModelBoundsMax(),
        box->getHasValidBounds()};
    if (!sameBounds(draggedActual, draggedExpected) ||
        !sameBounds(draggedBox, draggedExpected)) {
        return fail("drag did not move model/selection bounds exactly");
    }

    return 0;
}
} // namespace widget

namespace surface {
namespace {
int fail(const char* message) {
    std::cerr << message << std::endl;
    return 1;
}
}

int ownership() {
    auto* document = DocumentManager::instance();
    auto& transactions = DocumentManager::instance()->transactionDocument();

    transactions.clearHistory();
    GeoPlatform::DBRelations::registerModule();

    auto graph = createTestModelGraph();
    auto mesh = graph.instance;
    auto part = graph.part;
    if (!document || !mesh || !part) return fail("failed to create model");

    auto createColors = transactions.beginTransaction("create model surface colors").value();
    auto colors = trans::TransDB::create<ModelSurfaceColorDB>();
    if (!colors) return fail("failed to create surface colors");
    if (!document->attachOwnedChild(
            part->getDBInstanceID(), colors->getDBInstanceID(),
            ModelPartDB::kSurfaceColorsRelation) ||
        part->surfaceColors() != colors) {
        return fail("concrete surface-color relationship failed to attach");
    }
    colors->setSurfaceColorData("encoded-colors");
    colors->setRevision(1);
    createColors.commit();

    if (document->getOwner(colors->getDBInstanceID()) != part->getDBInstanceID()) {
        return fail("surface colors were not owned by their part");
    }
    const auto children = document->getOwnedChildren(
        part->getDBInstanceID(), ModelPartDB::kSurfaceColorsRelation);
    if (children.size() != 1 || children.front() != colors->getDBInstanceID()) {
        return fail("surface color ownership cardinality mismatch");
    }
    const auto dependencyEdges = document->getDependencyRelationEdges();
    if (std::any_of(dependencyEdges.begin(), dependencyEdges.end(),
                    [&](const auto& edge) {
                        return edge.sourceId == colors->getDBInstanceID() &&
                            edge.targetId == part->getDBInstanceID() &&
                            edge.relationName ==
                                ModelPartDB::kSurfaceColorsRelation;
                    })) {
        return fail("owned surface colors created a duplicate dependency edge");
    }

    int partInvalidations = 0;
    int objectInvalidations = 0;
    int instanceInvalidations = 0;
    const auto listenerId = document->addChangeListener(
        [&](const DocumentManager::ChangeNotification& change) {
            if (change.changeType != ChangeType::PROPERTY_CHANGED) return;
            if (change.id == part->getDBInstanceID() &&
                change.propertyName == ModelPartDB::kSurfaceColorsRelation) {
                ++partInvalidations;
            } else if (change.id == graph.object->getDBInstanceID() &&
                       change.propertyName == ModelPartDB::kObjectRelation) {
                ++objectInvalidations;
            } else if (change.id == mesh->getDBInstanceID() &&
                       change.propertyName ==
                           ModelInstanceDB::kObjectRelation) {
                ++instanceInvalidations;
            }
        });
    colors->setRevision(2);
    document->removeChangeListener(listenerId);
    if (partInvalidations == 0 || objectInvalidations == 0 ||
        instanceInvalidations == 0) {
        return fail("surface color change did not propagate to its instance");
    }

    document->detachOwnedChild(colors->getDBInstanceID());
    if (document->getOwner(colors->getDBInstanceID()).isValid() ||
        part->surfaceColors()) {
        return fail("concrete surface-color relationship failed to detach");
    }

    document->attachOwnedChild(
        part->getDBInstanceID(), colors->getDBInstanceID(),
        ModelPartDB::kSurfaceColorsRelation);
    if (document->getOwner(colors->getDBInstanceID()) != part->getDBInstanceID()) {
        return fail("concrete surface-color relationship failed to reconcile");
    }

    const auto serializedPart =
        std::static_pointer_cast<AutoRegisterDB>(part)->serialize();
    const auto serialized =
        std::static_pointer_cast<AutoRegisterDB>(colors)->serialize();
    if (serializedPart.contains("SurfaceColorDBId") ||
        serialized.contains("SourcePartId") ||
        serialized.value("SurfaceColorData").toString() != QStringLiteral("encoded-colors")) {
        return fail("surface color ownership/data did not serialize");
    }

    DBCopyResult copyResult;
    {
        auto guard = DocumentManager::instance()->transactionDocument().beginTransaction("copy colored model aggregate").value();
        DBCopyService copyService(*document);
        copyResult = copyService.copy({graph.object->getDBInstanceID()});
        if (!copyResult.success) {
            guard.rollback();
            std::cerr << copyResult.error << std::endl;
            return fail("failed to copy colored model aggregate");
        }
        guard.commit();
    }

    const auto copiedObjectIdIt = copyResult.idMap.find(
        graph.object->getDBInstanceID());
    const auto copiedMeshIdIt = copyResult.idMap.find(mesh->getDBInstanceID());
    const auto copiedPartIdIt = copyResult.idMap.find(part->getDBInstanceID());
    const auto copiedColorsIdIt = copyResult.idMap.find(colors->getDBInstanceID());
    if (copyResult.rootIds.size() != 1 ||
        copiedObjectIdIt == copyResult.idMap.end() ||
        copiedMeshIdIt == copyResult.idMap.end() ||
        copiedPartIdIt == copyResult.idMap.end() ||
        copiedColorsIdIt == copyResult.idMap.end() ||
        copyResult.rootIds.front() != copiedObjectIdIt->second) {
        return fail("copy result did not contain the complete aggregate mapping");
    }

    auto copiedMesh = std::dynamic_pointer_cast<ModelInstanceDB>(
        document->getDBInstance(copiedMeshIdIt->second));
    auto copiedPart = document->getDB<ModelPartDB>(copiedPartIdIt->second);
    auto copiedColors = std::dynamic_pointer_cast<ModelSurfaceColorDB>(
        document->getDBInstance(copiedColorsIdIt->second));
    if (!copiedMesh || !copiedPart || !copiedColors ||
        copiedMesh->getDBInstanceID() == mesh->getDBInstanceID() ||
        copiedColors->getDBInstanceID() == colors->getDBInstanceID()) {
        return fail("copy operation did not create distinct DB nodes");
    }
    if (copiedPart->surfaceColors() != copiedColors ||
        document->getOwner(copiedColors->getDBInstanceID()) != copiedPartIdIt->second) {
        return fail("copy operation did not remap the surface-color ownership relation");
    }
    if (copiedColors->getSurfaceColorData() != colors->getSurfaceColorData() ||
        copiedColors->getRevision() != colors->getRevision()) {
        return fail("copy operation did not preserve surface-color payload");
    }

    auto deleteColored = transactions.beginTransaction("delete colored model").value();
    if (!document->unregisterDBInstance(graph.object->getDBInstanceID())) {
        return fail("failed to delete colored model");
    }
    deleteColored.commit();
    if (document->getDBInstance(colors->getDBInstanceID())) {
        return fail("surface colors survived cascade model deletion");
    }
    if (!document->getDBInstance(copiedMesh->getDBInstanceID()) ||
        !document->getDBInstance(copiedColors->getDBInstanceID())) {
        return fail("deleting the source aggregate also deleted its copy");
    }

    if (!transactions.undo()) return fail("failed to undo colored model deletion");
    if (!document->getDBInstance(mesh->getDBInstanceID()) ||
        !document->getDBInstance(colors->getDBInstanceID()) ||
        document->getOwner(colors->getDBInstanceID()) != part->getDBInstanceID()) {
        return fail("undo did not restore the model surface color aggregate");
    }

    if (!transactions.undo()) return fail("failed to undo aggregate copy");
    if (document->getDBInstance(copiedMesh->getDBInstanceID()) ||
        document->getDBInstance(copiedColors->getDBInstanceID())) {
        return fail("undo did not remove the copied aggregate");
    }
    if (!document->getDBInstance(mesh->getDBInstanceID()) ||
        !document->getDBInstance(colors->getDBInstanceID())) {
        return fail("undoing the copy removed the source aggregate");
    }

    if (!transactions.redo()) return fail("failed to redo aggregate copy");
    if (!document->getDBInstance(copiedMesh->getDBInstanceID()) ||
        !document->getDBInstance(copiedColors->getDBInstanceID()) ||
        copiedPart->surfaceColors() != copiedColors ||
        document->getOwner(copiedColors->getDBInstanceID()) != copiedPartIdIt->second) {
        return fail("redo did not restore the copied aggregate and its relation");
    }

    return 0;
}
} // namespace surface

namespace support {
namespace {
int fail(const char* message) {
    std::cerr << message << '\n';
    return 1;
}

std::shared_ptr<const IndexedTriangleMesh> triangle() {
    auto geometry = std::make_shared<IndexedTriangleMesh>();
    geometry->positions = {
        Vector3(0.0f, 0.0f, 0.0f),
        Vector3(1.0f, 0.0f, 0.0f),
        Vector3(0.0f, 1.0f, 0.0f)};
    geometry->indices = {0, 1, 2};
    geometry->rebuildVertexNormals();
    return geometry;
}
} // namespace

int ownership() {
    auto* document = DocumentManager::instance();
    auto& transactions = DocumentManager::instance()->transactionDocument();
    transactions.clearHistory();
    GeoPlatform::DBRelations::registerModule();

    auto model = createTestModelGraph().instance;
    if (!document || !model) return fail("failed to create support source model");

    std::shared_ptr<ManualSupportDB> support;
    {
        auto guard = DocumentManager::instance()->transactionDocument().beginTransaction("create manual support aggregate").value();
        support = trans::TransDB::create<ManualSupportDB>();
        if (!support || !document->attachOwnedChild(
                model->getDBInstanceID(), support->getDBInstanceID(),
                ManualSupportRelations::ManualSupportRelation)) {
            guard.rollback();
            return fail("failed to attach manual support aggregate");
        }
        support->replaceSelectionSnapshot("selection-v1", 1);
        guard.commit();
    }

    if (ManualSupportRelations::findForModel(model->getDBInstanceID()) !=
            support ||
        document->getOwner(support->getDBInstanceID()) !=
            model->getDBInstanceID()) {
        return fail("manual support ownership invariant was not established");
    }

    auto duplicate = trans::TransDB::create<ManualSupportDB>();
    if (document->attachOwnedChild(
            model->getDBInstanceID(), duplicate->getDBInstanceID(),
            ManualSupportRelations::ManualSupportRelation)) {
        return fail("single support ownership accepted a duplicate child");
    }
    document->unregisterDBInstance(duplicate->getDBInstanceID());

    const auto revisionOneGeometry = triangle();
    if (!support->setGeneratedGeometry(revisionOneGeometry, 1) ||
        !support->hasGeneratedGeometry()) {
        return fail("current-revision support geometry was rejected");
    }

    {
        auto guard = DocumentManager::instance()->transactionDocument().beginTransaction("edit manual support selection").value();
        support->replaceSelectionSnapshot("selection-v2", 2);
        guard.commit();
    }
    if (support->hasGeneratedGeometry() || support->getGeneratedGeometry()) {
        return fail("selection revision did not invalidate derived support geometry");
    }
    if (support->setGeneratedGeometry(revisionOneGeometry, 1)) {
        return fail("stale asynchronous support geometry was accepted");
    }
    if (!support->setGeneratedGeometry(triangle(), 2)) {
        return fail("new-revision support geometry was rejected");
    }

    if (!transactions.undo() || support->getRevision() != 1 ||
        support->getSelectionStateBlob() != "selection-v1" ||
        support->hasGeneratedGeometry()) {
        return fail("undo did not restore state and invalidate derived geometry");
    }
    if (!transactions.redo() || support->getRevision() != 2 ||
        support->getSelectionStateBlob() != "selection-v2" ||
        support->hasGeneratedGeometry()) {
        return fail("redo did not restore state and keep derived geometry invalid");
    }

    DBCopyResult copyResult;
    {
        auto guard = DocumentManager::instance()->transactionDocument().beginTransaction("copy manual support aggregate").value();
        DBCopyService copyService(*document);
        copyResult = copyService.copy({model->getDBInstanceID()});
        if (!copyResult.success) {
            guard.rollback();
            return fail("failed to copy manual support aggregate");
        }
        guard.commit();
    }
    const auto copiedModelIt = copyResult.idMap.find(model->getDBInstanceID());
    const auto copiedSupportIt = copyResult.idMap.find(support->getDBInstanceID());
    if (copiedModelIt == copyResult.idMap.end() ||
        copiedSupportIt == copyResult.idMap.end()) {
        return fail("copy omitted a manual support aggregate node");
    }
    auto copiedSupport = std::dynamic_pointer_cast<ManualSupportDB>(
        document->getDBInstance(copiedSupportIt->second));
    auto copiedModel = document->getDB<ModelInstanceDB>(copiedModelIt->second);
    if (!copiedSupport || !copiedModel ||
        ManualSupportRelations::findForModel(copiedModelIt->second) !=
            copiedSupport ||
        document->getOwner(copiedSupportIt->second) != copiedModelIt->second ||
        copiedSupport->getSelectionStateBlob() != "selection-v2" ||
        copiedSupport->hasGeneratedGeometry()) {
        return fail("copy did not remap ownership or correctly discard derived geometry");
    }

    {
        auto guard = DocumentManager::instance()->transactionDocument().beginTransaction("delete manual support source model").value();
        if (!document->unregisterDBInstance(model->getDBInstanceID())) {
            guard.rollback();
            return fail("failed to delete manual support source model");
        }
        guard.commit();
    }
    if (document->getDBInstance(support->getDBInstanceID())) {
        return fail("manual support aggregate survived cascade model deletion");
    }
    if (!document->getDBInstance(copiedModelIt->second) ||
        !document->getDBInstance(copiedSupportIt->second)) {
        return fail("deleting source aggregate also deleted its independent copy");
    }

    return 0;
}
} // namespace support

// Observe the real importer without loading windows or inspecting business
// correctness here. The calling script owns validation of these observations.
int runGCodeImportProbe(int argc, char* argv[]) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    app.setOrganizationName("FileImportProbe");
    app.setApplicationName("FileImportProbe");
    const auto args = app.arguments();
    registerApplicationModules();
    MenuData::getInstance()->loadMenusFromFile(args.value(4));
    {
        auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("File import fixture").value();
        AutoRegisterDB::create<PrintBedDB>();
        transaction.commit();
    }
    const auto importer = std::dynamic_pointer_cast<GCodeImportHandler>(
        ActionHandlerRegistry::instance().getOrCreateHandler("load_gcode_file"));
    if (!importer) return 2;
    QElapsedTimer elapsed;
    elapsed.start();
    const auto record = [&](QJsonObject observation) {
        observation.insert("elapsedMs", elapsed.elapsed());
        QFile file(args.value(3));
        if (!file.open(QIODevice::WriteOnly | QIODevice::Append)) {
            QCoreApplication::exit(2);
            return;
        }
        file.write(QJsonDocument(observation).toJson(QJsonDocument::Compact) + '\n');
    };
    QObject::connect(importer.get(), &GCodeImportHandler::importCompleted, &app,
                     [&](const QString& id, bool success, const QString& error) {
        QJsonObject observation{{"event", "completed"}, {"success", success},
                                {"error", error}, {"dbInstanceId", id},
                                {"environment", MenuData::getInstance()->currentEnvironment()}};
        const auto object = DocumentManager::instance()->getDBInstance(DBInstanceID(id.toLongLong()));
        if (const auto preview = std::dynamic_pointer_cast<GeoPlatform::ToolpathPreviewDB>(object)) {
            observation.insert("totalLayers", preview->getTotalLayers());
            observation.insert("renderSegmentCount", static_cast<qint64>(preview->getSegments().size()));
            observation.insert("totalTimeSeconds", preview->getTotalTime());
            observation.insert("sourceFile", QString::fromStdString(preview->getSourceModelName()));
            try {
                const auto state = trans::serializeState(*preview);
                const QByteArray bytes(reinterpret_cast<const char*>(state.data()), state.size());
                observation.insert("serializationFormat", QString::fromLatin1(trans::SerializedStateFormat));
                observation.insert("serializedBase64", QString::fromLatin1(bytes.toBase64()));
            } catch (const std::exception& exception) {
                observation.insert("serializationError", QString::fromUtf8(exception.what()));
            }
        }
        record(observation);
        QTimer::singleShot(200, &app, &QCoreApplication::quit);
    });
    QTimer::singleShot(0, &app, [&] {
        auto* manager = ActionManager::getInstance();
        const bool accepted = manager->triggerAction("file.import", {{"filePath", args.value(2)}});
        record({{"event", "dispatch"}, {"accepted", accepted},
                {"outcome", QJsonObject::fromVariantMap(manager->lastActionOutcome())}});
        if (!accepted) QCoreApplication::quit();
    });
    QTimer::singleShot(60000, &app, [&] {
        record({{"event", "deadline"}});
        QCoreApplication::exit(2);
    });
    const int result = app.exec();
    ActionManager::getInstance()->cleanupBeforeShutdown();
    ActionHandlerRegistry::instance().clearCache();
    return result;
}

int startDeployedApplication(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const auto arguments = app.arguments();
    QTemporaryDir fixture;
    if (!fixture.isValid()) return 1;
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert("GEOPLATFORM_CONFIG_ROOT", fixture.filePath("config"));
    environment.insert("GEOPLATFORM_OUTPUT_ROOT", fixture.filePath("output"));
    environment.remove("GEOPLATFORM_JOURNAL_USE_DESKTOP_SLICER_CONFIG");
    QProcess probe;
    if (arguments.size() != 3) return 1;
    QTcpServer reservation;
    if (!reservation.listen(QHostAddress::LocalHost)) return 1;
    const auto port = QString::number(reservation.serverPort());
    reservation.close();
    environment.insert("GEOPLATFORM_LOG_CONSOLE", "1");
    environment.insert("GEOPLATFORM_JOURNAL_SESSION", "1");
    probe.setProcessEnvironment(environment);
    probe.setProcessChannelMode(QProcess::MergedChannels);
    probe.start(arguments[2], {"--ghost-port", port, "--journal-replay-id",
                              QUuid::createUuid().toString(QUuid::Id128)});
    if (!probe.waitForStarted()) return 1;
    QByteArray log;
    const bool ready = QTest::qWaitFor([&] {
        probe.waitForReadyRead(50);
        log += probe.readAll();
        return log.contains("Journal service ready") || probe.state() == QProcess::NotRunning;
    }, 60000);
    const auto scene = log.indexOf("[STARTUP] stage=Scene ");
    const auto frame = log.indexOf("[STARTUP] stage=FirstFrame ");
    const auto usable = log.indexOf("[STARTUP] stage=Ready ");
    const auto journal = log.indexOf("Journal service ready");
    const bool passed = ready && probe.state() == QProcess::Running && scene >= 0 &&
        scene < frame && frame < usable && usable < journal;
    if (probe.state() == QProcess::Running) {
        probe.terminate();
        if (!probe.waitForFinished(5000)) {
            probe.kill();
            probe.waitForFinished(5000);
        }
    }
    (passed ? std::cout : std::cerr) << (passed ? "Deployed App produced its first frame and reached Journal readiness\n" : log.constData());
    return passed ? 0 : 1;
}

int sliceAndExport(int argc, char** argv) {
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    app.setOrganizationName("GeoPlatformTests");
    app.setApplicationName("AppCheckSlice");
    QTemporaryDir fixture;
    if (!fixture.isValid()) return 1;
    qputenv("GEOPLATFORM_CONFIG_ROOT", fixture.path().toUtf8());
    SettingsHelper::getInstance()->init();
    NotificationManager::initialize(app);
    registerApplicationModules();
    const auto cleanup = qScopeGuard([] {
        ActionManager::getInstance()->cleanupBeforeShutdown();
        ActionHandlerRegistry::instance().clearCache();
        SlicingPreviewBridge::instance()->clearPreview();
    });
    try {
        using namespace GeoPlatform;
        const auto require = [](bool ok, const char* message) {
            if (!ok) throw std::runtime_error(message);
        };
        MenuData::getInstance()->loadMenusFromFile(QStringLiteral(SHARED_3MF_MENUS));
        auto* settings = SliceSettingsBridge::instance();
        require(bool(SlicingBackend::instance().activeProfileSnapshot()), "No usable slicer profile");
        const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
        definition->setWidth(200);
        definition->setHeight(200);
        const auto bed = trans::TransDB::create<PrintBedDB>();
        bed->setTemplateDBId(definition->getDBInstanceID());
        const auto model = createTestBoxModel({0, 0, 4}, {12, 12, 8});
        require(bool(model), "Cannot create closed slice fixture");
        model.instance->setParentPrintBedDBId(bed->getDBInstanceID());
        constexpr auto action = "model.sliceAll";
        auto* actions = ActionManager::getInstance();
        auto* bridge = SlicingPreviewBridge::instance();
        // Export the same real model through the editable model Action before slicing.
        const auto modelPath = fixture.filePath("export.stl");
        QVariantMap modelExportOutcome;
        QString modelExportId;
        const auto modelExportConnection = QObject::connect(actions, &ActionManager::invocationCompleted, &app,
            [&](const QString& id, const QVariantMap& outcome) {
                if (id == modelExportId) modelExportOutcome = outcome;
            });
        const auto disconnectModelExport = qScopeGuard([&] { QObject::disconnect(modelExportConnection); });
        const auto modelExport = actions->invokeTrackedAction("model.export", {
            {"filePath", modelPath}, {"format", "stl"}, {"scope", "selection"},
            {"modelIds", QVariantList{model.instance->getDBInstanceID().toQString()}},
            {"printBedId", bed->getDBInstanceID().toQString()}});
        modelExportId = modelExport.value("invocationId").toString();
        require(modelExport.value("accepted").toBool(), "Model export Action rejected");
        if (modelExport.value("pending").toBool()) {
            require(QTest::qWaitFor([&] { return !modelExportOutcome.isEmpty(); }, 15000),
                    "Model export did not complete");
        } else {
            modelExportOutcome = modelExport;
        }
        require(modelExportOutcome.value("success").toBool(),
                qPrintable("Model export failed: " + modelExportOutcome.value("error").toString()));
        auto exportedMesh = vtkSmartPointer<vtkSTLReader>::New();
        exportedMesh->SetFileName(QFile::encodeName(modelPath).constData());
        exportedMesh->Update();
        const auto* exportedBounds = exportedMesh->GetOutput()->GetBounds();
        require(exportedMesh->GetOutput()->GetNumberOfPolys() == 12 &&
                    std::abs(exportedBounds[1] - exportedBounds[0] - 12) < 0.01 &&
                    std::abs(exportedBounds[3] - exportedBounds[2] - 12) < 0.01 &&
                    std::abs(exportedBounds[5] - exportedBounds[4] - 8) < 0.01,
                "Exported model STL must retain the closed box triangles and dimensions");
        std::cout << "Exported model via model.export and verified 12 STL triangles and 12x12x8 bounds\n";
        const auto destination = fixture.filePath("export.gcode");
        require(!bridge->exportCurrentPrintOutputAs("gcode", destination) && !QFile::exists(destination),
                "App exported before a result was published");
        const auto receipt = actions->invokeActionWithReceipt(action, {
            {"printBedId", bed->getDBInstanceID().toQString()},
        });
        require(receipt.value("accepted").toBool() && receipt.value("success").toBool(),
                qPrintable("Slice action rejected: " +
                    QString::fromUtf8(QJsonDocument::fromVariant(receipt).toJson(QJsonDocument::Compact))));
        require(QTest::qWaitFor([&] { return !TaskStateNotifier::instance()->isBusy(); }, 45000),
                "Slice did not settle");
        const auto result = bridge->currentOutput();
        require(result && bridge->printOutputReady() && bridge->geometryAvailable(),
                "Successful slice did not publish a file and preview geometry");
        require(result->sourceScope == ToolpathPreviewSourceScope::Plate &&
                    result->printBedId == bed->getDBInstanceID() &&
                    result->sourceModelIds == std::vector{model.instance->getDBInstanceID()},
                "Published slice lost its source model or build plate");
        require(!settings->hasPendingReslice(), "Successful slice left the active configuration dirty");
        QFile original(bridge->printOutputPath());
        require(original.open(QIODevice::ReadOnly), "Published G-code cannot be read");
        const auto gcode = original.readAll();
        require(gcode.size() > 100 && gcode.contains("\nG1 ") && gcode.contains("\n;"),
                "Published file lacks G-code motion and metadata");
        require(bridge->exportCurrentPrintOutputAs("gcode", destination), "App G-code export failed");
        QFile exported(destination);
        require(exported.open(QIODevice::ReadOnly) && exported.readAll() == gcode,
                "Export differs from the current slice result");
        std::cout << "Sliced one closed model using the active profile and verified " << gcode.size()
                  << " exported G-code bytes\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2) {
        const std::string_view contract = argv[1];
        if (contract == "open-request") return external::parse(argc, argv);
        if (contract == "ipc") return ipc::forward(argc, argv);
        if (contract == "download") return download::transfer(argc, argv);
        if (contract == "import-completion") return completion::track(argc, argv);
        if (contract == "import-routing") return routing::dispatch(argc, argv);
        if (contract == "import-3mf") return shared3mf::run(argc, argv);
        if (contract == "configuration") return configuration::run(argc, argv);
        if (contract == "plate") return plates::run(argc, argv);
        if (contract == "document") return document::serialization(argc, argv);
        if (contract == "project") return project::semantics(argc, argv);
        if (contract == "temporary") return temporary::lifetime();
        if (contract == "geometry") return geometry::versioning(argc, argv);
        if (contract == "ownership") return ownership::graph(argc, argv);
        if (contract == "editing") return editing::run(argc, argv);
        if (contract == "plate-relations" || contract == "--plate-lock-only" || contract == "--plate-name-only")
            return plate::run(argc, argv);
        if (contract == "widget") return widget::bounds();
        if (contract == "surface") return surface::ownership();
        if (contract == "support") return support::ownership();
        if (contract == "--gcode-import-probe" && argc == 5) return runGCodeImportProbe(argc, argv);
        if (contract == "startup") return startDeployedApplication(argc, argv);
        if (contract == "slice-export") return sliceAndExport(argc, argv);
    }
    std::cerr << "Specify a registered AppCheck contract\n";
    return 1;
}
