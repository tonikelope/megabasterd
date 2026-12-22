pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: dialog
    required property AppTheme colors
    required property var book
    signal selected(var rows)
    property var marked: new Set()
    readonly property var rows: Array.from(marked).sort((a,b) => a - b)
    readonly property bool singleAccount: rows.length > 0 && rows.every(i =>
        results.model[i]?.source === results.model[rows[0]]?.source)
    function toggle(row) {
        const next = new Set(marked)
        if (next.has(row)) next.delete(row)
        else next.add(row)
        marked = next
    }
    function openRows(indexes) {
        if (!indexes.length || !book.matchAccount(indexes[0])) return
        selected(indexes)
        close()
    }
    Connections {
        target: dialog.book
        function onSearchChanged() { dialog.marked = new Set() }
    }
    objectName: "savedFilesDialog"
    modal: true
    focus: true
    padding: 18
    width: Math.min(780, Overlay.overlay.width - 44)
    height: Math.min(540, Overlay.overlay.height - 44)
    anchors.centerIn: Overlay.overlay
    onOpened: search.forceActiveFocus()
    onClosed: {
        delay.stop()
        book.cancelSearch()
        search.clear()
    }
    background: Rectangle { radius: 13; color: dialog.colors.surface; border.color: dialog.colors.controlLine }
    contentItem: ColumnLayout {
        spacing: 12
        Label {
            text: qsTr("Saved files and folders")
            color: dialog.colors.text
            font.pixelSize: 21
            font.weight: Font.DemiBold
        }
        AppTextField {
            id: search
            objectName: "savedFileQuery"
            Layout.fillWidth: true
            colors: dialog.colors
            maximumLength: 128 * 1024
            placeholderText: qsTr("Search by name or public link")
            onTextEdited: {
                dialog.book.cancelSearch()
                if (text.trim().length) delay.restart()
                else delay.stop()
            }
            onAccepted: {
                delay.stop()
                dialog.book.searchFiles(text)
            }
            Timer {
                id: delay
                interval: 325
                onTriggered: dialog.book.searchFiles(search.text)
            }
        }
        Label {
            visible: text.length > 0
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: dialog.book.searchStatus
            color: dialog.colors.muted
        }
        RowLayout {
            visible: dialog.book.searching
            Layout.fillWidth: true
            ProgressBar { Layout.fillWidth: true; indeterminate: visible }
            AppButton {
                colors: dialog.colors
                text: qsTranslate("Main", "Cancel")
                onClicked: dialog.book.cancelSearch()
            }
        }
        ListView {
            id: results
            spacing: 2
            Layout.fillHeight: true
            Layout.fillWidth: true
            clip: true
            reuseItems: true
            model: dialog.book.matches
            ScrollBar.vertical: ScrollBar { policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
            delegate: ItemDelegate {
                id: entry
                required property int index
                objectName: "savedMatch" + index
                required property var modelData
                width: ListView.view.width - 12
                height: 62
                Accessible.name: modelData.path + "  " + modelData.email
                Accessible.description: modelData.size
                ToolTip.visible: hovered
                ToolTip.delay: 450
                ToolTip.text: modelData.path
                onClicked: {
                    if (dialog.rows.length || dialog.book.controlPressed()) dialog.toggle(index)
                    else dialog.openRows([index])
                }
                background: Rectangle {
                    radius: 8
                    color: dialog.marked.has(entry.index) ? dialog.colors.rowSelection :
                           entry.hovered || entry.visualFocus ? dialog.colors.highlight : "transparent"
                }
                contentItem: RowLayout {
                    spacing: 12
                    AppCheckBox {
                        objectName: "markMatch" + entry.index
                        colors: dialog.colors
                        Accessible.name: entry.Accessible.name
                        checked: dialog.marked.has(entry.index)
                        onToggled: dialog.toggle(entry.index)
                    }
                    AppIcon { symbol: entry.modelData.folder ? "folder" : "document"; ink: dialog.colors.muted }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2
                        Label {
                            Layout.fillWidth: true
                            elide: Text.ElideMiddle
                            color: dialog.colors.text
                            text: entry.modelData.path
                            textFormat: Text.PlainText
                            font.weight: Font.DemiBold
                        }
                        Label {
                            Layout.fillWidth: true
                            elide: Text.ElideMiddle
                            color: dialog.colors.muted
                            text: entry.modelData.email + (entry.modelData.publicId ?
                                "  /  " + entry.modelData.publicId : "")
                            textFormat: Text.PlainText
                        }
                    }
                    Label { text: entry.modelData.size; color: dialog.colors.muted }
                    AppIcon { visible: !dialog.rows.length; symbol: "chevron"; ink: dialog.colors.muted }
                }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            AppCheckBox {
                objectName: "markAllMatches"
                visible: results.count > 0
                colors: dialog.colors
                text: !dialog.rows.length ? qsTranslate("EditMenu", "Select all") : dialog.rows.length + " / " + results.count
                Accessible.name: qsTranslate("EditMenu", "Select all")
                checked: results.count > 0 && dialog.rows.length === results.count
                onToggled: dialog.marked = checked ? new Set(results.model.map((_, i) => i)) : new Set()
            }
            Item { Layout.fillWidth: true }
            AppButton {
                objectName: "copyMatchPaths"
                implicitWidth: text.length ? implicitContentWidth + leftPadding + rightPadding : 42
                visible: dialog.rows.length > 0
                colors: dialog.colors
                symbol: "copy"
                text: dialog.width >= 655 ? Accessible.name : ""
                Accessible.name: qsTranslate("DoctorTree", "Copy paths")
                ToolTip.visible: hovered || visualFocus
                ToolTip.text: Accessible.name
                onClicked: dialog.book.copyMatches(dialog.rows, false)
            }
            AppButton {
                objectName: "copyMatchAccounts"
                visible: dialog.rows.length > 0 && !dialog.singleAccount
                colors: dialog.colors
                text: qsTranslate("AccountList", "Copy email addresses")
                onClicked: dialog.book.copyMatches(dialog.rows, true)
            }
            AppButton {
                colors: dialog.colors
                text: qsTr("Close")
                onClicked: dialog.close()
            }
            AppButton {
                objectName: "revealMatches"
                visible: dialog.singleAccount
                colors: dialog.colors
                text: qsTr("Show in tree")
                primary: true
                onClicked: dialog.openRows(dialog.rows)
            }
        }
    }
}
