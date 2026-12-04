import QtQuick
import SmoothUI
import SmoothUI.Controls
import GPlatform

ContentDialog {
    id: dialog
    property string namePrefix: "printer"
    objectName: namePrefix + "StopDialog"
    title: qsTr("Stop this print job?")
    width: Math.min(500, Math.max(0, parent ? parent.width - 32 : 500))
    property string deviceId: ""
    property string jobTarget: ""
    property string deviceName: ""

    function ask(targetDevice) {
        if (targetDevice !== PrinterService.selectedDeviceId || !PrinterService.jobControllable)
            return
        deviceId = targetDevice
        jobTarget = PrinterService.jobControlTarget
        deviceName = PrinterService.selectedDeviceName
        open()
    }

    Label {
        width: dialog.availableWidth
        text: qsTr("Stop the active job on %1? The job cannot be resumed after stopping.").arg(dialog.deviceName)
        wrapMode: Text.Wrap
    }
    footer: DialogButtonBox {
        Button {
            objectName: dialog.namePrefix + "KeepPrintingButton"
            text: qsTr("Cancel")
            onClicked: dialog.close()
        }
        Button {
            objectName: dialog.namePrefix + "ConfirmStopButton"
            text: qsTr("Stop printing")
            highlighted: true
            enabled: PrinterService.jobControllable && dialog.deviceId === PrinterService.selectedDeviceId
                     && dialog.jobTarget === PrinterService.jobControlTarget
            onClicked: {
                PrinterService.cancelPrint()
                dialog.close()
            }
        }
    }
}
