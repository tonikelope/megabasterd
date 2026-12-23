pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: panel

    required property AppTheme colors
    required property var transferModel
    required property var uploadNames
    property var selectedIds: []
    function toggleResult(id) {
        const ids = selectedIds.slice()
        const pos = ids.indexOf(id)
        if (pos < 0) ids.push(id)
        else ids.splice(pos, 1)
        selectedIds = ids
    }
    readonly property int count: transferList.count
    signal showResult(var target, Item anchor, real x, real y)
    required property string listTitle
    required property string emptyText
    signal openFolderRequested(int index)
    signal viewLinkRequested(int index)
    signal removeRequested(int index, string retryId, string name)
    signal retryRequested(string id, bool upload, string name)
    color: panel.colors.surface
    radius: 13
    border.color: panel.colors.line

    ListView {
        id: transferList
        objectName: "historyViewport"

        anchors.fill: parent
        anchors.margins: 1
        model: panel.transferModel
        reuseItems: true
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        Accessible.name: panel.listTitle
        ScrollBar.vertical: ScrollBar { policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }

        delegate: Rectangle {
            id: transfer

            required property int index
            required property bool completedTransfer
            required property bool canCopyOriginal
            required property string downloadDirectory
            required property string directionName
            required property bool fileOperationFailed
            readonly property string actionText: directionName === "split" ? qsTranslate("FileToolsPage", "Split files") :
                directionName === "merge" ? qsTranslate("FileToolsPage", "Merge parts") :
                directionName === "autoMerge" ? qsTranslate("Main", "Automatically merge downloaded parts") : ""
            required property int downloadOrigin
            required property var uploadDestination
            readonly property string account: uploadDestination.email || panel.uploadNames[uploadDestination.key] || ""
            required property string fileName
            required property string resultLabel
            required property string transferSize
            required property string transferDetail
            required property string resultId
            required property bool canDismiss
            required property bool canRetry

            width: ListView.view.width
            height: fileOperationFailed ? 100 : account.length ? 102 : 76
            color: "transparent"

            Rectangle {
                anchors.bottom: parent.bottom
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.margins: 18
                anchors.bottomMargin: 0
                height: 1
                color: panel.colors.line
            }

            MouseArea {
                anchors.fill: parent
                enabled: !!transfer.uploadDestination.id
                acceptedButtons: Qt.RightButton
                onClicked: mouse => panel.showResult(transfer.uploadDestination, transfer, mouse.x, mouse.y)
            }
            RowLayout {
                anchors.fill: parent
                anchors.margins: 14
                anchors.topMargin: 6
                anchors.bottomMargin: 6
                anchors.leftMargin: 18
                spacing: 12

                AppCheckBox {
                    objectName: "historySelect" + transfer.index
                    colors: panel.colors
                    visible: transfer.completedTransfer && transfer.resultId.length > 0 &&
                        (transfer.directionName === "down" ? transfer.canCopyOriginal :
                         transfer.directionName === "up" && !!transfer.uploadDestination.id && !transfer.uploadDestination.deletedFromMega)
                    checked: panel.selectedIds.indexOf(transfer.resultId) >= 0
                    Accessible.name: transfer.fileName
                    onClicked: panel.toggleResult(transfer.resultId)
                }
                TransferBadge {
                    objectName: "historyBadge" + transfer.index
                    colors: panel.colors
                    done: transfer.completedTransfer
                    origin: transfer.downloadOrigin
                    up: transfer.directionName === "up"
                    history: true
                    operation: transfer.directionName
                    fileError: transfer.fileOperationFailed
                }
                ColumnLayout {
                    Layout.minimumWidth: 0
                    Layout.fillWidth: true
                    spacing: 4

                    RowLayout {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        spacing: 6
                        VideoBadges {
                            compact: true
                            objectName: "historyVideoBadges" + transfer.index
                            labels: transfer.uploadDestination.videoLabels || []
                            visible: labels.length > 0
                        }
                        TransferTitle {
                            colors: panel.colors
                            fileName: transfer.fileName
                            origin: transfer.directionName === "up" ? 0 : transfer.downloadOrigin
                        }
                    }
                    UploadAddress { colors: panel.colors; email: transfer.account; path: transfer.uploadDestination.path || "" }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        CompletionTag {
                            colors: panel.colors
                            text: transfer.resultLabel
                            succeeded: transfer.completedTransfer
                        }
                        CompletionTag {
                            objectName: "historyDeletedFromMega" + transfer.index
                            colors: panel.colors
                            text: transfer.uploadDestination.deletedFromMega ? qsTranslate("Main", "Deleted from MEGA") : ""
                            succeeded: false
                        }
                        SizeTag { colors: panel.colors; text: transfer.transferSize }
                        Label {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: [transfer.actionText, transfer.transferDetail].filter(Boolean).join(" / ")
                            color: transfer.fileOperationFailed ? panel.colors.accent : panel.colors.muted
                            textFormat: Text.PlainText
                            wrapMode: transfer.fileOperationFailed ? Text.Wrap : Text.NoWrap
                            maximumLineCount: transfer.fileOperationFailed ? 2 : 1
                            ToolTip.visible: truncated && resultHover.hovered
                            ToolTip.text: text
                            HoverHandler { id: resultHover }
                            elide: Text.ElideRight
                        }
                    }

                }

                component HistoryAction: AppButton {
                    colors: panel.colors
                    implicitWidth: 34
                    implicitHeight: 34
                    leftPadding: 0
                    rightPadding: 0
                    ToolTip.visible: hovered || visualFocus
                    ToolTip.text: Accessible.name
                    ToolTip.delay: 450
                }
                HistoryAction {
                    objectName: "historyRetry" + transfer.index
                    visible: transfer.canRetry
                    symbol: "retry"
                    Accessible.name: qsTranslate("QueueView", "Retry") + " / " + transfer.fileName
                    onClicked: panel.retryRequested(transfer.resultId, transfer.directionName === "up", transfer.fileName)
                }
                HistoryAction {
                    objectName: "historyFolder" + transfer.index
                    visible: transfer.downloadDirectory.length > 0
                    symbol: "folder"
                    Accessible.name: qsTranslate("AccountPage", "Open %1").arg(transfer.downloadDirectory)
                    onClicked: panel.openFolderRequested(transfer.index)
                }
                HistoryAction {
                    objectName: "historyLink" + transfer.index
                    visible: transfer.canCopyOriginal
                    symbol: "link"
                    Accessible.name: qsTranslate("Main", "View original link")
                    onClicked: panel.viewLinkRequested(transfer.index)
                }
                AppButton {
                    objectName: "historyResultMenu" + transfer.index
                    colors: panel.colors
                    symbol: "more"
                    visible: !!transfer.uploadDestination.id
                    implicitWidth: 34
                    implicitHeight: 34
                    Accessible.name: qsTranslate("AccountPage", "More actions")
                    ToolTip.visible: hovered || visualFocus
                    ToolTip.text: Accessible.name
                    onClicked: panel.showResult(transfer.uploadDestination, this, 0, height)
                }
                AppButton {
                    objectName: "removeHistory" + transfer.index
                    colors: panel.colors
                    symbol: "clear"
                    implicitWidth: 34
                    implicitHeight: 34
                    leftPadding: 0
                    rightPadding: 0
                    Accessible.name: qsTr("Remove from history") + " / " + transfer.fileName
                    ToolTip.visible: hovered || visualFocus
                    ToolTip.text: Accessible.name
                    ToolTip.delay: 450
                    enabled: transfer.canDismiss
                    onClicked: panel.removeRequested(transfer.index,
                        transfer.directionName === "down" && transfer.canRetry ? transfer.resultId : "", transfer.fileName)
                }
            }
        }
    }

    ColumnLayout {
        anchors.centerIn: parent
        visible: transferList.count === 0
        spacing: 10

        Rectangle {
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredWidth: 52
            Layout.preferredHeight: 52
            color: panel.colors.surfaceRaised
            radius: 12

            Rectangle {
                x: 25
                y: 12
                width: 2
                height: 18
                color: panel.colors.accent
                radius: 1
            }

            Rectangle {
                x: 21
                y: 22
                width: 10
                height: 10
                rotation: 45
                color: "transparent"

                Rectangle { anchors.right: parent.right; width: 2; height: parent.height; color: panel.colors.accent }
                Rectangle { anchors.bottom: parent.bottom; height: 2; width: parent.width; color: panel.colors.accent }
            }

            Rectangle {
                x: 15
                y: 36
                width: 22
                height: 2
                color: panel.colors.accent
                radius: 1
            }
        }

        Label {
            Layout.alignment: Qt.AlignHCenter
            text: panel.emptyText
            font.pixelSize: 17
            font.weight: Font.DemiBold
            color: panel.colors.text
        }
    }
}
