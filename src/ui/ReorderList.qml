pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ListView {
    id: list
    required property QtObject sourceModel
    model: sourceModel
    clip: true
    reuseItems: true
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: ScrollBar { policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
    property int rowHeight: 84
    property int dropIndex: -1
    property int dragIndex: -1
    property real pointerY: 0
    property real pressY: 0
    property real grabOffset: 0
    property real firstY: 0
    property bool dragging: false
    readonly property bool sectioned: section.property.length > 0
    readonly property real dragTop: Math.max(sectioned ? originY : firstY,
                                            Math.min(sectioned ? originY + contentHeight - rowHeight : firstY + (count - 1) * rowHeight,
                                                    contentY + pointerY - grabOffset))
    onModelChanged: endDrag()
    onVisibleChanged: if (!visible) endDrag()
    onCountChanged: if (dragIndex >= 0) endDrag()
    // Moves and resets may replace the dragged row without changing count.
    Connections {
        target: list.sourceModel
        function onModelAboutToBeReset() { list.endDrag() }
        function onRowsAboutToBeRemoved() { list.endDrag() }
        function onRowsAboutToBeInserted() { list.endDrag() }
        function onRowsAboutToBeMoved() { list.endDrag() }
        function onLayoutAboutToBeChanged() { list.endDrag() }
    }
    function endDrag() {
        dragging = false
        dragIndex = dropIndex = -1
    }
    function locate(y) {
        if (dragIndex < 0) return
        pointerY = y
        if (!dragging && Math.abs(y - pressY) < Qt.styleHints.startDragDistance) return
        dragging = true
        if (sectioned) {
            // Section headers add height but have no model index.
            const target = indexAt(width / 2, dragTop + rowHeight / 2)
            if (target >= 0) dropIndex = target
        } else {
            dropIndex = Math.max(0, Math.min(count - 1, Math.round((dragTop - firstY) / rowHeight)))
        }
    }
    Timer {
        interval: 35
        running: list.dragging && list.contentHeight > list.height && (list.pointerY < 28 || list.pointerY > list.height - 28)
        repeat: true
        onTriggered: {
            list.contentY = Math.max(list.originY, Math.min(list.originY + list.contentHeight - list.height,
                       list.contentY + (list.pointerY < 28 ? -12 : 12)))
            list.locate(list.pointerY)
        }
    }
}
