pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: dialog
    required property AppTheme colors
    required property var sessions
    property int invalidLine: 0
    readonly property string heading: qsTranslate("mb2::desktop::AccountBook", "Excluded from automatic allocation")
    objectName: "addressListDialog"
    anchors.centerIn: Overlay.overlay
    width: Math.min(640, parent.width - 36)
    height: Math.min(480, parent.height - 36)
    modal: true
    focus: true
    padding: 18
    background: Rectangle { radius: 12; color: dialog.colors.surface; border.color: dialog.colors.controlLine }

    function show() {
        if (visible) return
        editor.text = sessions.filter(s => s.accountName && s.allocationExcluded)
                          .map(s => s.accountName).join("\n")
        editor.cursorPosition = 0
        open()
        editor.forceActiveFocus()
    }
    function submit() {
        if (!visible) return
        const saved = new Set()
        for (const s of sessions)
            if (s.accountName) saved.add(s.accountName.toLowerCase())
        const addresses = new Set()
        const lines = editor.text.split("\n")
        let start = 0
        for (let i = 0; i < lines.length; ++i) {
            const email = lines[i].trim()
            if (email) {
                const key = email.toLowerCase()
                if (!saved.has(key)) {
                    editor.forceActiveFocus()
                    editor.select(start, start + lines[i].length)
                    invalidLine = i + 1
                    return
                }
                addresses.add(key)
            }
            start += lines[i].length + 1
        }
        // Validate the entire edit before changing any existing exclusion.
        for (const s of sessions) {
            if (!s.accountName) continue
            const excluded = addresses.has(s.accountName.toLowerCase())
            if (s.allocationExcluded !== excluded) s.allocationExcluded = excluded
        }
        close()
    }
    onClosed: { editor.text = ""; invalidLine = 0 }
    contentItem: ColumnLayout {
        spacing: 10
        Label {
            Layout.fillWidth: true
            font.pixelSize: 19
            font.weight: Font.DemiBold
            wrapMode: Text.Wrap
            color: dialog.colors.text
            text: dialog.heading
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: dialog.colors.muted
            text: qsTranslate("ImportAccountsDialog", "One account per line") + "  /  user@example.com"
        }
        ScrollView {
            ScrollBar.vertical.policy: ScrollBar.vertical.size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 0
            contentWidth: availableWidth
            clip: true
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
            AppTextArea {
                id: editor
                objectName: "addressListEditor"
                colors: dialog.colors
                placeholderText: qsTranslate("AccountPage", "Email address")
                onTextChanged: dialog.invalidLine = 0
            }
        }
        Label {
            Layout.fillWidth: true
            visible: dialog.invalidLine > 0
            text: qsTr("Check the email address on line %1.").arg(dialog.invalidLine)
            wrapMode: Text.Wrap
            color: dialog.colors.accent
        }
        RowLayout {
            Layout.alignment: Qt.AlignRight
            AppButton {
                colors: dialog.colors
                text: qsTranslate("Main", "Cancel")
                onClicked: dialog.reject()
            }
            AppButton {
                objectName: "applyAddressList"
                colors: dialog.colors
                primary: true
                text: qsTranslate("CommonActions", "Save")
                onClicked: dialog.submit()
            }
        }
    }
}
