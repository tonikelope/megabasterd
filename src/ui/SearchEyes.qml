import QtQuick

Row {
    id: eyes
    required property AppTheme colors
    spacing: 2
    property real glance: 0
    SequentialAnimation on glance {
        running: eyes.visible
        loops: Animation.Infinite
        NumberAnimation { to: -4; duration: 360; easing.type: Easing.InOutSine }
        PauseAnimation { duration: 180 }
        NumberAnimation { to: 4; duration: 560; easing.type: Easing.InOutSine }
        PauseAnimation { duration: 180 }
        NumberAnimation { to: 0; duration: 320; easing.type: Easing.InOutSine }
    }
    Repeater {
        model: 2
        Rectangle {
            width: 20
            height: 24
            radius: 10
            color: "white"
            border.color: eyes.colors.controlLine
            Rectangle {
                anchors.centerIn: parent
                anchors.horizontalCenterOffset: eyes.glance
                width: 10
                height: 12
                radius: 5
                color: "#18243b"
                Rectangle { x: 2; y: 2; width: 3; height: 3; radius: 2; color: "white" }
            }
        }
    }
}
