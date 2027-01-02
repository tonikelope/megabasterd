pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ListView {
    id: tree
    required property QtObject sourceModel
    model: sourceModel
    required property AppTheme colors
    property string prefix: ""
    property double splitBytes: 0
    anchors.fill: parent
    anchors.margins: 7
    clip: true
    reuseItems: true

    // A row number has meaning only in the tree that opened the menu.
    function invalidateMenu() {
        if (nodeActions && nodeActions.row >= 0) {
            nodeActions.row = -1
            nodeActions.close()
        }
    }
    onModelChanged: invalidateMenu()
    onCountChanged: invalidateMenu()
    Connections {
        target: tree.sourceModel
        function onModelAboutToBeReset() { tree.invalidateMenu() }
        function onRowsAboutToBeRemoved() { tree.invalidateMenu() }
        function onRowsAboutToBeInserted() { tree.invalidateMenu() }
        function onRowsAboutToBeMoved() { tree.invalidateMenu() }
        function onLayoutAboutToBeChanged() { tree.invalidateMenu() }
    }

    ActionMenu {
        id: nodeActions
        objectName: tree.prefix + "folderActions"
        property int row: -1
        padding: 5
        widthLimit: tree.width
        background: Rectangle { radius: 9; color: tree.colors.surface; border.color: tree.colors.line }
        ActionChoice {
            symbol: "check"
            objectName: tree.prefix + "keepBranch"
            colors: tree.colors
            text: qsTranslate("PublicFolderPage", "Keep only this")
            onTriggered: if (nodeActions.row >= 0) tree.model.keepOnly(nodeActions.row)
        }
        ActionChoice {
            symbol: "cancel"
            colors: tree.colors
            text: qsTranslate("PublicFolderPage", "Deselect")
            onTriggered: if (nodeActions.row >= 0) tree.model.setSelected(nodeActions.row, false)
        }
    }

    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: ScrollBar {
        objectName: tree.prefix + "TreeScroll"
        policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
    }
    delegate: Rectangle {
        id: branch
        required property int index
        required property var model
        required property string nodeName
        required property string nodeSize
        required property bool isFolder
        required property int level
        required property int selection
        required property bool expanded
        required property bool selectableNode
        required property bool expandable
        width: tree.width - 10
        height: 44
        radius: 7
        color: hover.hovered ? tree.colors.highlight :
               !level ? tree.colors.surfaceRaised : "transparent"
        HoverHandler { id: hover }
        TapHandler {
            enabled: branch.selectableNode
            acceptedButtons: Qt.RightButton
            onTapped: point => {
                nodeActions.row = branch.index
                const pos = branch.mapToItem(tree, point.position.x, point.position.y)
                nodeActions.popup(tree, pos.x, pos.y)
            }
        }
        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 5 + Math.min(branch.level * 22, branch.width * 0.3)
            anchors.rightMargin: 10
            spacing: 7
            Item {
                Layout.preferredWidth: 26
                Layout.preferredHeight: 32
                AppButton {
                    anchors.centerIn: parent
                    visible: branch.expandable
                    implicitWidth: 26
                    implicitHeight: 30
                    leftPadding: 0
                    rightPadding: 0
                    background: Item {}
                    symbol: "chevron"
                    objectName: tree.prefix + "expandBranch" + branch.index
                    rotation: branch.expanded ? 0 : -90
                    colors: tree.colors
                    Accessible.name: branch.expanded ? qsTranslate("PublicFolderPage", "Collapse") : qsTranslate("PublicFolderPage", "Expand")
                    onClicked: tree.model.toggleExpanded(branch.index)
                }
            }
            AppCheckBox {
                id: box
                objectName: tree.prefix + "nodeCheck" + branch.index
                colors: tree.colors
                enabled: branch.selectableNode
                tristate: true
                Accessible.name: branch.nodeName
                checkState: branch.selection
                nextCheckState: function() {
                    tree.model.setSelected(branch.index, branch.selection !== Qt.Checked)
                    return branch.selection
                }
            }
            AppIcon {
                objectName: tree.prefix + "FileIcon" + branch.index
                readonly property bool cutting: tree.splitBytes > 0 && !branch.isFolder &&
                    branch.selection === Qt.Checked && branch.model.nodeBytes > tree.splitBytes
                symbol: branch.isFolder ? "folder" : cutting ? "scissors" : "document"
                ink: branch.isFolder || cutting ? tree.colors.download : tree.colors.muted
            }
            VideoBadges {
                objectName: tree.prefix + "VideoLabels" + branch.index
                compact: true
                labels: tree.prefix === "draft" ? (branch.model.nodeVideoLabels || []) : []
                visible: labels.length > 0
            }
            Label {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: branch.nodeName
                textFormat: Text.PlainText
                font.weight: branch.isFolder ? Font.DemiBold : Font.Normal
                color: tree.colors.text
                elide: Text.ElideMiddle
                ToolTip.visible: truncated && hover.hovered
                ToolTip.text: text
                TapHandler {
                    acceptedModifiers: Qt.ControlModifier
                    onTapped: tree.model.setSelected(branch.index, branch.selection !== Qt.Checked)
                }
                TapHandler {
                    acceptedModifiers: Qt.NoModifier
                    onTapped: {
                        if (branch.expandable) tree.model.toggleExpanded(branch.index)
                        else if (branch.selectableNode) tree.model.setSelected(branch.index, branch.selection !== Qt.Checked)
                    }
                }
            }
            Label {
                color: tree.colors.muted
                font.pixelSize: 14
                text: branch.nodeSize
            }
        }
    }
}
