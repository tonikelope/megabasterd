pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts

ColumnLayout {
    id: page

    required property AppTheme colors
    required property var folder
    required property var proxies
    required property bool batchProxy
    required property bool allowProxy
    required property bool crypterOnly
    required property bool alwaysReload
    signal proxyToggled(bool checked)
    spacing: 14

    required property var directory
    signal queued()

    signal reviewNeeded()
    function downloadSelection() {
        hadFailures = folder.message.length > 0
        if (folder.queue(directory.targetFolder, options.useProxy))
            queued()
    }
    Connections {
        target: page.folder
        function onQueuedFiles() { page.queued() }
        function onReviewSelection() { page.reviewNeeded() }
    }

    signal closed()
    property string stagedText
    property bool hadFailures: false
    function stageLinks(links, source, automatic) {
        stagedText = source
        hadFailures = false
        if (automatic) folder.addFiles(links, directory.targetFolder, options.useProxy)
        else folder.openLinks(links, alwaysReload)
    }

    RowLayout {
        Layout.fillWidth: true
        SectionTitle {
            proxyScope: 1
            symbol: "folder"
            Layout.fillWidth: true
            objectName: "folderTitle"
            text: qsTr("Folder")
            color: page.colors.text
        }
        AppButton {
            objectName: "closeSelection"
            colors: page.colors
            text: page.folder.busy ? qsTr("Cancel") : qsTr("Close folder")
            onClicked: {
                if (page.folder.busy) page.folder.cancel()
                else page.folder.close()
                page.closed()
            }
        }
    }

    DownloadOptions {
        id: options
        prefix: "folder"
        colors: page.colors
        proxies: page.proxies
        busy: page.folder.busy
        batchProxy: page.batchProxy
        allowProxy: page.allowProxy
        crypterOnly: page.crypterOnly
        directory: page.directory
        onProxyToggled: checked => page.proxyToggled(checked)
    }

    Label {
        Layout.fillWidth: true
        visible: text.length > 0
        text: page.folder.message
        wrapMode: Text.Wrap
        color: page.colors.muted
    }

    ProgressBar {
        Layout.fillWidth: true
        visible: page.folder.busy
        indeterminate: visible
        Accessible.name: qsTr("Reading folder…")
    }

    Rectangle {
        Layout.fillWidth: true
        Layout.fillHeight: true
        color: page.colors.surface
        radius: 12
        border.color: page.colors.line

        ColumnLayout {
            anchors.centerIn: parent
            width: parent.width - 30
            visible: !page.folder.opened
            spacing: 10
            AppIcon {
                Layout.alignment: Qt.AlignHCenter
                symbol: "folder"
                ink: page.colors.muted
            }
            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                color: page.colors.muted
                text: page.folder.busy ? qsTr("Reading folder…") : page.folder.cacheChoice
                    ? qsTr("A folder listing was saved in the last 24 hours.")
                    : qsTr("Open a folder to choose which files to download.")
            }
            GridLayout {
                Layout.alignment: Qt.AlignHCenter
                visible: page.folder.cacheChoice
                columns: saved.implicitWidth + fresh.implicitWidth + columnSpacing > page.width - 32 ? 1 : 2
                columnSpacing: 10
                rowSpacing: 8
                AppButton {
                    id: saved
                    objectName: "useSavedTree"
                    Layout.alignment: Qt.AlignHCenter
                    colors: page.colors
                    primary: true
                    text: qsTr("Use saved listing")
                    onClicked: page.folder.chooseCache(true)
                }
                AppButton {
                    id: fresh
                    objectName: "reloadTree"
                    Layout.alignment: Qt.AlignHCenter
                    colors: page.colors
                    symbol: "retry"
                    text: qsTr("Reload from MEGA")
                    onClicked: page.folder.chooseCache(false)
                }
            }
        }
        SelectionTree {
            objectName: "folderTree"
            visible: page.folder.opened
            colors: page.colors
            sourceModel: page.folder
        }
    }

    RowLayout {
        Layout.fillWidth: true
        visible: page.folder.opened
        spacing: 10
        Label {
            Layout.fillWidth: true
            text: qsTr("Files selected: %1 of %2  /  %3").arg(page.folder.selectedCount).arg(page.folder.fileCount).arg(page.folder.selectedSize)
            wrapMode: Text.Wrap
            color: page.colors.text
            font.weight: Font.DemiBold
        }
        AppButton {
            objectName: "keepSelection"
            colors: page.colors
            visible: page.folder.selectedCount > 0 && page.folder.selectedCount < page.folder.fileCount
            text: qsTr("Keep selected")
            implicitWidth: Math.min(page.width * 0.26, implicitContentWidth + 28)
            ToolTip.visible: hovered || visualFocus
            ToolTip.text: text
            onClicked: page.folder.keepSelected()
        }
        AppButton {
            objectName: "restoreTree"
            visible: page.folder.pruned
            colors: page.colors
            symbol: "retry"
            implicitWidth: 42
            leftPadding: 0
            rightPadding: 0
            Accessible.name: qsTr("Restore tree")
            ToolTip.visible: hovered || visualFocus
            ToolTip.text: Accessible.name
            onClicked: page.folder.restoreTree()
        }
        AppButton {
            objectName: "downloadSelection"
            colors: page.colors
            primary: true
            text: qsTr("Download")
            enabled: page.folder.selectedCount > 0 && !page.folder.busy
            onClicked: page.downloadSelection()
        }
    }
}
