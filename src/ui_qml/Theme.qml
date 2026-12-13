pragma Singleton
import QtQuick

QtObject {
    id: theme

    property bool dark: false

    readonly property color canvas: dark ? "#0F1712" : "#EDF1E9"
    readonly property color paper: dark ? "#121B15" : "#FBFCF8"
    readonly property color surface: dark ? "#17231B" : "#FFFFFF"
    readonly property color surface2: dark ? "#1C2A21" : "#F5F8F3"
    readonly property color surfaceHover: dark ? "#2B4031" : "#DCE8D8"
    readonly property color ink: dark ? "#E8F0E9" : "#23302A"
    readonly property color ink2: dark ? "#C9D9CC" : "#35443B"
    readonly property color muted: dark ? "#93A697" : "#6D7B72"
    readonly property color faint: dark ? "#6E8174" : "#95A299"
    readonly property color line: dark ? "#263A2C" : "#DCE7DD"
    readonly property color lineStrong: dark ? "#35503D" : "#C8D8C9"

    readonly property color brand950: "#13251A"
    readonly property color brand900: "#1D3B2A"
    readonly property color brand800: "#27543A"
    readonly property color brand700: "#32734B"
    readonly property color brand600: "#3F8B59"
    readonly property color brand500: "#55A96B"
    readonly property color brand100: dark ? "#243E2B" : "#E4F2E6"
    readonly property color brand50: dark ? "#1C3123" : "#F2F8F1"
    readonly property color amber: dark ? "#D9A44A" : "#B7791F"
    readonly property color amberSoft: dark ? "#2A2415" : "#FFF7E8"
    readonly property color danger: dark ? "#E08D8D" : "#B74949"

    // v3.18.1.2：原 Noto Sans SC Regular 在 100% DPI/小字号下笔画过细；
    // 改为随包 Noto Sans SC Medium，提升中文正文可读性。
    readonly property string fontFamily: "Noto Sans SC Medium"
    readonly property int radius: 12
    readonly property int radiusSmall: 8
    readonly property int controlHeight: 32
    readonly property int spacing: 8
    readonly property int pageMargin: 16

    // Motion tokens (QML side).
    readonly property int motionFast: 120
    readonly property int motionBase: 180
    readonly property int motionSlow: 240
}
