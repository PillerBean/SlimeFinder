import QtQuick
import SlimeFinder

Item {
    id: root

    property string name: "search"
    // "ink" (default surfaces) / "white" (primary/dark) / "muted" (dark chrome)
    property string tone: "ink"
    property int iconSize: 18

    implicitWidth: iconSize
    implicitHeight: iconSize

    readonly property string folder: tone === "white" ? "icons-white"
                                       : (tone === "muted" ? "icons-muted" : "icons")

    Image {
        anchors.fill: parent
        source: "qrc:/" + root.folder + "/" + root.name + ".svg"
        fillMode: Image.PreserveAspectFit
        smooth: true
        sourceSize.width: root.iconSize * 2
        sourceSize.height: root.iconSize * 2
    }
}
