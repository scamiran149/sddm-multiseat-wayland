#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd -- "${SCRIPT_DIR}/.." && pwd)"
DEB_PATH="${REPO_DIR}/../sddm_0.21.0+git20261118.d0937bc-1ubuntu1~multiseat3~biometric1_amd64.deb"
CONF_DIR="/etc/sddm.conf.d"
CONF_PATH="${CONF_DIR}/30-biometric.conf"

if [[ "${EUID}" -ne 0 ]]; then
    echo "deploy-host.sh: error: must be run as root (use sudo)" >&2
    exit 1
fi

if [[ ! -f "${SCRIPT_DIR}/pam-tpm-authtok/pam_tpm_authtok.so" ]]; then
    echo "deploy-host.sh: error: pam_tpm_authtok.so missing; run 'make -C ${SCRIPT_DIR}/pam-tpm-authtok' as your normal user first" >&2
    exit 1
fi

if [[ ! -f "${DEB_PATH}" ]]; then
    echo "deploy-host.sh: error: package not found: ${DEB_PATH}" >&2
    exit 1
fi

# Snapshot stock PAM hashes so we can prove they remain untouched.
SDDM_PAM_BEFORE=""
COMMON_AUTH_BEFORE=""
if [[ -f /etc/pam.d/sddm ]]; then
    SDDM_PAM_BEFORE="$(sha256sum /etc/pam.d/sddm | awk '{print $1}')"
fi
if [[ -f /etc/pam.d/common-auth ]]; then
    COMMON_AUTH_BEFORE="$(sha256sum /etc/pam.d/common-auth | awk '{print $1}')"
fi

echo "==> Installing pam_tpm_authtok.so and tpm-kwallet-seal..."
"${SCRIPT_DIR}/pam-tpm-authtok/install.sh"

echo "==> Installing kubuntu-fprint SDDM theme..."
"${SCRIPT_DIR}/themes/kubuntu-fprint/install.sh"

echo "==> Installing SDDM package (without restarting sddm.service)..."
dpkg -i "${DEB_PATH}"
apt-mark hold sddm

echo "==> Writing ${CONF_PATH} (0644 root:root)..."
install -d -m 0755 -o root -g root "${CONF_DIR}"
TMP_CONF="$(mktemp "${CONF_DIR}/.30-biometric.conf.XXXXXX")"
trap 'rm -f "${TMP_CONF}"' EXIT
cat > "${TMP_CONF}" <<'EOF'
[Theme]
Current=kubuntu-fprint

[Biometric]
EnableFingerprint=true
PamService=sddm-fingerprint
AllowedSeats=seat0
EOF
chmod 0644 "${TMP_CONF}"
chown root:root "${TMP_CONF}"
mv -f "${TMP_CONF}" "${CONF_PATH}"

echo "==> Verifying stock PAM files are untouched..."
if [[ -n "${SDDM_PAM_BEFORE}" ]]; then
    SDDM_PAM_AFTER="$(sha256sum /etc/pam.d/sddm | awk '{print $1}')"
    if [[ "${SDDM_PAM_BEFORE}" != "${SDDM_PAM_AFTER}" ]]; then
        echo "deploy-host.sh: ERROR: /etc/pam.d/sddm changed unexpectedly!" >&2
        exit 1
    fi
fi
if [[ -n "${COMMON_AUTH_BEFORE}" ]]; then
    COMMON_AUTH_AFTER="$(sha256sum /etc/pam.d/common-auth | awk '{print $1}')"
    if [[ "${COMMON_AUTH_BEFORE}" != "${COMMON_AUTH_AFTER}" ]]; then
        echo "deploy-host.sh: ERROR: /etc/pam.d/common-auth changed unexpectedly!" >&2
        exit 1
    fi
fi

echo "==> Verifying installed artifacts..."
for f in \
    /etc/pam.d/sddm-fingerprint \
    /usr/lib/x86_64-linux-gnu/security/pam_tpm_authtok.so \
    /usr/local/sbin/tpm-kwallet-seal \
    /usr/share/sddm/themes/kubuntu-fprint/Main.qml \
    /usr/bin/sddm \
    /usr/bin/sddm-greeter-qt6 \
    /usr/lib/x86_64-linux-gnu/sddm/sddm-helper \
    "${CONF_PATH}"; do
    if [[ ! -f "${f}" ]]; then
        echo "deploy-host.sh: ERROR: expected installed file missing: ${f}" >&2
        exit 1
    fi
done

echo "==> Running offscreen greeter verification against installed binary & theme..."
GREETER_LOG="$(mktemp)"
trap 'rm -f "${TMP_CONF}" "${GREETER_LOG}"' EXIT
set +e
QT_QPA_PLATFORM=offscreen timeout -s TERM 3 /usr/bin/sddm-greeter-qt6 --test-mode --theme /usr/share/sddm/themes/kubuntu-fprint >"${GREETER_LOG}" 2>&1
GREETER_RC=$?
set -e
cat "${GREETER_LOG}"
if [[ "${GREETER_RC}" -ne 0 && "${GREETER_RC}" -ne 124 ]]; then
    echo "deploy-host.sh: ERROR: installed sddm-greeter-qt6 exited with ${GREETER_RC}" >&2
    exit 1
fi
if ! grep -Fq "Loading file:///usr/share/sddm/themes/kubuntu-fprint/Main.qml..." "${GREETER_LOG}"; then
    echo "deploy-host.sh: ERROR: installed theme Main.qml was not loaded!" >&2
    exit 1
fi
if grep -Eq "Fallback to embedded theme|QQmlError|ReferenceError|TypeError" "${GREETER_LOG}"; then
    echo "deploy-host.sh: ERROR: QML error or fallback detected!" >&2
    exit 1
fi

echo "==> Done! sddm.service was NOT restarted (your live session is safe)."
echo "    Optional next step to unlock KWallet on fingerprint login:"
echo "      sudo /usr/local/sbin/tpm-kwallet-seal"
echo "    Reboot or log out to VT/restart sddm when you are ready to test the new greeter."
