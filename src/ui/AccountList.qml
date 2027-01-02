pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Pane {
    id: accountList
    objectName: "accountList"
    required property AppTheme colors
    required property var book
    required property var sessions
    required property int selectedAccount
    signal selected(int source)
    signal emptyRequested(var session)
    signal viewInBrowser(var session)
    signal readEmails(var accounts)
    signal exportAccounts(var accounts)
    required property bool resetAllowed
    signal removeAllRequested()
    signal reviewLinks(var accounts, bool revoke)
    property bool expanded: false
    property var checkOrder: null
    property string checkSpace: ""
    readonly property bool hasAccounts: matches.ordered.length > 0
    readonly property int scopeSize: selection.length || matches.count
    readonly property string spaceLabel: selection.length ? qsTr("Free space in selection")
        : searchAccounts.text.trim().length ? qsTr("Free space") : qsTr("Total free space")
    readonly property string markedShort: qsTr("Selected: %1").arg(selection.length)
    readonly property string markedCount: markedShort + " / " + matches.count
    function scopedAccounts() {
        return selection.length ? selection : matches.model.map(item => item.session)
    }
    readonly property bool canExport: !book.busy && (selection.length
        ? selection.some(s => s.imported) : matches.model.some(item => item.session.imported))
    function exportScope() {
        if (canExport) exportAccounts(scopedAccounts())
    }
    function checkScope() {
        if (!book.checks.prepare(scopedAccounts())) return false
        // Cache the current sort while the modal progress list is on screen.
        // Otherwise every account notification re-sorts thousands of hidden rows.
        checkSpace = summary
        checkOrder = matches.ordered
        return true
    }
    function finishChecks() { checkOrder = null }
    readonly property string summary: {
        if (checkOrder) return checkSpace
        const rows = selection.length ? selection : matches.model.map(item => item.session)
        return book.freeSpace(rows.filter(s => s.displayedFree >= 0))
    }
    readonly property bool hasCurrent: matches.currentIndex >= 0 && matches.currentIndex < matches.count &&
        matches.model[matches.currentIndex].source === selectedAccount
    function reveal() {
        searchAccounts.clear()
        open()
        focusSearch()
    }
    // Keep headings and virtualized rows on the same grid at every zoom level.
    // The password and its eye stay together even when the column grows.
    readonly property int columnGap: Math.max(12, Math.min(44, Math.round((width - 635) * 0.08)))
    readonly property int passwordWidth: Math.max(96, Math.round(width * 0.153) - columnGap)
    readonly property int statusWidth: Math.max(124, Math.round(width * 0.114))
    readonly property int spaceWidth: Math.max(102, Math.round(width * 0.142) - columnGap)
    readonly property bool showUsed: width >= 585
    component Heading: Label {
        color: accountList.colors.muted
        font.pixelSize: 13
        font.weight: Font.DemiBold
        elide: Text.ElideRight
        horizontalAlignment: Text.AlignRight
    }
    readonly property string cacheHelp: qsTr("Showing saved data. File actions connect to MEGA and check the selection first.")
    readonly property string markHelp: qsTr("Select accounts for bulk actions. Click an email address to view the files in that account.")
    property var marked: new Set()
    readonly property var selection: matches.model.filter(item => marked.has(item.session)).map(item => item.session)
    readonly property bool removable: selection.length > 0 && selection.every(s =>
        s.imported && !s.signedIn && !s.busy && !s.queuedUploads)
    readonly property bool compact: height < 210
    required property int toolHeight
    required property int toolGap
    readonly property int checkInset: 9
    readonly property int checkWidth: 26
    readonly property int cellGap: 8
    padding: compact ? 8 : 12
    verticalPadding: compact ? 6 : 12
    visible: expanded
    function open() {
        expanded = true
        resetSelection()
        if (visible) {
            if (!matches.model.some(item => item.source === selectedAccount)) {
                searchAccounts.clear()
            }
            focusSearch()
        }
    }
    function close() {
        expanded = false
        resetSelection()
    }
    function find() {
        open()
        searchAccounts.selectAll()
    }
    function focusSearch() {
        searchAccounts.forceActiveFocus()
        const index = matches.model.findIndex(item => item.source === selectedAccount)
        matches.currentIndex = index >= 0 ? index : matches.count ? 0 : -1
        if (matches.currentIndex >= 0) matches.positionViewAtIndex(matches.currentIndex, ListView.Contain)
    }
    Dialog {
        id: passwordDialog
        anchors.centerIn: Overlay.overlay
        modal: true
        width: Math.min(440, Overlay.overlay.width - 44)
        padding: 18
        function show(session) {
            address.text = session.accountName
            secret.text = accountList.book.passwordFor(session)
            open()
            hideSecret.restart()
        }
        onClosed: {
            hideSecret.stop()
            secret.text = ""
            address.text = ""
        }
        Timer { id: hideSecret; interval: 15000; onTriggered: passwordDialog.close() }
        Connections {
            target: Qt.application
            function onStateChanged() {
                if (Qt.application.state !== Qt.ApplicationActive) passwordDialog.close()
            }
        }
        background: Rectangle { color: accountList.colors.surface; border.color: accountList.colors.controlLine; radius: 12 }
        contentItem: ColumnLayout {
            Label { id: address; textFormat: Text.PlainText; color: accountList.colors.text; elide: Text.ElideMiddle; Layout.fillWidth: true }
            AppTextField { id: secret; colors: accountList.colors; Layout.fillWidth: true; readOnly: true }
            AppButton { colors: accountList.colors; text: qsTr("Hide password"); onClicked: passwordDialog.close() }
        }
    }
    function resetSelection() { marked = new Set() }
    function toggle(session, checked) {
        const updated = new Set(marked)
        if (checked) updated.add(session)
        else updated.delete(session)
        marked = updated
    }
    onVisibleChanged: if (visible && searchAccounts) focusSearch()

    ActionMenu {
        id: emailMenu
        property var clickedAccount: null
        property var rows: []
        margins: 8
        widthLimit: accountList.width
        padding: 4
        background: Rectangle { radius: 9; color: accountList.colors.surface; border.color: accountList.colors.controlLine }
        ActionChoice {
            symbol: "open"
            objectName: "viewInBrowser"
            colors: accountList.colors
            text: qsTranslate("Main", "View in browser")
            enabled: !!emailMenu.clickedAccount && !emailMenu.clickedAccount.busy &&
                     (emailMenu.clickedAccount.signedIn || emailMenu.clickedAccount.imported)
            onTriggered: accountList.viewInBrowser(emailMenu.clickedAccount)
        }
        ActionChoice {
            symbol: "mail"
            objectName: "readSelectedMailTm"
            colors: accountList.colors
            text: qsTranslate("DoctorTree", "Read emails") + " / " + accountList.book.mailbox.providerName +
                  (emailMenu.rows.length > 1 ? " (" + emailMenu.rows.length + ")" : "")
            onTriggered: accountList.readEmails(emailMenu.rows)
        }
        ActionChoice {
            symbol: "copy"
            colors: accountList.colors
            text: qsTr("Copy email addresses")
            onTriggered: accountList.book.copyEmails(emailMenu.rows)
        }
        ActionChoice {
            symbol: "backup"
            objectName: "accountMenuExport"
            colors: accountList.colors
            text: qsTranslate("AccountBackupDialog", "Export accounts") + "…"
            enabled: !accountList.book.busy && emailMenu.rows.some(s => s.imported)
            onTriggered: accountList.exportAccounts(emailMenu.rows)
        }
        ActionChoice {
            symbol: "link"
            objectName: "accountListCreateDriveLinks"
            colors: accountList.colors
            text: qsTranslate("LinkConfirmation", "Create public links") + "…"
            onTriggered: accountList.reviewLinks(emailMenu.rows, false)
        }
        ActionChoice {
            symbol: "unlink"
            objectName: "accountListRevokeDriveLinks"
            colors: accountList.colors
            text: qsTranslate("LinkConfirmation", "Revoke public links") + "…"
            onTriggered: accountList.reviewLinks(emailMenu.rows, true)
        }
        ActionChoice {
            symbol: "clear"
            objectName: "accountMenuEmpty"
            colors: accountList.colors
            text: qsTranslate("DoctorTree", "Empty account").toUpperCase() + "…"
            enabled: emailMenu.rows.length === 1 && !!emailMenu.clickedAccount &&
                     !emailMenu.clickedAccount.busy && !emailMenu.clickedAccount.uploadQueue.allocating
            onTriggered: accountList.emptyRequested(emailMenu.clickedAccount)
        }
        onClosed: Qt.callLater(() => { if (!emailMenu.visible) { emailMenu.rows = []; emailMenu.clickedAccount = null } })
    }

    Dialog {
        id: confirmRemoval
        objectName: "confirmAccountRemoval"
        modal: true
        focus: true
        anchors.centerIn: Overlay.overlay
        padding: 20
        width: Math.min(484, parent.width - 44)
        property var rows: []
        onClosed: rows = []
        background: Rectangle {
            radius: 13
            color: accountList.colors.surface
            border.color: accountList.colors.controlLine
        }
        contentItem: ColumnLayout {
            spacing: 14
            Label {
                Layout.fillWidth: true
                color: accountList.colors.text
                font.weight: Font.DemiBold
                wrapMode: Text.Wrap
                text: qsTr("Remove selected accounts from this device?") + "  (" + confirmRemoval.rows.length + ")"
            }
            Label {
                Layout.fillWidth: true
                color: accountList.colors.muted
                wrapMode: Text.Wrap
                text: qsTr("Saved passwords for these accounts will also be removed. Files in MEGA will be kept.")
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                AppButton {
                    colors: accountList.colors
                    text: qsTr("Cancel")
                    onClicked: confirmRemoval.close()
                }
                AppButton {
                    colors: accountList.colors
                    objectName: "applyAccountRemoval"
                    primary: true
                    text: qsTr("Remove")
                    onClicked: {
                        const rows = confirmRemoval.rows
                        confirmRemoval.close()
                        accountList.book.removeMany(rows)
                    }
                }
            }
        }
    }
    background: Rectangle {
        color: accountList.colors.surface
        border.color: accountList.colors.controlLine
        radius: 12
    }
    contentItem: ColumnLayout {
        spacing: accountList.compact ? 3 : 8
        RowLayout {
            spacing: accountList.toolGap
            Layout.fillWidth: true
            AppTextField {
                id: searchAccounts
                implicitHeight: accountList.toolHeight
                objectName: "searchAccounts"
                Layout.fillWidth: true
                Layout.minimumWidth: 60
                colors: accountList.colors
                placeholderText: qsTr("Search accounts")
                onTextChanged: accountList.resetSelection()
                Keys.onEscapePressed: clear()
                onAccepted: {
                    if (matches.count === 1) matches.choose(0)
                    else matches.step(1)
                }
                Keys.onDownPressed: matches.step(1)
                Keys.onUpPressed: matches.step(-1)
            }
            Label {
                objectName: "matchPosition"
                visible: matches.count > 0
                color: accountList.colors.muted
                text: (matches.currentIndex + 1) + " / " + matches.count
            }
            AppButton {
                implicitHeight: accountList.toolHeight
                objectName: "previousAccountMatch"
                colors: accountList.colors
                implicitWidth: accountList.toolHeight
                symbol: "up"
                visible: matches.count > 1
                Accessible.name: qsTr("Previous match")
                ToolTip.visible: hovered || visualFocus
                ToolTip.text: Accessible.name
                onClicked: matches.step(-1)
            }
            AppButton {
                implicitHeight: accountList.toolHeight
                objectName: "nextAccountMatch"
                colors: accountList.colors
                implicitWidth: accountList.toolHeight
                symbol: "chevron"
                visible: matches.count > 1
                Accessible.name: qsTr("Next match")
                ToolTip.visible: hovered || visualFocus
                ToolTip.text: Accessible.name
                onClicked: matches.step(1)
            }
        }
        RowLayout {
            visible: matches.count > 0
            spacing: accountList.toolGap
            Layout.fillWidth: true
            AppCheckBox {
                id: selectVisible
                objectName: "selectVisibleAccounts"
                Layout.leftMargin: accountList.checkInset
                Layout.minimumWidth: accountList.checkWidth
                spacing: accountList.checkWidth + accountList.cellGap - indicator.width
                readonly property string caption: qsTranslate("EditMenu", "Select all") + " (" + matches.count + ")"
                Layout.fillWidth: !accountList.selection.length
                Layout.maximumWidth: accountList.selection.length ? accountList.checkWidth : implicitWidth
                text: accountList.selection.length ? "" : caption
                colors: accountList.colors
                Accessible.name: checkState === Qt.Checked ? qsTranslate("AccountPage", "Clear selection") : caption
                helpText: (accountList.selection.length ? accountList.markedCount + "\n" : "")
                    + Accessible.name + "\n" + accountList.markHelp
                enabled: matches.count > 0
                checkState: !accountList.selection.length ? Qt.Unchecked
                          : accountList.selection.length === matches.count ? Qt.Checked : Qt.PartiallyChecked
                nextCheckState: function() { return checkState === Qt.Checked ? Qt.Unchecked : Qt.Checked }
                onClicked: accountList.marked = checked
                    ? new Set(matches.model.map(item => item.session)) : new Set()
            }
            Item { Layout.fillWidth: true; visible: !accountList.selection.length }
            Label {
                id: markedLabel
                objectName: "markedAccountCount"
                visible: accountList.selection.length > 0
                TextMetrics { id: markedWidth; text: accountList.markedCount; font: markedLabel.font }
                TextMetrics { id: shortWidth; text: accountList.markedShort; font: markedLabel.font }
                text: markedWidth.advanceWidth < accountList.width * 0.3 ? accountList.markedCount
                    : shortWidth.advanceWidth < accountList.width * 0.3 ? accountList.markedShort
                    : accountList.selection.length + " / " + matches.count
                Accessible.name: accountList.markedCount
                color: accountList.colors.text
                font.weight: Font.DemiBold
            }
            AppButton {
                implicitHeight: accountList.toolHeight
                colors: accountList.colors
                objectName: "changeAllocationExclusion"
                visible: accountList.selection.length > 0
                readonly property bool include: accountList.selection.every(s => s.allocationExcluded)
                id: allocationAction
                readonly property string fullLabel: include ? qsTr("Include in automatic allocation") : qsTr("Exclude from automatic allocation")
                readonly property string prefix: include ? "+" : "−"
                TextMetrics { id: fullLabelSize; text: allocationAction.fullLabel; font: allocationAction.font }
                TextMetrics {
                    id: compactLabelSize
                    text: allocationAction.prefix + "  " + qsTranslate("AccountPage", "Automatic allocation")
                    font: allocationAction.font
                }
                implicitWidth: Math.ceil(fullLabelSize.advanceWidth) + leftPadding + rightPadding + 2
                text: availableWidth >= fullLabelSize.advanceWidth + 1 ? fullLabel
                      : availableWidth >= compactLabelSize.advanceWidth + 1 ? compactLabelSize.text : prefix
                Layout.fillWidth: true
                Layout.minimumWidth: 42
                Accessible.name: fullLabel
                ToolTip.visible: hovered || visualFocus
                ToolTip.text: fullLabel
                onClicked: {
                    const exclude = !include
                    for (const session of accountList.selection) session.allocationExcluded = exclude
                    accountList.resetSelection()
                }
            }
            AppButton {
                implicitHeight: accountList.toolHeight
                colors: accountList.colors
                objectName: "copyAccountEmails"
                visible: accountList.selection.length > 0
                enabled: accountList.selection.some(s => s.accountName.length > 0)
                readonly property bool iconOnly: accountList.width < 780
                text: iconOnly ? "" : qsTr("Copy email addresses")
                symbol: iconOnly ? "copy" : ""
                implicitWidth: iconOnly ? accountList.toolHeight : implicitContentWidth + leftPadding + rightPadding
                Accessible.name: qsTr("Copy email addresses")
                ToolTip.visible: iconOnly && (hovered || visualFocus)
                ToolTip.text: Accessible.name
                onClicked: accountList.book.copyEmails(accountList.selection)
            }
            AppButton {
                objectName: "resetAccounts"
                colors: accountList.colors
                visible: !accountList.selection.length && !searchAccounts.text.trim().length
                enabled: accountList.resetAllowed
                implicitHeight: accountList.toolHeight
                readonly property bool iconOnly: accountList.width < 700
                implicitWidth: iconOnly ? accountList.toolHeight : implicitContentWidth + leftPadding + rightPadding
                Layout.minimumWidth: accountList.toolHeight
                Layout.fillWidth: !iconOnly
                Layout.maximumWidth: implicitWidth
                Accessible.name: qsTranslate("AccountSecurity", "Remove all local accounts")
                text: iconOnly ? "" : Accessible.name
                symbol: iconOnly ? "clear" : ""
                helpText: Accessible.name + "\n" + qsTranslate("AccountSecurity", "The app will close and remove local accounts, sessions and cache.")
                onClicked: if (visible && enabled) accountList.removeAllRequested()
            }
            AppButton {
                implicitHeight: accountList.toolHeight
                colors: accountList.colors
                objectName: "removeSelectedAccounts"
                helpText: Accessible.name + "\n" + qsTr("Saved passwords for these accounts will also be removed. Files in MEGA will be kept.").replace(/\. /g, ".\n")
                visible: accountList.removable
                readonly property bool iconOnly: accountList.width < 780
                text: iconOnly ? "" : qsTr("Remove selected")
                symbol: iconOnly ? "clear" : ""
                implicitWidth: iconOnly ? accountList.toolHeight : implicitContentWidth + leftPadding + rightPadding
                Accessible.name: qsTr("Remove selected")
                onClicked: {
                    confirmRemoval.rows = accountList.selection.slice()
                    confirmRemoval.open()
                }
            }
            AppButton {
                implicitHeight: accountList.toolHeight
                id: orderAccounts
                visible: !accountList.selection.length
                property bool bySpace: false
                colors: accountList.colors
                text: bySpace ? qsTr("Sort by email") : accountList.width >= 780 ? qsTr("Sort by free space") : qsTr("Free space")
                Accessible.name: bySpace ? qsTr("Sort by email") : qsTr("Sort by free space")
                helpText: Accessible.name
                onClicked: bySpace = !bySpace
            }
        }
        RowLayout {
            objectName: "accountHeadings"
            visible: matches.count > 0
            Layout.fillWidth: true
            Layout.leftMargin: accountList.checkInset + accountList.checkWidth + accountList.cellGap
            Layout.rightMargin: 22
            spacing: accountList.columnGap
            Heading {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                Layout.preferredWidth: 1
                horizontalAlignment: Text.AlignLeft
                objectName: "headEmail"
                text: qsTranslate("AccountPage", "Email address")
            }
            Heading {
                visible: accountList.width > 745
                objectName: "headPassword"
                Layout.minimumWidth: accountList.passwordWidth
                Layout.preferredWidth: accountList.passwordWidth
                Layout.maximumWidth: accountList.passwordWidth
                horizontalAlignment: Text.AlignLeft
                text: qsTranslate("AccountPage", "Password")
            }
            Heading {
                objectName: "headStatus"
                Layout.minimumWidth: accountList.statusWidth
                Layout.preferredWidth: accountList.statusWidth
                Layout.maximumWidth: accountList.statusWidth
                horizontalAlignment: Text.AlignLeft
                text: qsTr("Connection")
            }
            Heading {
                visible: accountList.showUsed
                objectName: "headSpace"
                Layout.minimumWidth: accountList.spaceWidth
                Layout.preferredWidth: accountList.spaceWidth
                Layout.maximumWidth: accountList.spaceWidth
                text: qsTr("Used space")
            }
            Heading {
                Layout.minimumWidth: accountList.spaceWidth
                Layout.preferredWidth: accountList.spaceWidth
                Layout.maximumWidth: accountList.spaceWidth
                text: qsTr("Free space")
            }
        }
        Rectangle { Layout.fillWidth: true; height: 1; color: accountList.colors.line }
        ListView {
            id: matches
            objectName: "accountMatches"
            // Fit complete rows when the splitter or application zoom changes the viewport.
            snapMode: ListView.SnapToItem
            boundsBehavior: Flickable.StopAtBounds
            readonly property real rowHeight: {
                const compact = accountList.height < 380
                const minimum = compact ? 32 : 48
                const ideal = compact ? 40 : 54
                const rows = Math.max(1, Math.min(Math.floor(height / minimum), Math.round(height / ideal)))
                return Math.max(minimum, height / rows)
            }
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            reuseItems: true
            ScrollBar.vertical: ScrollBar { policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
            function choose(i) {
                if (i < 0 || i >= count) return
                accountList.selected(model[i].source)
                accountList.close()
            }
            function step(delta) {
                if (count < 1) return
                currentIndex = (currentIndex + delta + count) % count
                accountList.selected(model[currentIndex].source)
                positionViewAtIndex(currentIndex, ListView.Contain)
                searchAccounts.forceActiveFocus()
            }
            // The sorted list is shared across keystrokes, including for large account books.
            readonly property var ordered: {
                if (!accountList.visible) return []
                if (accountList.checkOrder) return accountList.checkOrder
                const entries = []
                const bySpace = orderAccounts.bySpace
                accountList.sessions.forEach((s, i) => {
                    if (!s.accountName.length) return
                    const name = s.accountName
                    entries.push({source: i, name: name, search: name.toLowerCase(),
                                  free: bySpace ? s.displayedFree : 0, session: s})
                })
                return entries.sort((a,b) => b.free - a.free || a.name.localeCompare(b.name))
            }
            model: {
                const needle = searchAccounts.text.trim().toLowerCase()
                return needle ? ordered.filter(item => item.search.includes(needle)) : ordered
            }
            onModelChanged: {
                const row = model ? model.findIndex(item => item.source === accountList.selectedAccount) : -1
                currentIndex = row >= 0 ? row : model && model.length ? 0 : -1
                if (currentIndex > 0) positionViewAtIndex(currentIndex, ListView.Contain)
                else positionViewAtBeginning()
            }
            Label {
                objectName: "emptyAccountList"
                anchors.centerIn: parent
                visible: !matches.count
                color: accountList.colors.muted
                horizontalAlignment: Text.AlignHCenter
                text: matches.ordered.length ? qsTr("No matching accounts")
                    : qsTr("No accounts yet")
            }
            delegate: ItemDelegate {
                id: entry
                objectName: "accountTableRow" + index
                required property int index
                required property var modelData
                width: matches.width - 12
                topPadding: 2
                bottomPadding: 2
                height: matches.rowHeight
                onClicked: {
                    matches.currentIndex = index
                    accountList.selected(modelData.source)
                }
                onDoubleClicked: matches.choose(index)
                function showMenu(x, y) {
                    const session = modelData.session
                    emailMenu.clickedAccount = session
                    emailMenu.rows = accountList.marked.has(session) ? accountList.selection : [session]
                    matches.currentIndex = index
                    accountList.selected(modelData.source)
                    emailMenu.popup(entry, x, y)
                }
                TapHandler {
                    acceptedButtons: Qt.RightButton
                    onTapped: point => entry.showMenu(point.position.x, point.position.y)
                }
                Keys.onMenuPressed: entry.showMenu(20, height)
                background: Rectangle {
                    radius: 8
                    color: entry.ListView.isCurrentItem ? accountList.colors.rowSelection :
                        entry.hovered ? accountList.colors.surfaceRaised : "transparent"
                }
                leftPadding: accountList.checkInset
                rightPadding: 10
                contentItem: RowLayout {
                    spacing: accountList.cellGap
                    AppCheckBox {
                        objectName: "accountRowCheck"
                        Layout.minimumWidth: accountList.checkWidth
                        Layout.preferredWidth: accountList.checkWidth
                        Layout.maximumWidth: accountList.checkWidth
                        Accessible.name: entry.modelData.name
                        helpText: accountList.markHelp
                        colors: accountList.colors
                        checked: accountList.marked.has(entry.modelData.session)
                        onToggled: accountList.toggle(entry.modelData.session, checked)
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        Layout.preferredWidth: 1
                        clip: true
                        spacing: 1
                        Label {
                            Layout.fillWidth: true
                            textFormat: Text.PlainText
                            objectName: "cellEmail"
                            text: entry.modelData.name
                            elide: Text.ElideMiddle
                            color: accountList.colors.text
                            font.weight: Font.DemiBold
                        }
                        Label {
                            Layout.fillWidth: true
                            textFormat: Text.PlainText
                            readonly property var account: entry.modelData.session
                            text: !account ? "" : [account.imported && !account.remembered ? qsTranslate("AccountPage", "This session only") : "",
                                   account.message || account.cacheDate].filter(Boolean).join(" / ")
                            ToolTip.visible: cacheHover.hovered && (truncated || entry.modelData.session.cached)
                            ToolTip.text: [text, entry.modelData.session.cacheDetails].filter(Boolean).join("\n")
                                .replace(/&/g, "&amp;").replace(/</g, "&lt;")
                            HoverHandler { id: cacheHover }
                            visible: text.length > 0 && entry.height >= 48
                            elide: Text.ElideRight
                            color: accountList.colors.muted
                            font.pixelSize: 12
                        }
                    }
                    RowLayout {
                        visible: accountList.width > 745
                        objectName: "cellPassword"
                        Layout.leftMargin: accountList.columnGap - accountList.cellGap
                        Layout.minimumWidth: accountList.passwordWidth
                        Layout.preferredWidth: accountList.passwordWidth
                        Layout.maximumWidth: accountList.passwordWidth
                        spacing: 8
                        Label {
                            color: accountList.colors.muted
                            text: entry.modelData.session.imported ? "******" : "—"
                        }
                        AppButton {
                            colors: accountList.colors
                            visible: entry.modelData.session.imported
                            implicitWidth: 32
                            implicitHeight: 30
                            symbol: "eye"
                            Accessible.name: qsTr("Show password")
                            ToolTip.visible: hovered || visualFocus
                            ToolTip.text: Accessible.name
                            objectName: "showAccountPassword"
                            onClicked: passwordDialog.show(entry.modelData.session)
                        }
                        Item { Layout.fillWidth: true }
                    }
                    RowLayout {
                        objectName: "cellStatus"
                        Layout.leftMargin: accountList.columnGap - accountList.cellGap
                        Layout.minimumWidth: accountList.statusWidth
                        Layout.preferredWidth: accountList.statusWidth
                        Layout.maximumWidth: accountList.statusWidth
                        spacing: 6
                        Rectangle {
                            Layout.preferredWidth: 8
                            Layout.preferredHeight: 8
                            radius: 4
                            color: entry.modelData.session.busy ? accountList.colors.upload :
                                entry.modelData.session.signedIn || entry.modelData.session.checkSucceeded ? "#20c765" :
                                entry.modelData.session.checkResult ? accountList.colors.accent : accountList.colors.controlLine
                        }
                        Label {
                            Layout.fillWidth: true
                            color: accountList.colors.muted
                            elide: Text.ElideRight
                            objectName: "connectionStatus"
                            readonly property var sourceAccount: entry.modelData.session
                            readonly property string outcome: sourceAccount ? sourceAccount.checkResult : ""
                            text: !sourceAccount ? "" : sourceAccount.busy ? qsTr("Busy") :
                                sourceAccount.signedIn ? qsTr("Signed in") :
                                outcome ? (sourceAccount.checkSucceeded ? outcome : qsTranslate("mb2::desktop::TransferController", "Failed")) :
                                sourceAccount.cached ? qsTr("Cached") : qsTr("Signed out")
                            ToolTip.visible: statusHover.hovered && (truncated || !!outcome ||
                                (!!sourceAccount && !sourceAccount.signedIn && sourceAccount.cached))
                            ToolTip.text: outcome && sourceAccount && !sourceAccount.checkSucceeded ? outcome :
                                sourceAccount && !sourceAccount.signedIn && sourceAccount.cached ? accountList.cacheHelp : text
                            HoverHandler { id: statusHover }
                        }
                    }
                    Label {
                        visible: accountList.showUsed
                        objectName: "cellSpace"
                        Layout.leftMargin: accountList.columnGap - accountList.cellGap
                        Layout.minimumWidth: accountList.spaceWidth
                        Layout.preferredWidth: accountList.spaceWidth
                        Layout.maximumWidth: accountList.spaceWidth
                        horizontalAlignment: Text.AlignRight
                        elide: Text.ElideRight
                        color: accountList.colors.muted
                        text: accountList.book.formatSize(entry.modelData.session.displayedUsed)
                    }
                    Label {
                        Layout.leftMargin: accountList.columnGap - accountList.cellGap
                        Layout.minimumWidth: accountList.spaceWidth
                        Layout.preferredWidth: accountList.spaceWidth
                        Layout.maximumWidth: accountList.spaceWidth
                        horizontalAlignment: Text.AlignRight
                        elide: Text.ElideRight
                        font.weight: Font.DemiBold
                        color: accountList.colors.text
                        text: accountList.book.formatSize(entry.modelData.session.displayedFree)
                    }
                }
            }
        }

    }
}
