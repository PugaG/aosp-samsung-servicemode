#!/system/bin/sh
MODDIR="${0%/*}"
BIN="$MODDIR/bin/servicemoded"
SOCK_DIR="/dev/servicemode_bridge"
LOG="/dev/servicemode_bridge/servicemoded.log"

# Wait for boot completion
while [ "$(getprop sys.boot_completed)" != "1" ]; do
  sleep 2
done

mkdir -p "$SOCK_DIR"
chmod 0755 "$SOCK_DIR"
# Cap log size on /dev tmpfs across boots and restarts (256 KB max)
: > "$LOG"

if [ ! -x "$BIN" ]; then
  echo "servicemoded not executable: $BIN" >> "$LOG"
  exit 1
fi

# Crash-backoff loop: max 5 restarts within 60s
(
  window_start="$(date +%s)"
  restarts=0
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
    fi
    restarts=$((restarts + 1))
    echo "[$(date -Iseconds)] servicemoded exited rc=$rc (restart $restarts/5)" >> "$LOG"
    if [ "$restarts" -ge 5 ]; then
      echo "[$(date -Iseconds)] too many restarts, backing off 60s" >> "$LOG"
      sleep 60
      window_start="$(date +%s)"
      restarts=0
    else
      sleep 2
    fi
  done
) &
