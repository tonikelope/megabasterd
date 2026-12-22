pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts

ColumnLayout {
    id: page
    objectName: "smartProxyPage"

    function rating(rank: int, score: int): string {
        if (rank !== 0) return rank === 1 ? "—" : ""
        return "★".repeat(Math.max(1, Math.min(5, Math.ceil(score / 20))))
    }

    required property AppTheme colors
    required property var proxies
    required property var accountBook
    required property var sessions
    required property var preferences
    required property string publicQuotaTime
    readonly property int sourceCount: proxies.sources ? proxies.sources.split("\n").length : 0
    readonly property string unblockHelp: qsTr("Clears the block without changing the test result or MEGA quota.")
    signal requestDefaults()
    Connections {
        target: page.proxies
        function onTestAccountRequired(concurrency, address) {
            accountWarning.address = address
            accountWarning.workers = concurrency
            accountWarning.open()
        }
    }
    Dialog {
        id: accountWarning
        objectName: "proxyAccountWarning"
        property int workers: 1
        property string address: ""
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(540, parent.width - 30)
        modal: true
        focus: true
        padding: 20
        font.family: page.fontFamily
        font.pixelSize: 15
        background: Rectangle { radius: 15; color: page.colors.surface; border.color: page.colors.line }
        contentItem: ColumnLayout {
            spacing: 16
            Label {
                text: "SmartProxy"
                font.pixelSize: 20
                font.bold: true
                color: page.colors.text
            }
            Label {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                wrapMode: Text.Wrap
                color: page.colors.text
                text: qsTr("A reliable test requires at least one MegaDoctor account to create and download a 256-byte test file.")
            }
            GridLayout {
                Layout.fillWidth: true
                columns: width >= dismiss.implicitWidth + proceed.implicitWidth + 12 ? 2 : 1
                AppButton {
                    id: dismiss
                    helpText: qsTr("Cancel") + " / " + qsTr("Test SmartProxy list")
                    Layout.alignment: Qt.AlignRight
                    colors: page.colors
                    text: qsTr("Cancel")
                    onClicked: accountWarning.reject()
                }
                AppButton {
                    id: proceed
                    helpText: qsTranslate("mb2::desktop::ProxyController", "HTTPS only. File download was not tested.")
                    objectName: "proxyHttpsOnly"
                    Layout.alignment: Qt.AlignRight
                    Layout.maximumWidth: accountWarning.availableWidth
                    colors: page.colors
                    primary: true
                    text: qsTr("Continue with HTTPS only")
                    onClicked: {
                        accountWarning.accept()
                        if (accountWarning.address) page.proxies.testProxy(accountWarning.address)
                        else page.proxies.testList(accountWarning.workers)
                    }
                }
            }
        }
    }
    spacing: 12

    Dialog {
        id: setup
        objectName: "proxyOptions"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(760, parent.width - 30)
        padding: 20
        modal: true
        focus: true
        font.family: page.fontFamily
        font.pixelSize: 15
        background: Rectangle { radius: 15; color: page.colors.surface; border.color: page.colors.line }
        property bool editingSources: false
        readonly property bool remote: editingSources || mode.currentIndex === 2
        readonly property bool fileModeSelected: !editingSources && mode.currentIndex === 3
        readonly property bool single: !editingSources && mode.currentIndex === 0
        onAboutToShow: {
            mode.currentIndex = 0
            protocol.currentIndex = 0
            detectProtocol.checked = true
            startupLists.checked = page.proxies.refreshOnStartup
            feeds.loadRows(editingSources ? page.proxies.sources : "")
            invalidSource.visible = false
        }
        onClosed: {
            host.clear()
            port.clear()
            username.clear()
            password.clear()
            addresses.clear()
            feedRows.clear()
        }

        contentItem: ColumnLayout {
            spacing: setup.parent.height < 625 ? 5 : 10
            Label {
                Layout.fillWidth: true
                text: setup.editingSources ? qsTr("Edit remote proxy lists") : qsTr("Add proxies")
                color: page.colors.text
                font.pixelSize: 21
                font.weight: Font.DemiBold
                wrapMode: Text.Wrap
            }
            AppComboBox {
                id: mode
                helpText: model.join("\n")
                objectName: "proxyInputMode"
                visible: !setup.editingSources
                Layout.fillWidth: true
                colors: page.colors
                zoom: 1
                model: [qsTr("Single proxy"), qsTr("Paste proxies"), qsTr("Remote lists"), qsTranslate("Main", "Import TXT…")]
                onActivated: {
                    invalidSource.visible = false
                    password.clear()
                }
            }
            RowLayout {
                visible: !setup.fileModeSelected && !setup.remote
                Layout.fillWidth: true
                AppSwitch {
                    id: detectProtocol
                    objectName: "proxyAutoProtocol"
                    visible: !setup.single
                    colors: page.colors
                    checked: true
                    text: "AUTO"
                    helpText: autoLegend.text
                }
                Label {
                    visible: !setup.single && detectProtocol.checked
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: page.colors.muted
                    id: autoLegend
                    text: "host:port, http:// → HTTP    https:// → HTTPS\nsocks4://, socks4a:// → SOCKS4a\nsocks5://, socks5h://, socks:// → SOCKS5"
                }
                AppComboBox {
                    id: protocol
                    helpText: autoLegend.text
                    visible: setup.single || !detectProtocol.checked
                    objectName: "proxyProtocol"
                    colors: page.colors
                    zoom: 1
                    model: ["HTTP", "HTTPS", "SOCKS5", "SOCKS4a"]
                    readonly property string scheme: ["http", "https", "socks5h", "socks4a"][currentIndex] || ""
                    Layout.preferredWidth: 130
                    onActivated: { password.clear(); invalidSource.visible = false }
                }
                AppTextField {
                    id: host
                    helpText: placeholderText + " (proxy.example.org)"
                    objectName: "proxyHost"
                    visible: setup.single
                    colors: page.colors
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    placeholderText: qsTranslate("Main", "Server / IP")
                }
                AppTextField {
                    id: port
                    helpText: placeholderText + " (1–65535)"
                    objectName: "proxyPort"
                    visible: setup.single
                    colors: page.colors
                    Layout.preferredWidth: 95
                    placeholderText: qsTranslate("Main", "Port")
                    validator: IntValidator { bottom: 1; top: 65535 }
                    maximumLength: 5
                }
                AppButton {
                    objectName: "importProxyList"
                    visible: setup.fileModeSelected
                    Layout.fillWidth: true
                    centerIcon: true
                    colors: page.colors
                    symbol: "document"
                    enabled: page.proxies.canEdit
                    text: qsTranslate("Main", "Import TXT…")
                    helpText: qsTr("Import authorized proxy list") + " (*.txt)"
                    onClicked: importDialog.open()
                }
            }
            RowLayout {
                visible: setup.single
                Layout.fillWidth: true
                AppTextField {
                    id: username
                    helpText: placeholderText + " / " + protocol.currentText
                    colors: page.colors
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    placeholderText: qsTranslate("Main", "User (optional)")
                }
                AppTextField {
                    id: password
                    helpText: placeholderText + " / " + protocol.currentText
                    colors: page.colors
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    visible: protocol.scheme !== "socks4a"
                    echoMode: TextInput.Password
                    placeholderText: qsTranslate("Main", "Password")
                }
            }
            Label {
                visible: !setup.single && !setup.fileModeSelected
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: page.colors.muted
                text: setup.editingSources ? qsTr("Saved HTTP/HTTPS lists, one URL per line. Remove a line to unsubscribe.")
                    : qsTr("New entries only, one per line. Existing proxies and lists are kept.")
            }
            Label {
                id: credentialFormats
                visible: mode.currentIndex === 1 && !setup.remote
                Layout.fillWidth: true
                color: page.colors.muted
                wrapMode: Text.Wrap
                text: "host:port:user:password    /    user:password@host:port    /    host:port@base64user:base64password"
            }
            AppTextScroll {
                objectName: "proxyPasteScroll"
                visible: !setup.single && !setup.remote && !setup.fileModeSelected
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(290, Math.max(65, setup.parent.height - 400))
                AppTextArea {
                    id: addresses
                    HoverHandler { id: pasteHover }
                    ToolTip.visible: pasteHover.hovered
                    ToolTip.delay: 450
                    ToolTip.text: qsTr("New entries only, one per line. Existing proxies and lists are kept.") + "\n" + autoLegend.text
                    objectName: "smartProxySources"
                    colors: page.colors
                    font.pixelSize: 14
                    placeholderText: detectProtocol.checked ? "https://192.0.2.1:443\nsocks5://192.0.2.2:1080\n192.0.2.3:8080:user:password"
                                                          : "192.0.2.1:8080\n192.0.2.2:1080:user:password"
                }
            }
            ListModel { id: feedRows }
            ListView {
                id: feeds
                objectName: "smartProxyFeedUrls"
                visible: setup.remote
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(count * 50, Math.max(50, Math.min(300, setup.parent.height - 400)))
                clip: true
                spacing: 6
                model: feedRows
                boundsBehavior: Flickable.StopAtBounds
                readonly property var schemes: ["", "http", "https", "socks5h", "socks4a"]
                readonly property bool hasInput: count > 1 || (count === 1 && feedRows.get(0).address.trim().length > 0)
                function addRow() {
                    feedRows.append({address: "", typeIndex: 0})
                    currentIndex = count - 1
                    forceLayout()
                    positionViewAtEnd()
                    if (currentItem) currentItem.focusUrl()
                }
                function insertUrls(at, raw, fallback, replace = false) {
                    const lines = raw.split(/\r\n?|\n|\u2028|\u2029/).filter(line => line.trim().length)
                    if (replace && !lines.length) feedRows.setProperty(at, "address", "")
                    for (let i = 0; i < lines.length; ++i) {
                        let address = lines[i].trim().replace(/^#\s*/, "")
                        const prefix = /^(http|https|socks5h|socks4a)\s+(?=https?:\/\/)/i.exec(address)
                        const typeIndex = prefix ? schemes.indexOf(prefix[1].toLowerCase()) : fallback
                        if (prefix) address = address.slice(prefix[0].length)
                        if (replace && i === 0) feedRows.set(at, {address: address, typeIndex: typeIndex})
                        else feedRows.insert(at + i, {address: address, typeIndex: typeIndex})
                    }
                }
                function loadRows(raw) {
                    feedRows.clear()
                    insertUrls(0, raw, 0)
                    if (!feedRows.count) feedRows.append({address: "", typeIndex: 0})
                    currentIndex = 0
                    positionViewAtBeginning()
                }
                function serialize() {
                    const lines = []
                    for (let i = 0; i < feedRows.count; ++i) {
                        const row = feedRows.get(i)
                        const address = row.address.trim()
                        if (!address) continue
                        if (!/^https?:\/\/\S+$/i.test(address)) return null
                        const scheme = schemes[row.typeIndex]
                        lines.push((scheme ? scheme + " " : "") + address)
                    }
                    return lines.join("\n")
                }
                ScrollBar.vertical: ScrollBar {
                    id: feedBar
                    objectName: "proxyFeedScrollBar"
                    policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                }
                delegate: RowLayout {
                    id: sourceRow
                    required property int index
                    required property string address
                    required property int typeIndex
                    width: feeds.width - (feedBar.visible ? feedBar.width + 6 : 0)
                    height: 44
                    spacing: 6
                    function focusUrl() { sourceUrl.forceActiveFocus() }
                    AppComboBox {
                        objectName: "proxyFeedType" + sourceRow.index
                        colors: page.colors
                        zoom: 1
                        Layout.preferredWidth: 130
                        model: ["AUTO", "HTTP", "HTTPS", "SOCKS5", "SOCKS4a"]
                        currentIndex: sourceRow.typeIndex
                        helpText: autoLegend.text
                        Accessible.name: qsTr("Remote lists") + " " + (sourceRow.index + 1) + " / " + currentText
                        onActivated: index => {
                            feedRows.setProperty(sourceRow.index, "typeIndex", index)
                            invalidSource.visible = false
                        }
                    }
                    AppTextField {
                        id: sourceUrl
                        objectName: "proxyFeedUrl" + sourceRow.index
                        colors: page.colors
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        font.pixelSize: 14
                        placeholderText: "https://example.org/proxies.txt"
                        helpText: qsTr("Remote lists") + " / HTTP, HTTPS"
                        text: sourceRow.address
                        onActiveFocusChanged: if (activeFocus) feeds.currentIndex = sourceRow.index
                        onTextEdited: {
                            invalidSource.visible = false
                            const at = sourceRow.index
                            if (/[\r\n\u2028\u2029]/.test(text) || /^#|^(http|https|socks5h|socks4a)\s+https?:\/\//i.test(text)) {
                                const raw = text
                                const fallback = sourceRow.typeIndex
                                feeds.insertUrls(at, raw, fallback, true)
                                if (text !== feedRows.get(at).address) {
                                    text = Qt.binding(() => sourceRow.address)
                                }
                            } else {
                                feedRows.setProperty(at, "address", text)
                            }
                        }
                    }
                    AppButton {
                        objectName: "proxyFeedRemove" + sourceRow.index
                        Layout.preferredWidth: 42
                        colors: page.colors
                        symbol: "clear"
                        centerIcon: true
                        Accessible.name: qsTr("Remove %1").arg(sourceRow.address || String(sourceRow.index + 1))
                        enabled: feeds.count > 1 || sourceRow.address.length > 0
                        onClicked: {
                            invalidSource.visible = false
                            if (feeds.count > 1) feedRows.remove(sourceRow.index)
                            else feeds.loadRows("")
                        }
                    }
                    AppButton {
                        objectName: "proxyFeedAdd" + sourceRow.index
                        enabled: sourceRow.index === feeds.count - 1
                        opacity: enabled ? 1 : 0
                        Layout.preferredWidth: 42
                        colors: page.colors
                        text: "+"
                        font.pixelSize: 22
                        Accessible.name: qsTr("Add proxies") + " / " + qsTr("Remote lists")
                        helpText: Accessible.name
                        onClicked: feeds.addRow()
                    }
                }
            }
            AppSwitch {
                id: startupLists
                helpText: text + "\n" + qsTr("Remote lists") + " (" + page.sourceCount + ")"
                objectName: "refreshProxiesOnStartup"
                visible: setup.remote
                colors: page.colors
                Layout.fillWidth: true
                wrapLabel: true
                text: qsTr("Read remote lists when MegaBasterd2 starts")
            }
            Label {
                id: invalidSource
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                visible: false
                color: page.colors.attention
                text: setup.remote ? qsTranslate("mb2::desktop::ProxyController", "Could not update the proxy lists.") + " / HTTP, HTTPS"
                                   : qsTranslate("Main", "Check the profile, credentials and credential store.")
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                AppButton {
                    colors: page.colors
                    text: qsTr("Cancel")
                    helpText: text + " / " + (setup.editingSources ? editFeeds.text : editLists.text)
                    onClicked: setup.close()
                }
                AppButton {
                    colors: page.colors
                    primary: true
                    enabled: page.proxies.canEdit && (setup.single ? host.text.trim().length > 0 && port.acceptableInput
                        : setup.remote ? setup.editingSources || feeds.hasInput : addresses.text.trim().length > 0)
                    objectName: "saveProxyList"
                    helpText: setup.remote ? text + "\n" + refreshLists.helpText : editLists.helpText
                    visible: !setup.fileModeSelected
                    text: setup.remote ? qsTr("Save and refresh") : qsTranslate("CommonActions", "Save")
                    onClicked: {
                        const sources = setup.remote ? feeds.serialize() : ""
                        const ok = setup.remote ? sources !== null && page.proxies.saveSources(sources, setup.editingSources, startupLists.checked, "auto")
                            : setup.single ? page.proxies.addAddresses(host.text, protocol.scheme, username.text, password.text, Number(port.text))
                            : page.proxies.addAddresses(addresses.text, detectProtocol.checked ? "auto" : protocol.scheme, "", "", 0)
                        if (ok) setup.close()
                        else invalidSource.visible = true
                    }
                }
            }
        }
    }

    readonly property string fontFamily: title.font.family

    Dialog {
        id: advanced
        objectName: "advancedProxyOptions"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(660, parent.width - 30)
        padding: 20
        modal: true
        focus: true
        font.family: page.fontFamily
        font.pixelSize: 15
        background: Rectangle { radius: 15; color: page.colors.surface; border.color: page.colors.line }
        property int proxySlotLimit: 1
        property int retryMinutes: 60
        onAboutToShow: {
            retryMinutes = page.preferences.directRecheckMinutes
            recheck.text = String(retryMinutes)
            autoSlots.checked = page.preferences.autoProxySlots
            proxySlotLimit = page.preferences.proxySlotLimit
            minutes.text = page.proxies.interval.toString()
            seconds.text = page.proxies.timeout.toString()
            cooldown.text = page.proxies.cooldown.toString()
            shuffle.checked = page.proxies.randomOrder
            rotate.checked = page.proxies.rotateAfterSuccess
        }
        contentItem: ColumnLayout {
            spacing: 10
            Label {
                text: qsTr("Advanced settings")
                color: page.colors.text
                font.pixelSize: 21
                font.weight: Font.DemiBold
            }
            ScrollView {
                ScrollBar.vertical.policy: ScrollBar.vertical.size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                Layout.fillWidth: true
                id: advancedScroll
                Layout.preferredHeight: Math.min(fields.implicitHeight, Math.max(100, advanced.parent.height - 185))
                contentWidth: availableWidth
                clip: true
                ColumnLayout {
                    id: fields
                    width: advancedScroll.availableWidth - 14
                    spacing: 10
                    GridLayout {
                        Layout.fillWidth: true
                        columns: 2
                        rowSpacing: 6
                        columnSpacing: 12
                        Layout.maximumWidth: 400
                        Layout.alignment: Qt.AlignLeft
                        Label {
                            Layout.fillWidth: true
                            color: page.colors.text
                            wrapMode: Text.Wrap
                            Layout.minimumWidth: 0
                            text: qsTr("Refresh every (min, 0 to disable)")
                        }
                        AppTextField {
                            id: minutes
                            helpText: qsTr("Refresh every (min, 0 to disable)")
                            objectName: "proxyRefresh"
                            horizontalAlignment: TextInput.AlignRight
                            Layout.preferredWidth: 92
                            Layout.preferredHeight: 34
                            colors: page.colors
                            maximumLength: 4
                            validator: IntValidator { bottom: 0; top: 1440 }
                            Accessible.name: qsTr("Refresh interval")
                        }
                        Label {
                            Layout.fillWidth: true
                            color: page.colors.text
                            wrapMode: Text.Wrap
                            Layout.minimumWidth: 0
                            text: qsTr("Connection timeout (1–120 s)")
                        }
                        AppTextField {
                            id: seconds
                            helpText: qsTr("Connection timeout (1–120 s)")
                            objectName: "proxyTimeout"
                            horizontalAlignment: TextInput.AlignRight
                            Layout.preferredWidth: 92
                            Layout.preferredHeight: 34
                            colors: page.colors
                            maximumLength: 3
                            validator: IntValidator { bottom: 1; top: 120 }
                            Accessible.name: qsTr("Connection timeout")
                        }
                        Label {
                            Layout.fillWidth: true
                            color: page.colors.text
                            wrapMode: Text.Wrap
                            Layout.minimumWidth: 0
                            text: qsTr("Block failed proxies for (1–3600 s)")
                        }
                        AppTextField {
                            id: cooldown
                            helpText: qsTr("Block failed proxies for (1–3600 s)")
                            objectName: "proxyBlock"
                            horizontalAlignment: TextInput.AlignRight
                            Layout.preferredWidth: 92
                            Layout.preferredHeight: 34
                            colors: page.colors
                            maximumLength: 4
                            validator: IntValidator { bottom: 1; top: 3600 }
                            Accessible.name: qsTr("Block duration")
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        visible: page.proxies.directFirst
                        Layout.maximumWidth: 400
                        Layout.alignment: Qt.AlignLeft
                        spacing: 12
                        Label {
                            id: recheckLabel
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            color: page.colors.text
                            wrapMode: Text.Wrap
                            text: qsTr("Time on SmartProxy after the wait (min)")
                        }
                        AppTextField {
                            id: recheck
                            objectName: "directRecheckMinutes"
                            Layout.preferredWidth: 92
                            Layout.preferredHeight: 34
                            colors: page.colors
                            enabled: page.proxies.canEdit
                            horizontalAlignment: TextInput.AlignRight
                            maximumLength: 4
                            validator: IntValidator { bottom: 1; top: 1440 }
                            Accessible.name: recheckLabel.text
                            helpText: recheckHelp.text
                            function applyInterval() {
                                if (acceptableInput) advanced.retryMinutes = Number.fromLocaleString(Qt.locale(), text)
                                text = String(advanced.retryMinutes)
                            }
                            onEditingFinished: applyInterval()
                            onActiveFocusChanged: if (!activeFocus && !acceptableInput) applyInterval()
                        }
                    }
                    Label {
                        id: recheckHelp
                        Layout.fillWidth: true
                        visible: page.proxies.directFirst
                        text: qsTr("After this interval, the next attempt can use the direct connection again. Active transfers keep their route.")
                        color: page.colors.muted
                        font.pixelSize: 13
                        wrapMode: Text.Wrap
                    }
                    AppSwitch {
                        id: shuffle
                        Layout.fillWidth: true
                        wrapLabel: true
                        objectName: "proxyShuffle"
                        helpText: qsTranslate("SettingsHelp", "Break ties between proxies of the same rank at random.")
                        colors: page.colors
                        text: qsTr("Choose randomly among equally ranked proxies")
                    }
                    AppSwitch {
                        id: rotate
                        Layout.fillWidth: true
                        wrapLabel: true
                        objectName: "rotateProxyAfterSuccess"
                        helpText: qsTranslate("SettingsHelp", "Choose a new route after each block downloads successfully.")
                        colors: page.colors
                        text: qsTr("Rotate after each successful block")
                    }
                    AppSwitch {
                        id: autoSlots
                        objectName: "autoProxySlots"
                        colors: page.colors
                        visible: page.proxies.routingSupported
                        Layout.fillWidth: true
                        wrapLabel: true
                        text: qsTranslate("Main", "Adjust SmartProxy slots automatically")
                        helpText: qsTranslate("Main", "SmartProxy can use extra slots within the total download limit.")
                    }

                    SettingStepper {
                        colors: page.colors
                        preferences: advanced
                        visible: page.proxies.routingSupported
                        enabled: autoSlots.checked
                        opacity: enabled ? 1 : 0.6
                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignLeft
                        Layout.leftMargin: 54
                        title: qsTranslate("Main", "Maximum total slots")
                        setting: "proxySlotLimit"
                        maximum: page.preferences.slotMaximum
                    }
                }
            }
            GridLayout {
                Layout.alignment: Qt.AlignHCenter
                Layout.fillWidth: false
                Layout.maximumWidth: Math.min(implicitWidth, advanced.availableWidth)
                columnSpacing: 12
                rowSpacing: 10
                columns: advanced.availableWidth >= resetAdvanced.implicitWidth + confirmButtons.implicitWidth + columnSpacing ? 2 : 1
                AppButton {
                    id: resetAdvanced
                    helpText: qsTr("Advanced settings") + " / " + text + "\n" + qsTr("Refresh interval") + " 60 min, " + qsTr("Connection timeout") + " 15 s, " + qsTr("Block duration") + " 300 s"
                    objectName: "resetAdvancedProxyOptions"
                    Layout.alignment: Qt.AlignHCenter
                    Layout.maximumWidth: advanced.availableWidth
                    colors: page.colors
                    symbol: "retry"
                    text: qsTranslate("Main", "Restore defaults")
                    onClicked: {
                        minutes.text = "60"
                        seconds.text = "15"
                        cooldown.text = "300"
                        advanced.retryMinutes = 60
                        recheck.text = String(advanced.retryMinutes)
                        shuffle.checked = true
                        rotate.checked = false
                        autoSlots.checked = true
                        advanced.proxySlotLimit = 64
                    }
                }
                RowLayout {
                    id: confirmButtons
                    Layout.alignment: Qt.AlignHCenter
                    spacing: 12
                    readonly property real buttonWidth: Math.max(cancelAdvanced.implicitWidth, saveAdvanced.implicitWidth)
                    AppButton {
                        id: cancelAdvanced
                        helpText: text + " / " + qsTr("Advanced settings")
                        objectName: "cancelAdvancedProxyOptions"
                        Layout.preferredWidth: confirmButtons.buttonWidth
                        colors: page.colors
                        text: qsTr("Cancel")
                        onClicked: advanced.close()
                    }
                    AppButton {
                        colors: page.colors
                        primary: true
                        enabled: page.proxies.canEdit && minutes.acceptableInput && seconds.acceptableInput
                                 && cooldown.acceptableInput
                        id: saveAdvanced
                        helpText: text + " / " + qsTr("Advanced settings")
                        Layout.preferredWidth: confirmButtons.buttonWidth
                        objectName: "saveProxyOptions"
                        text: qsTranslate("CommonActions", "Save")
                        onClicked: {
                            recheck.applyInterval()
                            if (!page.proxies.saveAdvanced(Number(minutes.text), Number(seconds.text),
                                    Number(cooldown.text), shuffle.checked, rotate.checked)) return
                            if (page.proxies.directFirst) page.preferences.directRecheckMinutes = advanced.retryMinutes
                            page.preferences.proxySlotLimit = advanced.proxySlotLimit
                            page.preferences.autoProxySlots = autoSlots.checked
                            advanced.close()
                        }
                    }
                }
            }
        }
    }


    FileDialog {
        id: importDialog

        title: qsTr("Import authorized proxy list")
        nameFilters: ["TXT (*.txt)", "* (*)"]
        fileMode: FileDialog.OpenFile
        onAccepted: { setup.close(); page.proxies.importFile(selectedFile) }
    }

    FileDialog {
        id: exportDialog
        title: qsTr("Export proxies")
        fileMode: FileDialog.SaveFile
        defaultSuffix: "txt"
        nameFilters: ["TXT (*.txt)"]
        property string scope: "all"
        function choose(selection) {
            scope = selection
            open()
        }
        onAccepted: {
            if (scope === "all") page.proxies.exportAll(selectedFile)
            else page.proxies.exportWorking(selectedFile)
        }
    }

    GridLayout {
        Layout.fillWidth: true
        readonly property real actionsWidth: restore.implicitWidth + advancedButton.implicitWidth + columnSpacing
        columns: page.width >= title.implicitWidth + actionsWidth + columnSpacing ? 3 :
                 page.width >= actionsWidth ? 2 : 1
        columnSpacing: 12
        rowSpacing: 8
        SectionTitle {
            proxyScope: 16
            symbol: "network"
            id: title
            Layout.columnSpan: parent.columns === 2 ? 2 : 1
            Layout.fillWidth: true
            text: qsTr("SmartProxy")
            color: page.colors.text
        }
        AppButton {
            id: restore
            helpText: qsTr("SmartProxy") + " / " + text
            objectName: "restoreProxyDefaults"
            colors: page.colors
            enabled: page.proxies.canEdit
            Layout.maximumWidth: page.width
            Layout.alignment: parent.columns === 1 ? Qt.AlignLeft : Qt.AlignRight
            symbol: "retry"
            text: qsTranslate("Main", "Restore defaults")
            onClicked: page.requestDefaults()
        }
        AppButton {
            id: advancedButton
            helpText: qsTr("Connection timeout") + " / " + qsTr("Block duration") + " / " + qsTr("Refresh interval")
            Layout.alignment: parent.columns === 3 ? Qt.AlignRight : Qt.AlignLeft
            objectName: "advancedProxySettings"
            Layout.maximumWidth: page.width
            centerIcon: true
            colors: page.colors
            symbol: "settings"
            text: qsTr("Advanced settings")
            enabled: page.proxies.canEdit
            onClicked: advanced.open()
        }
    }

    GridLayout {
        objectName: "proxyColumns"
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        Layout.maximumWidth: page.colors.settingsWidth
        Layout.alignment: Qt.AlignHCenter
        columns: page.width >= 1000 && page.publicQuotaTime.length > 0 ? 2 : 1
        columnSpacing: page.colors.settingsGap
        rowSpacing: 12
        GridLayout {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Layout.preferredWidth: 1
            Layout.alignment: Qt.AlignTop
            columns: !page.publicQuotaTime.length && page.width >= 1000 ? 2 : 1
            columnSpacing: page.colors.settingsGap
            uniformCellWidths: true
            rowSpacing: 8
            AppSwitch {
                objectName: "requireSmartProxy"
                helpText: qsTranslate("SettingsHelp", "Use the configured SmartProxy rules by default for new downloads.")
                colors: page.colors
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                wrapLabel: true
                visible: page.proxies.routingSupported
                text: qsTranslate("Main", "Enable SmartProxy")
                enabled: page.proxies.canEdit
                checked: page.proxies.requiredByDefault
                onToggled: {
                    if (!page.proxies.setRequiredByDefault(checked))
                        checked = Qt.binding(() => page.proxies.requiredByDefault)
                }
            }
            AppSwitch {
                objectName: "directFirst"
                helpText: qsTranslate("SettingsHelp", "Use your direct MEGA quota before switching to SmartProxy.")
                colors: page.colors
                visible: page.proxies.routingSupported
                Layout.fillWidth: true
                wrapLabel: true
                enabled: page.proxies.canEdit
                text: qsTranslate("Main", "Use direct MEGA quota first")
                checked: page.proxies.directFirst
                onToggled: {
                    if (!page.proxies.setDirectFirst(checked))
                        checked = Qt.binding(() => page.proxies.directFirst)
                }
            }

        }
        Rectangle {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Layout.preferredWidth: 1
            Layout.alignment: Qt.AlignTop
            implicitHeight: recovery.implicitHeight + 24
            visible: page.proxies.routingSupported && page.publicQuotaTime.length > 0
            color: page.colors.surface
            border.color: page.colors.line
            radius: 11
            ColumnLayout {
                id: recovery
                width: parent.width - 28
                x: 14
                y: 12
                spacing: 6
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    AppIcon {
                        symbol: "history"
                        ink: page.publicQuotaTime.length > 0 ? page.colors.attention : page.colors.muted
                    }
                    Label {
                        Layout.fillWidth: true
                        color: page.colors.text
                        text: qsTr("Quota recovery")
                        font.weight: Font.DemiBold
                        wrapMode: Text.Wrap
                    }
                }
                Label {
                    objectName: "proxyQuotaNotice"
                    Layout.fillWidth: true
                    visible: page.publicQuotaTime.length > 0
                    color: page.colors.attention
                    wrapMode: Text.Wrap
                    text: visible ? qsTranslate("mb2::desktop::TransferController", "Direct MEGA download quota reached. Retry at %1.")
                        .arg(page.publicQuotaTime) : ""
                }

            }
        }

    }

    Label {
        Layout.fillWidth: true
        Layout.maximumWidth: page.colors.settingsWidth
        Layout.alignment: Qt.AlignHCenter
        text: page.proxies.routingSupported ?
                  qsTr("Select SmartProxy when adding a public file download. HTTP CONNECT, HTTPS CONNECT, SOCKS4/4a and SOCKS5 with remote DNS are eligible.") :
                  qsTr("This build uses the default MEGA connection for transfers.")
        wrapMode: Text.Wrap
        color: page.colors.muted
    }

    GridLayout {
        id: proxyTools
        Layout.fillHeight: false
        Layout.maximumHeight: implicitHeight
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        columnSpacing: 16
        rowSpacing: 10
        columns: page.width >= actions.buttonWidth + testPanel.preferred + columnSpacing ? 2 : 1

        GridLayout {
            id: actions
            Layout.fillHeight: proxyTools.columns === 2
            Layout.fillWidth: true
            Layout.preferredWidth: available
            Layout.minimumWidth: 0
            Layout.alignment: Qt.AlignTop
            readonly property real buttonWidth: Math.max(editLists.implicitWidth, exportButton.implicitWidth,
                exportVerified.implicitWidth, editFeeds.implicitWidth, resetRanking.implicitWidth,
                removeAll.implicitWidth) + 6
            readonly property real available: page.width - (proxyTools.columns === 2 ? testPanel.preferred + proxyTools.columnSpacing : 0)
            columns: available >= 2 * buttonWidth + columnSpacing ? 2 : 1
            uniformCellWidths: true
            columnSpacing: 8
            rowSpacing: 8

            AppButton {
                id: editLists
                Layout.fillHeight: proxyTools.columns === 2
                Layout.fillWidth: true
                centerIcon: true
                Layout.minimumWidth: Math.min(page.width, implicitWidth + 6)
                Layout.maximumWidth: page.width
                objectName: "editProxyLists"
                helpText: qsTr("New entries only, one per line. Existing proxies and lists are kept.").replace(/\. /g, ".\n")
                colors: page.colors
                enabled: page.proxies.canEdit
                text: qsTr("Add proxies")
                onClicked: { setup.editingSources = false; setup.open() }
            }
            AppButton {
                id: exportButton
                Layout.fillHeight: proxyTools.columns === 2
                Layout.fillWidth: true
                centerIcon: true
                objectName: "exportAllProxies"
                helpText: qsTr("Exports all proxies, including blocked and untested ones, without credentials.")
                Layout.minimumWidth: Math.min(page.width, implicitWidth + 6)
                Layout.maximumWidth: page.width
                symbol: "upload"
                colors: page.colors
                enabled: entries.count > 0 && page.proxies.canExport
                text: qsTr("Export all proxies")
                onClicked: exportDialog.choose("all")
            }
            AppButton {
                id: editFeeds
                Layout.fillHeight: proxyTools.columns === 2
                helpText: qsTr("Saved HTTP/HTTPS lists, one URL per line. Remove a line to unsubscribe.")
                objectName: "editProxySources"
                Layout.fillWidth: true
                centerIcon: true
                Layout.minimumWidth: Math.min(page.width, implicitWidth + 6)
                Layout.maximumWidth: page.width
                colors: page.colors
                enabled: page.proxies.canEdit
                text: qsTr("Edit remote proxy lists")
                onClicked: { setup.editingSources = true; setup.open() }
            }
            AppButton {
                id: exportVerified
                Layout.fillHeight: proxyTools.columns === 2
                objectName: "exportWorking"
                Layout.fillWidth: true
                Layout.minimumWidth: Math.min(page.width, implicitWidth + 6)
                Layout.maximumWidth: page.width
                colors: page.colors
                centerIcon: true
                symbol: "upload"
                text: qsTr("Export working proxies") + " (" + page.proxies.verifiedCount + ")"
                helpText: qsTr("Export working proxies without credentials.")
                enabled: page.proxies.verifiedCount > 0 && page.proxies.canExport
                onClicked: exportDialog.choose("working")
            }
            AppButton {
                id: resetRanking
                Layout.fillHeight: proxyTools.columns === 2
                helpText: qsTr("Clear saved scores and statistics? The proxy list, active downloads and temporary blocks will be kept.")
                objectName: "resetProxyRanking"
                Layout.fillWidth: true
                Layout.minimumWidth: Math.min(page.width, implicitWidth + 6)
                Layout.maximumWidth: page.width
                centerIcon: true
                colors: page.colors
                symbol: "retry"
                text: qsTr("Reset ranking")
                enabled: page.proxies.canEdit && entries.count > 0
                onClicked: confirmClear.confirm(true)
            }
            AppButton {
                id: removeAll
                Layout.fillHeight: proxyTools.columns === 2
                helpText: qsTr("Saved sources will refill the list on refresh.")
                Layout.fillWidth: true
                centerIcon: true
                objectName: "removeAllProxies"
                colors: page.colors
                symbol: "clear"
                text: qsTr("Remove all proxies")
                Layout.minimumWidth: Math.min(page.width, implicitWidth + 6)
                Layout.maximumWidth: page.width
                enabled: page.proxies.canEdit && entries.count > 0
                onClicked: confirmClear.confirm(false)
            }
        }

        Pane {
            id: testPanel
            Layout.fillHeight: proxyTools.columns === 2
            objectName: "proxyTestPanel"
            readonly property real preferred: Math.max(320, runTest.implicitWidth + 36)
            Layout.alignment: Qt.AlignTop | Qt.AlignRight
            Layout.minimumWidth: proxyTools.columns === 2 ? preferred : 0
            Layout.fillWidth: true
            Layout.preferredWidth: preferred
            Layout.maximumWidth: proxyTools.columns === 2 ? preferred : page.width
            padding: 8
            background: Rectangle { radius: 13; color: page.colors.surface; border.color: page.colors.line }
            contentItem: ColumnLayout {
                spacing: 6
                RowLayout {
                    Layout.fillWidth: true
                    Label {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        wrapMode: Text.Wrap
                        text: qsTr("Parallel tests (1–100)")
                        color: page.colors.text
                    }
                    AppTextField {
                        id: parallelTests
                        Layout.preferredHeight: 34
                        colors: page.colors
                        enabled: !page.proxies.busy
                        text: String(page.proxies.testConcurrency)
                        Layout.preferredWidth: 72
                        maximumLength: 3
                        validator: IntValidator { bottom: 1; top: 100 }
                        helpText: qsTr("Parallel tests (1–100)") + "\n" + qsTr("Connection timeout") + " " + page.proxies.timeout + " s"
                        Accessible.name: helpText
                    }
                }
                AppSwitch {
                    objectName: "testBlockedProxies"
                    verticalPadding: 0
                    colors: page.colors
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    wrapLabel: true
                    enabled: page.proxies.canEdit
                    text: qsTr("Test blocked proxies") + " (" + page.proxies.blockedCount + ")"
                    helpText: qsTr("Retries blocked proxies except during quota waits. A successful test unblocks the proxy.")
                    checked: page.proxies.testBlocked
                    onToggled: {
                        if (!page.proxies.setTestBlocked(checked))
                            checked = Qt.binding(() => page.proxies.testBlocked)
                    }
                }
                AppSwitch {
                    objectName: "blockFailedTests"
                    verticalPadding: 0
                    colors: page.colors
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    wrapLabel: true
                    enabled: page.proxies.canEdit
                    text: qsTr("Block proxies that fail the test")
                    helpText: qsTr("Permanent until unblocked, removed or successfully retested.")
                    checked: page.proxies.blockFailedTests
                    onToggled: {
                        if (!page.proxies.setBlockFailedTests(checked))
                            checked = Qt.binding(() => page.proxies.blockFailedTests)
                    }
                }
                AppButton {
                    id: runTest
                    Layout.preferredHeight: 36
                    objectName: "testProxyList"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    colors: page.colors
                    primary: true
                    enabled: page.proxies.testing ? !page.proxies.cancellingTest
                                                  : page.proxies.canEdit && entries.count > 0 && parallelTests.acceptableInput
                    text: page.proxies.cancellingTest ? qsTr("CANCELLING...") : page.proxies.testing ? qsTr("Cancel") : "TEST"
                    helpText: page.proxies.testing ? qsTr("Stops pending tests and keeps completed results.") : qsTr("Test SmartProxy list") + "\n"
                        + qsTr("Each test creates and removes a public 256-byte file through MegaDoctor.")
                        + "\nsmart_proxy_test_do_not_remove_<UUID>"
                    onClicked: page.proxies.testing ? page.proxies.cancelTest() : page.proxies.testList(Number(parallelTests.text), page.accountBook, page.sessions)
                }
            }
        }
    }

    Label {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        visible: text.length > 0
        wrapMode: Text.Wrap
        text: page.proxies.testSummary
        color: page.colors.muted
    }

    GridLayout {
        Layout.fillWidth: true
        columns: page.width >= unblock.implicitWidth + refreshLists.implicitWidth + 210 ? 3 : 1
        Label {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            text: qsTr("Working proxies") + " " + page.proxies.verifiedCount + " / " + entries.count
                + (page.proxies.routedCount ? "   /   " + qsTr("Routing") + " " + page.proxies.routedCount : "")
            wrapMode: Text.Wrap
            color: page.colors.muted
        }
        AppButton {
            id: unblock
            objectName: "unblockAllProxies"
            colors: page.colors
            text: qsTr("Unblock proxies") + " (" + page.proxies.totalBlocked + ")"
            enabled: page.proxies.canEdit && page.proxies.totalBlocked > 0
            helpText: qsTr("Unblock all proxies?") + "\n" + page.unblockHelp
            onClicked: confirmClear.confirm(false, true)
        }
        AppButton {
            id: refreshLists
            objectName: "refreshProxySources"
            symbol: "retry"
            colors: page.colors
            text: qsTr("Refresh proxies") + " (" + page.sourceCount + ")"
            helpText: qsTranslate("SettingsHelp", "Reload saved SmartProxy sources now.")
            enabled: page.proxies.canEdit && page.sourceCount > 0
            onClicked: page.proxies.refresh(true)
        }
    }

    Dialog {
        id: confirmClear
        property bool rankingOnly: false
        property bool unlocking: false
        function confirm(ranking, allBlocked) {
            unlocking = !!allBlocked
            rankingOnly = ranking
            open()
        }
        objectName: "confirmClearProxies"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(480, parent.width - 30)
        padding: 20
        modal: true
        focus: true
        background: Rectangle { radius: 15; color: page.colors.surface; border.color: page.colors.line }
        contentItem: ColumnLayout {
            spacing: 14
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: confirmClear.unlocking ? qsTr("Unblock all proxies?") + " (" + page.proxies.totalBlocked + ")"
                    : (confirmClear.rankingOnly ? resetRanking.text : removeAll.text) + " (" + entries.count + ")"
                font.weight: Font.DemiBold
                font.pixelSize: 18
                color: page.colors.text
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: confirmClear.unlocking ? page.unblockHelp : confirmClear.rankingOnly
                    ? qsTr("Clear saved scores and statistics? The proxy list, active downloads and temporary blocks will be kept.")
                    : qsTr("Saved sources will refill the list on refresh.")
                color: page.colors.muted
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                AppButton { colors: page.colors; text: qsTr("Cancel"); helpText: text + " / " + (confirmClear.unlocking ? unblock.text : confirmClear.rankingOnly ? resetRanking.text : removeAll.text); onClicked: confirmClear.reject() }
                AppButton {
                    colors: page.colors
                    primary: true
                    text: confirmClear.unlocking ? qsTr("Unblock") : confirmClear.rankingOnly ? resetRanking.text : qsTr("Remove")
                    helpText: confirmClear.unlocking ? unblock.helpText : confirmClear.rankingOnly ? resetRanking.helpText : removeAll.helpText
                    enabled: page.proxies.canEdit && (confirmClear.unlocking ? page.proxies.totalBlocked > 0 : entries.count > 0)
                    onClicked: confirmClear.accept()
                }
            }
        }
        onAccepted: {
            if (unlocking) page.proxies.unblockAll()
            else if (rankingOnly) page.proxies.resetRanking()
            else page.proxies.removeAll()
        }
    }

    Label {
        Layout.fillWidth: true
        visible: text.length > 0
        text: page.proxies.message
        wrapMode: Text.Wrap
        color: page.colors.muted
    }

    Label {
        objectName: "proxyTestInProgress"
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        visible: page.proxies.testing
        text: qsTr("TEST IN PROGRESS (see the debug log for more detailed results)")
        textFormat: Text.PlainText
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        font.weight: Font.DemiBold
        color: "#ffda52"
        padding: 6
        background: Rectangle {
            visible: !page.colors.dark
            radius: 8
            color: "#29271c"
        }
    }

    Rectangle {
        objectName: "proxyTableFrame"
        Layout.fillWidth: true
        Layout.fillHeight: true
        Layout.minimumHeight: 140
        Layout.preferredHeight: 230
        color: page.colors.surface
        radius: 13
        border.color: page.colors.line

        ListView {
            id: entries
            reuseItems: true

            anchors.fill: parent
            anchors.margins: 12
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            model: page.proxies.displayList
            ScrollBar.vertical: ScrollBar { policy: size < 1 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }

            delegate: GridLayout {
                id: row
                readonly property real buttonWidth: Math.max(128, unlockAction.implicitWidth, removeAction.implicitWidth,
                    Math.ceil(testCaption.advanceWidth) + 60, Math.ceil(cancelCaption.advanceWidth) + 60)
                readonly property bool compact: width < buttonWidth * 3 + 480
                readonly property bool stacked: width < buttonWidth * 3 + 16
                columns: compact ? 2 : 3
                columnSpacing: 12
                rowSpacing: 6
                TextMetrics { id: testCaption; font: testAction.font; text: qsTranslate("AutomationPage", "Test") }
                TextMetrics { id: cancelCaption; font: testAction.font; text: qsTr("Cancel") }

                component ProxyAction: AppButton {
                    property string pressedAddress
                    onPressed: pressedAddress = row.proxyAddress
                    colors: page.colors
                    enabled: page.proxies.canEdit
                    font.pixelSize: 14
                    centerIcon: true
                    Layout.minimumWidth: row.buttonWidth
                    Layout.maximumWidth: row.buttonWidth
                    Layout.preferredHeight: 40
                    Accessible.name: text + " " + row.proxyAddress
                }

                required property int index
                required property string proxyAddress
                required property string credentialState
                required property int testNumber
                required property string testResult
                required property double lastCheckedMs
                required property string routeHealth
                required property int routeRank
                required property int routeScore
                required property bool quotaBlocked
                required property bool permanentBlock
                required property double blockedUntil
                property double now: Date.now()
                readonly property int secondsLeft: Math.max(0, Math.ceil((blockedUntil - now) / 1000))
                readonly property color stateColor: testResult.startsWith("✗") ? page.colors.accent :
                                                   quotaBlocked && secondsLeft ? "#f5b942" : routeRank === 0 ? page.colors.success :
                                                   routeRank === 2 ? page.colors.accent : page.colors.muted
                property bool pooled: false
                ListView.onPooled: pooled = true
                ListView.onReused: { pooled = false; now = Date.now() }
                onBlockedUntilChanged: now = Date.now()
                Timer {
                    interval: 1000
                    repeat: true
                    running: !row.pooled && row.visible && row.secondsLeft > 0
                    onTriggered: row.now = Date.now()
                }
                width: entries.width - 12
                height: 110 + (compact ? actionsForRow.implicitHeight + rowSpacing : 0)

                ColumnLayout {
                    Layout.preferredWidth: 80
                    spacing: 3
                    AppIcon {
                        Layout.alignment: Qt.AlignHCenter
                        visible: row.routeRank !== 1
                        symbol: "thumb"
                        rotation: row.routeRank === 2 ? 180 : 0
                        ink: row.stateColor
                    }
                    Label {
                        Layout.alignment: Qt.AlignHCenter
                        text: page.rating(row.routeRank, row.routeScore)
                        HoverHandler { id: ratingHover }
                        ToolTip.delay: 450
                        ToolTip.visible: ratingHover.hovered
                        ToolTip.text: qsTr("Stars reflect reliability and recent speed. A dash means untested.")
                        visible: text.length > 0
                        color: row.routeRank === 0 ? (page.colors.dark ? "#ffce54" : "#966300") : row.stateColor
                        font.pixelSize: 15
                    }
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    spacing: 2

                    Label {
                        Layout.fillWidth: true
                        text: "#" + row.testNumber + "  " + row.proxyAddress
                        HoverHandler { id: addressHover }
                        ToolTip.delay: 450
                        ToolTip.visible: addressHover.hovered
                        ToolTip.text: row.proxyAddress
                        textFormat: Text.PlainText
                        elide: Text.ElideRight
                        color: row.routeRank === 1 ? page.colors.text : row.stateColor
                        font.weight: row.routeRank === 1 ? Font.Normal : Font.Bold
                    }

                    Label {
                        Layout.fillWidth: true
                        text: (row.testResult ? row.testResult + "   /   " : "") + (row.quotaBlocked && row.secondsLeft ? qsTr("Quota (HTTP 509)") + "  " : "") +
                            row.routeHealth
                        textFormat: Text.PlainText
                        font.pixelSize: 13
                        elide: Text.ElideRight
                        color: row.testResult.startsWith("✗") && !row.quotaBlocked ? page.colors.accent : row.stateColor
                        HoverHandler { id: metricsHover }
                        ToolTip.visible: metricsHover.hovered
                        ToolTip.delay: 450
                        ToolTip.text: text
                    }
                    Label {
                        id: checkedLabel
                        objectName: "proxyLastChecked"
                        readonly property string stamp: row.lastCheckedMs > 0
                            ? Qt.formatDateTime(new Date(row.lastCheckedMs), "dd/MM/yyyy HH:mm:ss") : "—"
                        readonly property string fullText: qsTr("Last checked") + "  " + stamp
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: width >= timeWidth.advanceWidth ? fullText : stamp
                        color: page.colors.muted
                        font.pixelSize: 13
                        elide: Text.ElideRight
                        Accessible.name: fullText
                        TextMetrics { id: timeWidth; text: checkedLabel.fullText; font: checkedLabel.font }
                        HoverHandler { id: timeHover }
                        ToolTip.delay: 450
                        ToolTip.visible: timeHover.hovered
                        ToolTip.text: fullText
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        spacing: 8
                        Label {
                            objectName: "proxyBlockBadge"
                            HoverHandler { id: badgeHover }
                            ToolTip.delay: 450
                            ToolTip.visible: badgeHover.hovered
                            ToolTip.text: row.permanentBlock ? qsTr("Permanent until unblocked, removed or successfully retested.")
                                : qsTr("Blocked") + " (mm:ss)\n" + page.unblockHelp
                            visible: row.permanentBlock || row.secondsLeft > 0
                            text: row.permanentBlock ? qsTr("Permanently blocked") :
                                  qsTr("Blocked") + "  " + Math.floor(row.secondsLeft / 60) + ":" +
                                  String(row.secondsLeft % 60).padStart(2, "0")
                            horizontalAlignment: Text.AlignHCenter
                            font.pixelSize: 13
                            font.weight: Font.Bold
                            color: row.permanentBlock ? "#ffffff" : "#302100"
                            leftPadding: 10
                            rightPadding: 10
                            topPadding: 3
                            bottomPadding: 3
                            background: Rectangle {
                                radius: height / 2
                                color: row.permanentBlock ? "#ae213b" : "#ffd253"
                            }
                        }
                        Label {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: row.credentialState
                            elide: Text.ElideRight
                            color: page.colors.muted
                            font.pixelSize: 12
                        }
                    }
                }

                GridLayout {
                    id: actionsForRow
                    Layout.columnSpan: row.compact ? 2 : 1
                    Layout.alignment: Qt.AlignRight | Qt.AlignVCenter
                    columns: row.stacked ? 1 : 3
                    columnSpacing: 8
                    rowSpacing: 6
                    uniformCellWidths: true

                    ProxyAction {
                        id: unlockAction
                        objectName: "unblockProxy"
                        visible: row.permanentBlock || row.secondsLeft > 0
                        symbol: "unlock"
                        text: qsTr("Unblock")
                        helpText: Accessible.name + "\n" + page.unblockHelp
                        onClicked: page.proxies.unblockDisplayed(row.index, pressedAddress)
                    }
                    ProxyAction {
                        id: testAction
                        objectName: "testOneProxy"
                        readonly property bool active: page.proxies.testingNumber === row.testNumber
                        enabled: active ? !page.proxies.cancellingTest : page.proxies.canEdit
                        symbol: active ? "cancel" : "play"
                        text: active ? qsTr("Cancel") : qsTranslate("AutomationPage", "Test")
                        primary: active
                        helpText: active ? runTest.helpText : Accessible.name + "\n" +
                                  qsTr("Tests only this proxy. A successful test clears its block.")
                        onClicked: {
                            if (pressedAddress !== row.proxyAddress) return
                            if (active) page.proxies.cancelTest()
                            else page.proxies.testProxy(pressedAddress, page.accountBook, page.sessions)
                        }
                    }
                    ProxyAction {
                        id: removeAction
                        objectName: "removeOneProxy"
                        symbol: "clear"
                        text: qsTr("Remove")
                        Accessible.name: qsTr("Remove %1").arg(row.proxyAddress)
                        helpText: Accessible.name + "\n" + qsTr("Removes the proxy and its block. Remote lists will skip it.")
                        onClicked: if (pressedAddress === row.proxyAddress) page.proxies.removeDisplayed(row.index)
                    }
                }
                Rectangle {
                    Layout.columnSpan: row.columns
                    Layout.fillWidth: true
                    implicitHeight: 1
                    color: page.colors.line
                }
            }
        }

        Label {
            anchors.centerIn: parent
            visible: entries.count === 0
            text: page.proxies.busy ? qsTr("Loading proxy catalog…") : qsTr("No proxies saved")
            color: page.colors.muted
        }
    }
}
