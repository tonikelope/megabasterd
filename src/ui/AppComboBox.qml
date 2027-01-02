import QtQuick
import QtQuick.Controls

ComboBox {
    id: control
    property string helpText: ""
    Accessible.description: helpText
    ToolTip.delay: 450
    ToolTip.timeout: 9000
    ToolTip.visible: visible && enabled && helpText.length > 0 && (hovered || visualFocus)
    ToolTip.text: helpText

    required property AppTheme colors
    required property real zoom
    function textFamily(value) {
        return /[\u0b80-\u0bff]/.test(value) ? "CoronaPoker Sans Tamil" : font.family
    }
    readonly property int choiceHeight: Math.round(40 * zoom)
    padding: 12
    rightPadding: indicator.width + 19
    spacing: 8
    hoverEnabled: true

    contentItem: Text {
        text: control.displayText
        textFormat: Text.PlainText
        font.family: control.textFamily(control.displayText)
        font.pixelSize: control.font.pixelSize
        fontSizeMode: Text.HorizontalFit
        minimumPixelSize: 12
        color: control.colors.text
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
        Accessible.ignored: true
    }

    indicator: AppIcon {
        symbol: "chevron"
        x: control.mirrored ? control.padding : control.width - width - control.padding
        y: (control.height - height) / 2
        ink: control.colors.text
    }

    background: Rectangle {
        implicitWidth: 140
        implicitHeight: 42
        radius: 9
        color: control.down ? control.colors.pressed
                            : (control.hovered ? control.colors.highlight : control.colors.surfaceRaised)
        border.width: control.visualFocus ? 2 : 1
        border.color: control.visualFocus ? control.colors.accent : control.colors.controlLine
    }

    // Keep the saved choice distinct from temporary keyboard navigation.
    property bool keyboardNavigation: false
    Keys.onPressed: event => {
        keyboardNavigation = true
        event.accepted = false
    }
    onDownChanged: if (!down) keyboardNavigation = false
    delegate: ItemDelegate {
        id: choice
        required property int index
        required property string modelData
        width: control.popup.availableWidth - (control.count > 8 ? Math.round(12 * control.zoom) : 0)
        height: control.choiceHeight
        highlighted: control.keyboardNavigation && control.highlightedIndex === index
        onHoveredChanged: control.keyboardNavigation = false
        hoverEnabled: true
        padding: Math.round(11 * control.zoom)
        Accessible.name: modelData
        contentItem: Text {
            text: choice.modelData
            textFormat: Text.PlainText
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
            font.family: control.textFamily(choice.modelData)
            font.pixelSize: Math.round(control.font.pixelSize * control.zoom)
            font.weight: choice.index === control.currentIndex ? Font.DemiBold : Font.Normal
            color: control.colors.text
        }
        background: Rectangle {
            color: choice.down ? control.colors.pressed :
                   choice.highlighted || choice.hovered ? control.colors.highlight :
                   choice.index === control.currentIndex ? control.colors.selectedSurface : control.colors.surface
            radius: 6 * control.zoom
            Rectangle {
                visible: choice.index === control.currentIndex
                width: 3 * control.zoom
                height: parent.height / 2
                anchors.verticalCenter: parent.verticalCenter
                color: control.colors.accent
            }
        }
    }
    popup.background: Rectangle {
        radius: 9
        color: control.colors.surface
        border.color: control.colors.controlLine
    }
    popup.width: control.width * control.zoom
    // The unqualified implicitHeight here belongs to the closed control.
    // Use whole delegate rows so a short menu never collapses to a single choice.
    popup.height: Math.min(control.count,
                           Math.max(1, Math.min(8, Math.floor(((control.Window.height || 720) * 0.55
                               - 2 * control.popup.padding) / control.choiceHeight)))) * control.choiceHeight
                  + 2 * control.popup.padding
    popup.contentItem: ListView {
        clip: true
        model: control.delegateModel
        currentIndex: control.highlightedIndex
        highlightMoveDuration: 0
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar {
            policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
        }
    }
    popup.font.pixelSize: Math.round(control.font.pixelSize * control.zoom)
    popup.padding: 3 * control.zoom
}
