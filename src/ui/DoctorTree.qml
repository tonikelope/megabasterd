pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQml.Models

Pane {
    id: panel
    required property AppTheme colors
    required property var account
    required property var sessions
    required property var book
    required property var web
    required property real zoom
    signal openAccount()
    signal downloadQueued()
    signal uploadUnavailable()
    function revealUpload(handle) {
        load.stop()
        book.showContents(account, [], handle)
    }
    signal readEmails(var accounts)
    signal reviewLinks(var accounts, bool revoke)
    objectName: "doctorTreePanel"
    required property int toolHeight
    required property int toolGap
    verticalPadding: toolHeight === 34 ? 6 : 12
    // Coalesce selection, page and layout changes before starting the disk read.
    function reveal(result) {
        load.stop()
        book.showContents(account, result)
    }
    property var pending: null
    property bool reloadingSelection: false
    property string selectionProblem: ""
    function beginAccess(action, title, node) {
        if (pending || account.busy || !visible) return
        selectionProblem = ""
        pending = { action: action, title: title, node: node, owner: account }
        accessDialog.open()
        access.connectAccount()
    }
    function clearAccess() {
        pending = null
        reloadingSelection = false
        if (accessDialog) accessDialog.close()
    }
    function accountAction(action, title) {
        if (pending || account.busy || !visible) return
        if (!account.canUpload || action === "refresh") {
            beginAccess(action, title, false)
            return
        }
        if (action === "copyAll") account.copyAccountLinks()
        else if (action === "createAll" || action === "revokeAll") reviewLinks([account], action === "revokeAll")
        else if (action === "key") keyDialog.show()
        else if (action === "empty" && !account.uploadQueue.allocating) {
            emptyDialog.subject = account
            emptyDialog.open()
        }
    }
    function run(action, title, request) {
        if (pending || !visible || operation.visible) return
        selectionProblem = ""
        if (request.cached) {
            beginAccess(action, title, true)
            return
        }
        let accepted = !!request.token
        if (accepted && action === "open") {
            accepted = book.openParent(selection.currentIndex, true)
            if (accepted) openAccount()
        } else if (accepted && (action === "download" || action === "links")) {
            accepted = book.actOnNodes(request.token, action, "", null, -1)
            if (accepted && action === "download") downloadQueued()
        } else if (accepted) {
            operation.show(action, title, request)
        }
        if (!accepted) selectionProblem = qsTranslate("DoctorNodeDialog", "This selection is no longer available. Refresh the account.")
    }
    function reload() {
        clearAccess()
        selectionProblem = ""
        if (!book) return
        book.showContents(null)
        if (visible && account) load.restart()
        else load.stop()
    }
    Timer {
        id: load
        interval: 40
        onTriggered: if (panel.visible) panel.book.showContents(panel.account)
    }
    onAccountChanged: { dataExport.close(); keyDialog.dismiss(); emptyDialog.close(); accountMenu.close(); reload() }
    onVisibleChanged: { if (!visible) keyDialog.dismiss(); reload() }
    Component.onCompleted: reload()
    Connections {
        target: panel.account
        function onContentsUpdated() {
            if (panel.pending && panel.visible && !panel.reloadingSelection) {
                panel.reloadingSelection = panel.pending.node
                load.stop()
                panel.book.showContents(panel.account, [], "", panel.reloadingSelection)
            } else if (!panel.pending) panel.reload()
        }
        function onStateChanged() {
            const next = panel.pending
            if (!next || panel.reloadingSelection || panel.account.busy || panel.account.mfaRequired) return
            panel.clearAccess()
            // A successful login without a fresh snapshot cannot authorize a node operation.
            if (next.node || !panel.visible || next.owner !== panel.account || !panel.account.canUpload) return
            if (next.action !== "refresh") panel.accountAction(next.action, next.title)
        }
    }
    Connections {
        target: panel.book
        function onSelectionRefreshed(request) {
            const next = panel.pending
            if (!next || !next.node || !panel.reloadingSelection) return
            panel.clearAccess()
            if (panel.visible && next.owner === panel.account) panel.run(next.action, next.title, request)
        }
        function onUploadLocated(found) {
            if (panel.visible && !found) panel.uploadUnavailable()
        }
        function onRevealNode(item) {
            if (!panel.visible || !item.valid) return
            tree.forceLayout()
            for (const index of panel.selection.selectedIndexes)
                if (tree.rowAtIndex(index) < 0) tree.expandToIndex(index)
            tree.forceLayout()
            tree.keepCurrentVisible()
            tree.forceActiveFocus()
        }
        function onDriveChanged() {
            menu.close()
            panel.selection.clear()
        }
    }
    background: Rectangle { radius: 12; border.color: panel.colors.controlLine; color: panel.colors.surface }
    component Tool: AppButton {
        colors: panel.colors
        implicitHeight: panel.toolHeight
        implicitWidth: panel.toolHeight
        ToolTip.visible: hovered || visualFocus
        ToolTip.text: Accessible.name
    }
    Dialog {
        id: accessDialog
        objectName: "doctorConnecting"
        modal: true
        focus: true
        anchors.centerIn: Overlay.overlay
        padding: 18
        width: Math.min(510, Overlay.overlay.width - 36)
        onAboutToHide: {
            panel.pending = null
            panel.reloadingSelection = false
            access.reset()
        }
        background: Rectangle { radius: 12; color: panel.colors.surface; border.color: panel.colors.controlLine }
        contentItem: ColumnLayout {
            spacing: 10
            Label {
                Layout.fillWidth: true
                color: panel.colors.text
                font.weight: Font.DemiBold
                text: panel.pending ? panel.pending.title : ""
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                elide: Text.ElideMiddle
                text: panel.account.accountName
                color: panel.colors.muted
            }
            DestinationAccess {
                id: access
                Layout.fillWidth: true
                colors: panel.colors
                book: panel.book
                account: panel.pending ? panel.pending.owner : null
                ready: panel.reloadingSelection
                retryButton: needsCode
                onAccepted: connectAccount()
            }
            ProgressBar { Layout.fillWidth: true; indeterminate: visible; visible: panel.reloadingSelection }
            AppButton {
                Layout.alignment: Qt.AlignRight
                colors: panel.colors
                text: qsTranslate("AccountPage", "Cancel")
                onClicked: accessDialog.close()
            }
        }
    }
    DoctorNodeDialog {
        id: operation
        sessions: panel.sessions
        colors: panel.colors
        book: panel.book
        account: panel.account
    }
    Dialog {
        id: emptyDialog
        objectName: "doctorEmptyDialog"
        property var subject: null
        readonly property int stage: subject ? subject.emptyStep : 0
        modal: true
        focus: true
        anchors.centerIn: Overlay.overlay
        padding: 18
        width: Math.min(540, Overlay.overlay.width - 44)
        onOpened: if (subject) subject.reviewEmpty()
        onClosed: {
            if (subject) subject.dismissEmpty()
            subject = null
        }
        background: Rectangle { radius: 12; color: panel.colors.surface; border.color: panel.colors.controlLine }
        contentItem: ColumnLayout {
            spacing: 12
            Label {
                Layout.fillWidth: true
                color: panel.colors.text
                font.pixelSize: 20
                font.weight: Font.DemiBold
                text: qsTr("Empty account").toUpperCase()
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                text: emptyDialog.subject ? emptyDialog.subject.accountName : ""
                wrapMode: Text.WrapAnywhere
                textFormat: Text.PlainText
                font.weight: Font.DemiBold
                color: panel.colors.text
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                text: emptyDialog.subject ? (emptyDialog.stage ? emptyDialog.subject.emptySummary : emptyDialog.subject.message) : ""
                color: panel.colors.muted
            }
            Label {
                Layout.fillWidth: true
                visible: emptyDialog.stage > 0
                color: panel.colors.accent
                wrapMode: Text.Wrap
                text: emptyDialog.stage === 1 ? qsTr("Permanently delete all files in the cloud drive and the Rubbish Bin?") :
                    qsTr("This cannot be undone. Confirm permanent deletion.")
            }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                AppButton {
                    colors: panel.colors
                    text: qsTranslate("AccountPage", "Cancel")
                    onClicked: emptyDialog.close()
                }
                AppButton {
                    objectName: "emptyDriveFirst"
                    colors: panel.colors
                    visible: emptyDialog.stage === 1
                    text: qsTr("Next")
                    onClicked: if (emptyDialog.subject.confirmEmpty(1)) secondGuard.restart()
                }
                AppButton {
                    objectName: "emptyDriveFinal"
                    colors: panel.colors
                    visible: emptyDialog.stage === 2
                    primary: true
                    enabled: visible && !secondGuard.running
                    text: qsTr("Permanently delete")
                    onClicked: if (emptyDialog.subject.confirmEmpty(2)) emptyDialog.close()
                    Timer { id: secondGuard; interval: 600 }
                }
            }
        }
    }
    Dialog {
        id: keyDialog
        objectName: "recoveryKeyDialog"
        property var owner: null
        property bool waiting: false
        property bool failed: false
        modal: true
        focus: true
        anchors.centerIn: Overlay.overlay
        padding: 20
        width: Math.min(510, Overlay.overlay.width - 36)
        background: Rectangle { radius: 12; color: panel.colors.surface; border.color: panel.colors.controlLine }
        function dismiss() {
            if (owner) owner.dismissRecoveryKey()
            waiting = false
            failed = false
            keyExpiry.stop()
            password.clear()
            keyValue.text = ""
            owner = null
            close()
        }
        function show() {
            if (!panel.account.signedIn || owner) return
            owner = panel.account
            open()
        }
        function submit() {
            if (!owner || waiting || !password.length) return
            waiting = owner.showRecoveryKey(password.text)
            failed = !waiting
            password.clear()
        }
        onOpened: password.forceActiveFocus()
        onClosed: if (owner) dismiss()
        Timer { id: keyExpiry; interval: 30000; onTriggered: keyDialog.dismiss() }
        Connections {
            target: Qt.application
            function onStateChanged() {
                if (keyDialog.visible && Qt.application.state !== Qt.ApplicationActive) keyDialog.dismiss()
            }
        }
        Connections {
            target: keyDialog.owner
            function onStateChanged() { if (keyDialog.owner && !keyDialog.owner.signedIn) keyDialog.dismiss() }
            function onRecoveryKeyReady(value) {
                if (!keyDialog.visible || !keyDialog.waiting) return
                keyDialog.waiting = false
                keyDialog.failed = !value.length
                keyValue.text = value
                if (value.length) keyExpiry.start()
                else password.forceActiveFocus()
            }
        }
        contentItem: ColumnLayout {
            spacing: 14
            Label {
                Layout.fillWidth: true
                color: panel.colors.text
                font.pixelSize: 20
                font.weight: Font.DemiBold
                text: qsTranslate("AccountSecurity", "Master key")
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                text: keyDialog.owner ? keyDialog.owner.accountName : ""
                textFormat: Text.PlainText
                elide: Text.ElideMiddle
                color: panel.colors.muted
            }
            AppTextField {
                id: password
                objectName: "keyPassword"
                Layout.fillWidth: true
                colors: panel.colors
                visible: !keyValue.text.length
                enabled: !keyDialog.waiting
                placeholderText: qsTranslate("AccountPage", "Password")
                Accessible.name: placeholderText
                echoMode: TextInput.Password
                inputMethodHints: Qt.ImhHiddenText | Qt.ImhSensitiveData | Qt.ImhNoPredictiveText
                onAccepted: keyDialog.submit()
            }
            Label {
                id: keyValue
                objectName: "keyValue"
                Layout.fillWidth: true
                visible: text.length > 0
                textFormat: Text.PlainText
                horizontalAlignment: Text.AlignHCenter
                color: panel.colors.text
                font.pixelSize: 22
                font.weight: Font.DemiBold
                fontSizeMode: Text.Fit
                minimumPixelSize: 12
                Accessible.ignored: true
            }
            Label {
                Layout.fillWidth: true
                color: keyDialog.failed ? panel.colors.accent : panel.colors.muted
                wrapMode: Text.Wrap
                text: keyDialog.failed ? qsTranslate("AccountSecurity", "Could not verify the password.")
                    : qsTranslate("AccountSecurity", "Keep this key private. It will be hidden after 30 seconds.")
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                AppButton {
                    colors: panel.colors
                    text: qsTranslate("AccountPage", "Cancel")
                    onClicked: keyDialog.dismiss()
                }
                AppButton {
                    objectName: "showRecoveryKey"
                    colors: panel.colors
                    text: qsTranslate("mb2::desktop::DesktopTray", "Show")
                    visible: password.visible
                    enabled: password.enabled && password.length > 0
                    primary: true
                    onClicked: keyDialog.submit()
                }
            }
        }
    }
    Dialog {
        id: dataExport
        objectName: "doctorDataExport"
        anchors.centerIn: Overlay.overlay
        width: Math.min(540, Overlay.overlay.width - 36)
        modal: true
        focus: true
        padding: 20
        property bool fallback: false
        function launch(external) {
            if (!visible || !panel.account || !panel.account.accountName) return
            fallback = !panel.web.openPersonalData(panel.account.accountName, external)
            if (external && !fallback) close()
        }
        onClosed: fallback = false
        Connections {
            target: panel.web
            function onUnavailable() { if (dataExport.visible) dataExport.fallback = true }
        }
        background: Rectangle { radius: 12; color: panel.colors.surface; border.color: panel.colors.controlLine }
        contentItem: ColumnLayout {
            spacing: 12
            Label {
                Layout.fillWidth: true
                color: panel.colors.text
                font.pixelSize: 20
                font.weight: Font.DemiBold
                text: personalData.text
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                text: panel.account ? panel.account.accountName : ""
                textFormat: Text.PlainText
                elide: Text.ElideMiddle
                color: panel.colors.muted
            }
            AppButton {
                colors: panel.colors
                Layout.fillWidth: true
                text: qsTranslate("AccountPage", "Open") + " MEGA"
                onClicked: dataExport.launch(false)
            }
            AppButton {
                colors: panel.colors
                Layout.fillWidth: true
                visible: dataExport.fallback
                text: qsTranslate("AccountSecurity", "Open in system browser")
                onClicked: dataExport.launch(true)
            }
            AppButton {
                colors: panel.colors
                Layout.alignment: Qt.AlignRight
                text: qsTranslate("AccountPage", "Cancel")
                onClicked: dataExport.close()
            }
        }
    }
    ActionMenu {
        id: accountMenu
        objectName: "doctorAccountMenu"
        margins: 8
        widthLimit: panel.width
        padding: 4
        background: Rectangle { radius: 9; color: panel.colors.surface; border.color: panel.colors.controlLine }
        ActionChoice {
            symbol: "settings"
            colors: panel.colors
            text: qsTr("Manage account")
            onTriggered: panel.openAccount()
        }
        ActionChoice {
            symbol: "download"
            id: personalData
            objectName: "doctorPersonalData"
            colors: panel.colors
            text: qsTranslate("AccountSecurity", "Download personal data")
            onTriggered: dataExport.open()
        }
        ActionChoice {
            symbol: "unlock"
            objectName: "doctorMasterKey"
            colors: panel.colors
            text: qsTranslate("AccountSecurity", "Master key")
            enabled: !panel.account.busy && (panel.account.signedIn || panel.account.imported)
            onTriggered: panel.accountAction("key", text)
        }
        ActionChoice {
            symbol: "copy"
            colors: panel.colors
            text: qsTr("Copy all public links")
            enabled: !panel.account.busy
            onTriggered: panel.accountAction("copyAll", text)
        }
        ActionChoice {
            symbol: "link"
            objectName: "panelCreateDriveLinks"
            colors: panel.colors
            text: qsTranslate("LinkConfirmation", "Create public links") + "…"
            enabled: !panel.account.busy && !panel.account.uploadQueue.allocating
            onTriggered: panel.accountAction("createAll", text)
        }
        ActionChoice {
            symbol: "unlink"
            objectName: "panelRevokeDriveLinks"
            colors: panel.colors
            text: qsTranslate("LinkConfirmation", "Revoke public links") + "…"
            enabled: !panel.account.busy && !panel.account.uploadQueue.allocating
            onTriggered: panel.accountAction("revokeAll", text)
        }
        ActionChoice {
            symbol: "mail"
            objectName: "readMailTm"
            colors: panel.colors
            text: qsTr("Read emails") + " / " + panel.book.mailbox.providerName
            enabled: !!panel.account.accountName
            onTriggered: panel.readEmails([panel.account])
        }
        ActionChoice {
            symbol: "clear"
            objectName: "emptyDoctorAccount"
            colors: panel.colors
            enabled: !panel.account.busy && !panel.account.uploadQueue.allocating
            text: qsTr("Empty account").toUpperCase() + "…"
            onTriggered: panel.accountAction("empty", text)
        }
    }
    readonly property ItemSelectionModel selection: book.driveSelection
    ActionMenu {
        id: menu
        objectName: "doctorNodeMenu"
        margins: 8
        property bool link: false
        property bool handle: false
        property var request: ({})
        readonly property bool actionable: !!request.token || !!request.cached
        readonly property bool available: !panel.account.busy && !panel.pending
        readonly property bool single: actionable && request.paths.length === 1
        readonly property bool oneSelected: panel.selection.selectedIndexes.length === 1
        padding: 4
        widthLimit: panel.width
        background: Rectangle { radius: 9; color: panel.colors.surface; border.color: panel.colors.controlLine }
        component Choice: ActionChoice {
            colors: panel.colors
        }
        Choice {
            symbol: "folder"
            visible: menu.single
            text: menu.single && !menu.request.folder ? qsTr("Open folder in MEGA") : qsTr("Open folder")
            enabled: menu.available
            onTriggered: panel.run("open", text, menu.request)
        }
        Choice {
            symbol: "download"
            objectName: "doctorDownload"
            visible: menu.actionable
            text: qsTranslate("PublicFolderPage", "Download")
            enabled: menu.available
            onTriggered: panel.run("download", text, menu.request)
        }
        Choice {
            symbol: "rename"
            objectName: "doctorRename"
            visible: menu.single
            text: qsTranslate("AccountPage", "Rename")
            enabled: menu.available
            onTriggered: panel.run("rename", text, menu.request)
        }
        Choice {
            symbol: "folder-add"
            objectName: "doctorCreateFolder"
            visible: menu.single && menu.request.folder
            text: qsTranslate("AccountPage", "Create folder")
            enabled: menu.available
            onTriggered: panel.run("mkdir", text, menu.request)
        }
        Choice {
            symbol: "copy"
            objectName: "doctorCopy"
            visible: menu.actionable
            text: qsTr("Copy to…")
            enabled: menu.available && !!menu.request.siblings
            onTriggered: panel.run("copy", text, menu.request)
        }
        Choice {
            symbol: "move"
            objectName: "doctorMove"
            visible: menu.actionable
            text: qsTr("Move to…")
            enabled: menu.available && !!menu.request.siblings
            onTriggered: panel.run("move", text, menu.request)
        }
        Choice {
            symbol: "link"
            objectName: "doctorCreateLinks"
            visible: menu.actionable && menu.request.privateItems.length > 0
            text: menu.actionable && menu.request.privateItems.length === 1 ? qsTranslate("AccountPage", "Create public link")
                : qsTranslate("AccountPage", "Create public links")
            enabled: menu.available
            onTriggered: panel.run("create", text, menu.request)
        }
        Choice {
            symbol: "copy"
            objectName: "doctorCopyLinks"
            visible: menu.actionable && menu.request.shared.length > 0
            text: menu.actionable && menu.request.shared.length === 1 ? qsTranslate("AccountPage", "Copy public link")
                : qsTranslate("AccountPage", "Copy public links")
            enabled: menu.available
            onTriggered: panel.run("links", text, menu.request)
        }
        Choice {
            symbol: "unlink"
            objectName: "doctorRevokeLinks"
            visible: menu.actionable && menu.request.shared.length > 0
            text: menu.actionable && menu.request.shared.length === 1 ? qsTranslate("AccountPage", "Revoke public link")
                : qsTranslate("AccountPage", "Revoke public links")
            enabled: menu.available
            onTriggered: panel.run("revoke", text, menu.request)
        }
        Choice {
            symbol: "clear"
            objectName: "doctorDelete"
            visible: menu.actionable
            text: qsTr("Delete")
            enabled: menu.available && !!menu.request.siblings
            onTriggered: panel.run("permanentDelete", text, menu.request)
        }
        MenuSeparator {
            visible: menu.actionable
            height: visible ? implicitHeight : 0
            padding: 4
            contentItem: Rectangle { implicitHeight: 1; color: panel.colors.line }
        }
        Choice {
            symbol: "path"
            objectName: "copyTreePaths"
            text: menu.oneSelected ? qsTranslate("AccountPage", "Copy path") : qsTr("Copy paths")
            onTriggered: panel.book.copyItems(panel.selection.selectedIndexes, "paths")
        }
        Choice {
            symbol: "document"
            text: menu.oneSelected ? qsTranslate("AccountPage", "Copy name") : qsTr("Copy names")
            onTriggered: panel.book.copyItems(panel.selection.selectedIndexes, "names")
        }
        Choice {
            symbol: "hash"
            objectName: "copyTreeNodeId"
            visible: menu.handle
            text: qsTr("Copy node ID")
            onTriggered: panel.book.copyItems(panel.selection.selectedIndexes, "node")
        }
        Choice {
            symbol: "hash"
            objectName: "copyTreeLinkId"
            visible: menu.link
            text: qsTr("Copy public link ID")
            onTriggered: panel.book.copyItems(panel.selection.selectedIndexes, "link")
        }
    }
    contentItem: ColumnLayout {
        spacing: 5
        RowLayout {
            spacing: panel.toolGap
            Layout.fillWidth: true
            AppIcon { symbol: "folder"; ink: panel.colors.download }
            Label {
                Layout.fillWidth: true
                elide: Text.ElideMiddle
                textFormat: Text.PlainText
                color: panel.colors.text
                font.weight: Font.DemiBold
                text: panel.account.accountName
            }
            Tool {
                visible: panel.selection.hasSelection
                symbol: "copy"
                Accessible.name: menu.oneSelected ? qsTranslate("AccountPage", "Copy path") : qsTr("Copy paths")
                onClicked: panel.book.copyItems(panel.selection.selectedIndexes, "paths")
            }
            Tool {
                objectName: "expandDoctorTree"
                symbol: "chevron"
                Accessible.name: qsTr("Expand all")
                enabled: tree.rows > 0
                onClicked: { tree.forceLayout(); tree.expandRecursively(); tree.forceLayout() }
            }
            Tool {
                symbol: "up"
                Accessible.name: qsTr("Collapse all")
                enabled: tree.rows > 0
                onClicked: tree.collapseRecursively()
            }
            AppButton {
                id: refreshDoctorAccount
                objectName: "refreshDoctorAccount"
                helpText: (panel.account.signedIn ? "" : qsTranslate("AccountPage", "Sign in") + " / ") + qsTr("Refresh account") + "\n" + [qsTranslate("AccountList", "Free space"), qsTranslate("mb2::desktop::AccountController", "Files"), qsTranslate("mb2::desktop::AccountController", "Public links")].join(" / ")
                colors: panel.colors
                symbol: "retry"
                text: panel.width < 540 ? "" : qsTr("Refresh account")
                implicitWidth: text.length ? implicitContentWidth + leftPadding + rightPadding : panel.toolHeight
                Accessible.name: qsTr("Refresh account")
                enabled: !panel.pending && !panel.account.busy && (panel.account.signedIn || panel.account.imported)
                implicitHeight: panel.toolHeight
                onClicked: panel.accountAction("refresh", Accessible.name)
            }
            Tool {
                objectName: "doctorAccountActions"
                symbol: "more"
                Accessible.name: qsTr("Account actions")
                onClicked: accountMenu.popup(this, width - accountMenu.width, height)
            }
        }
        Label {
            Layout.fillWidth: true
            visible: text.length > 0 && panel.height > 142
            id: summary
            objectName: "doctorSummary"
            Layout.minimumWidth: 0
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            maximumLineCount: 2
            elide: Text.ElideRight
            font.pixelSize: 13
            color: panel.colors.muted
            FontMetrics { id: summaryMetrics; font: summary.font }
            readonly property string info: [panel.selectionProblem || panel.account.message,
                !panel.account.signedIn && panel.account.cached ? qsTranslate("AccountList", "Cached") : "",
                panel.account.cacheDetails].filter(Boolean).join(" / ")
            readonly property string date: panel.account.cacheDate.replace(/ /g, "\u00a0")
            readonly property string line: [info, date].filter(Boolean).join(" / ")
            text: info && date && summaryMetrics.advanceWidth(line) > panel.availableWidth &&
                  summaryMetrics.advanceWidth(info) <= panel.availableWidth ? info + "\n" + date : line
            ToolTip.visible: infoHover.hovered && (truncated || !panel.account.signedIn)
            ToolTip.text: text
            HoverHandler { id: infoHover }
        }
        Rectangle { Layout.fillWidth: true; height: 1; color: panel.colors.line }
        TreeView {
            id: tree
            rowSpacing: 1
            animate: false
            objectName: "doctorTree"
            enabled: !panel.pending
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: panel.book.drive
            selectionModel: panel.selection
            boundsBehavior: Flickable.StopAtBounds
            columnWidthProvider: () => Math.max(1, width - 12)
            onWidthChanged: forceLayout()
            // A complete page of rows must fill the viewport, including the
            // last few pixels after rounding at fractional zoom levels.
            readonly property int pagePixels: Math.floor(height) + rowSpacing
            readonly property int pageRows: Math.max(1, Math.min(Math.floor(pagePixels / 33),
                                                                  Math.round(pagePixels / 39)))
            rowHeightProvider: row => Math.max(32, Math.floor(pagePixels / pageRows) - rowSpacing
                                               + (row % pageRows < pagePixels % pageRows ? 1 : 0))
            function alignPage(first) {
                if (rows > 0) positionViewAtRow(Math.max(0, Math.min(first, rows - pageRows)), TableView.AlignTop)
            }
            function keepCurrentVisible() {
                if (!visible || moving) return
                forceLayout()
                const current = panel.selection.currentIndex
                const row = current.valid ? rowAtIndex(current) : -1
                // Contain alone preserves the old pixel offset after zooming,
                // leaving a clipped row above and below the selected item.
                let first = topRow
                if (row >= 0) {
                    const group = pageRows < 3 && panel.selection.selectedIndexes.length > 1
                    first = group ? row : Math.max(row - pageRows + 1, Math.min(row, first))
                }
                alignPage(first)
            }
            function finishScroll() {
                if (!visible || moving || scroll.pressed || topRow < 0) return
                const first = itemAtCell(Qt.point(0, topRow))
                if (first) alignPage(topRow + (first.mapToItem(tree, 0, 0).y < -first.height / 2 ? 1 : 0))
            }
            onHeightChanged: Qt.callLater(keepCurrentVisible)
            onMovementEnded: Qt.callLater(finishScroll)
            ScrollBar.vertical: ScrollBar {
                policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                id: scroll
                onPressedChanged: if (!pressed) Qt.callLater(tree.finishScroll)
            }
            Keys.onPressed: event => {
                if (event.matches(StandardKey.Copy)) {
                    panel.book.copyItems(panel.selection.selectedIndexes, "paths")
                    event.accepted = true
                }
            }
            Label {
                parent: tree
                objectName: "doctorTreePlaceholder"
                anchors.centerIn: parent
                visible: !tree.rows
                color: panel.colors.muted
                text: panel.book.loadingDrive ? qsTr("Loading…") : panel.book.driveError ?
                    qsTr("Could not read the saved contents.") : qsTr("No saved files or folders")
            }
            delegate: ItemDelegate {
                id: entry
                required property int row
                required property int depth
                required property bool expanded
                required property bool hasChildren
                required property bool selected
                required property string nodeName
                required property string fullPath
                required property string linkId
                required property bool remote
                required property string handleId
                required property string sizeLabel
                required property bool folder
                objectName: "doctorRow" + row
                implicitHeight: 38
                padding: 0
                topInset: 0
                bottomInset: 0
                implicitWidth: 240
                leftPadding: 6 + Math.min(depth * 20, tree.width / 2)
                rightPadding: 10
                Accessible.name: fullPath
                Accessible.description: sizeLabel
                ToolTip.visible: nodeCaption.truncated && nodeHover.hovered
                ToolTip.text: fullPath
                background: Rectangle {
                    radius: 6
                    color: entry.selected ? panel.colors.rowSelection : entry.hovered ? panel.colors.highlight : "transparent"
                }
                function select(toggle) {
                    const idx = tree.index(row, 0)
                    panel.selection.setCurrentIndex(idx, toggle ? ItemSelectionModel.Toggle : ItemSelectionModel.ClearAndSelect)
                    tree.forceActiveFocus()
                }
                function showMenu(x,y) {
                    if (!selected) select(false)
                    else panel.selection.setCurrentIndex(tree.index(row, 0), ItemSelectionModel.NoUpdate)
                    menu.link = linkId.length > 0
                    menu.handle = entry.remote || handleId.length > 0
                    menu.request = panel.book.selectNodes(panel.selection.selectedIndexes, true)
                    menu.popup(entry, x, y)
                }
                onClicked: select(panel.book.controlPressed())
                onDoubleClicked: if (hasChildren && !panel.book.controlPressed()) tree.toggleExpanded(row)
                TapHandler {
                    acceptedButtons: Qt.RightButton
                    onTapped: point => entry.showMenu(point.position.x, point.position.y)
                }
                contentItem: RowLayout {
                    clip: true
                    spacing: 8
                    Label {
                        Layout.preferredWidth: 16
                        Layout.fillHeight: true
                        verticalAlignment: Text.AlignVCenter
                        horizontalAlignment: Text.AlignHCenter
                        MouseArea {
                            anchors.fill: parent
                            enabled: entry.hasChildren
                            cursorShape: Qt.PointingHandCursor
                            onClicked: tree.toggleExpanded(entry.row)
                        }
                        text: entry.hasChildren ? (entry.expanded ? "▾" : "▸") : ""
                        color: panel.colors.muted
                    }
                    AppIcon { symbol: entry.folder ? "folder" : "document"; ink: entry.folder ? panel.colors.download : panel.colors.muted }
                    Label {
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        elide: Text.ElideMiddle
                        id: nodeCaption
                        Layout.minimumWidth: 0
                        text: entry.nodeName
                        color: panel.colors.text
                        HoverHandler { id: nodeHover }
                    }
                    AppIcon { visible: entry.linkId.length > 0; symbol: "link"; ink: panel.colors.download }
                    Label {
                        Layout.preferredWidth: Math.max(88, implicitWidth)
                        horizontalAlignment: Text.AlignRight
                        text: entry.sizeLabel
                        color: panel.colors.muted
                        font.pixelSize: 13
                    }
                    Tool {
                        objectName: "doctorRowActions"
                        implicitHeight: 30
                        implicitWidth: 32
                        symbol: "more"
                        Accessible.name: qsTranslate("AccountPage", "More actions")
                        onClicked: entry.showMenu(entry.width - menu.width, entry.height)
                    }
                }
            }
        }
    }
}
