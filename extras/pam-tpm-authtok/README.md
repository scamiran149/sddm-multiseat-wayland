# pam-tpm-authtok

Hardware TPM 2.0 to KWallet PAM bridge (`pam_tpm_authtok.so`) for passwordless biometric login (e.g., SDDM parallel fingerprint auth), plus the root enrollment CLI (`tpm-kwallet-seal`) and automated Linux-PAM + TPM 2.0 test suite.

## Components

- `pam_tpm_authtok.c` -> `pam_tpm_authtok.so`:
  - `pam_sm_authenticate`: Decrypts `/etc/security/kwallet-tpm/<user>.cred` via `systemd-creds decrypt` into an `mlock()`ed 1024-byte page, sets `PAM_AUTHTOK`, and wipes the buffer with `explicit_bzero()` before unlocking/unmapping. Never blocks login on error (returns `PAM_IGNORE`).
  - `pam_sm_setcred`: Returns `PAM_SUCCESS`.
  - `pam_sm_chauthtok`: On `PAM_UPDATE_AUTHTOK`, re-seals `PAM_AUTHTOK` atomically via `mkostemp` + `fchmod 0600` + `rename` if a credential already exists for `<user>`.
- `tpm-kwallet-seal`: Root CLI tool to enroll, inspect (`--status`), or remove (`--remove`) a user's TPM-sealed credential.
- `pam_mock_biometric.c` -> `pam_mock_biometric.so`: Deterministic test PAM module driven by a control file (`info:<msg>`, `error:<msg>`, `success`, `fail`, or timeout).
- `pam_verify_authtok.c` -> `pam_verify_authtok.so`: Test-only PAM module verifying `PAM_AUTHTOK` inside the PAM stack without exposing secret bytes.
- `pam_chain_test.c` -> `pam_chain_test`: `pam_start_confdir` test harness.
- `test_pam_tpm.sh`: Automated non-root verification suite running on real Linux-PAM and `/dev/tpmrm0`.

## Module Options

- `cred_dir=<path>` (default: `/etc/security/kwallet-tpm`)
- `systemd_creds=<path>` (default: `/usr/bin/systemd-creds`)
- `key_mode=<mode>` (default: `host+tpm2`; allowed: `host`, `tpm2`, `host+tpm2`, `auto`, `auto-initrd`)
- `allow_test_owner`: Unit-test-only flag allowing non-root credential ownership (and UIDs `< 1000`). **Never use in production PAM configs.**

## Security Guarantees

- `PAM_USER` strictly validated against `^[a-z_][a-z0-9_-]{0,31}$`.
- Production mode enforces `pw_uid >= 1000`, `lstat` regular file (no symlinks), mode `(st_mode & 0077) == 0`, and `st_uid == 0`.
- Dedicated anonymous `mmap` buffer locked with `mlock()` (non-root `EPERM` ignored only for unit tests) and wiped with `explicit_bzero()`.
- `execve` uses a minimal environment (`PATH=/usr/bin:/bin`) and a strict 5-second monotonic timeout (`SIGKILL` + `waitpid`).
- Credentials exceeding 1023 bytes or containing embedded NUL bytes are rejected rather than truncated.

## Build, Test, and Install

```bash
make
./test_pam_tpm.sh
sudo ./install.sh
```

## Enrollment

```bash
sudo tpm-kwallet-seal            # enrolls $SUDO_USER
sudo tpm-kwallet-seal --status   # check status without decrypting
sudo tpm-kwallet-seal --remove   # remove enrolled credential
```

## Note on systemd 259 Scoped Credentials

On systemd 259+, `--uid=` scoped credentials require `host+tpm2` (or `host`) and reject `--with-key=tpm2` alone (`Selected key not available in --uid= scoped mode, refusing.`). Both `tpm-kwallet-seal` and `pam_tpm_authtok.so` default to `host+tpm2`, binding credentials to both `/var/lib/systemd/credential.secret` and the hardware TPM 2.0 device.
