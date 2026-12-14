import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 1120
    height: 740
    minimumWidth: 820
    minimumHeight: 540
    visible: true
    title: "Duplis"
    color: theme.background

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    // 0 = Setup / Scan, 1 = Results.
    readonly property int mode: backend.hasResults ? 1 : 0
    // Which list in Results mode responds to Up/Down navigation: 0 = groups, 1 = files.
    property int focusPane: 0
    readonly property bool dialogOpen: helpPopup.opened || deleteDialog.opened || playerPopup.opened || quitDialog.opened || ruleMenu.opened

    function matchKindLabel(kind) {
        switch (kind) {
        case "exact": return qsTr("Exact")
        case "partial": return qsTr("Partial")
        case "offset": return qsTr("Offset")
        case "audio": return qsTr("Audio")
        default: return qsTr("Similar")
        }
    }

    function scanStageLabel(stage) {
        switch (stage) {
        case "discovering": return qsTr("Discovering video files...")
        case "analyzing": return qsTr("Analyzing video & audio fingerprints...")
        case "matching": return qsTr("Aligning timelines & finding duplicates...")
        default: return qsTr("Ready")
        }
    }

    function bestReasonText(entry) {
        if (!entry || !entry.isBest)
            return ""
        let parts = []
        if (entry.bestLonger) parts.push(qsTr("Most complete"))
        if (entry.bestHigherRes) parts.push(qsTr("Higher resolution"))
        if (entry.bestHigherBitrate) parts.push(qsTr("Higher bitrate"))
        if (entry.bestLarger && parts.length === 0) parts.push(qsTr("Largest file"))
        if (parts.length === 0) parts.push(qsTr("Best overall quality"))
        return parts.join(" · ")
    }

    function focusedEntry() {
        const list = backend.currentEntries
        if (!list || list.length === 0)
            return null
        const idx = (backend.currentEntryIndex >= 0 && backend.currentEntryIndex < list.length)
            ? backend.currentEntryIndex : 0
        return list[idx]
    }

    function comparisonDuplicateEntry() {
        const list = backend.currentEntries
        if (!list || list.length < 2)
            return null
        const idx = (backend.currentEntryIndex >= 1 && backend.currentEntryIndex < list.length)
            ? backend.currentEntryIndex : 1
        return list[idx]
    }

    property string previewPath: ""
    property string previewName: ""
    property double previewSeek: 0.0

    function openVideoPreview(entry) {
        if (!entry)
            return
        previewPath = entry.path
        previewName = entry.fileName
        previewSeek = entry.isBest ? 0.0 : (entry.overlapStartSelf || 0.0)
        playerLoader.active = true
        playerPopup.open()
    }

    // Boosts mouse wheel scrolling speed across Flickables/ListViews (especially
    // noticeable on Wayland with high-resolution mice like the Logitech MX Master 3).
    // Holding Ctrl while scrolling zooms the interface instead.
    function scrollByWheel(flickable, event, pxPerNotch) {
        if (event.modifiers & Qt.ControlModifier) {
            if (event.angleDelta && event.angleDelta.y > 0)
                backend.zoomIn()
            else if (event.angleDelta && event.angleDelta.y < 0)
                backend.zoomOut()
            event.accepted = true
            return
        }
        if (!flickable || flickable.contentHeight <= flickable.height) {
            event.accepted = false
            return
        }
        const maxY = Math.max(0, flickable.contentHeight - flickable.height)
        let dy = 0
        if (event.pixelDelta && event.pixelDelta.y !== 0)
            dy = -event.pixelDelta.y * 2.6
        else if (event.angleDelta && event.angleDelta.y !== 0)
            dy = -(event.angleDelta.y / 120.0) * pxPerNotch
        if (dy === 0) {
            event.accepted = false
            return
        }
        flickable.contentY = Math.max(0, Math.min(maxY, flickable.contentY + dy))
        event.accepted = true
    }

    // Keyboard shortcuts (window-scoped, disabled while dialogs/popups are open).
    Shortcut {
        sequence: "Ctrl+O"
        enabled: !win.dialogOpen && !backend.scanning
        onActivated: backend.pickFolders()
    }
    Shortcut {
        sequence: "Space"
        enabled: !win.dialogOpen
        onActivated: {
            if (win.mode === 0) {
                if (backend.scanning)
                    backend.togglePauseScan()
                else if (backend.folders.length > 0)
                    backend.startScan()
            } else if (backend.currentEntryIndex >= 0) {
                backend.toggleEntrySelected(backend.currentEntryIndex)
            }
        }
    }
    Shortcut {
        sequence: "Tab"
        enabled: !win.dialogOpen && win.mode === 1 && backend.groups.length > 0
        onActivated: win.focusPane = (win.focusPane === 0 ? 1 : 0)
    }
    Shortcut {
        sequences: ["Down", "J"]
        enabled: !win.dialogOpen && win.mode === 1 && backend.groups.length > 0
        onActivated: {
            if (win.focusPane === 0) {
                if (backend.currentGroupIndex + 1 < backend.groups.length)
                    backend.currentGroupIndex = backend.currentGroupIndex + 1
            } else {
                if (backend.currentEntryIndex + 1 < backend.currentEntries.length)
                    backend.currentEntryIndex = backend.currentEntryIndex + 1
            }
        }
    }
    Shortcut {
        sequences: ["Up", "K"]
        enabled: !win.dialogOpen && win.mode === 1 && backend.groups.length > 0
        onActivated: {
            if (win.focusPane === 0) {
                if (backend.currentGroupIndex > 0)
                    backend.currentGroupIndex = backend.currentGroupIndex - 1
            } else {
                if (backend.currentEntryIndex > 0)
                    backend.currentEntryIndex = backend.currentEntryIndex - 1
            }
        }
    }
    Shortcut {
        sequence: "A"
        enabled: !win.dialogOpen && win.mode === 1 && backend.totalGroups > 0
        onActivated: backend.applyRuleToAllGroups(0)
    }
    Shortcut {
        sequence: "P"
        enabled: !win.dialogOpen && win.mode === 1 && win.focusedEntry() !== null
        onActivated: win.openVideoPreview(win.focusedEntry())
    }
    Shortcut {
        sequence: "O"
        enabled: !win.dialogOpen && win.mode === 1 && win.focusedEntry() !== null
        onActivated: backend.openFileExternal(win.focusedEntry().path)
    }
    Shortcut {
        sequence: "Delete"
        enabled: !win.dialogOpen && win.mode === 1 && backend.selectedCount > 0
        onActivated: {
            deleteDialog.permanentMode = false
            deleteDialog.open()
        }
    }
    Shortcut {
        sequence: "Shift+Delete"
        enabled: !win.dialogOpen && win.mode === 1 && backend.selectedCount > 0
        onActivated: {
            deleteDialog.permanentMode = true
            deleteDialog.open()
        }
    }
    Shortcut {
        sequence: "R"
        enabled: !win.dialogOpen && win.mode === 1 && !backend.scanning
        onActivated: backend.resetToSetup()
    }
    Shortcut {
        sequence: "Escape"
        enabled: !win.dialogOpen && backend.scanning
        onActivated: backend.cancelScan()
    }
    Shortcut {
        sequence: "?"
        enabled: !deleteDialog.opened && !playerPopup.opened && !quitDialog.opened
        onActivated: helpPopup.opened ? helpPopup.close() : helpPopup.open()
    }
    Shortcut {
        sequences: [StandardKey.ZoomIn, "Ctrl+="]
        onActivated: backend.zoomIn()
    }
    Shortcut {
        sequences: [StandardKey.ZoomOut]
        onActivated: backend.zoomOut()
    }
    Shortcut {
        sequence: "Ctrl+0"
        onActivated: backend.resetZoom()
    }
    Shortcut {
        sequence: "Q"
        enabled: !win.dialogOpen
        onActivated: {
            if (backend.scanning)
                quitDialog.open()
            else
                Qt.quit()
        }
    }

    Item {
        id: scaledRoot
        x: 0
        y: 0
        width: parent.width / backend.uiScale
        height: parent.height / backend.uiScale
        scale: backend.uiScale
        transformOrigin: Item.TopLeft
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        WheelHandler {
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            acceptedModifiers: Qt.ControlModifier
            onWheel: function(event) {
                if (event.angleDelta.y > 0)
                    backend.zoomIn()
                else if (event.angleDelta.y < 0)
                    backend.zoomOut()
                event.accepted = true
            }
        }

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            // Top notification banner for errors or completed deletions.
            Rectangle {
                Layout.fillWidth: true
                visible: backend.statusError.length > 0
                implicitHeight: errRow.implicitHeight + 12
                color: theme.colors.selection || "#4a1c1c"

                RowLayout {
                    id: errRow
                    anchors.fill: parent
                    anchors.leftMargin: 16
                    anchors.rightMargin: 16
                    spacing: 8

                    Label {
                        Layout.fillWidth: true
                        text: backend.statusError
                        color: theme.colors.red || theme.foreground
                        wrapMode: Text.Wrap
                        font.pixelSize: 13
                    }

                    Button {
                        text: qsTr("Dismiss")
                        flat: true
                        Material.roundedScale: theme.radius
                        onClicked: backend.clearError()
                    }
                }
            }

            StackLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                currentIndex: win.mode

                // =============================================================
                // MODE 0: SETUP & SCANNING
                // =============================================================
                Item {
                    DropArea {
                        anchors.fill: parent
                        onDropped: function(drop) {
                            if (drop.hasUrls) {
                                for (let i = 0; i < drop.urls.length; ++i)
                                    backend.addFolder(drop.urls[i].toString())
                            }
                        }
                    }

                    ScrollView {
                        id: setupScroll
                        anchors.fill: parent
                        anchors.margins: 28
                        contentWidth: availableWidth
                        clip: true

                        WheelHandler {
                            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                            onWheel: function(event) {
                                win.scrollByWheel(setupScroll.contentItem, event, 240)
                            }
                        }

                        ColumnLayout {
                            width: Math.min(parent.width, 760)
                            anchors.horizontalCenter: parent.horizontalCenter
                            spacing: 18

                            // Title + Hardware / AI status chips.
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 12

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 4

                                    Label {
                                        text: "Duplis"
                                        font.pixelSize: 28
                                        font.weight: Font.Bold
                                    }

                                    Label {
                                        Layout.fillWidth: true
                                        text: qsTr("Find exact, re-encoded, trimmed, and intro-shifted video duplicates.")
                                        color: theme.colors.muted || theme.foreground
                                        wrapMode: Text.Wrap
                                        font.pixelSize: 13
                                    }
                                }

                                RowLayout {
                                    spacing: 2

                                    Button {
                                        text: "−"
                                        flat: true
                                        leftPadding: 6
                                        rightPadding: 6
                                        implicitWidth: 32
                                        enabled: backend.uiScale > 0.71
                                        Material.roundedScale: theme.radius
                                        ToolTip.visible: hovered
                                        ToolTip.text: qsTr("Zoom out (Ctrl+-)")
                                        onClicked: backend.zoomOut()
                                    }

                                    Button {
                                        text: Math.round(backend.uiScale * 100) + "%"
                                        flat: true
                                        leftPadding: 6
                                        rightPadding: 6
                                        implicitWidth: 54
                                        Material.roundedScale: theme.radius
                                        ToolTip.visible: hovered
                                        ToolTip.text: qsTr("Reset zoom (Ctrl+0)")
                                        onClicked: backend.resetZoom()
                                    }

                                    Button {
                                        text: "+"
                                        flat: true
                                        leftPadding: 6
                                        rightPadding: 6
                                        implicitWidth: 32
                                        enabled: backend.uiScale < 1.49
                                        Material.roundedScale: theme.radius
                                        ToolTip.visible: hovered
                                        ToolTip.text: qsTr("Zoom in (Ctrl++)")
                                        onClicked: backend.zoomIn()
                                    }
                                }

                                Button {
                                    text: "?"
                                    flat: true
                                    Material.roundedScale: theme.radius
                                    ToolTip.visible: hovered
                                    ToolTip.text: qsTr("Keyboard shortcuts")
                                    onClicked: helpPopup.open()
                                }
                            }

                            // Hardware status bar.
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8

                                Rectangle {
                                    implicitWidth: gpuLbl.implicitWidth + 16
                                    implicitHeight: 26
                                    radius: Math.min(4, theme.radius)
                                    color: theme.colors.lighter_background || theme.background
                                    border.color: theme.colors.selection || theme.foreground
                                    border.width: 1

                                    Label {
                                        id: gpuLbl
                                        anchors.centerIn: parent
                                        font.pixelSize: 12
                                        color: backend.hasGpu ? theme.accent : (theme.colors.muted || theme.foreground)
                                        text: backend.hasGpu
                                            ? qsTr("GPU: %1").arg(backend.gpuSummary)
                                            : qsTr("Decoder: CPU")
                                    }
                                }

                                Rectangle {
                                    implicitWidth: aiLbl.implicitWidth + 16
                                    implicitHeight: 26
                                    radius: Math.min(4, theme.radius)
                                    color: theme.colors.lighter_background || theme.background
                                    border.color: theme.colors.selection || theme.foreground
                                    border.width: 1

                                    Label {
                                        id: aiLbl
                                        anchors.centerIn: parent
                                        font.pixelSize: 12
                                        color: backend.aiAvailable ? (theme.colors.green || theme.accent) : (theme.colors.muted || theme.foreground)
                                        text: backend.aiAvailable
                                            ? qsTr("AI verifier: %1").arg(backend.aiDetail)
                                            : qsTr("AI verifier: unavailable (%1)").arg(backend.aiDetail)
                                    }
                                }

                                Item { Layout.fillWidth: true }
                            }

                            // Folders card.
                            Rectangle {
                                Layout.fillWidth: true
                                implicitHeight: foldersCol.implicitHeight + 24
                                radius: theme.radius
                                color: theme.colors.lighter_background || theme.background
                                border.color: theme.colors.selection || theme.foreground
                                border.width: 1

                                ColumnLayout {
                                    id: foldersCol
                                    anchors.fill: parent
                                    anchors.margins: 14
                                    spacing: 10

                                    RowLayout {
                                        Layout.fillWidth: true

                                        Label {
                                            text: qsTr("Folders to scan")
                                            font.pixelSize: 15
                                            font.weight: Font.DemiBold
                                        }

                                        Item { Layout.fillWidth: true }

                                        Button {
                                            text: qsTr("Clear")
                                            flat: true
                                            enabled: backend.folders.length > 0 && !backend.scanning
                                            Material.roundedScale: theme.radius
                                            onClicked: backend.clearFolders()
                                        }

                                        Button {
                                            objectName: "addFolderButton"
                                            text: qsTr("Add folders")
                                            enabled: !backend.scanning
                                            Material.roundedScale: theme.radius
                                            onClicked: backend.pickFolders()
                                        }
                                    }

                                    Item {
                                        Layout.fillWidth: true
                                        Layout.preferredHeight: Math.min(180, Math.max(76, folderListView.contentHeight + 8))

                                        ListView {
                                            id: folderListView
                                            anchors.fill: parent
                                            clip: true
                                            model: backend.folders
                                            spacing: 4
                                            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                                            WheelHandler {
                                                acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                                                onWheel: function(event) {
                                                    win.scrollByWheel(folderListView, event, 200)
                                                }
                                            }

                                            delegate: Rectangle {
                                                required property int index
                                                required property string modelData
                                                width: ListView.view.width
                                                height: 36
                                                radius: Math.min(4, theme.radius)
                                                color: theme.background

                                                RowLayout {
                                                    anchors.fill: parent
                                                    anchors.leftMargin: 10
                                                    anchors.rightMargin: 6
                                                    spacing: 8

                                                    Label {
                                                        Layout.fillWidth: true
                                                        text: modelData
                                                        elide: Text.ElideMiddle
                                                        font.pixelSize: 13
                                                    }

                                                    Button {
                                                        text: qsTr("Remove")
                                                        flat: true
                                                        enabled: !backend.scanning
                                                        Material.roundedScale: theme.radius
                                                        onClicked: backend.removeFolder(index)
                                                    }
                                                }
                                            }
                                        }

                                        Label {
                                            anchors.centerIn: parent
                                            visible: backend.folders.length === 0
                                            text: qsTr("Add or drop one or more folders containing videos (Ctrl+O)")
                                            color: theme.colors.muted || theme.foreground
                                            wrapMode: Text.Wrap
                                            horizontalAlignment: Text.AlignHCenter
                                        }
                                    }
                                }
                            }

                            // Detection options card.
                            Rectangle {
                                Layout.fillWidth: true
                                implicitHeight: optsCol.implicitHeight + 24
                                radius: theme.radius
                                color: theme.colors.lighter_background || theme.background
                                border.color: theme.colors.selection || theme.foreground
                                border.width: 1

                                ColumnLayout {
                                    id: optsCol
                                    anchors.fill: parent
                                    anchors.margins: 14
                                    spacing: 10

                                    Label {
                                        text: qsTr("Detection settings")
                                        font.pixelSize: 15
                                        font.weight: Font.DemiBold
                                    }

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 12

                                        Label {
                                            text: qsTr("Minimum similarity: %1%").arg(backend.minSimilarity)
                                            Layout.preferredWidth: 210
                                            font.pixelSize: 13
                                        }

                                        Slider {
                                            Layout.fillWidth: true
                                            from: 55
                                            to: 98
                                            stepSize: 1
                                            value: backend.minSimilarity
                                            enabled: !backend.exactOnly && !backend.scanning
                                            onMoved: backend.minSimilarity = Math.round(value)
                                        }
                                    }

                                    GridLayout {
                                        Layout.fillWidth: true
                                        columns: 2
                                        columnSpacing: 16
                                        rowSpacing: 4

                                        CheckBox {
                                            text: qsTr("Exact duplicates only")
                                            checked: backend.exactOnly
                                            enabled: !backend.scanning
                                            Material.roundedScale: theme.radius
                                            onToggled: backend.exactOnly = checked
                                        }

                                        CheckBox {
                                            text: qsTr("Use GPU decoding (CUDA)")
                                            checked: backend.useGpu
                                            enabled: backend.hasGpu && !backend.exactOnly && !backend.scanning
                                            Material.roundedScale: theme.radius
                                            onToggled: backend.useGpu = checked
                                        }

                                        CheckBox {
                                            text: qsTr("Compare audio fingerprints")
                                            checked: backend.useAudio
                                            enabled: !backend.exactOnly && !backend.scanning
                                            Material.roundedScale: theme.radius
                                            onToggled: backend.useAudio = checked
                                        }

                                        CheckBox {
                                            text: qsTr("Local AI verification (CLIP)")
                                            checked: backend.useAi
                                            enabled: backend.aiAvailable && !backend.exactOnly && !backend.scanning
                                            Material.roundedScale: theme.radius
                                            onToggled: backend.useAi = checked
                                        }

                                        CheckBox {
                                            text: qsTr("Only compare within same folder")
                                            checked: backend.sameFolderOnly
                                            enabled: !backend.scanning
                                            Material.roundedScale: theme.radius
                                            Layout.columnSpan: 2
                                            onToggled: backend.sameFolderOnly = checked
                                        }
                                    }

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 12

                                        Label {
                                            text: {
                                                void translator.language
                                                return qsTr("Fingerprint cache: %Ln videos (%1)", "", backend.cacheCount)
                                                    .arg(backend.formatSize(backend.cacheBytes))
                                            }
                                            font.pixelSize: 12
                                            color: theme.colors.muted || theme.foreground
                                            Layout.fillWidth: true
                                        }

                                        Button {
                                            text: qsTr("Clear cache")
                                            flat: true
                                            enabled: backend.cacheCount > 0 && !backend.scanning
                                            Material.roundedScale: theme.radius
                                            onClicked: backend.clearCache()
                                        }
                                    }
                                }
                            }

                            // Scan progress card (visible while scanning).
                            Rectangle {
                                Layout.fillWidth: true
                                visible: backend.scanning
                                implicitHeight: progCol.implicitHeight + 24
                                radius: theme.radius
                                color: theme.colors.lighter_background || theme.background
                                border.color: backend.paused ? (theme.colors.yellow || theme.colors.muted || theme.foreground) : theme.accent
                                border.width: 1

                                ColumnLayout {
                                    id: progCol
                                    anchors.fill: parent
                                    anchors.margins: 14
                                    spacing: 8

                                    RowLayout {
                                        Layout.fillWidth: true

                                        Label {
                                            Layout.fillWidth: true
                                            text: backend.paused
                                                ? qsTr("Scan paused")
                                                : win.scanStageLabel(backend.scanStage)
                                            font.weight: Font.DemiBold
                                            font.pixelSize: 14
                                        }

                                        Label {
                                            visible: backend.scanTotal > 0
                                            font.pixelSize: 13
                                            color: theme.colors.muted || theme.foreground
                                            text: qsTr("%1 / %2").arg(backend.scanCurrent).arg(backend.scanTotal)
                                        }
                                    }

                                    ProgressBar {
                                        Layout.fillWidth: true
                                        indeterminate: backend.scanTotal === 0 && !backend.paused
                                        value: backend.scanProgress
                                    }

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 12

                                        Label {
                                            Layout.fillWidth: true
                                            text: backend.scanCurrentFile
                                            elide: Text.ElideMiddle
                                            font.pixelSize: 12
                                            color: theme.colors.muted || theme.foreground
                                        }

                                        Label {
                                            objectName: "scanClockLabel"
                                            font.pixelSize: 12
                                            color: theme.foreground
                                            opacity: 0.78
                                            text: {
                                                void translator.language
                                                const elapsed = qsTr("Elapsed %1").arg(backend.formatTime(backend.scanElapsedSec))
                                                const eta = backend.scanEtaSec >= 0
                                                    ? qsTr("Est. remaining %1").arg(backend.formatTime(backend.scanEtaSec))
                                                    : qsTr("Calculating...")
                                                return elapsed + " · " + eta
                                            }
                                        }
                                    }
                                }
                            }

                            // Primary Scan / Pause / Cancel action row.
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 10

                                Item { Layout.fillWidth: true }

                                Button {
                                    visible: backend.scanning
                                    text: qsTr("Cancel scan")
                                    Material.roundedScale: theme.radius
                                    onClicked: backend.cancelScan()
                                }

                                Button {
                                    id: pauseBtn
                                    objectName: "pauseScanButton"
                                    visible: backend.scanning
                                    highlighted: backend.paused
                                    Material.roundedScale: theme.radius
                                    contentItem: Label {
                                        text: backend.paused ? qsTr("Resume scan") : qsTr("Pause scan")
                                        color: backend.paused ? theme.accentForeground : theme.foreground
                                        font.weight: Font.DemiBold
                                        horizontalAlignment: Text.AlignHCenter
                                        verticalAlignment: Text.AlignVCenter
                                    }
                                    onClicked: backend.togglePauseScan()
                                }

                                Button {
                                    id: scanBtn
                                    objectName: "scanButton"
                                    visible: !backend.scanning
                                    highlighted: true
                                    enabled: !backend.scanning && backend.folders.length > 0
                                    Material.roundedScale: theme.radius
                                    implicitWidth: 200
                                    contentItem: Label {
                                        text: qsTr("Scan for duplicates")
                                        color: scanBtn.enabled ? theme.accentForeground : theme.foreground
                                        opacity: scanBtn.enabled ? 1.0 : 0.6
                                        font.weight: Font.DemiBold
                                        horizontalAlignment: Text.AlignHCenter
                                        verticalAlignment: Text.AlignVCenter
                                    }
                                    onClicked: backend.startScan()
                                }
                            }
                        }
                    }
                }

                // =============================================================
                // MODE 1: RESULTS (TWO-PANE)
                // =============================================================
                Item {
                    ColumnLayout {
                        anchors.fill: parent
                        spacing: 0

                        // Top toolbar: summary, kind filters, New Scan.
                        Rectangle {
                            Layout.fillWidth: true
                            implicitHeight: topBarRow.implicitHeight + 16
                            color: theme.colors.lighter_background || theme.background

                            RowLayout {
                                id: topBarRow
                                anchors.fill: parent
                                anchors.leftMargin: 16
                                anchors.rightMargin: 16
                                spacing: 10

                                Label {
                                    font.pixelSize: 14
                                    font.weight: Font.DemiBold
                                    text: {
                                        void translator.language
                                        return qsTr("%Ln groups", "", backend.totalGroups) + " · " +
                                            qsTr("%1 reclaimable").arg(backend.formatSize(backend.totalReclaimableBytes))
                                    }
                                }

                                Label {
                                    visible: backend.lastDeletedCount > 0
                                    font.pixelSize: 12
                                    color: theme.colors.green || theme.accent
                                    text: {
                                        void translator.language
                                        return qsTr("Cleaned %Ln files (%1)", "", backend.lastDeletedCount)
                                            .arg(backend.formatSize(backend.lastFreedBytes))
                                    }
                                }

                                Item { Layout.fillWidth: true }

                                // Kind filter buttons.
                                Repeater {
                                    model: [
                                        { key: "all", label: qsTr("All") },
                                        { key: "exact", label: qsTr("Exact") },
                                        { key: "similar", label: qsTr("Similar") },
                                        { key: "partial", label: qsTr("Partial") },
                                        { key: "offset", label: qsTr("Offset") }
                                    ]

                                    Button {
                                        required property var modelData
                                        flat: backend.filterKind !== modelData.key
                                        highlighted: backend.filterKind === modelData.key
                                        Material.roundedScale: theme.radius
                                        contentItem: Label {
                                            text: modelData.label
                                            font.pixelSize: 12
                                            color: backend.filterKind === modelData.key ? theme.accentForeground : theme.foreground
                                            horizontalAlignment: Text.AlignHCenter
                                            verticalAlignment: Text.AlignVCenter
                                        }
                                        onClicked: backend.filterKind = modelData.key
                                    }
                                }

                                Button {
                                    text: qsTr("New scan")
                                    flat: true
                                    Material.roundedScale: theme.radius
                                    onClicked: backend.resetToSetup()
                                }

                                RowLayout {
                                    spacing: 0

                                    Button {
                                        text: "−"
                                        flat: true
                                        leftPadding: 6
                                        rightPadding: 6
                                        implicitWidth: 30
                                        enabled: backend.uiScale > 0.71
                                        Material.roundedScale: theme.radius
                                        ToolTip.visible: hovered
                                        ToolTip.text: qsTr("Zoom out (Ctrl+-)")
                                        onClicked: backend.zoomOut()
                                    }

                                    Button {
                                        text: Math.round(backend.uiScale * 100) + "%"
                                        flat: true
                                        leftPadding: 6
                                        rightPadding: 6
                                        implicitWidth: 52
                                        Material.roundedScale: theme.radius
                                        ToolTip.visible: hovered
                                        ToolTip.text: qsTr("Reset zoom (Ctrl+0)")
                                        onClicked: backend.resetZoom()
                                    }

                                    Button {
                                        text: "+"
                                        flat: true
                                        leftPadding: 6
                                        rightPadding: 6
                                        implicitWidth: 30
                                        enabled: backend.uiScale < 1.49
                                        Material.roundedScale: theme.radius
                                        ToolTip.visible: hovered
                                        ToolTip.text: qsTr("Zoom in (Ctrl++)")
                                        onClicked: backend.zoomIn()
                                    }
                                }

                                Button {
                                    text: "?"
                                    flat: true
                                    Material.roundedScale: theme.radius
                                    onClicked: helpPopup.open()
                                }
                            }
                        }

                        // Two-pane body.
                        RowLayout {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            spacing: 0

                            // Left pane: list of duplicate groups.
                            Rectangle {
                                Layout.preferredWidth: 320
                                Layout.fillHeight: true
                                color: theme.colors.lighter_background || theme.background

                                ListView {
                                    id: groupList
                                    objectName: "groupList"
                                    anchors.fill: parent
                                    anchors.margins: 8
                                    clip: true
                                    model: backend.groups
                                    spacing: 4
                                    currentIndex: backend.currentGroupIndex
                                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                                    WheelHandler {
                                        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                                        onWheel: function(event) {
                                            win.scrollByWheel(groupList, event, 240)
                                        }
                                    }

                                    delegate: Rectangle {
                                        required property int index
                                        required property var modelData
                                        width: ListView.view.width
                                        height: 74
                                        radius: Math.min(4, theme.radius)
                                        color: index === backend.currentGroupIndex
                                            ? (theme.colors.selection || "#333333")
                                            : "transparent"
                                        border.color: (index === backend.currentGroupIndex && win.focusPane === 0)
                                            ? theme.accent : "transparent"
                                        border.width: 1

                                        RowLayout {
                                            anchors.fill: parent
                                            anchors.margins: 8
                                            spacing: 10

                                            Rectangle {
                                                Layout.preferredWidth: 84
                                                Layout.preferredHeight: 54
                                                radius: Math.min(4, theme.radius)
                                                color: theme.background
                                                clip: true

                                                Image {
                                                    anchors.fill: parent
                                                    source: modelData.thumbUrl
                                                    fillMode: Image.PreserveAspectCrop
                                                    asynchronous: true
                                                    cache: true
                                                }
                                            }

                                            ColumnLayout {
                                                Layout.fillWidth: true
                                                spacing: 3

                                                Label {
                                                    Layout.fillWidth: true
                                                    text: modelData.title
                                                    font.pixelSize: 13
                                                    font.weight: Font.DemiBold
                                                    elide: Text.ElideMiddle
                                                }

                                                RowLayout {
                                                    Layout.fillWidth: true
                                                    spacing: 6

                                                    Rectangle {
                                                        implicitWidth: simBadge.implicitWidth + 10
                                                        implicitHeight: 18
                                                        radius: Math.min(3, theme.radius)
                                                        color: theme.accent

                                                        Label {
                                                            id: simBadge
                                                            anchors.centerIn: parent
                                                            text: qsTr("%1%").arg(modelData.similarity)
                                                            font.pixelSize: 11
                                                            font.weight: Font.Bold
                                                            color: theme.accentForeground
                                                        }
                                                    }

                                                    Label {
                                                        text: win.matchKindLabel(modelData.kind)
                                                        font.pixelSize: 11
                                                        color: theme.colors.muted || theme.foreground
                                                    }

                                                    Item { Layout.fillWidth: true }
                                                }

                                                Label {
                                                    Layout.fillWidth: true
                                                    font.pixelSize: 11
                                                    color: theme.foreground
                                                    opacity: 0.78
                                                    elide: Text.ElideRight
                                                    text: {
                                                        void translator.language
                                                        return qsTr("%Ln files", "", modelData.count) + " · " +
                                                            backend.formatSize(modelData.reclaimableBytes)
                                                    }
                                                }
                                            }
                                        }

                                        MouseArea {
                                            anchors.fill: parent
                                            onClicked: {
                                                win.focusPane = 0
                                                backend.currentGroupIndex = index
                                            }
                                        }
                                    }
                                }

                                Label {
                                    anchors.centerIn: parent
                                    width: parent.width - 32
                                    visible: backend.groups.length === 0
                                    horizontalAlignment: Text.AlignHCenter
                                    wrapMode: Text.Wrap
                                    color: theme.colors.muted || theme.foreground
                                    text: backend.totalGroups === 0
                                        ? qsTr("No duplicate videos found.")
                                        : qsTr("No duplicate groups match this filter.")
                                }
                            }

                            // Right pane: synchronized comparison + entry list + action footer.
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                spacing: 0

                                // Content area (scrollable detail + entries).
                                ColumnLayout {
                                    Layout.fillWidth: true
                                    Layout.fillHeight: true
                                    Layout.margins: 16
                                    spacing: 12
                                    visible: backend.currentEntries.length > 0

                                    CompareStrip {
                                        Layout.fillWidth: true
                                        visible: backend.currentEntries.length >= 2
                                        rightToLeft: win.rightToLeft
                                        refEntry: backend.currentEntries.length > 0 ? backend.currentEntries[0] : null
                                        dupEntry: win.comparisonDuplicateEntry()
                                        frames: backend.compareFrames
                                    }

                                    ListView {
                                        id: entryList
                                        objectName: "entryList"
                                        Layout.fillWidth: true
                                        Layout.fillHeight: true
                                        clip: true
                                        spacing: 8
                                        model: backend.currentEntries
                                        currentIndex: backend.currentEntryIndex
                                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                                        WheelHandler {
                                            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                                            onWheel: function(event) {
                                                win.scrollByWheel(entryList, event, 260)
                                            }
                                        }

                                        delegate: Rectangle {
                                            required property int index
                                            required property var modelData
                                            width: ListView.view.width
                                            height: entryCol.implicitHeight + 20
                                            radius: theme.radius
                                            color: index === backend.currentEntryIndex
                                                ? (theme.colors.selection || "#2c2c2c")
                                                : (theme.colors.lighter_background || theme.background)
                                            border.color: modelData.isBest
                                                ? theme.accent
                                                : ((index === backend.currentEntryIndex && win.focusPane === 1)
                                                   ? theme.accent
                                                   : (theme.colors.selection || theme.foreground))
                                            border.width: modelData.isBest ? 2 : 1

                                            MouseArea {
                                                anchors.fill: parent
                                                onClicked: {
                                                    win.focusPane = 1
                                                    backend.currentEntryIndex = index
                                                }
                                                onDoubleClicked: win.openVideoPreview(modelData)
                                            }

                                            ColumnLayout {
                                                id: entryCol
                                                anchors.fill: parent
                                                anchors.margins: 10
                                                spacing: 6

                                                RowLayout {
                                                    Layout.fillWidth: true
                                                    spacing: 8

                                                    CheckBox {
                                                        checked: index < backend.currentEntrySelection.length
                                                            ? backend.currentEntrySelection[index]
                                                            : modelData.selected
                                                        Material.roundedScale: theme.radius
                                                        onToggled: backend.toggleEntrySelected(index)
                                                    }

                                                    Label {
                                                        Layout.fillWidth: true
                                                        text: modelData.fileName
                                                        font.pixelSize: 14
                                                        font.weight: Font.DemiBold
                                                        elide: Text.ElideMiddle
                                                    }

                                                    // Best to keep badge.
                                                    Rectangle {
                                                        visible: modelData.isBest
                                                        implicitWidth: bestLbl.implicitWidth + 14
                                                        implicitHeight: 22
                                                        radius: Math.min(4, theme.radius)
                                                        color: theme.accent

                                                        Label {
                                                            id: bestLbl
                                                            anchors.centerIn: parent
                                                            text: qsTr("Best to keep")
                                                            font.pixelSize: 11
                                                            font.weight: Font.Bold
                                                            color: theme.accentForeground
                                                        }
                                                    }

                                                    // Similarity badge shown on every video in the group.
                                                    Rectangle {
                                                        implicitWidth: dupSimLbl.implicitWidth + 14
                                                        implicitHeight: 22
                                                        radius: Math.min(4, theme.radius)
                                                        color: theme.background
                                                        border.color: theme.accent
                                                        border.width: 1

                                                        Label {
                                                            id: dupSimLbl
                                                            anchors.centerIn: parent
                                                            font.pixelSize: 11
                                                            font.weight: Font.Bold
                                                            color: theme.accent
                                                            text: qsTr("%1% match").arg(modelData.similarity)
                                                        }
                                                    }

                                                    Button {
                                                        text: qsTr("Play")
                                                        flat: true
                                                        Material.roundedScale: theme.radius
                                                        onClicked: {
                                                            backend.currentEntryIndex = index
                                                            win.openVideoPreview(modelData)
                                                        }
                                                    }

                                                    Button {
                                                        text: qsTr("Folder")
                                                        flat: true
                                                        Material.roundedScale: theme.radius
                                                        onClicked: backend.openFolderExternal(modelData.path)
                                                    }
                                                }

                                                // Technical specs & match tags row.
                                                Flow {
                                                    Layout.fillWidth: true
                                                    Layout.leftMargin: 38
                                                    spacing: 8

                                                    Label {
                                                        font.pixelSize: 12
                                                        color: theme.foreground
                                                        opacity: 0.82
                                                        text: {
                                                            void translator.language
                                                            return backend.formatTime(modelData.durationSec) + " · " +
                                                                modelData.resolutionText + " · " +
                                                                modelData.codec +
                                                                (modelData.bitrateText.length > 0 ? (" · " + modelData.bitrateText) : "") +
                                                                " · " + backend.formatSize(modelData.fileSize)
                                                        }
                                                    }

                                                    Label {
                                                        visible: modelData.isBest
                                                        font.pixelSize: 12
                                                        color: theme.accent
                                                        text: "· " + win.bestReasonText(modelData)
                                                    }

                                                    Label {
                                                        visible: !modelData.isBest
                                                        font.pixelSize: 12
                                                        color: theme.foreground
                                                        opacity: 0.72
                                                        text: {
                                                            void translator.language
                                                            let tags = [win.matchKindLabel(modelData.matchKind)]
                                                            if (modelData.matchKind === "partial")
                                                                tags.push(qsTr("%1% duration").arg(modelData.overlapPercent))
                                                            if (Math.abs(modelData.offsetSec) >= 2.0)
                                                                tags.push(qsTr("Offset %1").arg(backend.formatDelta(modelData.offsetSec)))
                                                            if (modelData.mirrored)
                                                                tags.push(qsTr("Mirrored"))
                                                            if (modelData.audioMatched)
                                                                tags.push(qsTr("Audio match"))
                                                            if (modelData.aiVerified)
                                                                tags.push(qsTr("AI verified (%1%)").arg(modelData.aiSimilarity))
                                                            return "· " + tags.join(" · ")
                                                        }
                                                    }
                                                }

                                                Label {
                                                    Layout.fillWidth: true
                                                    Layout.leftMargin: 38
                                                    text: modelData.dirPath
                                                    font.pixelSize: 11
                                                    color: theme.foreground
                                                    opacity: 0.62
                                                    elide: Text.ElideMiddle
                                                }
                                            }
                                        }
                                    }
                                }

                                // Empty right pane placeholder when no group is selected.
                                Item {
                                    Layout.fillWidth: true
                                    Layout.fillHeight: true
                                    visible: backend.currentEntries.length === 0

                                    Label {
                                        anchors.centerIn: parent
                                        text: backend.totalGroups === 0
                                            ? qsTr("Your library looks clean — no duplicates were detected.")
                                            : qsTr("Select a duplicate group on the left to inspect it.")
                                        color: theme.colors.muted || theme.foreground
                                    }
                                }

                                // Bottom action bar: auto-selection rules + delete actions.
                                Rectangle {
                                    Layout.fillWidth: true
                                    implicitHeight: bottomBarRow.implicitHeight + 16
                                    color: theme.colors.lighter_background || theme.background

                                    RowLayout {
                                        id: bottomBarRow
                                        anchors.fill: parent
                                        anchors.leftMargin: 16
                                        anchors.rightMargin: 16
                                        spacing: 10

                                        Button {
                                            id: autoSelectBtn
                                            text: qsTr("Auto-select")
                                            enabled: backend.totalGroups > 0
                                            Material.roundedScale: theme.radius
                                            onClicked: ruleMenu.open()

                                            Menu {
                                                id: ruleMenu
                                                y: -height
                                                Material.roundedScale: theme.radius
                                                MenuItem {
                                                    text: qsTr("Keep Best to keep (all groups)")
                                                    onTriggered: backend.applyRuleToAllGroups(0)
                                                }
                                                MenuItem {
                                                    text: qsTr("Keep longest duration (all groups)")
                                                    onTriggered: backend.applyRuleToAllGroups(1)
                                                }
                                                MenuItem {
                                                    text: qsTr("Keep highest quality (all groups)")
                                                    onTriggered: backend.applyRuleToAllGroups(2)
                                                }
                                                MenuItem {
                                                    text: qsTr("Keep largest file (all groups)")
                                                    onTriggered: backend.applyRuleToAllGroups(3)
                                                }
                                                MenuItem {
                                                    text: qsTr("Keep smallest file (all groups)")
                                                    onTriggered: backend.applyRuleToAllGroups(4)
                                                }
                                                MenuSeparator {}
                                                MenuItem {
                                                    text: qsTr("Invert selection (current group)")
                                                    onTriggered: backend.applyRuleToCurrentGroup(6)
                                                }
                                                MenuItem {
                                                    text: qsTr("Clear all selections")
                                                    onTriggered: backend.applyRuleToAllGroups(5)
                                                }
                                            }
                                        }

                                        Label {
                                            Layout.fillWidth: true
                                            font.pixelSize: 13
                                            color: theme.foreground
                                            opacity: 0.85
                                            elide: Text.ElideRight
                                            text: {
                                                void translator.language
                                                return backend.selectedCount > 0
                                                    ? qsTr("%Ln files selected · %1 to free", "", backend.selectedCount)
                                                        .arg(backend.formatSize(backend.selectedBytes))
                                                    : qsTr("No files selected for deletion")
                                            }
                                        }

                                        Button {
                                            text: qsTr("Delete permanently")
                                            flat: true
                                            enabled: backend.selectedCount > 0
                                            Material.roundedScale: theme.radius
                                            onClicked: {
                                                deleteDialog.permanentMode = true
                                                deleteDialog.open()
                                            }
                                        }

                                        Button {
                                            objectName: "trashButton"
                                            highlighted: true
                                            enabled: backend.selectedCount > 0
                                            Material.roundedScale: theme.radius
                                            contentItem: Label {
                                                text: qsTr("Move to Trash")
                                                color: theme.accentForeground
                                                font.weight: Font.DemiBold
                                                horizontalAlignment: Text.AlignHCenter
                                                verticalAlignment: Text.AlignVCenter
                                            }
                                            onClicked: {
                                                deleteDialog.permanentMode = false
                                                deleteDialog.open()
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // Safe deletion confirmation dialog (Trash default, optional permanent).
    DeleteDialog {
        id: deleteDialog
        objectName: "deleteDialog"
        scale: backend.uiScale
        rightToLeft: win.rightToLeft
        onConfirmed: function(permanent) {
            backend.deleteSelected(permanent)
        }
    }

    // Lazy video preview popup (QtMultimedia loads only on first preview).
    Popup {
        id: playerPopup
        anchors.centerIn: Overlay.overlay
        width: Math.min(win.width - 80, 820)
        height: Math.min(win.height - 80, 560)
        modal: true
        focus: true
        padding: 0
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        background: Item {}
        onClosed: {
            win.previewPath = ""
        }

        Loader {
            id: playerLoader
            anchors.fill: parent
            active: false
            source: "VideoPlayerPane.qml"
        }

        Binding {
            target: playerLoader.item
            property: "rightToLeft"
            value: win.rightToLeft
            when: playerLoader.status === Loader.Ready
        }
        Binding {
            target: playerLoader.item
            property: "filePath"
            value: win.previewPath
            when: playerLoader.status === Loader.Ready
        }
        Binding {
            target: playerLoader.item
            property: "fileName"
            value: win.previewName
            when: playerLoader.status === Loader.Ready
        }
        Binding {
            target: playerLoader.item
            property: "startSec"
            value: win.previewSeek
            when: playerLoader.status === Loader.Ready
        }
        Binding {
            target: playerLoader.item
            property: "activePlayback"
            value: playerPopup.opened
            when: playerLoader.status === Loader.Ready
        }
        Connections {
            target: playerLoader.item
            ignoreUnknownSignals: true
            function onCloseRequested() {
                playerPopup.close()
            }
        }
    }

    // Confirm quit while scanning.
    Dialog {
        id: quitDialog
        anchors.centerIn: Overlay.overlay
        width: 400
        scale: backend.uiScale
        modal: true
        title: qsTr("Scan in progress")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection || theme.foreground
            border.width: 1
            radius: theme.radius
        }

        contentItem: ColumnLayout {
            spacing: 12
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: qsTr("A duplicate scan is still running. Cancel it and quit?")
            }

            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                Button {
                    text: qsTr("Keep scanning")
                    flat: true
                    Material.roundedScale: theme.radius
                    onClicked: quitDialog.reject()
                }
                Button {
                    text: qsTr("Quit")
                    highlighted: true
                    Material.roundedScale: theme.radius
                    contentItem: Label {
                        text: qsTr("Quit")
                        color: theme.accentForeground
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    onClicked: {
                        backend.cancelScan()
                        Qt.quit()
                    }
                }
            }
        }
    }

    // Keyboard shortcuts overlay (?).
    Popup {
        id: helpPopup
        objectName: "helpPopup"
        anchors.centerIn: Overlay.overlay
        scale: backend.uiScale
        modal: true
        focus: true
        padding: 24
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection || theme.foreground
            border.width: 1
            radius: theme.radius
        }

        contentItem: ColumnLayout {
            implicitWidth: 420
            spacing: 10
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                text: qsTr("Keyboard shortcuts")
                font.pixelSize: 18
                font.weight: Font.DemiBold
            }

            Repeater {
                model: [
                    { key: "Ctrl+O", desc: qsTr("Add folders to scan") },
                    { key: "Space", desc: qsTr("Start scan / toggle file selection") },
                    { key: "↑ / ↓ / J / K", desc: qsTr("Navigate groups or files") },
                    { key: "Tab", desc: qsTr("Switch between groups and files") },
                    { key: "A", desc: qsTr("Auto-select duplicates (keep best)") },
                    { key: "P", desc: qsTr("Preview focused video") },
                    { key: "O", desc: qsTr("Open focused video externally") },
                    { key: "Delete", desc: qsTr("Move selected files to Trash") },
                    { key: "Shift+Delete", desc: qsTr("Delete selected files permanently") },
                    { key: "R", desc: qsTr("Back to scan setup") },
                    { key: "Ctrl++ / Ctrl+- / Ctrl+0", desc: qsTr("Zoom interface in, out, or reset") },
                    { key: "?", desc: qsTr("Show or hide shortcuts") },
                    { key: "Q", desc: qsTr("Quit") }
                ]

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 14
                    required property var modelData

                    Label {
                        Layout.preferredWidth: 165
                        text: modelData.key
                        font.weight: Font.Bold
                        color: theme.accent
                        font.pixelSize: 13
                    }

                    Label {
                        Layout.fillWidth: true
                        text: modelData.desc
                        font.pixelSize: 13
                        wrapMode: Text.Wrap
                    }
                }
            }
        }
    }
}
