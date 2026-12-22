pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Flow {
    id: badges
    required property var labels
    Layout.fillWidth: true
    Layout.preferredHeight: implicitHeight
    spacing: 5
    Repeater {
        model: badges.labels
        delegate: Rectangle {
            id: badge
            required property string modelData
            radius: 6
            implicitWidth: caption.implicitWidth + 16
            implicitHeight: caption.implicitHeight + 9
            color: modelData === "Dolby Vision" ? "#704caa" : modelData === "HLG" ? "#18704a"
                 : modelData.startsWith("HDR") ? "#8f5100" : "#1d619e"
            Label {
                id: caption
                anchors.centerIn: parent
                textFormat: Text.PlainText
                text: badge.modelData
                color: "white"
                font.pixelSize: 13
                font.weight: Font.DemiBold
            }
        }
    }
}
