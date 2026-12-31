pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: dialog
    objectName: "accountChecksDialog"
    required property AppTheme colors
    required property var batch
    required property var canQuit
    required property bool actionsPending
    property bool exitPending: false
    function finishExit() {
        if (!exitPending || actionsPending) return
        exitPending = false
        if (visible && batch.successful && canQuit()) batch.requestExit()
    }
    onActionsPendingChanged: if (exitPending && !actionsPending) Qt.callLater(finishExit)
    readonly property string titleText: qsTr("Check accounts")
    readonly property bool reviewing: !batch.busy && !batch.finished
    readonly property int scope: reviewing && onlyNew.checked ? batch.pending : batch.total
    signal selected(var account, bool updated)
    function show() {
        onlyNew.checked = false
        exitWhenDone.checked = false
        if (batch.total === 1) batch.start(false)
        open()
    }
    modal: true
    focus: true
    padding: 18
    anchors.centerIn: Overlay.overlay
    width: Math.min(682, Overlay.overlay.width - 44)
    height: Math.min(implicitHeight, Overlay.overlay.height - 36)
    closePolicy: batch.busy ? Popup.NoAutoClose : Popup.CloseOnEscape
    onClosed: { exitPending = false; confirmClear.close(); batch.reset() }
    background: Rectangle { radius: 13; color: dialog.colors.surface; border.color: dialog.colors.controlLine }
    Connections {
        target: dialog.batch
        function onCompleted() {
            results.positionViewAtBeginning()
            dialog.exitPending = exitWhenDone.checked && dialog.batch.successful && dialog.canQuit()
            if (dialog.exitPending) Qt.callLater(dialog.finishExit)
        }
    }
    Dialog {
        id: confirmClear
        objectName: "confirmExpiredSessions"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(484, parent.width - 40)
        modal: true
        focus: true
        padding: 20
        closePolicy: Popup.CloseOnEscape
        background: Rectangle { radius: 13; color: dialog.colors.surface; border.color: dialog.colors.controlLine }
        onOpened: keepSessions.forceActiveFocus()
        contentItem: ColumnLayout {
            spacing: 16
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: dialog.colors.text
                font.pixelSize: 18
                font.weight: Font.DemiBold
                text: qsTr("Clear expired sessions") + "  (" + dialog.batch.expired + ")"
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: dialog.colors.text
                text: qsTr("Only expired MEGA sessions on this device will be cleared. Accounts, passwords and cached files will be kept.")
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Item { Layout.fillWidth: true }
                AppButton {
                    id: keepSessions
                    objectName: "keepExpiredSessions"
                    colors: dialog.colors
                    text: qsTranslate("AccountList", "Cancel")
                    onClicked: confirmClear.reject()
                }
                AppButton {
                    objectName: "removeExpiredSessions"
                    colors: dialog.colors
                    primary: true
                    text: qsTr("Clear expired sessions")
                    Layout.maximumWidth: Math.max(100, confirmClear.availableWidth - keepSessions.implicitWidth - 16)
                    enabled: dialog.batch.expired > 0
                    onClicked: { confirmClear.close(); dialog.batch.clearExpired() }
                }
            }
        }
    }

    contentItem: ColumnLayout {
        spacing: 12
        RowLayout {
            Layout.fillWidth: true
            Label {
                Layout.fillWidth: true
                text: dialog.titleText
                color: dialog.colors.text
                font.pixelSize: 21
                font.weight: Font.DemiBold
                wrapMode: Text.Wrap
            }
            Label {
                text: dialog.reviewing ? String(dialog.scope) :
                      dialog.batch.finished ? qsTranslate("mb2::desktop::AccountChecks", "Updated accounts") + "  " +
                      dialog.batch.updated + " / " + dialog.batch.total :
                      dialog.batch.done + " / " + dialog.batch.total
                font.weight: Font.DemiBold
                color: dialog.colors.muted
            }
        }
        Label {
            visible: dialog.reviewing
            Layout.fillWidth: true
            text: qsTr("Refreshes storage details, files and links using your MEGA session or imported password.")
            wrapMode: Text.Wrap
            color: dialog.colors.muted
        }
        AppSwitch {
            id: onlyNew
            objectName: "checkNewOnly"
            visible: dialog.reviewing
            Layout.fillWidth: true
            colors: dialog.colors
            enabled: dialog.batch.pending > 0
            text: qsTr("Only new or unverified accounts") + "  (" + dialog.batch.pending + ")"
            wrapLabel: true
        }
        AppSwitch {
            id: exitWhenDone
            objectName: "exitAfterChecks"
            visible: dialog.reviewing
            Layout.fillWidth: true
            colors: dialog.colors
            enabled: dialog.visible && dialog.reviewing && dialog.canQuit()
            text: qsTr("Exit if every account was updated and no transfers are pending")
            wrapLabel: true
        }
        Rectangle {
            visible: dialog.batch.busy
            Layout.fillWidth: true
            implicitHeight: 5
            color: dialog.colors.line
            radius: 3
            Rectangle {
                height: parent.height
                width: parent.width * dialog.batch.done / Math.max(1, dialog.batch.total)
                color: dialog.colors.download
                radius: 3
            }
        }
        RowLayout {
            visible: dialog.batch.finished && (summary.text.length || groupPicker.count)
            Layout.fillWidth: true
            Label {
                id: summary
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                color: dialog.colors.muted
                wrapMode: Text.Wrap
                text: [dialog.batch.done < dialog.batch.total ? qsTranslate("mb2::desktop::AccountLinks", "Stopped") : "",
                    dialog.batch.freeSpace ? qsTranslate("AccountList", "Total free space") + "  " + dialog.batch.freeSpace : ""
                ].filter(Boolean).join("   /   ")
            }
            AppComboBox {
                id: groupPicker
                objectName: "accountResultGroups"
                visible: count > 0
                colors: dialog.colors
                zoom: 1
                Layout.preferredWidth: Math.min(290, dialog.availableWidth * 0.52)
                model: dialog.batch.resultGroups
                currentIndex: dialog.batch.selectedGroup
                onActivated: index => {
                    dialog.batch.selectedGroup = index
                    results.positionViewAtBeginning()
                }
                Accessible.name: qsTranslate("AccountList", "Connection")
                ToolTip.visible: hovered || visualFocus
                ToolTip.text: currentText
            }
        }
        ListView {
            id: results
            objectName: "checkedAccounts"
            visible: !dialog.reviewing
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.preferredHeight: Math.min(6, dialog.batch.total) * 52
            clip: true
            model: dialog.batch
            reuseItems: true
            boundsBehavior: Flickable.StopAtBounds
            snapMode: ListView.SnapToItem
            ScrollBar.vertical: ScrollBar { policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
            readonly property int cursor: dialog.batch.busy ? dialog.batch.done : -1
            onCursorChanged: if (cursor >= 0 && cursor < count) positionViewAtIndex(cursor, ListView.Contain)
            delegate: Rectangle {
                id: row
                required property int index
                required property string accountEmail
                required property string checkStatus
                required property string spaceText
                required property string statistics
                required property bool checking
                required property bool needsAttention
                width: results.width - 12
                height: Math.max(46, results.height / Math.max(1, Math.round(results.height / 52)))
                color: checking ? dialog.colors.rowSelection : hover.hovered ? dialog.colors.input : "transparent"
                radius: 6
                HoverHandler { id: hover }
                ToolTip.visible: hover.hovered && (row.statistics.length > 0 || stateLabel.truncated)
                ToolTip.text: row.statistics || row.checkStatus
                ToolTip.delay: 450
                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 8
                    anchors.rightMargin: 6
                    spacing: 8
                    Label {
                        Layout.fillWidth: true
                        text: row.accountEmail
                        textFormat: Text.PlainText
                        elide: Text.ElideMiddle
                        color: dialog.colors.text
                        font.weight: Font.DemiBold
                    }
                    Label {
                        id: stateLabel
                        Layout.preferredWidth: dialog.batch.total > 1 || row.spaceText ? Math.min(196, row.width * 0.36) : Math.min(304, row.width * 0.5)
                        color: row.needsAttention ? dialog.colors.attention : row.spaceText ? dialog.colors.download : dialog.colors.muted
                        text: row.checkStatus
                        elide: Text.ElideRight
                    }
                    Label {
                        visible: dialog.batch.total > 1 || row.spaceText.length > 0
                        Layout.preferredWidth: Math.min(110, row.width * 0.22)
                        horizontalAlignment: Text.AlignRight
                        color: dialog.colors.text
                        text: row.spaceText
                        elide: Text.ElideRight
                    }
                    AppButton {
                        objectName: "showCheckedAccount" + row.index
                        visible: dialog.batch.finished
                        colors: dialog.colors
                        symbol: "open"
                        implicitWidth: 34
                        implicitHeight: 34
                        Accessible.name: qsTranslate("QueueView", "Show account")
                        ToolTip.visible: hovered || visualFocus
                        ToolTip.text: Accessible.name
                        onClicked: {
                            const account = dialog.batch.accountAt(row.index)
                            const updated = !row.needsAttention && row.spaceText.length > 0
                            dialog.close()
                            if (account) dialog.selected(account, updated)
                        }
                    }
                }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            AppButton {
                objectName: "copyAccountReport"
                visible: dialog.batch.finished
                Layout.maximumWidth: dialog.batch.expired > 0 ? Math.max(120, dialog.availableWidth * 0.30) : implicitWidth
                colors: dialog.colors
                symbol: "copy"
                text: qsTr("Copy report")
                helpText: groupPicker.count ? text + " / " + groupPicker.currentText : ""
                onClicked: dialog.batch.copyReport()
            }
            AppButton {
                objectName: "clearExpiredSessions"
                colors: dialog.colors
                visible: dialog.batch.expired > 0
                text: qsTr("Clear expired sessions") + "  (" + dialog.batch.expired + ")"
                Layout.maximumWidth: Math.max(150, dialog.availableWidth * 0.46)
                ToolTip.visible: hovered || visualFocus
                ToolTip.text: text
                onClicked: confirmClear.open()
            }
            Item { Layout.fillWidth: true }
            AppButton {
                objectName: "closeAccountChecks"
                colors: dialog.colors
                enabled: !dialog.batch.stopping && !dialog.batch.cleaning
                text: dialog.batch.cleaning ? qsTr("Clearing sessions…")
                    : dialog.batch.stopping ? qsTranslate("mb2::desktop::TransferController", "Stopping…")
                    : dialog.batch.busy ? qsTr("Stop") : dialog.batch.finished ?
                      qsTranslate("AboutDialog", "Close") : qsTranslate("AccountList", "Cancel")
                onClicked: dialog.batch.busy ? dialog.batch.cancel() : dialog.close()
            }
            AppButton {
                objectName: "startAccountChecks"
                visible: dialog.reviewing
                enabled: dialog.scope > 0
                primary: true
                colors: dialog.colors
                text: qsTranslate("FileToolsPage", "Start")
                onClicked: dialog.batch.start(onlyNew.checked)
            }
        }
    }
}
