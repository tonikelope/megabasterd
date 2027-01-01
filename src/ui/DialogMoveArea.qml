import QtQuick
import QtQuick.Controls

MouseArea {
    required property Dialog dialog
    signal moved(real left, real top)

    anchors.fill: parent
    preventStealing: true
    cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
    property point offset

    // Use scene coordinates because the title moves under the pointer.
    onPressed: mouse => {
        const p = mapToItem(null, mouse.x, mouse.y)
        offset = Qt.point(p.x - dialog.x, p.y - dialog.y)
    }
    onPositionChanged: mouse => {
        if (!pressed) return
        const p = mapToItem(null, mouse.x, mouse.y)
        moved((p.x - offset.x) / dialog.scale, (p.y - offset.y) / dialog.scale)
    }
}
