import QtQuick
import QtQuick.Controls

CheckBox {
    id: control

    required property AppTheme colors
    property string helpText: ""
    Accessible.description: helpText
    ToolTip.delay: 450
    ToolTip.timeout: 9000
    ToolTip.visible: visible && enabled && (hovered || visualFocus) && !pressed && ToolTip.text.length > 0
    ToolTip.text: helpText || ((contentItem && contentItem.truncated) || !text.length
        ? Accessible.name : "")
    hoverEnabled: true
    leftPadding: 0
    rightPadding: 0
    spacing: 9
    // Keep the last glyph visible when a layout rounds a fractional font
    // advance to device pixels. Empty checkboxes keep their indicator width.
    implicitWidth: Math.ceil(Math.max(implicitIndicatorWidth, text.length ? implicitContentWidth : 0)) +
                   leftPadding + rightPadding + (text.length ? 2 : 0)

    indicator: Rectangle {
        implicitWidth: 22
        implicitHeight: 22
        x: control.mirrored ? control.width - width : 0
        y: control.topPadding + (control.availableHeight - height) / 2
        radius: 5
        color: {
            if (!control.enabled)
                return control.colors.disabled;
            if (control.checked)
                return control.down ? control.colors.accentPressed : control.colors.accent;
            return control.down ? control.colors.pressed : control.colors.input;
        }
        border.width: control.visualFocus ? 2 : 1
        border.color: control.visualFocus || (control.checked && control.enabled)
                      ? control.colors.accent : control.colors.controlLine

        Rectangle {
            visible: control.checkState === Qt.PartiallyChecked
            anchors.centerIn: parent
            width: 12
            height: 3
            color: control.colors.accent
            radius: 1
        }
        AppIcon {
            anchors.centerIn: parent
            symbol: "check"
            ink: control.enabled ? control.colors.accentText : control.colors.disabledText
            visible: control.checked
            Accessible.ignored: true
        }
    }

    contentItem: Text {
        leftPadding: control.mirrored ? 0 : control.indicator.width + control.spacing
        rightPadding: control.mirrored ? control.indicator.width + control.spacing : 0
        verticalAlignment: Text.AlignVCenter
        text: control.text
        textFormat: Text.PlainText
        elide: Text.ElideRight
        font: control.font
        color: control.enabled ? control.colors.text : control.colors.disabledText
        Accessible.ignored: true
    }
}
