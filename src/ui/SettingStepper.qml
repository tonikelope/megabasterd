import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

RowLayout {
    required property AppTheme colors
    required property var preferences
    id: stepper
    objectName: setting + "Control"
    required property string title
    required property string setting
    property string helpText: title + " (1–" + maximum + ")"
    HoverHandler { id: helpHover }
    ToolTip.visible: visible && helpHover.hovered
    ToolTip.delay: 450
    ToolTip.timeout: 9000
    ToolTip.text: helpText
    property int maximum: 20
    readonly property int value: stepper.preferences[setting]
    Layout.fillWidth: true
    Layout.maximumWidth: 310
    Layout.alignment: Qt.AlignLeft
    spacing: 8
    Label {
        text: stepper.title
        Layout.fillWidth: true
        Layout.minimumWidth: 75
        wrapMode: Text.Wrap
        color: stepper.colors.text
        font.pixelSize: 14
    }
    AppButton {
        colors: stepper.colors
        Accessible.description: stepper.helpText
        objectName: stepper.setting + "Less"
        implicitWidth: 34
        implicitHeight: 34
        leftPadding: 0
        rightPadding: 0
        enabled: stepper.value > 1
        text: "−"
        Accessible.name: stepper.title + " −"
        onClicked: stepper.preferences[stepper.setting] = stepper.value - 1
    }
    Label {
        Layout.preferredWidth: 60
        horizontalAlignment: Text.AlignHCenter
        color: stepper.colors.text
        font.weight: Font.DemiBold
        text: stepper.value
    }
    AppButton {
        colors: stepper.colors
        Accessible.description: stepper.helpText
        objectName: stepper.setting + "More"
        implicitWidth: 34
        implicitHeight: 34
        leftPadding: 0
        rightPadding: 0
        enabled: stepper.value < stepper.maximum
        text: "+"
        Accessible.name: stepper.title + " +"
        onClicked: stepper.preferences[stepper.setting] = stepper.value + 1
    }
}
