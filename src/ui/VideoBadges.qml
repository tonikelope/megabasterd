pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Row {
    id: badges
    required property var labels
    property bool compact: false
    Layout.fillWidth: !compact
    Layout.minimumWidth: compact ? Math.ceil(implicitWidth) : 0
    ToolTip.visible: compact && labels.length > 2 && hover.hovered
    ToolTip.text: compact ? labels.join(" / ") : ""
    HoverHandler { id: hover; enabled: badges.compact && badges.labels.length > 2 }
    Layout.preferredHeight: implicitHeight
    spacing: 5
    Repeater {
        model: badges.compact && badges.labels.length > 2 ? badges.labels.slice(0, 2).concat(["+" + (badges.labels.length - 2)]) : badges.labels
        delegate: Rectangle {
            id: badge
            required property string modelData
            radius: 6
            implicitWidth: Math.ceil(caption.implicitWidth) + 16
            implicitHeight: caption.implicitHeight + (badges.compact ? 4 : 9)
            color: modelData === "Dolby Vision" ? "#704caa" : modelData === "HLG" ? "#18704a"
                 : modelData.startsWith("HDR") ? "#8f5100" : "#1d619e"
            Label {
                id: caption
                anchors.centerIn: parent
                textFormat: Text.PlainText
                text: badge.modelData
                color: "white"
                font.pixelSize: badges.compact ? 12 : 13
                font.weight: Font.DemiBold
            }
        }
    }
}
