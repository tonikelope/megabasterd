pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs

Pane {
    id: dialog
    objectName: "diagnosticsPage"
    required property AppTheme colors
    required property var logModel
    padding: 16
    onVisibleChanged: if (!visible && logModel && search && problem) {
        search.clear()
        logModel.live()
        problem.visible = false
    }
    background: Rectangle { radius: 14; color: dialog.colors.surface; border.color: dialog.colors.line }
    // Keep the selected text even when the rolling log recycles its delegate.
    ActionMenu {
        id: lineMenu
        widthLimit: dialog.width
        property string line
        ActionChoice {
            symbol: "copy"
            colors: dialog.colors
            objectName: "copyDiagnosticLine"
            text: qsTranslate("EditMenu", "Copy")
            onTriggered: dialog.logModel.copyLine(lineMenu.line)
        }
        onClosed: line = ""
    }
    FileDialog {
        id: chooser
        property bool saving: false
        fileMode: saving ? FileDialog.SaveFile : FileDialog.OpenFile
        defaultSuffix: "txt"
        nameFilters: ["TXT (*.txt)", "LOG (*.log)"]
        onAccepted: dialog.logModel.file(selectedFile, saving)
    }
    Connections {
        target: dialog.logModel
        function onFileDone(ok) {
            problem.visible = !ok
            if (ok && !chooser.saving) search.clear()
            if (!dialog.visible) dialog.logModel.live()
        }
    }

    component Tool: AppButton {
        helpText: Accessible.name + " / " + qsTranslate("Main", "Debug log")
        colors: dialog.colors
        implicitWidth: 38
        implicitHeight: 38
        leftPadding: 0
        rightPadding: 0
    }

    contentItem: ColumnLayout {
        spacing: 12
        RowLayout {
            Label {
                Layout.fillWidth: true
                color: dialog.colors.text
                font.pixelSize: 22
                font.weight: Font.DemiBold
                elide: Text.ElideRight
                text: qsTranslate("Main", "Debug log")
            }
        }
        RowLayout {
            Layout.fillWidth: true
            AppSwitch {
                objectName: "recordDiagnostics"
                helpText: qsTranslate("SettingsHelp", "Record diagnostic events for troubleshooting. The live view keeps the latest %1 lines.").arg(dialog.logModel.capacity)
                Layout.fillWidth: true
                colors: dialog.colors
                visible: !dialog.logModel.reading
                checked: dialog.logModel.recording
                text: qsTranslate("Main", "Record activity")
                onToggled: dialog.logModel.recording = checked
            }
            AppButton {
                colors: dialog.colors
                Layout.fillWidth: true
                visible: dialog.logModel.reading
                text: qsTranslate("Main", "Live log")
                helpText: qsTranslate("Main", "Debug log") + " / " + text
                onClicked: { search.clear(); dialog.logModel.live() }
            }
            Tool {
                symbol: "folder"
                enabled: !dialog.logModel.busy
                Accessible.name: qsTranslate("Main", "Open log")
                onClicked: { chooser.saving = false; chooser.open() }
            }
            Tool {
                objectName: "copyDiagnostics"
                symbol: "copy"
                enabled: rows.count > 0
                Accessible.name: qsTranslate("EditMenu", "Copy")
                onClicked: dialog.logModel.copyRows()
            }
            Tool {
                symbol: "backup"
                enabled: !dialog.logModel.busy && rows.count > 0
                Accessible.name: qsTranslate("CommonActions", "Save")
                onClicked: { chooser.saving = true; chooser.open() }
            }
            Tool {
                objectName: "clearDiagnostics"
                symbol: "clear"
                visible: !dialog.logModel.reading
                enabled: rows.count > 0
                Accessible.name: qsTranslate("Main", "Clear log")
                onClicked: { search.clear(); dialog.logModel.clearLog() }
            }
        }
        RowLayout {
            AppTextField {
                id: search
                helpText: placeholderText + " / " + qsTranslate("Main", "Debug log")
                objectName: "searchDiagnostics"
                Layout.fillWidth: true
                colors: dialog.colors
                placeholderText: qsTranslate("Main", "Search log")
                onTextChanged: dialog.logModel.search(text)
            }
            Label { color: dialog.colors.muted; text: rows.count + " / " + dialog.logModel.capacity }
        }
        Label {
            id: problem
            visible: false
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: dialog.colors.attention
            text: qsTranslate("Main", "Could not read or write the log.")
        }
        Rectangle {
            Layout.fillHeight: true
            Layout.fillWidth: true
            color: dialog.colors.surfaceRaised
            border.color: dialog.colors.line
            radius: 9
            ListView {
                id: rows
                objectName: "diagnosticRows"
                anchors.fill: parent
                anchors.margins: 10
                spacing: 3
                clip: true
                reuseItems: true
                boundsBehavior: Flickable.StopAtBounds
                model: dialog.visible ? dialog.logModel : null
                property bool following: true
                function followLatest() {
                    if (following && visible && count && !dialog.logModel.reading && !moving && !bar.pressed) {
                        forceLayout()
                        positionViewAtEnd()
                    }
                }
                // Wheel events can update atYEnd after contentY and movementEnded.
                // A new insertion can move the end away without user input.
                onAtYEndChanged: {
                    if (atYEnd) following = true
                    else if (moving || bar.pressed) following = false
                }
                onContentYChanged: if ((moving || bar.pressed) && !atYEnd) following = false
                onMovementEnded: following = atYEnd
                onVisibleChanged: {
                    following = true
                    if (visible) Qt.callLater(followLatest)
                }
                onCountChanged: Qt.callLater(followLatest)
                onHeightChanged: Qt.callLater(followLatest)
                Connections {
                    target: dialog.logModel
                    function onRowsInserted() { Qt.callLater(rows.followLatest) }
                    function onModelReset() {
                        rows.following = true
                        Qt.callLater(rows.followLatest)
                    }
                }
                ScrollBar.vertical: ScrollBar {
                    id: bar
                    policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                    onPressedChanged: if (!pressed) rows.following = rows.atYEnd
                }
                delegate: TextEdit {
                    id: entry
                    required property string display
                    width: rows.width - 12
                    text: display
                    color: dialog.colors.text
                    selectedTextColor: dialog.colors.accentText
                    selectionColor: dialog.colors.accent
                    selectByMouse: true
                    readOnly: true
                    textFormat: TextEdit.PlainText
                    wrapMode: TextEdit.WrapAnywhere
                    font.family: Qt.platform.os === "windows" ? "Consolas" : "monospace"
                    font.pixelSize: 14
                    ListView.onReused: deselect()
                    TapHandler {
                        acceptedButtons: Qt.RightButton
                        onTapped: {
                            lineMenu.line = entry.display
                            lineMenu.popup()
                        }
                    }
                }
            }
        }
    }
}
