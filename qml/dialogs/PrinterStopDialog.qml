import QtQuick
import SmoothUI
import SmoothUI.Controls
import GeoPlatform

ContentDialog {
    id: dialog
    objectName: "printerStopDialog"
    title: qsTr("Stop this print job?")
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
    onOpened: backButton.forceActiveFocus()
    Label {
        width: dialog.availableWidth
        textFormat: Text.PlainText
        text: dialog.deviceName + "\n" + dialog.fileName + "\n\n"
              + (dialog.invalidated ? qsTr("The printer or job changed. Check the printer before trying again.")
                                    : qsTr("The current job will end and cannot be resumed after stopping."))
        wrapMode: Text.Wrap
    }
    footer: DialogButtonBox {
        Button {
            id: backButton
            text: qsTr("Go back")
            onClicked: dialog.close()
        }
        Button {
            objectName: "printerConfirmStopButton"
            text: qsTr("Stop printing")
            enabled: dialog.sameJob && !dialog.invalidated
            highlighted: true
            onClicked: {
                if (dialog.sameJob && !dialog.invalidated)
                    PrinterService.cancelPrint()
                dialog.close()
            }
        }
    }
}
