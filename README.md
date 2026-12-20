## INTRODUCTION

[![IRC Network](https://img.shields.io/badge/irc-freenode-blue.svg "IRC Freenode")](https://webchat.freenode.net/?channels=sddm)

SDDM is a modern display manager for X11 and Wayland sessions aiming to
be fast, simple and beautiful.
It uses modern technologies like QtQuick, which in turn gives the designer the ability to
create smooth, animated user interfaces.

SDDM is extremely themeable. We put no restrictions on the user interface design,
it is completely up to the designer. We simply provide a few callbacks to the user interface
which can be used for authentication, suspend etc.

To further ease theme creation we provide some premade components like a textbox,
a combox etc.

There are a few sample themes distributed with SDDM.
They can be used as a starting point for new themes.

## WAYLAND MULTI-SEAT ISOLATION (FORK FEATURE)

Standard SDDM often struggles with multi-seat Wayland due to resource collisions and a lack of process-level isolation for the greeter session. This fork introduces four core architectural changes to ensure stable, concurrent greeters.

### 1. Per-Seat Runtime Directory Isolation
Each greeter receives a dedicated per-seat runtime directory under `/run/sddm/<seat>`, owned by the `sddm` user with mode `0700`. The parent directory `/run/sddm` remains root-owned, preventing symlink attacks and socket precreation by the `sddm` user. When `pam_systemd` provides `XDG_RUNTIME_DIR`, that is used instead; the per-seat directory is created as a fallback only when needed.

### 2. Non-Root D-Bus Session Bus
Each greeter's D-Bus session bus is started by the non-root `sddm-helper-start-wayland` process, not by the root daemon. This replaces the previous design where the root daemon started `dbus-daemon` and then performed a pathname-based `chown()` on the socket inside a writable directory, which was a local privilege-escalation path (root follows symlinks owned by `sddm`). The bus socket is now created inside the greeter's `XDG_RUNTIME_DIR` with per-seat naming, and both compositor and greeter inherit the same `DBUS_SESSION_BUS_ADDRESS`. The helper also owns bus lifecycle and cleanup.

### 3. Deterministic Wayland Sockets
Multi-seat crashes often stem from lockfile collisions in `/run/user/<UID>/` (typically `wayland-0.lock`). This architecture enforces strict socket naming to ensure isolation.
* **Environment Injection:** The daemon injects a seat-specific `WAYLAND_DISPLAY` variable (e.g., `wayland-seat0`, `wayland-seat1`) into the environment of both the compositor and the greeter.
* **Socket Namespace:** By using deterministic names based on the `XDG_SEAT`, multiple greeters can run under the same sddm system user without attempting to acquire the same lockfile.

### 4. Native Compositor Socket Argument
Wayland compositors (like `kwin_wayland`) generally ignore the `WAYLAND_DISPLAY` environment variable when deciding which socket to create as a server.
* **The Bridge:** A patch in `src/helper/waylandhelper.cpp` natively reads the `WAYLAND_DISPLAY` variable from the helper's environment.
* **Native CLI Injection:** The helper dynamically appends `--socket <wayland-seatX>` to the compositor's command-line arguments upon launch. This ensures the server (KWin) creates the exact socket the client (SDDM Greeter) is configured to look for.

### 5. Hardware and Input Routing
The implementation relies on logind and the `XDG_SEAT` variable to handle hardware access.
* **DRM Isolation:** The compositor uses the injected `XDG_SEAT` to identify and claim the correct GPU DRM node.
* **Input Handling:** libinput utilizes the seat assignment to route keyboards, mice, and touchscreens to the correct greeter instance, preventing cross-seat input leakage.

### Configuration (`sddm.conf`)

To enable the Wayland greeter with multi-seat support, you need to configure `sddm.conf` (usually located at `/etc/sddm.conf` or `/etc/sddm.conf.d/`).

You must set the display server to `wayland` in the `[General]` section and provide the appropriate Wayland compositor command in the `[Wayland]` section.

Example configuration:

```ini
[General]
# Set the display server to wayland
DisplayServer=wayland

[Wayland]
# Path to the Wayland compositor to execute when starting the greeter
CompositorCommand=kwin_wayland --drm --no-lockscreen --no-global-shortcuts --locale1

# Optional: Map seats to specific DRM devices if logind routing needs overriding
# SeatDrmOverride=seat0=/dev/dri/card0,seat1=/dev/dri/card1
```

## GREETER IDLE & COMPOSITOR DPMS (FORK FEATURE)

This fork adds configurable inactivity handling to `sddm-greeter` under the `[GreeterIdle]` section of `sddm.conf` (or `/etc/sddm.conf.d/*.conf`):

* `IdleTimeout=600` (default, in seconds): After inactivity, the greeter powers off connected outputs, sets the `logind` session idle hint to `true`, and pauses parallel biometric authentication. Activity resumes the display, clears the idle hint, and re-arms biometric authentication. Set to `0` to disable idle handling.
* `DpmsOffService`, `DpmsOffPath`, `DpmsOffInterface`, `DpmsOffMethod` and `DpmsOnService`, `DpmsOnPath`, `DpmsOnInterface`, `DpmsOnMethod` (all default to empty): When empty (or only partially set), `DpmsManager` uses the native Wayland `KWinDpmsBackend` (`org_kde_kwin_dpms_manager`). When all four `DpmsOff*` and all four `DpmsOn*` keys are specified, `DpmsManager` invokes those D-Bus methods instead (session bus, falling back to system bus, passing boolean `true` for screen off / `false` for screen on — e.g. `org.kde.KWin` `/ScreenSaver` `org.freedesktop.ScreenSaver` `SetActive`, as documented in `data/man/sddm.conf.rst.in`).

## PARALLEL BIOMETRIC AUTHENTICATION & TPM 2.0 KWALLET UNLOCK (FORK FEATURE)

This fork supports non-blocking fingerprint authentication running concurrently alongside normal password entry, plus an optional hardware TPM 2.0 bridge to unlock KWallet and GNOME Keyring on cold-boot biometric login.

### Architecture

* **Dual Concurrent `sddm-helper` Sessions:** `Display` runs two independent `Auth` helpers in parallel: `m_auth` executes stock `/etc/pam.d/sddm` password authentication, while `m_biometricAuth` launches `sddm-helper --service <PamService>` (default `/etc/pam.d/sddm-fingerprint`). Stock `/etc/pam.d/sddm` and `/etc/pam.d/common-auth` remain 100% unmodified.
* **Automatic `fprintd` Enrollment Check:** When the configured biometric PAM service references `pam_fprintd.so`, the daemon queries `net.reactivated.Fprint` (`GetDefaultDevice` on `/net/reactivated/Fprint/Manager` and `ListEnrolledFingers` on `net.reactivated.Fprint.Device`, 1500 ms D-Bus timeout) and skips starting `m_biometricAuth` if no device or enrolled fingers exist for the selected user.
* **Per-Seat Filtering:** Biometric auth is gated by `[Biometric]` `EnableFingerprint`, `AllowedSeats`, and the existence of the configured `PamService` file under `/etc/pam.d` or `/usr/lib/pam.d`.
* **Deferred VT Allocation:** For biometric authentication, `prepareSessionLaunch()` (VT allocation and session environment setup) runs only after `m_biometricAuth` actually wins authentication, preventing idle or cancelled fingerprint helpers from allocating VTs.
* **Fast Pre-Session `SIGTERM` Race Cancellation:** While `sddm-helper` is inside `start()`/`authenticate()`, it installs a `SIGTERM` handler that exits immediately with `Auth::HELPER_AUTH_ERROR` (restoring the normal handler once authenticated), allowing the losing helper to terminate cleanly as soon as the winning method succeeds. Failed-login `/var/log/btmp` logging is skipped whenever `--service` is non-empty so biometric timeouts and cancellations do not spam `btmp`.
* **Idle / DPMS Pause & Resume:** On `[GreeterIdle]` timeout, `GreeterApp` calls `pauseBiometricForIdle()` before powering off outputs; on user activity, it powers outputs back on and calls `resumeBiometricFromIdle()`.

### Configuration (`/etc/sddm.conf.d/30-biometric.conf`)

```ini
[Theme]
Current=kubuntu-fprint

[Biometric]
EnableFingerprint=true
PamService=sddm-fingerprint
AllowedSeats=seat0
```

All three `[Biometric]` keys above also match their compiled-in defaults (`EnableFingerprint=true`, `PamService=sddm-fingerprint`, `AllowedSeats=seat0`).

### QML Theme API (`sddm` context object)

The `sddm` (`GreeterProxy`) context object exposes the following biometric interface to QtQuick themes (see [`src/greeter/GreeterProxy.h`](src/greeter/GreeterProxy.h) and [`src/common/Messages.h`](src/common/Messages.h)):

* **Properties (`Q_PROPERTY`):**
  * `biometricAvailable` (`bool`, notify `biometricAvailableChanged(available)`) — whether biometric auth is enabled and permitted on the current seat.
  * `biometricState` (`int`, notify `biometricStateChanged(state)`) — current `SDDM::BiometricState` value:
    * `0` — `BiometricIdle`
    * `1` — `BiometricRunning`
    * `2` — `BiometricPaused`
    * `3` — `BiometricAuthenticated`
* **Signals:**
  * `biometricAvailableChanged(bool available)`
  * `biometricStateChanged(int state)`
  * `biometricInfoMessage(const QString &message)`
  * `biometricErrorMessage(const QString &message)`
* **Slots / Invokable Methods:**
  * `startBiometric(const QString &user, int sessionIndex)` — start parallel biometric authentication for `user` and session index `sessionIndex` (no-op in `--test-mode`).
  * `stopBiometric()` — cancel any active pre-session biometric helper and return state to `BiometricIdle`.
  * `pauseBiometricForIdle()` / `resumeBiometricFromIdle()` — pause and re-arm biometric authentication across greeter idle transitions.
  * `simulateBiometricEvent(const QString &kind, const QString &message = QString())` (`Q_INVOKABLE`) — `--test-mode` only helper accepting `"listening"`, `"info"`, `"error"`, `"timeout"`, or `"success"`.

See [`extras/themes/kubuntu-fprint/README.md`](extras/themes/kubuntu-fprint/README.md) for the reference Plasma 6 Breeze / Kubuntu theme implementing this API.

### Hardware TPM 2.0 KWallet / Keyring Bridge (`extras/pam-tpm-authtok/`)

Fingerprint authentication alone does not supply a password (`PAM_AUTHTOK`) to unlock KWallet or GNOME Keyring on cold boot. This fork includes `pam_tpm_authtok.so` and the root enrollment CLI `tpm-kwallet-seal`:

* `tpm-kwallet-seal` seals the user's keyring password using `systemd-creds --with-key=host+tpm2` (binding to both `/var/lib/systemd/credential.secret` and the hardware TPM 2.0 device) into `/etc/security/kwallet-tpm/<user>.cred`.
* In `/etc/pam.d/sddm-fingerprint` (`debian/sddm.sddm-fingerprint.pam`), `-auth optional pam_tpm_authtok.so` runs immediately after `auth requisite pam_fprintd.so max-tries=3 timeout=20` and before `-auth optional pam_gnome_keyring.so` and `-auth optional pam_kwallet5.so`. It decrypts into an `mlock()`ed 1024-byte buffer, sets `PAM_AUTHTOK`, wipes the buffer with `explicit_bzero()`, and returns `PAM_IGNORE` on any error so login is never blocked.

See [`extras/pam-tpm-authtok/README.md`](extras/pam-tpm-authtok/README.md) for full details, module options, security guarantees, and test instructions.

### Ubuntu 26.04 Wayland Build & Safe Host Deployment

The Debian packaging targets Wayland-only Ubuntu 26.04 (without legacy X11 hard dependencies). Build and deploy safely without interrupting a live desktop session:

```bash
# 1. Build the SDDM Debian package
dpkg-buildpackage -us -uc -b

# 2. Build the TPM 2.0 KWallet/Keyring PAM module
make -C extras/pam-tpm-authtok

# 3. Install package, PAM module, kubuntu-fprint theme, and /etc/sddm.conf.d/30-biometric.conf
#    (holds sddm, verifies stock /etc/pam.d/sddm & common-auth hashes, runs offscreen greeter check,
#     and does NOT restart sddm.service)
sudo ./extras/deploy-host.sh

# 4. Optional: enroll your password for TPM-backed KWallet/Keyring unlock on fingerprint login
sudo /usr/local/sbin/tpm-kwallet-seal <username>
```

Companion open-source FocalTech `2808:c652` libfprint driver: <https://github.com/scamiran149/libfprint_focaltechc652>.

## SCREENSHOTS

![sample screenshot](https://raw.github.com/sddm/sddm/master/src/greeter/theme/maui.jpg)

## VIDEOS

* [Video background](https://www.youtube.com/watch?v=kKwz2FQcE3c)
* [Maui theme 1](https://www.youtube.com/watch?v=-0d1wkcU9DU)
* [Maui theme 2](https://www.youtube.com/watch?v=dJ28mrOeuNA)

## RESOURCES

* [Issue tracker](https://github.com/sddm/sddm/issues)
* [Wiki](https://github.com/sddm/sddm/wiki)
* [Mailing List](https://groups.google.com/group/sddm-devel)
* IRC channel `#sddm` on [chat.freenode.net](https://webchat.freenode.net?channels=sddm)

## INSTALLATION

Qt >= 5.15.0 is required to use SDDM.

SDDM runs the greeter as a system user named "sddm" whose home directory needs
to be set to `/var/lib/sddm`.

If pam and systemd are available, the greeter will go through logind
which will give it access to drm devices.

Distributions without pam and systemd will need to put the "sddm" user
into the "video" group, otherwise errors regarding GL and drm devices
might be experienced.

## VIRTUAL TERMINALS

SDDM is assumed to start at the tty specified by the cmake variable
SDDM_INITIAL_VT which is an integer and defaults to 1.

If SDDM_INITIAL_VT wasn't available, SDDM will use the next available one
instead.

You can override SDDM_INITIAL_VT if you want to have a different one if,
for example, you were planning on using tty1 for something else.

## LICENSE

Source code of SDDM is licensed under GNU GPL version 2 or later (at your choosing).
QML files are MIT licensed and images are CC BY 3.0.

## TROUBLESHOOTING

### NVIDIA Prime

Add this at the bottom of the Xsetup script:

```sh
if [ -e /sbin/prime-offload ]; then
    echo running NVIDIA Prime setup /sbin/prime-offload, you will need to manually run /sbin/prime-switch to shut down
    /sbin/prime-offload
fi
```

### No User Icon

SDDM reads user icon from either ~/.face.icon or FacesDir/username.face.icon

You need to make sure that SDDM user have permissions to read those files.
In case you don't want to allow other users to access your $HOME you can use
ACLs if your filesystem does support it.

```sh
setfacl -m u:sddm:x /home/username
setfacl -m u:sddm:r /home/username/.face.icon
```

### Custom DPI

In order to set custom DPI for high resolution screens you should configure
Xorg yourself.  An easy way is to pass an additional argument to Xorg.

Edit ``/etc/sddm.conf``, go to the ``X11`` section and change ``ServerArguments`` like this:

```
ServerArguments=-nolisten tcp -dpi 192
```

to set DPI to 192.

As an alternative you can edit Xorg configuration ``xorg.conf``, please refer to the
Xorg documentation.
