import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl as ControlsImpl

Label {
    id: heading
    required property string symbol
    readonly property bool doctor: symbol === "doctor"
    readonly property int side: Math.round(font.pixelSize)
    leftPadding: (doctor ? Math.round(side * 1.32) : side) + Math.round(side * 0.4)
    verticalAlignment: Text.AlignVCenter
    font.weight: Font.DemiBold
    font.pixelSize: 28
    elide: Text.ElideRight
    Accessible.role: Accessible.Heading
    AppIcon {
        visible: !heading.doctor
        anchors.verticalCenter: parent.verticalCenter
        x: (heading.side - width) / 2
        scale: heading.side / 20
        symbol: heading.doctor ? "accounts" : heading.symbol
        ink: heading.color
    }
    ControlsImpl.IconImage {
        objectName: heading.doctor ? "doctorTitleIcon" : ""
        color: heading.color
        visible: heading.doctor
        anchors.verticalCenter: parent.verticalCenter
        width: Math.round(heading.side * 1.32)
        height: Math.round(heading.side * 1.1)
        source: heading.doctor ? "assets/megadoctor-frame.png" : ""
        sourceClipRect: Qt.rect(95, 13, 163, 134)
        mipmap: true
        fillMode: Image.PreserveAspectFit
        Accessible.ignored: true
    }
}
