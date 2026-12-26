#!/system/bin/sh
MODDIR="${0%/*}"
BIN="$MODDIR/bin/servicemoded"
SOCK_DIR="/dev/servicemode_bridge"
LOG="/dev/servicemode_bridge/servicemoded.log"

# Wait for boot completion
while [ "$(getprop sys.boot_completed)" != "1" ]; do
  sleep 2
done

# Single-instance guard (must run before truncating the active daemon's log)
if pidof servicemoded >/dev/null 2>&1; then
  exit 0
fi
if [ -f "$SOCK_DIR/supervisor.pid" ]; then
  OLD_SUP="$(cat "$SOCK_DIR/supervisor.pid" 2>/dev/null || true)"
  if [ -n "$OLD_SUP" ]; then
    case "$(cat "/proc/$OLD_SUP/comm" 2>/dev/null || true)" in
      sh|mksh|ash|busybox) exit 0 ;;
    esac
  fi
fi

mkdir -p "$SOCK_DIR"
chmod 0755 "$SOCK_DIR"
# Cap log size on /dev tmpfs across boots and restarts (256 KB max)
: > "$LOG"

if [ ! -x "$BIN" ]; then
  echo "servicemoded not executable: $BIN" >> "$LOG"
  exit 1
fi

# Fallback: ensure sepolicy.rule is loaded even on fresh Magisk/APatch/KSU installs where
# preinit policy wasn't applied on the first boot after flashing.
# Dispatch on $KSU / $APATCH first so stale Magisk binaries never shadow KSU or APatch.
if [ -f "$MODDIR/sepolicy.rule" ]; then
  if [ "${KSU:-}" = "true" ]; then
    if command -v ksud >/dev/null 2>&1; then
      ksud sepolicy apply "$MODDIR/sepolicy.rule" >/dev/null 2>&1 || true
    elif [ -x /data/adb/ksud ]; then
      /data/adb/ksud sepolicy apply "$MODDIR/sepolicy.rule" >/dev/null 2>&1 || true
    elif [ -x /data/adb/ksu/bin/ksud ]; then
      /data/adb/ksu/bin/ksud sepolicy apply "$MODDIR/sepolicy.rule" >/dev/null 2>&1 || true
    fi
  elif [ "${APATCH:-}" = "true" ]; then
    ( [ -x /data/adb/apd ] && /data/adb/apd sepolicy --live --apply "$MODDIR/sepolicy.rule" ) >/dev/null 2>&1 \
      || ( command -v apd >/dev/null 2>&1 && apd sepolicy --live --apply "$MODDIR/sepolicy.rule" ) >/dev/null 2>&1 \
      || ( [ -x /data/adb/ap/bin/magiskpolicy ] && /data/adb/ap/bin/magiskpolicy --live --apply "$MODDIR/sepolicy.rule" ) >/dev/null 2>&1 \
      || ( command -v magiskpolicy >/dev/null 2>&1 && magiskpolicy --live --apply "$MODDIR/sepolicy.rule" ) >/dev/null 2>&1 \
      || true
  elif command -v magiskpolicy >/dev/null 2>&1; then
    magiskpolicy --live --apply "$MODDIR/sepolicy.rule" >/dev/null 2>&1 || true
  elif [ -x /data/adb/magisk/magiskpolicy ]; then
    /data/adb/magisk/magiskpolicy --live --apply "$MODDIR/sepolicy.rule" >/dev/null 2>&1 || true
  elif [ -x /data/adb/apd ]; then
    /data/adb/apd sepolicy --live --apply "$MODDIR/sepolicy.rule" >/dev/null 2>&1 || true
  elif command -v apd >/dev/null 2>&1; then
    apd sepolicy --live --apply "$MODDIR/sepolicy.rule" >/dev/null 2>&1 || true
  elif [ -x /data/adb/ap/bin/magiskpolicy ]; then
    /data/adb/ap/bin/magiskpolicy --live --apply "$MODDIR/sepolicy.rule" >/dev/null 2>&1 || true
  elif command -v ksud >/dev/null 2>&1; then
    ksud sepolicy apply "$MODDIR/sepolicy.rule" >/dev/null 2>&1 || true
  elif [ -x /data/adb/ksud ]; then
    /data/adb/ksud sepolicy apply "$MODDIR/sepolicy.rule" >/dev/null 2>&1 || true
  elif [ -x /data/adb/ksu/bin/ksud ]; then
    /data/adb/ksu/bin/ksud sepolicy apply "$MODDIR/sepolicy.rule" >/dev/null 2>&1 || true
  fi
fi

# Exponential crash-backoff loop: 1s -> 5s -> 30s (capped at 60s on repeated crashes)
(
  window_start="$(date +%s)"
  restarts=0
  delay=1
  while true; do
    if [ ! -x "$BIN" ] || [ -f "$MODDIR/disable" ] || [ -f "$MODDIR/remove" ]; then
      exit 0
    fi
    if [ -f "$LOG" ]; then
      log_size="$(wc -c < "$LOG" 2>/dev/null | tr -d '[:space:]')"
      if [ "${log_size:-0}" -ge 262144 ] 2>/dev/null; then
        tail -c 65536 "$LOG" > "$LOG.tmp" 2>/dev/null && mv -f "$LOG.tmp" "$LOG"
      fi
    fi
    LD_LIBRARY_PATH="/system/lib64:/vendor/lib64" "$BIN" --socket "$SOCK_DIR/sock" --cert-file "$MODDIR/allowed_certs.txt" >> "$LOG" 2>&1
    rc=$?
    now="$(date +%s)"
    elapsed=$((now - window_start))
    if [ "$elapsed" -ge 60 ]; then
      window_start="$now"
      restarts=0
      delay=1
    fi
    restarts=$((restarts + 1))
    echo "[$(date '+%Y-%m-%dT%H:%M:%S')] servicemoded exited rc=$rc (restart $restarts/5, backoff ${delay}s)" >> "$LOG"
    if [ "$restarts" -ge 5 ]; then
      echo "[$(date '+%Y-%m-%dT%H:%M:%S')] too many restarts, backing off 60s" >> "$LOG"
      sleep 60
      window_start="$(date +%s)"
      restarts=0
      delay=1
    else
      sleep "$delay"
      if [ "$delay" -eq 1 ]; then delay=5; else delay=30; fi
    fi
  done
) </dev/null >/dev/null 2>&1 &
echo "$!" > "$SOCK_DIR/supervisor.pid"
