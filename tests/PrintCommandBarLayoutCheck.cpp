#include <SlicingPreviewBridge.hpp>
#include <ToolpathResultPublication.hpp>
#include <ActionContext.hpp>
#include <DocumentManager.hpp>
#include <ModelInstanceDB.hpp>
#include <PrintBedDB.hpp>
#include <PrintBedRelations.hpp>
#include <PrintBedTemplateDB.hpp>
#include <ProjectImportHandler.hpp>
#include <SlicingConfigDB.hpp>
#include <ToolpathPreviewRelations.hpp>
#include <TransactionManager.hpp>
#include <QJsonArray>
#include <QJsonDocument>
// Exercise the production command bar and SmoothUI controls with in-memory services.
#include <QDir>
#include <QFile>
#include <QFont>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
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
#include <memory>
#include <stdexcept>

Q_IMPORT_QML_PLUGIN(SmoothUIPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_ControlsPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_implPlugin)

namespace {
class ChineseCommandBarTranslator final : public QTranslator {
public:
    bool isEmpty() const override { return false; }
    QString translate(const char*, const char* text, const char*, int) const override {
        const QString source = QString::fromUtf8(text);
        if (source == "Add Model") return QStringLiteral("添加模型");
        if (source == "Slice Current Plate") return QStringLiteral("切片当前盘");
        if (source == "Send to Printer") return QStringLiteral("发送到打印机");
        if (source == "Connect to Send") return QStringLiteral("连接后发送");
        return {};
    }
};

void check(bool ok, const QString& message) {
    if (!ok) throw std::runtime_error(message.toStdString());
}
void write(const QString& path, const QString& text) {
    QFile file(path);
    check(file.open(QIODevice::WriteOnly), path);
    file.write(text.toUtf8());
}
QString source(const QString& path) {
    QFile file(QStringLiteral(PRINTER_QML_ROOT) + '/' + path);
    check(file.open(QIODevice::ReadOnly | QIODevice::Text), "Read production " + path);
    return QString::fromUtf8(file.readAll());
}
QString block(const QString& source, const QString& marker) {
    const auto start = source.indexOf(marker);
    check(start >= 0, "Missing production block: " + marker);
    auto brace = source.indexOf('{', start);
    int depth = 0; QChar quote;
    for (auto i = brace; i < source.size(); ++i) {
        const auto c = source[i];
        if (!quote.isNull()) {
            if (c == '\\') ++i;
            else if (c == quote) quote = QChar();
        } else if (c == '\"' || c == '\'') quote = c;
        else if (c == '{') ++depth;
        else if (c == '}' && --depth == 0) return source.mid(start, i-start+1);
    }
    throw std::runtime_error("Unclosed production block");
}
QVariant eval(QObject* root, const QString& code) {
    QQmlExpression expression(qmlContext(root), root, code);
    auto value = expression.evaluate();
    check(!expression.hasError(), expression.error().toString());
    return value;
}
void verifyItems(QQuickItem* item, QQuickItem* bar, int& actionCount) {
    if (!item->isVisible()) return;
    // Buttons expose down; labels expose text and elide. Ignore shadows/backgrounds.
    const bool button = item->metaObject()->indexOfProperty("down") >= 0;
    const bool label = item->metaObject()->indexOfProperty("elide") >= 0;
    if (button || label) {
        const auto point = item->mapToItem(bar, QPointF());
        const auto description = item->objectName() + " " + item->property("text").toString();
        check(point.x() >= 9 && point.x() + item->width() <= bar->width() - 9,
              "Overflow: " + description + " at " + QString::number(point.x())
              + " width " + QString::number(item->width()) + " bar " + QString::number(bar->width()));
        if (button && item->objectName() != "machineSelectorButton"
                   && item->objectName() != "printerStatusButton"
                   && item->objectName() != "preview.inspection.cursorSnap") {
            ++actionCount;
            check(std::abs(item->width() - item->implicitWidth()) <= 1,
                  "Action stretched/shrunk: " + description);
            // The reviewed theme specifies 12 px on each side. Keep this
            // independent of the implementation's implicit-size expression.
            check(item->property("leftPadding").toReal() == 12
                      && item->property("rightPadding").toReal() == 12,
                  "Action does not use the shared horizontal padding: " + description);
            const auto content = item->property("implicitContentWidth").toReal();
            check(item->width() >= content + 24.0 - 1
                      && item->width() <= std::max(36.0, content + 24.0) + 1,
                  "Excess action padding: " + description);
        }
    }
    for (auto* child : item->childItems()) verifyItems(child, bar, actionCount);
}

void checkPlateOutputReplay(const QTemporaryDir& fixture, QObject* root, SlicingPreviewBridge* bridge) {
    using namespace GPlatform;
    auto* document = DocumentManager::instance();
    auto& history = TransactionManager::instance();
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
    history.clear();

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
            check(!history.isInTransaction() && document->unregisterDBInstance(aId),
                  "File-only publication hook did not remove the source outside a transaction");
        });
    drain();
    check(noTransactionHook && !fileRejected.accepted && fileRejected.error.contains("print bed") &&
          !document->getDBInstance(aId) && bridge->currentOutput() == previousFileOutput &&
          bridge->printOutputPath() == previousPath && QFile::exists(previousPath) && !QFile::exists(candidatePath),
          "File-only publication replaced the other plate's output after losing its source");
    check(document->registerDBInstance(a, TypeID::PRINT_BED_DB) == aId, "Restore the hook fixture's plate");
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
            check(history.isInTransaction() && !document->getDBInstance(previousId) &&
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
        TransactionGuard removal("Roll back preview plate removal");
        check(document->unregisterDBInstance(bId) && !document->getDBInstance(previousId) &&
              !bridge->currentOutput(), "Removing a plate did not cascade to its owned preview");
        removal.rollback();
    }
    drain();
    check(bridge->currentOutput() == previousOutput && bridge->geometryAvailable() &&
          document->getOwner(previousId) == bId && bridge->acceptsPublication(previewEpoch),
          "Queued deletion invalidated the restored plate's current preview");
    {
        TransactionGuard removal("Remove preview plate");
        check(document->unregisterDBInstance(bId) && !document->getDBInstance(previousId),
              "The preview was not owned by its deleted plate");
        removal.commit();
    }
    drain();
    check(!bridge->currentOutput() && !bridge->geometryAvailable() && QFile::exists(previousPath),
          "Deleting the preview's plate retained the result or removed the external file");

    // The real chooser and confirmation handlers keep their original intent
    // invalidated even when another result is published at the same path.
    check(publishToolpathResult(outputFor(aId, previousPath), {}, bridge->beginOutputTask()).accepted,
          "Could not install the result for the confirmation check");
    eval(root, "centralFragment.requestPrintOutputExport('gcode'); root.openPrintConfirmation()");
    check(eval(root, "centralFragment.exportFileRequestId > 0 && sendConfirmation.intentValid").toBool(),
          "The production handlers did not open a save request and valid send intent");
    check(publishToolpathResult(outputFor(aId, previousPath), {}, bridge->beginOutputTask()).accepted,
          "Same-path replacement failed");
    check(eval(root, "sendConfirmation.contextValid && sendConfirmation.invalidated && !sendConfirmation.intentValid").toBool(),
          "Same-path publication revived the old print confirmation");
    eval(root, "root.confirmPrintSend(false)");
    check(eval(root, "sendConfirmation.visible && printerControlOpens === 0").toBool(),
          "An invalidated confirmation reached the send route");
    eval(root, "sendConfirmation.close()");
    const auto staleSavePath = fixture.filePath("stale-chooser.gcode");
    const auto urls = QString::fromUtf8(QJsonDocument(QJsonArray{QUrl::fromLocalFile(staleSavePath).toString()})
        .toJson(QJsonDocument::Compact));
    eval(root, "FilePicker.accepted(centralFragment.exportFileRequestId, " + urls + ")");
    check(!QFile::exists(staleSavePath) && eval(root, "NotificationManager.warnings === 1").toBool(),
          "The stale file chooser accepted a same-path replacement");
    bridge->clearPreview();
    drain();
    std::cout << "Native plate redo, source publication endpoints and stale output intents passed\n";
}
}

