pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs as Files

Dialog {
    id: dialog
    objectName: "accountBackupDialog"
    required property AppTheme colors
    required property var book
    required property var sessions
    property var rows: []
    property int skipped: 0
    property url sourceFile
    readonly property string sourceName: {
        const name = sourceFile.toString().split("/").pop()
        try { return decodeURIComponent(name) } catch (error) { return name }
    }
    readonly property int exportCount: rows.length
    readonly property bool exporting: exportCount > 0
    readonly property bool review: !exporting && book.count > 0
    readonly property bool mismatch: exporting && repeat.text.length > 0 && password.text !== repeat.text
    anchors.centerIn: Overlay.overlay
    width: Math.min(490, parent.width - 36)
    padding: 20
    modal: true
    focus: true
    closePolicy: book.busy ? Popup.NoAutoClose : Popup.CloseOnEscape
    background: Rectangle { radius: 13; color: dialog.colors.surface; border.color: dialog.colors.controlLine }

    function exportSelection(selected) {
        if (book.busy) return
        const accounts = selected.filter(s => s.imported)
        if (!accounts.length) return
        book.clear()
        rows = accounts
        skipped = selected.length - accounts.length
        open()
    }
    function openBackup(file) {
        if (book.busy) return
        book.clear()
        sourceFile = file
        open()
    }
    function save(file) {
        if (!visible || !exporting || !submit.enabled) return
        book.exportBackup(file, password.text, rows)
        password.clear()
        repeat.clear()
    }
    onAboutToShow: remember.checked = true
    onOpened: password.forceActiveFocus()
    onClosed: {
        password.clear()
        repeat.clear()
        rows = []
        skipped = 0
        sourceFile = ""
        book.clear()
    }
    Connections {
        target: dialog.book
        function onBackupSaved() { if (dialog.visible && dialog.exporting) dialog.close() }
        function onAdded(batch) { if (dialog.visible && !dialog.exporting) dialog.close() }
    }
    Files.FileDialog {
        id: destination
        fileMode: Files.FileDialog.SaveFile
        title: qsTr("Export accounts")
        defaultSuffix: "mb2accounts"
        nameFilters: ["MegaBasterd2 (*.mb2accounts)"]
        onAccepted: dialog.save(selectedFile)
    }

    contentItem: ColumnLayout {
        spacing: 12
        Label {
            Layout.fillWidth: true
            color: dialog.colors.text
            text: dialog.exporting ? qsTr("Export accounts") : qsTr("Import encrypted file")
            wrapMode: Text.Wrap
            font.pixelSize: 22
            font.weight: Font.DemiBold
        }
        Label {
            Layout.fillWidth: true
            text: dialog.exporting ? qsTr("The encrypted backup contains only email addresses and passwords.")
                 : dialog.sourceName
            textFormat: Text.PlainText
            wrapMode: dialog.exporting ? Text.Wrap : Text.NoWrap
            elide: Text.ElideMiddle
            color: dialog.colors.muted
        }
        Label {
            objectName: "backupCount"
            visible: dialog.exporting || dialog.review
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: dialog.colors.text
            font.weight: Font.DemiBold
            text: qsTranslate("Main", "Accounts") + "  /  " + (dialog.exporting ? dialog.exportCount : dialog.book.count)
                  + (dialog.skipped ? "    " + qsTranslate("mb2::desktop::AccountBook", "Skipped accounts") + "  /  " + dialog.skipped : "")
        }
        AppTextField {
            id: password
            objectName: "backupPassword"
            visible: !dialog.review
            Layout.fillWidth: true
            colors: dialog.colors
            enabled: !dialog.book.busy
            echoMode: TextInput.Password
            maximumLength: 1024
            placeholderText: qsTr("Backup password")
            onAccepted: {
                if (dialog.exporting) repeat.forceActiveFocus()
                else if (submit.enabled) submit.click()
            }
        }
        AppTextField {
            id: repeat
            objectName: "repeatBackupPassword"
            visible: dialog.exporting
            Layout.fillWidth: true
            colors: dialog.colors
            enabled: !dialog.book.busy
            echoMode: TextInput.Password
            maximumLength: 1024
            placeholderText: qsTr("Confirm password")
            onAccepted: if (submit.enabled) submit.click()
        }
        AppSwitch {
            id: remember
            checked: true
            objectName: "rememberBackup"
            visible: dialog.review
            enabled: !dialog.book.busy
            colors: dialog.colors
            wrapLabel: true
            Layout.fillWidth: true
            text: qsTranslate("ImportAccountsDialog", "Remember passwords for new accounts")
        }
        Label {
            Layout.fillWidth: true
            visible: text.length > 0
            text: dialog.mismatch ? qsTr("Passwords do not match.") : dialog.book.message ||
                  (dialog.review && !remember.checked ? qsTranslate("AccountPage", "This session only") : "")
            color: dialog.book.busy || dialog.review ? dialog.colors.muted : dialog.colors.accent
            wrapMode: Text.Wrap
        }
        RowLayout {
            Layout.fillWidth: true
            BusyIndicator { visible: running; running: dialog.visible && dialog.book.busy; implicitWidth: 32; implicitHeight: 32 }
            Item { Layout.fillWidth: true }
            AppButton {
                colors: dialog.colors
                enabled: !dialog.book.busy
                text: qsTranslate("ImportAccountsDialog", "Cancel")
                onClicked: dialog.close()
            }
            AppButton {
                id: submit
                objectName: "applyAccountBackup"
                colors: dialog.colors
                primary: true
                enabled: !dialog.book.busy && (dialog.review || (password.text.length > 0 &&
                         (!dialog.exporting || password.text === repeat.text)))
                text: dialog.exporting ? qsTranslate("CommonActions", "Save") + "…"
                     : dialog.review ? qsTranslate("ImportAccountsDialog", "Import") : qsTranslate("AccountPage", "Open")
                onClicked: {
                    if (dialog.exporting) destination.open()
                    else if (dialog.review) dialog.book.apply(remember.checked)
                    else {
                        dialog.book.previewBackup(dialog.sourceFile, password.text, dialog.sessions)
                        password.clear()
                    }
                }
            }
        }
    }
}
