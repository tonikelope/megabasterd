pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: dialog
    required property AppTheme colors
    required property var queue
    readonly property var review: queue.review
    signal applyRequested(string folderName)
    objectName: "uploadReviewDialog"
    modal: true
    focus: true
    anchors.centerIn: Overlay.overlay
    width: Math.min(720, Overlay.overlay.width - 44)
    height: Math.min(556, Overlay.overlay.height - 44)
    padding: 18
    background: Rectangle {
        color: dialog.colors.surface
        border.color: dialog.colors.controlLine
        radius: 13
    }
    function edit() {
        if (!queue.beginReview()) return
        remoteName.text = queue.remoteRoot
        open()
        entries.positionViewAtBeginning()
    }
    onClosed: if (entries.currentIndex >= 0) entries.currentIndex = -1
    contentItem: ColumnLayout {
        spacing: 12
        RowLayout {
            Layout.fillWidth: true
            Label {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: qsTranslate("Main", "Selected files")
                font.pixelSize: 22
                font.weight: Font.DemiBold
                color: dialog.colors.text
                elide: Text.ElideRight
            }
            AppCheckBox {
                objectName: "allUploadEntries"
                colors: dialog.colors
                text: qsTranslate("EditMenu", "Select all")
                tristate: true
                checkState: dialog.review.all ? Qt.Checked : dialog.review.any ? Qt.PartiallyChecked : Qt.Unchecked
                nextCheckState: function() {
                    dialog.review.selectAll(!dialog.review.all)
                    return checkState
                }
            }
        }
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: dialog.colors.surface
            radius: 10
            border.color: dialog.colors.line
            SelectionTree {
                id: entries
                objectName: "uploadTree"
                prefix: "upload"
                sourceModel: dialog.review
                colors: dialog.colors
            }
        }
        Label {
            objectName: "uploadReviewSummary"
            Layout.fillWidth: true
            text: dialog.review.summary
            wrapMode: Text.Wrap
            color: dialog.colors.muted
        }
        RowLayout {
            Layout.fillWidth: true
            visible: dialog.queue.canNameFolder
            spacing: 12
            Label {
                id: remoteNameLabel
                text: qsTr("Folder name on MEGA")
                color: dialog.colors.text
                Layout.maximumWidth: dialog.availableWidth * 0.48
                wrapMode: Text.Wrap
            }
            AppTextField {
                id: remoteName
                objectName: "uploadRootName"
                Layout.fillWidth: true
                Accessible.name: remoteNameLabel.text
                colors: dialog.colors
                placeholderText: dialog.queue.selectedName
                readonly property bool valid: !visible || dialog.queue.validFolderName(text)
                onAccepted: if (apply.enabled) apply.click()
            }
        }
        Label {
            visible: !remoteName.valid
            Layout.fillWidth: true
            text: qsTranslate("mb2::desktop::AccountController", "Invalid file or folder name.")
            wrapMode: Text.Wrap
            color: dialog.colors.accent
        }
        RowLayout {
            Layout.alignment: Qt.AlignRight
            AppButton {
                colors: dialog.colors
                objectName: "cancelUploadReview"
                text: qsTranslate("AccountPage", "Cancel")
                onClicked: dialog.close()
            }
            AppButton {
                colors: dialog.colors
                objectName: "applyUploadReview"
                id: apply
                primary: true
                enabled: dialog.review.any && remoteName.valid
                text: qsTranslate("CommonActions", "Apply")
                onClicked: dialog.applyRequested(remoteName.visible ? remoteName.text : "")
            }
        }
    }
}
