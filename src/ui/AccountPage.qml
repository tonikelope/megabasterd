pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts

ColumnLayout {
    id: page

    required property AppTheme colors
    required property var account
    required property var book
    required property var sessions
    required property bool shareDefault
    property int splitFolderMiB: 20450
    required property bool metadataDefault
    required property bool verifyPartsDefault
    spacing: width < 550 ? 10 : 18
    function acceptsUpload(event) {
        return !confirmUpload.visible && !confirmUpload.queue.allocating && event.hasUrls &&
               (event.supportedActions & Qt.CopyAction) && event.urls.length > 0 &&
               Array.from(event.urls).every(url => account.uploadDisplayName(url).length > 0)
    }
    function dropUpload(event, specific = false) {
        if (!acceptsUpload(event)) return
        confirmUpload.showSelection(event.urls, specific)
        event.accept(Qt.CopyAction)
    }
    signal manageTarget(var target, var files, var draft)
    signal batchStarted(var target)
    signal cancelFilePreparation(var target)
    function newUpload(files, specific = false, draft = null) {
        confirmUpload.selectInputs(files || [], specific, !!(draft && draft.reviewed))
        uploadPath.text = draft ? draft.directory : ""
        if (draft) shareUploads.checked = draft.share === true
        uploadOptions.returning = draft ? draft.options : null
    }
    property var checkedRows: new Set()
    function markRow(row, marked) {
        if (marked) checkedRows.add(row)
        else checkedRows.delete(row)
        checkedRowsChanged()
    }
    function selectVisible() {
        const rows = new Set()
        for (let i = 0; i < rootFiles.count; ++i) rows.add(i)
        checkedRows = rows
    }
    Connections {
        target: page.account
        function onModelReset() { page.checkedRows = new Set() }
        function onStateChanged() {
            if (page.account.signedIn || (!page.account.busy && !page.account.mfaRequired))
                saveOnLogin.checked = false
        }
    }
    onAccountChanged: {
        checkedRows = new Set()
        if (nodeActions) nodeActions.close()
        if (nameDialog) nameDialog.close()
        if (loginForm) loginForm.clearFields()
        if (saveOnLogin) saveOnLogin.checked = false
        if (forgetDialog) forgetDialog.close()
        if (importDialog) importDialog.close()
        if (confirmUpload) confirmUpload.close()
        if (uploadDialog) uploadDialog.close()
        if (folderDialog) folderDialog.close()
        if (rootFiles) rootFiles.positionViewAtBeginning()
    }
    onVisibleChanged: {
        if (!visible && loginForm) {
            loginForm.clearFields()
            saveOnLogin.checked = false
        }
    }

    LinkConfirmation {
        id: confirmation
        colors: page.colors
        account: page.account
    }
    ActionMenu {
        id: nodeActions
        objectName: "nodeActions"
        property int row: -1
        property string revision
        property string label
        property var options: ({ createRows: [], revokeRows: [], copyRows: [] })
        property bool multiple: false
        function show(item, x, y) {
            row = item === selectionActions ? -1 : item.index
            label = row === -1 ? "" : item.nodeName
            const rows = row === -1 || page.checkedRows.has(row) ? Array.from(page.checkedRows) : [row]
            multiple = rows.length > 1 || row === -1
            revision = page.account.folderRevision
            options = page.account.linkOptions(rows)
            const point = item.mapToItem(page, x, y)
            popup(page, point.x, point.y)
        }
        padding: 5
        widthLimit: page.width
        background: Rectangle { radius: 9; color: page.colors.surface; border.color: page.colors.line }
        component Option: ActionChoice {
            colors: page.colors
            enabled: page.account.canUpload && nodeActions.revision === page.account.folderRevision
        }
        Option {
            symbol: "copy"
            objectName: "copyDriveLinks"
            visible: nodeActions.options.copyRows.length > 0
            text: nodeActions.options.copyRows.length > 1 ? qsTr("Copy public links") : qsTr("Copy public link")
            onTriggered: page.account.copyLinks(nodeActions.options.copyRows, nodeActions.revision)
        }
        Option {
            symbol: "link"
            objectName: "createDriveLinks"
            visible: nodeActions.options.createRows.length > 0
            text: nodeActions.options.createRows.length > 1 ? qsTr("Create public links") : qsTr("Create public link")
            onTriggered: confirmation.show(nodeActions.revision, nodeActions.options.createRows,
                                           nodeActions.options.createLabels, false)
        }
        Option {
            symbol: "unlink"
            objectName: "revokeDriveLinks"
            visible: nodeActions.options.revokeRows.length > 0
            text: nodeActions.options.revokeRows.length > 1 ? qsTr("Revoke public links") : qsTr("Revoke public link")
            onTriggered: confirmation.show(nodeActions.revision, nodeActions.options.revokeRows,
                                           nodeActions.options.revokeLabels, true)
        }
        Option {
            symbol: "check"
            objectName: "selectListedNodes"
            visible: rootFiles.count > 1 && page.checkedRows.size !== rootFiles.count
            text: qsTr("Select visible items")
            onTriggered: page.selectVisible()
        }
        Option {
            symbol: "cancel"
            visible: page.checkedRows.size > 0
            text: qsTr("Clear selection")
            onTriggered: page.checkedRows = new Set()
        }
        ActionChoice {
            symbol: "rename"
            visible: !nodeActions.multiple
            objectName: "renameNode"
            colors: page.colors
            text: qsTr("Rename")
            enabled: page.account.canUpload && nodeActions.revision === page.account.folderRevision
            onTriggered: nameDialog.show(nodeActions.row, nodeActions.label, nodeActions.revision)
        }
        ActionChoice {
            symbol: "document"
            colors: page.colors
            visible: !nodeActions.multiple
            objectName: "copyNodeName"
            text: qsTr("Copy name")
            onTriggered: page.account.copyNode(nodeActions.row, nodeActions.revision, false)
        }
        ActionChoice {
            symbol: "path"
            colors: page.colors
            visible: !nodeActions.multiple
            objectName: "copyNodePath"
            text: qsTr("Copy path")
            onTriggered: page.account.copyNode(nodeActions.row, nodeActions.revision, true)
        }
    }

    Dialog {
        id: nameDialog
        objectName: "nodeNameDialog"
        property int row: -1
        property string revision
        property string previous
        readonly property bool renaming: row >= 0
        readonly property string problem: visible && nameField.text && page.account.folderRevision === revision
            ? page.account.nodeNameError(row, revision, nameField.text) : ""
        function show(index, label, version) {
            row = index
            previous = label
            revision = version
            nameField.text = label
            open()
        }
        function submit() {
            if (saveName.enabled && page.account.changeNodeName(row, revision, nameField.text)) close()
        }
        onOpened: {
            nameField.forceActiveFocus()
            nameField.selectAll()
        }
        modal: true
        focus: true
        anchors.centerIn: Overlay.overlay
        padding: 18
        width: Math.min(480, confirmUpload.width - 24)
        background: Rectangle { radius: 13; color: page.colors.surface; border.color: page.colors.controlLine }
        contentItem: ColumnLayout {
            spacing: 12
            Label {
                text: nameDialog.renaming ? qsTr("Rename") : qsTr("Create folder")
                font.pixelSize: 20
                font.weight: Font.DemiBold
                color: page.colors.text
            }
            Label {
                Layout.fillWidth: true
                color: page.colors.muted
                text: page.account.accountName + "  " + page.account.folderPath
                elide: Text.ElideMiddle
                textFormat: Text.PlainText
            }
            AppTextField {
                id: nameField
                objectName: "nodeNameField"
                Layout.fillWidth: true
                colors: page.colors
                placeholderText: nameDialog.renaming ? qsTr("New name") : qsTr("Folder name")
                Accessible.name: placeholderText
                onAccepted: nameDialog.submit()
            }
            Label {
                Layout.fillWidth: true
                visible: text.length > 0
                text: nameDialog.problem
                wrapMode: Text.Wrap
                color: page.colors.accent
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                AppButton { colors: page.colors; text: qsTr("Cancel"); onClicked: nameDialog.close() }
                AppButton {
                    id: saveName
                    objectName: "saveNodeName"
                    colors: page.colors
                    primary: true
                    text: nameDialog.renaming ? qsTr("Rename") : qsTr("Create")
                    enabled: page.account.canUpload && page.account.folderRevision === nameDialog.revision
                        && nameField.text.length > 0 && nameField.text !== nameDialog.previous && !nameDialog.problem
                    onClicked: nameDialog.submit()
                }
            }
        }
    }

    Dialog {
        id: forgetDialog
        objectName: "forgetAccountDialog"
        modal: true
        anchors.centerIn: Overlay.overlay
        padding: 20
        width: Math.min(460, parent.width - 44)
        background: Rectangle { radius: 13; color: page.colors.surface; border.color: page.colors.controlLine }
        contentItem: ColumnLayout {
            spacing: 15
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: page.colors.text
                font.weight: Font.DemiBold
                text: qsTr("Remove this account from the list?")
            }
            Label {
                Layout.fillWidth: true
                elide: Text.ElideMiddle
                textFormat: Text.PlainText
                color: page.colors.muted
                text: page.account.accountName
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                AppButton { colors: page.colors; text: qsTr("Cancel"); onClicked: forgetDialog.close() }
                AppButton {
                    objectName: "confirmForgetAccount"
                    colors: page.colors
                    primary: true
                    text: qsTr("Remove")
                    onClicked: {
                        forgetDialog.close()
                        page.book.remove(page.account)
                    }
                }
            }
        }
    }

    FolderDialog {
        id: folderDialog
        title: qsTr("Upload folder")
        onAccepted: confirmUpload.showSelection([selectedFolder], !confirmUpload.visible)
    }
    FileDialog {
        id: uploadDialog

        title: qsTr("Choose files to upload")
        fileMode: FileDialog.OpenFiles
        onAccepted: confirmUpload.showSelection(selectedFiles, !confirmUpload.visible)
    }

    Dialog {
        id: importDialog
        objectName: "importLinkDialog"
        anchors.centerIn: Overlay.overlay
        width: Math.min(570, Overlay.overlay.width - 44)
        height: Math.min(350, Overlay.overlay.height - 44)
        modal: true
        padding: 18
        readonly property var urls: visible ? confirmUpload.queue.importLinks(importText.text) : []
        onOpened: {
            if (confirmUpload.queue.importingLinks) importText.text = Array.from(confirmUpload.files).join("\n")
            importText.forceActiveFocus()
        }
        onClosed: importText.clear()
        background: Rectangle {
            radius: 13
            color: page.colors.surface
            border.color: page.colors.line
        }
        contentItem: ColumnLayout {
            spacing: 12
            Label {
                Layout.fillWidth: true
                color: page.colors.text
                text: qsTr("Import MEGA links")
                font.pixelSize: 22
                font.weight: Font.DemiBold
                wrapMode: Text.Wrap
            }
            AppTextScroll {
                Layout.fillWidth: true
                Layout.fillHeight: true
                AppTextArea {
                    id: importText
                    objectName: "importLinkText"
                    colors: page.colors
                    placeholderText: qsTr("Paste one MEGA file or folder link per line.")
                    onSubmitted: if (checkLinks.enabled) checkLinks.click()
                }
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                visible: importText.text.trim().length > 0 && !importDialog.urls.length
                color: page.colors.accent
                text: qsTranslate("mb2::desktop::UploadQueue", "Could not read the MEGA links.")
            }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                AppButton {
                    colors: page.colors
                    text: qsTr("Cancel")
                    onClicked: importDialog.close()
                }
                AppButton {
                    id: checkLinks
                    objectName: "checkImportLinks"
                    colors: page.colors
                    primary: true
                    enabled: importDialog.urls.length > 0
                    text: qsTr("Check links")
                    onClicked: {
                        const links = Array.from(importDialog.urls)
                        importDialog.close()
                        confirmUpload.showFiles(links)
                    }
                }
            }
        }
    }

    Dialog {
        id: confirmUpload
        readonly property real panelHeight: Overlay.overlay ? Overlay.overlay.height : 600

        objectName: "uploadBatchDialog"
        property var files: []
        readonly property var queue: page.account.uploadQueue
        property var chosenAccount: null
        readonly property var destination: chosenAccount || page.account
        readonly property bool eligible: visible && uploadOptions.hasCandidate()
        property var checkingAccount: null
        property bool spaceUnavailable: false
        property bool insufficientSpace: false
        readonly property bool manual: visible && !autoSwitch.checked
        readonly property double requiredBytes: uploadOptions.requiredBytes
        function updateSpace() {
            insufficientSpace = manual && queue.selectionReady && destination.canAppend &&
                !queue.selectionFits(destination, requiredBytes)
        }
        function checkDestination(account) {
            if (!manual || !account || checkingAccount || uploadAccess.waiting) return
            spaceUnavailable = false
            chosenAccount = account
            // A running batch owns its SDK session and accounts for its reservations.
            if (account.busy || (!account.signedIn && (!account.imported || account.mfaRequired))) return
            checkingAccount = account
            if (account.signedIn) account.queryStorage()
            else page.book.connectOnDemand(account, "")
            if (!account.busy) checkingAccount = null
            updateSpace()
        }
        Connections {
            target: confirmUpload.manual ? confirmUpload.queue : null
            function onChanged() { confirmUpload.updateSpace() }
        }
        Connections {
            target: confirmUpload.manual ? confirmUpload.destination : null
            function onStateChanged() {
                if (target && confirmUpload.checkingAccount === target && !target.busy) {
                    confirmUpload.spaceUnavailable = target.signedIn && target.freeBytes < 0
                    confirmUpload.checkingAccount = null
                }
                confirmUpload.updateSpace()
            }
        }
        Connections {
            target: confirmUpload.queue
            function onSelectionChanged() {
                if (confirmUpload.queue.selectionReady && !confirmUpload.queue.importingLinks)
                    confirmUpload.files = Array.from(confirmUpload.queue.draftFiles)
                if (confirmUpload.queue.selectionReady && confirmUpload.queue.canNameFolder &&
                        rootName.valid && rootName.text !== confirmUpload.queue.remoteRoot)
                    rootName.text = confirmUpload.queue.remoteRoot
                confirmUpload.updateSpace()
            }
        }
        onManualChanged: {
            if (!manual) {
                checkingAccount = null
                spaceUnavailable = false
            }
            updateSpace()
        }
        onRequiredBytesChanged: updateSpace()
        onDestinationChanged: if (visible) updateSpace()
        Dialog {
            objectName: "uploadSpaceProgress"
            anchors.centerIn: Overlay.overlay
            width: Math.min(480, confirmUpload.width - 24)
            padding: 20
            modal: true
            focus: true
            visible: confirmUpload.manual && !!confirmUpload.checkingAccount
            closePolicy: Popup.NoAutoClose
            background: Rectangle { radius: 12; color: page.colors.surface; border.color: page.colors.controlLine }
            contentItem: RowLayout {
                spacing: 14
                SearchEyes { colors: page.colors }
                ColumnLayout {
                    Layout.fillWidth: true
                    Label {
                        Layout.fillWidth: true
                        text: qsTranslate("mb2::desktop::AccountController", "Checking available space…")
                        color: page.colors.text
                        wrapMode: Text.Wrap
                        font.weight: Font.DemiBold
                    }
                    Label {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        color: page.colors.muted
                        text: confirmUpload.checkingAccount?.accountName ?? ""
                        textFormat: Text.PlainText
                        elide: Text.ElideMiddle
                    }
                }
            }
        }
        readonly property int parts: uploadOptions.parts
        function manageDestination() {
            const urls = Array.from(files)
            const account = destination
            const draft = { directory: uploadPath.text, share: shareUploads.checked, reviewed: queue.parkReview(),
                            options: queue.selectionReady ? uploadOptions.draft() : null }
            close()
            page.manageTarget(account, urls, draft)
        }
        function showFiles(urls) { showSelection(urls, false) }
        function showSelection(urls, specific) {
            if (visible && queue.selectionReady && !queue.importingLinks && !specific &&
                    Array.from(urls).every(url => String(url).startsWith("file:"))) {
                if (!queue.inspecting) queue.appendDraft(urls)
                return
            }
            selectInputs(urls, specific, false)
        }
        Connections {
            target: confirmUpload.queue.review
            function onEdited() {
                if (!confirmUpload.visible || confirmUpload.queue.inspecting) return
                if (!confirmUpload.queue.review.any) return
                uploadOptions.returning = uploadOptions.draft()
                confirmUpload.queue.editDraft()
            }
        }
        function selectInputs(urls, specific, resumeReview) {
            if (!visible) chosenAccount = null
            files = Array.from(urls)
            queue.inspect(files, resumeReview)
            uploadOptions.reset()
            if (!visible) shareUploads.checked = page.shareDefault
            if (!visible) autoSwitch.checked = !specific && uploadOptions.hasCandidate()
            open()
        }
        parent: Overlay.overlay
        property point userPosition: Qt.point(-1, -1)
        readonly property bool positioned: userPosition.x >= 0
        readonly property real panelWidth: parent ? parent.width : 0
        x: Math.round(positioned ? Math.max(22, Math.min(userPosition.x, panelWidth - width - 22)) : (panelWidth - width) / 2)
        y: Math.round(positioned ? Math.max(18, Math.min(userPosition.y, panelHeight - height - 18)) : (panelHeight - height) / 2)
        property real userWidth: 0
        property real userHeight: 0
        width: Math.min(userWidth || 980, Math.max(0, panelWidth - 44))
        readonly property real preferredHeight: body.implicitHeight + 112 + 40
        height: Math.min(Math.max(0, panelHeight - 36), userHeight || preferredHeight)
        modal: true
        padding: 18
        onAboutToHide: uploadAccess.reset()
        onClosed: {
            rootName.clear()
            queue.clearSelection()
            uploadPath.clear()
            files = []
            chosenAccount = null
            accountsPopup.close()
        }
        background: Rectangle {
            radius: 13
            color: page.colors.surface
            border.color: page.colors.controlLine
        }
        MouseArea {
            id: uploadGrip
            objectName: "uploadResizeGrip"
            parent: confirmUpload.background
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.rightMargin: 1
            anchors.bottomMargin: 1
            width: 18
            height: 18
            z: 20
            cursorShape: Qt.SizeFDiagCursor
            preventStealing: true
            property point startPoint
            property size startSize
            onPressed: mouse => {
                startPoint = mapToItem(Overlay.overlay, mouse.x, mouse.y)
                startSize = Qt.size(confirmUpload.width, confirmUpload.height)
            }
            onPositionChanged: mouse => {
                if (!pressed) return
                const p = mapToItem(Overlay.overlay, mouse.x, mouse.y)
                // Keep centered resizing until the user moves the dialog.
                const d = confirmUpload
                const factor = d.positioned ? 1 : 2
                const maxWidth = d.panelWidth - 22 - (d.positioned ? d.x : 22)
                const maxHeight = d.panelHeight - 18 - (d.positioned ? d.y : 18)
                d.userWidth = Math.min(maxWidth, Math.max(540, startSize.width + factor * (p.x - startPoint.x)))
                d.userHeight = Math.min(maxHeight, Math.max(270, startSize.height + factor * (p.y - startPoint.y)))
            }
            onDoubleClicked: {
                confirmUpload.userPosition = Qt.point(-1, -1)
                confirmUpload.userWidth = 0
                confirmUpload.userHeight = 0
            }
            Repeater {
                model: 3
                Rectangle {
                    required property int index
                    color: page.colors.muted
                    width: 16 - index * 5
                    height: 2
                    rotation: -45
                    radius: 1
                    x: parent.width - 11 + index * 2 - width / 2
                    y: parent.height - 12 + index * 2
                }
            }
        }
        Popup {
            id: accountsPopup
            anchors.centerIn: Overlay.overlay
            width: Math.min(490, confirmUpload.width - 36)
            height: Math.min(400, confirmUpload.panelHeight - 80)
            modal: true
            focus: true
            padding: 14
            onOpened: accountFilter.forceActiveFocus()
            onClosed: accountFilter.clear()
            background: Rectangle { radius: 11; color: page.colors.surface; border.color: page.colors.controlLine }
            contentItem: ColumnLayout {
                AppTextField {
                    id: accountFilter
                    colors: page.colors
                    Layout.fillWidth: true
                    placeholderText: qsTranslate("AccountList", "Search accounts")
                    onAccepted: if (choices.count === 1) choices.choose(0)
                }
                ListView {
                    id: choices
                    objectName: "uploadDestinationChoices"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    reuseItems: true
                    ScrollBar.vertical: ScrollBar { policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
                    readonly property var ordered: accountsPopup.visible ? page.sessions.filter(s => s.accountName.length)
                        .sort((a,b) => Number(b.signedIn)-Number(a.signedIn) || a.accountName.localeCompare(b.accountName)) : []
                    model: {
                        const q = accountFilter.text.trim().toLowerCase()
                        return q.length ? ordered.filter(s => s.accountName.toLowerCase().includes(q)) : ordered
                    }
                    function choose(index) {
                        if (!accountsPopup.visible || index < 0 || index >= model.length) return
                        const selected = model[index]
                        accountsPopup.close()
                        confirmUpload.checkDestination(selected)
                    }
                    delegate: ItemDelegate {
                        id: choice
                        required property int index
                        required property var modelData
                        width: choices.width - 12
                        height: 42
                        background: Rectangle { color: choice.hovered ? page.colors.highlight : "transparent"; radius: 7 }
                        contentItem: RowLayout {
                            Rectangle { width: 8; height: 8; radius: 4; color: choice.modelData.signedIn ? "#20c765" : page.colors.controlLine }
                            Label {
                                Layout.fillWidth: true
                                color: page.colors.text
                                text: choice.modelData.accountName
                                textFormat: Text.PlainText
                                elide: Text.ElideMiddle
                            }
                            Label { text: choice.modelData.storageText; color: page.colors.muted }
                        }
                        onClicked: choices.choose(index)
                    }
                }
            }
        }
        contentItem: ColumnLayout {
            spacing: 10
            ScrollView {
                id: uploadScroll
                ScrollBar.vertical.policy: ScrollBar.vertical.size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                contentWidth: availableWidth
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                ColumnLayout {
                    id: body
                    height: Math.max(implicitHeight, uploadScroll.availableHeight)
                    enabled: !uploadAccess.waiting
                    width: parent.width - 10
                    spacing: 8
                    GridLayout {
                        id: uploadHeader
                        Layout.fillWidth: true
                        readonly property int buttonsWidth: filesButton.implicitWidth + folderButton.implicitWidth +
                            chooseLinks.implicitWidth + 2 * columnSpacing
                        columns: width >= heading.implicitWidth + buttonsWidth + 24 ? 4 : width >= buttonsWidth ? 3 : 1
                        columnSpacing: 8
                        rowSpacing: 8
                        Label {
                            id: heading
                            Layout.fillWidth: true
                            Layout.columnSpan: uploadHeader.columns === 3 ? 3 : 1
                            color: page.colors.text
                            text: qsTr("New upload")
                            DialogMoveArea {
                                objectName: "uploadMoveArea"
                                dialog: confirmUpload
                                onMoved: (left, top) => {
                                    const d = confirmUpload
                                    d.userPosition = Qt.point(Math.max(22, Math.min(left, d.panelWidth - d.width - 22)),
                                                              Math.max(18, Math.min(top, d.panelHeight - d.height - 18)))
                                }
                            }
                            font.pixelSize: 24
                            font.weight: Font.DemiBold
                        }
                        AppButton {
                            id: filesButton
                            Layout.fillWidth: uploadHeader.columns !== 4
                            colors: page.colors
                            objectName: "selectUploadFiles"
                            text: qsTr("Select files")
                            symbol: "document"
                            onClicked: uploadDialog.open()
                        }
                        AppButton {
                            id: folderButton
                            Layout.fillWidth: uploadHeader.columns !== 4
                            colors: page.colors
                            objectName: "chooseUploadFolder"
                            text: qsTr("Select folder")
                            symbol: "folder"
                            onClicked: folderDialog.open()
                        }
                        AppButton {
                            id: chooseLinks
                            Layout.fillWidth: uploadHeader.columns !== 4
                            objectName: "chooseUploadLinks"
                            colors: page.colors
                            symbol: "link"
                            text: confirmUpload.queue.importingLinks ? qsTr("Edit") : qsTr("Import MEGA links")
                            onClicked: importDialog.open()
                        }
                    }
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.fillHeight: draftTree.visible || !confirmUpload.files.length
                        Layout.minimumHeight: implicitHeight
                        implicitHeight: draftTree.visible ? 58 + Math.min(196, Math.max(50, draftTree.contentHeight + 16))
                                        : confirmUpload.files.length ? 72 : Math.max(72, Math.min(144, confirmUpload.panelHeight - 500))
                        SelectionTree {
                            id: draftTree
                            objectName: "draftUploadTree"
                            prefix: "draft"
                            splitBytes: uploadOptions.splitBytes
                            sourceModel: confirmUpload.queue.review
                            visible: count > 0 && !confirmUpload.queue.importingLinks
                            enabled: !confirmUpload.queue.inspecting
                            colors: page.colors
                            anchors.topMargin: 58
                        }
                        radius: 10
                        color: uploadSourceDrop.containsDrag
                               ? Qt.tint(page.colors.input, Qt.alpha(page.colors.upload, 0.12)) : page.colors.input
                        border.width: uploadSourceDrop.containsDrag ? 3 : 1
                        border.color: uploadSourceDrop.containsDrag ? page.colors.upload : page.colors.line
                        DropArea {
                            id: uploadSourceDrop
                            objectName: "uploadSourceDrop"
                            anchors.fill: parent
                            function accepts(event) {
                                return !confirmUpload.queue.inspecting && event.hasUrls && (event.supportedActions & Qt.CopyAction) && event.urls.length > 0 &&
                                    Array.from(event.urls).every(url => page.account.uploadDisplayName(url).length > 0)
                            }
                            onEntered: event => { event.accepted = accepts(event) }
                            onDropped: event => {
                                if (!accepts(event)) return
                                confirmUpload.showFiles(event.urls)
                                event.accept(Qt.CopyAction)
                            }
                        }
                        AppCheckBox {
                            id: selectDraft
                            objectName: "allUploadEntries"
                            visible: draftTree.visible && (draftTree.count > 1 || confirmUpload.queue.foldersSelected)
                            enabled: !confirmUpload.queue.inspecting
                            anchors.right: parent.right
                            anchors.rightMargin: 12
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.verticalCenterOffset: (58 - parent.height) / 2
                            colors: page.colors
                            text: qsTranslate("EditMenu", "Select all")
                            tristate: true
                            checkState: confirmUpload.queue.review.all ? Qt.Checked : confirmUpload.queue.review.any ? Qt.PartiallyChecked : Qt.Unchecked
                            nextCheckState: function() {
                                confirmUpload.queue.review.selectAll(!confirmUpload.queue.review.all)
                                return checkState
                            }
                        }
                        ColumnLayout {
                            anchors.left: parent.left
                            anchors.verticalCenterOffset: draftTree.visible ? (58 - parent.height) / 2 : 0
                            anchors.right: selectDraft.visible ? selectDraft.left : parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.margins: 12
                            Label {
                                Layout.fillWidth: true
                                visible: !draftTree.visible
                                objectName: "uploadSourceCaption"
                                horizontalAlignment: !confirmUpload.files.length ? Text.AlignHCenter : Text.AlignLeft
                                text: !confirmUpload.files.length ? qsTr("Drop files and folders here.") :
                                    confirmUpload.queue.importingLinks ? (confirmUpload.queue.importName ||
                                        (confirmUpload.files.length === 1 ? qsTranslate("Main", "1 link")
                                            : qsTranslate("Main", "%1 links").arg(confirmUpload.files.length))) :
                                    confirmUpload.queue.selectionReady ? (confirmUpload.queue.selectedSources === 1
                                        ? (confirmUpload.queue.remoteRoot || confirmUpload.queue.selectedName) : qsTr("%1 files").arg(confirmUpload.queue.selectedSources)) :
                                    confirmUpload.files.length === 1 ? page.account.uploadDisplayName(confirmUpload.files[0])
                                        : qsTr("%1 files").arg(confirmUpload.files.length)
                                textFormat: Text.PlainText
                                elide: Text.ElideMiddle
                                font.weight: Font.DemiBold
                                color: page.colors.text
                            }
                            Label {
                                objectName: "uploadSelectionSummary"
                                Layout.fillWidth: true
                                font.weight: draftTree.visible ? Font.DemiBold : Font.Normal
                                fontSizeMode: draftTree.visible ? Text.HorizontalFit : Text.FixedSize
                                minimumPixelSize: 11
                                text: draftTree.visible ? confirmUpload.queue.review.summary : confirmUpload.queue.selectionText
                                visible: text.length > 0
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                color: draftTree.visible ? page.colors.text : confirmUpload.queue.selectionReady || confirmUpload.queue.inspecting ? page.colors.muted : page.colors.accent
                            }
                        }
                    }
                    RowLayout {
                        id: rootEditor
                        visible: confirmUpload.queue.canNameFolder
                        Layout.fillWidth: true
                        Label {
                            id: rootLabel
                            text: qsTranslate("UploadReviewDialog", "Folder name on MEGA")
                            color: page.colors.text
                            Layout.maximumWidth: body.width * 0.46
                            wrapMode: Text.Wrap
                        }
                        AppTextField {
                            id: rootName
                            objectName: "uploadRootName"
                            Layout.fillWidth: true
                            colors: page.colors
                            Accessible.name: rootLabel.text
                            placeholderText: confirmUpload.queue.selectedName
                            readonly property bool valid: !rootEditor.visible || !text.length || confirmUpload.queue.validFolderName(text)
                            onTextChanged: if (rootEditor.visible) confirmUpload.queue.setDraftRoot(text)
                        }
                    }
                    Label {
                        visible: !rootName.valid
                        Layout.fillWidth: true
                        text: qsTranslate("mb2::desktop::AccountController", "Invalid file or folder name.")
                        wrapMode: Text.Wrap
                        color: page.colors.accent
                    }
                    VideoDetails {
                        Layout.fillWidth: true
                        colors: page.colors
                        queue: confirmUpload.queue
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Label { Layout.fillWidth: true; color: page.colors.text; text: qsTr("Destination"); font.weight: Font.DemiBold }
                        AppSwitch {
                            id: autoSwitch
                            enabled: confirmUpload.eligible || checked
                            objectName: "autoAllocation"
                            helpText: qsTr("Automatically selects an account with enough free space for each upload.")
                            colors: page.colors
                            text: qsTr("Automatic allocation")
                        }
                    }
                    RowLayout {
                        visible: !autoSwitch.checked
                        Layout.fillWidth: true
                        AppButton {
                            Layout.fillWidth: true
                            objectName: "chooseDestinationAccount"
                            colors: page.colors
                            symbol: "accounts"
                            text: confirmUpload.destination.accountName
                                ? confirmUpload.destination.accountName + (confirmUpload.destination.signedIn ? "  " + confirmUpload.destination.folderPath : "")
                                : qsTr("Select an account")
                            onClicked: {
                                if (page.sessions.some(s => s.accountName.length)) accountsPopup.open()
                                else confirmUpload.manageDestination()
                            }
                        }
                        Label {
                            visible: !confirmUpload.checkingAccount && !confirmUpload.spaceUnavailable &&
                                confirmUpload.destination.displayedFree >= 0
                            text: confirmUpload.destination.storageText
                            color: confirmUpload.insufficientSpace ? page.colors.accent : page.colors.download
                        }
                        AppButton {
                            colors: page.colors
                            symbol: "open"
                            implicitWidth: 42
                            Accessible.name: qsTr("Manage account")
                            ToolTip.visible: hovered || visualFocus
                            ToolTip.text: Accessible.name
                            onClicked: confirmUpload.manageDestination()
                        }
                    }
                    DestinationAccess {
                        id: uploadAccess
                        objectName: "uploadAccess"
                        Layout.fillWidth: true
                        colors: page.colors
                        book: page.book
                        account: confirmUpload.visible && !autoSwitch.checked ? confirmUpload.destination : null
                        ready: !!account && account.canAppend
                        onAccepted: if (startButton.enabled) startButton.click()
                        onConnected: destination => {
                            confirmUpload.updateSpace()
                            if (confirmUpload.visible && !autoSwitch.checked && destination === confirmUpload.destination)
                                startButton.submit(destination)
                        }
                    }
                    Label {
                        Layout.fillWidth: true
                        visible: confirmUpload.insufficientSpace || confirmUpload.spaceUnavailable
                        color: page.colors.accent
                        text: confirmUpload.spaceUnavailable
                            ? qsTranslate("mb2::desktop::AccountController", "Unable to verify the available space.")
                            : qsTranslate("mb2::desktop::AccountController", "No account has enough free space.")
                        wrapMode: Text.Wrap
                    }
                    Label {
                        visible: autoSwitch.checked
                        Layout.fillWidth: true
                        text: confirmUpload.eligible ?
                            qsTr("The first account with enough space will be used.") :
                            qsTranslate("mb2::desktop::AccountController", "No eligible accounts")
                        wrapMode: Text.Wrap
                        color: confirmUpload.eligible ? page.colors.muted : page.colors.accent
                    }
                    AppTextField {
                        id: uploadPath
                        objectName: "uploadRemotePath"
                        Layout.fillWidth: true
                        colors: page.colors
                        placeholderText: confirmUpload.queue.selectedSources > 1 && !confirmUpload.queue.importingLinks
                            ? qsTr("Batch folder (optional)") : qsTr("Remote folder (optional)")
                        readonly property bool validPath: page.account.validUploadPath(text)
                    }
                    Label {
                        visible: !uploadPath.validPath || uploadPath.activeFocus || uploadPath.text.length > 0
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: uploadPath.validPath ? page.colors.muted : page.colors.accent
                        text: uploadPath.validPath
                            ? qsTr("Missing folders will be created. Start with / to use the cloud root.")
                            : qsTr("Enter a valid folder path, such as /Photos/2026.")
                    }
                    Rectangle {
                        visible: !confirmUpload.queue.importingLinks || (autoSwitch.checked && confirmUpload.files.length > 1)
                        Layout.fillWidth: true
                        height: 1
                        color: page.colors.line
                    }
                    UploadOptions {
                        id: uploadOptions
                        Layout.fillWidth: true
                        visible: confirmUpload.queue.selectionReady
                        colors: page.colors
                        queue: confirmUpload.queue
                        sessions: page.sessions
                        automatic: autoSwitch.checked
                        splitFolderMiB: page.splitFolderMiB
                        metadataDefault: page.metadataDefault
                        verifyPartsDefault: page.verifyPartsDefault
                        fileCount: confirmUpload.queue.selectedSources
                    }
                    AppSwitch {
                        id: shareUploads
                        objectName: "shareAfterUpload"
                        helpText: qsTranslate("LinkConfirmation", "Public links will include the decryption keys.")
                        visible: !confirmUpload.queue.importingLinks
                        colors: page.colors
                        Layout.fillWidth: true
                        text: qsTr("Create public links after upload")
                    }
                    Label {
                        visible: shareUploads.visible && shareUploads.checked
                        Layout.fillWidth: true
                        text: qsTr("Anyone with a link can access the corresponding file or folder.")
                        wrapMode: Text.Wrap
                        color: page.colors.accent
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                AppButton {
                    colors: page.colors
                    text: qsTr("Cancel")
                    onClicked: confirmUpload.close()
                }
                AppButton {
                    id: startButton
                    colors: page.colors
                    primary: true
                    objectName: "startUpload"
                    text: confirmUpload.queue.importingLinks ? qsTr("Import") : qsTr("Start upload")
                    enabled: !confirmUpload.queue.inspecting && !confirmUpload.checkingAccount && !confirmUpload.insufficientSpace && uploadPath.validPath && !confirmUpload.queue.allocating && confirmUpload.queue.selectionReady && confirmUpload.files.length > 0
                        && !uploadAccess.waiting && uploadOptions.valid && rootName.valid && (!draftTree.visible || confirmUpload.queue.review.any)
                        && (autoSwitch.checked ? confirmUpload.eligible : confirmUpload.destination.canAppend || uploadAccess.canConnect)
                    onClicked: {
                        if (!enabled) return
                        if (!autoSwitch.checked && !confirmUpload.destination.canAppend) uploadAccess.connectAccount()
                        else submit(autoSwitch.checked ? page.account : confirmUpload.destination)
                    }
                    function submit(target) {
                        if (!enabled || (!autoSwitch.checked && !target.canAppend)) return
                        uploadOptions.submit(target, confirmUpload.files, shareUploads.visible && shareUploads.checked, uploadPath.text)
                        confirmUpload.close()
                        page.batchStarted(target)
                    }
                }
            }
        }
    }

    Label {
        Layout.fillWidth: true
        objectName: "accountSnapshot"
        visible: text.length > 0
        text: [page.account.cacheDetails, page.account.cacheDate.replace(/ /g, "\u00a0")].filter(Boolean).join(" / ")
        textFormat: Text.PlainText
        font.pixelSize: 13
        wrapMode: Text.Wrap
        color: page.colors.muted
    }
    Label {
        Layout.fillWidth: true
        text: page.account.planningMessage
        textFormat: Text.PlainText
        visible: text.length > 0
        wrapMode: Text.Wrap
        color: page.account.preparing ? page.colors.muted : page.colors.accent
    }
    Label {
        Layout.fillWidth: true
        text: page.account.message
        textFormat: Text.PlainText
        visible: text.length > 0
        wrapMode: Text.Wrap
        color: page.colors.muted
    }

    StackLayout {
        Layout.fillWidth: true
        Layout.fillHeight: true
        Layout.minimumWidth: 0
        Layout.minimumHeight: 0
        currentIndex: page.account.signedIn ? 1 : 0

        Flickable {
            id: loginScroll
            Layout.minimumWidth: 0
            Layout.minimumHeight: 0
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            flickableDirection: Flickable.VerticalFlick
            contentWidth: width
            contentHeight: loginPanel.implicitHeight
            ScrollBar.vertical: ScrollBar { id: loginBar; policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
            onVisibleChanged: if (visible) contentY = 0

            ColumnLayout {
                id: loginPanel
                width: Math.max(0, loginScroll.width - (loginScroll.contentHeight > loginScroll.height ? loginBar.implicitWidth + 4 : 0))
                spacing: 12

                Rectangle {
                    readonly property int inset: page.width < 550 ? 12 : 18
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    Layout.preferredHeight: loginForm.implicitHeight + 2 * inset
                    radius: 13
                    border.color: page.colors.line
                    color: page.colors.surface

                    ColumnLayout {
                        id: loginForm

                        anchors.fill: parent
                        anchors.margins: parent.inset
                        spacing: page.width < 550 ? 7 : 10

                        function clearFields() {
                            email.clear();
                            password.clear();
                            pin.clear();
                        }

                        function submit() {
                            if (!signInButton.enabled)
                                return;
                            if (page.account.imported) page.account.signInImported(pin.text, saveOnLogin.checked, true)
                            else page.account.signIn(email.text, password.text, pin.text, saveOnLogin.checked)
                            clearFields();
                        }

                        Label {
                            visible: page.account.imported
                            Layout.fillWidth: true
                            color: page.colors.text
                            font.weight: Font.DemiBold
                            font.pixelSize: 18
                            elide: Text.ElideMiddle
                            textFormat: Text.PlainText
                            text: page.account.accountName
                        }
                        Label {
                            visible: page.account.imported
                            Layout.fillWidth: true
                            color: page.colors.muted
                            wrapMode: Text.Wrap
                            text: page.account.remembered ? qsTr("Saved on this device") : qsTr("This session only")
                        }
                        AppTextField {
                            id: email
                            visible: !page.account.imported

                            Layout.fillWidth: true
                            colors: page.colors
                            objectName: "accountEmail"
                            placeholderText: qsTr("Email address")
                            Accessible.name: placeholderText
                            maximumLength: 320
                            inputMethodHints: Qt.ImhEmailCharactersOnly | Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
                            enabled: !page.account.busy
                            onAccepted: password.forceActiveFocus()
                        }

                        AppTextField {
                            id: password
                            visible: !page.account.imported

                            Layout.fillWidth: true
                            colors: page.colors
                            objectName: "accountPassword"
                            placeholderText: qsTr("Password")
                            Accessible.name: placeholderText
                            maximumLength: 1024
                            echoMode: TextInput.Password
                            inputMethodHints: Qt.ImhHiddenText | Qt.ImhSensitiveData | Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
                            enabled: !page.account.busy
                            onAccepted: {
                                if (pin.visible)
                                    pin.forceActiveFocus();
                                else
                                    loginForm.submit();
                            }
                        }

                        AppTextField {
                            id: pin

                            Layout.fillWidth: true
                            colors: page.colors
                            objectName: "accountPin"
                            placeholderText: qsTr("Verification code")
                            Accessible.name: placeholderText
                            maximumLength: 16
                            echoMode: TextInput.Password
                            inputMethodHints: Qt.ImhDigitsOnly | Qt.ImhHiddenText | Qt.ImhSensitiveData | Qt.ImhNoPredictiveText
                            visible: page.account.mfaRequired
                            enabled: !page.account.busy
                            onAccepted: loginForm.submit()
                        }

                        AppSwitch {
                            id: saveOnLogin
                            objectName: "saveOnLogin"
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            wrapLabel: true
                            colors: page.colors
                            enabled: !page.account.busy
                            text: qsTr("Save or renew the session on this device")
                        }

                        GridLayout {
                            Layout.topMargin: 4
                            Layout.fillWidth: false
                            Layout.maximumWidth: loginForm.width
                            Layout.minimumWidth: 0
                            columns: loginForm.width >= signInButton.implicitWidth + restoreButton.implicitWidth + columnSpacing ? 2 : 1
                            columnSpacing: 10
                            rowSpacing: 7

                            AppButton {
                                id: signInButton

                                colors: page.colors
                                primary: true
                                text: qsTr("Sign in")
                                objectName: "accountSignIn"
                                enabled: !page.account.busy && (page.account.imported || (email.text.trim().length > 0 && password.text.length > 0))
                                    && (!pin.visible || pin.text.trim().length > 0)
                                onClicked: loginForm.submit()
                            }

                            AppButton {
                                colors: page.colors
                                id: restoreButton
                                objectName: "accountRestore"
                                text: qsTr("Restore saved session")
                                enabled: !page.account.busy && (page.account.imported || email.text.trim().length > 0)
                                onClicked: {
                                    page.account.restore(page.account.imported ? page.account.accountName : email.text, true);
                                    loginForm.clearFields();
                                    saveOnLogin.checked = false
                                }
                            }
                        }
                    }
                }

                AppButton {
                    objectName: "forgetAccount"
                    colors: page.colors
                    visible: page.account.imported
                    enabled: !page.account.busy && !page.book.busy
                    text: qsTr("Remove account from this device")
                    onClicked: forgetDialog.open()
                }
            }
        }

        ColumnLayout {
            spacing: 16

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                AppButton {
                    colors: page.colors
                    text: qsTr("Refresh")
                    enabled: !page.account.busy
                    onClicked: page.account.refresh(true)
                }

                AppButton {
                    colors: page.colors
                    text: qsTr("Save session")
                    objectName: "accountSaveSession"
                    enabled: !page.account.busy
                    onClicked: page.account.saveSession()
                }

                Item { Layout.fillWidth: true }

                AppButton {
                    colors: page.colors
                    text: qsTr("Sign out on this device")
                    enabled: !page.account.busy
                    onClicked: page.account.signOut()
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                AppButton {
                    visible: page.account.canGoUp
                    colors: page.colors
                    enabled: !page.account.busy
                    text: qsTr("Up")
                    onClicked: page.account.up()
                }

                Label {
                    Layout.fillWidth: true
                    text: page.account.canGoUp ? page.account.folderPath : ""
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    color: page.colors.text
                    font.weight: Font.DemiBold
                }

                AppButton {
                    id: selectionActions
                    objectName: "driveSelection"
                    colors: page.colors
                    visible: page.checkedRows.size > 0
                    enabled: page.account.canUpload
                    text: qsTr("Selection") + "  " + page.checkedRows.size
                    onClicked: nodeActions.show(selectionActions, 0, height)
                }
                AppButton {
                    objectName: "copyAccountLinks"
                    colors: page.colors
                    enabled: page.account.canUpload
                    symbol: "link"
                    implicitWidth: 42
                    Accessible.name: qsTr("Copy all public links in this account")
                    ToolTip.visible: hovered || visualFocus
                    ToolTip.text: Accessible.name
                    onClicked: page.account.copyAccountLinks()
                }
                AppButton {
                    objectName: "createDriveFolder"
                    colors: page.colors
                    symbol: "folder-add"
                    enabled: page.account.canUpload
                    implicitWidth: 42
                    Accessible.name: qsTr("Create folder")
                    ToolTip.visible: hovered || visualFocus
                    ToolTip.text: Accessible.name
                    onClicked: nameDialog.show(-1, "", page.account.folderRevision)
                }
                AppButton {
                    objectName: "uploadFolder"
                    colors: page.colors
                    visible: !page.account.uploading && !page.account.preparing && !page.account.managingLinks
                    enabled: page.account.canAppend && !confirmUpload.queue.allocating
                    text: qsTr("Upload folder…")
                    onClicked: folderDialog.open()
                }
                AppButton {
                    colors: page.colors
                    visible: !page.account.uploading && !page.account.preparing && !page.account.managingLinks
                    primary: true
                    enabled: page.account.canAppend && !confirmUpload.queue.allocating
                    text: qsTr("Upload files…")
                    onClicked: uploadDialog.open()
                }

                AppButton {
                    visible: page.account.uploading
                    colors: page.colors
                    text: page.account.uploadPaused ? qsTr("Resume") : qsTr("Pause")
                    onClicked: page.account.pauseUpload(!page.account.uploadPaused)
                }

                AppButton {
                    visible: page.account.uploading || page.account.preparing || page.account.managingLinks
                    colors: page.colors
                    text: qsTr("Cancel")
                    onClicked: page.account.preparing ? page.cancelFilePreparation(page.account) : page.account.cancel()
                }
            }

            ProgressBar {
                Layout.fillWidth: true
                visible: page.account.uploading
                indeterminate: page.account.uploadProgress < 0
                value: Math.max(0, page.account.uploadProgress)
                Accessible.name: qsTr("Upload progress")
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.fillHeight: true
                radius: 13
                border.color: uploadDrop.containsDrag ? page.colors.accent : page.colors.line
                border.width: uploadDrop.containsDrag ? 2 : 1
                color: page.colors.surface

                ListView {
                    id: rootFiles

                    anchors.fill: parent
                    anchors.margins: 1
                    model: page.account
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    Accessible.name: qsTr("Files in %1").arg(page.account.folderPath)
                    ScrollBar.vertical: ScrollBar { policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }

                    delegate: Item {
                        id: node

                        required property int index
                        required property string nodeName
                        required property string nodeDetail
                        required property bool isFolder
                        required property int linkState

                        width: ListView.view.width
                        height: 47
                        objectName: "driveNode" + index
                        MouseArea {
                            anchors.fill: parent
                            acceptedButtons: Qt.RightButton
                            onClicked: event => nodeActions.show(node, event.x, event.y)
                        }
                        TapHandler {
                            enabled: node.isFolder && !page.account.busy
                            onDoubleTapped: page.account.enterFolder(node.index)
                        }

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 14
                            anchors.rightMargin: 14
                            spacing: 10

                            AppCheckBox {
                                objectName: "markDriveNode" + node.index
                                colors: page.colors
                                Layout.preferredWidth: 22
                                enabled: page.account.canUpload
                                Accessible.name: node.nodeName
                                checked: page.checkedRows.has(node.index)
                                onToggled: page.markRow(node.index, checked)
                            }
                            AppIcon {
                                ink: node.isFolder ? page.colors.upload : page.colors.muted
                                symbol: node.isFolder ? "folder" : "document"
                            }
                            Label {
                                Layout.fillWidth: true
                                text: node.nodeName
                                textFormat: Text.PlainText
                                elide: Text.ElideMiddle
                                color: page.colors.text
                            }

                            AppButton {
                                objectName: "copyDriveLink" + node.index
                                visible: node.linkState > 0
                                enabled: node.linkState === 1 && page.account.canUpload
                                colors: page.colors
                                symbol: "link"
                                implicitWidth: 34
                                implicitHeight: 34
                                Accessible.name: node.linkState === 1 ? qsTr("Copy public link") : qsTr("Unavailable link")
                                ToolTip.visible: hovered || visualFocus
                                ToolTip.text: Accessible.name
                                onClicked: page.account.copyLinks([node.index], page.account.folderRevision)
                            }
                            Label {
                                text: node.nodeDetail
                                color: page.colors.muted
                            }

                            AppButton {
                                visible: node.isFolder
                                colors: page.colors
                                enabled: !page.account.busy
                                text: qsTr("Open")
                                Accessible.name: qsTr("Open %1").arg(node.nodeName)
                                onClicked: page.account.enterFolder(node.index)
                            }
                            AppButton {
                                objectName: "nodeOptions" + node.index
                                colors: page.colors
                                symbol: "more"
                                implicitWidth: 34
                                implicitHeight: 34
                                Accessible.name: qsTr("More actions") + " / " + node.nodeName
                                onClicked: nodeActions.show(node, node.width - 220, node.height - 2)
                            }
                        }
                    }
                }

                Label {
                    anchors.centerIn: parent
                    visible: rootFiles.count === 0 && !page.account.busy && !page.account.message.length
                    text: qsTr("This folder is empty.")
                    color: page.colors.muted
                }

                DropArea {
                    id: uploadDrop

                    anchors.fill: parent
                    enabled: page.account.canAppend && !confirmUpload.visible
                    onEntered: event => { event.accepted = page.acceptsUpload(event) }
                    onDropped: event => page.dropUpload(event, true)
                }
            }

            AppButton {
                Layout.alignment: Qt.AlignRight
                colors: page.colors
                visible: page.account.hasMore
                enabled: !page.account.busy
                text: qsTr("Load more")
                onClicked: page.account.loadMore()
            }
        }
    }
}
