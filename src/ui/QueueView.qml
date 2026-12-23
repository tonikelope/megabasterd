pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs

ColumnLayout {
    id: view
    objectName: "transferQueuePage"
    required property AppTheme colors
    readonly property ReorderList currentList: up ? jobs : downloadResults
    function showLatest() {
        const selected = currentList
        Qt.callLater(() => { if (selected === currentList) selected.positionViewAtEnd() })
    }
    required property var transfers
    required property var targetAccount
    readonly property real uploadButtonWidth: newUpload.implicitWidth
    property int actionWidth: uploadButtonWidth
    property real interfaceScale: 1
    signal chooseUpload(bool folder)
    required property var sessions
    required property var uploadsModel
    required property int filter
    readonly property bool up: filter === 2
    property bool keepDownloads: false
    property bool keepUploads: false
    ListModel { id: finishedDownloads }
    ListModel { id: finishedUploads }
    onKeepDownloadsChanged: if (!keepDownloads) finishedDownloads.clear()
    onKeepUploadsChanged: if (!keepUploads) finishedUploads.clear()
    readonly property var finishedRows: up ? finishedUploads : finishedDownloads
    property string uploadNotice: ""
    Timer {
        id: reconnectNotice
        interval: 1800
    }
    Timer {
        id: clearNotice
        interval: 2600
        onTriggered: view.uploadNotice = ""
    }
    Connections {
        target: view.transfers
        function onFinishedForList(upload, name, size, outcome, labels) {
            if (!(upload ? view.keepUploads : view.keepDownloads)) return
            const rows = upload ? finishedUploads : finishedDownloads
            rows.append({fileName: name, fileSize: size, resultCode: outcome, videoPrefix: labels || ""})
        }
        function onQueueChanged() {
            if (reconnectNotice.running && !view.transfers.runningCount) reconnectNotice.stop()
        }
        function onConfirmLegacyRetry(id, destination, proxy) {
            legacyRetry.resultId = id
            legacyRetry.path = destination
            legacyRoute.checked = proxy
            legacyRetry.open()
        }
        function onUploadLinkNotice(text) {
            view.uploadNotice = text
            clearNotice.restart()
        }
    }
    Dialog {
        id: legacyRetry
        objectName: "legacyRetry"
        property string resultId
        property string path
        anchors.centerIn: Overlay.overlay
        width: Math.min(490, Overlay.overlay.width - 44)
        padding: 18
        modal: true
        focus: true
        background: Rectangle { radius: 13; color: view.colors.surface; border.color: view.colors.controlLine }
        contentItem: ColumnLayout {
            spacing: 13
            Label {
                text: qsTr("Restart download?")
                font.pixelSize: 20
                font.weight: Font.DemiBold
                color: view.colors.text
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: view.colors.text
                text: qsTr("The previous destination is unknown. Use the current download folder?")
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WrapAnywhere
                maximumLineCount: 4
                elide: Text.ElideMiddle
                text: legacyRetry.path
                textFormat: Text.PlainText
                color: view.colors.muted
            }
            AppSwitch {
                id: legacyRoute
                objectName: "legacyRoute"
                Layout.fillWidth: true
                colors: view.colors
                text: qsTranslate("Main", "Use SmartProxy for these downloads")
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                AppButton { colors: view.colors; text: qsTr("Cancel"); onClicked: legacyRetry.close() }
                AppButton {
                    objectName: "confirmLegacyRetry"
                    colors: view.colors
                    primary: true
                    text: qsTr("Retry")
                    onClicked: {
                        view.transfers.retryLegacy(legacyRetry.resultId, legacyRetry.path, legacyRoute.checked)
                        legacyRetry.close()
                    }
                }
            }
        }
    }
    readonly property string singleSlot: qsTr("1 slot")
    readonly property string multipleSlots: qsTr("%1 slots")
    function slotLabel(count) {
        return count === 1 ? singleSlot : count > 0 ? multipleSlots.arg(count) : ""
    }
    function capacityLabel(granted, connected) {
        const label = slotLabel(granted)
        if (!(connected >= 0)) return label
        const live = connected === 1 ? qsTr("1 connection") : qsTr("%1 connections").arg(connected)
        return (label || multipleSlots.arg(0)) + " / " + live
    }
    readonly property var activeUploads: uploadsModel.activeWorkers
    // Keep indexes stable and update saved rows when a session authenticates in place.
    readonly property var resumeSessions: up && visible && uploadsModel.count
        ? sessions.map(s => s.signedIn || s.remembered || s.imported ? s : null) : []
    readonly property int uploads: activeUploads.length
    readonly property bool compact: width < 670
    signal openAccount(int index)
    signal loginNeeded(int index)
    function restartActive(owner) {
        const job = owner.activeRestart
        if (!job.token) return
        restartJob.jobId = job.token
        restartJob.retryOwner = owner
        restartJob.isResult = false
        restartJob.isActive = true
        restartJob.show(owner.uploadName, owner.accountName, job.folder, job.share)
    }
    function retryUpload(id, name) {
        const job = uploadsModel.retryInfo(transfers, id, sessions)
        if (job.owner === undefined) return
        if (job.owner < 0 || !sessions[job.owner].signedIn) {
            view.loginNeeded(job.owner)
            return
        }
        restartJob.jobId = id
        restartJob.retryOwner = sessions[job.owner]
        restartJob.isActive = false
        restartJob.isResult = true
        restartJob.remote = !!job.remote
        retryShare.checked = false
        restartJob.show(name, restartJob.retryOwner.accountName, job.folder, false, job.confirmed, job.publishedFile)
    }
    Dialog {
        id: folderContents
        objectName: "folderContents"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(780, Overlay.overlay.width - 44)
        height: Math.min(580, Overlay.overlay.height - 44)
        modal: true
        padding: 18
        function showFiles(name, files) {
            folderTitle.text = name + " / " + files.length
            fileList.model = files
            open()
            fileList.positionViewAtBeginning()
        }
        onClosed: fileList.model = null
        background: Rectangle { radius: 14; color: view.colors.surface; border.color: view.colors.line }
        contentItem: ColumnLayout {
            spacing: 10
            Label {
                id: folderTitle
                textFormat: Text.PlainText
                Layout.fillWidth: true
                elide: Text.ElideMiddle
                font.bold: true
                color: view.colors.text
            }
            ListView {
                id: fileList
                objectName: "folderContentsList"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                reuseItems: true
                ScrollBar.vertical: ScrollBar { policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
                delegate: Label {
                    required property string modelData
                    text: modelData
                    width: fileList.width - 16
                    verticalAlignment: Text.AlignVCenter
                    height: 34
                    textFormat: Text.PlainText
                    color: view.colors.text
                    elide: Text.ElideMiddle
                    HoverHandler { id: fileHover }
                    ToolTip.visible: truncated && fileHover.hovered
                    ToolTip.text: text
                }
            }
            AppButton {
                Layout.alignment: Qt.AlignRight
                colors: view.colors
                text: qsTranslate("AboutDialog", "Close")
                onClicked: folderContents.close()
            }
        }
    }
    function restoreUpload(id, interrupted, name, folder, share, confirmed, publishedFile) {
        const index = uploadsModel.matchingSession(id, sessions)
        if (index < 0 || !sessions[index].signedIn) {
            view.loginNeeded(index)
            return
        }
        if (interrupted) {
            restartJob.isActive = false
            restartJob.retryOwner = null
            restartJob.isResult = false
            restartJob.jobId = id
            restartJob.show(name, sessions[index].accountName, folder, share, confirmed, publishedFile)
        } else if (!uploadsModel.resumeSaved(id, sessions[index])) {
            view.openAccount(index)
        }
    }
    Dialog {
        id: restartJob
        objectName: "restartUploadDialog"
        property string jobId: ""
        property string fileName: ""
        property string address: ""
        property string destination: ""
        property bool keepSharing: false
        readonly property string summary: [fileName, address, destination].join("\n")
        property int confirmedNodes: 0
        property bool verifyFile: false
        function show(name, email, folder, share, confirmed, publishedFile) {
            verifyFile = !!publishedFile
            confirmedNodes = confirmed || 0
            fileName = name
            address = email
            destination = folder
            keepSharing = !!share
            open()
        }
        property bool remote: false
        property bool isActive: false
        property bool isResult: false
        readonly property bool recovering: !isResult && !isActive
        property var retryOwner: null
        modal: true
        focus: true
        anchors.centerIn: Overlay.overlay
        padding: 18
        width: Math.min(600, Overlay.overlay.width - 44)
        background: Rectangle { radius: 13; color: view.colors.surface; border.color: view.colors.controlLine }
        contentItem: ColumnLayout {
            spacing: 14
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: restartJob.verifyFile ? qsTr("Resume") : restartJob.confirmedNodes ? qsTr("Resume folder upload?") : restartJob.recovering ? qsTr("Resume") : qsTr("Restart upload?")
                font.pixelSize: 20
                font.weight: Font.DemiBold
                color: view.colors.text
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 6
                Label {
                    Layout.fillWidth: true
                    color: view.colors.text
                    text: restartJob.fileName
                    font.weight: Font.DemiBold
                    textFormat: Text.PlainText
                    elide: Text.ElideMiddle
                    ToolTip.visible: truncated && fileHover.hovered
                    ToolTip.text: text
                    HoverHandler { id: fileHover }
                }
                Repeater {
                    model: [restartJob.address, restartJob.destination]
                    RowLayout {
                        id: destinationRow
                        required property int index
                        required property string modelData
                        Layout.fillWidth: true
                        spacing: 8
                        AppIcon { symbol: destinationRow.index ? "folder" : "accounts"; ink: view.colors.muted }
                        Label {
                            Layout.fillWidth: true
                            color: view.colors.text
                            text: destinationRow.modelData
                            textFormat: Text.PlainText
                            elide: Text.ElideMiddle
                            ToolTip.visible: truncated && rowHover.hovered
                            ToolTip.text: text
                            HoverHandler { id: rowHover }
                        }
                    }
                }
                Label {
                    visible: restartJob.keepSharing
                    Layout.fillWidth: true
                    color: view.colors.accent
                    wrapMode: Text.Wrap
                    text: qsTranslate("AccountPage", "Create public links after upload")
                }
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: view.colors.muted
                objectName: "uploadRecoveryHint"
                text: restartJob.verifyFile
                    ? qsTr("Check the uploaded file in MEGA without sending it again.")
                    : restartJob.confirmedNodes
                    ? qsTr("%1 saved items will be checked in MEGA. If they match, only the remaining files will be uploaded.").arg(restartJob.confirmedNodes)
                    : restartJob.recovering ? qsTr("If MEGA accepts the saved progress, only the remaining blocks will be uploaded. Otherwise the file will start again.")
                    : qsTr("The upload will start from the beginning. Existing files and folders will be preserved.")
            }
            AppSwitch {
                id: retryShare
                objectName: "retryShare"
                visible: restartJob.isResult && !restartJob.remote
                colors: view.colors
                Layout.fillWidth: true
                text: qsTranslate("AccountPage", "Create public links after upload")
            }
            Label {
                visible: restartJob.keepSharing || (restartJob.isResult && retryShare.checked)
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: view.colors.accent
                text: qsTranslate("AccountPage", "Anyone with a link can access the corresponding file or folder.")
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                AppButton { colors: view.colors; text: qsTr("Cancel"); onClicked: restartJob.close() }
                AppButton {
                    colors: view.colors
                    primary: true
                    text: restartJob.confirmedNodes || restartJob.recovering ? qsTr("Resume") : qsTr("Restart upload")
                    objectName: "confirmRestartUpload"
                    Accessible.description: restartJob.summary
                    onClicked: {
                        const id = restartJob.jobId
                        restartJob.close()
                        if (restartJob.isActive) {
                            if (!restartJob.retryOwner || !restartJob.retryOwner.restartUpload(id)) {
                                view.uploadNotice = qsTranslate("mb2::desktop::AccountController", "This action is unavailable in the current session.")
                                clearNotice.restart()
                            }
                        } else if (restartJob.isResult) {
                            const error = view.uploadsModel.retryFinished(view.transfers, id, restartJob.retryOwner, retryShare.checked)
                            if (error) {
                                view.uploadNotice = error
                                clearNotice.restart()
                            }
                        } else view.restoreUpload(id, false)
                    }
                }
            }
        }
    }
    signal copyEmail(var owner)
    spacing: 10

    component Actions: ActionMenu {
        padding: 5
        widthLimit: view.width
        background: Rectangle { radius: 9; color: view.colors.surface; border.color: view.colors.line }
    }

    component Choice: ActionChoice { colors: view.colors }

    Actions {
        id: ownerActions
        objectName: "uploadActions"
        property var owner: null
        property var cleanup: ({})
        property string videoId: ""
        function show(account, item, x, y, policy, video) {
            videoId = video || ""
            owner = account
            cleanup = policy
            const point = item.mapToItem(view, x, y)
            popup(view, point.x, point.y)
        }
        Choice {
            visible: !!ownerActions.owner
            objectName: "copyUploadEmail"
            text: qsTr("Copy email address")
            onTriggered: if (ownerActions.owner) view.copyEmail(ownerActions.owner)
        }
        Choice {
            visible: !!ownerActions.owner
            text: qsTr("Show account")
            onTriggered: {
                const index = view.sessions.indexOf(ownerActions.owner)
                if (index >= 0) view.openAccount(index)
            }
        }
        Choice {
            objectName: "toggleUploadCleanup"
            visible: !!ownerActions.cleanup.id
            enabled: visible
            text: ownerActions.cleanup.folder
                  ? (ownerActions.cleanup.enabled ? qsTr("Keep local folder") : qsTr("Delete local folder after upload"))
                  : (ownerActions.cleanup.enabled ? qsTr("Keep local file") : qsTr("Delete local file after upload"))
            onTriggered: view.uploadsModel.setUploadCleanup(ownerActions.cleanup.id, !ownerActions.cleanup.enabled)
        }
        Choice {
            visible: !!ownerActions.videoId
            enabled: visible
            text: qsTranslate("EditMenu", "Copy") + " / " + qsTranslate("VideoDetails", "Video metadata")
            onTriggered: view.uploadsModel.copyJobVideo(ownerActions.videoId)
        }
        onClosed: { owner = null; cleanup = ({}); videoId = "" }
    }
    component SmallButton: AppButton {
        colors: view.colors
        implicitWidth: 34
        implicitHeight: 34
        leftPadding: 0
        rightPadding: 0
        font.pixelSize: 18
        ToolTip.visible: hovered || visualFocus
        ToolTip.delay: 450
        ToolTip.text: Accessible.name
    }

    component DeletionTag: Label {
        objectName: "uploadDeletionTag"
        text: qsTr("Will be deleted when finished")
        textFormat: Text.PlainText
        font.pixelSize: 13
        font.bold: true
        color: view.colors.dark ? "#ffe28a" : "#6b4300"
        leftPadding: 9
        rightPadding: 9
        topPadding: 2
        bottomPadding: 2
        Layout.minimumWidth: 0
        elide: Text.ElideRight
        ToolTip.visible: truncated && tagHover.hovered
        ToolTip.text: text
        HoverHandler { id: tagHover }
        background: Rectangle {
            color: view.colors.dark ? "#513a06" : "#ffecab"
            radius: height / 2
        }
    }

    component Details: ColumnLayout {
        id: info
        required property string title
        property var videoLabels: []
        property int origin: 0
        property string account: ""
        property string path: ""
        required property string status
        property bool willDelete: false
        property string sizeLabel: ""
        property int proxies: 0
        property string capacity: ""
        property string speed: ""
        required property real progress
        required property color tint
        Layout.fillWidth: true
        Layout.minimumWidth: 30
        spacing: 5
        RowLayout {
            Layout.fillWidth: true
            VideoBadges {
                compact: true
                objectName: "activeVideoBadges"
                labels: info.videoLabels
                visible: labels.length > 0
            }
            TransferTitle {
                colors: view.colors
                fileName: info.title
                origin: info.origin
            }
            Label {
                visible: info.capacity.length > 0
                objectName: "transferCapacity"
                text: info.capacity
                font.pixelSize: 12
                color: view.colors.muted
                font.weight: Font.DemiBold
            }
            Label {
                visible: info.progress >= 0
                text: Math.floor(info.progress * 100) + "%"
                font.pixelSize: 13
                color: info.tint
                font.weight: Font.DemiBold
            }
        }
        UploadAddress { colors: view.colors; email: info.account; path: info.path }
        Rectangle {
            objectName: "progressTrack"
            visible: info.progress >= 0
            Layout.fillWidth: true
            implicitHeight: 5
            color: view.colors.line
            radius: 3
            Rectangle {
                width: parent.width * Math.min(1, Math.max(0, info.progress))
                height: parent.height
                radius: 3
                color: info.tint
            }
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            SizeTag { colors: view.colors; text: info.sizeLabel }
            SizeTag {
                objectName: "activeProxyCount"
                colors: view.colors
                text: info.proxies > 0 ? "SmartProxy / " + info.proxies : ""
                color: view.colors.dark ? "#cbbaff" : "#563490"
                background: Rectangle { radius: height / 2; color: view.colors.dark ? "#36295b" : "#efe9ff" }
            }
            DeletionTag { visible: info.willDelete }
            Label {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: info.status
                textFormat: Text.PlainText
                elide: Text.ElideRight
                font.pixelSize: 13
                color: view.colors.muted
                ToolTip.visible: truncated && detailsHover.hovered
                ToolTip.text: text
                HoverHandler { id: detailsHover }
            }
            Label {
                visible: text.length > 0
                objectName: "transferSpeed"
                text: info.speed
                font.pixelSize: 13
                color: info.tint
                font.weight: Font.DemiBold
            }
        }
    }

    RowLayout {
        visible: view.up
        Layout.fillWidth: true
        spacing: 8
        Item { Layout.fillWidth: true }
        AppButton {
            id: newUpload
            Layout.preferredWidth: view.actionWidth
            objectName: "chooseUploadFiles"
            colors: view.colors
            primary: true
            enabled: !view.uploadsModel.allocating
            text: "+  " + qsTr("New upload")
            onClicked: view.chooseUpload(false)
        }
    }
    Label {
        visible: view.up && text.length > 0
        Layout.fillWidth: true
        text: view.uploadsModel.storageWarning
        wrapMode: Text.Wrap
        color: view.colors.attention
    }
    RowLayout {
        visible: view.up && view.uploadsModel.allocationMessage.length > 0
        SearchEyes { visible: view.uploadsModel.checkingSpace; colors: view.colors }
        Layout.fillWidth: true
        Label {
            Layout.fillWidth: true
            text: pieces.count && view.uploadsModel.allocationMessage === qsTranslate("mb2::desktop::UploadQueue", "Preparing files…")
                  ? qsTranslate("AccountPage", "Split file") : view.uploadsModel.allocationMessage
            textFormat: Text.PlainText
            elide: Text.ElideMiddle
            color: view.uploadsModel.allocating ? view.colors.muted : view.colors.accent
        }
        SmallButton {
            visible: view.uploadsModel.allocating
            symbol: "cancel"
            Accessible.name: qsTr("Cancel")
            onClicked: pieces.count ? cutCancel.ask(true, false) : view.uploadsModel.cancelAllocation()
        }
    }
    RowLayout {
        visible: view.up && view.targetAccount.planningMessage.length > 0
        Layout.fillWidth: true
        Label {
            Layout.fillWidth: true
            text: pieces.count && view.targetAccount.preparing ? qsTranslate("AccountPage", "Split file") : view.targetAccount.planningMessage
            textFormat: Text.PlainText
            color: view.targetAccount.preparing ? view.colors.muted : view.colors.accent
            wrapMode: Text.Wrap
        }
        SmallButton {
            visible: view.targetAccount.preparing
            symbol: "cancel"
            Accessible.name: qsTr("Cancel")
            onClicked: view.cancelPreparation(view.targetAccount)
        }
    }
    RowLayout {
        Layout.fillWidth: true
        spacing: 5
        Label {
            Layout.maximumWidth: view.width * 0.48
            Layout.minimumWidth: Math.min(implicitWidth, view.width * 0.34)
            elide: Text.ElideRight
            font.pixelSize: 13
            color: view.colors.muted
            objectName: "queueSummary"
            readonly property int paused: view.up ? view.activeUploads.filter(s => s.uploadPaused).length
                                                  : view.transfers.pausedCount
            readonly property int running: view.up ? view.uploads - paused : view.transfers.runningCount
            readonly property int pending: view.up ? view.uploadsModel.count : view.transfers.queuedCount
            text: !view.up && reconnectNotice.running ? qsTr("Reconnecting slots…")
                : view.up && view.uploadNotice ? view.uploadNotice
                : paused ? qsTr("%1 active  /  %2 paused  /  %3 queued").arg(running).arg(paused).arg(pending)
                : qsTr("%1 active  /  %2 queued").arg(running).arg(pending)
            ToolTip.visible: truncated && summaryHover.hovered
            ToolTip.text: text
            HoverHandler { id: summaryHover }
        }
        Label {
            objectName: "queueActivity"
            Layout.leftMargin: 12
            visible: text.length > 0
            Layout.maximumWidth: Math.max(100, view.width * 0.4)
            font.pixelSize: 13
            color: view.up ? view.colors.upload : view.colors.download
            elide: Text.ElideRight
            textFormat: Text.PlainText
            text: view.up ? (view.uploadsModel.inspecting ? view.uploadsModel.selectionText :
                  [...new Set(view.activeUploads.filter(a => !a.uploadPaused).map(a => a.message))].join(" / "))
                  : view.transfers.downloadActivity
            ToolTip.visible: truncated && activityHover.hovered
            ToolTip.text: text
            HoverHandler { id: activityHover }
        }
        Item { Layout.fillWidth: true }
        AppButton {
            objectName: "unfreezeAll"
            colors: view.colors
            visible: view.up ? view.uploadsModel.hasFrozen : view.transfers.hasFrozen
            symbol: "play"
            readonly property bool iconOnly: view.compact || (!view.up && view.transfers.reconnectableCount > 1)
            text: iconOnly ? "" : qsTr("Unfreeze all")
            implicitWidth: iconOnly ? 34 : Math.min(230, implicitContentWidth + 49)
            implicitHeight: 34
            font.pixelSize: 13
            leftPadding: iconOnly ? 0 : 37
            rightPadding: iconOnly ? 0 : 10
            Accessible.name: qsTr("Unfreeze all")
            ToolTip.visible: hovered || visualFocus
            ToolTip.text: Accessible.name
            onClicked: {
                if (view.up) view.uploadsModel.unfreeze()
                else view.transfers.unfreeze()
            }
        }
        AppButton {
            objectName: "reconnectActiveDownloads"
            colors: view.colors
            visible: !view.up && view.transfers.reconnectableCount > 1
            symbol: "retry"
            text: view.compact ? "" : qsTr("Reconnect active downloads")
            implicitWidth: view.compact ? 34 : Math.min(280, implicitContentWidth + 49)
            implicitHeight: 34
            font.pixelSize: 13
            leftPadding: view.compact ? 0 : 37
            rightPadding: view.compact ? 0 : 10
            Accessible.name: qsTr("Reconnect active downloads")
            ToolTip.visible: hovered || visualFocus
            ToolTip.text: Accessible.name
            onClicked: if (view.transfers.reconnectActiveDownloads()) reconnectNotice.restart()
        }
        SmallButton {
            visible: view.up ? view.transfers.hasUploadLinks : view.transfers.hasDownloadLinks
            objectName: view.up ? "copyUploadLinks" : "copyDownloadLinks"
            symbol: "link"
            Accessible.name: view.up ? qsTr("Copy upload links") : qsTr("Copy download links")
            onClicked: view.up ? view.transfers.copyUploadLinks() : view.transfers.copyDownloadLinks()
        }
        AppButton {
            colors: view.colors
            visible: view.up ? jobs.visible || pieces.count > 0 : view.transfers.activeCount + view.transfers.queuedCount > 0
            objectName: view.up ? "cancelAllUploads" : "cancelAllDownloads"
            text: qsTr("Cancel all")
            helpText: view.up ? qsTr("Cancel uploads") : qsTr("Cancel downloads")
            implicitHeight: 34
            font.pixelSize: 13
            onClicked: {
                confirmCancel.up = view.up
                confirmCancel.open()
            }
        }
    }
    function cancelPreparation(account) {
        if (pieces.count) cutCancel.ask(false, false, account)
        else account.cancelPreparation()
    }
    Dialog {
        id: cutCancel
        property bool automatic
        property bool allJobs
        property var owner
        function ask(autoPlan, all, account) {
            automatic = autoPlan
            allJobs = all
            owner = account || view.targetAccount
            open()
        }
        function decide(keep) {
            close()
            if (!pieces.count) return
            if (automatic || allJobs) view.uploadsModel.cancelAllocation(keep)
            if (allJobs) {
                for (const session of view.sessions)
                    if (session.preparing) session.cancelPreparation(keep)
            } else if (!automatic && owner && owner.preparing) owner.cancelPreparation(keep)
            if (allJobs) view.uploadsModel.cancelAll()
        }
        Connections {
            target: pieces
            function onCountChanged() { if (!pieces.count) cutCancel.close() }
        }
        modal: true
        focus: true
        anchors.centerIn: Overlay.overlay
        width: Math.min(620, Overlay.overlay.width - 40)
        padding: 18
        background: Rectangle { radius: 13; color: view.colors.surface; border.color: view.colors.controlLine }
        contentItem: ColumnLayout {
            spacing: 16
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: view.colors.text
                text: qsTr("Cancel splitting? Keep completed and partial parts to reuse them later, or delete them. The original file stays intact.")
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                AppButton { colors: view.colors; text: qsTr("Back"); onClicked: cutCancel.close() }
                AppButton { colors: view.colors; text: qsTr("Keep parts"); onClicked: cutCancel.decide(true) }
                AppButton { colors: view.colors; text: qsTr("Delete parts"); primary: true; onClicked: cutCancel.decide(false) }
            }
        }
    }
    Dialog {
        id: confirmCancel
        property bool up: false
        readonly property int affected: up ? view.uploads + view.uploadsModel.count + pieces.count
                                           : view.transfers.runningCount + view.transfers.pausedCount + view.transfers.queuedCount
        onAffectedChanged: if (visible && !affected) close()
        anchors.centerIn: Overlay.overlay
        padding: 18
        modal: true
        focus: true
        width: Math.min(430, parent.width - 44)
        background: Rectangle { radius: 13; color: view.colors.surface; border.color: view.colors.controlLine }
        contentItem: ColumnLayout {
            spacing: 18
            Label {
                objectName: "cancelAllQuestion"
                text: (confirmCancel.up ? qsTr("Cancel all uploads?") : qsTr("Cancel all downloads?"))
                      + " (" + confirmCancel.affected + ")"
                font.weight: Font.DemiBold
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: view.colors.text
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                AppButton {
                    objectName: "keepTransfers"
                    colors: view.colors
                    text: qsTr("Back")
                    onClicked: confirmCancel.close()
                }
                AppButton {
                    colors: view.colors
                    enabled: confirmCancel.affected > 0
                    primary: true
                    text: qsTr("Cancel all")
                    objectName: confirmCancel.up ? "confirmCancelUploads" : "confirmCancelDownloads"
                    onClicked: {
                        if (confirmCancel.up && pieces.count) cutCancel.ask(true, true)
                        else if (confirmCancel.up) view.uploadsModel.cancelAll()
                        else view.transfers.cancelDownloads()
                        confirmCancel.close()
                    }
                }
            }
        }
    }
    ListView {
        id: pieces
        objectName: "preparingUploadParts"
        visible: view.up && count > 0
        Layout.fillWidth: true
        Layout.fillHeight: !jobs.visible
        Layout.preferredHeight: Math.min(contentHeight, view.height * 0.35)
        clip: true
        model: view.uploadsModel.splitRows
        ScrollBar.vertical: ScrollBar { policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
        delegate: RowLayout {
            id: piece
            required property int index
            onPiecePhaseChanged: if ((piecePhase === 2 || piecePhase === 4) && !pieces.moving)
                pieces.positionViewAtIndex(index, ListView.Contain)
            required property string pieceName
            required property string pieceSize
            required property int piecePhase
            required property real pieceProgress
            width: pieces.width - 16
            height: 88
            spacing: 12
            Item {
                Layout.preferredWidth: 36
                Layout.preferredHeight: 36
                id: tool
                property real angle: 12
                SequentialAnimation on angle {
                    running: piece.piecePhase === 2 && piece.visible && pieces.visible && view.visible
                    loops: Animation.Infinite
                    NumberAnimation { from: 22; to: 4; duration: 230; easing.type: Easing.InOutSine }
                    NumberAnimation { from: 4; to: 22; duration: 260; easing.type: Easing.InOutSine }
                }
                Repeater {
                    model: 2
                    Item {
                        required property int index
                        anchors.centerIn: parent
                        rotation: (index ? 1 : -1) * (piece.piecePhase === 2 ? tool.angle : 18)
                        Rectangle {
                            x: -17; y: -5; width: 10; height: 10; radius: 5
                            color: "transparent"; border.width: 2; border.color: view.colors.attention
                        }
                        Rectangle {
                            x: -8; y: -1; width: 24; height: 2; radius: 1
                            color: view.colors.attention
                        }
                    }
                }
            }
            Details {
                title: piece.pieceName
                sizeLabel: piece.pieceSize
                status: [qsTr("Waiting to split"), qsTr("Calculating SHA-1…"), qsTr("Creating part…"),
                         qsTr("Part created"), qsTr("Verifying part…"), qsTr("Ready to upload")][piece.piecePhase]
                progress: piece.pieceProgress
                tint: view.colors.attention
            }
        }
    }
    ReorderList {
        id: jobs
        objectName: "pendingUploads"
        visible: view.up && (view.uploadsModel.count || view.uploads)
        Layout.fillWidth: true
        Layout.fillHeight: true
        Layout.minimumHeight: 60
        rowHeight: 88
        sourceModel: view.uploadsModel
        header: Column {
            width: jobs.width
            Repeater {
                model: view.activeUploads
                Item {
                    id: upload
                    required property var modelData
                    MouseArea {
                        anchors.fill: parent
                        acceptedButtons: Qt.RightButton
                        onClicked: mouse => ownerActions.show(upload.modelData.uploadAccount, upload, mouse.x, mouse.y, upload.modelData.uploadCleanup, upload.modelData.uploadVideoId)
                    }
                    required property int index
                    width: jobs.width
                    visible: modelData.uploading
                    height: visible ? activeRow.height + (members.height ? members.height + 12 : 0) : 0
                    RowLayout {
                        anchors.top: parent.top
                        anchors.left: parent.left
                        anchors.right: parent.right
                        id: activeRow
                        height: 108
                        anchors.leftMargin: 30
                        anchors.rightMargin: 12
                        spacing: 12
                        TransferBadge {
                            objectName: "uploadType" + upload.index
                            colors: view.colors
                            up: true
                            folder: upload.modelData.uploadingFolder
                        }
                        Details {
                            videoLabels: upload.modelData.uploadVideoLabels || []
                            title: upload.modelData.uploadName
                            sizeLabel: upload.modelData.uploadSizeText
                            willDelete: !!upload.modelData.uploadCleanup.enabled
                            account: upload.modelData.accountName
                            path: upload.modelData.uploadDestinationFolder
                            status: upload.modelData.message
                            capacity: view.capacityLabel(upload.modelData.uploadSlots, upload.modelData.uploadConnections)
                            speed: upload.modelData.uploadSlots > 0 && !upload.modelData.uploadPaused && upload.modelData.uploadProgress >= 0
                                   ? view.transfers.speedText(upload.modelData.uploadRate) : ""
                            progress: upload.modelData.uploadProgress
                            tint: view.colors.upload
                        }
                        SmallButton {
                            objectName: "activeUploadMenu" + upload.index
                            symbol: "more"
                            Accessible.name: qsTranslate("AccountPage", "More actions") + " / " + upload.modelData.uploadName
                            onClicked: ownerActions.show(upload.modelData.uploadAccount, this, 0, height, upload.modelData.uploadCleanup, upload.modelData.uploadVideoId)
                        }
                        SmallButton {
                            visible: upload.modelData.canPauseUpload
                            symbol: upload.modelData.uploadPaused ? "play" : "pause"
                            Accessible.name: upload.modelData.uploadPaused ? qsTr("Resume") : qsTr("Pause")
                            enabled: !view.uploadsModel.suspended
                            onClicked: upload.modelData.pauseUpload(!upload.modelData.uploadPaused)
                        }
                        SmallButton {
                            objectName: "restartActiveUpload" + upload.index
                            visible: !!upload.modelData.activeRestart.token
                            symbol: "retry"
                            Accessible.name: qsTr("Restart upload")
                            onClicked: view.restartActive(upload.modelData)
                        }
                        SmallButton {
                            symbol: "cancel"
                            Accessible.name: qsTr("Cancel")
                            onClicked: upload.modelData.cancel()
                        }
                    }
                    ListView {
                        id: members
                        objectName: "folderUploadMembers" + upload.index
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.leftMargin: view.compact ? 30 : 78
                        anchors.rightMargin: 12
                        y: activeRow.height - 6
                        spacing: 5
                        model: upload.modelData.memberCount
                        height: count ? Math.min(count * 59 - 5, Math.max(115, Math.min(290, jobs.height * 0.55))) : 0
                        clip: true
                        reuseItems: true
                        boundsBehavior: Flickable.StopAtBounds
                        ScrollBar.vertical: ScrollBar { policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
                        delegate: Rectangle {
                                id: member
                                required property int index
                                readonly property var file: {
                                    const revision = upload.modelData.memberRevision
                                    const entry = upload.modelData.folderMember(index)
                                    return entry.name ? entry : null
                                }
                                width: members.width - (members.contentHeight > members.height ? 14 : 0)
                                height: 54
                                radius: 8
                                color: view.colors.input
                                border.color: view.colors.line
                                visible: !!file
                                ColumnLayout {
                                    anchors.fill: parent
                                    anchors.margins: 11
                                    spacing: 6
                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 10
                                        AppIcon { symbol: "document"; ink: view.colors.muted; scale: 0.8 }
                                        Label {
                                            Layout.fillWidth: true
                                            Layout.minimumWidth: 0
                                            text: member.file ? member.file.name : ""
                                            textFormat: Text.PlainText
                                            font.pixelSize: 13
                                            elide: Text.ElideMiddle
                                            color: view.colors.text
                                            HoverHandler { id: memberHover }
                                            ToolTip.visible: truncated && memberHover.hovered
                                            ToolTip.text: text
                                        }
                                        Label {
                                            visible: !upload.modelData.uploadPaused && text.length > 0
                                            text: member.file && member.file.active ? view.capacityLabel(member.file.grantedSlots || 0, member.file.activeConnections) : ""
                                            font.pixelSize: 12
                                            color: view.colors.muted
                                        }
                                        Label {
                                            visible: member.width > 490
                                            text: member.file ? member.file.size : ""
                                            font.pixelSize: 12
                                            color: view.colors.muted
                                        }
                                        Label {
                                            visible: !upload.modelData.uploadPaused
                                            text: !member.file ? "" : member.file.active ? view.transfers.speedText(member.file.rate)
                                                : member.file.progress === 1 ? "✓" : qsTranslate("mb2::desktop::TransferController", "Queued")
                                            color: view.colors.upload
                                            font.pixelSize: 13
                                        }
                                        Label {
                                            Layout.preferredWidth: 45
                                            horizontalAlignment: Text.AlignRight
                                            text: Math.floor((member.file ? member.file.progress : 0) * 100) + "%"
                                            font.pixelSize: 13
                                            font.weight: Font.DemiBold
                                            color: view.colors.text
                                        }
                                    }
                                    Rectangle {
                                        Layout.fillWidth: true
                                        implicitHeight: 4
                                        radius: 2
                                        color: view.colors.line
                                        Rectangle {
                                            width: parent.width * (member.file ? member.file.progress : 0)
                                            height: parent.height
                                            radius: 2
                                            color: view.colors.upload
                                        }
                                    }
                                }
                        }
                    }
                    Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: view.colors.line }
                }
            }
        }
        delegate: ReorderRow {
            id: job
            required property string uploadFile
            required property var uploadOwner
            required property var uploadVideoLabels
            required property string uploadVideoId
            required property bool uploadFolder
            required property var uploadCleanup
            required property string uploadId
            required property bool savedJob
            required property bool interruptedJob
            required property int confirmedNodes
            required property bool publishedFile
            required property bool shareAfterUpload
            readonly property int savedAccount: savedJob && view.visible ? view.uploadsModel.matchingSession(uploadId, view.resumeSessions) : -1
            readonly property var owner: savedAccount < 0 ? uploadOwner : view.sessions[savedAccount]
            readonly property bool connecting: savedJob && !!owner && !owner.signedIn && owner.busy
            readonly property bool needsLogin: savedJob && !connecting && (!owner || !owner.signedIn)
            MouseArea {
                enabled: !!job.owner || !!job.uploadCleanup.id || !!job.uploadVideoId
                anchors.fill: parent
                acceptedButtons: Qt.RightButton
                onClicked: mouse => ownerActions.show(job.owner, job, mouse.x, mouse.y, job.uploadCleanup, job.uploadVideoId)
            }
            required property string destination
            required property string remoteFolder
            required property string sizeText
            required property bool held
            required property bool uploadFrozen
            fileName: uploadFile
            dragName: "dragUpload"
            colors: view.colors
            sourceList: jobs
            moveRow: (a, b) => view.uploadsModel.move(a, b)
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 14
                spacing: 8
                AppIcon {
                    objectName: "pendingUploadType" + job.index
                    symbol: job.uploadFolder ? "folder" : "queue"
                    ink: job.uploadFolder ? view.colors.upload : view.colors.muted
                    HoverHandler { enabled: job.uploadFolder; cursorShape: Qt.PointingHandCursor }
                    TapHandler {
                        enabled: job.uploadFolder
                        onTapped: folderContents.showFiles(job.fileName, view.uploadsModel.folderContents(job.uploadId))
                    }
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 3
                    Layout.minimumWidth: 0
                    RowLayout {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        VideoBadges {
                            objectName: "pendingVideoBadges" + job.index
                            compact: true
                            labels: job.uploadVideoLabels
                            visible: labels.length > 0
                        }
                        Label {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            font.weight: Font.DemiBold
                            color: view.colors.text
                            elide: Text.ElideMiddle
                            textFormat: Text.PlainText
                            text: job.fileName
                            ToolTip.visible: truncated && nameHover.hovered
                            ToolTip.text: text
                            HoverHandler { id: nameHover }
                        }
                    }
                    UploadAddress {
                        colors: view.colors
                        email: job.owner ? job.owner.accountName : ""
                        path: job.remoteFolder
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        SizeTag { colors: view.colors; text: job.sizeText }
                        DeletionTag { visible: !!job.uploadCleanup.enabled }
                        Label {
                            Layout.fillWidth: true
                            color: job.held && !job.uploadFrozen ? view.colors.accent : view.colors.muted
                            elide: Text.ElideMiddle
                            textFormat: Text.PlainText
                            font.pixelSize: 13
                            ToolTip.visible: truncated && destinationHover.hovered
                            ToolTip.text: text
                            HoverHandler { id: destinationHover }
                            text: [job.shareAfterUpload ? qsTr("Public link") : "", job.connecting ? job.owner.message : job.interruptedJob ? qsTr("Interrupted") :
                                   job.uploadFrozen ? qsTr("Frozen") : job.savedJob ? qsTr("Saved upload") : job.held ? qsTr("Paused") : "",
                                   job.needsLogin ? qsTr("Sign in to resume") : ""]
                                  .filter(Boolean).join("   /   ")
                        }
                    }
                }
                SmallButton {
                    objectName: "pendingUploadMenu" + job.index
                    visible: !!job.owner || !!job.uploadCleanup.id || !!job.uploadVideoId
                    symbol: "more"
                    Accessible.name: qsTranslate("AccountPage", "More actions") + " / " + job.fileName
                    onClicked: ownerActions.show(job.owner, this, 0, height, job.uploadCleanup, job.uploadVideoId)
                }
                SmallButton {
                    objectName: "resumePending" + job.index
                    symbol: job.needsLogin ? "accounts" : "play"
                    visible: job.held && !job.connecting
                    Accessible.name: job.needsLogin ? qsTr("Sign in to resume") :
                        job.interruptedJob || job.uploadFrozen ? qsTr("Resume") : job.savedJob ? qsTr("Resume pending uploads") : qsTr("Resume queue")
                    onClicked: {
                        if (job.savedJob) view.restoreUpload(job.uploadId, job.interruptedJob, job.fileName, job.destination, job.shareAfterUpload, job.confirmedNodes, job.publishedFile)
                        else view.uploadsModel.resumeAccount(job.index)
                    }
                }
                SmallButton {
                    symbol: "priority"
                    enabled: job.index > 0
                    Accessible.name: qsTr("Move to top")
                    onClicked: view.uploadsModel.move(job.index, 0)
                }
                SmallButton {
                    symbol: "cancel"
                    Accessible.name: qsTr("Remove from queue")
                    onClicked: view.uploadsModel.remove(job.index)
                }
            }
        }
    }
    // Keep a separate delegate pool and scroll position per model. Switching
    // models while removing the last row can otherwise recycle stale actions.
    ReorderList {
        id: downloadResults
        objectName: "queueView"
        visible: !view.up && count > 0
        Layout.fillWidth: true
        Layout.fillHeight: true
        Layout.minimumHeight: 40
        rowHeight: 90
        sourceModel: view.transfers.downloads
        // Sections keep each file virtualized and preserve proxy/source row mapping.
        section.property: "folderRoot"
        section.criteria: ViewSection.FullString
        section.delegate: Rectangle {
            id: group
            required property string section
            objectName: section.length ? "downloadFolderHeader" : ""
            width: downloadResults.width
            height: section.length ? 54 : 0
            // ListView manages section item visibility when recycling headers.
            // Keep the content hidden for ordinary files even if Qt shows the wrapper.
            clip: true
            radius: 8
            color: view.colors.input
            property int members: section.length ? view.transfers.folderFiles(section) : 0
            property string rate: section.length ? view.transfers.folderSpeed(section) : ""
            function refresh() {
                if (!section.length) return
                members = view.transfers.folderFiles(section)
                rate = view.transfers.folderSpeed(section)
            }
            onSectionChanged: refresh()
            Connections {
                target: view.transfers
                enabled: group.visible && group.section.length > 0
                function onQueueChanged() { group.refresh() }
                function onThroughputChanged() { group.rate = view.transfers.folderSpeed(group.section) }
            }
            RowLayout {
                visible: group.section.length > 0
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 20
                spacing: 12
                TransferBadge { colors: view.colors; origin: 3 }
                Label {
                    objectName: "downloadFolderName"
                    TapHandler { onTapped: folderContents.showFiles(group.section, view.transfers.folderContents(group.section)) }
                    text: group.section.split("/").pop()
                    textFormat: Text.PlainText
                    color: view.colors.text
                    font.weight: Font.DemiBold
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    elide: Text.ElideMiddle
                    HoverHandler { id: folderHover; cursorShape: Qt.PointingHandCursor }
                    ToolTip.visible: folderHover.hovered
                    ToolTip.text: group.section
                }
                Label {
                    text: qsTranslate("mb2::desktop::AccountController", "Files") + " / " + group.members
                    visible: group.width > 520
                    color: view.colors.muted
                    font.pixelSize: 13
                }
                Label { text: group.rate; color: view.colors.download; font.weight: Font.DemiBold }
            }
        }
        // Measure the live delegates only. Buttons and translated retry labels vary
        // by result. Keep one shared trailing edge without reserving empty columns.
        readonly property real actionWidth: {
            let largest = 0
            for (const child of contentItem.visibleChildren)
                largest = Math.max(largest, child.actionsWidth || 0)
            return largest
        }
        delegate: ReorderRow {
            id: row
            readonly property real actionsWidth: actions.implicitWidth
            colors: view.colors
            sourceList: downloadResults
            moveRow: (a, b) => downloadResults.visible && a >= 0 && b >= 0 &&
                view.transfers.moveTransfer(view.transfers.sourceRow(a, 1),
                                            view.transfers.sourceRow(b, 1))
            required property int downloadOrigin
            required property string folderRoot
            required property string folderMember
            readonly property bool grouped: folderRoot.length > 0
            required property string downloadDirectory
            function sourceIndex() { return downloadResults.visible ? view.transfers.sourceRow(index, 1) : -1 }
            required property bool canCopyOriginal
            required property string transferSize
            required property int proxyCount
            required property int activeConnections
            required property int slotLimit
            required property string transferStatus
            required property string transferDetail
            required property real transferProgress
            required property bool activeTransfer
            required property bool canReconnect
            required property bool suspendedTransfer
            required property string rateText
            required property string remainingText
            required property bool canCancel
            required property bool canRetry
            required property bool canSchedule
            required property bool queueHeld
            required property bool queuePrioritized
            Rectangle {
                visible: row.grouped
                anchors.left: parent.left
                anchors.leftMargin: 28
                anchors.verticalCenter: parent.verticalCenter
                width: parent.width - 40
                height: parent.height - 6
                color: row.colors.input
                border.color: row.colors.line
                radius: 8
            }
            RowLayout {
                anchors.leftMargin: row.grouped ? 36 : 0
                anchors.fill: parent
                anchors.rightMargin: row.grouped ? 22 : 12
                spacing: 10
                Item {
                    Layout.preferredWidth: 20
                    Layout.fillHeight: true
                    Grid {
                        anchors.centerIn: parent
                        columns: 2
                        spacing: 3
                        Repeater {
                            model: 6
                            Rectangle { width: 3; height: 3; radius: 2; color: view.colors.muted }
                        }
                    }
                }
                TransferBadge {
                    colors: view.colors
                    up: false
                    done: false
                    visible: !row.grouped
                    objectName: "resultBadge" + row.index
                    origin: row.downloadOrigin
                }
                AppIcon { visible: row.grouped; symbol: "document"; ink: view.colors.muted; scale: 0.8 }
                Details {
                    title: row.folderMember
                    origin: row.downloadOrigin
                    sizeLabel: row.transferSize
                    proxies: row.proxyCount
                    capacity: row.activeTransfer ? view.capacityLabel(row.slotLimit, row.activeConnections) : ""
                    status: [row.transferStatus, row.transferDetail].filter(Boolean).join("  /  ")
                    speed: [row.rateText, view.compact ? "" : row.remainingText].filter(Boolean).join("  /  ")
                    progress: row.transferProgress
                    tint: view.colors.download
                }
                Item {
                    Layout.preferredWidth: Math.max(row.actionsWidth, downloadResults.actionWidth)
                    Layout.minimumWidth: Layout.preferredWidth
                    implicitHeight: actions.implicitHeight
                    RowLayout {
                        id: actions
                        objectName: "rowActions" + row.index
                        anchors.right: parent.right
                        spacing: 6
                        SmallButton {
                            objectName: "openDownloadFolder" + row.index
                            visible: row.downloadDirectory.length > 0
                            symbol: "folder"
                            Accessible.name: qsTranslate("AccountPage", "Open %1").arg(row.downloadDirectory)
                            onClicked: view.transfers.openDownloadFolder(row.sourceIndex())
                        }
                        SmallButton {
                            visible: row.canCopyOriginal
                            symbol: "link"
                            objectName: "copyOriginal" + row.index
                            Accessible.name: qsTr("Copy original link")
                            onClicked: view.transfers.copyOriginal(row.sourceIndex())
                        }
                        SmallButton {
                            visible: row.canSchedule
                            objectName: "priority" + row.index
                            symbol: "priority"
                            selected: row.queuePrioritized
                            Accessible.name: row.queuePrioritized ? qsTranslate("TransferList", "Use normal priority")
                                                                  : qsTranslate("TransferList", "Prioritize download")
                            onClicked: view.transfers.setSchedule(row.sourceIndex(), row.queueHeld, !row.queuePrioritized)
                        }
                        SmallButton {
                            objectName: "reconnectDownload" + row.index
                            visible: row.activeTransfer
                            enabled: row.canReconnect
                            symbol: "retry"
                            Accessible.name: qsTr("Reconnect slots") + " / " + row.fileName
                            onClicked: if (view.transfers.reconnectDownload(row.sourceIndex())) reconnectNotice.restart()
                        }
                        AppButton {
                            objectName: "transferAction" + row.index
                            colors: view.colors
                            visible: row.activeTransfer || row.canSchedule || row.canRetry
                            enabled: !row.activeTransfer || !view.transfers.suspended
                            readonly property bool paused: row.queueHeld || row.suspendedTransfer
                            readonly property bool retry: row.canRetry
                            text: retry && !view.compact ? qsTr("Retry") : ""
                            implicitWidth: text.length ? Math.ceil(implicitContentWidth) + leftPadding + rightPadding : 34
                            leftPadding: text.length ? 35 : 0
                            rightPadding: text.length ? 11 : 0
                            implicitHeight: 34
                            font.pixelSize: 14
                            selected: retry && enabled
                            symbol: retry ? "retry" : paused ? "play" : "pause"
                            Accessible.name: retry ? qsTr("Retry") : paused ? qsTr("Resume") : qsTr("Pause")
                            ToolTip.visible: hovered || visualFocus
                            ToolTip.text: Accessible.name
                            onClicked: {
                                if (row.canRetry) view.transfers.retry(row.sourceIndex())
                                else if (row.activeTransfer) view.transfers.pause(row.sourceIndex(), !row.suspendedTransfer)
                                else view.transfers.setSchedule(row.sourceIndex(), !row.queueHeld, row.queuePrioritized)
                            }
                        }
                        SmallButton {
                            visible: row.canCancel
                            symbol: "cancel"
                            Accessible.name: qsTr("Cancel")
                            onClicked: view.transfers.cancel(row.sourceIndex())
                        }
                    }
                }
            }
            Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: view.colors.line }
        }
    }
    readonly property bool liveRows: up ? jobs.visible || pieces.visible : downloadResults.count > 0
    ColumnLayout {
        visible: view.finishedRows.count > 0
        Layout.fillWidth: true
        Layout.fillHeight: !view.liveRows
        Layout.preferredHeight: view.liveRows ? Math.min(view.height * 0.35, 44 + finishedList.contentHeight) : -1
        Layout.maximumHeight: view.liveRows ? Math.max(75, view.height * 0.35) : Infinity
        spacing: 3
        RowLayout {
            Layout.fillWidth: true
            Rectangle { Layout.fillWidth: true; height: 1; color: view.colors.line }
            AppButton {
                objectName: "clearFinishedTransfers"
                colors: view.colors
                symbol: "clear"
                text: qsTr("Clear finished transfers") + " (" + view.finishedRows.count + ")"
                onClicked: view.finishedRows.clear()
            }
        }
        ListView {
            id: finishedList
            objectName: "finishedTransferList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: view.finishedRows
            ScrollBar.vertical: ScrollBar { policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
            delegate: RowLayout {
                id: terminalItem
                required property string fileName
                required property string fileSize
                required property int resultCode
                required property string videoPrefix
                width: Math.max(0, finishedList.width - 18)
                height: 34
                spacing: 10
                VideoBadges {
                    compact: true
                    labels: terminalItem.videoPrefix ? terminalItem.videoPrefix.slice(1, -2).split("] [") : []
                    visible: labels.length > 0
                }
                Label {
                    Layout.fillWidth: true
                    text: terminalItem.fileName
                    textFormat: Text.PlainText
                    elide: Text.ElideMiddle
                    color: view.colors.text
                }
                Label { text: terminalItem.fileSize; color: view.colors.muted }
                Label {
                    text: terminalItem.resultCode === 0 ? qsTranslate("mb2::desktop::TransferController", "Complete")
                        : terminalItem.resultCode === 1 ? qsTranslate("mb2::desktop::TransferController", "Failed")
                        : qsTranslate("mb2::desktop::TransferController", "Cancelled")
                    color: terminalItem.resultCode === 0 ? view.colors.download : terminalItem.resultCode === 1 ? view.colors.accent : view.colors.muted
                }
            }
        }
    }
    Item {
        id: emptyQueue
        visible: !view.liveRows && !view.finishedRows.count
        Layout.fillWidth: true
        Layout.fillHeight: true
        ColumnLayout {
            anchors.centerIn: parent
            width: parent.width - 18
            spacing: 7
            Image {
                visible: emptyQueue.height >= 160
                Layout.alignment: Qt.AlignHCenter
                Layout.preferredWidth: 56
                Layout.preferredHeight: 56
                source: "assets/app-spade.png"
                sourceSize.width: Math.ceil(56 * Screen.devicePixelRatio * view.interfaceScale)
                mipmap: true
                fillMode: Image.PreserveAspectFit
            }
            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                text: view.up ? qsTr("No uploads in progress") : qsTr("Ready to download")
                color: view.colors.text
                font.pixelSize: 19
                font.weight: Font.DemiBold
            }
            Label {
                visible: emptyQueue.height > 64
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                text: view.up ? qsTr("Select a file or folder to upload.") + "  " + qsTr("Drop files and folders here.")
                    : qsTr("Drop a MEGA or MegaCrypter link here or press Ctrl+L to paste one.")
                wrapMode: Text.Wrap
                color: view.colors.muted
                font.pixelSize: 14
            }
        }
    }
}
