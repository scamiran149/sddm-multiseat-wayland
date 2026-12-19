#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
TEST_USER="$(id -un)"
TEST_UID="$(id -u)"

TMP_ROOT="$(mktemp -d /tmp/pam-tpm-test-XXXXXX)"
cleanup() {
    rm -rf -- "$TMP_ROOT"
}
trap cleanup EXIT INT TERM

CONF_DIR="$TMP_ROOT/pam.d"
CRED_DIR="$TMP_ROOT/creds"
ALT_CRED_DIR="$TMP_ROOT/alt-creds"
CTRL_FILE="$TMP_ROOT/bio.ctrl"
OUT_FILE="$TMP_ROOT/verify.out"
SECRET_FILE="$TMP_ROOT/secret.bin"
NEW_SECRET_FILE="$TMP_ROOT/secret-new.bin"
LOG_FILE="$TMP_ROOT/chain.log"

mkdir -m 0700 -p "$CONF_DIR" "$CRED_DIR" "$ALT_CRED_DIR"

pass() {
    printf '[PASS] %s\n' "$1"
}

fail() {
    printf '[FAIL] %s\n' "$1" >&2
    if [[ -f "$LOG_FILE" ]]; then
        printf '--- chain log ---\n' >&2
        cat -- "$LOG_FILE" >&2
        printf '-----------------\n' >&2
    fi
    exit 1
}

write_ctrl() {
    local msg="$1"
    local tmp_ctrl="$CTRL_FILE.tmp"
    printf '%s\n' "$msg" > "$tmp_ctrl"
    mv -f -- "$tmp_ctrl" "$CTRL_FILE"
}

wait_for_log_line() {
    local pattern="$1"
    local timeout_ticks=100 # 100 * 0.05s = 5s
    for ((i = 0; i < timeout_ticks; i++)); do
        if [[ -f "$LOG_FILE" ]] && grep -Fq -- "$pattern" "$LOG_FILE"; then
            return 0
        fi
        sleep 0.05
    done
    return 1
}

assert_file_content() {
    local path="$1"
    local expected="$2"
    [[ -f "$path" ]] || fail "expected file $path to exist"
    local actual
    actual="$(cat -- "$path")"
    [[ "$actual" == "$expected" ]] || fail "expected '$expected' in $path, got '$actual'"
}

# Preconditions
for bin in pam_tpm_authtok.so pam_mock_biometric.so pam_verify_authtok.so pam_chain_test; do
    [[ -e "$SCRIPT_DIR/$bin" ]] || fail "missing build artifact $bin (run make first)"
done
[[ -c /dev/tpmrm0 ]] || fail "/dev/tpmrm0 device not present"

TPM_STATUS="$(systemd-analyze has-tpm2 2>/dev/null | head -n 1 || true)"
[[ "$TPM_STATUS" == "yes" ]] || fail "systemd-analyze has-tpm2 reported '$TPM_STATUS' (expected 'yes')"
pass "Hardware TPM2 device /dev/tpmrm0 present (systemd-analyze has-tpm2: yes)"

# Determine key mode (systemd 259 requires host+tpm2 in --uid= scoped mode).
KEY_MODE="host+tpm2"
printf 'Using systemd-creds key_mode=%s for --uid=%s scoped credential\n' "$KEY_MODE" "$TEST_UID"

# Generate synthetic random secrets (never echoed or hardcoded).
umask 0077
head -c 24 /dev/urandom | base64 | tr -d '\n' > "$SECRET_FILE"
head -c 24 /dev/urandom | base64 | tr -d '\n' > "$NEW_SECRET_FILE"

systemd-creds encrypt \
    --with-key="$KEY_MODE" \
    --newline=no \
    --uid="$TEST_UID" \
    --name="kwallet-${TEST_USER}" \
    "$SECRET_FILE" "$CRED_DIR/${TEST_USER}.cred"
