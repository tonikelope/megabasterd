pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl as ControlsImpl
import QtQuick.Dialogs
import QtQuick.Layouts

ApplicationWindow {
    id: window

    objectName: "desktopWindow"

    property var streaming: null
    readonly property string appliedNotice: qsTr("Applied. Active transfers keep their route.")
    readonly property int activeProxyMask: streaming && streaming.effectiveMask ? streaming.effectiveMask : 0
    readonly property string netError: qsTr("Check the profile, credentials and credential store.")
    property var releaseUpdate: null
    required property var transferController
    required property var accountController
    required property var accountBook
    required property var proxyController
    required property var publicFolderController
    required property var preferences
    required property var fileTools
    property int page: 0
    property int settingsSection: 0
    property int lastSettingsPage: 4
    onPageChanged: {
        if ([3, 4, 7, 8].includes(page)) lastSettingsPage = page
    }

    function showSettings(section) {
        settingsSection = section
        page = 4
        settingsView.contentItem.contentY = 0
    }
    property int selectedAccount: 0
    readonly property var currentAccount: sessions[selectedAccount] || accountController
    property var pendingSources: []
    property var pendingUploadDraft: null
    // null inherits the global preference. A draft can explicitly choose
    // either route and keeps that choice through folder review and retries.
    property var batchProxyOverride: null
    readonly property bool batchProxy: batchProxyOverride === null ?
        proxyController.requiredByDefault : batchProxyOverride
    property var sessions: [accountController]
    property var uploadNames: ({})
    function refreshUploadNames() {
        if (window.accountBook) uploadNames = accountBook.uploadOwners(sessions)
    }
    onSessionsChanged: refreshUploadNames()
    // null inherits the local preference, an empty string explicitly chooses anonymous access.
    property var batchAccountOverride: null
    readonly property string batchAccountKey: batchAccountOverride === null ? preferences.downloadAccount : batchAccountOverride
    readonly property bool onlyCrypterUsesProxy: batchAccountKey.length > 0 && linkField.withMega
    readonly property bool allowBatchProxy: !batchAccountKey.length || linkField.withCrypter
    function connectedDownloads() {
        const unique = new Map()
        for (const session of sessions) {
            if (!session || !session.signedIn) continue
            const key = session.downloadKey
            if (key.length) unique.set(key, {key: key, name: session.accountName, session: session})
        }
        return Array.from(unique.values()).sort((a, b) => a.name.localeCompare(b.name))
    }
    readonly property var downloadAccounts: downloadEditor.visible || (window.page === 4 && window.settingsSection === 1)
        ? connectedDownloads() : []

    function openUploadLogin() {
        accountList.close()
        const blank = sessions.findIndex(s => !s.accountName.length && !s.busy && !s.needsShutdown && !s.mfaRequired)
        if (blank >= 0) { selectedAccount = blank; return }
        const session = accountController.createSession();
        session.shutdownReady.connect(window.finishClose);
        sessions = sessions.concat([session]);
        selectedAccount = sessions.length - 1;
    }

    Connections {
        target: window.accountBook
        function onAdded(batch) {
            const rows = Array.from(batch)
            for (const session of rows) session.shutdownReady.connect(window.finishClose)
            const blank = window.sessions.length === 1 && window.sessions[0] === window.accountController
                && !window.accountController.signedIn && !window.accountController.busy
                && !window.accountController.mfaRequired && !window.accountController.needsShutdown
            const first = blank ? 0 : window.sessions.length
            window.sessions = blank ? rows : window.sessions.concat(rows)
            window.selectedAccount = first
            if (importAccounts.visible) importAccounts.close()
            accountList.open()
        }
        function onRemoved(batch) {
            const removed = new Set(Array.from(batch))
            const chosen = window.currentAccount
            const remaining = window.sessions.filter(item => !removed.has(item))
            const keep = remaining.indexOf(chosen)
            window.selectedAccount = keep >= 0 ? keep : Math.min(window.selectedAccount, Math.max(0, remaining.length - 1))
            window.sessions = remaining.length ? remaining : [window.accountController]
            accountList.resetSelection()
            accountList.open()
        }
    }

    AccountBackupDialog {
        id: accountBackup
        colors: theme
        book: window.accountBook
        sessions: window.sessions
    }
    Dialog {
        id: sidWarning
        objectName: "sidWarning"
        property string domain
        anchors.centerIn: Overlay.overlay
        width: Math.min(510, window.width - 40)
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape
        background: Rectangle { radius: 12; color: theme.surface; border.color: theme.controlLine }
        contentItem: ColumnLayout {
            spacing: 14
            Label {
                Layout.fillWidth: true; textFormat: Text.PlainText; wrapMode: Text.WrapAnywhere
                color: "#ffd54f"; font.bold: true; text: "https://" + sidWarning.domain
            }
            Label {
                Layout.fillWidth: true; color: theme.text; wrapMode: Text.Wrap
                text: qsTr("This site will receive the SID of any MEGA account you select for downloads or streaming. It could use your session and quota. Only authorize a site you trust. Permission lasts until revoked. Revoking cannot recall a SID already sent.")
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                AppButton { colors: theme; text: qsTr("Cancel"); onClicked: sidWarning.reject() }
                AppButton {
                    colors: theme; text: qsTr("Allow sending the SID")
                    onClicked: {
                        sidError.visible = !window.streaming.permit(sidWarning.domain, true)
                        if (!sidError.visible) sidHost.clear()
                        sidWarning.close()
                    }
                }
            }
        }
    }

    Dialog {
        id: browserDialog
        objectName: "privateAccountBrowser"
        property var session: null
        property bool launching: false
        property bool failed: false
        anchors.centerIn: Overlay.overlay
        width: Math.min(520, window.width - 40)
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape
        background: Rectangle { radius: 12; color: theme.surface; border.color: theme.controlLine }
        function showAccount(row) {
            if (session || !row || row.busy) return
            session = row
            failed = false
            open()
            if (row.signedIn) launch()
            else browserAccess.connectAccount()
        }
        function launch() {
            if (!session || launching || !visible) return
            launching = true
            if (!session.viewInBrowser(window.preferences.accountWeb)) {
                launching = false
                failed = true
            }
        }
        onAboutToHide: {
            browserAccess.reset()
            if (launching && session) {
                launching = false
                session.cancel()
            }
        }
        onClosed: session = null
        Connections {
            target: browserDialog.session
            function onBrowserStarted(success) {
                if (!browserDialog.launching) return
                browserDialog.launching = false
                if (success) browserDialog.close()
                else browserDialog.failed = true
            }
        }
        contentItem: ColumnLayout {
            spacing: 12
            Label { text: qsTr("View in browser"); color: theme.text; font.bold: true }
            Label {
                text: browserDialog.session ? browserDialog.session.accountName : ""
                textFormat: Text.PlainText
                Layout.fillWidth: true
                elide: Text.ElideMiddle
                color: theme.text
            }
            DestinationAccess {
                id: browserAccess
                book: window.accountBook
                colors: theme
                account: browserDialog.session
                ready: !!account && account.signedIn
                retryButton: true
                onConnected: browserDialog.launch()
                onAccepted: connectAccount()
            }
            ProgressBar { Layout.fillWidth: true; visible: browserDialog.launching; indeterminate: visible }
            Label {
                visible: browserDialog.failed
                text: qsTranslate("mb2::desktop::AccountController", "MEGA could not complete the account request.")
                color: theme.accent
                Layout.fillWidth: true
                wrapMode: Text.Wrap
            }
            AppButton {
                colors: theme
                text: qsTr("Cancel")
                Layout.alignment: Qt.AlignRight
                onClicked: browserDialog.close()
            }
        }
    }
    AccountAddressesDialog {
        id: addressList
        colors: theme
        sessions: window.sessions
    }
    ImportAccountsDialog {
        id: importAccounts
        onBackupChosen: file => accountBackup.openBackup(file)
        colors: theme
        book: window.accountBook
        sessions: window.sessions
    }

    function accountsPending() {
        return sessions.some(session => session.needsShutdown);
    }
    property bool startupCheck: false
    property bool startMaximized: false
    property bool tamilInterface: false
    property bool closingAfterWork: false
    readonly property bool dark: preferences.appearance === 1 ||
                                 (preferences.appearance === 0 && transferController.systemDark)
    readonly property real interfaceScale: preferences.zoomPercent / 100
    readonly property real layoutWidth: width / interfaceScale
    readonly property int gutter: layoutWidth < 880 ? 16 : 26

    width: 1100
    height: 720
    minimumWidth: Math.min(Math.ceil(700 * interfaceScale), 1000)
    minimumHeight: Math.min(Math.ceil(530 * interfaceScale), 660)
    font.family: tamilInterface ? "CoronaPoker Sans Tamil"
                 : interfaceFont.status === FontLoader.Ready ? interfaceFont.name : Qt.application.font.family
    font.pixelSize: 16
    color: theme.windowBackground
    title: Qt.application.displayName
    visibility: startupCheck ? Window.Hidden : startMaximized ? Window.Maximized : Window.Windowed

    palette.window: theme.windowBackground
    palette.windowText: theme.text
    palette.base: theme.surface
    palette.text: theme.text
    palette.button: theme.surfaceRaised
    palette.buttonText: theme.text
    palette.highlight: theme.accent
    palette.highlightedText: theme.accentText

    // Qt Basic shares a single attached tooltip across the window. Keep
    // account names, paths and mail subjects as plain text in that popup.
    Component.onCompleted: {
        refreshUploadNames()
        const tip = scaledSurface.ToolTip.toolTip
        tip.contentItem.textFormat = Text.PlainText
        tip.contentItem.color = Qt.binding(() => theme.dark ? "#191c21" : "#ffffff")
        tip.background.color = Qt.binding(() => theme.dark ? "#f1f4fc" : "#272b32")
        tip.background.border.width = 0
        tip.background.radius = 7
        tip.horizontalPadding = 12
        tip.verticalPadding = 8
        tip.font.family = Qt.binding(() => window.font.family)
        tip.font.pixelSize = Qt.binding(() => Math.round(14 * window.interfaceScale))
        tip.width = Qt.binding(() => Math.min(tip.implicitWidth, 410 * window.interfaceScale, window.width - 24))
        tip.x = Qt.binding(() => tip.parent ? (tip.parent.width - tip.width) / 2 : 0)
    }

    FontLoader {
        id: interfaceFont
        source: "assets/AtkinsonHyperlegibleNext.ttf"
    }

    AppTheme {
        id: theme

        dark: window.dark
    }

    // One foreground operation, even when a selection crosses accounts and
    // storage backends. Phase changes must not restart the delay or the popup.
    Dialog {
        id: workDialog
        objectName: "foregroundWork"
        parent: Overlay.overlay
        anchors.centerIn: parent
        z: 900
        width: Math.min(390 * window.interfaceScale, parent.width - 36)
        padding: 20
        modal: true
        focus: true
        closePolicy: Popup.NoAutoClose
        background: Rectangle { radius: 14; color: theme.surface; border.color: theme.line }
        readonly property string operation: window.closingAfterWork || exitPrompt.visible ? "" :
            window.preferences.workLabel.length ? "job" :
            downloadEditor.dlc.busy ? "dlc" : window.publicFolderController.busy ? "folder" : ""
        readonly property bool waiting: operation.length > 0
        property bool cancelling: false
        onOperationChanged: cancelling = false
        onWaitingChanged: {
            if (waiting) workDelay.restart()
            else {
                workDelay.stop()
                close()
            }
        }
        Timer {
            id: workDelay
            interval: 300
            onTriggered: if (workDialog.waiting) workDialog.open()
        }
        function cancelCurrent() {
            if (cancelling || !waiting) return
            cancelling = true
            switch (operation) {
            case "job":
                window.preferences.cancelWork()
                cancelling = false
                break
            case "dlc": downloadEditor.dlc.cancel(); break
            case "folder": window.publicFolderController.cancel(); break
            }
        }
        Shortcut {
            enabled: workDialog.visible && !exitPrompt.visible
            sequences: [ StandardKey.Cancel ]
            onActivated: workDialog.cancelCurrent()
        }
        contentItem: ColumnLayout {
            spacing: 16
            Label {
                Layout.fillWidth: true
                color: theme.text
                font.weight: Font.DemiBold
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                text: workDialog.operation === "job" ? window.preferences.workLabel :
                    workDialog.operation === "folder" ? qsTranslate("PublicFolderPage", "Reading folder…") :
                    qsTr("Reading…")
            }
            ProgressBar {
                objectName: "foregroundProgress"
                Layout.fillWidth: true
                indeterminate: workDialog.visible
            }
            AppButton {
                objectName: "cancelForegroundWork"
                Layout.alignment: Qt.AlignRight
                colors: theme
                text: qsTr("Cancel")
                enabled: !workDialog.cancelling
                onClicked: workDialog.cancelCurrent()
            }
        }
    }

    Label {
        id: copyNotice
        objectName: "copyNotice"
        parent: window.Overlay.overlay
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 32 * window.interfaceScale
        z: 10000
        property string feedback: ""
        visible: copyTimer.running
        width: Math.min(implicitWidth, window.width - 48)
        wrapMode: Text.Wrap
        text: feedback || qsTr("Copied to clipboard")
        textFormat: Text.PlainText
        color: theme.windowBackground
        font.weight: Font.DemiBold
        font.pixelSize: Math.round(15 * window.interfaceScale)
        leftPadding: 18
        rightPadding: 18
        topPadding: 10
        bottomPadding: 10
        background: Rectangle { radius: height / 2; color: theme.text }
        Timer { id: copyTimer; interval: 2000 }
        Connections {
            target: window.preferences
            function onCopied(message) {
                copyNotice.feedback = message
                copyTimer.stop()
                if (window.preferences.copyNotifications) copyTimer.restart()
            }
            function onCopyNotificationsChanged() { if (!window.preferences.copyNotifications) copyTimer.stop() }
        }
    }

    // Completion is coalesced for 450 ms before the actions become pending.
    // Wait through both stages without blocking backups for a held queue.
    readonly property bool automationPending: window.preferences.automation.pending ||
        (completion.armed && (completion.idle || completion.downloadsDone || completion.uploadsDone))

    function idleAfterChecks() {
        const jobs = accountController.uploadQueue
        return !closingAfterWork && !fileTools.busy && !transferController.busy &&
            !transferController.activeCount && !transferController.queuedCount &&
            !jobs.count && !jobs.running && !jobs.restoring && !jobs.inspecting && !jobs.allocating &&
            !accountBook.busy && !accountBook.searching && !accountBook.mailbox.busy &&
            !proxyController.busy && !publicFolderController.busy && !sessions.some(s => s.busy)
    }

    property bool systemShutdown: false
    property bool startingClose: false
    property bool checkingSources: false
    readonly property bool closingProgress: checkingSources || closingAfterWork
    readonly property bool confirmingExit: exitPrompt.visible && !closingProgress

    function hasUnfinishedWork() {
        const jobs = accountController.uploadQueue
        return transferController.activeCount > 0 || transferController.queuedCount > 0 ||
            jobs.count > 0 || jobs.running > 0 || jobs.inspecting || jobs.allocating ||
            publicFolderController.busy || fileTools.busy || accountBook.checks.busy
    }

    function readyToClose() {
        return !accountController.uploadQueue.draining() && !fileTools.draining() && !fileTools.busy && !transferController.busy && !accountBook.checks.cleaning && !window.accountsPending() &&
            !proxyController.busy && !publicFolderController.busy
    }

    onClosing: (event) => {
        if (closingAfterWork) {
            event.accepted = !startingClose && readyToClose()
            return
        }
        if (!systemShutdown && transferController.savingSources() && !confirmingExit) {
            event.accepted = false
            checkingSources = true
            if (!exitPrompt.visible) exitPrompt.open()
            return
        }
        const unfinished = hasUnfinishedWork()
        const needsDecision = accountController.uploadQueue.unsavedWork() || transferController.unsavedWork()
        if (!systemShutdown && (needsDecision || confirmingExit)) {
            event.accepted = false
            if (!exitPrompt.visible) exitPrompt.open()
            return
        }
        if (!unfinished && readyToClose() && !accountController.uploadQueue.draining()) {
            accountBook.checks.cancel()
            return
        }
        event.accepted = false
        stopAndClose()
    }

    Timer {
        interval: 80
        running: window.checkingSources
        repeat: true
        onTriggered: {
            if (window.transferController.savingSources()) return
            window.checkingSources = false
            if (window.accountController.uploadQueue.unsavedWork() || window.transferController.unsavedWork())
                stayButton.forceActiveFocus()
            else window.stopAndClose()
        }
    }

    function stopAndClose() {
        checkingSources = false
        if (closingAfterWork) return
        startingClose = true
        closingAfterWork = true
        if (!exitPrompt.visible && !systemShutdown) exitPrompt.open()
        accountBook.checks.cancel()
        accountController.uploadQueue.stopScheduling()
        fileTools.requestShutdown()
        transferController.requestShutdown()
        for (const session of sessions) session.requestShutdown()
        proxyController.requestShutdown()
        publicFolderController.requestShutdown()
        startingClose = false
        finishClose()
    }

    Timer {
        interval: 100
        running: window.closingAfterWork
        repeat: true
        onTriggered: window.finishClose()
    }
    function finishClose() {
        // Several idle accounts may report shutdown synchronously in the loop above.
        if (closingAfterWork && !startingClose && readyToClose()) Qt.callLater(window.close)
    }

    Dialog {
        id: exitPrompt
        objectName: "exitPrompt"
        parent: Overlay.overlay
        anchors.centerIn: parent
        z: 1000
        width: Math.min(470, parent.width - 36)
        padding: 22
        modal: true
        focus: true
        closePolicy: window.closingProgress ? Popup.NoAutoClose : Popup.CloseOnEscape
        background: Rectangle { radius: 14; color: theme.surface; border.color: theme.line }
        onOpened: if (!window.closingProgress) stayButton.forceActiveFocus()
        contentItem: ColumnLayout {
            spacing: 15
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: theme.text
                font.pixelSize: 20
                font.weight: Font.DemiBold
                objectName: "exitQuestion"
                text: window.closingProgress ? qsTr("Closing…") : qsTr("Exit MegaBasterd2?")
            }
            RowLayout {
                Layout.fillWidth: true
                visible: downCount.amount + upCount.amount > 0
                spacing: 16
                Label {
                    id: downCount
                    objectName: "exitDownloads"
                    readonly property int amount: window.transferController.activeCount + window.transferController.queuedCount
                    text: qsTranslate("QueueView", "Downloads") + "  " + amount
                    font.weight: Font.DemiBold
                    color: theme.download
                    wrapMode: Text.Wrap
                    Layout.fillWidth: true
                }
                Label {
                    id: upCount
                    objectName: "exitUploads"
                    readonly property int amount: window.accountController.uploadQueue.running + window.accountController.uploadQueue.count
                    text: qsTranslate("QueueView", "Uploads") + "  " + amount
                    font.weight: Font.DemiBold
                    color: theme.upload
                    wrapMode: Text.Wrap
                    Layout.fillWidth: true
                }
            }
            Label {
                visible: !window.closingProgress
                text: qsTr("Some transfers could not be saved. Exit anyway?")
                Layout.fillWidth: true
                color: theme.text
                wrapMode: Text.Wrap
            }
            ProgressBar {
                Layout.fillWidth: true
                visible: window.closingProgress
                indeterminate: visible
            }
            RowLayout {
                visible: !window.closingProgress
                Layout.fillWidth: true
                spacing: 8
                Item { Layout.fillWidth: true }
                AppButton {
                    id: stayButton
                    objectName: "cancelExit"
                    colors: theme
                    text: qsTr("Cancel")
                    onClicked: exitPrompt.reject()
                }
                AppButton {
                    objectName: "confirmExit"
                    colors: theme
                    primary: true
                    text: qsTranslate("mb2::desktop::DesktopTray", "Quit")
                    onClicked: window.stopAndClose()
                }
            }
        }
    }

    Dialog {
        id: resetLocal
        objectName: "resetLocalDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(700, window.layoutWidth - 36)
        scale: window.interfaceScale
        padding: 20
        modal: true
        focus: true
        property bool all: false
        readonly property bool safe: window.idleAfterChecks() && !window.hasUnfinishedWork() &&
            !window.preferences.automation.pending && !window.accountBook.checks.cleaning
        function ask(full) { all = full; confirmation.clear(); open() }
        onClosed: confirmation.clear()
        onOpened: confirmation.forceActiveFocus()
        background: Rectangle { radius: 14; color: theme.surface; border.color: theme.line }
        contentItem: ColumnLayout {
            spacing: 14
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: resetLocal.all ? resetAll.text : qsTranslate("AccountSecurity", "Remove all local accounts")
                font.pixelSize: 20
                font.weight: Font.DemiBold
                color: theme.text
            }
            DialogParagraph {
                Layout.fillWidth: true
                color: theme.text
                wrapMode: Text.Wrap
                message: qsTranslate("AccountSecurity", "The app will close and remove local accounts, sessions and cache.")
                    + (resetLocal.all ? "\n" + qsTranslate("AccountSecurity", "History, settings and proxies will also be deleted.") : "")
                    + "\n" + qsTranslate("AccountList", "Saved passwords for these accounts will also be removed. Files in MEGA will be kept.")
            }
            DialogParagraph {
                Layout.fillWidth: true
                color: theme.muted
                wrapMode: Text.Wrap
                message: qsTranslate("AccountSecurity", "Type MegaBasterd2 to confirm.")
            }
            AppTextField {
                id: confirmation
                objectName: "resetLocalText"
                Layout.fillWidth: true
                colors: theme
                placeholderText: "MegaBasterd2"
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                AppButton {
                    colors: theme
                    text: qsTranslate("AccountList", "Cancel")
                    onClicked: resetLocal.close()
                }
                AppButton {
                    objectName: "resetLocalConfirm"
                    colors: theme
                    primary: true
                    text: qsTranslate("AccountList", "Remove")
                    enabled: resetLocal.safe && !window.automationPending && confirmation.text === "MegaBasterd2"
                    onClicked: {
                        if (!resetLocal.safe || window.automationPending || !window.preferences.requestProfileReset(resetLocal.all, confirmation.text)) return
                        resetLocal.close()
                        window.stopAndClose()
                    }
                }
            }
        }
    }

    Dialog {
        id: restoreDialog
        objectName: "restoreDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(700, window.layoutWidth - 36)
        scale: window.interfaceScale
        padding: 20
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape
        background: Rectangle { radius: 14; color: theme.surface; border.color: theme.line }
        onOpened: cancelRestore.forceActiveFocus()
        property bool proxyOnly: false
        function ask(smart) {
            proxyOnly = smart
            open()
        }
        onAccepted: {
            if (proxyOnly) window.preferences.restoreSmartProxyDefaults(window.proxyController)
            else window.preferences.restoreGeneralDefaults()
        }
        contentItem: ColumnLayout {
            spacing: 18
            Label {
                Layout.fillWidth: true
                color: theme.text
                wrapMode: Text.Wrap
                text: qsTr("Restore defaults") + "?"
                font.pixelSize: 20
                font.weight: Font.DemiBold
            }
            Label {
                Layout.fillWidth: true
                color: theme.text
                wrapMode: Text.Wrap
                text: restoreDialog.proxyOnly ? "SmartProxy" :
                      [qsTr("General"), qsTranslate("QueueView", "Downloads"), qsTranslate("QueueView", "Uploads")].join(" / ")
            }
            DialogParagraph {
                color: theme.muted
                visible: !restoreDialog.proxyOnly
                message: qsTr("Accounts, history, queues, SmartProxy and automation will be kept.")
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                AppButton {
                    id: cancelRestore
                    colors: theme
                    text: qsTr("Cancel")
                    onClicked: restoreDialog.reject()
                }
                AppButton {
                    objectName: "confirmRestoreDefaults"
                    colors: theme
                    primary: true
                    text: qsTr("Restore defaults")
                    Layout.maximumWidth: restoreDialog.availableWidth - cancelRestore.implicitWidth - 10
                    enabled: !restoreDialog.proxyOnly || window.proxyController.canEdit
                    onClicked: restoreDialog.accept()
                }
            }
        }
    }

    Dialog {
        id: confirmHistory
        objectName: "confirmClearHistory"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(700, window.layoutWidth - 36)
        scale: window.interfaceScale
        padding: 20
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape
        background: Rectangle { radius: 14; color: theme.surface; border.color: theme.line }
        onOpened: keepHistory.forceActiveFocus()
        property string downloadId: ""
        property string downloadName: ""
        function request(id, name) {
            downloadId = id
            downloadName = name
            open()
        }
        onAccepted: {
            if (downloadId) window.transferController.removeHistoryById(downloadId)
            else window.transferController.clearHistory()
        }
        contentItem: ColumnLayout {
            spacing: 14
            Label {
                Layout.fillWidth: true
                font.bold: true
                color: theme.text
                textFormat: Text.PlainText
                elide: Text.ElideMiddle
                text: confirmHistory.downloadId ? confirmHistory.downloadName : qsTr("Clear history")
            }
            DialogParagraph {
                Layout.fillWidth: true
                color: theme.text
                wrapMode: Text.Wrap
                message: confirmHistory.downloadId
                      ? qsTr("The saved link and downloaded blocks for this download will be removed.")
                      : qsTr("Saved download links and blocks from unfinished downloads will be removed. Ongoing transfers and completed files will be kept.")
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                AppButton {
                    id: keepHistory
                    colors: theme
                    text: qsTr("Cancel")
                    onClicked: confirmHistory.reject()
                }
                AppButton {
                    objectName: "acceptClearHistory"
                    colors: theme
                    primary: true
                    text: confirmHistory.downloadId ? qsTranslate("TransferList", "Remove from history") : qsTr("Clear history")
                    onClicked: confirmHistory.accept()
                }
            }
        }
    }

    ActionMenu {
        id: resultMenu
        objectName: "uploadResultActions"
        parent: scaledSurface
        padding: 5
        widthLimit: window.layoutWidth - 20
        background: Rectangle { radius: 9; color: theme.surface; border.color: theme.line }
        property var target: ({})
        function show(destination, anchor, x, y) {
            target = destination
            const point = anchor.mapToItem(scaledSurface, x, y)
            popup(scaledSurface, point.x, point.y)
        }
        function copyLink() {
            if (!window.transferController.copyResultLink(target.id))
                window.accountBook.copyUploadLink(target, window.sessions)
        }
        function locate() {
            const row = window.accountBook.uploadAccount(target, window.sessions)
            if (row < 0) {
                missingUpload.open()
                return
            }
            window.selectedAccount = row
            window.page = 2
            accountList.reveal()
            if (target.node && !target.deletedFromMega) doctorTree.revealUpload(target.node)
        }
        ActionChoice {
            symbol: resultMenu.target.node && !resultMenu.target.deletedFromMega ? "folder" : "accounts"
            objectName: "showUploadedItem"
            colors: theme
            text: resultMenu.target.node && !resultMenu.target.deletedFromMega ? qsTranslate("SavedFilesDialog", "Show in tree") + " / MegaDoctor"
                                         : qsTranslate("QueueView", "Show account")
            onTriggered: resultMenu.locate()
        }
        ActionChoice {
            symbol: "link"
            objectName: "copyUploadedItem"
            colors: theme
            visible: !!resultMenu.target.node && !resultMenu.target.deletedFromMega
            enabled: visible
            text: qsTranslate("AccountPage", "Copy public link")
            onTriggered: resultMenu.copyLink()
        }
        ActionChoice {
            symbol: "info"
            objectName: "copyUploadVideo"
            colors: theme
            visible: !!resultMenu.target.video
            enabled: visible
            text: qsTranslate("EditMenu", "Copy") + " / " + qsTranslate("VideoDetails", "Video metadata")
            onTriggered: window.transferController.copyResultVideo(resultMenu.target.id)
        }
        ActionChoice {
            symbol: "mail"
            objectName: "historyCopyUploadEmail"
            colors: theme
            text: qsTranslate("QueueView", "Copy email address")
            enabled: !!(resultMenu.target.email || window.uploadNames[resultMenu.target.key])
            onTriggered: window.transferController.copyResultEmail(resultMenu.target.email || window.uploadNames[resultMenu.target.key])
        }
        ActionChoice {
            symbol: "clear"
            objectName: "deleteUploadedItem"
            colors: theme
            visible: !!resultMenu.target.node && !!resultMenu.target.key && !resultMenu.target.deletedFromMega
            enabled: visible
            text: qsTr("Delete from MEGA")
            onTriggered: window.accountBook.requestUploadDeletion(resultMenu.target, window.sessions)
        }
    }

    Connections {
        target: window.accountBook
        function onSearchFinished() { window.preferences.automation.searchFinished() }
        function onUploadLinkProblem(message) {
            copyNotice.feedback = message
            copyTimer.restart()
        }
        function onUploadDeletionReady(email, name, folder) {
            deleteUpload.email = email
            deleteUpload.name = name
            deleteUpload.folder = folder
            deleteUpload.open()
        }
        function onUploadLinkPrivate(name) {
            publishUpload.name = name
            publishUpload.open()
        }
    }

    Dialog {
        id: publishUpload
        objectName: "publishUpload"
        property string name
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(700, window.layoutWidth - 36)
        scale: window.interfaceScale
        padding: 20
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape
        background: Rectangle { radius: 14; color: theme.surface; border.color: theme.line }
        onAccepted: window.accountBook.confirmUploadLink(true)
        onRejected: window.accountBook.confirmUploadLink(false)
        onOpened: declinePublication.forceActiveFocus()
        contentItem: ColumnLayout {
            spacing: 14
            Label {
                Layout.fillWidth: true
                color: theme.text
                font.weight: Font.DemiBold
                text: qsTranslate("AccountPage", "Create public link")
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                color: theme.text
                textFormat: Text.PlainText
                text: publishUpload.name
                elide: Text.ElideMiddle
            }
            Label {
                Layout.fillWidth: true
                color: theme.attention
                wrapMode: Text.Wrap
                text: qsTranslate("AccountPage", "Anyone with a link can access the corresponding file or folder.")
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                AppButton {
                    id: declinePublication
                    colors: theme
                    text: qsTr("Cancel")
                    onClicked: publishUpload.reject()
                }
                AppButton {
                    colors: theme
                    text: qsTranslate("LinkConfirmation", "Create and copy")
                    primary: true
                    onClicked: publishUpload.accept()
                }
            }
        }
    }

    Dialog {
        id: deleteUpload
        objectName: "deleteUpload"
        property string name
        property string email
        property bool folder
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(700, window.layoutWidth - 36)
        scale: window.interfaceScale
        padding: 20
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape
        background: Rectangle { radius: 14; color: theme.surface; border.color: theme.line }
        onAccepted: window.accountBook.confirmUploadDeletion(true)
        onRejected: window.accountBook.confirmUploadDeletion(false)
        onOpened: declineDeletion.forceActiveFocus()
        contentItem: ColumnLayout {
            spacing: 14
            Label {
                Layout.fillWidth: true
                color: theme.text
                font.weight: Font.DemiBold
                text: qsTr("Delete from MEGA")
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                color: theme.text
                textFormat: Text.PlainText
                text: deleteUpload.email + "\n" + deleteUpload.name
                wrapMode: Text.WrapAnywhere
            }
            Label {
                Layout.fillWidth: true
                color: theme.attention
                wrapMode: Text.Wrap
                text: (deleteUpload.folder ? qsTr("This will delete the folder and all its contents.") + "\n" : "") +
                      qsTranslate("DoctorTree", "This cannot be undone. Confirm permanent deletion.")
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                AppButton {
                    id: declineDeletion
                    colors: theme
                    text: qsTr("Cancel")
                    onClicked: deleteUpload.reject()
                }
                AppButton {
                    colors: theme
                    text: qsTr("Delete from MEGA")
                    objectName: "confirmDeleteUpload"
                    onClicked: deleteUpload.accept()
                }
            }
        }
    }

    Dialog {
        id: missingUpload
        objectName: "uploadUnavailable"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(700, window.layoutWidth - 32)
        scale: window.interfaceScale
        modal: true
        padding: 20
        focus: true
        background: Rectangle { radius: 14; color: theme.surface; border.color: theme.line }
        contentItem: ColumnLayout {
            spacing: 16
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: theme.text
                text: qsTranslate("DoctorNodeDialog", "This selection is no longer available. Refresh the account.")
            }
            AppButton {
                Layout.alignment: Qt.AlignRight
                text: qsTranslate("QueueView", "Cancel")
                colors: theme
                onClicked: missingUpload.close()
            }
        }
    }

    Dialog {
        id: recoveryError
        objectName: "recoveryError"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(540, window.layoutWidth - 32)
        scale: window.interfaceScale
        modal: false
        closePolicy: Popup.NoAutoClose
        padding: 20
        property var pending: []
        function report(model, key, file, reason) {
            pending = pending.concat([{ model, key, file, reason }])
            if (!visible && !window.closingAfterWork) open()
        }
        background: Rectangle { radius: 14; color: theme.surface; border.color: theme.line }
        contentItem: ColumnLayout {
            spacing: 14
            Label {
                Layout.fillWidth: true
                color: theme.accent
                font.bold: true
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                text: recoveryError.pending.length ? recoveryError.pending[0].reason : ""
            }
            Label {
                Layout.fillWidth: true
                color: theme.text
                textFormat: Text.PlainText
                wrapMode: Text.WrapAnywhere
                text: recoveryError.pending.length ? recoveryError.pending[0].file : ""
                visible: text.length > 0
            }
            AppButton {
                objectName: "acceptRecoveryError"
                colors: theme
                Layout.alignment: Qt.AlignRight
                text: recoveryError.pending.length && recoveryError.pending[0].key.length ?
                      qsTr("Clear temporary files") : qsTranslate("AboutDialog", "Close")
                onClicked: {
                    const item = recoveryError.pending[0]
                    if (item.key.length) item.model.discardFailure(item.key)
                    recoveryError.pending = recoveryError.pending.slice(1)
                    if (!recoveryError.pending.length) recoveryError.close()
                }
            }
        }
    }

    Dialog {
        id: checksumWarning
        objectName: "checksumWarning"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(700, window.layoutWidth - 32)
        scale: window.interfaceScale
        modal: true
        focus: true
        padding: 20
        onClosed: checksumFiles.clear()
        background: Rectangle { radius: 14; color: theme.surface; border.color: theme.line }
        contentItem: ColumnLayout {
            spacing: 14
            DialogParagraph {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                objectName: "checksumWarningText"
                color: theme.accent
                font.bold: true
                message: qsTranslate("mb2::desktop::FileTools", "SHA-1 verification failed. The merged file, the parts and the .sha1 file have been kept.")
            }
            ListView {
                id: checksumsView
                model: ListModel { id: checksumFiles }
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(160, contentHeight)
                clip: true
                ScrollBar.vertical: ScrollBar { policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
                delegate: Label {
                    required property string failedFile
                    width: checksumsView.width - 14
                    text: failedFile
                    textFormat: Text.PlainText
                    color: theme.text
                    wrapMode: Text.WrapAnywhere
                    bottomPadding: 4
                }
            }
            AppButton {
                Layout.alignment: Qt.AlignRight
                text: qsTranslate("AboutDialog", "Close")
                colors: theme
                onClicked: checksumWarning.close()
            }
        }
    }
    Connections {
        target: window.fileTools
        function onRecoveryFailed(id, name, reason) { recoveryError.report(window.fileTools, id, name, reason) }
        function onChecksumMismatch(fileName) {
            checksumFiles.append({ failedFile: fileName })
            if (!checksumWarning.visible) checksumWarning.open()
        }
        function onChanged() {
            if (!window.fileTools.busy) {
                window.finishClose()
                if (window.fileTools.automaticFile && !window.fileTools.checksumFailed && window.fileTools.progress === 100)
                    mergedNotice.restart()
            } else mergedNotice.stop()
        }
        function onAutomaticFailed() { completion.successful = false }
    }
    Timer {
        id: mergedNotice
        interval: 8000
        onTriggered: if (!window.fileTools.busy && window.fileTools.automaticFile) window.fileTools.reset()
    }
    Connections {
        target: window.preferences
        function onAutoMergeChanged() { if (!window.preferences.autoMerge) window.fileTools.stopAutomatic() }
        function onDeleteJoinedPartsChanged() {
            if (!window.preferences.deleteJoinedParts) window.fileTools.keepAutomaticParts()
        }
    }

    // Coalesce nearby finishes. Either queue can drain first, but only a
    // successful, fully idle batch may request application exit.
    Timer {
        id: completion
        property bool downloadFailed: false
        property bool uploadFailed: false
        property bool armed: false
        property bool successful: true
        property bool downloads: false
        property bool uploads: false
        readonly property var jobs: window.accountController.uploadQueue
        readonly property bool downloadsDone: downloads && !window.transferController.busy &&
            !window.transferController.queuedCount && !window.publicFolderController.busy && !window.fileTools.busy
        readonly property bool uploadsDone: uploads && !jobs.count && !jobs.running &&
            !jobs.restoring && !jobs.inspecting && !jobs.allocating
        readonly property bool idle: !window.hasUnfinishedWork() && !window.transferController.busy && !jobs.restoring
        interval: 450
        repeat: true
        running: armed && !window.closingAfterWork && (idle || downloadsDone || uploadsDone)
        onTriggered: {
            const notify = window.preferences.transferNotifications
            const down = downloadsDone
            const up = uploadsDone
            const actions = window.preferences.automation
            actions.drained(down, up, idle, successful)
            // Let the final command start and the webhook finish before auto-exit.
            if (idle && successful && window.preferences.exitAfterTransfers && actions.pending) return
            const downError = down && downloadFailed
            const upError = up && uploadFailed
            if (down) { downloads = false; downloadFailed = false }
            if (up) { uploads = false; uploadFailed = false }
            if (!idle) {
                if (notify && (down || up)) window.transferController.transfersFinished(false, down, up, downError, upError)
                return
            }
            const clean = successful
            armed = false
            successful = true
            let quit = clean && window.preferences.exitAfterTransfers && window.idleAfterChecks() &&
                !window.confirmingExit && !window.accountBook.checks.busy && !linkField.text.trim().length &&
                !window.publicFolderController.opened && !window.publicFolderController.cacheChoice
            if (quit && window.Overlay.overlay) {
                for (const child of window.Overlay.overlay.children)
                    if (child !== copyNotice && child.visible) { quit = false; break }
            }
            window.transferController.transfersFinished(quit, notify && down, notify && up, downError, upError)
        }
    }

    Connections {
        target: window.transferController
        function onPartsReady(path, receipts) {
            if (window.preferences.autoMerge && !window.closingAfterWork)
                window.fileTools.queueMerge(path, receipts, window.preferences.deleteJoinedParts)
        }
        function onTransfersRecorded(successful, downloads, uploads, downloadFailed, uploadFailed) {
            completion.downloadFailed = completion.downloadFailed || downloadFailed
            completion.uploadFailed = completion.uploadFailed || uploadFailed
            completion.downloads = completion.downloads || downloads
            completion.uploads = completion.uploads || uploads
            completion.successful = completion.successful && successful
            completion.armed = true
        }
        function onShutdownReady() { window.finishClose(); }
        function onOriginalLinkReady(name, link) {
            if (window.page !== 1) return
            historySource.title = name
            originalLink.text = link
            historySource.open()
        }
        function onPasswordRequested(id, name, incorrect) {
            if (unlock.visible) return
            unlock.jobId = id
            unlock.fileName = name
            unlock.incorrect = incorrect
            unlock.open()
        }
    }

    Connections {
        target: window.accountBook.checks
        function onReviewFinished() { window.preferences.automation.checksFinished() }
        function onCompleted() {
            accountList.finishChecks()
            if (window.accountBook.checks.total === 1 && window.accountBook.checks.successful) {
                const row = window.sessions.indexOf(window.accountBook.checks.accountAt(0))
                if (row >= 0) window.selectedAccount = row
            }
        }
        function onChanged() { if (window.closingAfterWork) window.finishClose() }
    }

    Connections {
        target: window.accountController
        function onUploadOwnersChanged() { Qt.callLater(window.refreshUploadNames) }
        function onShutdownReady() { window.finishClose(); }
    }

    Connections {
        target: window.proxyController
        function onBusyChanged() { window.finishClose(); }
    }

    Connections {
        target: window.publicFolderController
        function onStateChanged() { window.finishClose(); }
    }

    Connections {
        target: window.accountController.uploadQueue
        function onRecoveryFailed(id, name, reason) { recoveryError.report(window.accountController.uploadQueue, id, name, reason) }
        function onRestored() {
            if (window.page === 0 && !downloadEditor.visible && !linkField.text.length) transferTabs.currentIndex = 1
        }
        function onBatchAdded() {
            transferTabs.currentIndex = 1
            if (window.page === 2) window.page = 0
        }
    }

    Dialog {
        id: historySource
        objectName: "historySource"
        anchors.centerIn: Overlay.overlay
        width: Math.min(640, Overlay.overlay.width - 36)
        modal: true
        focus: true
        padding: 18
        onClosed: { originalLink.clear(); title = "" }
        background: Rectangle { radius: 14; color: theme.surface; border.color: theme.line }
        header: Label {
            text: historySource.title
            textFormat: Text.PlainText
            elide: Text.ElideMiddle
            font.weight: Font.DemiBold
            color: theme.text
            leftPadding: 18
            rightPadding: 18
            topPadding: 18
        }
        contentItem: ColumnLayout {
            spacing: 12
            AppTextScroll {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(168, Math.max(92, originalLink.contentHeight + 20))
                AppTextArea {
                    id: originalLink
                    objectName: "historyOriginalLink"
                    colors: theme
                    readOnly: true
                    selectByMouse: true
                    wrapMode: Text.WrapAnywhere
                    textFormat: TextEdit.PlainText
                    Accessible.name: qsTr("View original link")
                }
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                AppButton { colors: theme; text: qsTranslate("AboutDialog", "Close"); onClicked: historySource.close() }
                AppButton {
                    objectName: "historyCopyLink"
                    colors: theme
                    primary: true
                    symbol: "copy"
                    text: qsTranslate("QueueView", "Copy original link")
                    onClicked: {
                        window.transferController.copyText(originalLink.text)
                        historySource.close()
                    }
                }
            }
        }
    }


    function openDownload() {
        window.page = 0
        transferTabs.currentIndex = 0
        if (!downloadEditor.visible) downloadEditor.open()
        linkField.forceActiveFocus()
    }

    function insertClipboard() {
        const existing = new Set(window.preferences.linksIn(linkField.text))
        const extra = window.preferences.takeDetected().split("\n").filter(value => value && !existing.has(value))
        if (extra.length) linkField.append(extra.join("\n"))
        linkField.forceActiveFocus()
    }

    Dialog {
        id: downloadEditor
        objectName: "downloadEditor"
        readonly property var dlc: window.preferences.dlc
        readonly property bool reading: dlc.busy || window.publicFolderController.busy
        property int dlcError: 0

        function requestDlc(files) {
            if (reading || consentDlc.visible) return
            if (!visible) window.openDownload()
            consentDlc.files = files
            consentDlc.open()
        }
        Connections {
            target: downloadEditor.dlc
            function onReady(draft) {
                linkField.text = draft
                linkField.forceActiveFocus()
                linkField.cursorPosition = linkField.length
            }
            function onFailed(serviceUnavailable) {
                downloadEditor.dlcError = serviceUnavailable ? 2 : 1
                linkField.forceActiveFocus()
            }
        }
        parent: Overlay.overlay
        transformOrigin: Popup.TopLeft
        // Track the requested rectangle in unscaled coordinates. Clamping to a
        // smaller window must not discard the user's preferred size.
        property rect requested: Qt.rect(-1, -1, 0, 0)
        readonly property real inset: 12
        readonly property real rightLimit: window.layoutWidth - inset
        readonly property real bottomLimit: window.height / scale - inset
        readonly property real minWidth: Math.min(520, rightLimit - inset)
        readonly property real minHeight: Math.min(bottomLimit - inset, Math.ceil(implicitHeight -
            linkScroll.Layout.preferredHeight + linkScroll.Layout.minimumHeight))
        x: Math.round(scale * (requested.x >= 0
            ? Math.max(inset, Math.min(requested.x, rightLimit - width)) : (window.layoutWidth - width) / 2))
        y: Math.round(scale * (requested.y >= 0
            ? Math.max(inset, Math.min(requested.y, bottomLimit - height)) : (window.height / scale - height) / 2))
        modal: true
        focus: true
        padding: 18
        closePolicy: downloadEditor.dlc.busy ? Popup.NoAutoClose : Popup.CloseOnEscape
        Shortcut {
            sequence: "Escape"
            enabled: downloadEditor.visible && downloadEditor.dlc.busy && !workDialog.visible
            onActivated: downloadEditor.dlc.cancel()
        }
        font.family: window.font.family
        font.pixelSize: 16
        scale: window.interfaceScale
        width: Math.min(rightLimit - inset, requested.width > 0 ? Math.max(minWidth, requested.width) : 740)
        height: Math.min(bottomLimit - inset, requested.height > 0 ? Math.max(minHeight, requested.height) : implicitHeight)
        onOpened: linkField.forceActiveFocus()
        onRejected: {
            if (window.publicFolderController.busy) window.publicFolderController.cancel()
            downloadEditor.dlc.cancel()
            downloadEditor.dlcError = 0
            linkField.clear()
            window.batchProxyOverride = null
            window.batchAccountOverride = null
            batchDirectory.reset()
        }
        background: Rectangle {
            radius: 13
            color: theme.surface
            border.color: dropLinks.containsDrag ? theme.accent : theme.controlLine
            border.width: dropLinks.containsDrag ? 2 : 1
            Repeater {
                model: [Qt.LeftEdge, Qt.TopEdge, Qt.RightEdge, Qt.BottomEdge,
                        Qt.LeftEdge | Qt.TopEdge, Qt.RightEdge | Qt.TopEdge,
                        Qt.LeftEdge | Qt.BottomEdge, Qt.RightEdge | Qt.BottomEdge]
                delegate: MouseArea {
                    required property int modelData
                    readonly property int dx: modelData & Qt.LeftEdge ? -1 : modelData & Qt.RightEdge ? 1 : 0
                    readonly property int dy: modelData & Qt.TopEdge ? -1 : modelData & Qt.BottomEdge ? 1 : 0
                    width: !dx ? parent.width - 36 : dy ? 18 : 8
                    height: !dy ? parent.height - 36 : dx ? 18 : 8
                    x: dx > 0 ? parent.width - width : dx < 0 ? 0 : 18
                    y: dy > 0 ? parent.height - height : dy < 0 ? 0 : 18
                    cursorShape: !dx ? Qt.SizeVerCursor : !dy ? Qt.SizeHorCursor :
                                 dx === dy ? Qt.SizeFDiagCursor : Qt.SizeBDiagCursor
                    preventStealing: true
                    property point start
                    property rect initial
                    onPressed: mouse => {
                        start = mapToItem(null, mouse.x, mouse.y)
                        initial = Qt.rect(downloadEditor.x / downloadEditor.scale, downloadEditor.y / downloadEditor.scale,
                                          downloadEditor.width, downloadEditor.height)
                    }
                    onPositionChanged: mouse => {
                        if (!pressed) return
                        const p = mapToItem(null, mouse.x, mouse.y)
                        const deltaX = (p.x - start.x) / downloadEditor.scale
                        const deltaY = (p.y - start.y) / downloadEditor.scale
                        const maxW = dx < 0 ? initial.x + initial.width - downloadEditor.inset : downloadEditor.rightLimit - initial.x
                        const maxH = dy < 0 ? initial.y + initial.height - downloadEditor.inset : downloadEditor.bottomLimit - initial.y
                        const w = Math.max(downloadEditor.minWidth, Math.min(maxW, initial.width + dx * deltaX))
                        const h = Math.max(downloadEditor.minHeight, Math.min(maxH, initial.height + dy * deltaY))
                        downloadEditor.requested = Qt.rect(initial.x + (dx < 0 ? initial.width - w : 0),
                            initial.y + (dy < 0 ? initial.height - h : 0), w, h)
                    }
                }
            }
            Repeater {
                model: 3
                delegate: Rectangle {
                    required property int index
                    width: 16 - index * 5
                    height: 2
                    x: parent.width - 12 + index * 2 - width / 2
                    y: parent.height - 13 + index * 2
                    rotation: -45
                    radius: 1
                    color: theme.muted
                }
            }
        }
        contentItem: ColumnLayout {
            spacing: 12
            RowLayout {
                Layout.fillWidth: true
                Label {
                    Layout.fillWidth: true
                    text: qsTr("New download")
                    DialogMoveArea {
                        objectName: "downloadMoveArea"
                        dialog: downloadEditor
                        onMoved: (left, top) => {
                            const d = downloadEditor
                            d.requested = Qt.rect(Math.max(d.inset, Math.min(left, d.rightLimit - d.width)),
                                                  Math.max(d.inset, Math.min(top, d.bottomLimit - d.height)),
                                                  d.requested.width, d.requested.height)
                        }
                    }
                    elide: Text.ElideRight
                    font.pixelSize: 22
                    font.weight: Font.DemiBold
                    color: theme.text
                }
                Label {
                    objectName: "downloadLinkCount"
                    text: downloadEditor.reading || linkTimer.running ? qsTr("Reading…")
                        : linkField.detected === 1 ? qsTr("1 link") : qsTr("%1 links").arg(linkField.detected)
                    font.pixelSize: 14
                    color: linkField.detected ? theme.download : theme.muted
                }
                AppButton {
                    objectName: "pickDlc"
                    text: "DLC…"
                    symbol: "folder"
                    helpText: qsTr("Open DLC")
                    Accessible.name: helpText
                    implicitHeight: 34
                    colors: theme
                    enabled: !downloadEditor.reading
                    onClicked: dlcPicker.open()
                }
            }
            AppTextScroll {
                id: linkScroll
                Layout.fillWidth: true
                objectName: "linkViewport"
                ScrollBar.vertical.topPadding: 6
                ScrollBar.vertical.bottomPadding: 6
                ScrollBar.vertical.rightPadding: 4
                readonly property real usableHeight: window.height / window.interfaceScale
                readonly property int rows: usableHeight < 515 ? 5 : 8
                readonly property int maxRows: Math.max(rows, Math.min(12, Math.floor((usableHeight - 290) / lineMetrics.lineSpacing)))
                FontMetrics { id: lineMetrics; font: linkField.font }
                Layout.minimumHeight: 78
                Layout.fillHeight: true
                Layout.preferredHeight: 20 + Math.ceil(Math.max(rows * lineMetrics.lineSpacing,
                    Math.min(maxRows * lineMetrics.lineSpacing, linkField.contentHeight)))
                background: Rectangle {
                    radius: 9
                    color: theme.input
                    border.color: dropLinks.containsDrag || linkField.activeFocus ? theme.accent : theme.controlLine
                    border.width: linkField.activeFocus ? 2 : 1
                }
                AppTextArea {
                    id: linkField
                    readOnly: downloadEditor.reading
                    colors: theme
                    objectName: "publicFileLink"
                    font.family: window.font.family
                    font.pixelSize: 16
                    background: null
                    placeholderText: qsTr("Paste MEGA or MegaCrypter links, or text containing them")
                    property var extracted: []
                    readonly property int detected: extracted.length
                    readonly property var permissions: window.streaming && window.streaming.sidDomains || []
                    readonly property bool withCrypter: permissions !== undefined && extracted.some(link => !window.transferController.usesDownloadAccount(link))
                    readonly property bool withMega: permissions !== undefined && extracted.some(link => window.transferController.usesDownloadAccount(link))
                    onTextChanged: {
                        downloadEditor.dlcError = 0
                        window.transferController.clearLinkError()
                        if (!text.length && !window.publicFolderController.busy) batchDirectory.reset()
                        if (text.length <= 4096) {
                            linkTimer.stop()
                            extracted = text.length ? window.preferences.linksIn(text) : []
                        } else {
                            extracted = []
                            linkTimer.restart()
                        }
                    }
                    Timer {
                        id: linkTimer
                        interval: 180
                        onTriggered: linkField.extracted = window.preferences.linksIn(linkField.text)
                    }
                    leftPadding: 12
                    rightPadding: 12 + linkScroll.ScrollBar.vertical.implicitWidth
                    onSubmitted: window.chooseDestination()
                }
            }

            Label {
                Layout.fillWidth: true
                visible: text.length > 0
                objectName: "downloadLinkError"
                text: downloadEditor.dlcError === 2 ? qsTr("The DLC service did not return a key. Try again later.")
                    : downloadEditor.dlcError === 1 ? qsTr("Cannot read the DLC or find supported links.")
                    : window.transferController.message
                textFormat: Text.PlainText
                maximumLineCount: 2
                elide: Text.ElideRight
                wrapMode: Text.Wrap
                color: theme.attention
                ToolTip.visible: truncated && errorHover.hovered
                ToolTip.text: text
                HoverHandler { id: errorHover }
            }
            RowLayout {
                Layout.fillWidth: true
                visible: window.preferences.detectedCount > 0 && !downloadEditor.reading
                Label {
                    Layout.fillWidth: true
                    text: qsTr("Clipboard links (%1)").arg(window.preferences.detectedCount)
                    color: theme.download
                    elide: Text.ElideRight
                }
                AppButton {
                    objectName: "dismissClipboard"
                    colors: theme
                    text: qsTr("Dismiss")
                    implicitHeight: 34
                    onClicked: window.preferences.takeDetected()
                }
                AppButton {
                    objectName: "takeClipboard"
                    colors: theme
                    text: qsTr("Insert links")
                    implicitHeight: 34
                    onClicked: window.insertClipboard()
                }
            }
            DownloadAccountPicker {
                id: batchPicker
                batch: true
                enabled: !downloadEditor.reading
                visible: (window.downloadAccounts.length > 0 || window.batchAccountKey.length > 0)
                         && (!linkField.detected || linkField.withMega)
            }
            DownloadOptions {
                prefix: "download"
                directoryWidth: downloadActions.implicitWidth
                colors: theme
                proxies: window.proxyController
                busy: downloadEditor.reading
                batchProxy: window.batchProxy
                allowProxy: window.allowBatchProxy
                crypterOnly: window.onlyCrypterUsesProxy
                directory: batchDirectory
                onProxyToggled: checked => window.batchProxyOverride = checked
            }
            RowLayout {
                id: downloadActions
                Layout.alignment: Qt.AlignRight
                spacing: 6
                AppButton {
                    objectName: "cancelDownloadDraft"
                    colors: theme
                    text: qsTr("Cancel")
                    onClicked: {
                        if (downloadEditor.dlc.busy) downloadEditor.dlc.cancel()
                        else if (window.publicFolderController.busy) window.publicFolderController.cancel()
                        else downloadEditor.reject()
                    }
                }
                AppButton {
                    objectName: "chooseDestination"
                    colors: theme
                    primary: true
                    text: downloadEditor.dlc.hasInline(linkField.text) ? qsTr("Open DLC") : qsTr("Add")
                    enabled: !downloadEditor.reading && window.transferController.canQueue && linkField.text.trim().length > 0
                             && !(linkField.withMega && batchPicker.missing)
                    helpText: text + " (Ctrl+Enter)"
                    onClicked: window.chooseDestination()
                }
            }
            DropArea {
                id: dropLinks
                parent: downloadEditor.background
                anchors.fill: parent
                enabled: !downloadEditor.reading
                onEntered: event => event.accepted = (event.hasUrls && downloadEditor.dlc.acceptsFiles(event.urls))
                                                      || window.droppedLink(event).length > 0
                onDropped: function(event) {
                    if (event.hasUrls && downloadEditor.dlc.acceptsFiles(event.urls)) {
                        downloadEditor.requestDlc(event.urls)
                        event.acceptProposedAction()
                        return
                    }
                    const value = window.droppedLink(event)
                    if (!value) return
                    linkField.append(value)
                    linkField.forceActiveFocus()
                    event.acceptProposedAction()
                }
            }
        }
    }

    FileDialog {
        id: translationPicker
        objectName: "translationPicker"
        title: qsTr("Load translation")
        fileMode: FileDialog.OpenFile
        nameFilters: ["Qt (*.qm *.QM)"]
        onAccepted: translationRow.failed = !window.preferences.loadTranslation(selectedFile)
    }

    FileDialog {
        id: dlcPicker
        title: qsTr("Open DLC")
        fileMode: FileDialog.OpenFiles
        nameFilters: ["DLC (*.dlc *.DLC)"]
        onAccepted: downloadEditor.requestDlc(selectedFiles)
    }

    Dialog {
        id: consentDlc
        objectName: "consentDlc"
        property var files: []
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(700, window.layoutWidth - 36)
        scale: window.interfaceScale
        padding: 20
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape
        background: Rectangle { radius: 14; color: theme.surface; border.color: theme.line }
        onOpened: cancelDlc.forceActiveFocus()
        onAccepted: {
            downloadEditor.dlcError = 0
            window.transferController.clearLinkError()
            downloadEditor.dlc.start(files, linkField.text)
            files = []
        }
        onRejected: files = []
        contentItem: ColumnLayout {
            spacing: 16
            Label {
                Layout.fillWidth: true
                color: theme.text
                wrapMode: Text.Wrap
                text: qsTr("Send only the DLC identifier to JDownloader to get the key? You can review the links before adding them.")
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                AppButton {
                    id: cancelDlc
                    objectName: "cancelDlc"
                    colors: theme
                    text: qsTr("Cancel")
                    onClicked: consentDlc.reject()
                }
                AppButton {
                    objectName: "openDlc"
                    colors: theme
                    text: qsTr("Open DLC")
                    primary: true
                    onClicked: consentDlc.accept()
                }
            }
        }
    }

    function chooseDestination() {
        if (downloadEditor.reading || !transferController.canQueue || !linkField.text.trim().length) return
        if (downloadEditor.dlc.hasInline(linkField.text)) {
            downloadEditor.requestDlc([])
            return
        }
        if (linkTimer.running) {
            linkTimer.stop()
            linkField.extracted = preferences.linksIn(linkField.text)
        }
        const links = linkField.extracted
        if (!links.length) {
            transferController.validateLink("")
            return
        }
        if (publicFolderController.busy) return
        let selected = null
        if (linkField.withMega && batchAccountKey.length) {
            // Dropping a folder can bypass the editor. Resolve again at submission.
            const match = connectedDownloads().find(item => item.key === batchAccountKey)
            if (!match) { openDownload(); return }
            selected = match.session
        }
        if (!publicFolderController.selectDownloadAccount(selected)) return
        const folders = links.some(value => publicFolderController.acceptsLink(value))
        const review = folders && !preferences.autoFolders
        if (review) {
            downloadEditor.close()
            window.page = 5
        }
        folderPage.stageLinks(links, linkField.text, !review)
    }

    function droppedLink(event) {
        const value = event.hasUrls ? Array.from(event.urls, url => url.toString()).join("\n") :
                      event.hasText ? event.text : ""
        return downloadEditor.dlc.hasInline(value) ? value : preferences.linksIn(value).join("\n")
    }

    function stageLink(value) {
        if (!value) return false
        window.page = 0
        transferTabs.currentIndex = 0
        if (linkField.text.trim().length) linkField.append(value)
        else linkField.text = value
        if (publicFolderController.acceptsLink(value) && linkField.text === value) chooseDestination()
        else openDownload()
        return true
    }

    FileDialog {
        id: settingsFile
        objectName: "settingsFileDialog"
        property bool saving: false
        title: saving ? qsTr("Export settings") : qsTr("Import settings")
        fileMode: saving ? FileDialog.SaveFile : FileDialog.OpenFile
        nameFilters: saving ? ["MegaBasterd2 (*.mb2backup)"] :
                              ["MegaBasterd2 (*.mb2backup *.zip *.json)", qsTr("MegaBasterd2 settings (*.json)")]
        defaultSuffix: "mb2backup"
        onAccepted: {
            if (saving || selectedFile.toString().toLowerCase().endsWith(".mb2backup")) {
                profilePrompt.target = selectedFile
                profilePrompt.open()
                return
            }
            const ok = window.preferences.importSettings(selectedFile, window.proxyController)
            backupResult.text = ok ? qsTr("Settings imported.") : qsTr("Could not read or write these settings.")
        }
    }

    Dialog {
        id: profilePrompt
        objectName: "profileBackupPrompt"
        property url target
        readonly property bool saving: settingsFile.saving
        readonly property bool mismatch: saving && confirmPass.length > 0 && confirmPass.text !== archivePass.text
        property bool failed: false
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(610, parent.width - 30)
        padding: 18
        modal: true
        focus: true
        background: Rectangle { radius: 15; color: theme.surface; border.color: theme.line }
        onOpened: { failed = false; archivePass.forceActiveFocus() }
        onAboutToHide: archiveEye.checked = false
        onClosed: { archivePass.clear(); confirmPass.clear(); target = "" }
        contentItem: ColumnLayout {
            spacing: 10
            Label {
                text: profilePrompt.saving ? qsTr("Export settings") : qsTr("Import settings")
                color: theme.text
                font.pixelSize: 20
                font.weight: Font.DemiBold
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: theme.text
                text: profilePrompt.saving ? qsTr("Encrypted profile including accounts, passwords, proxies, queues, history and automation. Files are not included. The app will restart.")
                    : qsTr("Only restore trusted backups. This replaces the profile, merges proxies and restarts the app. Restored commands may run.")
            }
            AppTextField {
                id: archivePass
                objectName: "profilePassword"
                Layout.fillWidth: true
                colors: theme
                maximumLength: 1024
                echoMode: archiveEye.checked ? TextInput.Normal : TextInput.Password
                placeholderText: qsTranslate("AccountBackupDialog", "Backup password")
                rightPadding: archiveEye.width + 12
                AppButton {
                    id: archiveEye
                    objectName: "profilePasswordEye"
                    anchors.right: parent.right
                    anchors.rightMargin: 5
                    anchors.verticalCenter: parent.verticalCenter
                    width: 36
                    height: 32
                    colors: theme
                    symbol: "eye"
                    checkable: true
                    primary: checked
                    Accessible.name: checked ? qsTranslate("AccountList", "Hide password")
                                             : qsTranslate("AccountList", "Show password")
                    helpText: Accessible.name
                }
            }
            AppTextField {
                id: confirmPass
                objectName: "profilePasswordConfirmation"
                Layout.fillWidth: true
                visible: profilePrompt.saving
                colors: theme
                maximumLength: 1024
                echoMode: archivePass.echoMode
                placeholderText: qsTranslate("AccountBackupDialog", "Confirm password")
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                visible: text.length > 0
                color: theme.attention
                text: profilePrompt.mismatch ? qsTranslate("AccountBackupDialog", "Passwords do not match.")
                    : profilePrompt.failed ? qsTr("Could not read or write these settings.")
                    : !confirmArchive.safe ? qsTranslate("AboutDialog", "Finish pending tasks before restarting.") : ""
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                AppButton {
                    colors: theme
                    text: qsTr("Cancel")
                    onClicked: profilePrompt.close()
                }
                AppButton {
                    id: confirmArchive
                    objectName: "confirmProfileArchive"
                    colors: theme
                    primary: true
                    readonly property bool safe: !window.automationPending && !window.closingAfterWork && window.proxyController.canEdit &&
                        !window.accountBook.checks.busy && !window.accountBook.busy && !window.fileTools.busy &&
                        !window.accountController.uploadQueue.allocating && !window.accountController.uploadQueue.restoring &&
                        !window.accountController.uploadQueue.inspecting && !window.publicFolderController.busy &&
                        (!window.releaseUpdate || window.releaseUpdate.state !== "installing")
                    enabled: safe && archivePass.length > 0 && (!profilePrompt.saving || archivePass.text === confirmPass.text)
                    text: profilePrompt.saving ? qsTr("Export settings") : qsTr("Import settings")
                    onClicked: {
                        if (window.transferController.savingSources() || window.transferController.unsavedWork() ||
                            window.accountController.uploadQueue.unsavedWork() ||
                            !window.preferences.requestArchive(profilePrompt.target, profilePrompt.saving,
                                archivePass.text, window.proxyController)) {
                            profilePrompt.failed = true
                            return
                        }
                        profilePrompt.close()
                        window.stopAndClose()
                    }
                }
            }
        }
    }

    // The override belongs to the current download draft. It never
    // writes to settings or changes account or local file operations.
    FolderDialog {
        id: batchDirectory
        objectName: "batchDirectory"
        property url temporary
        readonly property bool custom: temporary.toString().length > 0
        readonly property url targetFolder: custom ? temporary : window.preferences.destination
        readonly property string pathText: window.fileTools.displayPath(targetFolder)
        readonly property string shortName: pathText.split(/[\\/]/).pop() || pathText
        title: qsTr("Choose a folder for these downloads")
        function choose() {
            if (window.publicFolderController.busy) return
            currentFolder = targetFolder
            open()
        }
        function reset() { temporary = "" }
        function applySelection(folder) {
            if (window.publicFolderController.busy || !window.fileTools.displayPath(folder).length) return
            if (folder.toString() === window.preferences.destination.toString()) reset()
            else temporary = folder
        }
        onAccepted: applySelection(selectedFolder)
    }

    FolderDialog {
        id: downloadDirectory
        currentFolder: window.preferences.destination
        title: qsTr("Choose download folder")
        onAccepted: {
            backupResult.text = window.preferences.setDestination(selectedFolder) ? "" :
                qsTr("Choose a writable local folder.")
        }
    }

    FolderDialog {
        id: watchDirectory
        currentFolder: window.preferences.watchUrl
        title: qsTr("Watch a folder for TXT files with download links")
        onAccepted: {
            watchInvalid.visible = !window.preferences.setWatchFolder(selectedFolder)
            if (!watchInvalid.visible) window.preferences.watchEnabled = true
        }
    }

    FolderDialog {
        id: temporaryDirectory
        currentFolder: window.preferences.temporaryFolderText ? window.preferences.temporaryFolderUrl
                                                           : window.preferences.destination
        title: qsTr("Temporary folder for new downloads")
        onAccepted: {
            temporaryError.visible = !window.preferences.setTemporaryFolder(selectedFolder)
        }
    }

    component DownloadAccountPicker: RowLayout {
        id: picker
        required property bool batch
        readonly property string key: batch ? window.batchAccountKey : window.preferences.downloadAccount
        readonly property int match: key.length ? window.downloadAccounts.findIndex(item => item.key === key) : -1
        readonly property bool missing: key.length > 0 && match < 0
        readonly property string hint: qsTr("Used for MEGA and authorized MegaCrypter domains in downloads and streaming.")
        Layout.fillWidth: true
        spacing: 12
        Label {
            id: accountTitle
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            text: qsTr("MEGA download account")
            font.weight: Font.DemiBold
            color: theme.text
            wrapMode: Text.Wrap
            ToolTip.visible: pickerHover.hovered
            ToolTip.text: picker.hint
            HoverHandler { id: pickerHover }
        }
        AppComboBox {
            objectName: picker.batch ? "batchDownloadAccount" : "defaultDownloadAccount"
            Layout.fillWidth: picker.batch
            Layout.preferredWidth: picker.batch ? 320 : preferencesForm.fieldWidth
            Layout.maximumWidth: picker.batch ? 380 : preferencesForm.fieldWidth
            Layout.minimumWidth: 0
            colors: theme
            zoom: window.interfaceScale
            Accessible.name: accountTitle.text
            Accessible.description: picker.hint
            model: [qsTr("Without an account")].concat(window.downloadAccounts.map(item => item.name))
                   .concat(picker.missing ? [qsTr("Account offline")] : [])
            currentIndex: picker.missing ? window.downloadAccounts.length + 1 : picker.match + 1
            ToolTip.visible: (hovered || visualFocus) && !popup.visible
            ToolTip.text: displayText + "\n" + picker.hint
            onActivated: index => {
                if (index < 0 || index > window.downloadAccounts.length) return
                const choice = index ? window.downloadAccounts[index - 1].key : ""
                if (picker.batch) window.batchAccountOverride = choice
                else window.preferences.downloadAccount = choice
            }
        }
    }

    // Keep the viewport full-width, but center each heading with its controls.
    component SettingsSection: ColumnLayout {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        Layout.maximumWidth: theme.settingsWidth
        Layout.alignment: Qt.AlignHCenter
        spacing: 8
    }

    component SettingsColumns: GridLayout {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        columns: preferencesForm.width >= 1000 ? 3 : 1
        columnSpacing: theme.settingsGap
        rowSpacing: 16
    }

    component SettingsLane: ColumnLayout {
        Layout.fillWidth: true
        Layout.preferredWidth: 1
        Layout.minimumWidth: 0
        Layout.alignment: Qt.AlignTop
        spacing: 10
    }

    component SettingsDivider: Rectangle {
        readonly property bool vertical: parent.columns === 3
        Layout.fillWidth: !vertical
        Layout.fillHeight: vertical
        implicitWidth: 1
        implicitHeight: 1
        color: theme.line
    }

    component PrivacyNote: Label {
        Layout.fillWidth: true
        Layout.maximumWidth: theme.settingsLaneWidth
        Layout.minimumWidth: 0
        Layout.alignment: Qt.AlignLeft
        padding: 10
        color: theme.text
        wrapMode: Text.Wrap
        textFormat: Text.PlainText
        background: Rectangle {
            color: theme.surfaceRaised
            border.color: theme.controlLine
            radius: 8
        }
    }

    component SettingsLine: Rectangle {
        Layout.fillWidth: true
        Layout.topMargin: 6
        Layout.bottomMargin: 6
        implicitHeight: 1
        color: theme.line
    }

    component TransferLimits: ColumnLayout {
        required property bool uploading
        id: limits
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        spacing: 8

        SettingStepper {
            colors: theme
            preferences: window.preferences
            title: limits.uploading ? qsTr("Simultaneous uploads") : qsTr("Simultaneous downloads")
            setting: limits.uploading ? "parallelUploads" : "parallelDownloads"
            maximum: 10
        }
        NumericLimit {
            setting: limits.uploading ? "uploadLimit" : "downloadLimit"
            title: qsTr("Speed limit")
        }
        Label {
            Layout.fillWidth: true
            color: theme.muted
            wrapMode: Text.Wrap
            font.pixelSize: 13
            text: qsTr("Use 0 for unlimited speed. Active transfers share each limit.")
        }
    }

    component NumericLimit: RowLayout {
        id: limit
        property string unit: "KiB/s"
        objectName: setting + "Control"
        required property string setting
        required property string title
        Layout.fillWidth: true
        Layout.alignment: Qt.AlignLeft
        Layout.maximumWidth: 310
        spacing: 8
        Label {
            text: limit.title
            Layout.minimumWidth: 0
            wrapMode: Text.Wrap
            Layout.fillWidth: true
            color: theme.text
            font.pixelSize: 14
        }
        AppTextField {
            id: rate
            helpText: limit.setting === "slowUploadKiB"
                ? qsTr("Set a minimum speed above 0. Reconnect after 30 seconds below it, up to 10 times per file.")
                : limit.setting === "splitFolderMiB" ? limit.title + " (MiB)"
                : qsTr("Use 0 for unlimited speed. Active transfers share each limit.")
            objectName: limit.setting
            Layout.preferredWidth: 100
            implicitHeight: 34
            colors: theme
            font.pixelSize: 14
            horizontalAlignment: TextInput.AlignRight
            inputMethodHints: Qt.ImhDigitsOnly
            validator: RegularExpressionValidator { regularExpression: /[0-9]{0,7}/ }
            Accessible.name: limit.title + " " + limit.unit
            text: String(window.preferences[limit.setting])
            onEditingFinished: {
                window.preferences[limit.setting] = Math.min(1000000, Number(text))
                text = Qt.binding(() => String(window.preferences[limit.setting]))
            }
        }
        Label { Layout.preferredWidth: 36; text: limit.unit; color: theme.muted; font.pixelSize: 13 }
    }

    Dialog {
        id: unlock
        property string jobId
        property string fileName
        property bool incorrect
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(440, parent.width - 30)
        padding: 22
        modal: true
        focus: true
        background: Rectangle { radius: 14; color: theme.surface; border.color: theme.line }
        onOpened: linkPassword.forceActiveFocus()
        onAccepted: window.transferController.unlockLink(jobId, linkPassword.text)
        onClosed: linkPassword.clear()
        contentItem: ColumnLayout {
            spacing: 13
            Label {
                text: qsTr("MegaCrypter password")
                color: theme.text
                font.pixelSize: 20
                font.weight: Font.DemiBold
            }
            Label {
                Layout.fillWidth: true
                elide: Text.ElideMiddle
                textFormat: Text.PlainText
                text: unlock.fileName
                color: theme.muted
            }
            Label {
                visible: unlock.incorrect
                text: qsTr("Incorrect password. Try again.")
                color: theme.accent
            }
            AppTextField {
                id: linkPassword
                Layout.fillWidth: true
                colors: theme
                echoMode: TextInput.Password
                maximumLength: 1024
                placeholderText: qsTr("Link password")
                onAccepted: if (length) unlock.accept()
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                AppButton { colors: theme; text: qsTr("Later"); onClicked: unlock.reject() }
                AppButton {
                    colors: theme
                    primary: true
                    enabled: linkPassword.length > 0
                    text: qsTr("Unlock")
                    onClicked: unlock.accept()
                }
            }
        }
    }

    AboutDialog {
        id: aboutDialog
        updater: window.releaseUpdate
        canRestart: !window.automationPending && window.idleAfterChecks() && !accountBook.checks.busy && !accountBook.checks.cleaning
                    && !window.systemShutdown && !window.confirmingExit && !(window.streaming && window.streaming.active)
        onRestart: {
            aboutDialog.close()
            window.stopAndClose()
        }

        colors: theme
        interfaceScale: window.interfaceScale
        font.family: window.font.family
    }

    Shortcut {
        sequence: "Ctrl+L"
        onActivated: window.openDownload()
    }

    Shortcut {
        sequences: [StandardKey.ZoomIn, "Ctrl+="]
        onActivated: window.preferences.adjustZoom(10)
    }

    Shortcut {
        sequences: [StandardKey.ZoomOut]
        onActivated: window.preferences.adjustZoom(-10)
    }

    Shortcut {
        sequence: "Ctrl+0"
        onActivated: window.preferences.zoomPercent = 100
    }

    Item {
        id: scaledSurface

        objectName: "scaledSurface"
        width: window.layoutWidth
        height: window.height / window.interfaceScale
        scale: window.interfaceScale
        transformOrigin: Item.TopLeft
    }

    RowLayout {
        parent: scaledSurface
        anchors.fill: parent
        spacing: 0
        enabled: !window.closingAfterWork

        Rectangle {
            Layout.preferredWidth: window.layoutWidth < 880 ? 178 : 204
            Layout.fillHeight: true
            color: theme.sidebar

            Rectangle {
                anchors.right: parent.right
                width: 1
                height: parent.height
                color: theme.line
            }

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 12
                spacing: 5

                Image {
                    objectName: "sidebarBrand"
                    Layout.alignment: Qt.AlignHCenter
                    Layout.topMargin: 4
                    Layout.bottomMargin: 12
                    Layout.preferredWidth: window.layoutWidth < 880 ? 150 : 177
                    Layout.preferredHeight: window.layoutWidth < 880 ? 50 : 59
                    source: "assets/brand.png"
                    sourceSize.width: Math.ceil(Layout.preferredWidth * Screen.devicePixelRatio * window.interfaceScale * 2)
                    mipmap: true
                    fillMode: Image.PreserveAspectFit
                    Accessible.name: "MegaBasterd2 " + qsTranslate("Main", "(by tonikelope)")
                }

                AppButton {
                    Layout.fillWidth: true
                    colors: theme
                    navigation: true
                    font.pixelSize: window.layoutWidth < 880 ? 13 : 15
                    objectName: "transfersNav"
                    selected: window.page === 0 || window.page === 5
                    symbol: "transfers"
                    text: qsTr("Transfers")
                    onClicked: window.page = 0
                }

                AppButton {
                    Layout.fillWidth: true
                    colors: theme
                    navigation: true
                    font.pixelSize: window.layoutWidth < 880 ? 13 : 15
                    selected: window.page === 1
                    symbol: "history"
                    text: qsTr("History")
                    onClicked: window.page = 1
                }

                AppButton {
                    Layout.fillWidth: true
                    colors: theme
                    navigation: true
                    font.pixelSize: window.layoutWidth < 880 ? 13 : 15
                    objectName: "megaDoctorNav"
                    selected: window.page === 2
                    leftPadding: 47
                    text: "MegaDoctor"
                    ControlsImpl.IconImage {
                        anchors.verticalCenter: parent.verticalCenter
                        color: parent.contentItem.color
                        x: 12
                        width: 30
                        height: 26
                        objectName: "megaDoctorIcon"
                        source: "assets/megadoctor-frame.png"
                        sourceClipRect: Qt.rect(95, 13, 163, 134)
                        mipmap: true
                        fillMode: Image.PreserveAspectFit
                        Accessible.ignored: true
                    }
                    onClicked: {
                        window.page = 2
                        accountList.open()
                    }
                }

                AppButton {
                    objectName: "fileToolsButton"
                    Layout.fillWidth: true
                    colors: theme
                    navigation: true
                    font.pixelSize: window.layoutWidth < 880 ? 13 : 15
                    selected: window.page === 6
                    symbol: "scissors"
                    text: qsTranslate("FileToolsPage", "File tools")
                    helpText: qsTranslate("QueueView", "Split and merge files")
                    onClicked: window.page = 6
                }

                AppButton {
                    objectName: "streamingButton"
                    Layout.fillWidth: true
                    colors: theme
                    navigation: true
                    font.pixelSize: window.layoutWidth < 880 ? 13 : 15
                    selected: window.page === 9
                    symbol: "play"
                    text: qsTr("Streaming")
                    onClicked: window.page = 9
                }

                AppButton {
                    Layout.fillWidth: true
                    colors: theme
                    navigation: true
                    font.pixelSize: window.layoutWidth < 880 ? 13 : 15
                    selected: window.page === 4 || window.page === 3 || window.page === 7 || window.page === 8
                    symbol: "settings"
                    objectName: "settingsNav"
                    text: qsTr("Settings")
                    onClicked: window.page = window.lastSettingsPage
                }

                Item { Layout.fillHeight: true }

                AppButton {
                    objectName: "aboutButton"
                    updateNotice: aboutDialog.hasUpdate
                    helpText: updateNotice ? qsTranslate("AboutDialog", "New version %1").arg(window.releaseUpdate.version) : ""
                    Layout.fillWidth: true
                    colors: theme
                    navigation: true
                    font.pixelSize: window.layoutWidth < 880 ? 13 : 15
                    symbol: updateNotice ? "bell" : "info"
                    text: qsTr("About")
                    onClicked: aboutDialog.open()
                }
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumWidth: 0
            spacing: 0
            Item {
                id: settingsTabs
                visible: window.page === 3 || window.page === 4 || window.page === 7 || window.page === 8
                Layout.topMargin: window.gutter
                Layout.leftMargin: window.gutter
                Layout.rightMargin: window.gutter
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                readonly property bool stacked: width < 1140
                readonly property int gap: 6
                readonly property real tabWidth: stacked ? (width - 2 * gap) / 3 : (width - 5 * gap) / 6
                implicitHeight: primaryTabs.implicitHeight + (stacked ? gap + extraTabs.implicitHeight : 0)

                component SettingsTab: AppButton {
                    id: tabButton
                    fitLabel: true
                    required property string iconName
                    colors: theme
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    Layout.preferredWidth: 1
                    TextMetrics { id: caption; text: tabButton.text; font: tabButton.font }
                    symbol: settingsTabs.tabWidth >= caption.advanceWidth + 56 ? iconName : ""
                    centerIcon: true
                    leftPadding: symbol.length ? 38 : 6
                    rightPadding: symbol.length ? 10 : 6
                    font.pixelSize: settingsTabs.tabWidth < 162 ? 13 : 15
                    Accessible.selected: selected
                }
                RowLayout {
                    id: primaryTabs
                    width: settingsTabs.stacked ? settingsTabs.width : Math.round(3 * settingsTabs.tabWidth + 2 * spacing)
                    spacing: settingsTabs.gap
                    uniformCellSizes: true
                    SettingsTab {
                        objectName: "generalTab"
                        iconName: "settings"
                        text: qsTr("General")
                        selected: window.page === 4 && window.settingsSection === 0
                        onClicked: window.showSettings(0)
                    }
                    SettingsTab {
                        objectName: "downloadsSettingsTab"
                        iconName: "download"
                        text: qsTranslate("QueueView", "Downloads")
                        selected: window.page === 4 && window.settingsSection === 1
                        onClicked: window.showSettings(1)
                    }
                    SettingsTab {
                        objectName: "uploadsSettingsTab"
                        iconName: "upload"
                        text: qsTranslate("QueueView", "Uploads")
                        selected: window.page === 4 && window.settingsSection === 2
                        onClicked: window.showSettings(2)
                    }
                }
                RowLayout {
                    id: extraTabs
                    x: settingsTabs.stacked ? 0 : primaryTabs.width + spacing
                    y: settingsTabs.stacked ? primaryTabs.height + spacing : 0
                    width: settingsTabs.width - x
                    spacing: settingsTabs.gap
                    uniformCellSizes: true
                    SettingsTab {
                        id: smartProxyTab
                        objectName: "smartProxyTab"
                        Binding {
                            target: smartProxyTab.contentItem
                            property: "color"
                            value: "#ffda52"
                            when: window.proxyController.testing
                        }
                        Binding {
                            target: smartProxyTab.background
                            property: "color"
                            value: "#29271c"
                            when: window.proxyController.testing && !theme.dark
                        }
                        iconName: "network"
                        text: qsTr("SmartProxy")
                        selected: window.page === 3
                        onClicked: window.page = 3
                    }
                    SettingsTab {
                        objectName: "automationTab"
                        iconName: "play"
                        text: qsTranslate("AutomationPage", "Automation")
                        selected: window.page === 7
                        onClicked: window.page = 7
                    }
                    SettingsTab {
                        objectName: "showDiagnostics"
                        iconName: "document"
                        text: qsTr("Debug log")
                        selected: window.page === 8
                        onClicked: window.page = 8
                    }
                }
            }

        StackLayout {
            // One page must never push a different page outside the window.
            Layout.minimumHeight: 0
            currentIndex: window.page
            Layout.fillHeight: true
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Layout.margins: window.gutter
            Layout.topMargin: window.page === 3 || window.page === 4 || window.page === 7 || window.page === 8 ? 12 : window.gutter
            Layout.bottomMargin: window.page === 2 ? window.gutter : 26

            ColumnLayout {
                id: transferPage
                spacing: 10
                readonly property int actionWidth: Math.min(width < 560 ? 204 : 265,
                    Math.ceil(Math.max(pauseControl.implicitWidth, newDownload.implicitWidth, transferList.uploadButtonWidth)))

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 18

                    SectionTitle {
                        symbol: "transfers"
                        Layout.fillWidth: true
                        objectName: "transfersTitle"
                        proxyScope: transferTabs.currentIndex === 1 ? 2 : 1
                        text: qsTr("Transfers")
                        color: theme.text
                    }

                    AppButton {
                        colors: theme
                        readonly property var queue: window.accountController.uploadQueue
                        readonly property bool up: transferTabs.currentIndex === 1
                        id: pauseControl
                        fitLabel: true
                        Layout.preferredWidth: transferPage.actionWidth
                        objectName: up ? "pauseAllUploads" : "pauseAllDownloads"
                        text: up ? (queue.suspended ? qsTr("Resume uploads") : qsTr("Pause uploads"))
                                 : (window.transferController.suspended ? qsTr("Resume downloads") : qsTr("Pause downloads"))
                        enabled: up ? (queue.suspended || queue.running || queue.count)
                                    : (window.transferController.suspended || window.transferController.activeCount || window.transferController.queuedCount)
                        onClicked: {
                            if (up) queue.suspend(!queue.suspended)
                            else window.transferController.suspendAll(!window.transferController.suspended)
                        }
                    }
                }

                TabBar {
                    id: transferTabs
                    objectName: "transferTabs"
                    readonly property bool compact: width < 600
                    Layout.fillWidth: true
                    Layout.preferredHeight: compact ? 54 : 42
                    spacing: 0
                    background: Rectangle {
                        color: "transparent"
                        Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: theme.line }
                    }
                    component DirectionTab: TabButton {
                        id: tab
                        required property string iconName
                        required property color tint
                        required property int remaining
                        required property string rate
                        implicitHeight: transferTabs.compact ? 54 : 42
                        height: transferTabs.height
                        topPadding: 2
                        bottomPadding: 5
                        hoverEnabled: true
                        Accessible.description: rate
                        ToolTip.visible: (hovered || visualFocus) && (tabTitle.truncated || rateLabel.truncated)
                        ToolTip.text: tabTitle.text + " / " + rate
                        contentItem: Item {
                            // Reserve space for the rate so throughput updates never shift the title.
                            TextMetrics {
                                id: rateMetrics
                                font: rateLabel.font
                                text: window.transferController.speedText(1048575)
                            }
                            GridLayout {
                                anchors.centerIn: parent
                                columns: transferTabs.compact ? 1 : 2
                                columnSpacing: 12
                                rowSpacing: 1
                                RowLayout {
                                    Layout.alignment: Qt.AlignHCenter
                                    Layout.fillWidth: false
                                    Layout.maximumWidth: Math.max(0, tab.availableWidth -
                                        (transferTabs.compact ? 0 : rateLabel.Layout.preferredWidth + 12))
                                    spacing: 7
                                    AppIcon { symbol: tab.iconName; ink: tab.checked ? tab.tint : theme.muted }
                                    Label {
                                        id: tabTitle
                                        objectName: tab.iconName + "TabTitle"
                                        Layout.minimumWidth: 0
                                        elide: Text.ElideRight
                                        text: tab.remaining ? tab.text + " (" + tab.remaining + ")" : tab.text
                                        font.weight: Font.DemiBold
                                        font.pixelSize: 15
                                        color: tab.checked ? theme.text : theme.muted
                                    }
                                }
                                Label {
                                    id: rateLabel
                                    objectName: tab.iconName === "download" ? "globalDownloadSpeed" : "globalUploadSpeed"
                                    Layout.preferredWidth: transferTabs.compact ? tab.availableWidth :
                                        Math.max(106, Math.ceil(rateMetrics.advanceWidth) + 4)
                                    Layout.minimumWidth: Layout.preferredWidth
                                    Layout.maximumWidth: Layout.preferredWidth
                                    horizontalAlignment: transferTabs.compact ? Text.AlignHCenter : Text.AlignLeft
                                    elide: Text.ElideRight
                                    text: tab.rate
                                    font.weight: Font.DemiBold
                                    font.pixelSize: 14
                                    color: tab.tint
                                }
                            }
                        }
                        background: Rectangle {
                            color: tab.hovered ? theme.highlight : "transparent"
                            border.color: tab.visualFocus ? tab.tint : "transparent"
                            Rectangle {
                                visible: tab.checked
                                width: parent.width
                                height: 3
                                anchors.bottom: parent.bottom
                                color: tab.tint
                            }
                        }
                    }
                    DirectionTab {
                        objectName: "downloadsTab"
                        text: qsTranslate("QueueView", "Downloads")
                        tint: theme.download
                        iconName: "download"
                        rate: window.transferController.downloadSpeed
                        remaining: window.transferController.activeCount + window.transferController.queuedCount
                    }
                    DirectionTab {
                        objectName: "uploadsTab"
                        text: qsTranslate("QueueView", "Uploads")
                        tint: theme.upload
                        iconName: "upload"
                        rate: window.transferController.speedText(window.accountController.uploadQueue.uploadRate)
                        remaining: window.accountController.uploadQueue.running + window.accountController.uploadQueue.count
                    }
                }
                RowLayout {
                    id: quotaBanner
                    objectName: "downloadQuotaBanner"
                    readonly property double deadline: window.transferController.publicQuotaUntil
                    readonly property string retryAt: window.transferController.publicQuotaTime
                    property double now: Date.now()
                    readonly property int secondsLeft: Math.max(0, Math.ceil((deadline - now) / 1000))
                    visible: transferTabs.currentIndex === 0 && retryAt.length > 0
                    Layout.fillWidth: true
                    spacing: 8
                    Timer {
                        running: quotaBanner.visible && window.visible && quotaBanner.deadline > 0
                        interval: 1000
                        repeat: true
                        triggeredOnStart: true
                        onTriggered: quotaBanner.now = Date.now()
                    }
                    AppIcon { symbol: "history"; ink: theme.attention }
                    Label {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        wrapMode: Text.Wrap
                        color: theme.attention
                        font.weight: Font.DemiBold
                        text: qsTranslate("mb2::desktop::TransferController", "Direct MEGA download quota reached. Retry at %1.").arg(quotaBanner.retryAt)
                    }
                    Label {
                        color: theme.attention
                        font.bold: true
                        text: {
                            const n = quotaBanner.secondsLeft
                            return [Math.floor(n / 3600), Math.floor(n / 60) % 60, n % 60]
                                .map(value => String(value).padStart(2, "0")).join(":")
                        }
                    }
                    AppButton {
                        colors: theme
                        text: qsTranslate("QueueView", "Retry")
                        onClicked: window.transferController.retryDirectQuota()
                    }
                }
                RowLayout {
                    visible: transferTabs.currentIndex === 0
                    Layout.fillWidth: true
                    spacing: 8

                    Label {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        visible: !window.preferences.detectedCount && !downloadEditor.visible
                        text: window.transferController.message
                        textFormat: Text.PlainText
                        elide: Text.ElideRight
                        color: theme.attention
                        ToolTip.visible: truncated && downloadStatusHover.hovered
                        ToolTip.text: text
                        HoverHandler { id: downloadStatusHover }
                    }
                    AppButton {
                        objectName: "openClipboardLinks"
                        visible: window.preferences.detectedCount > 0
                        colors: theme
                        Layout.maximumWidth: Math.max(100, parent.width - newDownload.width - 60)
                        text: qsTr("Clipboard links (%1)").arg(window.preferences.detectedCount)
                        helpText: qsTr("Insert links")
                        onClicked: {
                            window.openDownload()
                            window.insertClipboard()
                        }
                    }
                    AppButton {
                        visible: window.preferences.detectedCount > 0
                        colors: theme
                        symbol: "cancel"
                        implicitWidth: 42
                        leftPadding: 0
                        rightPadding: 0
                        Accessible.name: qsTr("Dismiss")
                        onClicked: window.preferences.takeDetected()
                    }
                    Item { Layout.fillWidth: true; visible: window.preferences.detectedCount > 0 || downloadEditor.visible }
                    AppButton {
                        id: newDownload
                        fitLabel: true
                        Layout.preferredWidth: transferPage.actionWidth
                        objectName: "newDownload"
                        colors: theme
                        primary: true
                        text: "+  " + qsTr("New download")
                        helpText: qsTr("Paste MEGA or MegaCrypter links, or text containing them") + " (Ctrl+L)"
                        onClicked: window.openDownload()
                    }
                }

                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.minimumHeight: 100
                    RowLayout {
                        Layout.fillWidth: true
                        visible: transferTabs.currentIndex === 0 && window.fileTools.automaticFile.length > 0
                        AppIcon { symbol: "scissors"; ink: theme.download }
                        Label {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            elide: Text.ElideMiddle
                            color: window.fileTools.checksumFailed ? theme.accent : theme.text
                            textFormat: Text.PlainText
                            text: window.fileTools.automaticFile + "  /  " + (window.fileTools.busy
                                ? qsTranslate("FileToolsPage", "Merge parts") + "  " + window.fileTools.progress + "%"
                                : window.fileTools.message)
                        }
                        AppButton {
                            colors: theme
                            symbol: "cancel"
                            implicitWidth: 34
                            implicitHeight: 34
                            Accessible.name: window.fileTools.busy ? qsTranslate("QueueView", "Cancel") : qsTr("Dismiss")
                            onClicked: window.fileTools.busy ? window.fileTools.cancel() : window.fileTools.reset()
                        }
                    }
                    QueueView {
                        id: transferList
                        keepDownloads: window.preferences.keepFinishedDownloads
                        keepUploads: window.preferences.keepFinishedUploads
                        interfaceScale: window.interfaceScale
                        actionWidth: transferPage.actionWidth
                        anchors.fill: parent
                        colors: theme
                        transfers: window.transferController
                        uploadsModel: window.accountController.uploadQueue
                        filter: transferTabs.currentIndex + 1
                        targetAccount: window.currentAccount
                        onChooseUpload: accountDetails.newUpload()
                        sessions: window.sessions
                        onLoginNeeded: index => {
                            window.page = 2
                            if (index >= 0) {
                                window.selectedAccount = index
                                accountList.close()
                            } else if (window.sessions.length > 1) accountList.open()
                        }
                        onCopyEmail: owner => window.accountBook.copyEmails([owner])
                        onOpenAccount: index => {
                            if (index < 0) return
                            window.selectedAccount = index
                            window.page = 2
                            accountList.reveal()
                        }
                    }
                    Rectangle {
                        objectName: "localDropFrame"
                        visible: linkDrop.containsDrag
                        anchors.fill: parent
                        radius: 12
                        color: theme.surface
                        border.width: 2
                        border.color: linkDrop.localUpload ? theme.upload : theme.download
                        Label {
                            anchors.centerIn: parent
                            width: parent.width - 24
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.Wrap
                            font.weight: Font.DemiBold
                            font.pixelSize: 19
                            color: parent.border.color
                            text: linkDrop.localUpload ? qsTr("Drop files or folders here") : qsTr("New download")
                        }
                    }
                }
            }

            ColumnLayout {
                spacing: 18

                RowLayout {
                    Layout.fillWidth: true
                    SectionTitle {
                        symbol: "history"
                        Layout.fillWidth: true
                        text: qsTr("History")
                        color: theme.text
                    }
                    AppCheckBox {
                        objectName: "historySelectAll"
                        colors: theme
                        enabled: historyList.count > 0
                        checked: historyList.selectedIds.length > 0
                        helpText: checked ? qsTr("Clear selection") :
                            qsTr("Select completed transfers in the loaded history")
                        Accessible.name: helpText
                        onClicked: historyList.selectedIds = historyList.selectedIds.length ? [] : window.transferController.selectableHistoryIds()
                    }
                    AppButton {
                        colors: theme
                        objectName: "copySelectedHistoryLinks"
                        symbol: "link"
                        visible: historyList.selectedIds.length > 0
                        text: qsTr("Copy") + " (" + historyList.selectedIds.length + ")"
                        helpText: qsTr("Copy available public links. Private files stay private.")
                        onClicked: window.transferController.copyHistorySelection(historyList.selectedIds, window.accountBook, window.sessions)
                    }
                    AppButton {
                        objectName: "copyHistoryDownloadLinks"
                        colors: theme
                        symbol: "link"
                        visible: !historyList.selectedIds.length && window.transferController.hasHistoryDownloadLinks
                        Accessible.name: qsTranslate("QueueView", "Copy download links")
                        ToolTip.text: Accessible.name
                        ToolTip.visible: hovered || visualFocus
                        ToolTip.delay: 450
                        onClicked: window.transferController.copyHistoryDownloadLinks()
                    }
                    AppButton {
                        objectName: "clearHistory"
                        colors: theme
                        symbol: "clear"
                        text: qsTr("Clear history")
                        enabled: historyList.count > 0 && window.transferController.canClearHistory
                        onClicked: confirmHistory.request("", "")
                    }
                }

                Label {
                    Layout.fillWidth: true
                    visible: text.length > 0
                    objectName: "historyStatus"
                    text: window.transferController.historyMessage || transferList.uploadNotice ||
                          (historyList.retriedDownload ? window.transferController.message : "")
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    color: theme.attention
                }

                TransferList {
                    id: historyList
                    uploadNames: window.uploadNames
                    onShowResult: (target, anchor, x, y) => resultMenu.show(target, anchor, x, y)
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    colors: theme
                    transferModel: window.transferController.history
                    property bool retriedDownload: false
                    onVisibleChanged: if (!visible) retriedDownload = false
                    Connections {
                        target: historyList.transferModel
                        function onModelReset() { historyList.selectedIds = [] }
                        function onDataChanged() { pruneSelection() }
                        function onRowsRemoved() { pruneSelection() }
                        function pruneSelection() {
                            if (!historyList.selectedIds.length) return
                            const kept = new Set(window.transferController.selectableHistoryIds())
                            historyList.selectedIds = historyList.selectedIds.filter(id => kept.has(id))
                        }
                    }
                    onRetryRequested: (id, upload, name) => {
                        retriedDownload = !upload
                        if (upload) transferList.retryUpload(id, name)
                        else window.transferController.retryHistory(id)
                    }
                    onOpenFolderRequested: row => window.transferController.openHistoryFolder(row)
                    onViewLinkRequested: row => window.transferController.viewHistoryLink(row)
                    onRemoveRequested: (row, retryId, name) => {
                        if (retryId) confirmHistory.request(retryId, name)
                        else window.transferController.removeHistory(row)
                    }
                    listTitle: qsTr("Transfer history")
                    emptyText: qsTr("No finished transfers")
                }
            }

            ColumnLayout {
                id: doctorPage
                readonly property bool compact: height < 460 && accountList.expanded
                readonly property int toolHeight: compact ? 34 : 42
                // Each pair of actions shares a column, including at high zoom.
                readonly property int gap: 6
                readonly property int panelSize: compact || accountList.height < 210 || doctorTree.height < 180 ? 34 : 42
                TextMetrics { id: fileWidth; font: importAction.font; text: qsTr("Search files") }
                TextMetrics { id: checkWidth; font: importAction.font; text: checksDialog.titleText }
                TextMetrics { id: importWidth; font: importAction.font; text: qsTr("Import accounts") }
                TextMetrics { id: exportWidth; font: importAction.font; text: qsTranslate("AccountBackupDialog", "Export accounts") }
                readonly property int rightWidth: Math.ceil(Math.max(importWidth.advanceWidth, exportWidth.advanceWidth)) + 30
                readonly property int fullColumn: Math.ceil(Math.max(rightWidth, checkWidth.advanceWidth + 55, fileWidth.advanceWidth + 55))
                readonly property bool fullHeader: width >= 2 * (fullColumn + gap) + 225
                readonly property int leftColumn: fullHeader ? fullColumn : toolHeight
                readonly property int rightColumn: fullHeader ? fullColumn : Math.min(Math.floor(width * 0.53), rightWidth)
                Layout.minimumWidth: 0
                Layout.minimumHeight: 0
                spacing: compact ? 6 : 12
                enabled: !window.accountBook.busy
                RowLayout {
                    spacing: doctorPage.gap
                    Layout.minimumWidth: 0
                    Layout.fillWidth: true
                    SectionTitle {
                        symbol: "doctor"
                        visible: accountList.expanded
                        text: "MegaDoctor"
                        objectName: "doctorTitle"
                        proxyScope: 8
                        fontSizeMode: Text.HorizontalFit
                        minimumPixelSize: 16
                        font.pixelSize: window.layoutWidth < 880 ? 21 : 27
                        color: theme.text
                        Layout.fillWidth: true
                    }
                    AppButton {
                        id: accountPicker
                        objectName: "accountPicker"
                        visible: !accountList.expanded
                        colors: theme
                        text: "‹  " + qsTr("Back to MegaDoctor")
                        onClicked: accountList.open()
                    }
                    Label {
                        visible: !accountList.expanded
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        textFormat: Text.PlainText
                        Layout.leftMargin: 8
                        text: window.currentAccount.accountName || qsTranslate("AccountPage", "Sign in")
                        elide: Text.ElideMiddle
                        color: theme.text
                        font.weight: Font.DemiBold
                    }
                    AppButton {
                        objectName: "searchSavedFiles"
                        helpText: qsTranslate("SavedFilesDialog", "Search by name or public link")
                        implicitHeight: doctorPage.toolHeight
                        colors: theme
                        symbol: "search"
                        visible: accountList.expanded ? accountList.hasAccounts : enabled
                        enabled: window.sessions.some(s => s.cached)
                        text: doctorPage.fullHeader ? fileWidth.text : ""
                        implicitWidth: doctorPage.leftColumn
                        Accessible.name: qsTr("Search files")
                        onClicked: savedFiles.open()
                    }
                    AppButton {
                        id: importAction
                        objectName: "importAccountsButton"
                        helpText: [qsTranslate("ImportAccountsDialog", "Paste accounts"),
                                   qsTranslate("ImportAccountsDialog", "Import from MegaDoctor"),
                                   qsTranslate("AccountBackupDialog", "Import encrypted file") + " (.mb2accounts)"].join("\n")
                        implicitWidth: doctorPage.rightColumn
                        implicitHeight: doctorPage.toolHeight
                        visible: accountList.expanded
                        colors: theme
                        text: qsTr("Import accounts")
                        onClicked: importAccounts.open()
                    }
                }
                RowLayout {
                    spacing: doctorPage.gap
                    visible: accountList.expanded
                    Layout.fillWidth: true
                    Label {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        fontSizeMode: Text.HorizontalFit
                        minimumPixelSize: 12
                        objectName: "accountSpaceSummary"
                        text: accountList.summary || accountList.selection.length
                            ? accountList.spaceLabel + "   " + (accountList.summary || "—") : qsTr("Accounts")
                        ToolTip.visible: truncated && spaceHover.hovered
                        ToolTip.text: text
                        HoverHandler { id: spaceHover }
                        elide: Text.ElideRight
                        font.weight: Font.DemiBold
                        font.pixelSize: doctorPage.width < 525 ? 13 : 15
                        color: theme.text
                    }
                    AppButton {
                        objectName: "checkAccounts"
                        visible: accountList.hasAccounts
                        helpText: qsTr("Check the selected accounts or, if none are selected, all filtered accounts.").replace(/\. /g, ".\n")
                        implicitHeight: doctorPage.toolHeight
                        colors: theme
                        symbol: "retry"
                        text: doctorPage.fullHeader ? checksDialog.titleText : ""
                        implicitWidth: doctorPage.leftColumn
                        Accessible.name: checksDialog.titleText
                        enabled: accountList.scopeSize > 0 && !window.accountController.uploadQueue.allocating
                        onClicked: if (accountList.checkScope()) checksDialog.show()
                    }
                    AppButton {
                        objectName: "exportAccountsButton"
                        implicitHeight: doctorPage.toolHeight
                        implicitWidth: doctorPage.rightColumn
                        colors: theme
                        text: exportWidth.text
                        enabled: accountList.canExport
                        helpText: qsTranslate("Main", "Accounts") + "  /  " + accountList.scopeSize
                            + "\n" + qsTranslate("AccountBackupDialog", "The encrypted backup contains only email addresses and passwords.")
                        onClicked: accountList.exportScope()
                    }
                }
                Label {
                    Layout.fillWidth: true
                    text: window.accountBook.message
                    visible: text.length > 0 && !importAccounts.visible && !accountBackup.visible
                    wrapMode: Text.Wrap
                    color: theme.accent
                }
                Shortcut {
                    sequences: [StandardKey.Find]
                    enabled: window.page === 2 && !window.accountBook.busy && !importAccounts.visible
                    onActivated: accountList.find()
                }
                RowLayout {
                    visible: window.pendingSources.length > 0
                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Selected files") + " / " + window.pendingSources.length
                        color: theme.text
                    }
                    AppButton {
                        colors: theme
                        text: qsTranslate("AccountPage", "Cancel")
                        onClicked: {
                            window.pendingSources = []
                            window.accountController.uploadQueue.discardParkedReview()
                            window.pendingUploadDraft = null
                        }
                    }
                    AppButton {
                        colors: theme
                        objectName: "continuePendingUpload"
                        text: qsTr("Continue")
                        primary: true
                        enabled: window.currentAccount.canAppend
                        onClicked: {
                            const files = window.pendingSources
                            window.pendingSources = []
                            window.page = 0
                            transferTabs.currentIndex = 1
                            accountDetails.newUpload(files, true, window.pendingUploadDraft)
                            window.pendingUploadDraft = null
                        }
                    }
                }
                AccountChecksDialog {
                    id: checksDialog
                    colors: theme
                    batch: window.accountBook.checks
                    canQuit: () => window.idleAfterChecks()
                    actionsPending: window.automationPending
                    onClosed: accountList.finishChecks()
                    onSelected: (session, updated) => {
                        const row = window.sessions.indexOf(session)
                        if (row < 0) return
                        window.selectedAccount = row
                        if (session.signedIn || updated) accountList.reveal()
                        else accountList.close()
                    }
                }
                AccountLinksDialog {
                    id: driveLinks
                    colors: theme
                    batch: window.accountBook.accountLinks
                }
                MailInboxDialog {
                    id: doctorInbox
                    colors: theme
                    book: window.accountBook
                }
                SavedFilesDialog {
                    id: savedFiles
                    colors: theme
                    book: window.accountBook
                    onSelected: results => {
                        const session = book.matchAccount(results[0])
                        const row = window.sessions.indexOf(session)
                        if (!session || row < 0) return
                        window.selectedAccount = row
                        accountList.reveal()
                        doctorTree.reveal(results)
                    }
                }
                SplitView {
                    Layout.fillHeight: true
                    Layout.fillWidth: true
                    orientation: Qt.Vertical
                    visible: accountList.expanded
                    handle: Rectangle {
                        implicitHeight: 10
                        color: "transparent"
                        Rectangle {
                            anchors.centerIn: parent
                            width: 52
                            height: 4
                            radius: 2
                            color: parent.SplitHandle.hovered || parent.SplitHandle.pressed ? theme.accent : theme.controlLine
                        }
                    }
                    AccountList {
                        id: accountList
                        onEmptyRequested: session => {
                            if (session && session === doctorTree.account && doctorTree.visible)
                                doctorTree.accountAction("empty", qsTranslate("DoctorTree", "Empty account"))
                        }
                        onViewInBrowser: session => browserDialog.showAccount(session)
                        toolHeight: doctorPage.panelSize
                        toolGap: doctorPage.gap
                        colors: theme
                        book: window.accountBook
                        sessions: window.sessions
                        selectedAccount: window.selectedAccount
                        SplitView.fillWidth: true
                        SplitView.preferredHeight: parent ? parent.height * 0.55 : 300
                        SplitView.minimumHeight: doctorPage.compact ? 176 : 210
                        onSelected: source => window.selectedAccount = source
                        onReadEmails: accounts => doctorInbox.showAccounts(accounts)
                        resetAllowed: resetLocal.safe
                        onRemoveAllRequested: resetLocal.ask(false)
                        onExportAccounts: accounts => accountBackup.exportSelection(accounts)
                        onReviewLinks: (accounts, revoke) => driveLinks.show(accounts, revoke)
                    }
                    DoctorTree {
                        id: doctorTree
                        web: window.preferences.accountWeb
                        zoom: window.interfaceScale
                        onUploadUnavailable: missingUpload.open()
                        toolHeight: doctorPage.panelSize
                        toolGap: doctorPage.gap
                        horizontalPadding: accountList.horizontalPadding
                        sessions: window.sessions
                        colors: theme
                        book: window.accountBook
                        account: window.currentAccount
                        visible: accountList.hasCurrent && !!account && account.accountName.length > 0
                        SplitView.minimumHeight: 106
                        SplitView.fillHeight: true
                        onOpenAccount: accountList.close()
                        onReadEmails: accounts => doctorInbox.showAccounts(accounts)
                        onReviewLinks: (accounts, revoke) => driveLinks.show(accounts, revoke)
                        onDownloadQueued: {
                            transferTabs.currentIndex = 0
                            window.page = 0
                            transferList.showLatest()
                        }
                    }
                }
                AccountPage {
                    id: accountDetails
                    objectName: "doctorDetails"
                    Layout.minimumWidth: 0
                    Layout.minimumHeight: 0
                    shareDefault: window.preferences.uploadPublicLinks
                    splitFolderMiB: window.preferences.splitFolderMiB
                    metadataDefault: window.preferences.uploadMetadata
                    verifyPartsDefault: window.preferences.verifySplitParts
                    onManageTarget: (target, files, draft) => {
                        pendingUploadDraft = draft
                        pendingSources = Array.from(files)
                        window.page = 2
                        const index = window.sessions.indexOf(target)
                        if (index >= 0 && target.accountName.length) {
                            window.selectedAccount = index
                            accountList.close()
                        } else window.openUploadLogin()
                    }
                    onCancelFilePreparation: target => transferList.cancelPreparation(target)
                    onBatchStarted: target => {
                        const index = window.sessions.indexOf(target)
                        if (index >= 0) window.selectedAccount = index
                        transferTabs.currentIndex = 1
                        window.page = 0
                    }
                    visible: !accountList.expanded
                    Layout.fillHeight: true
                    Layout.fillWidth: true
                    colors: theme
                    sessions: window.sessions
                    book: window.accountBook
                    account: window.currentAccount
                }
            }

            Item {
                id: proxyPane
                ScrollView {
                    id: proxyView
                    objectName: "proxyView"
                    anchors.fill: parent
                    contentWidth: availableWidth
                    clip: true
                    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                    // Use the outer gutter for overflow. Never shrink the page
                    // based on its height: labels wrap based on its width.
                    ScrollBar.vertical: ScrollBar {
                        policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                        parent: proxyPane
                        x: proxyPane.width + 1
                        height: proxyPane.height
                    }
                    ColumnLayout {
                        width: proxyView.availableWidth
                        ProxyPage {
                            accountBook: window.accountBook
                            sessions: window.sessions
                            publicQuotaTime: window.transferController.publicQuotaTime
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            Layout.minimumHeight: proxyView.availableHeight
                            onRequestDefaults: restoreDialog.ask(true)
                            preferences: window.preferences
                            colors: theme
                            proxies: window.proxyController
                        }
                    }
                }
            }

            ColumnLayout {
                spacing: 12

                RowLayout {
                    Layout.fillWidth: true
                    SectionTitle {
                        symbol: "settings"
                        Layout.fillWidth: true
                        text: qsTr("Settings")
                        color: theme.text
                    }
                }

                ScrollView {
                    ScrollBar.vertical.policy: ScrollBar.vertical.size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                    id: settingsView
                    objectName: "settingsView"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.minimumHeight: 0
                    Layout.minimumWidth: 0
                    contentWidth: availableWidth
                    contentHeight: preferencesForm.implicitHeight
                    padding: 18
                    clip: true
                    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                    background: Item {
                        Rectangle {
                            width: parent.width
                            height: Math.min(parent.height, preferencesForm.implicitHeight +
                                             settingsView.topPadding + settingsView.bottomPadding)
                            color: theme.surface
                            radius: 13
                            border.color: theme.line
                        }
                    }

                    ColumnLayout {
                        id: preferencesForm
                        objectName: "preferencesForm"
                        readonly property real fieldWidth: Math.min(280, Math.round(width * 0.52))
                        width: settingsView.availableWidth
                        spacing: 8

                        SettingsSection {
                            objectName: "generalSettings"
                            visible: window.settingsSection === 0
                            SettingsColumns {
                                SettingsLane {
                                    RowLayout {
                                        Layout.fillWidth: true
                                        Layout.bottomMargin: 4
                                        spacing: 9
                                        AppIcon { symbol: "settings"; ink: theme.muted }
                                        Label {
                                            text: qsTr("General")
                                            color: theme.text
                                            font.pixelSize: 19
                                            font.weight: Font.DemiBold
                                        }
                                    }
                                    RowLayout {
                                        Layout.fillWidth: true
                                        Layout.maximumWidth: theme.settingsLaneWidth
                                        Layout.alignment: Qt.AlignLeft
                                        spacing: 12
                                        Label {
                                            Layout.minimumWidth: 0
                                            wrapMode: Text.Wrap
                                            Layout.fillWidth: true
                                            font.weight: Font.DemiBold
                                            text: qsTr("Language")
                                            color: theme.text
                                        }
                                        AppComboBox {
                                            id: languagePicker
                                            objectName: "interfaceLanguage"
                                            helpText: qsTranslate("SettingsHelp", "Change the interface language without stopping transfers.")
                                            Layout.preferredWidth: preferencesForm.fieldWidth
                                            Layout.minimumWidth: 0
                                            colors: theme
                                            zoom: window.interfaceScale
                                            model: window.preferences.languageNames
                                            // Reapply the selection when a translated model replaces the old list.
                                            currentIndex: model.length ? window.preferences.languageIndex : -1
                                            Accessible.name: qsTr("Language")
                                            onActivated: {
                                                translationRow.failed = false
                                                window.preferences.languageIndex = currentIndex
                                            }
                                        }
                                    }
                                    ColumnLayout {
                                        id: translationRow
                                        property bool failed: false
                                        Layout.fillWidth: true
                                        Layout.maximumWidth: theme.settingsLaneWidth
                                        Layout.alignment: Qt.AlignLeft
                                        spacing: 5
                                        AppButton {
                                            objectName: "loadTranslation"
                                            Layout.alignment: Qt.AlignRight
                                            Layout.preferredWidth: languagePicker.width
                                            Layout.minimumWidth: 0
                                            colors: theme
                                            text: qsTr("Load translation") + " (.qm)"
                                            helpText: qsTr("Only load translation files you trust.")
                                            onClicked: translationPicker.open()
                                        }
                                        RowLayout {
                                            Layout.fillWidth: true
                                            visible: window.preferences.translationFile.length > 0
                                            Label {
                                                Layout.fillWidth: true
                                                Layout.minimumWidth: 0
                                                text: window.preferences.translationFile
                                                textFormat: Text.PlainText
                                                elide: Text.ElideMiddle
                                                color: theme.text
                                            }
                                            AppButton {
                                                objectName: "clearTranslation"
                                                visible: window.preferences.translationFile.length > 0
                                                colors: theme
                                                text: qsTr("Reset")
                                                onClicked: {
                                                    translationRow.failed = false
                                                    window.preferences.clearTranslation()
                                                }
                                            }
                                        }
                                        AppSwitch {
                                            objectName: "keepTranslation"
                                            colors: theme
                                            wrapLabel: true
                                            Layout.fillWidth: true
                                            Layout.minimumWidth: 0
                                            visible: window.preferences.translationFile.length > 0
                                            text: qsTr("Keep a local copy for future sessions")
                                            checked: window.preferences.translationKept
                                            onToggled: {
                                                translationRow.failed = false
                                                window.preferences.keepTranslation(checked)
                                            }
                                        }
                                        Label {
                                            Layout.fillWidth: true
                                            visible: text.length > 0
                                            wrapMode: Text.Wrap
                                            textFormat: Text.PlainText
                                            color: translationRow.failed || window.preferences.translationError ? theme.accent : theme.muted
                                            text: translationRow.failed ? qsTr("Cannot load the translation file.") :
                                                  window.preferences.translationError ? qsTr("Could not update or restore the saved translation.") :
                                                  window.preferences.savedTranslation.length > 0
                                                      ? qsTr("Saved for next launch: %1").arg(window.preferences.savedTranslation)
                                                      : window.preferences.translationFile.length ? qsTr("Only load translation files you trust.") : ""
                                        }
                                    }
                                    SettingsLine {}
                                    RowLayout {
                                        Layout.fillWidth: true
                                        Layout.maximumWidth: theme.settingsLaneWidth
                                        Layout.alignment: Qt.AlignLeft
                                        spacing: 12

                                        Label {
                                            Layout.minimumWidth: 0
                                            wrapMode: Text.Wrap
                                            Layout.fillWidth: true
                                            text: qsTr("Appearance")
                                            font.weight: Font.DemiBold
                                            color: theme.text
                                        }

                                        AppComboBox {
                                            id: appearancePicker
                                            objectName: "appearancePicker"
                                            helpText: qsTranslate("SettingsHelp", "Follow the system theme or choose light or dark mode.")
                                            Layout.preferredWidth: preferencesForm.fieldWidth
                                            Layout.minimumWidth: 0
                                            colors: theme
                                            zoom: window.interfaceScale

                                            model: [qsTr("System"), qsTr("Dark"), qsTr("Light")]
                                            currentIndex: window.preferences.appearance
                                            Accessible.name: qsTr("Appearance")
                                            onActivated: window.preferences.appearance = currentIndex
                                        }
                                    }
                                    GridLayout {
                                        Layout.fillWidth: true
                                        Layout.maximumWidth: theme.settingsLaneWidth
                                        Layout.alignment: Qt.AlignLeft
                                        columns: width < zoomLabel.implicitWidth + zoomControls.implicitWidth + columnSpacing ? 1 : 2
                                        columnSpacing: 12
                                        rowSpacing: 8

                                        Label {
                                            id: zoomLabel
                                            wrapMode: Text.Wrap
                                            Layout.fillWidth: true
                                            text: qsTr("Interface zoom")
                                            font.weight: Font.DemiBold
                                            color: theme.text
                                        }

                                        RowLayout {
                                            id: zoomControls
                                            Layout.alignment: Qt.AlignLeft
                                            Layout.preferredWidth: Math.max(implicitWidth, preferencesForm.fieldWidth)
                                            Layout.maximumWidth: Layout.preferredWidth
                                            spacing: 8

                                            AppButton {
                                                objectName: "zoomOut"
                                                helpText: qsTr("Zoom out") + " (−10%)"
                                                implicitWidth: 42
                                                colors: theme
                                                text: "−"
                                                Accessible.name: qsTr("Zoom out")
                                                enabled: window.preferences.zoomPercent > window.preferences.minimumZoom
                                                onClicked: window.preferences.adjustZoom(-10)
                                            }

                                            Label {
                                                objectName: "zoomValue"
                                                Layout.minimumWidth: 46
                                                horizontalAlignment: Text.AlignHCenter
                                                text: qsTr("%1%").arg(window.preferences.zoomPercent)
                                                color: theme.text
                                            }

                                            AppButton {
                                                objectName: "zoomIn"
                                                helpText: qsTr("Zoom in") + " (+10%)"
                                                implicitWidth: 42
                                                colors: theme
                                                text: "+"
                                                Accessible.name: qsTr("Zoom in")
                                                enabled: window.preferences.zoomPercent < window.preferences.maximumZoom
                                                onClicked: window.preferences.adjustZoom(10)
                                            }

                                            AppButton {
                                                objectName: "resetZoom"
                                                helpText: qsTr("Reset interface zoom") + " (100%)"
                                                Layout.fillWidth: true
                                                colors: theme
                                                text: qsTr("Reset")
                                                Accessible.name: qsTr("Reset interface zoom")
                                                enabled: window.preferences.zoomPercent !== 100
                                                onClicked: window.preferences.zoomPercent = 100
                                            }
                                        }
                                    }
                                    SettingsLine {}
                                    AppSwitch {
                                        colors: theme
                                        wrapLabel: true
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        visible: window.preferences.trayAvailable
                                        text: qsTr("Show icon in system tray")
                                        checked: window.preferences.trayEnabled
                                        helpText: qsTranslate("SettingsHelp", "Keep transfers running in the tray when you close the window.")
                                        onToggled: window.preferences.trayEnabled = checked
                                    }
                                    AppSwitch {
                                        objectName: "copyNotifications"
                                        helpText: qsTranslate("SettingsHelp", "Show a brief notice when an item is copied to the clipboard.")
                                        colors: theme
                                        wrapLabel: true
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        text: qsTr("Show confirmation when copying")
                                        checked: window.preferences.copyNotifications
                                        onToggled: window.preferences.copyNotifications = checked
                                    }
                                    AppSwitch {
                                        objectName: "transferNotifications"
                                        helpText: qsTranslate("SettingsHelp", "Show a desktop notification when the queue finishes.")
                                        colors: theme
                                        wrapLabel: true
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        visible: window.preferences.trayAvailable
                                        enabled: window.preferences.trayEnabled
                                        text: qsTr("Notify in the system tray when transfers finish")
                                        checked: window.preferences.transferNotifications
                                        onToggled: window.preferences.transferNotifications = checked
                                    }
                                    AppSwitch {
                                        objectName: "exitAfterTransfers"
                                        helpText: qsTranslate("SettingsHelp", "Close the app once all transfers have succeeded. A failed transfer keeps it open.")
                                        colors: theme
                                        wrapLabel: true
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        text: qsTr("Exit when all transfers finish successfully")
                                        checked: window.preferences.exitAfterTransfers
                                        onToggled: window.preferences.exitAfterTransfers = checked
                                    }
                                }
                                SettingsDivider {}
                                SettingsLane {
                                    AppButton {
                                        id: generalProxyToggle
                                        objectName: "generalProxyTitle"
                                        colors: theme
                                        Layout.fillWidth: true
                                        Layout.maximumWidth: theme.settingsLaneWidth
                                        Layout.alignment: Qt.AlignLeft
                                        visible: !!window.streaming
                                        checkable: true
                                        checked: false
                                        text: qsTr("General proxy")
                                        symbol: checked ? "up" : "chevron"
                                    }
                                    ColumnLayout {
                                        id: generalProxy
                                        Layout.maximumWidth: theme.settingsLaneWidth
                                        Layout.alignment: Qt.AlignLeft
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        visible: generalProxyToggle.checked && !!window.streaming
                                        spacing: 8
                                        property int editing: -1
                                        function loadProfile(index) {
                                            editing = index
                                            const p = window.streaming.profile(index)
                                            pname.text = p.name || ""
                                            phost.text = p.host || ""
                                            pport.text = String(p.port || 8080)
                                            ptype.currentIndex = Math.max(0, ptype.schemes.indexOf(p.protocol || "http"))
                                            puser.text = p.user || ""
                                            ppass.text = ""
                                            pstatus.text = p.auth ? qsTr("Re-enter the password to edit") : ""
                                        }
                                        AppComboBox {
                                            id: profileList
                                            objectName: "generalProxyList"
                                            colors: theme; zoom: window.interfaceScale
                                            Layout.fillWidth: true
                                            model: [qsTr("Direct connection")].concat(window.streaming ? Array.from(window.streaming.profiles) : [])
                                            property int wanted: window.streaming ? window.streaming.selected + 1 : 0
                                            currentIndex: wanted
                                            // Qt resets currentIndex when replacing a string-list model.
                                            // Reapply the intended profile after the model has settled.
                                            onModelChanged: Qt.callLater(restoreSelection)
                                            Component.onCompleted: {
                                                if (wanted > 0 && window.streaming && window.streaming.profile)
                                                    generalProxy.loadProfile(wanted - 1)
                                            }
                                            function restoreSelection() {
                                                if (wanted >= 0 && wanted < count) currentIndex = wanted
                                            }
                                            onActivated: {
                                                wanted = currentIndex
                                                generalProxy.loadProfile(currentIndex - 1)
                                            }
                                        }
                                        property int choices: window.streaming ? window.streaming.mask : 0
                                        property bool every: window.streaming ? window.streaming.all : false
                                        readonly property bool configured: profileList.currentIndex > 0
                                        GridLayout {
                                            Layout.fillWidth: true
                                            columns: width < 330 ? 1 : 2
                                            columnSpacing: 12
                                            rowSpacing: 4
                                            AppSwitch {
                                                objectName: "generalProxyAll"
                                                Layout.fillWidth: true
                                                Layout.minimumWidth: 0
                                                colors: theme
                                                text: qsTr("All")
                                                enabled: generalProxy.configured
                                                checked: enabled && generalProxy.every
                                                onToggled: generalProxy.every = checked
                                            }
                                            Repeater {
                                                model: [qsTr("Downloads"), qsTr("Uploads"), "MegaDoctor", qsTr("Streaming"), qsTr("Other services")]
                                                delegate: AppSwitch {
                                                    required property int index
                                                    required property string modelData
                                                    readonly property int bit: [1,2,8,4,16][index]
                                                    objectName: "generalProxyScope" + index
                                                    text: modelData
                                                    Layout.fillWidth: true
                                                    Layout.minimumWidth: 0
                                                    colors: theme
                                                    enabled: generalProxy.configured && !generalProxy.every
                                                    checked: generalProxy.configured && (generalProxy.every || (generalProxy.choices & bit) !== 0)
                                                    onToggled: generalProxy.choices = checked ? generalProxy.choices | bit : generalProxy.choices & ~bit
                                                    helpText: index === 4 ? qsTr("GitHub, mail.tm, proxy feeds and other services") : ""
                                                }
                                            }
                                        }
                                        RowLayout {
                                            AppButton {
                                                colors: theme; text: qsTr("Apply")
                                                onClicked: pstatus.text = window.streaming.choose(profileList.currentIndex - 1,generalProxy.every,generalProxy.choices) ? window.appliedNotice : window.netError
                                            }
                                            AppButton { colors: theme; text: qsTr("New"); onClicked: generalProxy.loadProfile(-1) }
                                            AppButton { colors: theme; text: qsTr("Edit"); enabled: profileList.currentIndex > 0; onClicked: generalProxy.loadProfile(profileList.currentIndex - 1) }
                                            AppButton {
                                                colors: theme; text: qsTr("Remove"); enabled: profileList.currentIndex > 0
                                                onClicked: {
                                                    window.streaming.remove(profileList.currentIndex - 1)
                                                    generalProxy.loadProfile(-1)
                                                    profileList.wanted = window.streaming.selected + 1
                                                    profileList.restoreSelection()
                                                    pstatus.text = window.appliedNotice
                                                }
                                            }
                                        }
                                        RowLayout {
                                            AppTextField { id: pname; colors: theme; Layout.fillWidth: true; placeholderText: qsTr("Profile name") }
                                            AppComboBox {
                                                id: ptype
                                                objectName: "generalProxyType"
                                                colors: theme
                                                zoom: window.interfaceScale
                                                readonly property var schemes: ["http", "socks5h", "https", "socks4a"]
                                                readonly property string protocol: schemes[currentIndex] || ""
                                                model: ["HTTP", "SOCKS5", "HTTPS", "SOCKS4a"]
                                                Layout.preferredWidth: 128
                                                onActivated: ppass.text = ""
                                            }
                                        }
                                        RowLayout {
                                            AppTextField { id: phost; objectName: "generalProxyHost"; colors: theme; Layout.fillWidth: true; placeholderText: qsTr("Server / IP") }
                                            AppTextField { id: pport; objectName: "generalProxyPort"; colors: theme; Layout.preferredWidth: 90; text: "8080"; validator: IntValidator { bottom: 1; top: 65535 } }
                                        }
                                        RowLayout {
                                            AppTextField { id: puser; colors: theme; Layout.fillWidth: true; Layout.preferredWidth: 100; placeholderText: qsTr("User (optional)") }
                                            AppTextField { id: ppass; enabled: ptype.protocol !== "socks4a"; colors: theme; Layout.fillWidth: true; Layout.preferredWidth: 100; placeholderText: qsTr("Password"); echoMode: TextInput.Password }
                                        }
                                        RowLayout {
                                            AppButton {
                                                objectName: "testGeneralProxy"
                                                colors: theme
                                                text: qsTranslate("AutomationPage", "Test")
                                                enabled: !generalTest.pending && phost.text.trim().length > 0 && pport.acceptableInput
                                                onClicked: {
                                                    generalTest.cancelled = false
                                                    generalTest.pending = window.streaming.testProxy(generalProxy.editing, phost.text,
                                                        Number(pport.text), ptype.protocol, puser.text, ppass.text)
                                                    pstatus.text = generalTest.pending ? "" : window.netError
                                                    if (generalTest.pending) generalTest.open()
                                                }
                                            }
                                            AppButton {
                                                colors: theme; text: qsTr("Save profile")
                                                onClicked: {
                                                    if (window.streaming.save(generalProxy.editing,pname.text,phost.text,Number(pport.text),ptype.protocol,puser.text,ppass.text)) {
                                                        profileList.wanted = window.streaming.profiles.indexOf(pname.text.trim()) + 1
                                                        profileList.restoreSelection()
                                                        generalProxy.loadProfile(profileList.currentIndex - 1)
                                                        pstatus.text = qsTr("Saved. Apply to switch profiles.")
                                                    } else pstatus.text = window.netError
                                                }
                                            }
                                        }
                                        Dialog {
                                            id: generalTest
                                            objectName: "generalProxyTestDialog"
                                            property bool pending: false
                                            property bool cancelled: false
                                            parent: Overlay.overlay
                                            anchors.centerIn: parent
                                            modal: true
                                            focus: true
                                            width: Math.min(390, parent.width - 32)
                                            padding: 20
                                            closePolicy: Popup.CloseOnEscape
                                            onRejected: {
                                                cancelled = true
                                                window.streaming.cancelProxyTest()
                                            }
                                            background: Rectangle { radius: 14; color: theme.surface; border.color: theme.line }
                                            contentItem: ColumnLayout {
                                                spacing: 14
                                                Label {
                                                    objectName: "generalProxyTestTitle"
                                                    text: qsTr("Testing proxy…")
                                                    color: theme.text
                                                    font.bold: true
                                                    wrapMode: Text.Wrap
                                                    Layout.fillWidth: true
                                                }
                                                ProgressBar { objectName: "generalProxyBar"; Layout.fillWidth: true; indeterminate: generalTest.visible }
                                                AppButton {
                                                    colors: theme
                                                    text: qsTr("Cancel")
                                                    Layout.alignment: Qt.AlignRight
                                                    onClicked: generalTest.reject()
                                                }
                                            }
                                            Connections {
                                                target: window.streaming && window.streaming.testProxy ? window.streaming : null
                                                function onProxyTestFinished(result) {
                                                    generalTest.pending = false
                                                    generalTest.close()
                                                    if (!generalTest.cancelled) pstatus.text = result || window.netError
                                                }
                                            }
                                        }
                                        Label { id: pstatus; color: text.startsWith("✓") ? theme.success : theme.accent; Layout.fillWidth: true; visible: text.length > 0; wrapMode: Text.Wrap }
                                        Label { Layout.fillWidth: true; color: theme.muted; wrapMode: Text.Wrap; text: qsTr("SmartProxy takes priority for download and streaming data when enabled.") }
                                    }

                                    SettingsLine {}
                                    GridLayout {
                                        Layout.fillWidth: true
                                        Layout.maximumWidth: theme.settingsLaneWidth
                                        Layout.alignment: Qt.AlignLeft
                                        columnSpacing: 8
                                        columns: width < Math.max(exportSettings.implicitWidth, importSettings.implicitWidth) * 2 + columnSpacing ? 1 : 2
                                        enabled: window.proxyController.canEdit
                                        AppButton {
                                            id: exportSettings
                                            objectName: "settingsExport"
                                            Layout.fillWidth: true
                                            Layout.preferredWidth: 1
                                            colors: theme
                                            text: qsTr("Export settings")
                                            helpText: qsTr("Encrypted profile including accounts, passwords, proxies, queues, history and automation. Files are not included. The app will restart.").replace(/\. /g, ".\n")
                                            onClicked: { settingsFile.saving = true; settingsFile.open() }
                                        }
                                        AppButton {
                                            id: importSettings
                                            objectName: "settingsImport"
                                            Layout.fillWidth: true
                                            Layout.preferredWidth: 1
                                            colors: theme
                                            text: qsTr("Import settings")
                                            helpText: qsTr("Only restore trusted backups. This replaces the profile, merges proxies and restarts the app. Restored commands may run.").replace(/\. /g, ".\n")
                                            onClicked: { settingsFile.saving = false; settingsFile.open() }
                                        }
                                    }
                                    Label {
                                        id: backupResult
                                        Layout.fillWidth: true
                                        color: theme.muted
                                        font.pixelSize: 13
                                        wrapMode: Text.Wrap
                                        text: qsTr("Encrypted profile including accounts, passwords, proxies, queues, history and automation. Files are not included. The app will restart.")
                                    }
                                    SettingsLine {}
                                    AppButton {
                                        objectName: "restoreGeneralDefaults"
                                        helpText: qsTr("Accounts, history, queues, SmartProxy and automation will be kept.")
                                        centerIcon: true
                                        colors: theme
                                        Layout.fillWidth: true
                                        Layout.maximumWidth: theme.settingsLaneWidth
                                        Layout.alignment: Qt.AlignLeft
                                        symbol: "retry"
                                        text: qsTr("Restore defaults")
                                        onClicked: restoreDialog.ask(false)
                                    }
                                    SettingsLine {}
                                    AppButton {
                                        id: resetAll
                                        objectName: "resetEverything"
                                        primary: true
                                        colors: theme
                                        enabled: resetLocal.safe
                                        Layout.fillWidth: true
                                        Layout.maximumWidth: theme.settingsLaneWidth
                                        Layout.alignment: Qt.AlignLeft
                                        text: qsTranslate("AccountSecurity", "Reset MegaBasterd2")
                                        helpText: qsTranslate("AccountSecurity", "The app will close and remove local accounts, sessions and cache.")
                                            + "\n" + qsTranslate("AccountSecurity", "History, settings and proxies will also be deleted.")
                                        onClicked: resetLocal.ask(true)
                                    }
                                }
                            }
                        }

                        SettingsSection {
                            objectName: "downloadSettings"
                            visible: window.settingsSection === 1
                            RowLayout {
                                Layout.fillWidth: true
                                Layout.bottomMargin: 4
                                spacing: 9
                                AppIcon { symbol: "download"; ink: theme.download }
                                Label {
                                    text: qsTranslate("QueueView", "Downloads")
                                    color: theme.text
                                    font.pixelSize: 19
                                    font.weight: Font.DemiBold
                                }
                            }
                            SettingsColumns {
                                SettingsLane {
                                    RowLayout {
                                        Layout.fillWidth: true
                                        Layout.maximumWidth: theme.settingsLaneWidth
                                        Layout.alignment: Qt.AlignLeft
                                        spacing: 10
                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            Layout.minimumWidth: 0
                                            spacing: 4
                                            Label {
                                                Layout.fillWidth: true
                                                wrapMode: Text.Wrap
                                                text: qsTr("Download folder")
                                                font.weight: Font.DemiBold
                                                color: theme.text
                                            }
                                            Label {
                                                Layout.fillWidth: true
                                                Layout.minimumWidth: 0
                                                text: window.preferences.destinationText
                                                textFormat: Text.PlainText
                                                color: theme.muted
                                                elide: Text.ElideMiddle
                                                ToolTip.visible: truncated && pathHover.hovered
                                                ToolTip.text: text
                                                HoverHandler { id: pathHover }
                                            }
                                        }
                                        AppButton {
                                            objectName: "chooseDownloadFolder"
                                            helpText: qsTr("Choose download folder")
                                            text: qsTr("Change…")
                                            colors: theme
                                            implicitHeight: 34
                                            onClicked: downloadDirectory.open()
                                        }
                                    }
                                    PrivacyNote {
                                        id: folderAccessNote
                                        objectName: "destinationPrivacyNote"
                                        readonly property bool custom: window.preferences.temporaryFolderText.length > 0
                                        readonly property bool inspecting: window.page === 4 && window.settingsSection === 1
                                        readonly property string currentPath: custom ? window.preferences.temporaryFolderText : window.preferences.destinationText
                                        onInspectingChanged: if (inspecting) window.preferences.checkFolderAccess()
                                        onCurrentPathChanged: if (inspecting) window.preferences.checkFolderAccess()
                                        visible: !custom && window.preferences.sharedDownloadFolder
                                        text: qsTr("Other users with access to this folder may be able to read partial downloads.")
                                    }
                                    RowLayout {
                                        Layout.fillWidth: true
                                        Layout.maximumWidth: theme.settingsLaneWidth
                                        Layout.alignment: Qt.AlignLeft
                                        spacing: 10
                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            Layout.minimumWidth: 0
                                            spacing: 4
                                            Label {
                                                Layout.fillWidth: true
                                                wrapMode: Text.Wrap
                                                font.weight: Font.DemiBold
                                                color: theme.text
                                                text: qsTr("Temporary folder for new downloads")
                                            }
                                            Label {
                                                objectName: "temporaryFolderPath"
                                                Layout.fillWidth: true
                                                Layout.minimumWidth: 0
                                                text: window.preferences.temporaryFolderText || qsTr("Same as download folder")
                                                textFormat: Text.PlainText
                                                elide: Text.ElideMiddle
                                                color: theme.muted
                                                ToolTip.visible: truncated && temporaryHover.hovered
                                                ToolTip.text: text
                                                HoverHandler { id: temporaryHover }
                                            }
                                        }
                                        AppButton {
                                            objectName: "resetTemporaryFolder"
                                            helpText: qsTr("Same as download folder")
                                            visible: window.preferences.temporaryFolderText !== ""
                                            text: qsTr("Reset")
                                            colors: theme
                                            implicitHeight: 34
                                            onClicked: {
                                                temporaryError.visible = false
                                                window.preferences.resetTemporaryFolder()
                                            }
                                        }
                                        AppButton {
                                            objectName: "chooseTemporaryFolder"
                                            helpText: qsTranslate("SettingsHelp", "Store incomplete downloads here. Choose a local disk with enough free space.")
                                            text: qsTr("Change…")
                                            Accessible.name: qsTr("Temporary folder for new downloads")
                                            colors: theme
                                            implicitHeight: 34
                                            onClicked: temporaryDirectory.open()
                                        }
                                    }
                                    Label {
                                        id: temporaryError
                                        visible: false
                                        Layout.fillWidth: true
                                        wrapMode: Text.Wrap
                                        text: qsTr("Choose a writable local folder.")
                                        color: theme.accent
                                    }
                                    PrivacyNote {
                                        objectName: "temporaryPrivacyNote"
                                        visible: folderAccessNote.custom && window.preferences.sharedDownloadFolder
                                        text: folderAccessNote.text
                                    }
                                    AppSwitch {
                                        objectName: "trustRecoveryGroup"
                                        colors: theme
                                        visible: Qt.platform.os !== "windows"
                                        wrapLabel: true
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        text: qsTr("Allow group access to decrypted partial downloads (trusted groups only)")
                                        checked: window.preferences.trustRecoveryGroup
                                        onToggled: window.preferences.trustRecoveryGroup = checked
                                    }
                                    PrivacyNote {
                                        objectName: "groupPrivacyNote"
                                        visible: Qt.platform.os !== "windows" && window.preferences.trustRecoveryGroup &&
                                                 !window.preferences.sharedDownloadFolder
                                        text: folderAccessNote.text
                                    }
                                    DownloadAccountPicker {
                                        batch: false
                                        Layout.maximumWidth: theme.settingsLaneWidth
                                        Layout.alignment: Qt.AlignLeft
                                    }
                                    SettingsLine {}
                                    TransferLimits { uploading: false }
                                }
                                SettingsDivider {}
                                SettingsLane {
                                    AppSwitch {
                                        id: reconnectIdle
                                        objectName: "recoverDownloads"
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        wrapLabel: true
                                        colors: theme
                                        text: qsTr("Reconnect stalled downloads")
                                        helpText: qsTr("Pauses and service wait times do not count.")
                                        checked: window.preferences.recoverDownloads
                                        onToggled: window.preferences.recoverDownloads = checked
                                    }
                                    SettingStepper {
                                        colors: theme
                                        preferences: window.preferences
                                        Layout.leftMargin: 54
                                        enabled: reconnectIdle.checked
                                        opacity: enabled ? 1 : 0.6
                                        title: qsTr("Minutes without progress")
                                        setting: "downloadIdleMinutes"
                                        helpText: qsTr("Reconnect stalled downloads") + ". " + qsTr("Pauses and service wait times do not count.")
                                        maximum: 60
                                    }
                                    SettingsLine {}
                                    AppSwitch {
                                        objectName: "autoFolders"
                                        helpText: qsTranslate("SettingsHelp", "Queue all files in a folder link without opening the selection dialog.")
                                        colors: theme
                                        wrapLabel: true
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        text: qsTr("Add entire folders without asking me to select files")
                                        checked: window.preferences.autoFolders
                                        onToggled: window.preferences.autoFolders = checked
                                    }
                                    AppSwitch {
                                        objectName: "reloadFolders"
                                        helpText: qsTranslate("SettingsHelp", "Request a fresh file list from MEGA instead of using the saved copy.")
                                        colors: theme
                                        wrapLabel: true
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        text: qsTr("Always reload folders from MEGA")
                                        checked: window.preferences.autoFolders || window.preferences.reloadFolders
                                        enabled: !window.preferences.autoFolders
                                        onToggled: window.preferences.reloadFolders = checked
                                    }
                                    AppSwitch {
                                        objectName: "autoMerge"
                                        helpText: qsTranslate("SettingsHelp", "Join numbered parts once the complete set has downloaded.")
                                        colors: theme
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        wrapLabel: true
                                        text: qsTr("Automatically merge downloaded parts")
                                        checked: window.preferences.autoMerge
                                        onToggled: window.preferences.autoMerge = checked
                                    }
                                    AppSwitch {
                                        objectName: "deleteJoinedParts"
                                        helpText: qsTranslate("SettingsHelp", "Keep the merged file and remove its parts only after verification succeeds.")
                                        colors: theme
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        Layout.leftMargin: 54
                                        wrapLabel: true
                                        visible: window.preferences.autoMerge
                                        text: qsTr("Delete downloaded parts after successful verification")
                                        checked: window.preferences.deleteJoinedParts
                                        onToggled: window.preferences.deleteJoinedParts = checked
                                    }
                                    AppSwitch {
                                        objectName: "keepCrypterParts"
                                        helpText: qsTranslate("SettingsHelp", "Retain partial data so you can resume a cancelled download.")
                                        colors: theme
                                        wrapLabel: true
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        text: qsTr("Keep downloaded blocks when cancelling")
                                        checked: window.preferences.keepCrypterParts
                                        onToggled: window.preferences.keepCrypterParts = checked
                                    }
                                    AppSwitch {
                                        objectName: "freezeDownloads"
                                        helpText: qsTr("New transfers wait in the queue until you unfreeze them.")
                                        colors: theme
                                        wrapLabel: true
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        text: qsTr("Freeze new downloads")
                                        checked: window.preferences.freezeDownloads
                                        onToggled: window.preferences.freezeDownloads = checked
                                    }
                                    AppSwitch {
                                        objectName: "keepFinishedDownloads"
                                        helpText: qsTr("Completed, failed and cancelled transfers stay here until cleared. History is preserved.")
                                        colors: theme
                                        wrapLabel: true
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        text: qsTr("Keep finished transfers in the list")
                                        checked: window.preferences.keepFinishedDownloads
                                        onToggled: window.preferences.keepFinishedDownloads = checked
                                    }
                                    AppSwitch {
                                        objectName: "monitorClipboard"
                                        helpText: qsTranslate("SettingsHelp", "Look for supported download links in copied text.")
                                        colors: theme
                                        wrapLabel: true
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        text: qsTr("Detect links on the clipboard")
                                        checked: window.preferences.clipboardEnabled
                                        onToggled: window.preferences.clipboardEnabled = checked
                                    }
                                    AppSwitch {
                                        id: watchToggle
                                        objectName: "watchEnabled"
                                        helpText: qsTr("After queuing all links, TXT files move to the processed subfolder.")
                                        colors: theme
                                        wrapLabel: true
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        text: qsTr("Watch a folder for TXT files with download links")
                                        checked: window.preferences.watchEnabled
                                        onToggled: {
                                            watchInvalid.visible = false
                                            if (checked && !window.preferences.watchPath.length) {
                                                checked = Qt.binding(() => window.preferences.watchEnabled)
                                                watchDirectory.open()
                                            } else {
                                                window.preferences.watchEnabled = checked
                                            }
                                        }
                                    }
                                    Label {
                                        id: watchInvalid
                                        visible: false
                                        Layout.fillWidth: true
                                        wrapMode: Text.Wrap
                                        color: theme.accent
                                        text: qsTr("Choose a writable folder outside the download folder.")
                                    }
                                    ColumnLayout {
                                        visible: window.preferences.watchEnabled
                                        Layout.fillWidth: true
                                        Layout.maximumWidth: theme.settingsLaneWidth
                                        Layout.alignment: Qt.AlignLeft
                                        spacing: 6
                                        RowLayout {
                                            Layout.fillWidth: true
                                            Label {
                                                Layout.fillWidth: true
                                                Layout.minimumWidth: 0
                                                elide: Text.ElideMiddle
                                                color: theme.muted
                                                textFormat: Text.PlainText
                                                text: window.preferences.watchPath
                                                ToolTip.visible: truncated && watchHover.hovered
                                                ToolTip.text: text
                                                HoverHandler { id: watchHover }
                                            }
                                            AppButton {
                                                objectName: "chooseWatchFolder"
                                                helpText: qsTr("Choose a writable folder outside the download folder.")
                                                colors: theme
                                                text: qsTr("Change…")
                                                implicitHeight: 34
                                                onClicked: watchDirectory.open()
                                            }
                                        }
                                        RowLayout {
                                            Layout.fillWidth: true
                                            Layout.maximumWidth: 280
                                            Layout.alignment: Qt.AlignLeft
                                            Label {
                                                id: watchLabel
                                                Layout.fillWidth: true
                                                wrapMode: Text.Wrap
                                                text: qsTr("Check interval (seconds)")
                                                color: theme.text
                                            }
                                            AppTextField {
                                                objectName: "watchInterval"
                                                helpText: qsTr("Watch a folder for TXT files with download links") + " / " + watchLabel.text
                                                colors: theme
                                                Layout.preferredWidth: 100
                                                implicitHeight: 34
                                                horizontalAlignment: TextInput.AlignRight
                                                inputMethodHints: Qt.ImhDigitsOnly
                                                validator: RegularExpressionValidator { regularExpression: /[0-9]{0,4}/ }
                                                Accessible.name: watchLabel.text
                                                text: String(window.preferences.watchInterval)
                                                onEditingFinished: {
                                                    if (text.length) window.preferences.watchInterval = Number(text)
                                                    text = Qt.binding(() => String(window.preferences.watchInterval))
                                                }
                                            }
                                        }
                                        Label {
                                            Layout.fillWidth: true
                                            wrapMode: Text.Wrap
                                            color: theme.muted
                                            font.pixelSize: 13
                                            text: qsTr("After queuing all links, TXT files move to the processed subfolder.")
                                        }
                                        Label {
                                            Layout.fillWidth: true
                                            wrapMode: Text.WrapAnywhere
                                            visible: window.preferences.watchError.length > 0
                                            textFormat: Text.PlainText
                                            color: theme.accent
                                            text: qsTr("Could not process %1").arg(window.preferences.watchError)
                                        }
                                    }
                                }
                            }
                            SettingsLine {}
                            AppButton {
                                id: sidDisclosure
                                objectName: "sidDisclosure"
                                colors: theme
                                checkable: true
                                Layout.alignment: Qt.AlignLeft
                                text: (checked ? "▾  " : "▸  ") + qsTr("MegaCrypter permissions (SID)")
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.maximumWidth: theme.settingsLaneWidth
                                spacing: 8
                                visible: sidDisclosure.checked
                                Label {
                                    Layout.fillWidth: true; wrapMode: Text.Wrap; color: theme.muted
                                    text: qsTr("Downloads and streaming use the selected account only for MEGA and authorized domains. Other MegaCrypter links open without an account.")
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    AppTextField {
                                        id: sidHost
                                        objectName: "sidHost"
                                        colors: theme
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        placeholderText: "megacrypter.example.org"
                                        maximumLength: 253
                                        readonly property string domain: text.trim().toLowerCase()
                                    }
                                    AppButton {
                                        colors: theme
                                        objectName: "sidReview"
                                        text: qsTr("Review…")
                                        enabled: sidHost.domain.length > 0 && !!window.streaming && window.streaming.validDomain(sidHost.domain)
                                                 && !window.streaming.sidDomains.includes(sidHost.domain)
                                        onClicked: {
                                            sidWarning.domain = sidHost.domain
                                            sidWarning.open()
                                        }
                                    }
                                }
                                Label {
                                    id: sidError
                                    Layout.fillWidth: true; wrapMode: Text.Wrap; color: theme.accent
                                    visible: false
                                    text: qsTr("Could not save this permission.")
                                }
                                Repeater {
                                    model: window.streaming && window.streaming.sidDomains || []
                                    delegate: RowLayout {
                                        required property string modelData
                                        Layout.fillWidth: true
                                        Label {
                                            Layout.fillWidth: true; textFormat: Text.PlainText
                                            wrapMode: Text.WrapAnywhere; text: modelData; color: theme.text
                                        }
                                        AppButton {
                                            colors: theme; text: qsTr("Revoke")
                                            onClicked: sidError.visible = !window.streaming.permit(modelData, false)
                                        }
                                    }
                                }
                                PrivacyNote {
                                    objectName: "sidPrivacyNote"
                                    visible: (window.streaming && window.streaming.sidDomains || []).length > 0
                                    text: qsTr("When you use an account, authorized sites can use your MEGA session and quota.")
                                }
                            }
                        }

                        SettingsSection {
                            objectName: "uploadSettings"
                            visible: window.settingsSection === 2
                            RowLayout {
                                Layout.fillWidth: true
                                Layout.bottomMargin: 4
                                spacing: 9
                                AppIcon { symbol: "upload"; ink: theme.upload }
                                Label {
                                    text: qsTranslate("QueueView", "Uploads")
                                    color: theme.text
                                    font.pixelSize: 19
                                    font.weight: Font.DemiBold
                                }
                            }
                            SettingsColumns {
                                SettingsLane {
                                    TransferLimits { uploading: true }
                                    SettingsLine {}
                                    AppButton {
                                        objectName: "allocationExclusions"
                                        fitLabel: true
                                        helpText: qsTranslate("ImportAccountsDialog", "One account per line")
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        centerIcon: true
                                        colors: theme
                                        symbol: "accounts"
                                        text: qsTranslate("mb2::desktop::AccountBook", "Excluded from automatic allocation")
                                        enabled: !window.accountBook.busy && !window.accountController.uploadQueue.allocating
                                        onClicked: addressList.show()
                                    }
                                    AppSwitch {
                                        id: recoverSlow
                                        objectName: "recoverUploads"
                                        helpText: qsTr("Set a minimum speed above 0. Reconnect after 30 seconds below it, up to 10 times per file.")
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        wrapLabel: true
                                        colors: theme
                                        text: qsTr("Reconnect slow uploads")
                                        checked: window.preferences.recoverUploads
                                        onToggled: window.preferences.recoverUploads = checked
                                    }
                                    NumericLimit {
                                        visible: recoverSlow.checked
                                        Layout.leftMargin: 54
                                        setting: "slowUploadKiB"
                                        title: qsTr("Minimum speed")
                                    }
                                    Label {
                                        visible: recoverSlow.checked
                                        Layout.fillWidth: true
                                        wrapMode: Text.Wrap
                                        font.pixelSize: 13
                                        color: theme.muted
                                        text: qsTr("Set a minimum speed above 0. Reconnect after 30 seconds below it, up to 10 times per file.")
                                    }
                                }
                                SettingsDivider {}
                                SettingsLane {
                                    NumericLimit {
                                        Layout.maximumWidth: 468
                                        setting: "splitFolderMiB"
                                        title: qsTr("Split folder: maximum size per subfolder")
                                        unit: "MiB"
                                    }
                                    SettingsLine {}
                                    AppSwitch {
                                        objectName: "freezeUploads"
                                        helpText: qsTr("New transfers wait in the queue until you unfreeze them.")
                                        colors: theme
                                        wrapLabel: true
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        text: qsTr("Freeze new uploads")
                                        checked: window.preferences.freezeUploads
                                        onToggled: window.preferences.freezeUploads = checked
                                    }
                                    AppSwitch {
                                        objectName: "keepFinishedUploads"
                                        helpText: qsTr("Completed, failed and cancelled transfers stay here until cleared. History is preserved.")
                                        colors: theme
                                        wrapLabel: true
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        text: qsTr("Keep finished transfers in the list")
                                        checked: window.preferences.keepFinishedUploads
                                        onToggled: window.preferences.keepFinishedUploads = checked
                                    }
                                    AppSwitch {
                                        objectName: "uploadPublicLinks"
                                        colors: theme
                                        wrapLabel: true
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        text: qsTranslate("AccountPage", "Create public links after upload")
                                        helpText: qsTranslate("AccountPage", "Anyone with a link can access the corresponding file or folder.")
                                        checked: window.preferences.uploadPublicLinks
                                        onToggled: window.preferences.uploadPublicLinks = checked
                                    }
                                    PrivacyNote {
                                        objectName: "publicLinkPrivacyNote"
                                        visible: window.preferences.uploadPublicLinks
                                        text: qsTranslate("AccountPage", "Anyone with a link can access the corresponding file or folder.")
                                    }
                                    AppSwitch {
                                        objectName: "uploadPreviews"
                                        helpText: qsTranslate("SettingsHelp", "Generate previews for compatible photos and videos during upload.")
                                        colors: theme
                                        wrapLabel: true
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        text: qsTr("Create image and video thumbnails on upload")
                                        checked: window.preferences.uploadPreviews
                                        onToggled: window.preferences.uploadPreviews = checked
                                    }
                                    AppSwitch {
                                        objectName: "verifySplitPartsDefault"
                                        colors: theme
                                        wrapLabel: true
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        text: qsTranslate("UploadOptions", "Double-check parts against the original before deleting it")
                                        checked: window.preferences.verifySplitParts
                                        onToggled: window.preferences.verifySplitParts = checked
                                    }
                                    AppSwitch {
                                        objectName: "uploadMetadataDefault"
                                        helpText: qsTranslate("SettingsHelp", "Add a text file containing the media details to the upload.")
                                        colors: theme
                                        wrapLabel: true
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        text: qsTranslate("UploadOptions", "Upload metadata as TXT")
                                        checked: window.preferences.uploadMetadata
                                        onToggled: window.preferences.uploadMetadata = checked
                                    }
                                }
                            }
                        }
                    }
                }
            }

            PublicFolderPage {
                id: folderPage
                colors: theme
                folder: window.publicFolderController
                alwaysReload: window.preferences.reloadFolders
                batchProxy: window.batchProxy
                allowProxy: window.allowBatchProxy
                crypterOnly: window.onlyCrypterUsesProxy
                onProxyToggled: checked => window.batchProxyOverride = checked
                directory: batchDirectory
                onClosed: {
                    window.page = 0
                    // Return to the draft for corrections. A cancelled review
                    // must not silently add those links to a later batch.
                    if (linkField.text.length) window.openDownload()
                }
                onReviewNeeded: {
                    downloadEditor.close()
                    window.page = 5
                }
                onQueued: {
                    downloadEditor.close()
                    if (folderPage.stagedText === linkField.text && !folderPage.hadFailures) linkField.clear()
                    transferTabs.currentIndex = 0
                    window.page = 0
                    if (!folderPage.hadFailures) {
                        window.batchProxyOverride = null
                        window.batchAccountOverride = null
                        batchDirectory.reset()
                    }
                    transferList.showLatest()
                }
                proxies: window.proxyController
            }

            FileToolsPage {
                colors: theme
                tools: window.fileTools
                destination: window.preferences.destination
            }
            AutomationPage {
                colors: theme
                actions: window.preferences.automation
            }
            DiagnosticPage {
                colors: theme
                logModel: window.preferences.diagnostics
            }
            ColumnLayout {
                id: playbackPage
                spacing: 12
                readonly property var backend: window.streaming
                readonly property bool running: backend ? backend.active : false
                readonly property real level: backend ? backend.buffered / 1048576 : 0
                readonly property int capacity: Number(bufferSize.currentText) || 64
                SectionTitle { proxyScope: 4; symbol: "play"; text: qsTr("Streaming"); color: theme.text; Layout.fillWidth: true }
                Label {
                    Layout.fillWidth: true; color: theme.muted; wrapMode: Text.Wrap
                    text: qsTr("Paste text containing MEGA or MegaCrypter links. Each video gets its own playback link. Numbered .part files are joined automatically.")
                }
                AppTextScroll {
                    objectName: "streamingLinkScroll"
                    Layout.fillWidth: true
                    Layout.minimumHeight: 58
                    Layout.preferredHeight: Math.min(290, window.height / window.interfaceScale * (playerLinks.count ? 0.20 : 0.32))
                    AppTextArea {
                        id: videoLinks
                        objectName: "streamingLinks"
                        colors: theme
                        readOnly: playbackPage.running
                        opacity: readOnly ? 0.72 : 1
                        selectByMouse: true
                        wrapMode: TextEdit.WrapAnywhere
                        placeholderText: "https://mega.nz/file/…"
                        color: theme.text
                        padding: 14
                        background: Rectangle { radius: 10; color: theme.surface; border.color: theme.controlLine }
                    }
                }
                Item {
                    id: streamControls
                    Layout.fillWidth: true
                    readonly property bool stacked: width < streamOptions.implicitWidth + 12 + streamToggle.implicitWidth
                    implicitHeight: stacked ? streamOptions.height + 8 + streamToggle.height
                                            : Math.max(streamOptions.height, streamToggle.height)
                    RowLayout {
                        id: streamOptions
                        enabled: !playbackPage.running
                        Label { text: qsTr("Port"); color: theme.text }
                        AppTextField {
                            id: videoPort; objectName: "streamPort"; colors: theme; Layout.preferredWidth: 88
                            text: window.streaming ? String(window.streaming.port) : "8181"
                            validator: IntValidator { bottom: 1; top: 65535 }
                        }
                        Label { text: qsTr("Buffer (MiB)"); color: theme.text }
                        AppComboBox {
                            id: bufferSize; colors: theme; zoom: window.interfaceScale; Layout.preferredWidth: 108
                            model: ["16","32","64","128","256","512"]
                            currentIndex: window.streaming ? Math.max(0,model.indexOf(String(window.streaming.capacity))) : 2
                        }
                        CheckBox { id: smartStream; text: window.preferences.downloadAccount.length ? qsTr("SmartProxy (only without an account)") : "SmartProxy"; palette.windowText: theme.text }
                    }
                    AppButton {
                        id: streamToggle
                        objectName: "streamToggle"
                        anchors.right: parent.right
                        height: videoPort.height
                        y: streamControls.stacked ? streamOptions.height + 8 : videoPort.y
                        colors: theme; symbol: playbackPage.running ? "stop" : "play"
                        text: playbackPage.running ? qsTr("Stop streaming") : qsTr("Start streaming")
                        enabled: playbackPage.running || (videoLinks.text.trim().length > 0 && videoPort.acceptableInput)
                        onClicked: {
                            if (playbackPage.running) window.streaming.stop()
                            else {
                                const key = window.preferences.downloadAccount
                                const match = window.connectedDownloads().find(item => item.key === key)
                                window.streaming.start(videoLinks.text, Number(videoPort.text), smartStream.checked,
                                                       playbackPage.capacity, key, match ? match.session : null)
                            }
                        }
                    }
                }
                Label {
                    visible: text.length > 0
                    Layout.fillWidth: true; color: theme.muted; wrapMode: Text.Wrap
                    text: !window.streaming ? "" : window.streaming.message || (playbackPage.running && !window.streaming.url ? qsTr("Checking links…") : "")
                }
                ListView {
                    id: playerLinks
                    objectName: "streamingOutputs"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.minimumHeight: count ? 72 : 0
                    clip: true
                    spacing: 10
                    boundsBehavior: Flickable.StopAtBounds
                    model: window.streaming && window.streaming.videos ? window.streaming.videos : []
                    ScrollBar.vertical: ScrollBar { policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
                    delegate: ColumnLayout {
                        id: videoRow
                        required property int index
                        required property var modelData
                        width: playerLinks.width - 18
                        spacing: 4
                        Label {
                            Layout.fillWidth: true
                            color: theme.text
                            font.weight: Font.DemiBold
                            elide: Text.ElideMiddle
                            textFormat: Text.PlainText
                            text: (videoRow.index + 1) + ". " + videoRow.modelData.name
                        }
                        RowLayout {
                            AppTextField {
                                colors: theme
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                readOnly: true
                                selectByMouse: true
                                text: videoRow.modelData.url
                            }
                            AppButton {
                                colors: theme
                                text: qsTr("Copy link")
                                onClicked: window.streaming.copy(videoRow.index)
                            }
                        }
                    }
                }
                RowLayout {
                    visible: playerLinks.count > 0
                    Layout.fillWidth: true
                    Label { text: qsTr("Buffer"); color: theme.text }
                    Rectangle {
                        Layout.fillWidth: true; implicitHeight: 12; radius: 6; color: theme.surfaceRaised
                        Rectangle { height: parent.height; radius: 6; color: theme.accent; width: parent.width * Math.min(1,playbackPage.level / playbackPage.capacity) }
                    }
                    Label {
                        color: theme.text
                        text: playbackPage.level.toFixed(1) + " / " + playbackPage.capacity + " MiB   " + Math.round(100 * playbackPage.level / playbackPage.capacity) + "%"
                    }
                }
            }
        }
        }
    }

    DropArea {
        id: linkDrop

        anchors.fill: parent
        enabled: !window.closingAfterWork && !downloadEditor.visible
        readonly property bool inTransfers: window.page === 0
        property bool localUpload: false
        function isDlc(event) {
            return inTransfers && transferTabs.currentIndex === 0 && event.hasUrls &&
                   downloadEditor.dlc.acceptsFiles(event.urls)
        }
        onEntered: function(event) {
            if (isDlc(event)) {
                localUpload = false
                event.accepted = true
                return
            }
            localUpload = inTransfers && accountDetails.acceptsUpload(event)
            event.accepted = localUpload || window.droppedLink(event).length > 0
        }
        onDropped: function(event) {
            if (isDlc(event)) {
                downloadEditor.requestDlc(event.urls)
                event.acceptProposedAction()
                return
            }
            if (localUpload) {
                if (inTransfers && accountDetails.acceptsUpload(event)) {
                    transferTabs.currentIndex = 1
                    accountDetails.dropUpload(event)
                }
                return
            }
            const value = window.droppedLink(event);
            if (value.length > 0 && window.stageLink(value))
                event.acceptProposedAction();
        }
    }
}
