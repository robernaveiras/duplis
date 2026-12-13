import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Synchronized side-by-side keyframe comparison strip and overlap timeline bar
// between the group's Best-to-keep reference video and the currently focused duplicate.
Rectangle {
    id: root
    required property var refEntry
    required property var dupEntry
    required property var frames
    required property bool rightToLeft

    color: theme.colors.lighter_background || theme.background
    radius: theme.radius
    border.color: theme.colors.selection || theme.foreground
    border.width: 1
    implicitHeight: contentCol.implicitHeight + 20

    function safeDuration(entry) {
        return entry && entry.durationSec > 0.1 ? entry.durationSec : 1.0
    }

    ColumnLayout {
        id: contentCol
        anchors.fill: parent
        anchors.margins: 10
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Label {
                text: qsTr("Synchronized comparison")
                font.pixelSize: 13
                font.weight: Font.DemiBold
            }

            Label {
                Layout.fillWidth: true
                elide: Text.ElideRight
                font.pixelSize: 12
                color: theme.colors.muted || theme.foreground
                text: {
                    void translator.language
                    if (!root.dupEntry)
                        return ""
                    const off = root.dupEntry.offsetSec || 0
                    if (Math.abs(off) >= 2.0) {
                        return qsTr("Aligned at %1 offset · %2% overlap")
                            .arg(backend.formatDelta(off))
                            .arg(root.dupEntry.overlapPercent)
                    }
                    return qsTr("Aligned frames · %1% overlap").arg(root.dupEntry.overlapPercent)
                }
            }
        }

        // Visual timeline overlap bar for Reference vs Duplicate.
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 4
            visible: root.refEntry !== null && root.dupEntry !== null

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Label {
                    Layout.preferredWidth: 110
                    text: qsTr("Best to keep")
                    font.pixelSize: 11
                    color: theme.accent
                    elide: Text.ElideRight
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 8
                    radius: Math.min(4, theme.radius)
                    color: theme.colors.selection || "#333333"

                    Rectangle {
                        readonly property double dur: root.safeDuration(root.refEntry)
                        readonly property double s: root.dupEntry ? Math.max(0, Math.min(1, (root.dupEntry.overlapStartRef || 0) / dur)) : 0
                        readonly property double e: root.dupEntry ? Math.max(s, Math.min(1, (root.dupEntry.overlapEndRef || dur) / dur)) : 1
                        x: root.rightToLeft ? parent.width * (1.0 - e) : parent.width * s
                        width: Math.max(4, parent.width * (e - s))
                        height: parent.height
                        radius: parent.radius
                        color: theme.accent
                    }
                }

                Label {
                    Layout.preferredWidth: 48
                    horizontalAlignment: Text.AlignRight
                    font.pixelSize: 11
                    color: theme.colors.muted || theme.foreground
                    text: {
                        void translator.language
                        return root.refEntry ? backend.formatTime(root.refEntry.durationSec) : ""
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Label {
                    Layout.preferredWidth: 110
                    text: root.dupEntry ? root.dupEntry.fileName : ""
                    font.pixelSize: 11
                    color: theme.colors.dark_foreground || theme.foreground
                    elide: Text.ElideMiddle
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 8
                    radius: Math.min(4, theme.radius)
                    color: theme.colors.selection || "#333333"

                    Rectangle {
                        readonly property double dur: root.safeDuration(root.dupEntry)
                        readonly property double s: root.dupEntry ? Math.max(0, Math.min(1, (root.dupEntry.overlapStartSelf || 0) / dur)) : 0
                        readonly property double e: root.dupEntry ? Math.max(s, Math.min(1, (root.dupEntry.overlapEndSelf || dur) / dur)) : 1
                        x: root.rightToLeft ? parent.width * (1.0 - e) : parent.width * s
                        width: Math.max(4, parent.width * (e - s))
                        height: parent.height
                        radius: parent.radius
                        color: theme.colors.green || theme.accent
                    }
                }

                Label {
                    Layout.preferredWidth: 48
                    horizontalAlignment: Text.AlignRight
                    font.pixelSize: 11
                    color: theme.colors.muted || theme.foreground
                    text: {
                        void translator.language
                        return root.dupEntry ? backend.formatTime(root.dupEntry.durationSec) : ""
                    }
                }
            }
        }

        // Synchronized 4-frame strip: top row = Best to keep, bottom row = focused duplicate.
        GridLayout {
            Layout.fillWidth: true
            columns: 4
            columnSpacing: 8
            rowSpacing: 6
            visible: root.frames && root.frames.length > 0

            Repeater {
                model: root.frames

                ColumnLayout {
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 3

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 68
                        radius: Math.min(4, theme.radius)
                        color: theme.background
                        clip: true

                        Image {
                            anchors.fill: parent
                            source: modelData.refUrl
                            fillMode: Image.PreserveAspectCrop
                            asynchronous: true
                            cache: true
                        }

                        Rectangle {
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            anchors.margins: 3
                            radius: Math.min(3, theme.radius)
                            color: "#b0000000"
                            width: refTsLabel.implicitWidth + 8
                            height: refTsLabel.implicitHeight + 2

                            Label {
                                id: refTsLabel
                                anchors.centerIn: parent
                                font.pixelSize: 10
                                color: "#ffffff"
                                text: {
                                    void translator.language
                                    return backend.formatTime(modelData.refTime)
                                }
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 68
                        radius: Math.min(4, theme.radius)
                        color: theme.background
                        clip: true

                        Image {
                            anchors.fill: parent
                            source: modelData.selfUrl
                            fillMode: Image.PreserveAspectCrop
                            asynchronous: true
                            cache: true
                        }

                        Rectangle {
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            anchors.margins: 3
                            radius: Math.min(3, theme.radius)
                            color: "#b0000000"
                            width: selfTsLabel.implicitWidth + 8
                            height: selfTsLabel.implicitHeight + 2

                            Label {
                                id: selfTsLabel
                                anchors.centerIn: parent
                                font.pixelSize: 10
                                color: "#ffffff"
                                text: {
                                    void translator.language
                                    return backend.formatTime(modelData.selfTime)
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
