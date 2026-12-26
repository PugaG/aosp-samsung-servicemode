<p align="center">
  <img src="docs/app-icon.svg" width="96" height="96" alt="AOSP Samsung ServiceMode icon" />
</p>

<h1 align="center">AOSP Samsung ServiceMode</h1>

Samsung ServiceMode client and companion Magisk / KernelSU / APatch module for rooted Samsung devices running AOSP-based custom ROMs.

> **Testing status:** Currently only tested on the **Samsung Galaxy A52s 5G (`SM-A528B`, `a52sxq`)** running **LineageOS**. Other devices and ROMs are untested — please open an issue with your Diagnostics output (and `dmesg | grep avc` if applicable) when testing new hardware.

- **APK (`dev.servicemode.aosp`):** pure Android SDK 35 Java 17 build (Android 11+ / API 30+) — zero Jetpack Compose, zero `INTERNET` permission, zero root requests from the app.
- **Bridge module (`samsung_servicemode_bridge`):** flashable zip (`arm64-v8a` only) containing `servicemoded`, `libservicemode_hidl_shim.so` (HIDL `ISehBridge@2.0`), and `libservicemode_aidl_shim.so` (pure `libbinder_ndk.so` AIDL `ISehRadioBridge` V1). Runs under **SELinux Enforcing** and does not modify `/system` or `/vendor`.

<p align="center">
  <img src="docs/screenshot-light.png" width="260" alt="AOSP Samsung ServiceMode light mode" />
  &nbsp;&nbsp;&nbsp;&nbsp;
  <img src="docs/screenshot-dark.png" width="260" alt="AOSP Samsung ServiceMode dark mode" />
</p>

## Why Module + APK?
On AOSP-based ROMs, unprivileged apps are blocked by Android permissions and SELinux from accessing Samsung's vendor radio HALs (`ISehBridge@2.0` / `ISehRadioBridge`) directly. Splitting the project into a small root bridge module and a regular APK keeps root strictly out of the UI:
- The module hosts `servicemoded`, loads the matching HIDL or AIDL shim, and applies minimal `sepolicy.rule` permissions under **SELinux Enforcing** without touching `/system` or `/vendor`.
- The APK talks only over a local Unix socket (`/dev/servicemode_bridge/sock`), requests zero root or `INTERNET` permissions, and is authenticated by `servicemoded` via `SO_PEERCRED` plus its pinned SHA-256 signing certificate.
- Everything stays in `/data/adb/modules/samsung_servicemode_bridge/`, so it survives ROM OTAs once root is restored.

## Installation
1. Download `servicemode.apk` and `servicemode-bridge.zip` from the same [GitHub Release](../../releases).
2. Flash `servicemode-bridge.zip` in **Magisk**, **KernelSU**, or **APatch** and **reboot your device** (required so the module starts `servicemoded` and loads SELinux rules).
3. Install `servicemode.apk`.
4. Open **ServiceMode**.

> **Important:** The APK and `servicemode-bridge.zip` from the same release must be paired because `module/allowed_certs.txt` pins the release APK's SHA-256 signing certificate.

## Troubleshooting
- Tap the **LIVE** badge to pause or resume auto-refresh on live status screens; long-press **LIVE** (or **⋮ → Help → Diagnostics**) to view chipset, HAL backend, `liveSupported`, SELinux contexts, `lastShimError`, and owner status.
- Inside **Diagnostics**, use **Open `*#0011#` Basic Info** / **Open Main Menu** to jump straight between Basic Information and the main ServiceMode menu (and **Switch to SIM 2 / SIM 1** on dual-SIM devices).
- Inside **⋮ → Key Input**, the **Submit with 'S'** checkbox is auto-checked on detected ASCII/string input screens and can be toggled manually on unfamiliar modem prompts.
- If the module appears inactive after an OTA, re-apply root (Magisk/KSU/APatch) and reboot — the module stays in `/data/adb/modules/samsung_servicemode_bridge/`.
- For SELinux denials on untested devices, capture `dmesg | grep avc` alongside the copied Diagnostics payload.

## Building & Releasing
### Local development build (APK + JVM tests)
```bash
ANDROID_HOME=/path/to/android/sdk ./scripts/build-app.sh
```
> For local debug builds, add your debug APK's SHA-256 signing digest to `module/allowed_certs.txt` before packing/flashing the module (the tracked file is intentionally blank).
### Native daemon + shims (requires a LineageOS source tree)
```bash
LOS_ROOT=/path/to/lineage ./scripts/pack-module.sh
```
## License
Licensed under **GPL-3.0-or-later**. See `LICENSE` for full terms.
