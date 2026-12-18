import QtQuick
import QtQuick.Controls

TextArea {
    id: control
    required property AppTheme colors
    signal submitted()
    textFormat: TextEdit.PlainText
    wrapMode: TextEdit.WrapAnywhere
    selectByMouse: true
    persistentSelection: editMenu.visible
    inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase | Qt.ImhSensitiveData
    color: colors.text
    selectionColor: colors.accent
    selectedTextColor: colors.accentText
    placeholderTextColor: colors.muted
    Accessible.name: placeholderText
    padding: 10
    rightPadding: 18
    background: Rectangle {
        color: control.colors.input
        radius: 8
        border.color: control.activeFocus ? control.colors.accent : control.colors.controlLine
    }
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
            openEditMenu()
            event.accepted = true
        } else if ((event.key === Qt.Key_Enter || event.key === Qt.Key_Return) &&
                   (event.modifiers & Qt.ControlModifier)) {
            submitted()
            event.accepted = true
        }
    }
    EditMenu {
        id: editMenu
        objectName: control.objectName + "EditMenu"
        field: control
        colors: control.colors
    }
}
