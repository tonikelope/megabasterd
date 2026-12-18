pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

RowLayout {
    id: access
    required property AppTheme colors
    required property var book
    required property var account
    required property bool ready
    property bool retryButton: false
    property bool waiting: false
    readonly property bool needsCode: !!account && !account.signedIn && account.mfaRequired
    readonly property bool canConnect: !!account && !waiting && !ready && !account.busy &&
        (account.signedIn || account.imported) && (!needsCode || code.text.trim().length > 0)
    signal connected(var destination)
    signal accepted()
    visible: !!account && !ready

    function reset() {
        waiting = false
        code.clear()
    }
    onAccountChanged: reset()
    function connectAccount() {
        if (!canConnect) return
        waiting = true
        if (account.signedIn) account.refresh()
        else if (!book.connectOnDemand(account, code.text)) waiting = false
        code.clear()
        if (waiting && !account.busy) finish()
    }
    function finish() {
        if (!waiting || !account || account.busy) return
        waiting = false
        if (ready) connected(account)
        else if (needsCode) code.forceActiveFocus()
    }
    Connections {
        target: access.account
        function onStateChanged() { access.finish() }
    }

    BusyIndicator {
        objectName: "destinationProgress"
        implicitWidth: 32
        implicitHeight: 32
        running: access.visible && (access.waiting || (!!access.account && access.account.busy))
        visible: running
    }
    Label {
        Layout.fillWidth: true
        color: access.colors.muted
        text: access.account ? access.account.message : ""
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        visible: text.length > 0
    }
    AppTextField {
        id: code
        objectName: "destinationPin"
        visible: access.needsCode
        enabled: !access.waiting
        colors: access.colors
        Layout.fillWidth: true
        placeholderText: qsTranslate("AccountPage", "Verification code")
        Accessible.name: placeholderText
        maximumLength: 16
        echoMode: TextInput.Password
        inputMethodHints: Qt.ImhDigitsOnly | Qt.ImhHiddenText | Qt.ImhSensitiveData | Qt.ImhNoPredictiveText
        onAccepted: access.accepted()
    }
    AppButton {
        visible: access.retryButton && !access.waiting
        enabled: access.canConnect
        colors: access.colors
        text: access.needsCode ? qsTranslate("AccountPage", "Sign in") : qsTranslate("AccountPage", "Refresh")
        onClicked: access.connectAccount()
    }
}
