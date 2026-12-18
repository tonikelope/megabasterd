import QtQuick
import QtQuick.Controls

Switch {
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
    property bool wrapLabel: false
    leftPadding: 0
    rightPadding: 0
    spacing: text.length ? 10 : 0
    // A fractional implicit width can round down in RowLayout and elide a
    // complete label at 125% DPI. Allow the last glyph its pixel overhang.
    implicitWidth: Math.ceil(Math.max(implicitIndicatorWidth, implicitContentWidth)) +
                   leftPadding + rightPadding + (text.length ? 2 : 0)
    implicitHeight: Math.max(implicitIndicatorHeight, implicitContentHeight) + topPadding + bottomPadding

    indicator: Rectangle {
        implicitWidth: 44
        implicitHeight: 26
        x: control.mirrored ? control.width - width : 0
        y: control.topPadding + (control.availableHeight - height) / 2
        radius: height / 2
        color: control.checked ? "#20c765" : (control.colors.dark ? "#526074" : "#949faf")
        opacity: control.enabled || control.checked ? 1 : 0.62
        Behavior on color {
            enabled: control.visible && control.enabled
            ColorAnimation { duration: 200; easing.type: Easing.OutCubic }
        }
        Rectangle {
            anchors.fill: parent
            anchors.margins: -3
            visible: control.visualFocus
            color: "transparent"
            radius: height / 2
            border.width: 2
            border.color: control.colors.accent
        }
        Rectangle {
            width: parent.height - 6
            height: width
            radius: width / 2
            y: 3
            x: 3 + control.visualPosition * (parent.width - width - 6)
            color: control.down ? "#edf2f6" : "white"
            Behavior on x {
                enabled: !control.pressed && control.enabled && control.visible
                NumberAnimation { duration: 195; easing.type: Easing.OutCubic }
            }
        }
    }

    contentItem: Text {
        leftPadding: control.mirrored ? 0 : control.indicator.width + control.spacing
        rightPadding: control.mirrored ? control.indicator.width + control.spacing : 0
        verticalAlignment: Text.AlignVCenter
        text: control.text
        textFormat: Text.PlainText
        wrapMode: control.wrapLabel ? Text.Wrap : Text.NoWrap
        elide: control.wrapLabel ? Text.ElideNone : Text.ElideRight
        font: control.font
        color: control.enabled ? control.colors.text : control.colors.disabledText
        Accessible.ignored: true
    }
}
