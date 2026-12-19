import QtQuick
import QtQuick.Controls

TextField {
    id: control
    property string helpText: ""
    Accessible.description: helpText
    ToolTip.delay: 450
    ToolTip.timeout: 9000
    ToolTip.visible: visible && enabled && helpText.length > 0 && (hovered || (activeFocus && (focusReason === Qt.TabFocusReason || focusReason === Qt.BacktabFocusReason)))
    ToolTip.text: helpText

    required property AppTheme colors

    color: enabled ? colors.text : colors.disabledText
    placeholderTextColor: enabled ? colors.muted : colors.disabledText
    selectionColor: colors.accent
    selectedTextColor: colors.accentText
    implicitHeight: 42
    leftPadding: 12
    rightPadding: 12
    selectByMouse: true
    hoverEnabled: true
    Accessible.name: placeholderText

    persistentSelection: editMenu.visible
    function openEditMenu() {
        forceActiveFocus()
        editMenu.popup()
    }
    TapHandler {
        acceptedButtons: Qt.RightButton
        onTapped: control.openEditMenu()
    }
    Keys.onPressed: event => {
        if (event.matches(StandardKey.Copy)) {
            editMenu.copySelection()
            event.accepted = true
        } else if (event.key === Qt.Key_Menu || (event.key === Qt.Key_F10 && (event.modifiers & Qt.ShiftModifier))) {
            control.openEditMenu()
            event.accepted = true
        }
    }
    EditMenu {
        id: editMenu
        objectName: control.objectName + "EditMenu"
        field: control
        secret: control.echoMode !== TextInput.Normal
        colors: control.colors
    }

    background: Rectangle {
        radius: 9
        color: control.enabled ? control.colors.input : control.colors.disabled
        border.width: control.activeFocus ? 2 : 1
        border.color: {
            if (!control.enabled)
                return control.colors.line;
            if (control.activeFocus)
                return control.colors.accent;
            return control.hovered ? control.colors.muted : control.colors.controlLine;
        }
    }
}
