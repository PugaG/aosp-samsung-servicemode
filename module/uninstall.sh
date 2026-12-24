#!/system/bin/sh
# Clean teardown when uninstalling samsung_servicemode_bridge.
PIDFILE="/dev/servicemode_bridge/supervisor.pid"
if [ -f "$PIDFILE" ]; then
  SUP_PID="$(cat "$PIDFILE" 2>/dev/null || true)"
  if [ -n "$SUP_PID" ]; then
    case "$(cat "/proc/$SUP_PID/comm" 2>/dev/null || true)" in
      sh|mksh|ash|busybox) kill "$SUP_PID" 2>/dev/null || true ;;
    esac
  fi
fi
killall servicemoded 2>/dev/null || kill $(pidof servicemoded 2>/dev/null) 2>/dev/null || true
rm -rf /dev/servicemode_bridge
