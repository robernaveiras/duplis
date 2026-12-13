import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Dialog {
    id: dialog
    required property bool rightToLeft
    property bool permanentMode: false

    signal confirmed(bool permanent)

    anchors.centerIn: Overlay.overlay
    width: 500
    modal: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    Material.roundedScale: theme.radius

    title: permanentMode ? qsTr("Delete permanently?") : qsTr("Move to Trash?")

    background: Rectangle {
        color: theme.background
        border.color: theme.colors.selection || theme.foreground
        border.width: 1
        radius: theme.radius
    }

    contentItem: ColumnLayout {
        spacing: 12
        LayoutMirroring.enabled: dialog.rightToLeft
        LayoutMirroring.childrenInherit: true

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: {
                void translator.language
                const count = backend.selectedCount
                const size = backend.formatSize(backend.selectedBytes)
                return dialog.permanentMode
                    ? qsTr("This will permanently remove %Ln selected files (%1). This action cannot be undone.", "", count).arg(size)
                    : qsTr("Move %Ln selected files (%1) to the system Trash? You can restore them later from Trash.", "", count).arg(size)
            }
        }

        // Safety warning if every copy in one or more groups is marked for deletion.
        Rectangle {
            Layout.fillWidth: true
            visible: backend.fullySelectedGroups > 0
            implicitHeight: warnLabel.implicitHeight + 16
            radius: Math.min(4, theme.radius)
            color: theme.colors.selection || "#442222"
            border.color: theme.colors.red || "#e53935"
            border.width: 1

            Label {
                id: warnLabel
                anchors.fill: parent
                anchors.margins: 8
                wrapMode: Text.Wrap
                font.pixelSize: 12
                color: theme.colors.red || theme.foreground
                text: qsTr("Warning: every copy in %Ln groups is selected. Keep at least one copy if you do not want to lose the video.", "", backend.fullySelectedGroups)
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(180, Math.max(60, fileList.contentHeight + 12))
            radius: Math.min(4, theme.radius)
            color: theme.colors.lighter_background || theme.background
            border.color: theme.colors.selection || theme.foreground
            border.width: 1

            ListView {
                id: fileList
                anchors.fill: parent
                anchors.margins: 6
                clip: true
                model: backend.selectedPaths
                spacing: 4
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                WheelHandler {
                    acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                    onWheel: function(event) {
                        if (fileList.contentHeight <= fileList.height) {
                            event.accepted = false
                            return
                        }
                        const maxY = Math.max(0, fileList.contentHeight - fileList.height)
                        const dy = (event.pixelDelta && event.pixelDelta.y !== 0)
                            ? -event.pixelDelta.y * 2.6
                            : -(event.angleDelta.y / 120.0) * 200
                        fileList.contentY = Math.max(0, Math.min(maxY, fileList.contentY + dy))
                        event.accepted = true
                    }
                }

                delegate: Label {
                    required property string modelData
                    width: ListView.view.width
                    text: modelData
                    font.pixelSize: 12
                    elide: Text.ElideMiddle
                    color: theme.colors.dark_foreground || theme.foreground
                }
            }
        }

        CheckBox {
            id: permCheck
            checked: dialog.permanentMode
            text: qsTr("Delete permanently instead of moving to Trash")
            Material.roundedScale: theme.radius
            onToggled: dialog.permanentMode = checked
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Item { Layout.fillWidth: true }

            Button {
                text: qsTr("Cancel")
                flat: true
                Material.roundedScale: theme.radius
                onClicked: dialog.reject()
            }

            Button {
                objectName: "confirmDeleteButton"
                highlighted: true
                Material.roundedScale: theme.radius
                Material.accent: dialog.permanentMode ? (theme.colors.red || "#e53935") : theme.accent
                contentItem: Label {
                    text: dialog.permanentMode ? qsTr("Delete permanently") : qsTr("Move to Trash")
                    color: dialog.permanentMode ? "#ffffff" : theme.accentForeground
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    font.weight: Font.DemiBold
                }
                onClicked: {
                    const perm = dialog.permanentMode
                    dialog.accept()
                    dialog.confirmed(perm)
                }
            }
        }
    }
}
