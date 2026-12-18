pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

RowLayout {
    id: options
    required property AppTheme colors
    required property var proxies
    required property var directory
    required property bool busy
    required property bool batchProxy
    required property string prefix
    property int directoryWidth: 0
    required property bool allowProxy
    required property bool crypterOnly
    readonly property bool useProxy: allowProxy && batchProxy
    signal proxyToggled(bool checked)

    Layout.fillWidth: true
    spacing: 6
    AppSwitch {
        id: proxy
        objectName: options.prefix + "SmartProxy"
        colors: options.colors
        visible: options.allowProxy && options.proxies.routingSupported
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        wrapLabel: true
        checked: options.useProxy
        onToggled: options.proxyToggled(checked)
        enabled: !options.busy
        text: options.crypterOnly ? "SmartProxy / MegaCrypter" : qsTr("Use SmartProxy for these downloads")
        helpText: checked && options.proxies.directFirst ?
                     qsTranslate("Main", "Use direct MEGA quota first") :
                     qsTr("Use SmartProxy for file data only.")
    }
    Item { visible: !proxy.visible; Layout.fillWidth: true }
    AppButton {
        objectName: options.prefix + "BatchDirectory"
        colors: options.colors
        enabled: !options.busy
        selected: options.directory.custom
        symbol: "folder"
        text: options.directory.shortName
        font.pixelSize: 14
        implicitHeight: 34
        Layout.minimumWidth: 80
        Layout.preferredWidth: options.directoryWidth
            ? options.directoryWidth - (resetButton.visible ? resetButton.implicitWidth + options.spacing : 0)
            : implicitWidth
        Layout.maximumWidth: Math.max(208, options.directoryWidth)
        Accessible.name: options.directory.title + " / " + options.directory.pathText
        ToolTip.visible: hovered || visualFocus
        ToolTip.text: options.directory.title + "\n" + options.directory.pathText
        onClicked: options.directory.choose()
    }
    AppButton {
        id: resetButton
        objectName: options.prefix + "ResetDirectory"
        colors: options.colors
        enabled: !options.busy
        visible: options.directory.custom
        symbol: "cancel"
        implicitWidth: 34
        implicitHeight: 34
        leftPadding: 0
        rightPadding: 0
        Accessible.name: qsTr("Use default download folder")
        ToolTip.visible: hovered || visualFocus
        ToolTip.text: Accessible.name
        onClicked: options.directory.reset()
    }
}
