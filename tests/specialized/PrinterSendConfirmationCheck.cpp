// Runtime contract for the production send-dialog and transfer-status QML fragments.
// Services are in-memory QML doubles. No PrinterService or device agent is loaded.
#include <QFile>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQuickStyle>
#include <QQuickItem>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QStringList>
#include <QTest>
#include <QtQml/QQmlExtensionPlugin>
#include <iostream>
#include <memory>
#include <stdexcept>

Q_IMPORT_QML_PLUGIN(SmoothUIPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_ControlsPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_implPlugin)

namespace {
void check(bool ok, const QString& message) {
    if (!ok) throw std::runtime_error(message.toStdString());
}
QString read(const QString& path) {
    QFile file(QStringLiteral(PRINTER_QML_ROOT) + '/' + path);
    check(file.open(QIODevice::ReadOnly | QIODevice::Text), "Cannot read " + path);
    return QString::fromUtf8(file.readAll());
}
QString between(const QString& source, const QString& start, const QString& end) {
    const auto first = source.indexOf(start);
    const auto last = source.indexOf(end, first + start.size());
    check(first >= 0 && last > first, "Production QML fragment markers changed: " + start);
    return source.mid(first, last - first);
}
// Extract one complete production QML object without maintaining a test copy.
QString qmlBlock(const QString& source, const QString& anchor, const QString& type) {
    const auto marker = source.indexOf(anchor);
    const auto start = source.lastIndexOf(type + " {", marker);
    check(marker >= 0 && start >= 0, "Missing production " + type + ": " + anchor);
    int depth = 0;
    QChar quote;
    for (int i = start; i < source.size(); ++i) {
        const auto c = source[i];
        if (!quote.isNull()) {
            if (c == '\\') { ++i; continue; }
            if (c == quote) quote = QChar();
        } else if (c == '\"' || c == '\'') {
            quote = c;
        } else if (c == '{') {
            ++depth;
        } else if (c == '}' && --depth == 0) {
            return source.mid(start, i - start + 1);
        }
    }
    throw std::runtime_error("Unclosed production QML object");
}
QString objectBlock(const QString& source, const QString& objectName) {
    return qmlBlock(source, "objectName: \"" + objectName + "\"", "Button");
}
QObject* named(QObject* root, const QString& name) {
    auto* object = root->findChild<QObject*>(name);
    check(object != nullptr, "Missing object: " + name);
    return object;
}
void click(QObject* root, const QString& name) {
    auto* button = named(root, name);
    check(button->property("enabled").toBool(), "Cannot click disabled button: " + name);
    check(QMetaObject::invokeMethod(button, "clicked"), "Missing clicked signal: " + name);
}
QVariant evaluate(QObject* root, const QString& code) {
    QQmlExpression expression(qmlContext(root), root, code);
    const auto result = expression.evaluate();
    check(!expression.hasError(), expression.error().toString());
    return result;
}
void expect(QObject* root, const QString& code) {
    check(evaluate(root, code).toBool(), "Failed QML assertion: " + code);
}
void open(QObject* root, const QString& format = "gcode") {
    evaluate(root, "printer.supportedPrintFormats = ['" + format + "']; root.openPrintConfirmation()");
    QTest::qWait(200);
    expect(root, "sendConfirmation.visible && sendConfirmation.intentValid");
}
void close(QObject* root) {
    evaluate(root, "sendConfirmation.close()");
    QTest::qWait(200);
}
}

