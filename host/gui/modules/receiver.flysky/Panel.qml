import QtQuick
import QtQuick.Layouts
import QtQml.Models
import DriveLink.Style
import DriveLink.Modules.FlySky

Item {
    id: panel
    objectName: "flySkyPanel"

    property var backend: null
    property string nodeKey
    readonly property string title: qsTr("Receiver")
    readonly property bool currentNode: backend && backend.ready && nodeKey.length > 0
                                        && backend.layout.selected === nodeKey
    readonly property var sample: FlySky.sample(currentNode ? (backend.live || {}) : {})
    readonly property var calibration: FlySky.calibration(currentNode ? (backend.layout.configuredParams || {}) : {})
    readonly property var sampleChannels: sample.channels || []
    readonly property string emptyValue: "—"
    property var calibrationAction: null
    property int channel: 0
    property string editError: ""
    property var submitted: null
    property var outcome: null
    property bool inFlight: false

    readonly property string blocked: !currentNode || !calibrationAction
                                      ? qsTr("Calibration is unavailable.") : calibrationAction.blocked
    readonly property bool readBack: submitted !== null && channel > 0
                                     && calibration[channel - 1].minimum === submitted.minimum
                                     && calibration[channel - 1].center === submitted.center
                                     && calibration[channel - 1].maximum === submitted.maximum
    readonly property string actionMessage: {
        if (editError.length) return editError
        if (outcome && outcome.state === "ok" && !outcome.rebooted)
            return readBack ? qsTr("Calibration applied. Use Save to keep it after reboot.")
                            : qsTr("Waiting for calibration readback…")
        if (outcome) return outcome.text || ""
        return channel > 0 ? blocked : ""
    }

    Instantiator {
        model: panel.backend ? panel.backend.actions : null
        delegate: QtObject {
            required property string name
            required property string key
            required property string blocked
        }
        onObjectAdded: (index, object) => {
            if (object.name === "calibration_set") panel.calibrationAction = object
        }
        onObjectRemoved: (index, object) => {
            if (panel.calibrationAction === object) panel.calibrationAction = null
        }
    }

    Connections {
        target: panel.backend
        function onChanged() {
            if (!panel.inFlight || !panel.currentNode || !panel.calibrationAction) return
            const result = panel.backend.actionResults[panel.calibrationAction.key]
            if (result) {
                panel.outcome = result
                panel.inFlight = result.state === "running"
            }
        }
    }

    function reportInterruption() {
        if (inFlight && backend)
            backend.notification(qsTr("The calibration action was interrupted and may have run."), DLToast.Fault)
    }
    function closeEditor() {
        reportInterruption()
        channel = 0
        editError = ""
        submitted = null
        outcome = null
        inFlight = false
    }
    onNodeKeyChanged: closeEditor()
    onCurrentNodeChanged: if (!currentNode) closeEditor()
    Component.onDestruction: reportInterruption()

    function startEdit(nextChannel) {
        if (!currentNode || inFlight) return
        const values = calibration[nextChannel - 1]
        if (!values || values.center === undefined) return
        channel = nextChannel
        minimum.text = String(values.minimum)
        center.text = String(values.center)
        maximum.text = String(values.maximum)
        editError = ""
        outcome = null
        submitted = null
        Qt.callLater(focusEditor)
    }
    function focusEditor() {
        if (channel === 0) return
        viewport.contentY = Math.max(0, surface.height - viewport.height)
        minimum.forceActiveFocus()
        minimum.selectAll()
    }
    function applyEdit() {
        if (channel === 0 || blocked.length || inFlight) return
        editError = FlySky.validate(minimum.text, center.text, maximum.text)
        outcome = null
        submitted = null
        if (editError.length) return
        submitted = {minimum: Number(minimum.text), center: Number(center.text), maximum: Number(maximum.text)}
        const args = [String(channel), String(submitted.minimum), String(submitted.center), String(submitted.maximum)]
        inFlight = true
        backend.runAction(calibrationAction.key, args, "")
    }

    function valueText(value) { return value === undefined ? emptyValue : String(value) }
    function normalizedText(value) {
        if (value === undefined) return emptyValue
        return (value > 0 ? "+" : "") + value.toFixed(3)
    }
    function ageText(ageUs) {
        if (ageUs === undefined) return emptyValue
        if (ageUs < 1000) return qsTr("%1 µs").arg(ageUs)
        if (ageUs < 1000000) return qsTr("%1 ms").arg((ageUs / 1000).toFixed(1))
        return qsTr("%1 s").arg((ageUs / 1000000).toFixed(1))
    }

    component Cell: Text {
        Layout.fillWidth: true
        Layout.preferredWidth: Theme.space24
        font: Theme.fontMonoSmall
        color: Theme.textPrimary
        elide: Text.ElideRight
        horizontalAlignment: Text.AlignRight
    }
    component Heading: Cell {
        font: Theme.fontCaption
        color: Theme.textSecondary
    }
    component Field: DLTextField {
        Layout.fillWidth: true
        Layout.preferredWidth: Theme.space24
        enabled: !panel.inFlight
        monospace: true
        inputMethodHints: Qt.ImhFormattedNumbersOnly
        onTextEdited: {
            panel.editError = ""
            panel.outcome = null
            panel.submitted = null
        }
        Keys.onEscapePressed: if (!panel.inFlight) panel.closeEditor()
        onAccepted: panel.applyEdit()
    }

    Flickable {
        id: viewport
        anchors.fill: parent
        clip: true
        contentHeight: surface.height
        boundsBehavior: Flickable.StopAtBounds

        Rectangle {
            id: surface
            width: viewport.width
            height: content.implicitHeight + 2 * Theme.space16
            color: Theme.bgSurface
            radius: Theme.radiusLg
            border.width: Theme.borderWidth
            border.color: Theme.borderDefault

            ColumnLayout {
                id: content
                x: Theme.space16
                y: Theme.space16
                width: parent.width - 2 * x
                spacing: Theme.space8

                RowLayout {
                    spacing: Theme.space8
                    DLBadge {
                        objectName: "flySkyStatus"
                        text: panel.sample.state === "fresh" ? qsTr("Fresh")
                              : panel.sample.state === "stale" ? qsTr("Stale")
                              : panel.sample.state === "waiting" ? qsTr("Waiting") : qsTr("Unavailable")
                        tone: panel.sample.state === "fresh" ? DLBadge.Ok
                              : panel.sample.state === "stale" ? DLBadge.Pending : DLBadge.Neutral
                    }
                    Text {
                        objectName: "flySkyAge"
                        text: qsTr("Sample age %1").arg(panel.ageText(panel.sample.ageUs))
                        font: Theme.fontCaption
                        color: Theme.textSecondary
                    }
                }
                Text {
                    Layout.fillWidth: true
                    visible: text.length > 0
                    text: panel.sample.note || ""
                    font: Theme.fontCaption
                    color: Theme.textSecondary
                    wrapMode: Text.Wrap
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.space8
                    Heading { text: qsTr("Channel"); horizontalAlignment: Text.AlignLeft }
                    Heading { text: qsTr("Raw") }
                    Heading { text: qsTr("Normalized") }
                    Heading { text: qsTr("Minimum") }
                    Heading { text: qsTr("Center") }
                    Heading { text: qsTr("Maximum") }
                    Item { Layout.preferredWidth: editWidth.implicitWidth }
                }
                Repeater {
                    model: panel.calibration.length
                    delegate: RowLayout {
                        id: row
                        required property int index
                        readonly property int channel: index + 1
                        readonly property var values: panel.sampleChannels[index] || ({})
                        readonly property var applied: panel.calibration[index]
                        Layout.fillWidth: true
                        spacing: Theme.space8

                        Cell { text: String(row.channel); horizontalAlignment: Text.AlignLeft }
                        Cell { text: panel.valueText(row.values.raw) }
                        Cell { text: panel.normalizedText(row.values.normalized) }
                        Cell { text: panel.valueText(row.applied.minimum) }
                        Cell { text: panel.valueText(row.applied.center) }
                        Cell { text: panel.valueText(row.applied.maximum) }
                        DLButton {
                            objectName: "flySkyEdit" + row.channel
                            text: qsTr("Edit")
                            Accessible.name: qsTr("Edit channel %1").arg(row.channel)
                            kind: DLButton.Ghost
                            Layout.preferredWidth: editWidth.implicitWidth
                            enabled: row.applied.center !== undefined && !panel.inFlight
                            onClicked: panel.startEdit(row.channel)
                        }
                    }
                }
                DLButton { id: editWidth; visible: false; text: qsTr("Edit") }

                ColumnLayout {
                    visible: panel.channel > 0
                    Layout.fillWidth: true
                    spacing: Theme.space8
                    Text {
                        text: qsTr("Channel %1 calibration").arg(panel.channel)
                        font: Theme.fontTitleSection
                        color: Theme.textPrimary
                    }
                    Text {
                        readonly property var applied: panel.calibration[panel.channel - 1] || ({})
                        Layout.fillWidth: true
                        text: qsTr("Applied minimum %1, center %2, maximum %3")
                              .arg(panel.valueText(applied.minimum))
                              .arg(panel.valueText(applied.center))
                              .arg(panel.valueText(applied.maximum))
                        font: Theme.fontCaption
                        color: Theme.textSecondary
                        wrapMode: Text.Wrap
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Theme.space8
                        Heading { text: qsTr("Minimum"); horizontalAlignment: Text.AlignLeft }
                        Heading { text: qsTr("Center"); horizontalAlignment: Text.AlignLeft }
                        Heading { text: qsTr("Maximum"); horizontalAlignment: Text.AlignLeft }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Theme.space8
                        Field { id: minimum; objectName: "flySkyMinimum"; Accessible.name: qsTr("Minimum") }
                        Field { id: center; objectName: "flySkyCenter"; Accessible.name: qsTr("Center") }
                        Field { id: maximum; objectName: "flySkyMaximum"; Accessible.name: qsTr("Maximum") }
                    }
                    RowLayout {
                        spacing: Theme.space8
                        DLButton {
                            objectName: "flySkyApply"
                            text: qsTr("Apply")
                            kind: DLButton.Primary
                            enabled: !panel.inFlight && panel.blocked.length === 0
                            onClicked: panel.applyEdit()
                        }
                        DLButton {
                            text: qsTr("Close editor")
                            enabled: !panel.inFlight
                            onClicked: panel.closeEditor()
                        }
                    }
                    Text {
                        objectName: "flySkyActionMessage"
                        Layout.fillWidth: true
                        visible: text.length > 0
                        text: panel.actionMessage
                        font: Theme.fontCaption
                        color: panel.editError.length || (panel.outcome && panel.outcome.state === "refused")
                               ? Theme.stateFault : Theme.textSecondary
                        wrapMode: Text.Wrap
                    }
                }
            }
        }
    }
}
