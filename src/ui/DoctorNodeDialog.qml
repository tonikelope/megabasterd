pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: dialog
    objectName: "doctorNodeDialog"
    required property AppTheme colors
    required property var account
    required property var sessions
    required property var book
    property string operation
    property string caption
    property var request: ({})
    property var destination: null
    property string problem
    readonly property bool naming: operation === "rename" || operation === "mkdir"
    readonly property bool transfer: operation === "copy" || operation === "move"
    readonly property bool ready: !!destination && destination.canUpload
    readonly property bool current: account && account.canUpload && request.revision === account.folderRevision
    readonly property var paths: operation === "create" ? request.privateItems :
        (operation === "links" || operation === "revoke") ? request.shared : request.paths
    function show(action, title, selected) {
        if (!selected.token) return
        operation = action
        caption = title
        request = selected
        problem = ""
        nameField.text = action === "rename" ? selected.first : ""
        open()
        if (naming) { nameField.forceActiveFocus(); nameField.selectAll() }
        else if (transfer) search.forceActiveFocus()
    }
    function choose(session) {
        destination = session
        if (ready) book.loadFolders(session)
        else destinationAccess.connectAccount()
    }
    function submit() {
        if (!acceptAction.enabled) return
        if (book.actOnNodes(request.token, operation, nameField.text, destination, folder.currentIndex)) close()
        else problem = naming ? qsTranslate("mb2::desktop::AccountController", "Invalid file or folder name.") :
            qsTr("This selection is no longer available. Refresh the account.")
    }
    Connections {
        target: dialog.destination
        function onStateChanged() {
            if (dialog.visible && dialog.ready) dialog.book.loadFolders(dialog.destination)
        }
    }
    onAccountChanged: close()
    onClosed: {
        destination = null
        book.loadFolders(null)
        request = ({})
        nameField.clear()
        search.clear()
    }
    anchors.centerIn: Overlay.overlay
    padding: 18
    modal: true
    focus: true
    width: Math.min(580, Overlay.overlay.width - 44)
    height: Math.min(Overlay.overlay.height - 44, body.implicitHeight + 36)
    background: Rectangle { radius: 12; color: dialog.colors.surface; border.color: dialog.colors.controlLine }
    contentItem: ColumnLayout {
        id: body
        spacing: 10
        Label {
            Layout.fillWidth: true
            font.pixelSize: 21
            font.weight: Font.DemiBold
            text: dialog.caption
            wrapMode: Text.Wrap
            color: dialog.colors.text
        }
        Label {
            Layout.fillWidth: true
            text: dialog.account ? dialog.account.accountName : ""
            textFormat: Text.PlainText
            elide: Text.ElideMiddle
            color: dialog.colors.muted
        }
        ListView {
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(dialog.transfer ? 72 : 145, Math.max(34, contentHeight))
            clip: true
            model: dialog.paths || []
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
            delegate: Label {
                required property string modelData
                text: modelData
                width: ListView.view.width - 14
                height: Math.max(32, implicitHeight + 6)
                textFormat: Text.PlainText
                wrapMode: Text.WrapAnywhere
                color: dialog.colors.text
                font.weight: Font.DemiBold
            }
        }
        AppTextField {
            id: nameField
            objectName: "doctorNewNodeName"
            Layout.fillWidth: true
            visible: dialog.naming
            colors: dialog.colors
            placeholderText: dialog.operation === "rename" ? qsTranslate("AccountPage", "New name") : qsTranslate("AccountPage", "Folder name")
            onTextChanged: dialog.problem = ""
            onAccepted: dialog.submit()
        }
        ColumnLayout {
            Layout.fillWidth: true
            visible: dialog.transfer
            spacing: 8
            Label { text: qsTr("Destination account"); font.weight: Font.DemiBold; color: dialog.colors.text }
            AppTextField {
                id: search
                Layout.fillWidth: true
                visible: !dialog.destination
                colors: dialog.colors
                placeholderText: qsTranslate("AccountList", "Search accounts")
                onAccepted: if (matches.count === 1) dialog.choose(matches.model[0])
            }
            ListView {
                id: matches
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(156, Math.max(72, dialog.Overlay.overlay.height - 375))
                visible: !dialog.destination
                clip: true
                reuseItems: true
                ScrollBar.vertical: ScrollBar { policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
                readonly property var accounts: dialog.visible && dialog.transfer && !dialog.destination ?
                    dialog.sessions.filter(s => s.accountName.length && (s.signedIn || s.imported))
                        .sort((a,b) => Number(b.signedIn) - Number(a.signedIn) || a.accountName.localeCompare(b.accountName)) : []
                model: {
                    const q = search.text.trim().toLowerCase()
                    return q.length ? accounts.filter(s => s.accountName.toLowerCase().includes(q)) : accounts
                }
                delegate: ItemDelegate {
                    id: entry
                    required property var modelData
                    width: matches.width - 14
                    height: 39
                    enabled: !modelData.busy
                    onClicked: dialog.choose(modelData)
                    background: Rectangle { radius: 7; color: entry.hovered ? dialog.colors.highlight : "transparent" }
                    contentItem: Label {
                        text: entry.modelData.accountName
                        textFormat: Text.PlainText
                        elide: Text.ElideMiddle
                        color: entry.enabled ? dialog.colors.text : dialog.colors.muted
                        verticalAlignment: Text.AlignVCenter
                    }
                }
            }
            AppButton {
                Layout.fillWidth: true
                colors: dialog.colors
                visible: !!dialog.destination
                text: dialog.destination ? dialog.destination.accountName : ""
                symbol: "accounts"
                onClicked: { dialog.destination = null; dialog.book.loadFolders(null); search.forceActiveFocus() }
            }
            DestinationAccess {
                id: destinationAccess
                Layout.fillWidth: true
                colors: dialog.colors
                book: dialog.book
                account: dialog.visible ? dialog.destination : null
                ready: dialog.ready
                retryButton: true
                onAccepted: connectAccount()
            }
            Label { visible: dialog.ready; text: qsTr("Destination folder"); color: dialog.colors.muted }
            AppComboBox {
                id: folder
                Layout.fillWidth: true
                visible: dialog.ready
                colors: dialog.colors
                zoom: 1
                model: dialog.book.folderChoices
                onModelChanged: currentIndex = count ? 0 : -1
                Accessible.name: qsTr("Destination folder")
            }
        }
        Label {
            Layout.fillWidth: true
            visible: text.length > 0
            text: dialog.operation === "create" ? qsTranslate("LinkConfirmation", "Anyone with a link can access the corresponding file or folder.")
                 + " " + qsTranslate("LinkConfirmation", "Public links will include the decryption keys.") :
                dialog.operation === "revoke" ? qsTranslate("LinkConfirmation", "The links will stop working.") :
                dialog.operation === "permanentDelete" ? qsTranslate("DoctorTree", "This cannot be undone. Confirm permanent deletion.") :
                dialog.operation === "move" && dialog.destination && dialog.destination !== dialog.account ?
                    qsTr("The originals will be moved to the Rubbish Bin after the copies are verified.") : ""
            wrapMode: Text.Wrap
            color: dialog.colors.attention
        }
        Label {
            Layout.fillWidth: true
            visible: text.length > 0
            text: dialog.current ? dialog.problem : qsTr("This selection is no longer available. Refresh the account.")
            wrapMode: Text.Wrap
            color: dialog.colors.accent
        }
        RowLayout {
            Layout.fillWidth: true
            Item { Layout.fillWidth: true }
            AppButton { colors: dialog.colors; text: qsTranslate("AccountPage", "Cancel"); onClicked: dialog.close() }
            AppButton {
                id: acceptAction
                objectName: "acceptDoctorNode"
                colors: dialog.colors
                primary: true
                Layout.fillWidth: true
                Layout.maximumWidth: implicitWidth
                enabled: dialog.current && (!dialog.naming || (nameField.text.trim().length &&
                    (dialog.operation !== "rename" || nameField.text !== dialog.request.first))) &&
                    (!dialog.transfer || (dialog.ready && folder.currentIndex >= 0))
                text: dialog.operation === "permanentDelete" ? qsTranslate("DoctorTree", "Permanently delete") :
                      dialog.operation === "copy" ? qsTranslate("EditMenu", "Copy") :
                      dialog.operation === "move" ? qsTr("Move") :
                      dialog.operation === "create" ? qsTranslate("LinkConfirmation", "Create and copy") :
                      dialog.operation === "revoke" ? qsTranslate("LinkConfirmation", "Revoke link") : dialog.caption
                onClicked: dialog.submit()
            }
        }
    }
}
