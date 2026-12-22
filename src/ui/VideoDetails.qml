pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

RowLayout {
    id: details
    required property AppTheme colors
    required property var queue
    visible: queue.videoReport.length > 0
    spacing: 10
    onVisibleChanged: if (!visible) viewer.close()

    VideoBadges { labels: details.queue.videoLabels }
    AppButton {
        objectName: "videoDetails"
        colors: details.colors
        text: qsTr("Video metadata")
        symbol: "document"
        onClicked: viewer.open()
    }
    Dialog {
        id: viewer
        objectName: "videoDialog"
        anchors.centerIn: Overlay.overlay
        padding: 18
        modal: true
        focus: true
        width: Math.min(780, (Overlay.overlay?.width || 824) - 44)
        height: Math.min(520, (Overlay.overlay?.height || 564) - 44)
        background: Rectangle { radius: 13; color: details.colors.surface; border.color: details.colors.controlLine }
        onOpened: {
            report.text = details.queue.videoReport
            report.cursorPosition = 0
        }
        onClosed: report.clear()
        contentItem: ColumnLayout {
            spacing: 12
            Label {
                text: qsTr("Video metadata")
                Layout.fillWidth: true
                elide: Text.ElideRight
                font.pixelSize: 21
                font.weight: Font.DemiBold
                color: details.colors.text
            }
            Label {
                Layout.fillWidth: true
                visible: text.length > 0
                textFormat: Text.PlainText
                text: details.queue.videoSummary
                color: details.colors.muted
                wrapMode: Text.Wrap
            }
            AppTextScroll {
                Layout.fillWidth: true
                Layout.fillHeight: true
                AppTextArea {
                    id: report
                    objectName: "videoDetailsText"
                    readOnly: true
                    colors: details.colors
                    font.pixelSize: 14
                    Accessible.name: qsTr("Video metadata")
                }
            }
            RowLayout {
                Layout.fillWidth: true
                AppButton {
                    colors: details.colors
                    text: qsTranslate("MailInboxDialog", "Close")
                    onClicked: viewer.close()
                }
                Item { Layout.fillWidth: true }
                AppButton {
                    objectName: "copyVideoMetadata"
                    colors: details.colors
                    symbol: "copy"
                    text: qsTranslate("EditMenu", "Copy")
                    enabled: report.length > 0
                    onClicked: details.queue.copyVideoReport(report.selectedText)
                }
            }
        }
    }
}
