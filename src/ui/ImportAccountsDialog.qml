pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs as Files

Dialog {
    id: dialog
    required property AppTheme colors
    required property var book
    required property var sessions
    objectName: "importAccountsDialog"
    anchors.centerIn: Overlay.overlay
    width: Math.min(620, parent.width - 44)
    height: Math.min(540, parent.height - 44)
    modal: true
    focus: true
    padding: 22
    closePolicy: book.busy ? Popup.NoAutoClose : Popup.CloseOnEscape
    background: Rectangle {
        color: dialog.colors.surface
        border.color: dialog.colors.controlLine
        radius: 13
    }
    property bool fromDoctor: false
    property url backupFile: ""
    signal backupChosen(url file)
    Files.FileDialog {
        id: openFile
        title: qsTranslate("AccountBackupDialog", "Import encrypted file")
        fileMode: Files.FileDialog.OpenFile
        nameFilters: ["MegaBasterd2 (*.mb2accounts)"]
        onAccepted: {
            dialog.backupFile = selectedFile
            dialog.close()
        }
    }
    readonly property int updates: !fromDoctor && update.checked ? book.updateCount : 0
    Connections {
        target: dialog.book
        function onPasswordsUpdated() { if (dialog.visible) dialog.close() }
    }
    Files.FolderDialog {
        id: doctorFolder
        title: qsTr("Choose the MegaDoctor folder")
        onAccepted: {
            doctorPassword.clear()
            dialog.book.previewDoctor(selectedFolder, dialog.sessions)
        }
    }
    function chooseMode(doctor) {
        if (book.busy || doctor === fromDoctor) return
        update.checked = false
        doctorPassword.clear()
        fromDoctor = doctor
        parseTimer.stop()
        book.clear()
        if (!doctor) {
            book.preview(editor.text, sessions)
            editor.forceActiveFocus()
        }
    }
    onAboutToShow: remember.checked = true
    onOpened: editor.forceActiveFocus()
    onClosed: {
        parseTimer.stop()
        editor.text = ""
        update.checked = false
        doctorPassword.clear()
        fromDoctor = false
        book.clear()
        if (backupFile.toString().length) {
            backupChosen(backupFile)
            backupFile = ""
        }
    }
    Timer {
        id: parseTimer
        interval: 90
        onTriggered: dialog.book.preview(editor.text, dialog.sessions)
    }
    contentItem: ColumnLayout {
        spacing: 12
        enabled: !dialog.book.busy
        Label {
            Layout.fillWidth: true
            text: dialog.fromDoctor ? qsTr("Import accounts and cache from MegaDoctor") : qsTr("Import accounts")
            wrapMode: Text.Wrap
            font.pixelSize: 23
            font.weight: Font.DemiBold
            color: dialog.colors.text
        }
        RowLayout {
            AppButton {
                colors: dialog.colors
                selected: !dialog.fromDoctor
                text: qsTr("Paste accounts")
                onClicked: dialog.chooseMode(false)
            }
            AppButton {
                objectName: "doctorMode"
                colors: dialog.colors
                selected: dialog.fromDoctor
                text: qsTr("Import from MegaDoctor")
                enabled: dialog.book.canSave
                onClicked: dialog.chooseMode(true)
            }
        }
        Label {
            visible: dialog.fromDoctor
            Layout.fillWidth: true
            color: dialog.colors.muted
            wrapMode: Text.Wrap
            text: qsTranslate("AccountSecurity", "Only accounts and cache are imported. Queues and settings are skipped.")
                + "\n" + qsTr("Select the .megadoctor folder. Accounts and cached data will be stored encrypted on this device. Existing accounts will be skipped.")
        }
        AppButton {
            objectName: "chooseDoctorDirectory"
            visible: dialog.fromDoctor
            text: qsTr("Choose folder…")
            colors: dialog.colors
            symbol: "folder"
            onClicked: doctorFolder.open()
        }
        RowLayout {
            visible: dialog.fromDoctor && dialog.book.doctorPasswordRequired
            Layout.fillWidth: true
            onVisibleChanged: if (visible) doctorPassword.forceActiveFocus()
            AppTextField {
                id: doctorPassword
                objectName: "doctorPassword"
                Layout.fillWidth: true
                colors: dialog.colors
                echoMode: TextInput.Password
                inputMethodHints: Qt.ImhSensitiveData | Qt.ImhHiddenText | Qt.ImhNoPredictiveText
                maximumLength: 1024
                placeholderText: qsTranslate("AccountPage", "Password") + " / MegaDoctor"
                onAccepted: if (unlockDoctor.enabled) unlockDoctor.click()
            }
            AppButton {
                id: unlockDoctor
                colors: dialog.colors
                text: qsTranslate("Main", "Unlock")
                enabled: doctorPassword.text.length > 0
                onClicked: {
                    dialog.book.unlockDoctor(doctorPassword.text, dialog.sessions)
                    doctorPassword.clear()
                }
            }
        }
        Label {
            visible: !dialog.fromDoctor
            Layout.fillWidth: true
            color: dialog.colors.muted
            wrapMode: Text.Wrap
            text: qsTr("One account per line") + "   /   user@example.com#" + qsTranslate("AccountPage", "Password").toLowerCase()
        }
        ScrollView {
            ScrollBar.vertical.policy: ScrollBar.vertical.size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
            visible: !dialog.fromDoctor
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: availableWidth
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
            AppTextArea {
                id: editor
                objectName: "accountLines"
                colors: dialog.colors
                placeholderText: qsTr("Paste a list of existing accounts")
                onTextChanged: {
                    if (!dialog.visible) return
                    update.checked = false
                    if (text.length > 65536) parseTimer.restart()
                    else {
                        parseTimer.stop()
                        dialog.book.preview(text, dialog.sessions)
                    }
                }
            }
        }
        Label {
            Layout.fillWidth: true
            color: dialog.book.count ? dialog.colors.text : dialog.colors.accent
            wrapMode: Text.Wrap
            visible: text.length > 0
            text: dialog.book.message || (remember.visible && !remember.checked
                ? qsTranslate("AccountPage", "This session only") : "")
        }
        Item { Layout.fillHeight: true; visible: dialog.fromDoctor }
        AppSwitch {
            visible: !dialog.fromDoctor && (dialog.book.count > 0 || !dialog.book.updateCount)
            id: remember
            checked: true
            objectName: "rememberAccounts"
            Layout.fillWidth: true
            enabled: !dialog.book.busy
            colors: dialog.colors
            wrapLabel: true
            text: dialog.book.updateCount ? qsTr("Remember passwords for new accounts")
                                          : qsTr("Remember passwords in the system credential store")
        }
        AppSwitch {
            id: update
            objectName: "updateLocalPasswords"
            visible: !dialog.fromDoctor && !parseTimer.running && dialog.book.updateCount > 0
            colors: dialog.colors
            Layout.fillWidth: true
            wrapLabel: true
            text: qsTr("Update local passwords") + "  /  " + dialog.book.updateCount
        }
        Label {
            Layout.fillWidth: true
            visible: update.visible && update.checked
            color: dialog.colors.muted
            wrapMode: Text.Wrap
            text: qsTr("Only signed-out accounts are updated. Saved sessions are removed from this device. Passwords on MEGA stay the same.")
        }
        RowLayout {
            Layout.fillWidth: true
            AppButton {
                objectName: "openAccountBackup"
                visible: !dialog.fromDoctor && !editor.text.length
                Layout.fillWidth: true
                Layout.maximumWidth: implicitWidth
                colors: dialog.colors
                symbol: "folder"
                text: qsTranslate("AccountBackupDialog", "Import encrypted file") + "…"
                helpText: qsTranslate("AccountBackupDialog", "The encrypted backup contains only email addresses and passwords.") + "\n*.mb2accounts"
                onClicked: openFile.open()
            }
            Item { Layout.fillWidth: true }
            BusyIndicator {
                running: dialog.visible && dialog.book.busy
                visible: running
                implicitWidth: 32
                implicitHeight: 32
            }
            AppButton {
                colors: dialog.colors
                text: qsTr("Cancel")
                onClicked: dialog.close()
            }
            AppButton {
                objectName: "applyAccounts"
                colors: dialog.colors
                primary: true
                enabled: !parseTimer.running && dialog.book.count + dialog.updates > 0
                text: dialog.updates ? qsTr("Apply") + "  /  " + (dialog.book.count + dialog.updates)
                                     : qsTr("Import") + (dialog.book.count ? "  /  " + dialog.book.count : "")
                onClicked: dialog.book.apply(dialog.fromDoctor || (dialog.book.count > 0 && remember.checked), dialog.updates > 0)
            }
        }
    }
}
