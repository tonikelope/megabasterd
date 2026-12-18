import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Label {
    id: tag
    required property AppTheme colors
    objectName: "sizeTag"
    visible: text.length > 0
    textFormat: Text.PlainText
    font.pixelSize: 13
    font.bold: true
    color: colors.dark ? "#a5d6ff" : "#124f88"
    elide: Text.ElideRight
    Layout.minimumWidth: 0
    ToolTip.visible: truncated && hover.hovered
    ToolTip.text: text
    HoverHandler { id: hover }
    leftPadding: 9
    rightPadding: 9
    topPadding: 2
    bottomPadding: 2
    background: Rectangle {
        color: tag.colors.dark ? "#183852" : "#e0f0ff"
        radius: height / 2
    }
}
