#!/system/bin/sh
SKIPUNZIP=0

if [ "$ARCH" != "arm64" ]; then
  abort "! Unsupported architecture: $ARCH (arm64-v8a required)"
fi

if [ -n "${API:-}" ] && [ "$API" -lt 30 ] 2>/dev/null; then
  abort "! Unsupported Android version (API $API; Android 11 / API 30+ required)"
fi

HAS_SAMSUNG=0
for p in /vendor/lib64/libsec-ril*.so /vendor/lib64/libmtk-ril*.so /vendor/lib64/libril_sem.so /vendor/lib64/vendor.samsung.hardware.radio@2.0.so /vendor/lib64/vendor.samsung.hardware.radio.bridge-V1-ndk.so /vendor/etc/vintf/manifest.xml /vendor/etc/vintf/manifest/*.xml /odm/etc/vintf/manifest.xml /odm/etc/vintf/manifest/*.xml; do
  if [ -e "$p" ]; then
    case "$p" in
      /vendor/etc/vintf/*.xml|/vendor/etc/vintf/manifest/*.xml|/odm/etc/vintf/*.xml|/odm/etc/vintf/manifest/*.xml)
        grep -qi "vendor.samsung.hardware.radio" "$p" 2>/dev/null && HAS_SAMSUNG=1
        ;;
      *)
        HAS_SAMSUNG=1
        ;;
    esac
  fi
done

if [ "$HAS_SAMSUNG" -eq 0 ]; then
  if [ -f /data/local/tmp/servicemode_allow_non_samsung ]; then
    ui_print "! Warning: no Samsung radio HAL markers found (override active)"
  else
    abort "! No Samsung radio HAL markers found in /vendor (touch /data/local/tmp/servicemode_allow_non_samsung to override)"
  fi
fi

set_perm_recursive "$MODPATH/bin" 0 0 0755 0755
if [ -d "$MODPATH/lib64" ]; then
  set_perm_recursive "$MODPATH/lib64" 0 0 0755 0644
fi
set_perm "$MODPATH/service.sh" 0 0 0755
[ -f "$MODPATH/action.sh" ] && set_perm "$MODPATH/action.sh" 0 0 0755
[ -f "$MODPATH/uninstall.sh" ] && set_perm "$MODPATH/uninstall.sh" 0 0 0755
ui_print "- Samsung ServiceMode Bridge installed (v0.2.0, HIDL ISehBridge@2.0 + AIDL ISehRadioBridge V1)"
ui_print "- Note: On A-only devices, OTAs remove root; this module stays in /data/adb/modules and resumes once root is restored."
