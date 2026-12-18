pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Shapes

Item {
    id: title
    required property AppTheme colors
    required property string fileName
    required property int origin
    readonly property bool crypter: origin === 2
    readonly property string provider: crypter ? "MegaCrypter" : origin > 0 ? "MEGA" : ""
    readonly property int gap: brand.active ? 10 : 0
    readonly property int logoWidth: crypter ? 120 : 36
    Layout.fillWidth: true
    Layout.minimumWidth: 10
    implicitWidth: name.implicitWidth + (brand.active ? gap + logoWidth : 0)
    implicitHeight: Math.max(name.implicitHeight, brand.height)

    Label {
        id: name
        objectName: "transferFileName"
        anchors.verticalCenter: parent.verticalCenter
        width: Math.min(implicitWidth, Math.max(0, title.width - brand.width - title.gap))
        text: title.fileName
        textFormat: Text.PlainText
        elide: Text.ElideMiddle
        font.pixelSize: 15
        font.weight: Font.DemiBold
        color: title.colors.text
        ToolTip.visible: truncated && nameHover.hovered
        ToolTip.text: text
        HoverHandler { id: nameHover }
    }
    Loader {
        id: brand
        objectName: "transferProvider"
        anchors.verticalCenter: parent.verticalCenter
        x: name.width + title.gap
        active: title.provider.length > 0
        visible: active
        width: active ? Math.min(title.logoWidth, Math.max(0, Math.floor(title.width * 0.48))) : 0
        height: active ? Math.round(width * 36 / title.logoWidth) : 0
        sourceComponent: title.crypter ? crypterMark : megaMark
        Accessible.role: Accessible.Graphic
        Accessible.name: title.provider
        ToolTip.visible: hover.hovered
        ToolTip.text: title.provider
        HoverHandler { id: hover }
    }
    Component {
        id: crypterMark
        Rectangle {
            radius: 7
            color: "#182026"
            Image {
                anchors.centerIn: parent
                width: Math.round(parent.width * 0.9)
                height: Math.round(parent.height * 0.8)
                source: "assets/about/mega_crypter.png"
                sourceClipRect: Qt.rect(0, 19, 215, 54)
                fillMode: Image.PreserveAspectFit
                mipmap: true
            }
        }
    }
    Component {
        id: megaMark
        Rectangle {
            radius: width / 2
            color: "#d9272e"
            Shape {
                anchors.centerIn: parent
                width: 36
                height: 36
                scale: parent.width / width
                layer.enabled: GraphicsInfo.api === GraphicsInfo.Software
                ShapePath {
                    strokeColor: "#ffffff"
                    strokeWidth: 3.6
                    joinStyle: ShapePath.RoundJoin
                    capStyle: ShapePath.FlatCap
                    fillColor: "transparent"
                    PathSvg { path: "M8 26V11L18 21 28 11V26" }
                }
            }
        }
    }
}
