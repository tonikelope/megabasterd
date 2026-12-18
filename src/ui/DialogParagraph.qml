import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Label {
    required property string message
    Layout.fillWidth: true
    Layout.minimumWidth: 0
    wrapMode: Text.Wrap
    textFormat: Text.PlainText
    horizontalAlignment: Text.AlignJustify
    // Keep the last two words of each paragraph together.
    text: message.replace(/(\S+)[ \t]+(\S+)(?=\n|$)/g, "$1\u00a0$2")
}
