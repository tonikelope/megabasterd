import QtQuick
import QtQuick.Controls

MenuItem {
    hoverEnabled: true
    // Clear the menu's keyboard cursor too, without disturbing another row
    // if it received the pointer first.
    onHoveredChanged: {
        if (!hovered && menu && menu.currentIndex >= 0 && menu.itemAt(menu.currentIndex) === this)
            menu.currentIndex = -1
    }
}
