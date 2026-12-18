import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

RowLayout {
    id: address
    required property AppTheme colors
    required property string email
    property string path: ""
    readonly property string title: qsTranslate("DoctorNodeDialog", "Destination account")
    visible: email.length > 0 || path.length > 0
    Layout.fillWidth: true
    Layout.minimumWidth: 0
    spacing: 6
    AppIcon {
        Layout.preferredWidth: 18
        symbol: "accounts"
        ink: address.colors.upload
        scale: 0.85
    }
    Label {
        objectName: "uploadAccountLabel"
        Layout.minimumWidth: 0
        Layout.fillWidth: !location.visible
        Layout.preferredWidth: implicitWidth
        text: address.email
        font.pixelSize: 15
        font.weight: Font.DemiBold
        color: address.colors.upload
        textFormat: Text.PlainText
        elide: Text.ElideMiddle
        Accessible.name: address.title + " / " + text
    }
    Label {
        id: location
        visible: text.length > 0
        Layout.minimumWidth: 0
        Layout.fillWidth: true
        text: address.path
        font.pixelSize: 13
        color: address.colors.muted
        textFormat: Text.PlainText
        elide: Text.ElideMiddle
    }
    HoverHandler { id: hover }
    ToolTip.delay: 450
    ToolTip.visible: hover.hovered
    ToolTip.text: title + "\n" + email + (path.length ? "\n" + path : "")
}
