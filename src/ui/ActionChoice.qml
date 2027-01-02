import QtQuick
import QtQuick.Controls

AppMenuItem {
    required property AppTheme colors
    required property string symbol
    id: option
    readonly property int iconSpace: 27
    // Menu uses a ListView, which reserves space even for invisible delegates.
    height: visible ? implicitHeight : 0
    implicitHeight: Math.max(36, caption.implicitHeight + 12)
    implicitWidth: Math.ceil(measure.advanceWidth) + leftPadding + rightPadding + iconSpace + 12
    TextMetrics { id: measure; font: caption.font; text: option.text }
    background: Rectangle {
        radius: 6
        color: option.highlighted || option.hovered ? option.colors.selectedSurface : "transparent"
    }
    contentItem: Label {
        id: caption
        leftPadding: option.mirrored ? 0 : option.iconSpace
        rightPadding: option.mirrored ? option.iconSpace : 0
        AppIcon {
            symbol: option.symbol
            ink: option.enabled ? option.colors.muted : option.colors.disabledText
            width: 17
            height: 17
            x: option.mirrored ? parent.width - width : 0
            anchors.verticalCenter: parent.verticalCenter
        }
        text: option.text
        color: option.enabled ? option.colors.text : option.colors.disabledText
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        font.pixelSize: 14
        verticalAlignment: Text.AlignVCenter
    }
}
