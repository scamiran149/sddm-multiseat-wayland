#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PAM_DEST="/usr/lib/x86_64-linux-gnu/security/pam_tpm_authtok.so"
CLI_DEST="/usr/local/sbin/tpm-kwallet-seal"

if [[ "$EUID" -ne 0 ]]; then
    printf 'install.sh: error: must be run as root (use sudo)\n' >&2
    exit 1
fi

if [[ ! -f "$SCRIPT_DIR/pam_tpm_authtok.so" ]]; then
    printf 'install.sh: error: %s/pam_tpm_authtok.so not found; run make first\n' "$SCRIPT_DIR" >&2
    exit 1
fi

if [[ ! -f "$SCRIPT_DIR/tpm-kwallet-seal" ]]; then
    printf 'install.sh: error: %s/tpm-kwallet-seal not found\n' "$SCRIPT_DIR" >&2
    exit 1
fi

install -D -m 0644 -o root -g root "$SCRIPT_DIR/pam_tpm_authtok.so" "$PAM_DEST"
install -D -m 0755 -o root -g root "$SCRIPT_DIR/tpm-kwallet-seal" "$CLI_DEST"

printf 'Installed %s (0644)\n' "$PAM_DEST"
printf 'Installed %s (0755)\n' "$CLI_DEST"
