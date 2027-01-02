pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: dialog

    property var updater: null
    property bool canRestart: false
    signal restart()
    property bool restartPending: false
    onPhaseChanged: {
        if (phase === "idle" || phase === "error" || phase === "current" || phase === "installing")
            restartPending = false
    }
    Timer {
        interval: 250
        running: dialog.restartPending && dialog.canRestart && dialog.phase === "ready"
        onTriggered: {
            if (!dialog.restartPending || !dialog.canRestart || dialog.phase !== "ready") return
            dialog.restartPending = false
            dialog.updater.install()
        }
    }
    readonly property string phase: updater ? updater.state : ""
    readonly property bool hasUpdate: !!updater && !!updater.version
    Connections {
        target: dialog.updater
        function onRestartRequested() { dialog.restart() }
    }
    required property AppTheme colors
    required property real interfaceScale
    readonly property real zoom: Math.min(interfaceScale, (Overlay.overlay.width - 30) / 720, (Overlay.overlay.height - 30) / 680)
    objectName: "aboutDialog"
    anchors.centerIn: Overlay.overlay
    width: 720 * zoom
    padding: 27 * zoom
    title: qsTr("About MegaBasterd2")
    modal: true
    focus: true
    font.pixelSize: Math.round(16 * zoom)

    background: Rectangle {
        radius: 16 * dialog.zoom
        color: dialog.colors.surface
        border.color: dialog.colors.line
    }

    header: Item {
        implicitHeight: 1
        AbstractButton {
            id: dismiss
            objectName: "aboutCloseButton"
            padding: 0
            topInset: 0
            bottomInset: 0
            leftInset: 0
            rightInset: 0
            anchors.right: parent.right
            anchors.rightMargin: 12 * dialog.zoom
            anchors.top: parent.top
            anchors.topMargin: 12 * dialog.zoom
            width: 30 * dialog.zoom
            height: width
            hoverEnabled: true
            Accessible.name: qsTr("Close")
            onClicked: dialog.close()
            background: Rectangle {
                radius: width / 2
                color: dismiss.hovered || dismiss.visualFocus ? dialog.colors.highlight : "transparent"
            }
            AppIcon {
                anchors.centerIn: parent
                symbol: "cancel"
                ink: dialog.colors.muted
                scale: dialog.zoom
            }
        }
    }

    contentItem: ColumnLayout {
        spacing: 7 * dialog.zoom

        Image {
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredWidth: 490 * dialog.zoom
            Layout.preferredHeight: 162 * dialog.zoom
            source: "assets/brand.png"
            fillMode: Image.PreserveAspectFit
            mipmap: true
            Accessible.name: "MegaBasterd2 " + qsTranslate("Main", "(by tonikelope)")
        }

        Label {
            objectName: "authorCredit"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            text: qsTr("More MEGA, but above all more BASTERD than ever!")
            color: dialog.colors.text
            wrapMode: Text.WordWrap
            font.pixelSize: Math.round(20 * dialog.zoom)
            font.weight: Font.DemiBold
        }
        Label {
            Layout.alignment: Qt.AlignHCenter
            text: qsTr("Version %1").arg(Qt.application.version)
            font.pixelSize: Math.round(16 * dialog.zoom)
            color: dialog.colors.muted
        }

        RowLayout {
            visible: !!dialog.updater
            Layout.alignment: Qt.AlignHCenter
            spacing: 10 * dialog.zoom
            Label {
                Layout.maximumWidth: 345 * dialog.zoom
                wrapMode: Text.WordWrap
                color: dialog.phase === "error" ? dialog.colors.accent : dialog.colors.text
                font.pixelSize: Math.round(14 * dialog.zoom)
                visible: text.length > 0
                text: {
                    switch (dialog.phase) {
                    case "checking": return qsTr("Checking for updates…")
                    case "current": return qsTr("No newer release found.")
                    case "available": return qsTr("New version %1").arg(dialog.updater.version)
                    case "downloading": return qsTr("Downloading %1%").arg(dialog.updater.progress)
                    case "testing": return qsTr("Verifying startup…")
                    case "ready": return dialog.canRestart ? qsTr("Version %1 is ready.").arg(dialog.updater.version)
                                                           : qsTr("Finish pending tasks before restarting.")
                    case "error": return qsTr("Update failed. Try again or visit GitHub Releases.")
                    default: return ""
                    }
                }
            }
            AppButton {
                colors: dialog.colors
                font.pixelSize: Math.round(14 * dialog.zoom)
                visible: dialog.phase !== "testing" && dialog.phase !== "installing"
                objectName: "updateAction"
                primary: dialog.phase === "ready" || dialog.phase === "available"
                text: {
                    switch (dialog.phase) {
                    case "checking": case "downloading": return qsTranslate("Main", "Cancel")
                    case "available": return dialog.updater.automatic ? qsTr("Install and restart") : qsTr("Open release")
                    case "ready": return dialog.restartPending ? qsTranslate("Main", "Cancel") : qsTr("Install and restart")
                    default: return qsTr("Check for updates")
                    }
                }
                onClicked: {
                    switch (dialog.phase) {
                    case "checking": case "downloading":
                        dialog.restartPending = false
                        dialog.updater.cancel()
                        break
                    case "available":
                        if (dialog.updater.automatic) {
                            dialog.restartPending = true
                            dialog.updater.download()
                        } else dialog.updater.openRelease()
                        break
                    case "ready": dialog.restartPending = !dialog.restartPending; break
                    default: dialog.updater.check()
                    }
                }
            }
            AppButton {
                colors: dialog.colors
                visible: dialog.phase === "error"
                text: qsTr("Open release")
                font.pixelSize: Math.round(14 * dialog.zoom)
                onClicked: dialog.updater.openRelease()
            }
        }
        ProgressBar {
            Layout.fillWidth: true
            visible: dialog.phase === "downloading" || dialog.phase === "testing"
            indeterminate: dialog.phase === "testing"
            value: dialog.updater ? dialog.updater.progress / 100 : 0
        }

        Label {
            objectName: "aboutCopyright"
            Layout.alignment: Qt.AlignHCenter
            Layout.topMargin: 5 * dialog.zoom
            text: "© tonikelope Solutions S.L."
            font.pixelSize: Math.round(16 * dialog.zoom)
            font.weight: Font.DemiBold
            color: dialog.colors.text
        }
        Label {
            objectName: "aboutMotto"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            text: qsTr("With great power comes great responsibility.")
            font.pixelSize: Math.round(15 * dialog.zoom)
            font.italic: true
            color: dialog.colors.muted
        }
        Item {
            objectName: "aboutIcons"
            Layout.alignment: Qt.AlignHCenter
            Layout.topMargin: 6 * dialog.zoom
            Layout.preferredWidth: 648 * dialog.zoom
            Layout.preferredHeight: 104 * dialog.zoom

            RowLayout {
                anchors.fill: parent
                anchors.margins: 7 * dialog.zoom
                spacing: 5 * dialog.zoom
                Repeater {
                    model: [
                        { name: "MegaBasterd", art: "mbasterd_logo_nuevo.png", url: "https://tonikelope.github.io/megabasterd/" },
                        { name: "MegaCrypter", art: "mega_crypter.png", url: "https://tonikelope.github.io/megacrypter/" },
                        { name: qsTr("Made in Spain"), art: "m_in_spain.png", url: "https://en.wikipedia.org/wiki/Spain" },
                        { name: "Kim Dotcom", art: "dot_com2.png", url: "https://www.kim.com/" }
                    ]

                    delegate: AbstractButton {
                        id: artworkLink
                        objectName: "aboutArtwork"
                        required property var modelData
                        required property int index
                        Layout.fillWidth: true
                        Layout.preferredWidth: (index < 2 ? 178 : index === 2 ? 125 : 88) * dialog.zoom
                        Layout.fillHeight: true
                        hoverEnabled: true
                        padding: 4 * dialog.zoom
                        Accessible.name: modelData.name
                        onClicked: Qt.openUrlExternally(modelData.url)
                        background: Rectangle {
                            color: artworkLink.modelData.art === "mega_crypter.png" ? "#182026" : "transparent"
                            radius: 7 * dialog.zoom
                            border.color: artworkLink.visualFocus ? dialog.colors.accent : artworkLink.hovered ? dialog.colors.line : "transparent"
                        }
                        contentItem: Image {
                            source: "assets/about/" + artworkLink.modelData.art
                            fillMode: Image.PreserveAspectFit
                            mipmap: true
                            Accessible.ignored: true
                        }
                    }
                }
            }
        }
        component NoticeLink: Label {
            id: notice
            required property url link
            required property string message
            Layout.fillWidth: true
            font.pixelSize: Math.max(12, Math.round(14 * dialog.zoom))
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            color: dialog.colors.muted
            linkColor: hoveredLink || activeFocus ? dialog.colors.text : dialog.colors.accent
            textFormat: Text.StyledText
            // Translators position the link boundaries. Keep markup and URLs local.
            text: message.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
                         .replace("%1", '<a href="notice">').replace("%2", "</a>")
            activeFocusOnTab: true
            Accessible.role: Accessible.Link
            Accessible.name: message.replace("%1", "").replace("%2", "")
            Accessible.onPressAction: Qt.openUrlExternally(notice.link)
            onLinkActivated: Qt.openUrlExternally(notice.link)
            Keys.onReturnPressed: Qt.openUrlExternally(notice.link)
            Keys.onEnterPressed: Qt.openUrlExternally(notice.link)
            Keys.onSpacePressed: Qt.openUrlExternally(notice.link)
            ToolTip.visible: hoveredLink.length > 0 || activeFocus
            ToolTip.text: notice.link.toString()
            HoverHandler { cursorShape: notice.hoveredLink ? Qt.PointingHandCursor : Qt.ArrowCursor }
        }
        ColumnLayout {
            Layout.fillWidth: true
            Layout.topMargin: 7 * dialog.zoom
            spacing: 0
            NoticeLink {
                objectName: "megaSdk"
                link: "https://github.com/meganz/sdk"
                message: qsTranslate("Main", "MegaBasterd2 is not an official MEGA app, although it uses the %1official MEGA SDK%2.")
            }
            NoticeLink {
                objectName: "megaTerms"
                link: "https://mega.io/terms"
                message: qsTranslate("Main", "To use MegaBasterd2, you must comply with %1MEGA’s Terms of Service%2.")
            }
        }
    }
}
