#!/usr/bin/env bash
# Produce a new Buildroot overlay in a local output directory. No target access.
set -euo pipefail
board="$(cd -- "$(dirname -- "$0")" && pwd)"
build=${BUILD_DIR:-"$board/build/arm"}
dest=${1:-"$build/overlay"}
bins=(desktop)
if [[ "${LOCAL_HELPERS:-0}" == 1 ]]; then bins+=(wifi-connect audio-meter); fi
if [[ "${NETWORK_HELPERS:-0}" == 1 ]]; then bins+=(weather-fetch stock-fetch quotes-fetch); fi
if [[ "${CLOUD_VOICE:-0}" == 1 ]]; then bins+=(voice); fi
for name in "${bins[@]}"; do
    file="$build/hw-orb-$name"
    LC_ALL=C readelf -h "$file" | grep -E 'Machine:[[:space:]]+ARM$' >/dev/null || {
        echo "Missing ARM build of hw-orb-$name" >&2
        exit 1
    }
done
mkdir -p "$(dirname -- "$dest")"
# Refuse to populate a pre-existing directory. In particular, disabled optional
# helpers cannot survive from a previous build in the new overlay.
mkdir -- "$dest"
mkdir -p "$dest/usr/local/bin" "$dest/usr/local/libexec" "$dest/etc/init.d"
for name in "${bins[@]}"; do
    subdir=libexec
    if [[ "$name" == desktop ]]; then subdir=bin; fi
    install -m 0755 "$build/hw-orb-$name" "$dest/usr/local/$subdir/"
done
install -m 0755 "$board/lvgl-desktop/radio-scan.sh" "$dest/usr/local/libexec/hw-orb-radio-scan"
install -m 0755 "$board/lvgl-desktop/time-status.sh" "$dest/usr/local/libexec/hw-orb-time-status"
for script in S35hw-orb-hardware S36gt911 S42hw-orb-wifi S43hw-orb-time S99display; do
    install -m 0755 "$board/init/$script" "$dest/etc/init.d/"
done
echo "Created application overlay in $dest"
