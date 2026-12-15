#!/bin/sh
umask 077
runtime=/run/hw-orb-time
case "${1:-}" in
step|stratum|periodic)
    [ "${stratum:-16}" -gt 0 ] && [ "${stratum:-16}" -lt 16 ] || exit 0
    epoch=$(date +%s)
    [ "$epoch" -ge 1704067200 ] || exit 0
    printf '{"synchronized":true,"unix_seconds":%s,"stratum":%s}\n' "$epoch" "$stratum" > "$runtime/status.new.$$"
    mv "$runtime/status.new.$$" "$runtime/status.json"
    [ "$1" = periodic ] || logger -t hw-orb-time "NTP synchronized; unix_seconds=$epoch; stratum=$stratum"
    ;;
unsync)
    printf '{"synchronized":false}\n' > "$runtime/status.new.$$"
    mv "$runtime/status.new.$$" "$runtime/status.json"
    ;;
esac
