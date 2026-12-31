pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs

ScrollView {
    id: view
    required property AppTheme colors
    required property var actions
    contentWidth: availableWidth
    clip: true
    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
    ScrollBar.vertical: ScrollBar {
        policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
        parent: view.parent
        x: view.x + view.width + 1
        y: view.y
        height: view.height
        visible: view.visible && size < 1
    }

    FileDialog {
        id: picker
        title: qsTr("Program and arguments")
        fileMode: FileDialog.OpenFile
        property var field: null
        onAccepted: if (field) {
            field.text = view.actions.program(selectedFile)
            field.cursorPosition = field.length
            field.forceActiveFocus()
        }
    }

    ColumnLayout {
        width: view.availableWidth
        spacing: 16
        SectionTitle {
            proxyScope: 16
            text: qsTr("Automation")
            symbol: "play"
            color: view.colors.text
            Layout.fillWidth: true
        }
        GridLayout {
            id: columnsGrid
            objectName: "automationColumns"
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Layout.maximumWidth: view.colors.settingsWidth
            Layout.alignment: Qt.AlignHCenter
            columns: view.availableWidth >= 1160 ? 2 : 1
            columnSpacing: 18
            rowSpacing: 16
            Repeater {
                id: groups
                model: 2
                delegate: Pane {
                    id: group
                    required property int index
                    readonly property bool hooks: index === 1
                    readonly property real descriptionHeight: description.implicitHeight
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    Layout.preferredWidth: 1
                    Layout.alignment: Qt.AlignTop
                    padding: 18
                    background: Rectangle {
                        color: view.colors.surface
                        border.color: view.colors.line
                        radius: 12
                    }
                    contentItem: ColumnLayout {
                        spacing: 8
                        Label {
                            Layout.fillWidth: true
                            text: group.hooks ? "Webhooks" : qsTr("Commands")
                            font.pixelSize: 19
                            font.weight: Font.DemiBold
                            color: view.colors.text
                        }
                        Label {
                            id: description
                            Layout.fillWidth: true
                            Layout.minimumHeight: columnsGrid.columns === 2 && groups.count === 2
                                ? Math.max(groups.itemAt(0)?.descriptionHeight ?? 0, groups.itemAt(1)?.descriptionHeight ?? 0) : 0
                            verticalAlignment: Text.AlignTop
                            wrapMode: Text.Wrap
                            text: group.hooks ? qsTr("Sends a GET request to your URL without adding account or file data.")
                                : qsTr("Each command runs automatically at most once every 2 minutes. Select Test to run it immediately.")
                            color: view.colors.muted
                            font.pixelSize: 14
                        }
                        Repeater {
                            model: 6
                            delegate: ColumnLayout {
                                id: row
                                required property int index
                                readonly property int eventId: view.actions.actionId(index, group.hooks)
                                readonly property string title: [qsTr("When the download quota is reached"),
                                    qsTr("When downloads finish"), qsTr("When uploads finish"), qsTr("When all transfers finish"),
                                    qsTr("When account checks finish"), qsTr("When a file search finishes")][index]
                                property bool saving: false
                                property bool testing: false
                                property string message
                                property bool error: false
                                property string savedValue
                                property bool savedEnabled
                                readonly property bool dirty: savedValue !== editor.text.trim() || savedEnabled !== toggle.checked
                                readonly property bool valid: view.actions.valid(eventId, editor.text.trim())
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                spacing: 6
                                enabled: view.actions.ready && !saving && !testing
                                function load() {
                                    savedValue = view.actions.value(eventId)
                                    savedEnabled = view.actions.enabled(eventId)
                                    editor.text = savedValue
                                    editor.cursorPosition = 0
                                    toggle.checked = savedEnabled
                                }
                                Component.onCompleted: if (view.actions.ready) load()
                                Connections {
                                    target: view.actions
                                    function onReadyChanged() { row.load() }
                                    function onSaved(event, ok) {
                                        if (row.eventId !== event) return
                                        row.saving = false
                                        if (ok) row.load()
                                        row.feedback(ok, ok ? qsTr("Saved") : qsTranslate("mb2::desktop::TransferController", "Failed"))
                                    }
                                    function onExecuted(event, ok, manual) {
                                        if (row.eventId !== event) return
                                        if (manual) row.testing = false
                                        row.feedback(ok, ok ? (group.hooks ? "HTTP OK" : qsTr("Command started"))
                                                           : qsTranslate("mb2::desktop::TransferController", "Failed"))
                                    }
                                }
                                function feedback(ok, text) {
                                    error = !ok
                                    message = text
                                    clear.restart()
                                }
                                Timer { id: clear; interval: 4000; onTriggered: row.message = "" }
                                RowLayout {
                                    Layout.fillWidth: true
                                    AppSwitch {
                                        id: toggle
                                        helpText: group.hooks ? qsTr("Sends a GET request to your URL without adding account or file data.") : qsTr("Each command runs automatically at most once every 2 minutes. Select Test to run it immediately.")
                                        objectName: "automationEnabled" + row.eventId
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        colors: view.colors
                                        text: row.title
                                        wrapLabel: true
                                    }
                                    Label {
                                        visible: row.message.length > 0
                                        text: row.message
                                        color: row.error ? view.colors.accent : view.colors.download
                                        font.weight: Font.DemiBold
                                        elide: Text.ElideRight
                                        Layout.maximumWidth: row.width * 0.4
                                    }
                                }
                                GridLayout {
                                    // Reserve the actual translated placeholder, both buttons, the
                                    // picker and padding before keeping everything on one line.
                                    TextMetrics { id: hint; font: editor.font; text: editor.placeholderText }
                                    readonly property bool compact: row.width < Math.max(228, hint.advanceWidth + editor.leftPadding
                                        + editor.rightPadding + eye.implicitWidth + 3 * columnSpacing + 6)
                                        + testButton.implicitWidth + store.implicitWidth
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    columns: compact ? 2 : 3
                                    columnSpacing: 8
                                    rowSpacing: 8
                                    AppTextField {
                                        id: editor
                                        helpText: group.hooks ? qsTr("Sends a GET request to your URL without adding account or file data.") : qsTr("Each command runs automatically at most once every 2 minutes. Select Test to run it immediately.")
                                        objectName: "automationValue" + row.eventId
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        colors: view.colors
                                        Accessible.name: row.title
                                        placeholderText: group.hooks ? "https://…" : qsTr("Program and arguments")
                                        echoMode: group.hooks && !eye.pressed ? TextInput.Password : TextInput.Normal
                                        onTextEdited: row.message = ""
                                        onAccepted: if (store.enabled) store.clicked()
                                    }
                                    AppButton {
                                        id: eye
                                        colors: view.colors
                                        implicitWidth: 44
                                        implicitHeight: 42
                                        symbol: group.hooks ? "eye" : "folder"
                                        helpText: group.hooks ? qsTranslate("mb2::desktop::DesktopTray", "Show") :
                                            qsTranslate("AccountPage", "Open")
                                        Accessible.name: helpText
                                        onClicked: if (!group.hooks) { picker.field = editor; picker.open() }
                                    }
                                    RowLayout {
                                        Layout.columnSpan: parent.compact ? 2 : 1
                                        Layout.alignment: Qt.AlignRight
                                        Layout.minimumWidth: 0
                                        spacing: 8
                                        AppButton {
                                            id: testButton
                                            helpText: group.hooks ? qsTr("Sends a GET request to your URL without adding account or file data.") : qsTr("Each command runs automatically at most once every 2 minutes. Select Test to run it immediately.")
                                            objectName: "automationTest" + row.eventId
                                            colors: view.colors
                                            implicitHeight: 42
                                            implicitWidth: Math.max(90, Math.ceil(implicitContentWidth) + 32)
                                            text: qsTr("Test")
                                            enabled: row.valid
                                            onClicked: {
                                                row.testing = true
                                                view.actions.test(row.eventId, editor.text)
                                            }
                                        }
                                        AppButton {
                                            id: store
                                            helpText: text + " / " + row.title
                                            objectName: "automationSave" + row.eventId
                                            colors: view.colors
                                            implicitHeight: 42
                                            implicitWidth: Math.max(104, Math.ceil(implicitContentWidth) + 32)
                                            primary: row.dirty
                                            text: qsTranslate("CommonActions", "Save")
                                            enabled: row.dirty && (row.valid || (!toggle.checked && !editor.text.trim().length))
                                            onClicked: {
                                                row.saving = true
                                                view.actions.save(row.eventId, editor.text, toggle.checked)
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
