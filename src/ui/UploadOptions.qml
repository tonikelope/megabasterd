pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: options
    required property AppTheme colors
    required property var queue
    required property var sessions
    required property int fileCount
    required property bool automatic
    required property int splitFolderMiB
    required property bool metadataDefault
    required property bool verifyPartsDefault
    readonly property bool folders: queue.foldersSelected
    readonly property int parts: !split.checked || !partSize.acceptableInput ? 0 :
        Math.ceil(queue.largestFile / (Number(partSize.text) * 1048576))
    readonly property bool splitMode: split.visible && split.checked
    readonly property bool createsParts: splitMode && parts > 1
    readonly property double splitBytes: createsParts && /^[0-9]+$/.test(partSize.text) ? Number(partSize.text) * 1048576 : 0
    readonly property bool mixed: splitBytes > 0 && queue.smallestFile <= splitBytes
    readonly property bool allParts: !onePart.visible || !onePart.checked
    readonly property bool valid: (!split.checked || (partSize.acceptableInput && /^[0-9]+$/.test(partSize.text))) &&
        (!onePart.visible || !onePart.checked ||
         (parts > 1 && selectedPart.acceptableInput && /^[0-9]+$/.test(selectedPart.text)))
    readonly property double requiredBytes: {
        if (!createsParts || allParts || !valid) return queue.selectionBytes
        const partBytes = Number(partSize.text) * 1048576
        return Math.min(partBytes, queue.largestFile - (Number(selectedPart.text) - 1) * partBytes)
    }
    property var returning: null
    spacing: 8

    function hasCandidate() {
        return sessions.some(s => !s.allocationExcluded && !s.mfaRequired &&
            (s.canAppend || (s.imported && !s.signedIn && !s.busy)))
    }
    function reset() {
        returning = null
        metadata.checked = metadataDefault
        verifyParts.checked = verifyPartsDefault
        checksum.checked = false
        removeOriginal.checked = false
        removeUploaded.checked = false
        onePart.checked = false
        selectedPart.text = "1"
        distribute.checked = false
        together.checked = false
        split.checked = false
    }
    function draft() {
        return { verifyParts: verifyParts.checked, removeOriginal: removeOriginal.visible && removeOriginal.enabled && removeOriginal.checked,
                 removeUploaded: removeUploaded.visible && removeUploaded.enabled && removeUploaded.checked,
                 mixed: mixed, together: together.checked, split: split.checked, size: partSize.text, single: onePart.checked,
                 number: selectedPart.text, children: distribute.checked, metadata: metadata.checked, checksum: checksum.checked }
    }
    function submit(target, files, share, directory) {
        target.uploadBatch(files, automatic ? sessions : [], automatic,
            split.checked ? Number(partSize.text) : 0, distribute.visible && distribute.checked,
            together.visible && together.checked, share,
            onePart.visible && onePart.checked ? Number(selectedPart.text) : 0, directory, metadata.visible && metadata.checked,
            checksum.visible && checksum.checked, removeOriginal.visible && removeOriginal.enabled && removeOriginal.checked,
            removeUploaded.visible && removeUploaded.enabled && removeUploaded.checked, createsParts, !removeOriginal.checked || verifyParts.checked)
    }
    Connections {
        target: options.queue
        function onSelectionChanged() {
            if (!options.queue.selectionReady) return
            const draft = options.returning
            options.returning = null
            if (options.queue.importingLinks) {
                split.checked = false
                distribute.checked = false
                return
            }
            removeUploaded.checked = false
            removeOriginal.checked = false
            if (draft) {
                metadata.checked = draft.metadata
                verifyParts.checked = draft.verifyParts !== false
                checksum.checked = !!draft.checksum
                partSize.text = draft.size
                selectedPart.text = draft.number
                together.checked = !!draft.together
                onePart.checked = options.fileCount === 1 && draft.single
                distribute.checked = options.folders && draft.children
                split.checked = !options.folders && draft.split
                // A restored part cleanup choice must never become permission to delete a whole file.
                removeUploaded.checked = !!draft.removeUploaded && draft.split === split.checked &&
                    removeUploaded.visible && removeUploaded.enabled
                removeOriginal.checked = !!draft.removeOriginal && draft.mixed === options.mixed && removeOriginal.visible && removeOriginal.enabled
            } else {
                distribute.checked = options.automatic && options.folders && options.queue.selectionBytes > options.splitFolderMiB * 1048576
                split.checked = !options.folders && options.queue.largestFile > Number(partSize.text) * 1048576
            }
        }
    }

    RowLayout {
        Layout.fillWidth: true
        visible: options.queue.selectionReady && !options.queue.importingLinks
        AppSwitch {
            id: distribute
            objectName: "distributeFolders"
            onCheckedChanged: removeUploaded.checked = false
            helpText: qsTranslate("AccountPage", "Create a separate transfer for each top-level file and folder.")
            visible: options.folders
            text: qsTranslate("AccountPage", "Split folder")
            colors: options.colors
        }
        AppSwitch {
            id: split
            visible: !options.folders
            objectName: "splitFiles"
            onCheckedChanged: {
                removeOriginal.checked = false
                removeUploaded.checked = false
            }
            helpText: qsTr("Create numbered parts of the chosen size.")
            text: qsTranslate("AccountPage", "Split file")
            colors: options.colors
        }
        AppIcon {
            symbol: "scissors"
            ink: (options.folders ? distribute.checked : split.checked) ? options.colors.text : options.colors.muted
        }
        Item { Layout.fillWidth: true }
    }
    Label {
        visible: distribute.visible && distribute.checked
        Layout.fillWidth: true
        text: qsTranslate("AccountPage", "Create a separate transfer for each top-level file and folder.")
        wrapMode: Text.Wrap
        color: options.colors.muted
    }
    AppSwitch {
        id: together
        objectName: "keepTogether"
        visible: options.automatic && (options.fileCount > 1 || distribute.checked || split.checked)
        text: qsTranslate("AccountPage", "Keep all items in one account")
        colors: options.colors
    }
    RowLayout {
        visible: split.checked
        Label {
            Layout.fillWidth: true
            text: qsTranslate("AccountPage", "Part size (MiB)")
            color: options.colors.text
        }
        AppTextField {
            id: partSize
            objectName: "uploadPartSize"
            colors: options.colors
            Layout.preferredWidth: 132
            text: "20450"
            validator: IntValidator { bottom: 1; top: 1048576; locale: "C" }
            inputMethodHints: Qt.ImhDigitsOnly
            Accessible.name: qsTranslate("AccountPage", "Part size (MiB)")
        }
    }
    RowLayout {
        Layout.fillWidth: true
        visible: split.checked && options.fileCount === 1 && (options.parts > 1 || onePart.checked)
        AppSwitch {
            id: onePart
            objectName: "uploadSinglePart"
            colors: options.colors
            text: qsTranslate("AccountPage", "Part")
        }
        AppTextField {
            id: selectedPart
            objectName: "selectedUploadPart"
            colors: options.colors
            enabled: onePart.checked
            text: "1"
            Layout.preferredWidth: 86
            validator: IntValidator { bottom: 1; top: Math.min(10000, Math.max(1, options.parts)); locale: "C" }
        }
        Label {
            color: options.colors.muted
            text: onePart.checked ? " / " + options.parts : qsTranslate("AccountPage", "All parts") + " / " + options.parts
        }
    }
    AppSwitch {
        id: checksum
        objectName: "uploadChecksum"
        visible: split.checked && options.parts > 1 &&
                 (!onePart.visible || !onePart.checked || Number(selectedPart.text) === 1)
        Layout.fillWidth: true
        wrapLabel: true
        text: qsTranslate("FileToolsPage", "Generate a .sha1 file")
        helpText: qsTr("Upload the checksum of the original file with part 1 in the same account and folder.")
        colors: options.colors
    }
    Label {
        objectName: "noUploadParts"
        Layout.fillWidth: true
        visible: options.splitMode && partSize.acceptableInput && !options.createsParts
        wrapMode: Text.Wrap
        color: options.colors.attention
        text: qsTr("No parts will be created. Reduce the part size.")
    }
    AppSwitch {
        id: removeOriginal
        objectName: "deleteOriginalAfterSplit"
        Layout.fillWidth: true
        wrapLabel: true
        visible: options.splitMode
        enabled: options.createsParts && options.allParts
        onEnabledChanged: if (!enabled) checked = false
        text: options.mixed ? qsTr("Delete split originals after cutting and other files after successful upload")
                            : qsTr("Delete the original after splitting")
        colors: options.colors
        onVisibleChanged: if (!visible) checked = false
    }
    AppSwitch {
        id: verifyParts
        objectName: "verifySplitParts"
        Layout.fillWidth: true
        Layout.leftMargin: 20
        wrapLabel: true
        visible: removeOriginal.visible && removeOriginal.enabled && removeOriginal.checked
        text: qsTr("Double-check parts against the original before deleting it")
        colors: options.colors
    }
    AppSwitch {
        id: removeUploaded
        objectName: "deleteAfterUpload"
        Layout.fillWidth: true
        wrapLabel: true
        visible: options.queue.selectionReady && !options.queue.importingLinks
                 && (!options.folders || options.queue.completeSelection)
        enabled: !split.checked || options.createsParts
        onEnabledChanged: if (!enabled) checked = false
        text: options.folders ? qsTr("Delete local files and folders after each successful upload")
              : split.checked ? qsTr("Delete each part after a successful upload")
                            : qsTr("Delete each local file after a successful upload")
        colors: options.colors
        onVisibleChanged: if (!visible) checked = false
    }
    Label {
        Layout.fillWidth: true
        visible: options.createsParts && (removeOriginal.checked || removeUploaded.checked)
        text: qsTr("Parts are saved next to the original file.")
        color: options.colors.muted
        wrapMode: Text.Wrap
    }
    AppSwitch {
        id: metadata
        objectName: "uploadMetadata"
        visible: options.queue.videoSelected || (distribute.checked && options.queue.folderVideos)
        Layout.fillWidth: true
        text: qsTr("Upload metadata as TXT")
        colors: options.colors
    }
}
