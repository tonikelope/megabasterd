pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: dialog
    objectName: "linkConfirmation"
    required property AppTheme colors
    required property var account
    property string revision
    property var rows: []
    property var labels: []
    property bool revoke: false
    function show(version, selected, names, removing) {
        if (!selected.length || version !== account.folderRevision || !account.canUpload) return
        revision = version
        rows = selected
        labels = names
        revoke = removing
        open()
    }
    onAccountChanged: close()
    onClosed: {
        rows = []
        labels = []
    }
    focus: true
    modal: true
    anchors.centerIn: Overlay.overlay
    padding: 18
    width: Math.min(680, Overlay.overlay.width - 44)
    background: Rectangle { radius: 13; color: dialog.colors.surface; border.color: dialog.colors.controlLine }
    contentItem: ColumnLayout {
        spacing: 12
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: (dialog.revoke ? qsTr("Revoke public links") : qsTr("Create public links"))
                + "   /   " + dialog.labels.length
            color: dialog.colors.text
            font.pixelSize: 20
            font.weight: Font.DemiBold
        }
        Label {
            Layout.fillWidth: true
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
            text: dialog.account.accountName + "  " + dialog.account.folderPath
            color: dialog.colors.muted
        }
        ListView {
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(150, Math.max(32, contentHeight))
            clip: true
            model: dialog.labels
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
            delegate: Label {
                required property string modelData
                text: modelData
                width: ListView.view.width - 16
                height: Math.max(32, implicitHeight + 4)
                verticalAlignment: Text.AlignVCenter
                textFormat: Text.PlainText
                wrapMode: Text.WrapAnywhere
                color: dialog.colors.text
                font.weight: Font.DemiBold
            }
        }
        DialogParagraph {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            message: dialog.revoke ? qsTr("The links will stop working.")
                : qsTr("Anyone with a link can access the corresponding file or folder.")
                  + " " + qsTr("Public links will include the decryption keys.")
            color: dialog.colors.text
        }
        RowLayout {
            Layout.alignment: Qt.AlignRight
            AppButton {
                objectName: "cancelLinkAction"
                text: qsTr("Cancel")
                colors: dialog.colors
                onClicked: dialog.close()
            }
            AppButton {
                objectName: "confirmLinkAction"
                text: dialog.revoke ? qsTr("Revoke link") : qsTr("Create and copy")
                colors: dialog.colors
                primary: true
                enabled: dialog.account.canUpload && dialog.account.folderRevision === dialog.revision
                onClicked: {
                    if (dialog.account.changeLinks(dialog.rows, dialog.revision, dialog.revoke)) dialog.close()
                }
            }
        }
    }
}
