pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: dialog
    objectName: "accountLinksDialog"
    required property AppTheme colors
    required property var batch
    readonly property string operation: batch.revoke ? qsTranslate("LinkConfirmation", "Revoke public links")
                                                      : qsTranslate("LinkConfirmation", "Create public links")
    function show(accounts, revoke) {
        if (!visible && batch.review(accounts, revoke)) open()
    }
    modal: true
    focus: true
    anchors.centerIn: Overlay.overlay
    padding: 18
    width: Math.min(646, Overlay.overlay.width - 44)
    height: Math.min(implicitHeight, Overlay.overlay.height - 36)
    closePolicy: batch.busy ? Popup.NoAutoClose : Popup.CloseOnEscape
    onClosed: batch.reset()
    background: Rectangle { radius: 13; color: dialog.colors.surface; border.color: dialog.colors.controlLine }
    readonly property int activeRow: batch.current
    onActiveRowChanged: {
        if (batch.ready) accounts.positionViewAtBeginning()
        else if (activeRow >= 0 && activeRow < accounts.count)
            accounts.positionViewAtIndex(activeRow, ListView.Contain)
    }
    contentItem: ColumnLayout {
        spacing: 12
        Label {
            Layout.fillWidth: true
            color: dialog.colors.text
            text: dialog.operation
            font.pixelSize: 21
            font.weight: Font.DemiBold
            wrapMode: Text.Wrap
        }
        Label {
            Layout.fillWidth: true
            visible: accounts.count > 0
            text: qsTr("All files and folders in each selected cloud drive") + "  /  " +
                  qsTranslate("Main", "Accounts") + " " + accounts.count
            wrapMode: Text.Wrap
            color: dialog.colors.muted
        }
        ListView {
            id: accounts
            objectName: "linkReviewAccounts"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.preferredHeight: Math.max(0, Math.min(4, count) * 63 - 3)
            spacing: 3
            snapMode: ListView.SnapToItem
            visible: count > 0
            clip: true
            model: dialog.batch
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
            delegate: Rectangle {
                id: row
                required property int index
                required property string accountEmail
                required property int files
                required property int folders
                required property int completed
                required property bool reviewed
                readonly property bool current: index === dialog.batch.current
                height: 60
                width: accounts.width - 12
                radius: 8
                color: current ? dialog.colors.rowSelection : dialog.colors.input
                Column {
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.margins: 12
                    spacing: 4
                    Label {
                        width: parent.width
                        text: row.accountEmail
                        textFormat: Text.PlainText
                        elide: Text.ElideMiddle
                        color: dialog.colors.text
                        font.weight: Font.DemiBold
                    }
                    Label {
                        width: parent.width
                        text: !row.reviewed ? "…" :
                              qsTranslate("mb2::desktop::AccountController", "Files") + " " + row.files +
                              "   /   " + qsTranslate("mb2::desktop::AccountController", "Folders") + " " + row.folders +
                              (dialog.batch.applying || row.completed
                                  ? "   /   " + qsTranslate("mb2::desktop::AccountController", "%1 of %2")
                                      .arg(row.completed).arg(row.files + row.folders) : "")
                        elide: Text.ElideRight
                        color: dialog.colors.muted
                    }
                }
            }
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            color: dialog.colors.text
            objectName: "linkReviewStatus"
            text: dialog.batch.ready
                ? (dialog.batch.revoke ? qsTranslate("LinkConfirmation", "The links will stop working.")
                    : qsTranslate("LinkConfirmation", "Anyone with a link can access the corresponding file or folder."))
                : dialog.batch.busy
                    ? (!dialog.batch.applying ? qsTranslate("mb2::desktop::AccountController", "Working with MEGA…")
                        : dialog.batch.revoke ? qsTranslate("mb2::desktop::AccountController", "Revoking public links…")
                                               : qsTranslate("mb2::desktop::AccountController", "Creating public links…"))
                    : dialog.batch.message
        }
        RowLayout {
            Layout.fillWidth: true
            Label {
                Layout.fillWidth: true
                color: dialog.colors.muted
                text: !dialog.batch.ready && dialog.batch.total > 0 && (dialog.batch.applying || !dialog.batch.busy)
                    ? qsTranslate("mb2::desktop::AccountController", "%1 of %2").arg(dialog.batch.done).arg(dialog.batch.total)
                    : ""
            }
            AppButton {
                colors: dialog.colors
                objectName: "closeAccountLinks"
                enabled: !dialog.batch.stopping
                text: dialog.batch.busy || dialog.batch.ready ? qsTranslate("AccountPage", "Cancel")
                                                               : qsTranslate("AboutDialog", "Close")
                onClicked: dialog.batch.busy ? dialog.batch.cancel() : dialog.close()
            }
            AppButton {
                colors: dialog.colors
                objectName: "applyAccountLinks"
                primary: true
                visible: dialog.batch.ready
                enabled: visible && dialog.batch.total > 0
                text: dialog.operation + "  /  " + dialog.batch.total
                onClicked: dialog.batch.apply()
            }
        }
    }
}
