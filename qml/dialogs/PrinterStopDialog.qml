import QtQuick
import SmoothUI
import SmoothUI.Controls
import GeoPlatform

ConfirmationDialog {
    id: dialog
    objectName: "printerStopDialog"
    title: qsTr("Stop this print job?")
    cancelText: qsTr("Go back")
    confirmText: qsTr("Stop printing")
    confirmObjectName: "printerConfirmStopButton"
    confirmEnabled: sameJob && !invalidated
    onCancelRequested: dialog.close()
    onConfirmRequested: {
        if (dialog.sameJob && !dialog.invalidated)
            PrinterService.cancelPrint()
        dialog.close()
    }
    property string deviceId
    property string deviceName
    property string jobId
    property string fileName
    property bool invalidated: false
    readonly property bool sameJob: PrinterService.jobControllable && PrinterService.supportsCancel
        && deviceId === PrinterService.selectedDeviceId && jobId === PrinterService.currentJobId
        && fileName === PrinterService.jobFileName
    onSameJobChanged: if (visible && !sameJob) invalidated = true
    onAboutToShow: {
        deviceId = PrinterService.selectedDeviceId
        deviceName = PrinterService.selectedDeviceName
        jobId = PrinterService.currentJobId
        fileName = PrinterService.jobFileName
        invalidated = !sameJob
    }
    contentItem: Label {
        textFormat: Text.PlainText
        text: dialog.deviceName + "\n" + dialog.fileName + "\n\n"
              + (dialog.invalidated ? qsTr("The printer or job changed. Check the printer before trying again.")
                                    : qsTr("The current job will end and cannot be resumed after stopping."))
        wrapMode: Text.Wrap
    }
}
