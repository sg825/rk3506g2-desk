#!/bin/sh
# Discovery only. No pairing, association, trust or credentials are changed.
set -eu
case "${1:-}" in
wifi)
    [ -e /sys/class/net/wlan0 ] || exit 2
    base=/run/hw-orb-desktop/scan-$$
    mkdir -p "$base/wpa"
    chmod 0700 "$base" "$base/wpa"
    ctrl=/var/run/wpa_supplicant
    own=0
    cleanup() {
        if [ "$own" = 1 ]; then
            /usr/sbin/wpa_cli -p "$ctrl" -i wlan0 terminate >/dev/null 2>&1 || true
            # Termination is asynchronous; allow the owned socket to disappear.
            n=0
            while [ -S "$ctrl/wlan0" ] && [ "$n" -lt 5 ]; do
                sleep 0.05; n=$((n+1))
            done
        fi
        rm -f "$base/wifi.conf" "$base/wpa.pid"
        rmdir "$base/wpa" "$base" 2>/dev/null || true
    }
    trap cleanup EXIT
    trap 'exit 143' INT TERM
    if ! /usr/sbin/wpa_cli -p "$ctrl" -i wlan0 ping 2>/dev/null | grep -q PONG; then
        ctrl="$base/wpa"
        printf 'ctrl_interface=%s\nupdate_config=0\n' "$ctrl" > "$base/wifi.conf"
        chmod 0600 "$base/wifi.conf"
        own=1
        /usr/sbin/wpa_supplicant -B -P "$base/wpa.pid" -D nl80211 -i wlan0 -c "$base/wifi.conf" >&2 || exit 3
    fi
    n=0
    until /usr/sbin/wpa_cli -p "$ctrl" -i wlan0 ping 2>/dev/null | grep -q PONG; do
        n=$((n+1)); [ "$n" -lt 4 ] || exit 3; sleep 1
    done
    /usr/sbin/wpa_cli -p "$ctrl" -i wlan0 scan | grep -q '^OK$' || exit 3
    printf 'SCAN_READY\n'
    sleep 8
    /usr/sbin/wpa_cli -p "$ctrl" -i wlan0 scan_results | awk 'NR>1 && NF>=4 {print "WIFI\t" $0}'
    printf 'DONE\n'
    ;;
bluetooth)
    /usr/bin/bluetoothctl list | grep -q '^Controller ' || exit 2
    /usr/bin/bluetoothctl --timeout 4 power on >&2 || exit 3
    /usr/bin/bluetoothctl --timeout 9 scan on || exit 3
    # Update names only for devices seen during the live discovery stream.
    /usr/bin/bluetoothctl devices
    printf 'DONE\n'
    ;;
*) exit 2 ;;
esac