chmod 0600 "$CRED_DIR/${TEST_USER}.cred"
pass "Encrypted synthetic secret via systemd-creds (--with-key=$KEY_MODE --uid=$TEST_UID)"

# Build PAM stack configs
cat > "$CONF_DIR/pam-bio-tpm" <<EOF
auth requisite $SCRIPT_DIR/pam_mock_biometric.so ctrl_file=$CTRL_FILE timeout=10
auth optional  $SCRIPT_DIR/pam_tpm_authtok.so cred_dir=$CRED_DIR key_mode=$KEY_MODE allow_test_owner
auth required  $SCRIPT_DIR/pam_verify_authtok.so out_file=$OUT_FILE expect_file=$SECRET_FILE
EOF

cat > "$CONF_DIR/pam-bio-tpm-new" <<EOF
auth requisite $SCRIPT_DIR/pam_mock_biometric.so ctrl_file=$CTRL_FILE timeout=10
auth optional  $SCRIPT_DIR/pam_tpm_authtok.so cred_dir=$CRED_DIR key_mode=$KEY_MODE allow_test_owner
auth required  $SCRIPT_DIR/pam_verify_authtok.so out_file=$OUT_FILE expect_file=$NEW_SECRET_FILE
EOF

cat > "$CONF_DIR/pam-bio-timeout" <<EOF
auth requisite $SCRIPT_DIR/pam_mock_biometric.so ctrl_file=$CTRL_FILE timeout=1
auth optional  $SCRIPT_DIR/pam_tpm_authtok.so cred_dir=$CRED_DIR key_mode=$KEY_MODE allow_test_owner
auth required  $SCRIPT_DIR/pam_verify_authtok.so out_file=$OUT_FILE expect_file=$SECRET_FILE
EOF

cat > "$CONF_DIR/pam-tpm-only" <<EOF
auth optional  $SCRIPT_DIR/pam_tpm_authtok.so cred_dir=$CRED_DIR key_mode=$KEY_MODE allow_test_owner
auth required  $SCRIPT_DIR/pam_verify_authtok.so out_file=$OUT_FILE expect_file=$SECRET_FILE
EOF

cat > "$CONF_DIR/pam-tpm-strict-owner" <<EOF
auth optional  $SCRIPT_DIR/pam_tpm_authtok.so cred_dir=$CRED_DIR key_mode=$KEY_MODE
auth required  $SCRIPT_DIR/pam_verify_authtok.so out_file=$OUT_FILE expect_file=$SECRET_FILE
EOF

cat > "$CONF_DIR/pam-tpm-chauthtok" <<EOF
password required $SCRIPT_DIR/pam_verify_authtok.so set_file=$NEW_SECRET_FILE
password optional $SCRIPT_DIR/pam_tpm_authtok.so cred_dir=$CRED_DIR key_mode=$KEY_MODE allow_test_owner
EOF

# Test (a): Real TPM2 round-trip + info/error/success conversation callbacks
rm -f -- "$CTRL_FILE" "$OUT_FILE" "$LOG_FILE"
"$SCRIPT_DIR/pam_chain_test" "$CONF_DIR" pam-bio-tpm "$TEST_USER" > "$LOG_FILE" 2>&1 &
TEST_PID=$!

wait_for_log_line "CONV_INFO:Touch fingerprint sensor" || { kill "$TEST_PID" 2>/dev/null || true; fail "missing initial Touch fingerprint sensor message"; }
write_ctrl "info:Place finger flat"
wait_for_log_line "CONV_INFO:Place finger flat" || { kill "$TEST_PID" 2>/dev/null || true; fail "missing CONV_INFO:Place finger flat"; }
write_ctrl "error:Sensor dirty, try again"
wait_for_log_line "CONV_ERROR:Sensor dirty, try again" || { kill "$TEST_PID" 2>/dev/null || true; fail "missing CONV_ERROR:Sensor dirty, try again"; }
write_ctrl "success"

