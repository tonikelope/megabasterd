pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: row
    required property int index
    required property string fileName
    required property AppTheme colors
    required property var sourceList
    required property var moveRow
    property string dragName: "dragTransfer"
    width: row.sourceList.width
    height: row.sourceList.rowHeight
    readonly property bool lifted: row.sourceList.dragging && row.sourceList.dragIndex === index
    readonly property real offset: {
        if (!row.sourceList.dragging) return 0
        if (lifted) return row.sourceList.dragTop - y
        if (index > row.sourceList.dragIndex && index <= row.sourceList.dropIndex) return -height
        if (index < row.sourceList.dragIndex && index >= row.sourceList.dropIndex) return height
        return 0
    }
    // Keep the model stable while the pointer moves. Only commit the final order on release.
    property real displacement: lifted ? 0 : offset
    Behavior on displacement {
        enabled: row.sourceList.dragging
        NumberAnimation { duration: 105; easing.type: Easing.OutCubic }
    }
    transform: Translate {
        y: !row.sourceList.dragging ? 0 : row.lifted ? row.offset : row.displacement
    }
    z: lifted ? 3 : 1
    color: lifted ? row.colors.surfaceRaised
        : hover.hovered || activeFocus ? row.colors.surfaceRaised : "transparent"
    border.width: lifted ? 1 : 0
    border.color: row.colors.controlLine
    radius: 8
    activeFocusOnTab: true
    MouseArea {
        id: grip
        objectName: row.dragName + row.index
        anchors.fill: parent
        anchors.rightMargin: 12
        preventStealing: true
        cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
        Accessible.name: qsTranslate("QueueView", "Drag to reorder") + " / " + row.fileName
        onPressed: mouse => {
            row.sourceList.cancelFlick()
            row.sourceList.pressY = row.sourceList.pointerY = mapToItem(row.sourceList, mouse.x, mouse.y).y
            row.sourceList.firstY = row.y - row.index * row.height
            row.sourceList.grabOffset = row.sourceList.contentY + row.sourceList.pressY - row.y
            row.sourceList.dragIndex = row.sourceList.dropIndex = row.index
            row.sourceList.currentIndex = row.index
        }
        onPositionChanged: mouse => {
            if (pressed) row.sourceList.locate(mapToItem(row.sourceList, mouse.x, mouse.y).y)
        }
        onReleased: mouse => {
            row.sourceList.locate(mapToItem(row.sourceList, mouse.x, mouse.y).y)
            const from = row.sourceList.dragIndex
            const to = row.sourceList.dropIndex
            row.sourceList.endDrag()
            if (from >= 0 && from !== to && row.moveRow(from, to)) row.sourceList.currentIndex = to
        }
        onCanceled: row.sourceList.endDrag()
    }
    HoverHandler { id: hover }
    Keys.onPressed: event => {
        if (event.modifiers === Qt.AltModifier && (event.key === Qt.Key_Up || event.key === Qt.Key_Down)) {
            const dest = index + (event.key === Qt.Key_Up ? -1 : 1)
            if (row.moveRow(index, dest)) {
                row.sourceList.currentIndex = dest
                if (row.sourceList.currentItem) row.sourceList.currentItem.forceActiveFocus()
                event.accepted = true
            }
        }
    }
}
