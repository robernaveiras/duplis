import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import QtMultimedia

// Lazy-loaded video preview pane so Qt Multimedia never probes GPU decoders
// during app startup. Instantiated only when the user opens a preview.
Rectangle {
    id: root
    property string filePath: ""
    property string fileName: ""
    property double startSec: 0.0
    property bool rightToLeft: false
    property bool activePlayback: false
    property real wheelAccum: 0.0

    signal closeRequested()

    color: theme.background
    border.color: theme.colors.selection || theme.foreground
    border.width: 1
    radius: theme.radius

    function seekBySeconds(deltaSec) {
        if (!player.seekable || player.duration <= 0)
            return
        const target = Math.max(0, Math.min(player.duration, player.position + Math.round(deltaSec * 1000)))
        player.position = target
    }

    onActivePlaybackChanged: {
        if (activePlayback && filePath.length > 0) {
            player.stop()
            player.source = "file://" + filePath
            player.play()
            if (startSec > 0.1)
                seekTimer.restart()
        } else {
            seekTimer.stop()
            player.stop()
        }
    }

    onFilePathChanged: {
        if (activePlayback && filePath.length > 0) {
            player.stop()
            player.source = "file://" + filePath
            player.play()
            if (startSec > 0.1)
                seekTimer.restart()
        }
    }

    Timer {
        id: seekTimer
        interval: 150
        repeat: false
        onTriggered: {
            if (player.seekable)
                player.position = Math.round(root.startSec * 1000)
        }
    }

    MediaPlayer {
        id: player
        audioOutput: AudioOutput {}
        videoOutput: videoOut
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 12
        spacing: 8
        LayoutMirroring.enabled: root.rightToLeft
        LayoutMirroring.childrenInherit: true

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Label {
                Layout.fillWidth: true
                text: root.fileName
                font.pixelSize: 15
                font.weight: Font.DemiBold
                elide: Text.ElideMiddle
            }

            Button {
                text: qsTr("Open externally")
                flat: true
                Material.roundedScale: theme.radius
                onClicked: backend.openFileExternal(root.filePath)
            }

            Button {
                text: qsTr("Close")
                flat: true
                Material.roundedScale: theme.radius
                onClicked: {
                    root.activePlayback = false
                    root.closeRequested()
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: "#000000"
            radius: Math.min(4, theme.radius)
            clip: true

            VideoOutput {
                id: videoOut
                anchors.fill: parent
            }

            // Mouse wheel over the video: wheel down = +10s, wheel up = -10s.
            // Accumulates angleDelta to 120 so high-res mice (MX Master 3) step cleanly.
            WheelHandler {
                acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                onWheel: function(event) {
                    if (event.angleDelta.y === 0)
                        return
                    if ((root.wheelAccum > 0 && event.angleDelta.y < 0) ||
                        (root.wheelAccum < 0 && event.angleDelta.y > 0)) {
                        root.wheelAccum = 0
                    }
                    root.wheelAccum += event.angleDelta.y
                    while (root.wheelAccum <= -120) {
                        root.wheelAccum += 120
                        root.seekBySeconds(10)
                    }
                    while (root.wheelAccum >= 120) {
                        root.wheelAccum -= 120
                        root.seekBySeconds(-10)
                    }
                    event.accepted = true
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Button {
                id: playPauseBtn
                text: player.playbackState === MediaPlayer.PlayingState ? qsTr("Pause") : qsTr("Play")
                highlighted: true
                Material.roundedScale: theme.radius
                contentItem: Label {
                    text: playPauseBtn.text
                    color: theme.accentForeground
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
                onClicked: {
                    if (player.playbackState === MediaPlayer.PlayingState)
                        player.pause()
                    else
                        player.play()
                }
            }

            Slider {
                Layout.fillWidth: true
                from: 0
                to: Math.max(1, player.duration)
                value: player.position
                onMoved: player.position = Math.round(value)
            }

            Label {
                font.pixelSize: 12
                color: theme.colors.muted || theme.foreground
                text: {
                    void translator.language
                    return backend.formatTime(player.position / 1000.0) + " / " + backend.formatTime(player.duration / 1000.0)
                }
            }
        }
    }
}
