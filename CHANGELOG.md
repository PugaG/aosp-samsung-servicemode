# Changelog

## v0.2.0
- Fixed UI freeze after a radio restart (`servicemoded` returned `slot_mismatch` instead of `ERR_RADIO_UNAVAILABLE` when `activeSlot == -1`).
- Sent a fire-and-forget best-effort `EXIT` frame on timeout or rejected RIL request (including slow `OPEN_SESSION`) so the modem is not left stuck in ServiceMode.
- Fixed HIDL `liveSupported` probe returning false when `lshal` hangs or times out by falling back to the vendor VINTF manifest.
- Fixed potential crash when a late startup probe reply arrives after `onDestroy()` (e.g., theme/font-size recreation).
- Fixed ASCII/Hex Key Input to use a single consistent number base per entry (`0x41 54 54` now sends `ATT`, not `A66`) and added a live `"Will send: ..."` preview in the dialog.
- Propagated and logged positive RIL error codes (`:code=<N>`) in `OPEN_SESSION` and `SEND_RAW` failures (hiding internal negative sentinel values like `-1004`).
- Bumped `minSdkVersion` from `28` to `30` (and `d8 --min-api 30` / `customize.sh` API check) to match the Android 11+ requirement of both native shims.
- Increased initial `HELLO_REQ` probe timeout from `5s` to `15s` (keeping `5s` for interactive commands).
- Unified all refresh paths into a single helper with retries; if a refresh keeps failing, closes the daemon session cleanly and shows `"Session interrupted"` so keys cannot be sent to a stale screen.
- Extended post-key screen polling to handle slow modem transitions and ignored row taps while a key/refresh cycle is in flight.
- Added APK ↔ module version comparison in Diagnostics/toast and clearer error card for `HELLO_REQ` errors (e.g., `auth_denied`).
- Added automatic session close after `5s` in the background (`onPause()`, also scheduled if a session finishes opening after leaving the app) and fast auto-reconnect on return.
- Avoided sending Back (`\`) to the modem while on the root main menu (system Back moves the app to the background; `⋮ → Back` shows `"Already at the main menu"`) and reopened cleanly on the main menu when pressing Back from a depth-1 menu (such as `DEBUG SCREEN`, where some modems ignore Back).
- Retried probe on transient socket disconnects (`!mp.reachable`) during quick recents reopen, capped stalled probe retries at `2s`, and set `android:launchMode="singleTask"` to prevent duplicate Activity instances.
- Hardened daemon and shims: lock-free atomic `SocketClientDeathRegistry`, strict `5s` `steady_clock` deadline for post-first-byte socket reads (preventing stalled clients from locking the daemon), atomic `OPEN_SESSION` indication forwarding ordering, `resetAfterRadioRestart()` failure check, `AIBinder_unlinkToDeath()` before `AIBinder_decStrong()` in `SehAidlBridgeShim.cpp`, and single-fd `O_NOFOLLOW` + `fstat()` APK verification in `PeerAuth.h`.
- Aligned `buildProbeJson()` `recommendedHal` priority order with `detectPreferredBackend()`.
- Hardened `service.sh` (`wc -c` sanitization) and `uninstall.sh` (`/proc/$PID/cmdline` check).
- Pinned GitHub Actions in `ci.yml` and `release.yml` to exact commit SHAs and added a version / `versionCode` consistency check across all 8 files.
- Added `.gitattributes` (enforcing LF line endings on scripts/sources) and marked build/module shell scripts executable (`+x`).
- Updated `update.json` to point to this raw `CHANGELOG.md` for Magisk/KernelSU/APatch in-app changelog display.

## v0.1.5
- Added `META-INF/com/google/android/{update-binary,updater-script}` so Magisk Manager flashes the ZIP cleanly.
- Fixed live `sepolicy.rule` fallback for Magisk, KernelSU, and APatch (`ksud sepolicy apply` / `apd sepolicy --live --apply`).
- Reversed `LD_LIBRARY_PATH` and `-rpath` to prefer `/system/lib64` over `/vendor/lib64`.
- Verified `*#0011#` Basic Info entry bytes (`0x04, 0x04, 0x00, 0x00`) and fixed `EARFCN(` telemetry auto-refresh.
- Hardened supervisor PID tracking (`$!` in `service.sh`) and uninstall cleanup (`uninstall.sh`).
