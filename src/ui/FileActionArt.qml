pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Shapes

// All geometry is static. Only the tool, the two halves and the seam move.
Item {
    id: art
    objectName: "fileActionArt"
    required property AppTheme colors
    required property bool merging
    required property bool working
    implicitWidth: 280
    implicitHeight: 150
    Accessible.ignored: true
    readonly property color tint: merging ? colors.upload : colors.accent
    property real phase: 0
    function step(a, b) {
        const t = Math.max(0, Math.min(1, (phase - a) / (b - a)))
        return t * t * (3 - 2 * t)
    }
    readonly property real travel: step(0.06, 0.63)
    readonly property real settle: step(0.55, 0.82)
    readonly property real gap: merging ? 11 * (1 - settle) : 14 * settle
    readonly property real toolY: 28 + travel * 73
    readonly property real lift: step(0.65, 0.94)
    readonly property bool playing: visible && Window.window && Window.window.visible &&
                                    Window.window.visibility !== Window.Minimized
    onMergingChanged: if (playing) motion.restart()
    onWorkingChanged: if (playing) motion.restart()
    SequentialAnimation {
        id: motion
        running: art.playing
        loops: Animation.Infinite
        NumberAnimation { target: art; property: "phase"; from: 0; to: 1; duration: 2450 }
        PauseAnimation { duration: art.working ? 400 : 2200 }
    }

    Rectangle {
        anchors.centerIn: parent
        width: 235
        height: 118
        radius: 59
        color: art.tint
        opacity: art.colors.dark ? 0.09 : 0.05
    }
    Repeater {
        model: 2
        delegate: Item {
            id: half
            required property int index
            readonly property bool firstHalf: index === 0
            x: art.width / 2 + (firstHalf ? -83 - art.gap : art.gap)
            y: 34
            width: 83
            height: 88
            rotation: art.merging ? 0 : (firstHalf ? -3 : 3) * art.settle
            Rectangle {
                x: 0; y: 4
                width: 83; height: 88
                radius: 8
                color: "#243656"
                opacity: 0.11
            }
            Shape {
                ShapePath {
                    strokeWidth: 1.4
                    strokeColor: art.colors.dark ? "#566784" : "#b1c2db"
                    fillColor: art.colors.dark ? "#303b4f" : "#ffffff"
                    PathSvg { path: half.firstHalf ? "M83 0H9Q0 0 0 9V79Q0 88 9 88H83Z"
                                               : "M0 0H62L83 21V79Q83 88 74 88H0Z" }
                }
            }
            Shape {
                visible: !half.firstHalf
                ShapePath {
                    strokeWidth: 1
                    strokeColor: art.colors.dark ? "#586d8e" : "#b1c2db"
                    fillColor: art.colors.dark ? "#50617d" : "#e4ecfc"
                    PathSvg { path: "M62 0V15Q62 21 68 21H83Z" }
                }
            }
            Rectangle {
                x: 14; y: 15; width: 28; height: 8; radius: 4
                color: art.tint
                visible: half.firstHalf
            }
            Repeater {
                model: 4
                delegate: Rectangle {
                    required property int index
                    x: half.firstHalf ? 14 : 6
                    y: 34 + index * 11
                    width: half.firstHalf ? 63 : index === 3 ? 31 : 62
                    height: 4
                    radius: 2
                    color: art.colors.dark ? "#74859c" : "#cfdbeb"
                }
            }
        }
    }

    // The scissors share a fixed screw. Their two handles rotate independently.
    Item {
        visible: !art.merging
        anchors.fill: parent
        Repeater {
            model: 10
            Rectangle {
                required property int index
                x: art.width / 2 - 1
                y: 36 + index * 9
                width: 2
                height: 5
                radius: 1
                color: art.tint
                opacity: y > art.toolY + 9 ? 0.75 : 0
            }
        }
        Item {
            x: art.width / 2 - 46 * art.lift
            y: art.toolY + 7 - art.lift * 15
            rotation: 38 * art.lift
            Repeater {
                model: 2
                Item {
                    required property int index
                    id: blade
                    readonly property real spread: 0.5 + 0.5 * Math.cos(10 * Math.PI * art.travel)
                    rotation: (index ? 1 : -1) * (3 + 15 * spread)
                    transformOrigin: Item.TopLeft
                    Shape {
                        ShapePath {
                            strokeColor: "#34435b"
                            strokeWidth: 1.3
                            fillColor: "#c5d4e4"
                            PathSvg { path: blade.index === 1 ?
                                "M4 -18L9 -16L3 1Q3 25 0 36Q-5 29 -4 1Z" :
                                "M-9 -16L-4 -18L4 1Q5 29 0 36Q-3 25 -3 1Z" }
                        }
                    }
                    Rectangle {
                        x: blade.index ? -1 : -17
                        y: -34
                        width: 18
                        height: 24
                        radius: 9
                        border.width: 5
                        border.color: blade.index ? "#e52c43" : "#ff5663"
                        color: "transparent"
                        antialiasing: true
                    }
                }
            }
            Rectangle {
                x: -4; y: -4; width: 8; height: 8; radius: 4
                color: "#38475c"
                Rectangle { anchors.centerIn: parent; width: 3; height: 3; radius: 2; color: "#edf5ff" }
            }
        }
    }

    Item {
        visible: art.merging
        anchors.fill: parent
        Rectangle {
            x: art.width / 2 - art.gap - 2
            y: 36
            width: 5
            height: Math.max(2, 78 * art.travel)
            radius: 2
            color: "#ffb339"
            opacity: 1 - art.settle
        }
        Item {
            x: art.width / 2 - art.gap + 55 * art.lift
            y: art.toolY + 10 - 30 * art.lift
            rotation: 49 - 22 * art.lift
            transformOrigin: Item.TopLeft
            Shape {
                ShapePath {
                    strokeColor: "#3d4177"
                    strokeWidth: 1.5
                    fillColor: "#eeeefe"
                    PathSvg { path: "M-9 -19L-16 -27V-59Q-16 -65 -10 -65H10Q16 -65 16 -59V-27L9 -19Z" }
                }
                ShapePath {
                    strokeColor: "#b65a1e"
                    strokeWidth: 1
                    fillColor: "#ffb437"
                    PathSvg { path: "M-7 -16L-2 0H2L7 -16Z" }
                }
            }
            Rectangle { x: -11; y: -23; width: 22; height: 8; radius: 3; color: "#ff8e27" }
            Rectangle { x: -16; y: -56; width: 32; height: 23; color: "#7262d6" }
            Shape {
                ShapePath {
                    fillColor: "white"; strokeWidth: -1
                    PathSvg { path: "M0 -52Q-11 -39 0 -38Q11 -39 0 -52Z" }
                }
            }
        }
        Shape {
            x: art.width / 2 - 8; y: 70
            opacity: art.lift
            ShapePath {
                strokeColor: art.colors.download
                strokeWidth: 3.5
                capStyle: ShapePath.RoundCap
                joinStyle: ShapePath.RoundJoin
                fillColor: "transparent"
                PathSvg { path: "M0 8L6 14L18 1" }
            }
        }
    }
}