int main(int argc, char** argv) {
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle("SmoothUI");
    QGuiApplication app(argc, argv);
    try {
        const auto page = read("pages/3DPrintPage.qml");
        auto dialog = between(page, "    // Capture an immutable send intent.",
                              "    ContentDialog {\n        id: renamePlateDialog");
        dialog += qmlBlock(page, "id: sendConfirmation", "ConfirmationDialog") + '\n';
        dialog += between(page, "    Connections {\n        target: SlicingPreviewBridge",
                          "    // Historical custom DockTab implementation");
        const auto bar = read("components/GlobalPrintCommandBar.qml");
        auto barState = between(bar, "    readonly property int jobState:",
                                "    readonly property real availableWidth:");
        barState += between(bar, "    readonly property bool submissionNameMode:",
                            "    signal machinePopupOpening()");
        const auto popup = read("dialogs/PrinterControlPopup.qml");
        auto connectionUi = between(popup, "    ContentDialog {\n        id: moonrakerConnection",
                                    "    Timer {\n        id: selectionGuard");
        for (const auto& name : {"printerConfigureMoonrakerButton", "printerUseFlashforgeButton",
                                "printerControlFlashforgeAccountButton"})
            connectionUi += objectBlock(popup, QString::fromLatin1(name)) + '\n';
        const auto details = read("dialogs/PrinterDeviceDetails.qml");
        const auto activeJob = between(details, "    property bool activeJob:",
                                       "    readonly property string connectionDescription:");
        auto physicalJobPanel = qmlBlock(details, "implicitHeight: job.implicitHeight + 16", "Rectangle");
        physicalJobPanel.insert(QStringLiteral("Rectangle {").size(),
                                "\n id: physicalJobPanel; width: 280");
        auto jobNotice = qmlBlock(details,
            "visible: !PrinterService.jobNoticeDismissed && PrinterService.jobError.length > 0", "Label");
        jobNotice.insert(QStringLiteral("Label {").size(), "\n objectName: \"printerControlJobNotice\"");
        const auto transferActions = objectBlock(details, "printerDeviceCancelSubmissionButton")
                                   + objectBlock(details, "printerTransferAcknowledgeButton");

        QString fragments = dialog + activeJob + "\nQtObject { id: commandBar; property string workspaceName: 'slicing'\n"
                            + barState + "\n}\n" + connectionUi + physicalJobPanel + jobNotice + transferActions;
        const QStringList enums = {"JobIdle", "Printing", "Paused", "Stopping", "Completed",
            "JobError", "Pausing", "Resuming", "TransferIdle", "TransferUploading", "TransferUploaded",
            "TransferStarting", "TransferUnknown", "TransferFailed", "TransferCancelled", "Cancelled"};
        for (int i = 0; i < enums.size(); ++i)
            fragments.replace("PrinterService." + enums[i], QString::number(i));
        fragments.replace("PrinterService.Connected", "1");
        fragments.replace("PrinterService.ConnectionError", "2");
        fragments.replace("PrinterService", "printer");
        fragments.replace("SlicingPreviewBridge", "preview");
        fragments.replace("SliceSettingsBridge", "settings");
        fragments.replace("TaskStateNotifier", "tasks");

        const QString mocks = QStringLiteral(R"QML(
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import SmoothUI
import SmoothUI.Controls
import SmoothUI.impl
import GeoPlatform 1.0
ApplicationWindow {
 id: root
 SmoothUI.theme: Theme.of(root)
 width: 800; height: 600; visible: true
 property bool journalScreenshotFrame: false
 property string stateLabel: "Printing"
 QtObject {
  id: globalPrintBar
  property bool deviceMode: false
  property string activePlateName: "Plate 1"
  property bool sendReady: printer.connected && printer.statusFresh && printer.supportsUpload
    && !printer.printing && !printer.transferBusy && !preview.isLoading && !tasks.isBusy
    && (preview.nativePlateOutput || !settings.hasPendingReslice) && preview.printOutputReady
  function selectMode(device) { deviceMode = device }
 }
 QtObject { id: printerControlPopup; function close() {} }
 QtObject { id: stopDialog; function open() {} }
 QtObject { id: verifyDialog; function open() {} }
 Item { id: control; signal flashforgeAccountRequested(); SmoothUI.theme: Theme.of(control) }
 QtObject {
  id: printer
  property bool canReceiveJob: connected && statusFresh && supportsUpload && !printing && !transferBusy
  property bool agentAvailable: true
  property bool selectedDeviceOnline: true
  property string selectedDeviceIp: "192.168.1.128"
  property string selectedDeviceModel: "AD5X"
  property bool deviceAccessRequired: false
  property string agentError: ""
  property bool canReconnect: true
  property bool canDisconnect: true
  property bool jobNoticeIsSubmission: true
  property bool jobNoticeDismissed: false
  property bool canCancelSubmission: transferState === 9
  property bool canRefreshStatus: true
  property int statusQueries: 0
  property int submissionCancellations: 0
  property bool commandOutcomeUnknown: false
  property bool deviceControlResultUnknown: false
  property bool statusFresh: true
  property bool jobControllable: true
  property bool supportsCancel: true
  property bool supportsPauseResume: true
  property bool supportsUpload: true
  property bool supportsStart: true
  property bool supportsVendorOptions: true
  property bool supportsAccount: false
  property bool signedIn: false
  property bool canConfigureBackend: true
  property string backendName: "Moonraker"
  property string connectionError: "Mock validation error"
  property bool acceptConnection: true
  property int connectionAttempts: 0
  property int backendSwitches: 0
  property var lastConnection: []
  function connectMoonraker(address, key) {
   if (!canConfigureBackend) return false
   connectionAttempts++
   lastConnection = [address, key]
   return acceptConnection
  }
  function useFlashforge() {
   if (!canConfigureBackend) return false
   backendSwitches++
   backendName = "Flashforge"
   return true
  }
  property bool connected: true
  property int connectionState: 1
  signal connectionChanged()
  property bool printing: false
  property bool transferBusy: transferState === 9 || transferState === 11 || transferState === 12
  property int transferState: 8
  property int jobState: 0
  property real transferProgress: 0.4
  property real printProgress: 17
  property string selectedDeviceId: "device-A"
  property string selectedDeviceName: "Mock printer"
  property var supportedPrintFormats: ["gcode"]
  property string jobError: ""
  property string jobFileName: "job.gcode"
  property string submissionDisplayName: "upload.gcode"
  property string remainingTime: "Unknown"
  property int dismissals: 0
  function dismissJobStatus() { dismissals++; jobNoticeDismissed = true }
  function refreshPrinterStatus() { statusQueries++ }
  function cancelSubmission() { submissionCancellations++ }
 }
 QtObject {
  id: preview
  property bool printOutputReady: true
  property string currentPrintBedId: "plate-1"
  property bool nativePlateOutput: false
  property bool isLoading: false
  property bool geometryAvailable: true
  property bool resliceAvailable: true
  property bool printPackageExportAvailable: true
  property bool previewInspectModifierPressed: false
  property bool previewCursorSnapEnabled: false
  property string printOutputPath: "/mock/job.gcode"
  property string printPackagePath: "/mock/job.gcode.3mf"
  property var submissions: []
  signal currentToolpathPreviewChanged()
  signal publicationEpochChanged()
  function canExportPrintOutput(format) { return printOutputReady && (format === "gcode" || format === "gcode-3mf") }
  function defaultPrintOutputFileName(format) { return format === "gcode" ? "job.gcode" : "job.gcode.3mf" }
  function submitConfirmedPrint(format, path, deviceId, name, printNow, leveling) {
   if (deviceId !== printer.selectedDeviceId || !canExportPrintOutput(format)
       || path !== (format === "gcode" ? printOutputPath : printPackagePath)) return false
   submissions = submissions.concat([{format: format, path: path, deviceId: deviceId,
                                      name: name, printNow: printNow, leveling: leveling}])
   return true
  }
 }
 QtObject {
  id: settings
  property bool hasPendingReslice: false
  property int schemaRevision: 1
  property string configurationError: ""
  signal settingsChanged()
  signal schemaChanged()
  signal presetSelectionChanged()
  signal machineSelectionChanged()
 }
 QtObject {
  id: tasks
  property bool isBusy: false
  property real currentProgress: 0
  property string currentTask: "slice"
  property string currentDescription: "Generating G-code"
  property bool reduceMotion: true
  property bool backgroundReplay: false
 }
)QML");
        qmlRegisterSingletonType(
            QUrl::fromLocalFile(QStringLiteral(PRINTER_QML_ROOT) + "/global/PrintWorkspaceStyle.qml"),
            "GeoPlatform", 1, 0, "PrintWorkspaceStyle");
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(PRINTER_TEST_IMPORTS));
        QQmlComponent settingsHelper(&engine);
        settingsHelper.setData("import QtQuick; QtObject { function getPrintToolbarCompact() { return true } }", QUrl());
        auto* preferences = settingsHelper.create();
        check(preferences, settingsHelper.errorString());
        preferences->setParent(&engine);
        engine.rootContext()->setContextProperty("SettingsHelper", preferences);
        QStringList qmlWarnings;
        QObject::connect(&engine, &QQmlEngine::warnings, &engine,
                         [&qmlWarnings](const QList<QQmlError>& warnings) {
            for (const auto& warning : warnings) qmlWarnings.append(warning.toString());
        });
        QQmlComponent component(&engine);
        component.setData((mocks + fragments + "\n}").toUtf8(),
                          QUrl::fromLocalFile(QStringLiteral(PRINTER_QML_ROOT) + "/PrinterSendTest.qml"));
        std::unique_ptr<QObject> root(component.create());
        check(root != nullptr, component.errorString());
        auto* r = root.get();
        // Complete popup transitions synchronously before asserting their final state.
        evaluate(r, "sendConfirmation.enter = null; sendConfirmation.exit = null;"
                    "moonrakerConnection.enter = null; moonrakerConnection.exit = null");
        QTest::qWait(100);

        evaluate(r, "printer.connected = false; root.openPrintConfirmation(); printer.connected = true; printer.connectionChanged()");
        QTest::qWait(250);
        expect(r, "!sendConfirmation.visible && preview.submissions.length === 0 && !globalPrintBar.deviceMode");
        // Keep custom actions inside the shared, padded dialog footer.
        auto expectFooter = [r](const QString& dialogId, int count) {
            expect(r, dialogId + ".footer.count === " + QString::number(count)
                      + " && " + dialogId + ".footer.leftPadding >= 12"
                      + " && " + dialogId + ".footer.bottomPadding >= 12");
            expect(r, "(function() { const f = " + dialogId + ".footer;"
                      " for (let i = 0; i < f.count; ++i) {"
                      " const b = f.itemAt(i); const p = b.mapToItem(f, 0, 0);"
                      " if (p.x < f.leftPadding - 1 || p.y < f.topPadding - 1"
                      " || p.x + b.width > f.width - f.rightPadding + 1"
                      " || p.y + b.height > f.height - f.bottomPadding + 1) return false;"
                      " } return true; })()");
        };
        open(r);
        expectFooter("sendConfirmation", 3);
        expect(r, "preview.submissions.length === 0 && !levelingOption.checked");
        check(named(r, "printerSendCancel")->property("activeFocus").toBool(),
              "Cancel must have initial focus");
        click(r, "printerSendUploadOnly");
        expect(r, "globalPrintBar.deviceMode && preview.submissions.length === 1 && preview.submissions[0].format === 'gcode'"
                  " && preview.submissions[0].path === '/mock/job.gcode'"
                  " && preview.submissions[0].deviceId === 'device-A'"
                  " && preview.submissions[0].name === 'job.gcode'"
                  " && !preview.submissions[0].printNow && !preview.submissions[0].leveling");
        evaluate(r, "root.confirmPrintSend(true)");
        expect(r, "preview.submissions.length === 1");
        close(r);

        open(r, "gcode-3mf");
        expect(r, "!levelingOption.checked && levelingOption.visible");
        evaluate(r, "levelingOption.checked = true; root.confirmPrintSend(true)");
        expect(r, "preview.submissions.length === 2 && preview.submissions[1].path === '/mock/job.gcode.3mf'"
                  " && preview.submissions[1].format === 'gcode-3mf'"
                  " && preview.submissions[1].printNow && preview.submissions[1].leveling");
        close(r);

        open(r, "gcode");
        evaluate(r, "levelingOption.checked = true; root.confirmPrintSend(true)");
        expect(r, "preview.submissions.length === 3 && !preview.submissions[2].leveling");
        close(r);

        const QStringList invalidators = {
            "preview.currentPrintBedId = 'plate-2'; preview.currentPrintBedId = 'plate-1'",
            "printer.statusFresh = false; printer.statusFresh = true",
            "preview.printOutputPathChanged()", // Same value, new generation.
            "preview.currentToolpathPreviewChanged()", "preview.publicationEpochChanged()",
            "settings.settingsChanged()", "settings.schemaChanged()",
            "settings.presetSelectionChanged()", "settings.machineSelectionChanged()",
            "settings.schemaRevision++",
            "settings.hasPendingReslice = true; settings.hasPendingReslice = false",
            "printer.selectedDeviceId = 'device-B'; printer.selectedDeviceId = 'device-A'",
            "printer.connected = false; printer.connected = true",
            "preview.isLoading = true; preview.isLoading = false",
            "tasks.isBusy = true; tasks.isBusy = false",
            "printer.transferState = 12; printer.transferState = 8",
            "settings.configurationError = 'invalid'; settings.configurationError = ''",
            "printer.supportsUpload = false; printer.supportsUpload = true"
        };
        for (const auto& invalidator : invalidators) {
            open(r);
            evaluate(r, invalidator);
            expect(r, "sendConfirmation.invalidated && !sendConfirmation.intentValid");
            check(!named(r, "printerSendUploadOnly")->property("enabled").toBool(),
                  "Invalidated intent left Upload Only enabled");
            evaluate(r, "root.confirmPrintSend(true)");
            expect(r, "preview.submissions.length === 3");
            close(r);
        }
        evaluate(r, "printer.supportedPrintFormats = ['unsupported']; root.openPrintConfirmation()");
        expect(r, "!sendConfirmation.visible && preview.submissions.length === 3");

        // A current native plate result owns its export readiness, unlike a
        // legacy output blocked by the global pending-reslice flag.
        evaluate(r, "printer.supportedPrintFormats = ['gcode']; settings.hasPendingReslice = true;"
                    " root.openPrintConfirmation()");
        expect(r, "!sendConfirmation.visible && preview.submissions.length === 3");
        evaluate(r, "preview.nativePlateOutput = true");
        open(r);
        expect(r, "preview.submissions.length === 3");
        check(named(r, "printerSendUploadOnly")->property("enabled").toBool(),
              "Current native plate output must allow Upload Only");
        close(r);
        evaluate(r, "preview.nativePlateOutput = false; settings.hasPendingReslice = false");

        // Upload and start are separate capabilities, including changes while a dialog is open.
        evaluate(r, "preview.submissions = []; printer.supportsStart = false");
        open(r);
        check(!named(r, "printerSendUploadAndPrint")->property("enabled").toBool(), "Start capability ignored");
        evaluate(r, "root.confirmPrintSend(true)");
        expect(r, "preview.submissions.length === 0");
        check(named(r, "printerSendUploadOnly")->property("enabled").toBool(),
              "A missing start capability must not disable Upload Only");
        click(r, "printerSendUploadOnly");
        expect(r, "preview.submissions.length === 1 && !preview.submissions[0].printNow");
        close(r);
        evaluate(r, "printer.supportsStart = true");
        open(r, "gcode-3mf");
        evaluate(r, "levelingOption.checked = true; printer.supportsVendorOptions = false");
        expect(r, "!levelingOption.visible");
        click(r, "printerSendUploadAndPrint");
        expect(r, "preview.submissions.length === 2 && !preview.submissions[1].leveling");
        close(r);
        evaluate(r, "printer.supportsVendorOptions = true");

        // Connection UI is production QML. The injected service never opens a socket.
        check(!named(r, "printerControlFlashforgeAccountButton")->property("visible").toBool(),
              "Moonraker must not show Flashforge account action");
        click(r, "printerConfigureMoonrakerButton");
        QTest::qWait(200);
        expect(r, "moonrakerConnection.visible && moonrakerConfigError.text === ''");
        expectFooter("moonrakerConnection", 2);
        evaluate(r, "root.width = 400");
        QTest::qWait(100);
        expect(r, "moonrakerConnection.width <= root.width - 24 && moonrakerAddress.activeFocus");
        expectFooter("moonrakerConnection", 2);
        evaluate(r, "root.width = 800");
        QTest::qWait(100);
        check(!named(r, "moonrakerConnectButton")->property("enabled").toBool(), "Empty address enabled Connect");
        evaluate(r, "moonrakerAddress.text = '   '");
        check(!named(r, "moonrakerConnectButton")->property("enabled").toBool(), "Blank address enabled Connect");
        evaluate(r, "moonrakerAddress.text = 'http://127.0.0.1:7125'; moonrakerKey.text = 'test-only-key'; printer.canConfigureBackend = false");
        check(!named(r, "moonrakerConnectButton")->property("enabled").toBool(), "Busy backend enabled Connect");
        check(!named(r, "printerUseFlashforgeButton")->property("enabled").toBool(), "Busy backend enabled switching");
        expect(r, "moonrakerKey.echoMode === TextInput.Password && printer.connectionAttempts === 0");
        evaluate(r, "printer.canConfigureBackend = true; printer.acceptConnection = false");
        click(r, "moonrakerConnectButton");
        expect(r, "moonrakerConnection.visible && moonrakerConfigError.text === printer.connectionError"
                  " && printer.connectionAttempts === 1");
        evaluate(r, "moonrakerConnection.close()");
        QTest::qWait(200);
        expect(r, "moonrakerKey.text === ''");
        click(r, "printerConfigureMoonrakerButton");
        QTest::qWait(200);
        expect(r, "moonrakerConfigError.text === '' && moonrakerKey.text === ''");
        evaluate(r, "moonrakerKey.text = 'test-only-key'; printer.acceptConnection = true");
        click(r, "moonrakerConnectButton");
        QTest::qWait(200);
        expect(r, "!moonrakerConnection.visible && moonrakerKey.text === '' && printer.connectionAttempts === 2"
                  " && printer.lastConnection[0] === 'http://127.0.0.1:7125' && printer.lastConnection[1] === 'test-only-key'");
        click(r, "printerUseFlashforgeButton");
        expect(r, "printer.backendSwitches === 1");
        check(!named(r, "printerUseFlashforgeButton")->property("visible").toBool(), "Redundant backend switch visible");
        evaluate(r, "printer.supportsAccount = true");
        check(named(r, "printerControlFlashforgeAccountButton")->property("visible").toBool(), "Account capability ignored");

        // Exercise the current device-details actions and command-bar bindings.
        evaluate(r, "printer.transferState = 9");
        evaluate(r, "printer.submissionDisplayName = 'Upload A.gcode'; printer.jobFileName = 'Physical B.gcode';"
                    "printer.jobState = 1; printer.printing = true");
        expect(r, "commandBar.transferringMode && commandBar.printingMode"
                  " && commandBar.workflowProgress === 0.4 && !commandBar.terminalJobVisible"
                  " && commandBar.currentJobName === 'Upload A.gcode'");
        check(named(r, "printerDeviceCancelSubmissionButton")->property("visible").toBool(), "Upload cancellation hidden");
        click(r, "printerDeviceCancelSubmissionButton");
        expect(r, "printer.submissionCancellations === 1");
        evaluate(r, "printer.canCancelSubmission = false");
        check(!named(r, "printerDeviceCancelSubmissionButton")->property("visible").toBool(), "unsupported cancellation remained visible");
        check(named(r, "printerControlJobFileName")->property("text").toString() == "Physical B.gcode",
              "physical details acquired the pending upload's name");
        evaluate(r, "printer.transferState = 11");
        expect(r, "commandBar.startingMode && commandBar.printingMode && commandBar.currentJobName === 'Upload A.gcode'");
        evaluate(r, "printer.transferState = 12");
        expect(r, "commandBar.transferUnknown && commandBar.terminalJobVisible && printer.transferBusy"
                  " && printer.dismissals === 0");
        check(named(r, "printerTransferAcknowledgeButton")->property("visible").toBool(), "Unknown transfer status action hidden");
        click(r, "printerTransferAcknowledgeButton");
        expect(r, "printer.statusQueries === 1 && printer.dismissals === 0 && printer.transferState === 12");
        // Read-only retry does not invent a result. Device feedback resolves it.
        evaluate(r, "printer.transferState = 8; printer.commandOutcomeUnknown = false");
        check(!named(r, "printerTransferAcknowledgeButton")->property("visible").toBool(), "Resolved transfer retained acknowledgment");
        expect(r, "!commandBar.terminalJobVisible && commandBar.currentJobName === 'Physical B.gcode'");
        evaluate(r, "printer.commandOutcomeUnknown = true; printer.jobNoticeIsSubmission = false");
        check(named(r, "printerTransferAcknowledgeButton")->property("visible").toBool(), "Unknown command status action hidden");
        expect(r, "commandBar.transferUnknown && commandBar.currentJobName === 'Physical B.gcode'");
        click(r, "printerTransferAcknowledgeButton");
        expect(r, "printer.statusQueries === 2 && printer.commandOutcomeUnknown && printer.dismissals === 0");
        evaluate(r, "printer.commandOutcomeUnknown = false");
        evaluate(r, "printer.transferState = 10; printer.jobState = 1; printer.printing = true");
        expect(r, "commandBar.printingMode && !commandBar.terminalJobVisible"
                  " && commandBar.currentJobName === 'Physical B.gcode'");
        evaluate(r, "printer.printing = false; printer.jobState = 15; printer.jobNoticeIsSubmission = false");
        expect(r, "commandBar.jobCancelled && commandBar.terminalJobVisible && commandBar.currentJobName === 'Physical B.gcode'");
        evaluate(r, "printer.jobState = 0; printer.jobFileName = ''");
        expect(r, "!commandBar.terminalJobVisible && !commandBar.submissionNameMode");
        evaluate(r, "printer.jobNoticeIsSubmission = true; printer.jobState = 0; printer.transferState = 13");
        expect(r, "commandBar.transferFailed && commandBar.terminalJobVisible && commandBar.currentJobName === 'Upload A.gcode'");
        evaluate(r, "printer.transferState = 8; printer.printing = true; printer.jobState = 2; printer.jobError = 'Stop unconfirmed'");
        expect(r, "physicalJobPanel.visible");
        check(named(r, "printerControlJobNotice")->property("visible").toBool(), "unconfirmed Stop explanation disappeared after fresh active status");
        // Keep the production job row bounded under UUID-heavy uploaded filenames.
        const auto longName = QStringLiteral("e27c9753-09c8-4be1-98cf-2de4de5a368d-").repeated(5)
                              + QStringLiteral("calibration.gcode");
        evaluate(r, "printer.jobFileName = '" + longName + "'");
        QTest::qWait(100);
        auto* fileLabel = named(r, "printerControlJobFileName");
        auto* labelItem = qobject_cast<QQuickItem*>(fileLabel);
        auto* row = labelItem ? labelItem->parentItem() : nullptr;
        check(row != nullptr, "Job filename has no visual parent row");
        const double labelWidth = fileLabel->property("width").toDouble();
        const double rowWidth = row->property("width").toDouble();
        check(labelWidth > 0 && labelWidth < fileLabel->property("implicitWidth").toDouble(),
              "Long job filename did not shrink for elision");
        check(fileLabel->property("x").toDouble() >= -0.5
              && fileLabel->property("x").toDouble() + labelWidth <= rowWidth + 0.5,
              "Long job filename escapes its parent row");
        check(rowWidth <= 280.5, "Long job filename expanded the constrained job panel");
        // Exercise the shipped action loader and geometry under isolated narrow hosts.
        // Only the preset popup is substituted. Its compact and full widths are upper bounds.
        auto layout = bar;
        layout.replace(qmlBlock(bar, "id: machineSelector", "MachineSelectionBar"), R"QML(
            Button {
                id: machineSelector
                objectName: "machineSelectorButton"
                text: "AD5X"
                height: root.rowHeight
                width: root.narrow ? 112 : 218
            }
        )QML");
        for (int i = 0; i < enums.size(); ++i)
            layout.replace("PrinterService." + enums[i], QString::number(i));
        layout.replace("PrinterService.ConnectionError", "2");
        layout.replace("PrinterService.Connecting", "3");
        QQmlContext context(engine.rootContext());
        for (const auto& binding : QStringList{"PrinterService:printer", "SlicingPreviewBridge:preview",
                                              "SliceSettingsBridge:settings", "TaskStateNotifier:tasks",
                                              "StartupState:tasks"})
            context.setContextProperty(binding.section(':', 0, 0), evaluate(r, binding.section(':', 1, 1)).value<QObject*>());
        evaluate(r, "printer.jobState = 0; printer.printing = false; printer.jobError = '';"
                    "printer.jobNoticeIsSubmission = false; printer.supportedPrintFormats = ['gcode'];"
                    "printer.selectedDeviceName = 'AD5X long physical printer name 123456789';");
        QQmlComponent command(&engine);
        command.setData(layout.toUtf8(), QUrl::fromLocalFile(QStringLiteral(PRINTER_QML_ROOT) + "/components/CommandTest.qml"));
        auto* window = qobject_cast<QQuickWindow*>(r);
        std::unique_ptr<QQuickItem> toolbar(qobject_cast<QQuickItem*>(command.createWithInitialProperties(
            {{"popupHost", QVariant::fromValue(window->contentItem())}, {"workspaceName", "slicing"}}, &context)));
        check(toolbar != nullptr, command.errorString());
        auto* t = toolbar.get();
        t->setParentItem(window->contentItem());
        auto bounds = [t](const QString& name) {
            auto* button = qobject_cast<QQuickItem*>(named(t, name));
            return button->mapRectToItem(t, button->boundingRect());
        };
        for (int width : {1440, 1360, 1120, 960, 959, 720, 600, 580, 540, 320}) {
            window->setWidth(width);
            QTest::qWait(60);
            const auto tabs = bounds("printCommandModes");
            const auto height = t->height();
            for (const bool device : {false, true, false}) {
                click(t, device ? "printDeviceMode" : "printPlateMode");
                QTest::qWait(50);
                const auto info = QString("width=%1 device=%2").arg(width).arg(device);
                const auto rect = t->boundingRect();
                check(bounds("printCommandModes") == tabs && t->height() == height, "Mode moved: " + info + QString(" %1->%2").arg(height).arg(t->height()));
                check(rect.width() + t->property("startInset").toReal() <= width - 15, "Outside host: " + info);
                const QStringList plate{"printResliceButton", "printOutputExportButton"};
                const QStringList machine{"printerSwitchButton", "printerBarDisconnectButton", "printerSendButton"};
                for (const auto& name : device ? plate : machine)
                    check(!t->findChild<QObject*>(name), "Inactive action retained: " + name);
                QList<QRectF> seen;
                for (const auto& name : QStringList{"machineSelectorButton", "printCommandModes", "printerStatusButton"}
                                               + (device ? machine : plate)) {
                    const auto box = bounds(name);
                    check(named(t, name)->property("visible").toBool() && rect.contains(box), "Clipped: " + name + info);
                    for (const auto& previous : seen) check(!box.intersects(previous), "Overlap: " + name + info);
                    seen.append(box);
                }
                std::cout << info.toStdString() << " bar=" << rect.width() << "x" << rect.height()
                          << " tabs=" << tabs.x() << "," << tabs.y() << " " << tabs.width()
                          << "x" << tabs.height() << '\n';
            }
        }
        click(t, "printDeviceMode");
        evaluate(r, "printer.printing = true; printer.jobState = 1");
        QTest::qWait(50);
        check(!named(t, "printerSendButton")->property("visible").toBool()
              && named(t, "printerPauseResumeButton")->property("visible").toBool(), "Busy printer accepted a new job");
        evaluate(r, "printer.printing = false; printer.jobState = 0; settings.hasPendingReslice = true");
        expect(t, "!root.sendReady");
        evaluate(r, "settings.hasPendingReslice = false");
        evaluate(t, "root.workspaceName = 'normal'; root.previewPlateState = 'sliced'; root.activePlateId = 'plate-2'");
        expect(t, "!root.sendReady");
        evaluate(t, "root.activePlateId = 'plate-1'");
        expect(t, "root.sendReady");
        evaluate(t, "root.previewPlateState = 'expired'");
        expect(t, "!root.sendReady");
        check(qmlWarnings.isEmpty(), "QML runtime warnings: " + qmlWarnings.join('\n'));
        std::cout << "Printer send confirmation and transfer QML runtime contracts passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
