# AOSP Samsung ServiceMode (APK + Magisk/KernelSU Module)

**Current version:** `0.2.0` (`versionCode=8`)

## Hard Constraints
- Target: Rooted Samsung devices on official/unmodified LineageOS and AOSP Custom ROMs (Magisk, KernelSU, APatch).
- Out of scope: Stock One UI, Shizuku, ROM patches, `libsu` inside the APK, automated EFS/NV writes.
- APK requirements:
  - Ultra-minimal DayNight monospace UI (`dev.servicemode.aosp`, `Theme.DeviceDefault.DayNight`), zero Jetpack Compose, zero Material 3 bloat, zero `INTERNET` permission, zero root requests from the APK.
  - Current debug APK size: **~53 KB** (pure Android SDK 35 Java 17 build, `minSdkVersion="30"`).
- Module requirements:
  - Lives solely in `/data/adb/modules/samsung_servicemode_bridge` (survives in `/data` across A-only LineageOS OTAs; resumes automatically once Magisk/KSU root is restored).
  - Never overwrites `/system_ext/bin/sehradiomanager` or ships device-specific system binary replacements.
  - Runs under SELinux `Enforcing` using a scoped `servicemode_bridge_socket` (`mlstrustedobject`) policy in `module/sepolicy.rule` (covering `magisk`/APatch, `su`, `ksu`, and `rild`/`vendor_rild`/`mtkrild`/`qcrild`/`vendor_qcrild`/`hal_radio_default`).

## Architecture Overview
1. **`android/protocol` (Pure JVM)**
   - Ports `SamsungOemFrameEncoder` (including `ParseKeyValueForModem()` normalization) and `DisplayDecoder` (strict `decode()` with zero-`CharsetDecoder` ASCII fast path + `decodeAuto()` / `decodeFlexible()` fallback for variable row counts, `3500`/`5160`-byte padded Exynos/WIDE frames, 1-byte SIPC `ucNumLine` prefix stripping, normalized stride scoring, and non-ASCII sanitization).
   - Provides `BridgeWireProtocol` for the local Unix socket framing and `ServiceModeMenuParser` for start-of-row bracket menu parsing, `Automatic[1]` band rows, `isAsciiInputScreen()` detection (excluding multi-item menu screens), and `isLiveStatusScreen()` auto-refresh heuristics.
   - Standalone JVM unit tests in `ProtocolTests.java` (**71/71 passing**).

2. **`android/transport` (Android Library)**
   - Single `ServiceModeTransport` contract (`connect`, `probeCapabilities`, `openSession(slot)`, `sendCommand`, `endSession`).
   - Single `ServiceModeTransport` implementation:
     - **`ModuleSocketTransport`:** Persistent Unix domain socket client to `/dev/servicemode_bridge/sock` exposed by `servicemoded`, with `UnsolicitedListener` / `drainIndications()` for `MSG_IND_EVENT` pushes and `disconnect()` cleanup.