wait "$TEST_PID" || fail "test (a) exited non-zero"
grep -Fq "PAM_SUCCESS" "$LOG_FILE" || fail "test (a) did not report PAM_SUCCESS"
assert_file_content "$OUT_FILE" "MATCH"
pass "(a) TPM2 round-trip + info/error/success callbacks matched PAM_AUTHTOK exactly"

# Test (b): Biometric failure blocks stack and never populates PAM_AUTHTOK
rm -f -- "$CTRL_FILE" "$OUT_FILE" "$LOG_FILE"
"$SCRIPT_DIR/pam_chain_test" "$CONF_DIR" pam-bio-tpm "$TEST_USER" > "$LOG_FILE" 2>&1 &
TEST_PID=$!

wait_for_log_line "CONV_INFO:Touch fingerprint sensor" || { kill "$TEST_PID" 2>/dev/null || true; fail "test (b) missing initial prompt"; }
write_ctrl "fail"

if wait "$TEST_PID"; then
    fail "test (b) unexpectedly succeeded on biometric fail"
fi
grep -Fq "PAM_AUTH_ERR" "$LOG_FILE" || fail "test (b) did not report PAM_AUTH_ERR"
[[ ! -e "$OUT_FILE" ]] || fail "test (b) reached pam_verify_authtok.so despite requisite failure"
pass "(b) Biometric failure (requisite) aborted stack before TPM decryption"

# Test (c): Unsafe 0644 permission rejected with PAM_IGNORE; PAM_AUTHTOK unset
rm -f -- "$CTRL_FILE" "$OUT_FILE" "$LOG_FILE"
chmod 0644 "$CRED_DIR/${TEST_USER}.cred"
"$SCRIPT_DIR/pam_chain_test" "$CONF_DIR" pam-bio-tpm "$TEST_USER" > "$LOG_FILE" 2>&1 &
TEST_PID=$!

wait_for_log_line "CONV_INFO:Touch fingerprint sensor" || { kill "$TEST_PID" 2>/dev/null || true; fail "test (c) missing initial prompt"; }
write_ctrl "success"

wait "$TEST_PID" || fail "test (c) exited non-zero (must PAM_IGNORE, never block login)"
assert_file_content "$OUT_FILE" "UNSET"
chmod 0600 "$CRED_DIR/${TEST_USER}.cred"
pass "(c) Mode 0644 credential rejected with PAM_IGNORE (PAM_AUTHTOK unset)"

# Test (d): Missing credential returns PAM_IGNORE cleanly
rm -f -- "$CTRL_FILE" "$OUT_FILE" "$LOG_FILE"
mv -- "$CRED_DIR/${TEST_USER}.cred" "$ALT_CRED_DIR/${TEST_USER}.cred"
"$SCRIPT_DIR/pam_chain_test" "$CONF_DIR" pam-tpm-only "$TEST_USER" > "$LOG_FILE" 2>&1 || fail "test (d) exited non-zero"
assert_file_content "$OUT_FILE" "UNSET"
pass "(d) Missing credential returned PAM_IGNORE (PAM_AUTHTOK unset)"

# Test (e): Symlink credential rejected via lstat (!S_ISREG)
rm -f -- "$OUT_FILE" "$LOG_FILE"
ln -s -- "$ALT_CRED_DIR/${TEST_USER}.cred" "$CRED_DIR/${TEST_USER}.cred"
"$SCRIPT_DIR/pam_chain_test" "$CONF_DIR" pam-tpm-only "$TEST_USER" > "$LOG_FILE" 2>&1 || fail "test (e) exited non-zero"
assert_file_content "$OUT_FILE" "UNSET"
rm -f -- "$CRED_DIR/${TEST_USER}.cred"
mv -- "$ALT_CRED_DIR/${TEST_USER}.cred" "$CRED_DIR/${TEST_USER}.cred"
pass "(e) Symlink credential rejected via lstat (PAM_AUTHTOK unset)"

