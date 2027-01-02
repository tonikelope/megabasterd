import QtQuick
import QtQuick.Shapes

Item {
    id: frame
    required property string symbol
    required property color ink
    implicitWidth: 20
    implicitHeight: 20
    Accessible.ignored: true
    Shape {
        id: icon
        anchors.centerIn: parent
        width: 20
        height: 20
        scale: Math.min(frame.width, frame.height) / 20
        readonly property string symbol: frame.symbol
        readonly property color ink: frame.ink
        // Antialias thin strokes locally, without multisampling the whole window.
        // Qt 6.5 has no preferredRendererType. Keep the software fallback below.
        Component.onCompleted: {
            if (GraphicsInfo.api !== GraphicsInfo.Software && "preferredRendererType" in icon)
                icon.preferredRendererType = Shape.CurveRenderer
        }
        // The software Shape renderer can paint pooled delegates outside the clip
        // when a list scrolls. Composite only clipped icons on that backend.
        layer.enabled: {
            if (GraphicsInfo.api !== GraphicsInfo.Software) return false
            for (let item = parent; item; item = item.parent)
                if (item.clip) return true
            return false
        }
        ShapePath {
            strokeColor: icon.ink
            strokeWidth: 1.7
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            fillColor: "transparent"
            PathSvg {
                path: {
                    switch (icon.symbol) {
                    case "transfers": return "M5 3V17 M1.5 13.5L5 17 8.5 13.5 M15 17V3 M11.5 6.5L15 3 18.5 6.5"
                    case "history": return "M2 4V9H7 M2.5 9A7.6 7.6 0 1 1 4.5 15.3 M10 6V10L13 12"
                    case "eye": return "M1 10Q10 -3 19 10Q10 23 1 10 M13 10A3 3 0 1 1 7 10A3 3 0 1 1 13 10"
                    case "merge": return "M2 3H7V7 M18 3H13V7 M2 3L10 11 18 3 M10 11V18 M6 14L10 18 14 14"
                    case "scissors": return "M8 5A3 3 0 1 1 2 5A3 3 0 1 1 8 5 M8 15A3 3 0 1 1 2 15A3 3 0 1 1 8 15 M7.5 6.7L18 17 M7.5 13.3L18 3"
                    case "backup": return "M3 2H14L18 6V18H3Z M7 2V8H14V2 M6 18V12H15V18 M11 4V6"
                    case "undo": return "M7 3L2 8 7 13 M2 8H12Q18 8 18 14V17"
                    case "redo": return "M13 3L18 8 13 13 M18 8H8Q2 8 2 14V17"
                    case "paste": return "M7 4H4V18H16V4H13 M7 2H13V6H7Z M7 10H13 M7 14H11"
                    case "mail": return "M2 4H18V16H2Z M2 5L10 11 18 5"
                    case "rename": return "M3 13L14 2 18 6 7 17 2 18Z M11 5L15 9 M11 18H18"
                    case "move": return "M8 3H3V17H8 M7 10H18 M13 5L18 10 13 15"
                    case "unlink": return "M2 2L18 18 M9 5L11 3Q14 0 17 3Q20 6 17 9L15 11 M5 9L3 11Q0 14 3 17Q6 20 9 17L11 15"
                    case "path": return "M2 2H8V8H2Z M12 12H18V18H12Z M5 8V15H12"
                    case "hash": return "M8 2L5 18 M15 2L12 18 M3 7H18 M2 13H17"
                    case "copy": return "M7 7H17V18H7Z M3 13V3H13"
                    case "accounts": return "M13 6A3 3 0 1 1 7 6A3 3 0 1 1 13 6 M3.5 17C3.5 10 16.5 10 16.5 17"
                    case "folder-add": return "M2 5Q2 3.5 4 3.5H8L10 6H16Q18 6 18 8V15Q18 17 16 17H4Q2 17 2 15Z M7 11.5H13 M10 8.5V14.5"
                    case "folder": return "M2 5Q2 3.5 4 3.5H8L10 6H16Q18 6 18 8V15Q18 17 16 17H4Q2 17 2 15Z"
                    case "network": return "M18 10A8 8 0 1 1 2 10A8 8 0 1 1 18 10 M2 10H18 M10 2C5 6 5 14 10 18C15 14 15 6 10 2"
                    case "settings": return "M2 6H5 M10 6H18 M2 14H11 M16 14H18 M10 6A2.5 2.5 0 1 1 5 6A2.5 2.5 0 1 1 10 6 M16 14A2.5 2.5 0 1 1 11 14A2.5 2.5 0 1 1 16 14"
                    case "bell": return "M4.5 8A5.5 5.5 0 0 1 15.5 8C15.5 12 17.5 12.5 17.5 14.5H2.5C2.5 12.5 4.5 12 4.5 8Z M10 1.3V2.5 M8 17A2.2 2.2 0 0 0 12 17"
                    case "info": return "M18 10A8 8 0 1 1 2 10A8 8 0 1 1 18 10 M10 9V14 M10 5.8V6.2"
                    case "download": return "M10 2V14 M5 9L10 14 15 9 M4 17.5H16"
                    case "upload": return "M10 15V3 M5 8L10 3 15 8 M4 17.5H16"
                    case "open": return "M4 16L16 4 M7 4H16V13"
                    case "pause": return "M7 4V16 M13 4V16"
                    case "play": return "M5 3L16 10 5 17Z"
                    case "thumb": return "M2 8H5V17H2Z M5 9L9 5L10 2Q13 2 12 6L11.5 8H16Q18.5 8 18 10L16.5 16Q16 18 14 18H9L5 16"
                    case "cancel": return "M5 5L15 15 M5 15L15 5"
                    case "retry": return "M2 4V9H7 M2.5 9A7.6 7.6 0 1 1 4.5 15.3"
                    case "check": return "M4 10L8 14 16 5.5"
                    case "link": return "M8 6L10 4Q14 0 17 3Q20 6 16 10L14 12 M12 14L10 16Q6 20 3 17Q0 14 4 10L6 8 M6 14L14 6"
                    case "unlock": return "M5 9V6A4.5 4.5 0 0 1 14 6 M4 9H16Q18 9 18 11V16Q18 18 16 18H4Q2 18 2 16V11Q2 9 4 9 M10 12V15"
                    case "clear": return "M2 5H18 M7 5V2H13V5 M4 5L5 18H15L16 5 M8 8V15 M12 8V15"
                    case "document": return "M4 2H11L16 7V18H4Z M11 2V7H16 M7 11H13 M7 14H11"
                    case "priority": return "M4 10L10 4 16 10 M4 16L10 10 16 16"
                    case "queue": return "M2 5H3 M7 5H18 M2 10H3 M7 10H18 M2 15H3 M7 15H18"
                    case "search": return "M14.5 8.5A6 6 0 1 1 2.5 8.5A6 6 0 1 1 14.5 8.5 M13 13L18 18"
                    case "up": return "M5 12L10 7 15 12"
                    case "chevron": return "M5 8L10 13 15 8"
                    default: return ""
                    }
                }
            }
        }
    }
}
