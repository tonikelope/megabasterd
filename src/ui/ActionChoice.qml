import QtQuick
import QtQuick.Controls

MenuItem {
    required property AppTheme colors
    id: option
    // Menu uses a ListView, which reserves space even for invisible delegates.
    height: visible ? implicitHeight : 0
    implicitHeight: Math.max(36, caption.implicitHeight + 12)
    implicitWidth: Math.ceil(measure.advanceWidth) + leftPadding + rightPadding + 12
    TextMetrics { id: measure; font: caption.font; text: option.text }
    hoverEnabled: true
    background: Rectangle {
        radius: 6
        color: option.highlighted || option.hovered ? option.colors.selectedSurface : "transparent"
    }
    contentItem: Label {
        id: caption
        text: option.text
        color: option.enabled ? option.colors.text : option.colors.disabledText
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        font.pixelSize: 14
        verticalAlignment: Text.AlignVCenter
    }
}
