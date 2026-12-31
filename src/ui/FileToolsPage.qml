pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts

ScrollView {
    ScrollBar.vertical.policy: ScrollBar.vertical.size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
    id: dialog
    required property AppTheme colors
    required property var tools
    required property url destination
    property bool merging: false
    readonly property bool automaticBusy: tools.busy && !!tools.automaticFile
    readonly property bool joining: merging || automaticBusy
    property var files: []
    property url output: destination
    objectName: "fileToolsPage"
    implicitHeight: 0
    implicitWidth: 0
    contentWidth: availableWidth
    contentHeight: form.implicitHeight
    clip: true
    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

    function chooseMode(merge) {
        if (merge === merging) return
        deleteParts.checked = false
        merging = merge
        files = []
        output = Qt.binding(() => dialog.destination)
        tools.reset()
    }
    function selectFiles(urls) {
        if (tools.busy || !urls.length || (merging && urls.length !== 1)) return
        deleteParts.checked = false
        files = Array.from(urls)
        output = tools.parentFolder(files[0])
        tools.reset()
    }
    onVisibleChanged: if (!visible && deleteParts) deleteParts.checked = false

    FileDialog {
        id: picker
        fileMode: dialog.merging ? FileDialog.OpenFile : FileDialog.OpenFiles
        title: dialog.merging ? qsTr("Choose a part") : qsTr("Choose files")
        onAccepted: {
            dialog.selectFiles(selectedFiles)
        }
    }
    FolderDialog {
        id: folderPicker
        currentFolder: dialog.output
        title: qsTr("Output folder")
        onAccepted: {
            dialog.output = selectedFolder
            dialog.tools.reset()
        }
    }

    ColumnLayout {
        id: form
        objectName: "fileToolsForm"
        width: Math.max(0, Math.min(760, dialog.availableWidth - 16))
        x: Math.round((dialog.availableWidth - width) / 2)
        y: Math.max(0, Math.round((dialog.availableHeight - implicitHeight) / 2))
        spacing: 16
        SectionTitle {
            Layout.alignment: Qt.AlignHCenter
            Layout.maximumWidth: form.width
            fontSizeMode: Text.HorizontalFit
            minimumPixelSize: 19
            wrapMode: Text.WordWrap
            maximumLineCount: 2
            symbol: "scissors"
            color: dialog.colors.text
            text: qsTranslate("QueueView", "Split and merge files")
        }
        RowLayout {
            enabled: !dialog.tools.busy
            Layout.fillWidth: true
            spacing: 8
            AppButton {
                objectName: "splitMode"
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                text: qsTr("Split files")
                colors: dialog.colors
                selected: !dialog.joining
                onClicked: dialog.chooseMode(false)
            }
            AppButton {
                objectName: "mergeMode"
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                text: qsTr("Merge parts")
                colors: dialog.colors
                selected: dialog.joining
                onClicked: dialog.chooseMode(true)
            }
        }
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: selection.implicitHeight + 40
            radius: 12
            color: dropTarget.containsDrag ? dialog.colors.rowSelection : dialog.colors.input
            border.color: dropTarget.containsDrag ? dialog.colors.accent : dialog.colors.line
            ColumnLayout {
                id: selection
                anchors.fill: parent
                anchors.margins: 20
                spacing: 10
                FileActionArt {
                    Layout.alignment: Qt.AlignHCenter
                    visible: dialog.availableHeight >= 515
                    merging: dialog.joining
                    colors: dialog.colors
                    working: dialog.tools.busy
                }
                AppButton {
                    Layout.alignment: Qt.AlignHCenter
                    Layout.maximumWidth: Math.max(120, dialog.availableWidth - 60)
                    enabled: !dialog.tools.busy
                    colors: dialog.colors
                    visible: !dialog.automaticBusy
                    symbol: "document"
                    text: dialog.merging ? qsTr("Choose a part") : qsTr("Choose files")
                    onClicked: picker.open()
                }
                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    elide: Text.ElideMiddle
                    color: dialog.colors.muted
                    visible: !dialog.automaticBusy && dialog.files.length !== 1
                    text: dialog.files.length ?
                              qsTranslate("AccountPage", "%1 files").arg(dialog.files.length)
                            : dialog.merging ? "*.part1-3  /  *.part2-3  /  *.part3-3" : qsTr("Drop files here")
                }
                ListView {
                    Layout.fillWidth: true
                    Layout.preferredHeight: Math.min(165, count * 30)
                    visible: !dialog.automaticBusy && count > 0
                    clip: true
                    model: dialog.files
                    ScrollBar.vertical: ScrollBar { policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
                    delegate: Label {
                        required property url modelData
                        width: Math.max(0, ListView.view.width - 16)
                        height: 30
                        verticalAlignment: Text.AlignVCenter
                        text: dialog.tools.displayPath(modelData)
                        textFormat: Text.PlainText
                        elide: Text.ElideMiddle
                        color: dialog.colors.text
                        ToolTip.visible: truncated && fileHover.hovered
                        ToolTip.text: text
                        HoverHandler { id: fileHover }
                    }
                }
            }
            DropArea {
                id: dropTarget
                objectName: "fileToolsDrop"
                anchors.fill: parent
                enabled: !dialog.tools.busy
                onEntered: function(event) {
                    event.accepted = dialog.tools.accepts(event.urls, dialog.merging)
                }
                onDropped: function(event) {
                    if (!dialog.tools.accepts(event.urls, dialog.merging)) return
                    dialog.selectFiles(event.urls)
                    event.accept(Qt.CopyAction)
                }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            visible: !dialog.automaticBusy
            enabled: !dialog.tools.busy
            AppButton {
                Layout.maximumWidth: Math.max(130, dialog.availableWidth * 0.5)
                colors: dialog.colors
                symbol: "folder"
                text: qsTr("Output folder")
                fitLabel: true
                onClicked: folderPicker.open()
            }
            Label {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: dialog.tools.displayPath(dialog.output)
                textFormat: Text.PlainText
                elide: Text.ElideMiddle
                color: dialog.colors.muted
                ToolTip.visible: truncated && folderHover.hovered
                ToolTip.text: text
                HoverHandler { id: folderHover }
            }
        }
        AppSwitch {
            id: createChecksum
            objectName: "createLocalChecksum"
            visible: !dialog.joining
            enabled: !dialog.tools.busy
            colors: dialog.colors
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            wrapLabel: true
            text: qsTr("Generate a .sha1 file")
        }
        AppSwitch {
            id: deleteParts
            objectName: "deleteMergedParts"
            visible: dialog.merging && !dialog.automaticBusy
            enabled: !dialog.tools.busy
            colors: dialog.colors
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            wrapLabel: true
            text: qsTr("Delete parts and the .sha1 file after successful verification")
        }
        RowLayout {
            visible: !dialog.joining
            enabled: !dialog.tools.busy
            Label {
                Layout.fillWidth: true
                text: qsTranslate("AccountPage", "Part size (MiB)")
                color: dialog.colors.text
            }
            AppTextField {
                id: sizeField
                colors: dialog.colors
                Layout.preferredWidth: 128
                text: "1024"
                validator: IntValidator { bottom: 1; top: 1048576; locale: "C" }
                inputMethodHints: Qt.ImhDigitsOnly
                Accessible.name: qsTranslate("AccountPage", "Part size (MiB)")
            }
        }
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: dialog.colors.line
        }
        Label {
            visible: text.length > 0
            horizontalAlignment: Text.AlignHCenter
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            text: dialog.tools.automaticFile ? dialog.tools.automaticFile + "  /  " +
                (dialog.tools.message || qsTr("Merge parts")) : dialog.tools.message
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            color: dialog.tools.checksumFailed ? dialog.colors.accent : dialog.colors.text
        }
        AppButton {
            objectName: "startFileTools"
            Layout.alignment: Qt.AlignHCenter
            colors: dialog.colors
            primary: !dialog.tools.busy
            text: dialog.tools.busy ? qsTranslate("QueueView", "Cancel") : qsTr("Start")
            enabled: dialog.tools.busy || (dialog.files.length > 0 &&
                (dialog.merging || (sizeField.acceptableInput && /^[0-9]+$/.test(sizeField.text))))
            onClicked: {
                if (dialog.tools.busy) dialog.tools.cancel()
                else {
                    dialog.tools.start(dialog.files, dialog.output, Number(sizeField.text),
                                       dialog.merging, dialog.merging && deleteParts.checked,
                                       !dialog.merging && createChecksum.checked)
                    deleteParts.checked = false
                }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            visible: dialog.tools.busy
            ProgressBar {
                Layout.fillWidth: true
                value: dialog.tools.progress / 100
            }
            Label { text: dialog.tools.progress + "%"; color: dialog.colors.text }
        }
    }
}