# Test (f): Path traversal username rejected
rm -f -- "$OUT_FILE" "$LOG_FILE"
"$SCRIPT_DIR/pam_chain_test" "$CONF_DIR" pam-tpm-only "../${TEST_USER}" > "$LOG_FILE" 2>&1 || fail "test (f) exited non-zero"
assert_file_content "$OUT_FILE" "UNSET"
pass "(f) Path traversal username rejected (PAM_AUTHTOK unset)"

# Test (g): Non-root owner rejected when allow_test_owner is omitted
if [[ "$TEST_UID" -ne 0 ]]; then
    rm -f -- "$OUT_FILE" "$LOG_FILE"
    "$SCRIPT_DIR/pam_chain_test" "$CONF_DIR" pam-tpm-strict-owner "$TEST_USER" > "$LOG_FILE" 2>&1 || fail "test (g) exited non-zero"
    assert_file_content "$OUT_FILE" "UNSET"
    pass "(g) Non-root credential owner rejected without allow_test_owner"
fi

# Test (h): Biometric timeout returns PAM_AUTHINFO_UNAVAIL
rm -f -- "$CTRL_FILE" "$OUT_FILE" "$LOG_FILE"
if "$SCRIPT_DIR/pam_chain_test" "$CONF_DIR" pam-bio-timeout "$TEST_USER" > "$LOG_FILE" 2>&1; then
    fail "test (h) unexpectedly succeeded on timeout"
fi
grep -Fq "CONV_ERROR:Verification timed out" "$LOG_FILE" || fail "test (h) missing timeout error callback"
grep -Fq "PAM_AUTHINFO_UNAVAIL" "$LOG_FILE" || fail "test (h) did not report PAM_AUTHINFO_UNAVAIL"
[[ ! -e "$OUT_FILE" ]] || fail "test (h) reached pam_verify_authtok.so despite timeout"
pass "(h) Biometric timeout emitted error and returned PAM_AUTHINFO_UNAVAIL"

# Test (i): pam_sm_chauthtok re-seal updates credential atomically
rm -f -- "$CTRL_FILE" "$OUT_FILE" "$LOG_FILE"
"$SCRIPT_DIR/pam_chain_test" --chauthtok "$CONF_DIR" pam-tpm-chauthtok "$TEST_USER" > "$LOG_FILE" 2>&1 || fail "test (i) chauthtok exited non-zero"
MODE_AFTER="$(stat -c '%a' -- "$CRED_DIR/${TEST_USER}.cred")"
[[ "$MODE_AFTER" == "600" ]] || fail "test (i) credential mode changed to $MODE_AFTER (expected 600)"
STRAY_TMP="$(find "$CRED_DIR" -maxdepth 1 -name '*.tmp*' -print -quit)"
[[ -z "$STRAY_TMP" ]] || fail "test (i) left stray temp file: $STRAY_TMP"

"$SCRIPT_DIR/pam_chain_test" "$CONF_DIR" pam-bio-tpm-new "$TEST_USER" > "$LOG_FILE" 2>&1 &
TEST_PID=$!
wait_for_log_line "CONV_INFO:Touch fingerprint sensor" || { kill "$TEST_PID" 2>/dev/null || true; fail "test (i) auth missing initial prompt"; }
write_ctrl "success"
wait "$TEST_PID" || fail "test (i) post-chauthtok auth failed"
assert_file_content "$OUT_FILE" "MATCH"
pass "(i) pam_sm_chauthtok atomically re-sealed credential (mode 0600, new secret MATCH)"

# Test (j): Shell script syntax and CLI help smoke check
bash -n "$SCRIPT_DIR/tpm-kwallet-seal"
bash -n "$SCRIPT_DIR/install.sh"
bash -n "$SCRIPT_DIR/test_pam_tpm.sh"
"$SCRIPT_DIR/tpm-kwallet-seal" --help > /dev/null
pass "(j) Shell scripts pass bash -n and tpm-kwallet-seal --help"

printf 'All PAM + TPM 2.0 tests passed.\n'
