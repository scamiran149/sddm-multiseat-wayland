#!/usr/bin/env bash
set -euo pipefail

SRC_DIR="$(cd "$(dirname "$0")" && pwd)"
DEST_DIR="${1:-/usr/share/sddm/themes/kubuntu-fprint}"
BASE_DIR="/usr/share/sddm/themes/kubuntu"

THEME_FILES=(
    Background.qml
    BiometricIndicator.qml
    KeyboardButton.qml
    Login.qml
    Main.qml
    Messages.sh
    SessionButton.qml
    default-logo.svg
    fingerprint.svg
    metadata.desktop
    theme.conf
)

ASSET_FILES=(
    kubuntu_2604-gear-dark-horiz.png
    preview.png
)

for f in "${THEME_FILES[@]}"; do
    if [[ ! -f "${SRC_DIR}/${f}" ]]; then
        echo "Missing theme file: ${SRC_DIR}/${f}" >&2
        exit 1
    fi
done

if [[ ! -f "${SRC_DIR}/faces/.face.icon" ]]; then
    echo "Missing face icon: ${SRC_DIR}/faces/.face.icon" >&2
    exit 1
fi

install -d -m 0755 "${DEST_DIR}" "${DEST_DIR}/faces"

for f in "${THEME_FILES[@]}"; do
    install -m 0644 "${SRC_DIR}/${f}" "${DEST_DIR}/${f}"
done

install -m 0644 "${SRC_DIR}/faces/.face.icon" "${DEST_DIR}/faces/.face.icon"

for asset in "${ASSET_FILES[@]}"; do
    if [[ -f "${BASE_DIR}/${asset}" ]]; then
        ln -sfn "${BASE_DIR}/${asset}" "${DEST_DIR}/${asset}"
    fi
done

echo "Installed kubuntu-fprint theme to ${DEST_DIR}"
