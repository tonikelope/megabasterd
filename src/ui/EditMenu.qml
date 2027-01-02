pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

Menu {
    id: menu
    required property var field
    required property AppTheme colors
    property bool secret: false
    function copySelection() {
        if (secret || !field.selectedText.length) return
        const window = field.Window.window
        if (window && window.preferences) window.preferences.copySelection(field.selectedText)
        else field.copy()
    }
    width: Math.max(220, widest.advanceWidth + 115)
    TextMetrics {
        id: widest
        font.pixelSize: 14
        text: qsTr("Select all")
    }
    padding: 5
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    background: Rectangle { radius: 9; color: menu.colors.surface; border.color: menu.colors.line }
    component Option: AppMenuItem {
        id: option
        required property string symbol
        property string keyText
        width: menu.availableWidth
        implicitHeight: 33
        background: Rectangle {
            radius: 6
            color: option.enabled && (option.highlighted || option.hovered)
                   ? menu.colors.selectedSurface : "transparent"
        }
        contentItem: Text {
            text: option.text
            color: option.enabled ? menu.colors.text : menu.colors.disabledText
            font.pixelSize: 14
            verticalAlignment: Text.AlignVCenter
            leftPadding: 35
            Loader {
                active: menu.visible
                width: 17
                height: 17
                x: 8
                anchors.verticalCenter: parent.verticalCenter
                sourceComponent: AppIcon {
                    symbol: option.symbol
                    ink: option.enabled ? menu.colors.muted : menu.colors.disabledText
                }
            }
            rightPadding: 61
            elide: Text.ElideRight
            Text {
                anchors.right: parent.right
                anchors.rightMargin: 8
                anchors.verticalCenter: parent.verticalCenter
                text: option.keyText
                color: menu.colors.muted
                font.pixelSize: 12
            }
        }
        opacity: enabled ? 1 : 0.62
    }
    Option { symbol: "undo"; objectName: "undoAction"; text: qsTr("Undo"); keyText: "Ctrl+Z"; enabled: !menu.field.readOnly && menu.field.canUndo; onTriggered: menu.field.undo() }
    Option { symbol: "redo"; objectName: "redoAction"; text: qsTr("Redo"); keyText: "Ctrl+Y"; enabled: !menu.field.readOnly && menu.field.canRedo; onTriggered: menu.field.redo() }
    MenuSeparator {}
    Option { symbol: "scissors"; objectName: "cutAction"; text: qsTr("Cut"); keyText: "Ctrl+X"; enabled: !menu.secret && !menu.field.readOnly && menu.field.selectedText.length > 0; onTriggered: menu.field.cut() }
    Option { symbol: "copy"; objectName: "copyAction"; text: qsTr("Copy"); keyText: "Ctrl+C"; enabled: !menu.secret && menu.field.selectedText.length > 0; onTriggered: menu.copySelection() }
    Option {
        symbol: "paste"; objectName: "pasteAction"
        text: qsTr("Paste")
        keyText: "Ctrl+V"
        // On Windows a busy clipboard can block each canPaste query. Hidden
        // editors must not wait for it when the application starts.
        enabled: menu.visible && !menu.field.readOnly && menu.field.canPaste
        onTriggered: menu.field.paste()
    }
    MenuSeparator {}
    Option { symbol: "check"; objectName: "selectAllAction"; text: qsTr("Select all"); keyText: "Ctrl+A"; enabled: menu.field.length > 0; onTriggered: menu.field.selectAll() }
}
