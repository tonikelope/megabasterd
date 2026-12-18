import QtQuick
import QtQuick.Controls

Menu {
    id: popupMenu
    modal: true
    dim: false
    onAboutToShow: if (parent) parent.ToolTip.toolTip.close()
    required property real widthLimit
    // A Menu style can give its ListView a fixed implicit width. Measure the
    // translated choices themselves, including ones hidden before the popup opens.
    width: {
        let widest = 0
        for (let i = 0; i < count; ++i) {
            const choice = itemAt(i)
            if (choice) widest = Math.max(widest, choice.implicitWidth)
        }
        return Math.min(widthLimit, Math.max(220, Math.ceil(widest) + leftPadding + rightPadding + 8))
    }
}
