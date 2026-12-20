# kubuntu-fprint SDDM Theme

Plasma 6 Breeze / Kubuntu SDDM theme (`Theme-Id=kubuntu-fprint`, `Theme-API=2.0`, `QtVersion=6`, `Version=26.04.1`) with a built-in parallel fingerprint status pill driven by the fork's `sddm` biometric API.

## Overview

- **`Main.qml`**: Main Plasma 6 Breeze / Kubuntu greeter layout hosting the `Login` view, clock, wallpaper fader, virtual keyboard loader, session/keyboard/battery footer, and `sddm` login/information signal handlers.
- **`Login.qml`**: Manages user selection, password submission, and automatic parallel biometric synchronization via `syncBiometric()` (`sddm.startBiometric(username, sessionIndex)` / `sddm.stopBiometric()`). Triggers on the primary screen when the active user or session changes, username editing completes, the `StackView` activates, the UI wakes from fadeout while paused, or `biometricAvailableChanged` fires. Also wires `BiometricIndicator.onRearmRequested`.
- **`BiometricIndicator.qml`**: Non-focusable pill indicator reacting to `sddm.biometricState`, `sddm.biometricInfoMessage`, and `sddm.biometricErrorMessage` (automatically hidden if the `sddm` context object does not expose `startBiometric`):
  - `0` (`BiometricIdle`): hidden unless displaying a transient error.
  - `1` (`BiometricRunning`): breathing fingerprint animation with `"Touch fingerprint sensor or enter password"` (or the latest `biometricInfoMessage`).
  - `2` (`BiometricPaused`): clickable pill (`"Fingerprint paused — click to scan"`) that emits `rearmRequested()`.
  - `3` (`BiometricAuthenticated`): green confirmation pill (`"Fingerprint recognized"`).
  - Errors trigger a horizontal shake animation and auto-clear after 2.8 seconds.
- **`fingerprint.svg`**: Scalable fingerprint icon rendered inside `BiometricIndicator.qml`.

## Installation

Install the theme into `/usr/share/sddm/themes/kubuntu-fprint` (or pass a custom destination directory as the first argument):

```bash
sudo ./install.sh
```

The installer copies all theme files and `faces/.face.icon`, and symlinks `kubuntu_2604-gear-dark-horiz.png` and `preview.png` from `/usr/share/sddm/themes/kubuntu` when present.

To activate the theme alongside parallel biometric authentication, set `Current=kubuntu-fprint` under `[Theme]` in `/etc/sddm.conf.d/30-biometric.conf` (handled automatically by `extras/deploy-host.sh`).

## Testing

Lint the QML files:

```bash
qmllint /usr/share/sddm/themes/kubuntu-fprint/*.qml
```

Preview the theme using SDDM's test mode:

```bash
sddm-greeter-qt6 --test-mode --theme /usr/share/sddm/themes/kubuntu-fprint
```

> **Note:** `--test-mode` runs without a live `sddm` daemon socket, so pressing Enter after typing a password waits indefinitely. Press `Alt+F4` to exit the preview window. In `--test-mode`, `sddm.simulateBiometricEvent(kind, message)` is available with `kind` set to `"listening"`, `"info"`, `"error"`, `"timeout"`, or `"success"`.
