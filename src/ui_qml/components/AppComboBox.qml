import QtQuick
import QtQuick.Controls
import SlimeFinder

ComboBox {
    id: root

    implicitWidth: 132
    implicitHeight: Theme.controlHeight
    font.family: Theme.fontFamily
    font.pixelSize: 12

    background: Rectangle {
        id: bg
        radius: Theme.radiusSmall
        color: hover.hovered ? Theme.surfaceHover : Theme.surface
        border.width: 1
        border.color: root.activeFocus ? Theme.brand500 : Theme.line
        Behavior on color { ColorAnimation { duration: Theme.motionFast } }
        HoverHandler {
            id: hover
            cursorShape: Qt.PointingHandCursor
        }
    }

    contentItem: Text {
        leftPadding: 9
        rightPadding: 22
        verticalAlignment: Text.AlignVCenter
        text: root.displayText
        color: Theme.ink
        font: root.font
        elide: Text.ElideRight
    }

    indicator: AppIcon {
        x: root.width - width - 9
        y: (root.height - height) / 2
        name: "chevron-down"
        iconSize: 12
        tone: "auto"
    }

    popup: Popup {
        y: root.height + 3
        width: root.width
        implicitHeight: Math.min(contentItem.implicitHeight, 280)
        padding: 4
        background: Rectangle {
            radius: Theme.radiusSmall
            color: Theme.surface
            border.width: 1
            border.color: Theme.line
            // shadow substitute: a second faint border
            Rectangle {
                anchors.fill: parent
                anchors.margins: -1
                z: -1
                radius: Theme.radiusSmall
                color: "transparent"
                border.width: 1
                border.color: Theme.dark ? "#0B120D" : "#E5EDE2"
            }
        }
        enter: Transition {
            NumberAnimation { property: "opacity"; from: 0; to: 1; duration: 120; easing.type: Easing.OutCubic }
            NumberAnimation { property: "y"; from: root.height; to: root.height + 3; duration: 140; easing.type: Easing.OutCubic }
        }
        exit: Transition {
            NumberAnimation { property: "opacity"; from: 1; to: 0; duration: 90; easing.type: Easing.OutCubic }
        }

        contentItem: ListView {
            clip: true
            highlightFollowsCurrentItem: false
            highlightMoveDuration: 0
            highlightRangeMode: ListView.NoHighlightRange
            currentIndex: -1
            implicitHeight: contentHeight
            model: root.popup.visible ? root.delegateModel : null
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
        }
    }

    delegate: ItemDelegate {
        width: root.width - 8
        height: 28
        hoverEnabled: true
        HoverHandler { id: itemHover }
        contentItem: Text {
            text: modelData
            color: highlighted ? Theme.brand700 : Theme.ink2
            font.family: Theme.fontFamily
            font.pixelSize: 11
            verticalAlignment: Text.AlignVCenter
        }
        background: Rectangle {
            radius: 6
            color: (highlighted || itemHover.hovered) ? Theme.surfaceHover : "transparent"
            Behavior on color { ColorAnimation { duration: 120 } }
        }
        highlighted: root.highlightedIndex === index
        onClicked: {
            root.currentIndex = index
            root.popup.close()
        }
    }
}