int main(int argc, char** argv) {
    QQuickStyle::setStyle("SmoothUI");
    QGuiApplication app(argc, argv);
    try {
        QTemporaryDir fixture;
        const auto module = fixture.path() + "/GPlatform";
        QDir().mkpath(module);
        QString qmldir = "module GPlatform\n";
        for (const auto* name : {"GlobalPrintCommandBar", "MachineSelectionBar", "PrinterStatusBar",
                                "PreviewInspectionHint", "PanelSurface", "AppSurface", "AppPopup",
                                "PrintPopoverHeader"}) {
            const auto file = QString::fromLatin1(name) + ".qml";
            check(QFile::copy(QStringLiteral(PRINTER_QML_ROOT) + "/components/" + file,
                             module + '/' + file), "Copy " + file);
            qmldir += QString::fromLatin1(name) + " 1.0 " + file + '\n';
        }
        check(QFile::copy(QStringLiteral(PRINTER_QML_ROOT) + "/global/PrintWorkspaceStyle.qml",
                         module + "/PrintWorkspaceStyle.qml"), "Copy style");
        qmldir += "singleton PrintWorkspaceStyle 1.0 PrintWorkspaceStyle.qml\n";
        // The settings editor is outside the toolbar's layout and remains closed.
        write(module + "/SlicingSettingsContent.qml", R"(
import QtQuick
Item { property bool embedded: false; property int workspaceIndex: 0
 property bool materialsOnly: false; property bool scopedWorkspace: false
 property int focusedFilamentSlot: -1; property string searchText: ""
 signal closeRequested(); function focusSetting(key) {} }
)");
        qmldir += "SlicingSettingsContent 1.0 SlicingSettingsContent.qml\n";
        auto singleton = [&](const QString& name, const QString& body) {
            write(module + '/' + name + ".qml", "pragma Singleton\nimport QtQuick\nQtObject {\n" + body + "\n}");
            qmldir += "singleton " + name + " 1.0 " + name + ".qml\n";
        };
        singleton("PrinterService", R"(
 enum State { JobIdle, Printing, Paused, Pausing, Resuming, Stopping, Completed, JobError,
              TransferIdle, TransferUploading, TransferStarting, TransferUploaded, TransferUnknown,
              TransferFailed, Connecting, ConnectionError, TransferCancelled, Cancelled }
 property int jobState: 0
 property int transferState: 8
 property int connectionState: 0
 property bool connected: true
 property bool printing: jobState >= 1 && jobState <= 5
 property bool jobNoticeIsSubmission: true
 property bool jobNoticeDismissed: false
 property bool canCancelSubmission: transferState === 9
 property bool canRefreshStatus: true
 property int submissionCancellations: 0
 property int statusQueries: 0
 function cancelSubmission() { submissionCancellations++ }
 function refreshPrinterStatus() { statusQueries++ }
 property bool commandOutcomeUnknown: false
 property bool transferBusy: false
 property bool jobControllable: true
 property bool agentAvailable: true
 property bool selectedDeviceOnline: true
 property bool deviceAccessRequired: false
 property bool supportsUpload: true
 property bool supportsStart: true
 property bool supportsVendorOptions: false
 property bool supportsCancel: true
 property bool supportsPauseResume: true
 property string selectedDeviceId: "device-A"
 property string selectedDeviceName: "Printer A"
 property string selectedDeviceIp: "192.0.2.1"
 property string agentError: ""
 property string connectionError: ""
 property string jobError: ""
 property string jobFileName: "sample.gcode"
 property string submissionDisplayName: jobFileName
 property string remainingTime: "10 min"
 property real nozzleTemperature: 200
 property real targetNozzleTemperature: 210
 property real bedTemperature: 50
 property real targetBedTemperature: 60
 property real transferProgress: 0.4
 property real printProgress: 40
 property var supportedPrintFormats: ["gcode"]
)");
        singleton("SliceSettingsBridge", R"(
 property bool hasPendingReslice: false
 property int schemaRevision: 0
 property string configurationError: ""
 property var selectedMachine: ({printerModel: "Flashforge AD5X", nozzleDiameter: "0.4"})
 property var filamentSlots: [{materialType: "PLA", color: "#e04b48"}]
 property var compatibleProcessPresets: []
 property var compatibleFilamentPresets: []
 property string selectedFilamentPresetName: "PLA"
 property string selectedProcessPresetName: "0.20 mm Standard"
 property string selectedMachineModelId: ""
 property string selectedMachineVariantId: ""
 property string selectedProcessPresetId: ""
 signal machineSelectionChanged()
 signal presetSelectionChanged()
 signal settingChanged(string key, var value)
 function machineModels() { return [] }
 function buildPlateOptions() { return [] }
 function getSetting(key) { return "Textured PEI Plate" }
)");
        qmlRegisterSingletonInstance("GPlatform", 1, 0, "SlicingPreviewBridge", SlicingPreviewBridge::instance());
        const auto inputPath = fixture.filePath("sample.gcode");
        write(inputPath, "G90\nG1 X1\nG1 X2\n");
        auto preview = trans::TransDB::create<GPlatform::ToolpathPreviewDB>();
        GPlatform::ToolpathPreviewData data; data.printGCodePath = inputPath.toStdString();
        preview->setPreviewData(std::move(data));
        auto* bridge = SlicingPreviewBridge::instance();
        bridge->addToolpathPreview(17, "sample", preview);
        singleton("FilePicker", R"(
 property int nextId: 1
 property var lastRequest: ({})
 signal accepted(int requestId, var urls)
 signal rejected(int requestId)
 function saveFile(options) { lastRequest = options; return nextId++ }
)");
        singleton("TaskStateNotifier", R"(
 property bool isBusy: false
 property real currentProgress: 0.35
 property int taskCount: 1
 property string currentDescription: "Slicing model"
)");
        singleton("NotificationManager", R"(
 property int warnings: 0
 function showWarning(title, message) { warnings++ }
)");
        write(module + "/qmldir", qmldir);
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(PRINTER_TEST_IMPORTS));
        engine.addImportPath(fixture.path());
        QStringList warnings;
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [&](const QList<QQmlError>& errors) {
            for (const auto& error : errors) warnings.append(error.toString());
        });
        QQmlComponent component(&engine);
        const auto central = source("workspaces/slicing/centralPart.qml");
        const auto functions = central.mid(central.indexOf("    function toLocalFilePath("),
            central.indexOf("    function buildManualSupportSettingsParams(") - central.indexOf("    function toLocalFilePath("));
        const auto acceptedCallback = block(central, "    Connections {\n        target: FilePicker");
        const auto exportInvalidation = block(central, "    Connections {\n        target: SlicingPreviewBridge\n");
        const auto exportHandler = block(source("pages/3DPrintPage.qml"), "        onExportRequested: function(formatId)");
        const auto page = source("pages/3DPrintPage.qml");
        const auto cancelStart = page.indexOf("        onCancelSubmissionRequested:");
        const auto cancelEnd = page.indexOf("        onStopPrintRequested:", cancelStart);
        check(cancelStart >= 0 && cancelEnd > cancelStart, "Missing production cancellation wiring");
        const auto cancellationHandlers = page.mid(cancelStart, cancelEnd - cancelStart);
        const auto printDialog = block(page, "    ContentDialog {\n        id: sendConfirmation");
        const auto printInvalidation = block(page, "    Connections {\n        target: SlicingPreviewBridge\n");
        QString printFunctions;
        for (const auto* marker : {"function availablePrintFormat(", "function outputPath(",
                                  "function openPrintConfirmation(", "function confirmPrintSend("})
            printFunctions += block(page, marker) + '\n';
        component.setData(QString::fromUtf8(R"(
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import SmoothUI
import SmoothUI.Controls
import GPlatform
ApplicationWindow {
 id: root
 width: 1600; height: 160; visible: true
 Item {
  id: centralFragment
  anchors.fill: parent
  property int exportFileRequestId: 0
  property string exportFormatId: ""
  property string exportSourcePath: ""
  __FUNCTIONS__
  __ACCEPTED__
  __EXPORT_INVALIDATION__
 }
 property bool pendingPrintAfterConnect: false
 property var printerControlPopup: null
 property int printerControlOpens: 0
 function openPrinterControl() { printerControlOpens++ }
 __PRINT_FUNCTIONS__
 __PRINT_DIALOG__
 __PRINT_INVALIDATION__
 QtObject { id: previewPage; property var workspaceContent: centralFragment }
 function ensureWorkspacePage(name) { return previewPage }
 GlobalPrintCommandBar {
  id: bar; objectName: "bar"
  anchors.centerIn: parent
  __EXPORT_HANDLER__
  __CANCEL_HANDLERS__
  popupHost: root.contentItem
  width: Math.min(parent.width - PrintWorkspaceStyle.space16 * 2, implicitWidth)
 }
}
)").replace("__FUNCTIONS__", functions).replace("__ACCEPTED__", acceptedCallback)
            .replace("__EXPORT_INVALIDATION__", exportInvalidation).replace("__PRINT_FUNCTIONS__", printFunctions)
            .replace("__PRINT_DIALOG__", printDialog).replace("__PRINT_INVALIDATION__", printInvalidation)
            .replace("__EXPORT_HANDLER__", exportHandler).replace("__CANCEL_HANDLERS__", cancellationHandlers).toUtf8(), QUrl::fromLocalFile(fixture.path() + "/Check.qml"));
        std::unique_ptr<QObject> root(component.create());
        check(root != nullptr, component.errorString());
        auto* bar = root->findChild<QQuickItem*>("bar");
        check(bar != nullptr, "Missing bar");
        check(eval(root.get(), "Theme.controlHorizontalPadding === 12 && Theme.controlHeight === 36").toBool(),
              "Unexpected shared theme dimensions");
        eval(root.get(), "PrinterService.transferState = PrinterService.TransferUploading");
        QTest::qWait(100);
        auto* cancelUpload = root->findChild<QObject*>("printerCancelSubmissionButton");
        check(cancelUpload && cancelUpload->property("visible").toBool(), "Uploading lacks the real Cancel button");
        check(QMetaObject::invokeMethod(cancelUpload, "clicked"), "Cannot click real upload Cancel");
        check(eval(root.get(), "PrinterService.submissionCancellations === 1").toBool(), "Bar/Page wiring did not cancel the submission");
        eval(root.get(), "PrinterService.canCancelSubmission = false");
        check(!cancelUpload->property("visible").toBool(), "Unsupported upload cancellation remained visible");
        check(QMetaObject::invokeMethod(bar, "checkStatusRequested"), "Missing real status-refresh signal");
        check(eval(root.get(), "PrinterService.statusQueries === 1").toBool(), "Bar/Page wiring did not refresh status");
        eval(root.get(), "PrinterService.transferState = PrinterService.TransferIdle");
        // Terminal caption and title use the same physical/submission context.
        eval(root.get(), "PrinterService.transferState = PrinterService.TransferUploaded;"
             "PrinterService.jobFileName = 'Physical B.gcode'; PrinterService.submissionDisplayName = 'Upload A.gcode';"
             "PrinterService.jobNoticeIsSubmission = false; PrinterService.jobState = PrinterService.Cancelled");
        QTest::qWait(100);
        auto* terminalTitle = root->findChild<QObject*>("printerJobTerminalTitle");
        check(terminalTitle && terminalTitle->property("text").toString() == "Print cancelled"
                  && bar->property("currentJobName").toString() == "Physical B.gcode",
              "Physical B cancellation inherited upload A's title or caption");
        eval(root.get(), "PrinterService.jobState = PrinterService.JobIdle; PrinterService.jobFileName = ''");
        check(!bar->property("terminalJobVisible").toBool(), "Stale uploaded A reopened a terminal card after B became idle");
        eval(root.get(), "PrinterService.jobState = PrinterService.Cancelled; PrinterService.transferState = PrinterService.TransferFailed;"
             "PrinterService.jobNoticeIsSubmission = true");
        QTest::qWait(100);
        terminalTitle = root->findChild<QObject*>("printerJobTerminalTitle");
        check(terminalTitle && terminalTitle->property("text").toString() == "Transfer failed"
                  && bar->property("currentJobName").toString() == "Upload A.gcode",
              "Old physical cancellation replaced a new submission failure");
        eval(root.get(), "PrinterService.transferState = PrinterService.TransferIdle;"
             "PrinterService.jobState = PrinterService.JobIdle; PrinterService.jobFileName = 'sample.gcode';"
             "PrinterService.submissionDisplayName = 'sample.gcode'");
        eval(root.get(), "PrinterService.canCancelSubmission = Qt.binding(function() { return PrinterService.transferState === PrinterService.TransferUploading; })");
        int cases = 0;
        const auto exerciseLayout = [&](int width, int state, bool disconnected, bool chinese) {
            root->setProperty("width", width);
            eval(root.get(), "bar.workspaceName = 'normal'; bar.objectCount = 0; bar.activePlatePrintableCount = 0;"
                 "PrinterService.jobState = PrinterService.JobIdle;"
                 "PrinterService.transferState = PrinterService.TransferIdle;"
                 "TaskStateNotifier.isBusy = false;");
            if (state == 1) eval(root.get(), "bar.objectCount = 3; bar.activePlatePrintableCount = 3");
            if (state == 2) eval(root.get(), "bar.workspaceName = 'slicing'");
            if (state == 3) eval(root.get(), "PrinterService.jobState = PrinterService.Printing");
            if (state == 4) eval(root.get(), "PrinterService.jobState = PrinterService.Pausing");
            if (state == 5) eval(root.get(), "PrinterService.transferState = PrinterService.TransferUploading");
            if (state == 6) eval(root.get(), "PrinterService.jobState = PrinterService.JobError");
            if (state == 7) eval(root.get(), "TaskStateNotifier.isBusy = true");
            eval(root.get(), disconnected
                 ? "PrinterService.connected = false; PrinterService.connectionState = PrinterService.ConnectionError"
                 : "PrinterService.connected = true; PrinterService.connectionState = 0");
            // SmoothUI animates control geometry when a branch changes.
            QTest::qWait(160);
            if (state == 5) {
                auto* currentCancel = root->findChild<QObject*>("printerCancelSubmissionButton");
                check(currentCancel && currentCancel->property("visible").toBool(), "Uploading layout omitted the new Cancel action");
            }
            int actions = 0;
            verifyItems(bar, bar, actions);
            if (state <= 2) {
                check(actions == (state == 2 ? 3 : 1), "Unexpected visible command-bar actions");
                const auto* parameters = root->findChild<QQuickItem*>("print.configuration.open");
                check(parameters == nullptr, "The redundant global-process command must not be created");
            }
            auto* normalPrimary = root->findChild<QQuickItem*>("printNormalPrimaryButton");
            auto* sendPrimary = root->findChild<QQuickItem*>("printerSendButton");
            if (state <= 2) {
                auto* primary = state == 2 ? sendPrimary : normalPrimary;
                check(primary && primary->isVisible(), "Missing primary workflow action");
                const auto expected = chinese
                    ? (state == 0 ? QStringLiteral("添加模型")
                       : state == 1 ? QStringLiteral("切片当前盘")
                       : disconnected ? QStringLiteral("连接后发送") : QStringLiteral("发送到打印机"))
                    : (state == 0 ? QStringLiteral("Add Model")
                       : state == 1 ? QStringLiteral("Slice Current Plate")
                       : disconnected ? QStringLiteral("Connect to Send") : QStringLiteral("Send to Printer"));
                check(primary->property("text").toString() == expected,
                      "Primary workflow text hidden or changed at width " + QString::number(width));
                check(std::abs(primary->height() - 40) <= 1
                          && primary->property("font").value<QFont>().pixelSize() == 14,
                      "Primary workflow action does not use 40 px / body typography");
            } else {
                check((!normalPrimary || !normalPrimary->isVisible())
                          && (!sendPrimary || !sendPrimary->isVisible()),
                      "Stale primary action overlays the active workflow state");
            }
            check(std::abs(bar->width() - std::min(width - 32.0, bar->implicitWidth())) <= 1,
                  "Bar does not wrap content");
            ++cases;
            if (width == 1600 && disconnected && (state == 0 || state == 2)) {
                const auto path = qEnvironmentVariable("COMMAND_BAR_SCREENSHOTS");
                if (!path.isEmpty()) {
                    QDir().mkpath(path);
                    qobject_cast<QQuickWindow*>(root.get())->grabWindow().save(
                        path + (state == 0 ? "/empty.png" : "/disconnected.png"));
                }
            }
        };
        for (int width : {2000, 1600, 1440, 1280, 1279, 1200, 1024, 800, 640}) {
            for (int state = 0; state < 8; ++state)
                for (bool disconnected : {false, true}) exerciseLayout(width, state, disconnected, false);
        }
        ChineseCommandBarTranslator chinese;
        check(app.installTranslator(&chinese), "Install Chinese workflow labels");
        engine.retranslate();
        eval(root.get(), "PrinterService.selectedDeviceName = '工艺验证打印机设备名称包含很长的中文说明';"
             "PrinterService.jobFileName = '工艺验证模型文件名称包含很长的中文说明.gcode';"
             "SliceSettingsBridge.selectedMachine = ({printerModel: '连续纤维复合材料工艺验证打印机', nozzleDiameter: '0.4'});"
             "SliceSettingsBridge.selectedProcessPresetName = '连续纤维直线填充工艺验证参数预设';"
             "TaskStateNotifier.currentDescription = '正在切片包含连续纤维轮廓与直线填充的工艺验证模型';"
             "bar.selectedFileName = '连续纤维工艺验证模型文件名称包含很长的中文说明.stl'; bar.hasSelection = true;");
        for (int width : {1200, 800, 640}) {
            for (int state = 0; state < 8; ++state)
                for (bool disconnected : {false, true}) exerciseLayout(width, state, disconnected, true);
        }
        for (const auto* count : {"12/32", "1200/3200"}) for (const int width : {1600,800,640}) {
            eval(root.get(), QStringLiteral("TaskStateNotifier.currentDescription = '正在规划纤维轮廓\\n本模型 %1 层 · 37%'").arg(count));
            exerciseLayout(width,7,false,true);
            auto* progressLabel=root->findChild<QQuickItem*>("printTaskProgressDescription");
            auto* progressDetails=root->findChild<QQuickItem*>("printTaskProgressDetails");
            check(progressLabel && progressLabel->isVisible(),"Missing task progress description");
            check(progressDetails && progressDetails->isVisible(),"Missing task progress layer counts");
            check(!progressLabel->property("truncated").toBool() && !progressDetails->property("truncated").toBool(),
                  QStringLiteral("Actual infill count/substage text was truncated: window=%1 label=%2x%3 lines=%4 text=%5")
                      .arg(width).arg(progressLabel->width()).arg(progressLabel->height())
                      .arg(progressDetails->property("lineCount").toInt()).arg(progressDetails->property("text").toString()));
            const auto position=progressDetails->mapToItem(bar,QPointF());
            check(progressLabel->mapToItem(bar,QPointF()).y()>=0 && position.y()+progressDetails->height()<=bar->height(),
                  "Two-line task progress extends beyond the command bar");
        }
        app.removeTranslator(&chinese);
        engine.retranslate();
        eval(root.get(), "bar.workspaceName = 'normal'; bar.hasMultiplePrintBeds = true;"
             "bar.objectCount = 1; bar.activePlatePrintableCount = 0; bar.activePlateName = 'Plate 2';"
             "TaskStateNotifier.isBusy = false; PrinterService.jobState = PrinterService.JobIdle;");
        auto* plateSlice = root->findChild<QQuickItem*>("printNormalPrimaryButton");
        check(plateSlice && plateSlice->property("text").toString() == "Slice Current Plate" &&
                  !plateSlice->property("enabled").toBool(), "An empty current plate offered slicing another plate");
        eval(root.get(), "bar.activePlatePrintableCount = 1");
        check(plateSlice->property("enabled").toBool(), "A populated current plate did not offer slicing");
        // A03/A04: real preview command-bar branch, production export route and save callback.
        const auto bed = trans::TransDB::create<PrintBedDB>();
        const auto sourceModel = trans::TransDB::create<ModelInstanceDB>();
        sourceModel->setParentPrintBedDBId(bed->getDBInstanceID());
        for (bool dbFailure : {false, true}) {
            const auto newInput = fixture.filePath(dbFailure ? "db-failure.gcode" : "no-preview.gcode");
            write(newInput, dbFailure ? "G90\nG1 X30 E2 F600\n" : "G90\nG1 X40 E3 F900\n");
            auto output = std::make_shared<GPlatform::SliceOutputRecord>();
            output->setArtifacts(newInput, false, {}, false);
            output->sourceScope = GPlatform::ToolpathPreviewSourceScope::Plate;
            output->printBedId = bed->getDBInstanceID();
            output->sourceModelIds = {sourceModel->getDBInstanceID()};
            output->name = "sample";
            GPlatform::PreparedToolpathPreview incompatible;
            incompatible.error = "Incompatible preview schema";
            incompatible.geometryAvailable = dbFailure;
            const auto published = GPlatform::publishToolpathResult(output, incompatible, bridge->beginOutputTask(), [=](auto stage) {
                if (dbFailure && stage == GPlatform::PreviewPublicationStage::Create) throw std::runtime_error("Injected DB creation failure");
            });
            check(published.accepted && !bridge->geometryAvailable(), "Install output-only result");
            eval(root.get(), "bar.workspaceName = 'slicing'; TaskStateNotifier.isBusy = false; PrinterService.jobState = PrinterService.JobIdle; PrinterService.transferState = PrinterService.TransferIdle;");
            QTest::qWait(100);
            auto* exportButton = root->findChild<QQuickItem*>("printOutputExportButton");
            check(exportButton && exportButton->isVisible() && exportButton->property("enabled").toBool(), "Output-only export button unreachable");
            check(QMetaObject::invokeMethod(exportButton, "clicked"), "Open export menu");
            QTest::qWait(50);
            auto* exportItem = root->findChild<QObject*>("printOutputExportGCode");
            check(exportItem && exportItem->property("enabled").toBool(), "Output-only G-code menu disabled");
            check(QMetaObject::invokeMethod(exportItem, "triggered"), "Trigger production export handler");
            check(eval(root.get(), "centralFragment.exportFileRequestId > 0 && FilePicker.lastRequest.title.length > 0").toBool(), "Production save request not reached");
            const auto destination = fixture.filePath(dbFailure ? "db-failure-export.gcode" : "output-only-export.gcode");
            const auto urls = QString::fromUtf8(QJsonDocument(QJsonArray{QUrl::fromLocalFile(destination).toString()}).toJson(QJsonDocument::Compact));
            eval(root.get(), "FilePicker.accepted(centralFragment.exportFileRequestId, " + urls + ")");
            QFile saved(destination), original(newInput);
            check(saved.open(QIODevice::ReadOnly) && original.open(QIODevice::ReadOnly) && saved.readAll() == original.readAll(), "Output-only saved incorrect bytes");
        }
        const auto previous = bridge->currentOutput();
        const auto fiberInput = fixture.filePath("fiber-calibration.gcode");
        write(fiberInput, "G90\nG1 X50 E2 F600\n");
        for (const bool preparedGeometry : {false, true}) {
            auto output = std::make_shared<GPlatform::SliceOutputRecord>();
            output->setArtifacts(fiberInput, false, {}, false);
            output->sourceScope = GPlatform::ToolpathPreviewSourceScope::Calibration;
            output->printBedId = bed->getDBInstanceID();
            output->requiresPreview = true;
            GPlatform::PreparedToolpathPreview prepared;
            prepared.geometryAvailable = preparedGeometry;
            const auto rejected = GPlatform::publishToolpathResult(output, std::move(prepared),
                bridge->beginOutputTask(), [](auto stage) {
                    if (stage == GPlatform::PreviewPublicationStage::Create)
                        throw std::runtime_error("Injected fiber preview creation failure");
                });
            check(!rejected.accepted && !rejected.error.isEmpty() && bridge->currentOutput() == previous,
                  "Fiber calibration must preserve the previous result if its preview cannot be published");
        }
        auto* exportButton = root->findChild<QQuickItem*>("printOutputExportButton");
        eval(root.get(), "SliceSettingsBridge.hasPendingReslice = true");
        QTest::qWait(30);
        check(!exportButton->property("enabled").toBool(), "Dirty output bypassed command-bar guard");
        eval(root.get(), "SliceSettingsBridge.hasPendingReslice = false");
        checkPlateOutputReplay(fixture, root.get(), bridge);
        check(warnings.isEmpty(), warnings.join('\n'));
        std::cout << "Command bar layout: " << cases << " cases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
