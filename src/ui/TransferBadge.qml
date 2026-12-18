import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: badge
    required property AppTheme colors
    property int origin: 0
    property bool up: false
    property bool done: false
    property bool folder: origin === 3 || origin === 4
    property bool history: false
    property string operation: ""
    property bool fileError: false
    readonly property color tone: fileError ? colors.accent : up ? colors.upload : colors.download
    readonly property bool withType: done && (folder || history)
    readonly property string description: operation === "split" ? qsTranslate("FileToolsPage", "Split files") :
        operation === "merge" || operation === "autoMerge" ? qsTranslate("FileToolsPage", "Merge parts") : folder ? qsTranslate("PublicFolderPage", "Folder")
        + (up ? " / " + qsTranslate("QueueView", "Uploads") : origin === 4 ? " / " + qsTranslate("Main", "Selected files") : "") :
        up ? qsTranslate("QueueView", "Uploads") : qsTranslate("QueueView", "Downloads")
    Layout.preferredHeight: 36
    Layout.preferredWidth: 36
    Accessible.role: Accessible.Graphic
    Accessible.name: description
    ToolTip.visible: hover.hovered
    ToolTip.text: description
    HoverHandler { id: hover }

    Rectangle {
        anchors.centerIn: parent
        visible: !badge.done || badge.withType
        width: 36
        height: 36
        radius: 11
        color: Qt.alpha(badge.tone, 0.1)
        AppIcon {
            anchors.centerIn: parent
            anchors.horizontalCenterOffset: badge.withType ? -3 : 0
            anchors.verticalCenterOffset: badge.withType ? -3 : 0
            symbol: badge.operation === "split" ? "scissors" : badge.operation === "merge" ||
                    badge.operation === "autoMerge" ? "merge" : badge.folder ? "folder" : badge.up ? "upload" : "download"
            ink: badge.tone
            Rectangle {
                visible: badge.origin === 4
                x: 6
                y: 11
                width: 8
                height: 2
                color: badge.colors.download
            }
        }
    }
    Rectangle {
        id: tick
        objectName: "completedCheck"
        visible: badge.done
        width: badge.withType ? 23 : 34
        height: width
        radius: width / 2
        x: badge.withType ? badge.width - width + 5 : (badge.width - width) / 2
        y: badge.withType ? badge.height - height + 3 : (badge.height - height) / 2
        color: badge.colors.success
        border.color: badge.colors.surface
        border.width: badge.withType ? 2 : 0
        AppIcon {
            width: 20
            height: 20
            anchors.centerIn: parent
            symbol: "check"
            ink: badge.colors.dark ? "#0e281c" : "#ffffff"
            scale: badge.withType ? 0.85 : 1.28
        }
    }
}
