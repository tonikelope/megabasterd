import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Label {
    id: tag
    required property AppTheme colors
    required property bool succeeded
    objectName: "completionTag"
    visible: text.length > 0
    textFormat: Text.PlainText
    font.pixelSize: 13
    font.bold: true
    color: succeeded ? (colors.dark ? "#83f1b3" : "#076335") : (colors.dark ? "#ffacb4" : "#9f1429")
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
        color: tag.succeeded ? (tag.colors.dark ? "#163d2d" : "#dcf7e7") :
                               (tag.colors.dark ? "#51232d" : "#ffe1e5")
        radius: height / 2
    }
}
