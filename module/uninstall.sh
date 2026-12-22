#!/system/bin/sh
# Clean teardown when uninstalling samsung_servicemode_bridge.
killall servicemoded 2>/dev/null || true
rm -rf /dev/servicemode_bridge
