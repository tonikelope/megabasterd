import QtQuick
import QtQuick.Controls

// Keep the scrollbar visible while wrapped text overflows, even after scrolling stops.
ScrollView {
    id: viewport
    clip: true
    contentWidth: availableWidth
    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
    ScrollBar.vertical.policy: ScrollBar.vertical.size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
    ScrollBar.vertical.objectName: viewport.objectName ? viewport.objectName + "Bar" : ""
}
