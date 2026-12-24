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
if [ -f "$MODDIR/sepolicy.rule" ]; then
  if command -v magiskpolicy >/dev/null 2>&1; then
    magiskpolicy --live --apply "$MODDIR/sepolicy.rule" >/dev/null 2>&1 || true
  elif [ -x /data/adb/magisk/magiskpolicy ]; then
    /data/adb/magisk/magiskpolicy --live --apply "$MODDIR/sepolicy.rule" >/dev/null 2>&1 || true
  elif [ -x /data/adb/ap/bin/magiskpolicy ]; then
    /data/adb/ap/bin/magiskpolicy --live --apply "$MODDIR/sepolicy.rule" >/dev/null 2>&1 || true
  elif command -v ksud >/dev/null 2>&1; then
    ksud sepolicy apply "$MODDIR/sepolicy.rule" >/dev/null 2>&1 || true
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
    if [ -f "$LOG" ]; then
      log_size="$(wc -c < "$LOG" 2>/dev/null || echo 0)"
      if [ "$log_size" -ge 262144 ]; then
        tail -c 65536 "$LOG" > "$LOG.tmp" 2>/dev/null && mv -f "$LOG.tmp" "$LOG"
      fi
    fi
    LD_LIBRARY_PATH="/vendor/lib64:/system/lib64" "$BIN" --socket "$SOCK_DIR/sock" --cert-file "$MODDIR/allowed_certs.txt" >> "$LOG" 2>&1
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
