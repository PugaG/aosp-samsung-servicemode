#!/system/bin/sh
MODDIR="${0%/*}"
BIN="$MODDIR/bin/servicemoded"
SOCK="/dev/servicemode_bridge/sock"

echo "=== AOSP Samsung ServiceMode Bridge ==="
PID="$(pidof servicemoded 2>/dev/null || true)"
if [ -n "$PID" ]; then
  FIRST_PID="${PID%% *}"
  echo "Daemon PID: $PID"
  echo "Daemon ctx: $(cat "/proc/$FIRST_PID/attr/current" 2>/dev/null || echo unknown)"
else
  echo "Daemon PID: NOT RUNNING"
fi
if [ -S "$SOCK" ]; then
  echo "Socket: $(ls -Z "$SOCK" 2>/dev/null || ls -la "$SOCK")"
else
  echo "Socket: MISSING ($SOCK)"
fi
echo ""
echo "=== Probe ==="
if [ -x "$BIN" ]; then
  LD_LIBRARY_PATH="/system/lib64:/vendor/lib64" "$BIN" --probe-once --cert-file "$MODDIR/allowed_certs.txt"
else
  echo "Binary missing or not executable: $BIN"
fi
LOG="/dev/servicemode_bridge/servicemoded.log"
if [ -f "$LOG" ]; then
  if [ -z "$PID" ] || grep -qiE "failed|error|denied|exited|lsetxattr" "$LOG" 2>/dev/null; then
    echo ""
    echo "=== Log (last 20 lines) ==="
    tail -n 20 "$LOG" 2>/dev/null || true
  fi
fi
