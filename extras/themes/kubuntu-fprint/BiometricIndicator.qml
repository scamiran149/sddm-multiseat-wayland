/*
    SPDX-FileCopyrightText: 2026 Kubuntu Fingerprint Contributors

    SPDX-License-Identifier: LGPL-2.0-or-later
*/

import QtQuick
import QtQuick.Layouts

import org.kde.plasma.components as PlasmaComponents3
import org.kde.kirigami as Kirigami

Rectangle {
    id: root

    readonly property bool hasBiometricApi: typeof sddm !== "undefined" && typeof sddm.startBiometric === "function"
    readonly property int biometricState: (hasBiometricApi && sddm.biometricState !== undefined) ? sddm.biometricState : 0

    property bool hasError: false
    property string infoText: ""
    property string errorText: ""

    signal rearmRequested()

    visible: hasBiometricApi && (biometricState !== 0 || hasError)
    focus: false
    activeFocusOnTab: false

    implicitWidth: pillLayout.implicitWidth + Kirigami.Units.largeSpacing * 2
    implicitHeight: Math.max(pillLayout.implicitHeight + Kirigami.Units.smallSpacing * 1.5, Kirigami.Units.gridUnit + Kirigami.Units.smallSpacing)
    radius: height / 2

    color: {
        if (hasError) {
            return Qt.rgba(0.95, 0.55, 0.35, 0.18);
        }
        if (biometricState === 2) {
            return hoverArea.containsMouse ? Qt.rgba(1.0, 1.0, 1.0, 0.18) : Qt.rgba(1.0, 1.0, 1.0, 0.10);
        }
        if (biometricState === 3) {
            return Qt.rgba(0.35, 0.80, 0.55, 0.18);
        }
        return Qt.rgba(0.0, 0.0, 0.0, 0.22);
    }

    border.width: 1
    border.color: {
        if (hasError) {
            return Qt.rgba(0.95, 0.62, 0.38, 0.85);
        }
        if (biometricState === 2) {
            return hoverArea.containsMouse ? Qt.rgba(1.0, 1.0, 1.0, 0.38) : Qt.rgba(1.0, 1.0, 1.0, 0.20);
        }
        if (biometricState === 3) {
            return Qt.rgba(0.45, 0.88, 0.62, 0.55);
        }
        return Qt.rgba(1.0, 1.0, 1.0, 0.12);
    }

    Behavior on color {
        ColorAnimation {
            duration: Kirigami.Units.shortDuration
        }
    }

    Behavior on border.color {
        ColorAnimation {
            duration: Kirigami.Units.shortDuration
        }
    }

    transform: Translate {
        id: shakeTranslate
        x: 0
    }

    Accessible.role: biometricState === 2 ? Accessible.Button : Accessible.StatusBar
    Accessible.name: statusLabel.text

    function showError(msg) {
        errorText = (msg && msg.length > 0)
            ? msg
            : i18ndc("plasma-desktop-sddm-theme", "@info:status", "Fingerprint not recognized");
        hasError = true;
        errorResetTimer.restart();
        shakeAnimation.restart();
    }

    function showInfo(msg) {
        infoText = msg || "";
    }

    RowLayout {
        id: pillLayout
        anchors.centerIn: parent
        spacing: Kirigami.Units.smallSpacing

        Item {
            id: iconHolder
            implicitWidth: Kirigami.Units.iconSizes.smallMedium
            implicitHeight: Kirigami.Units.iconSizes.smallMedium
            Layout.alignment: Qt.AlignVCenter
            opacity: (!root.hasError && root.biometricState === 2) ? 0.6 : 1.0

            Behavior on opacity {
                NumberAnimation {
                    duration: Kirigami.Units.shortDuration
                }
            }

            Image {
                id: fingerprintIcon
                anchors.fill: parent
                source: Qt.resolvedUrl("fingerprint.svg")
                sourceSize.width: width
                sourceSize.height: height
                fillMode: Image.PreserveAspectFit
                smooth: true
                opacity: 1.0
            }

            SequentialAnimation {
                id: breathingAnimation
                running: root.visible && root.biometricState === 1 && !root.hasError
                loops: Animation.Infinite
                onRunningChanged: {
                    if (!running) {
                        fingerprintIcon.opacity = 1.0;
                    }
                }
                NumberAnimation {
                    target: fingerprintIcon
                    property: "opacity"
                    from: 1.0
                    to: 0.45
                    duration: 1200
                    easing.type: Easing.InOutSine
                }
                NumberAnimation {
                    target: fingerprintIcon
                    property: "opacity"
                    from: 0.45
                    to: 1.0
                    duration: 1200
                    easing.type: Easing.InOutSine
                }
            }
        }

        PlasmaComponents3.Label {
            id: statusLabel
            Layout.alignment: Qt.AlignVCenter
            Layout.maximumWidth: Kirigami.Units.gridUnit * 15
            wrapMode: Text.WordWrap
            textFormat: Text.PlainText
            font.pointSize: Math.max(Kirigami.Theme.defaultFont.pointSize - 1, 8)
            color: {
                if (root.hasError) {
                    return "#f7b28a";
                }
                if (root.biometricState === 2) {
                    return Qt.rgba(0.94, 0.94, 0.95, hoverArea.containsMouse ? 1.0 : 0.78);
                }
                if (root.biometricState === 3) {
                    return "#b8f2cf";
                }
                return "#eff0f1";
            }
            text: {
                if (root.hasError) {
                    return root.errorText;
                }
                if (root.biometricState === 1) {
                    return root.infoText.length > 0
                        ? root.infoText
                        : i18ndc("plasma-desktop-sddm-theme", "@info:status", "Touch fingerprint sensor or enter password");
                }
                if (root.biometricState === 2) {
                    return i18ndc("plasma-desktop-sddm-theme", "@info:status", "Fingerprint paused \u2014 click to scan");
                }
                if (root.biometricState === 3) {
                    return i18ndc("plasma-desktop-sddm-theme", "@info:status", "Fingerprint recognized");
                }
                return "";
            }
        }
    }

    MouseArea {
        id: hoverArea
        anchors.fill: parent
        enabled: root.biometricState === 2
        hoverEnabled: true
        cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
        onClicked: root.rearmRequested()
    }

    SequentialAnimation {
        id: shakeAnimation
        loops: 1
        PropertyAction {
            target: shakeTranslate
            property: "x"
            value: 0
        }
        NumberAnimation {
            target: shakeTranslate
            property: "x"
            to: -6
            duration: 45
            easing.type: Easing.OutQuad
        }
        NumberAnimation {
            target: shakeTranslate
            property: "x"
            to: 6
            duration: 65
            easing.type: Easing.InOutQuad
        }
        NumberAnimation {
            target: shakeTranslate
            property: "x"
            to: -4
            duration: 60
            easing.type: Easing.InOutQuad
        }
        NumberAnimation {
            target: shakeTranslate
            property: "x"
            to: 4
            duration: 50
            easing.type: Easing.InOutQuad
        }
        NumberAnimation {
            target: shakeTranslate
            property: "x"
            to: 0
            duration: 40
            easing.type: Easing.OutQuad
        }
    }

    Timer {
        id: errorResetTimer
        interval: 2800
        repeat: false
        onTriggered: {
            root.hasError = false;
            root.errorText = "";
        }
    }

    Connections {
        target: root.hasBiometricApi ? sddm : null
        function onBiometricInfoMessage(message) {
            root.showInfo(message);
        }
        function onBiometricErrorMessage(message) {
            root.showError(message);
        }
        function onBiometricStateChanged(state) {
            if (state === 3) {
                errorResetTimer.stop();
                root.hasError = false;
                root.errorText = "";
                root.infoText = "";
            } else if (state === 0 || state === 2) {
                root.infoText = "";
            }
        }
    }
}
