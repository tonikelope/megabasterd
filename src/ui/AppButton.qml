import QtQuick
import QtQuick.Controls

Button {
    id: control

    required property AppTheme colors
    property string helpText: ""
    Accessible.description: helpText
    ToolTip.delay: 450
    ToolTip.timeout: 9000
    ToolTip.visible: visible && enabled && (hovered || visualFocus) && !pressed && ToolTip.text.length > 0
    ToolTip.text: helpText || ((contentItem && contentItem.truncated) || !text.length
        ? Accessible.name : "")
    property string symbol: ""
    readonly property bool hasLabel: text.length > 0 && symbol.length > 0
    // Use a text glyph for overflow buttons. Qt's software renderer leaves
    // SVG dots behind when an overflow button scrolls past a clip boundary.
    readonly property bool overflowIcon: symbol === "more" && !text.length
    property bool centerIcon: false
    property bool primary: false
    property bool updateNotice: false
    property bool navigation: false
    property bool fitLabel: navigation
    topPadding: fitLabel ? 2 : padding
    bottomPadding: fitLabel ? 2 : padding
    property bool selected: false

    hoverEnabled: true
    font.weight: navigation && !selected ? Font.Medium : Font.DemiBold
    leftPadding: overflowIcon ? 0 : navigation ? (symbol.length ? 39 : 16) : (hasLabel ? 39 : 14)
    rightPadding: overflowIcon ? 0 : navigation ? 7 : 14
    implicitHeight: navigation ? 40 : 42
    implicitWidth: Math.max(100, Math.ceil(implicitContentWidth + leftPadding + rightPadding) + (text.length ? 4 : 0))

    Accessible.name: text
    Accessible.selectable: navigation
    Accessible.selected: navigation && selected

    contentItem: Text {
        Accessible.ignored: true
        text: control.overflowIcon ? "⋯" : control.text
        textFormat: Text.PlainText
        font: control.overflowIcon ? Qt.font({family: control.font.family, pixelSize: 22, weight: Font.Bold})
                                   : control.font
        color: {
            if (!control.enabled)
                return control.colors.disabledText;
            if (control.updateNotice) return "#302100";
            if (control.primary)
                return control.colors.accentText;
            if (control.navigation)
                return control.selected ? control.colors.accent : control.colors.muted;
            return control.colors.text;
        }
        horizontalAlignment: control.navigation ? Text.AlignLeft : Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        // Long localized actions can use a second line within the same button.
        fontSizeMode: control.fitLabel ? Text.Fit : Text.FixedSize
        minimumPixelSize: 12
        maximumLineCount: control.fitLabel ? 2 : 1
        wrapMode: control.fitLabel ? Text.WordWrap : Text.NoWrap
        elide: Text.ElideRight
    }

    AppIcon {
        anchors.verticalCenter: parent.verticalCenter
        x: control.centerIcon && control.hasLabel
            ? Math.max(10, Math.round((control.width - control.contentItem.implicitWidth - width - 8) / 2))
            : control.navigation || control.hasLabel ? 12 : (control.width - width) / 2
        visible: control.symbol.length > 0 && !control.overflowIcon
        symbol: control.symbol
        ink: control.updateNotice ? "#302100" : !control.enabled ? control.colors.disabledText
                              : control.navigation ? (control.selected ? control.colors.accent : control.colors.muted)
                                                   : control.colors.text
    }

    background: Rectangle {
        radius: 9
        color: {
            if (!control.enabled)
                return control.colors.disabled;
            if (control.updateNotice) return control.down ? "#e4ad27" : control.hovered ? "#ffe58c" : "#ffd253";
            if (control.primary) {
                if (control.down)
                    return control.colors.accentPressed;
                return control.hovered ? control.colors.accentHover : control.colors.accent;
            }
            if (control.down)
                return control.colors.pressed;
            if (control.hovered)
                return control.colors.highlight;
            if (control.selected)
                return control.colors.selectedSurface;
            return control.navigation ? "transparent" : control.colors.surfaceRaised;
        }
        border.width: {
            if (control.primary)
                return 0;
            if (control.visualFocus)
                return 2;
            return control.navigation ? 0 : 1;
        }
        border.color: control.visualFocus ? control.colors.accent : control.colors.line

        Rectangle {
            visible: control.enabled && control.navigation && control.selected && !control.primary
            width: 3
            height: 16
            radius: width / 2
            anchors.left: parent.left
            anchors.leftMargin: 6
            anchors.verticalCenter: parent.verticalCenter
            color: control.colors.accent
        }

        Rectangle {
            visible: control.primary && control.visualFocus
            anchors.fill: parent
            anchors.margins: 3
            radius: 6
            color: "transparent"
            border.width: 2
            border.color: control.colors.accentText
        }
    }
}
