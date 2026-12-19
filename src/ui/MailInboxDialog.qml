pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: dialog
    objectName: "doctorInbox"
    required property AppTheme colors
    property var accounts: []
    property int current: 0
    property bool combined: false
    readonly property int domain: inbox.domainsReady ? inbox.domainStatus(address) : -2
    readonly property var account: accounts[current] || null
    readonly property string address: account ? account.accountName : ""
    required property var book
    readonly property var inbox: book.mailbox
    readonly property bool reading: inbox.selected >= 0 && inbox.selected < inbox.messages.length
    readonly property var message: reading ? inbox.messages[inbox.selected] : null
    anchors.centerIn: Overlay.overlay
    width: Math.min(combined ? 880 : 680, Overlay.overlay.width - 40)
    height: Math.min(Overlay.overlay.height - 44, combined ? 660 : inbox.authenticated ? 540 : body.implicitHeight + 40)
    padding: 20
    modal: true
    focus: true
    background: Rectangle { radius: 12; color: dialog.colors.surface; border.color: dialog.colors.controlLine }
    function showAccounts(rows) {
        if (visible) return
        const seen = new Set()
        const selected = []
        for (const row of rows) {
            if (!row || !row.accountName) continue
            const key = row.accountName.toLowerCase()
            if (seen.has(key)) continue
            seen.add(key)
            selected.push(row)
        }
        if (!selected.length) return
        current = 0
        accounts = selected
        inbox.beginSelection()
        open()
    }
    function clearMailbox() {
        password.clear()
        reuse.checked = false
        if (inbox.domainsReady) inbox.clear()
    }
    function changeMailbox(index) {
        if (index < 0 || index >= accounts.length || current === index) return
        current = index
        password.forceActiveFocus()
    }
    onAddressChanged: if (visible) {
        clearMailbox()
        if (!address) close()
    }
    onOpened: password.forceActiveFocus()
    onClosed: {
        clearMailbox()
        combined = false
        inbox.closeSelection()
        accounts = []
        current = 0
    }
    function submit() {
        if (!openInbox.enabled || !visible) return
        book.openMailbox(account, password.text, reuse.checked)
        password.clear()
        reuse.checked = false
    }
    contentItem: ColumnLayout {
        id: body
        spacing: 10
        RowLayout {
            Layout.fillWidth: true
            Label {
                Layout.fillWidth: true
                color: dialog.colors.text
                font.pixelSize: 22
                font.weight: Font.DemiBold
                text: qsTr("Inbox")
                elide: Text.ElideRight
            }
            BusyIndicator { running: dialog.inbox.busy || dialog.inbox.gathering; visible: running; Layout.preferredHeight: 26; Layout.preferredWidth: 26 }
            AppButton {
                objectName: "combineInbox"
                visible: dialog.accounts.length > 1 && !dialog.combined
                enabled: !dialog.inbox.busy && dialog.inbox.authorizedCount > 0
                colors: dialog.colors
                text: qsTranslate("MailBatch", "Opened inboxes") + " (" + dialog.inbox.authorizedCount + "/" + dialog.accounts.length + ")"
                implicitHeight: 34
                onClicked: {
                    dialog.combined = true
                    dialog.inbox.collect(dialog.accounts.map(row => row.accountName))
                }
            }
            AppButton {
                text: dialog.inbox.providerName
                colors: dialog.colors
                implicitHeight: 34
                implicitWidth: 92
                onClicked: Qt.openUrlExternally(dialog.inbox.website)
            }
        }
        RowLayout {
            Layout.fillWidth: true
            visible: !dialog.combined
            Label {
                objectName: "inboxAddress"
                Layout.fillWidth: true
                color: dialog.colors.text
                text: dialog.address
                textFormat: Text.PlainText
                elide: Text.ElideMiddle
                font.weight: Font.DemiBold
                ToolTip.visible: truncated && emailHover.hovered
                ToolTip.text: text
                HoverHandler { id: emailHover }
            }
            RowLayout {
                visible: dialog.accounts.length > 1
                AppButton {
                    objectName: "previousMailbox"
                    colors: dialog.colors
                    implicitHeight: 34
                    implicitWidth: 36
                    text: "‹"
                    Accessible.name: qsTr("Previous")
                    enabled: dialog.current > 0
                    onClicked: dialog.changeMailbox(dialog.current - 1)
                }
                Label {
                    color: dialog.colors.muted
                    text: (dialog.current + 1) + " / " + dialog.accounts.length
                }
                AppButton {
                    objectName: "nextMailbox"
                    colors: dialog.colors
                    implicitHeight: 34
                    implicitWidth: 36
                    text: "›"
                    Accessible.name: qsTr("Next")
                    enabled: dialog.current + 1 < dialog.accounts.length
                    onClicked: dialog.changeMailbox(dialog.current + 1)
                }
            }
        }
        ColumnLayout {
            Layout.fillWidth: true
            visible: !dialog.combined && !dialog.inbox.authenticated
            spacing: 12
            Label {
                Layout.fillWidth: true
                color: dialog.colors.muted
                wrapMode: Text.Wrap
                text: qsTr("This action will send the address and mailbox password to the email provider.")
            }
            Label {
                objectName: "mailDomainWarning"
                Layout.fillWidth: true
                visible: dialog.domain === 0 || dialog.domain === -1
                color: dialog.colors.attention
                wrapMode: Text.Wrap
                text: dialog.domain === 0
                    ? qsTranslate("MailBatch", "The domain is not on the public Mail.tm list.")
                    : qsTranslate("MailBatch", "Could not check the Mail.tm domain list.")
            }
            AppTextField {
                id: password
                objectName: "mailboxPassword"
                Layout.fillWidth: true
                enabled: !reuse.checked && !dialog.inbox.busy
                echoMode: TextInput.Password
                colors: dialog.colors
                placeholderText: qsTr("Mailbox password")
                onAccepted: dialog.submit()
            }
            AppSwitch {
                id: reuse
                objectName: "useSavedMailboxPassword"
                colors: dialog.colors
                visible: dialog.account && dialog.account.imported
                enabled: !dialog.inbox.busy
                text: qsTr("Use saved password")
                onToggled: password.clear()
            }
            Label {
                Layout.fillWidth: true
                visible: reuse.checked
                text: qsTr("Only use the saved password if this address and password also belong to your mailbox.")
                wrapMode: Text.Wrap
                color: dialog.colors.attention
            }
        }
        Label {
            Layout.fillWidth: true
            visible: !dialog.combined && text.length > 0
            text: dialog.inbox.error
            color: dialog.colors.accent
            wrapMode: Text.Wrap
        }
        ListView {
            id: messages
            visible: !dialog.combined && dialog.inbox.authenticated && !dialog.reading
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            model: dialog.inbox.messages
            ScrollBar.vertical: ScrollBar { policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
            onModelChanged: positionViewAtBeginning()
            Label {
                anchors.centerIn: parent
                text: qsTr("No messages")
                visible: !messages.count && !dialog.inbox.busy && !dialog.inbox.error.length
                color: dialog.colors.muted
            }
            delegate: ItemDelegate {
                id: mail
                required property int index
                required property var modelData
                width: messages.width - 12
                height: 62
                padding: 8
                enabled: !dialog.inbox.busy
                background: Rectangle { color: mail.hovered ? dialog.colors.highlight : "transparent"; radius: 7 }
                contentItem: ColumnLayout {
                    spacing: 4
                    Label {
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        font.weight: Font.DemiBold
                        color: dialog.colors.text
                        elide: Text.ElideRight
                        text: mail.modelData.subject
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Label { Layout.fillWidth: true; textFormat: Text.PlainText; text: mail.modelData.sender; elide: Text.ElideRight; color: dialog.colors.muted }
                        Label { text: mail.modelData.date; color: dialog.colors.muted; font.pixelSize: 13 }
                    }
                }
                onClicked: dialog.inbox.read(index)
            }
        }
        Label {
            visible: !dialog.combined && dialog.reading
            Layout.fillWidth: true
            textFormat: Text.PlainText
            elide: Text.ElideRight
            wrapMode: Text.WrapAnywhere
            maximumLineCount: 4
            text: dialog.message ? dialog.message.subject + "\n" + dialog.message.sender + " / " + dialog.message.date : ""
            color: dialog.colors.text
        }
        ScrollView {
            ScrollBar.vertical.policy: ScrollBar.vertical.size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: dialog.combined || dialog.reading
            clip: true
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
            AppTextArea {
                objectName: "mailboxBody"
                readOnly: true
                colors: dialog.colors
                text: dialog.combined ? dialog.inbox.combined : dialog.inbox.body
                onTextChanged: cursorPosition = 0
            }
        }
        RowLayout {
            Layout.fillWidth: true
            enabled: !dialog.inbox.busy
            visible: !dialog.combined && dialog.inbox.authenticated && !dialog.reading
            AppButton { colors: dialog.colors; text: qsTr("Previous"); enabled: dialog.inbox.page > 1; onClicked: dialog.inbox.list(dialog.inbox.page - 1) }
            Label { color: dialog.colors.text; text: dialog.inbox.page }
            AppButton { colors: dialog.colors; text: qsTr("Next"); enabled: dialog.inbox.more; onClicked: dialog.inbox.list(dialog.inbox.page + 1) }
            Item { Layout.fillWidth: true }
            AppButton { colors: dialog.colors; text: qsTr("Refresh"); onClicked: dialog.inbox.list(dialog.inbox.page) }
        }
        RowLayout {
            Layout.fillWidth: true
            AppButton {
                visible: dialog.combined || dialog.reading
                enabled: !dialog.inbox.busy
                colors: dialog.colors
                text: "‹  " + qsTr("Back to inbox")
                onClicked: {
                    if (dialog.combined) {
                        dialog.combined = false
                        dialog.inbox.stopCollection()
                    } else dialog.inbox.back()
                }
            }
            Item { Layout.fillWidth: true }
            AppButton { colors: dialog.colors; text: qsTr("Close"); onClicked: dialog.close() }
            AppButton {
                objectName: "copyCombinedInbox"
                visible: dialog.combined
                enabled: dialog.inbox.combined.length > 0
                colors: dialog.colors
                text: qsTranslate("MailBatch", "Copy all")
                primary: true
                onClicked: dialog.inbox.copyCombined()
            }
            AppButton {
                id: openInbox
                objectName: "openInbox"
                visible: !dialog.combined && !dialog.inbox.authenticated
                enabled: visible && dialog.address.length > 0 && !dialog.inbox.busy && (password.text.length || (reuse.visible && reuse.checked))
                colors: dialog.colors
                primary: true
                text: qsTr("Open inbox")
                onClicked: dialog.submit()
            }
        }
    }
}