3. **`android/app` (Single-Activity UI)**
   - Matches original Samsung ServiceMode layout: full-height high-contrast monospace `ListView` with direct row tap and long-press copy.
   - Top bar: `ServiceMode | LIVE | ⋮` (no bottom button bar; optional `Switch to SIM 2` / `SIM 1` and `"Open *#0011# Basic Info"` / `"Open Main Menu"` live inside Diagnostics).
   - Edge-to-edge ready: uses pure-SDK `WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout()` (API 30+, matching `minSdkVersion="30"`) and wraps the status card in a `ScrollView`.
   - Top-right `⋮` overflow menu (exact order): **`END`**, **`Back`** (`0x5C` / `'\\'`), **`Key Input`** (`Please enter value` dialog with auto-focus keyboard, Enter-to-submit, single-base ASCII/hex code parsing with live `"Will send: ..."` preview, `"Submit with 'S'"` checkbox pre-checked from `isAsciiInputScreen(rows)`, and `"ASCII/Hex codes"` toggle for decimal codes), **`Select`** (sends `raw.charAt(0)` directly), **`Help`**.
   - System Back gesture/button backgrounds the app on the root screen (Main Menu / `*#0011#` Basic Info), reopens cleanly at depth 1 (avoiding unanswered Back in menus like `DEBUG SCREEN`), and sends ServiceMode Back (`\`) on deeper menus (native API 33+ `OnBackInvokedCallback` with `enableOnBackInvokedCallback="true"` on `<application>`).
   - Automatic refresh (no manual toggle), modeled on `ModemServiceMode.apk` `AnalisysString()` / `TmpFixFunc()`: `200 ms` fast poll after keypress/echo, `1500 ms` refresh on live status screens with `FLAG_KEEP_SCREEN_ON` (restored in `onResume()`), tap the `LIVE` badge to toggle `LIVE ↻` ↔ `PAUSED` (long-press for Diagnostics), and auto-close on `"End service mode"`.
   - Zero-module state: diagnostic card explaining whether the module/root is inactive or disabled after a recent ROM OTA.

4. **`daemon/` (`servicemoded` — Standalone ARM64 C++20 Binary + `libservicemode_hidl_shim.so` + `libservicemode_aidl_shim.so`)**
   - **Peer Authentication (`SO_PEERCRED` + APK v2/v3 Cert Pin):**
     - Resolves `(uid -> package)` via `/system/bin/timeout 3 /system/bin/cmd package list packages --user <userId> --uid <fullUid>` and APK path via `/system/bin/timeout 3 /system/bin/cmd package path --user <userId>` (preferring `base.apk`, verifying `/data/app/`, `/system/`, or `/product/` prefix and `uid 0`/`1000` ownership).
     - Verifies the APK signing block (v2/v3/v3.1) SHA-256 in-process against `/data/adb/modules/samsung_servicemode_bridge/allowed_certs.txt` (dynamically reloaded on `st_mtime`/`st_mtim.tv_nsec`/`st_size` change; fails closed if deleted).
     - Caches results by `(uid, /proc/<pid>/stat starttime)` and never caches when `starttime == "0"`.
     - Tracked `module/allowed_certs.txt` is a blank placeholder; `scripts/build-release.sh` automatically pins the release keystore SHA-256 during release builds.
     - Opens the APK once with `O_RDONLY | O_CLOEXEC | O_NOFOLLOW` and checks `S_ISREG` and `uid 0`/`1000` via `fstat(fd)`.
   - **Runtime Device & HAL Probe (`HELLO_RSP`):**
     - Uses `__system_property_get()` and `/sys/fs/selinux/enforce` (no shell popen overhead for properties/SELinux).
     - Detects chipset (`ro.hardware`, `ro.board.platform`) → `qcom` / `exynos` / `mtk` / `unknown`.
     - Scans `/vendor/etc/vintf/manifest.xml`, `/vendor/etc/vintf/manifest/*.xml`, `/odm/etc/vintf/manifest.xml`, and `/odm/etc/vintf/manifest/*.xml` (format-aware for `format="aidl"` vs `format="hidl"`).
     - Probes HIDL `vendor.samsung.hardware.radio.bridge@2.0::ISehBridge`, `@2.1::ISehBridge`, legacy `ISehRadio`, and AIDL `ISehRadioNetwork` / `ISehRadioBridge` via `lshal -i` (falling back to vendor VINTF manifests if `lshal` is missing or times out) and `service list`.
     - Reports `daemonContext`, `rildContext` (`rild`/`mtkrild`/`mtkfusionrild`/`qcrild`/`qcrilNrd`/`rild_exynos`), `socketLabelOk` (live `lgetxattr` check in `--probe-once`), and `lastShimError`.
     - Reports `aidlShimPresent` and `hidlShimPresent`, setting `liveSupported` when either bridge shim matches an active backend, with automatic runtime HIDL → AIDL fallback when `ISehBridge` fails while `ISehRadioBridge` is live.
     - Reports `ownerConflict: false` when a non-conflicting `ISehBridge`/`ISehRadioBridge` backend is present alongside `sehradiomanager`.
   - **Dual Side-Channel Shims (`SehBridgeShim.cpp` + `SehAidlBridgeShim.cpp`):**
     - **HIDL (`libservicemode_hidl_shim.so`):** uses `vendor.samsung.hardware.radio.bridge@2.0::ISehBridge` (`setResponseFunctions` / `sendRequestRaw` / `ISehBridgeResponse` / `ISehBridgeIndication`), coexisting cleanly with `vendor.sehradiomanager`.
     - **AIDL (`libservicemode_aidl_shim.so`):** pure `libbinder_ndk` C-ABI shim (zero `libc++.so`/`libhidlbase.so` dependency) for `vendor.samsung.hardware.radio.bridge.ISehRadioBridge` (V1, `@VintfStability`, `FLAG_ONEWAY | 0x10000000`, verified directly from `vendor.samsung.hardware.radio.bridge-V1-ndk.so`).
     - Implements proper two-level `hidl_vec<hidl_string>` serialization for `kTxInterfaceChain`, `linkToDeath`/`unlinkToDeath` on `baseServices[]`, one-time `ProcessState::initWithMmapSize()`, and idempotent `smd_hidl_attach_responses()`.
     - Accepts both `SOLICITED` (0) and `SOLICITED_ACK_EXP` (2) in `OemRawTransport.h` (ignoring `SOLICITED_ACK` (1)).
     - Forwards unsolicited `ISehBridgeIndication::hookRaw` frames as `MSG_IND_EVENT` (`0x84`) using stream-safe non-blocking writes with a 500 ms `steady_clock` deadline (drops cleanly if `sent == 0`, aborts socket via `shutdown()` if a partial write cannot finish).
     - Per-packet frame logging is disabled by default and enabled via `--verbose` (which also exports `SMD_VERBOSE=1` to the shim).
   - **Socket & Lifecycle Hardening (`servicemoded.cpp`):**
     - Applies `security.selinux` directly via `lsetxattr()` (logging errors with `perror()`), sets `SO_SNDTIMEO` (2s) on client sockets, enforces a strict `5s` `steady_clock` deadline on post-first-byte socket reads, uses a lock-free atomic `SocketClientDeathRegistry`, handles `SIGTERM`/`SIGINT` via `sigaction` (no `SA_RESTART`), polls `serverFd` alongside `clientFd` to reject concurrent clients immediately with `ERR_BUSY`, and recycles `COLD_START_REQUIRED`/`UNVERIFIED_BLOCKED` sessions before loading the shim.
     - `module/service.sh` supervises `servicemoded` with exponential backoff (`1s → 5s → 30s`) and caps `/dev/servicemode_bridge/servicemoded.log` at 256 KB on boot/restart. `module/action.sh` prints live daemon status, SELinux contexts, and probe JSON; `module/uninstall.sh` cleans up `/dev/servicemode_bridge`.

## Local Unix Socket Wire Protocol (`/dev/servicemode_bridge/sock`)
8-byte little-endian header:
- Byte 0: Magic (`0x53` = `'S'`)
- Byte 1: Protocol version (`0x01`)
- Byte 2: Message type:
  - `0x01` `HELLO_REQ` / `0x81` `HELLO_RSP` (UTF-8 JSON probe payload)
  - `0x02` `OPEN_SESSION` (slot `0` or `1`)
  - `0x03` `SEND_RAW` (raw bytes from `SamsungOemFrameEncoder`)
  - `0x04` `CLOSE_SESSION` (optional 1-byte `localOnly = 1` payload for modem-initiated exit)
  - `0x05` `PING` / `0x85` `PONG`
  - `0x83` `FRAME_EVENT` (raw modem screen payload for `DisplayDecoder`)
  - `0x84` `IND_EVENT` (unsolicited `ISehBridgeIndication::hookRaw` frame)
  - `0xFF` `ERROR` (1-byte error code + UTF-8 message)
- Byte 3: Slot index (`0` = SIM 1, `1` = SIM 2, `0xFF` = N/A)
- Bytes 4–7: `uint32_le` payload length (max `65536` bytes)
- Bytes 8..N: Payload bytes

Error codes:
- `0x01` `ERR_BAD_FRAME`
- `0x02` `ERR_AUTH_DENIED`
- `0x03` `ERR_BUSY`
- `0x04` `ERR_NOT_IMPLEMENTED`
- `0x05` `ERR_OWNER_CONFLICT`
- `0x06` `ERR_TIMEOUT`
- `0x07` `ERR_INTERNAL`

## Tests & Builds
- `scripts/build-app.sh` — compiles pure-JVM `ProtocolTests.java` and builds `build/servicemode-debug.apk`.
- `daemon/tests/session_core_tests.cpp` — C++ unit tests for `EngineeringSessionCore` latch and lifecycle invariants (**10/10 passing**).
- `scripts/pack-module.sh` — builds `servicemoded`, `libservicemode_hidl_shim.so` (HIDL `ISehBridge@2.0`), and `libservicemode_aidl_shim.so` (pure `libbinder_ndk.so` C-ABI shim) and packages `build/servicemode-bridge.zip`.
- `scripts/build-release.sh` — builds the unsigned aligned APK, signs a V2+V3 release APK via `apksigner.jar`, pins its SHA-256 cert digest into `module/allowed_certs.txt`, and repacks `build/servicemode-bridge.zip`.
