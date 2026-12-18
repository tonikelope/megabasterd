import QtQuick

QtObject {
    required property bool dark

    // Two readable form columns, including the gutter on either side of the rule.
    readonly property int settingsLaneWidth: 564
    readonly property int settingsGap: 20
    readonly property int settingsWidth: 2 * (settingsLaneWidth + settingsGap) + 1

    readonly property color windowBackground: dark ? "#15171b" : "#ffffff"
    readonly property color sidebar: dark ? "#1d2025" : "#f6f7fa"
    readonly property color surface: dark ? "#191c21" : "#ffffff"
    readonly property color surfaceRaised: dark ? "#272b32" : "#f5f6f8"
    readonly property color input: dark ? "#16191e" : "#fbfcfd"
    readonly property color line: dark ? "#33373f" : "#e1e4e9"
    readonly property color controlLine: dark ? "#6d809d" : "#77869f"
    readonly property color highlight: dark ? "#323439" : "#edf0f3"
    readonly property color pressed: dark ? "#393a40" : "#e4e7ed"
    readonly property color disabled: dark ? "#263142" : "#e6ecf5"
    readonly property color text: dark ? "#f1f4fc" : "#1d2027"
    readonly property color muted: dark ? "#abb9d0" : "#5c6471"
    readonly property color disabledText: dark ? "#9baac2" : "#52627c"
    readonly property color accent: dark ? "#ff6272" : "#d52c40"
    readonly property color accentHover: dark ? "#ff8190" : "#b91e33"
    readonly property color accentPressed: dark ? "#f75166" : "#a8192b"
    readonly property color rowSelection: dark ? "#263e51" : "#e4f0ff"
    readonly property color selectedSurface: dark ? "#41242c" : "#ffe8eb"
    readonly property color accentText: dark ? "#1b1115" : "#ffffff"
    readonly property color download: dark ? "#51d9c2" : "#00756c"
    readonly property color success: dark ? "#51dc91" : "#128347"
    readonly property color upload: dark ? "#bea5ff" : "#6a4abe"
    readonly property color attention: dark ? "#f4c184" : "#81501f"
}
