#!/usr/bin/env bash
# A prepared vendor kernel with a matching .config and Module.symvers is required.
set -euo pipefail
if [[ "${HW_ORB_WS2812:-0}" != 1 && "${HW_ORB_M0:-0}" != 1 ]]; then
    echo 'RevF uses GPIO buttons and a fixed power LED. No external board modules selected.'
    exit 0
fi
: "${KERNEL_BUILD:?set KERNEL_BUILD to the prepared ARM kernel build directory}"
: "${CROSS_COMPILE:?set the ARM Linux compiler prefix}"
src="$(cd -- "$(dirname -- "$0")" && pwd)/drivers"
out=${BUILD_DIR:-"$src/../build/drivers"}
mkdir -p "$out"
out=$(cd -- "$out" && pwd)
cp "$src/Makefile" "$out/"
if [[ "${HW_ORB_WS2812:-0}" == 1 ]]; then
    cp "$src/leds-hw-orb-ws2812.c" "$out/"
fi
if [[ "${HW_ORB_M0:-0}" == 1 ]]; then
    : "${MCU_PREFIX:?set the bare-metal arm-none-eabi- compiler prefix}"
    cp "$src/hw_orb_m0_keys.c" "$out/"
    "${MCU_PREFIX}gcc" -mcpu=cortex-m0 -mthumb -ffreestanding -nostdlib -Os \
        -fno-unwind-tables -T "$src/m0/m0-keys.ld" "$src/m0/m0-keys.c" \
        -o "$out/m0-keys.elf"
    "${MCU_PREFIX}objcopy" -O binary "$out/m0-keys.elf" "$out/m0-keys.bin"
    size=$(wc -c <"$out/m0-keys.bin")
    (( size >= 64 && size <= 24576 ))
fi
make -C "$KERNEL_BUILD" ARCH=arm CROSS_COMPILE="$CROSS_COMPILE" \
    M="$out" HW_ORB_M0="${HW_ORB_M0:-0}" HW_ORB_WS2812="${HW_ORB_WS2812:-0}" modules
