#!/usr/bin/env bash
# Compile board DTS sources with external SDK headers. No images are flashed.
set -euo pipefail
dts="$(cd -- "$(dirname -- "$0")" && pwd)/dts"
out=${BUILD_DIR:-"$dts/../build/dts"}
: "${KERNEL_DIR:?set KERNEL_DIR to an RK3506 Linux tree}"
: "${PANEL_DIR:?set PANEL_DIR to your generated panel directory}"
test -s "$PANEL_DIR/hd62002c40-v1-init-normal.dtsi" || {
    echo 'Missing external panel-init-sequence include' >&2
    exit 1
}
mkdir -p "$out"
hz=${MMC_HZ:-50000000}
case "$hz" in
    25000000|40000000|50000000) ;;
    *) echo 'MMC_HZ must be 25000000, 40000000 or 50000000' >&2; exit 2 ;;
esac
opts=(-DHW_ORB_MMC_HZ="$hz" -I"$PANEL_DIR")
if [[ "${HW_ORB_M0:-0}" == 1 ]]; then opts+=(-DHW_ORB_EXPERIMENTAL_M0); fi
if [[ "${HW_ORB_WS2812:-0}" == 1 ]]; then opts+=(-DHW_ORB_WS2812=1); fi

compile_dts() {
    local name=$1 source=$2 tree=$3 includes=$4
    shift 4
    gcc -E -P -x assembler-with-cpp -nostdinc -undef -D__DTS__ "$@" \
        -I"$tree/$includes" -I"$tree/include" "$source" -o "$out/$name.pre.dts"
    dtc -I dts -O dtb -o "$out/$name.dtb" "$out/$name.pre.dts" \
        2>"$out/$name.log" || { cat "$out/$name.log" >&2; return 1; }
    if [[ -s "$out/$name.log" ]]; then
        echo "$name: review dtc diagnostics in $out/$name.log" >&2
    fi
}
expect() {
    local expected=$1 node=$2 key=$3 fmt=$4 value
    value=$(fdtget -t "$fmt" "$blob" "$node" "$key")
    [[ "$expected" == "$value" ]] || {
        echo "Unexpected $key in $node, expected $expected" >&2
        return 1
    }
}
compile_dts linux "$dts/rk3506g2-hw-orb-lite50-rga.dts" "$KERNEL_DIR" \
    arch/arm/boot/dts "${opts[@]}"
blob="$out/linux.dtb"
mmc=$(fdtget "$blob" /aliases mmc0)
expect 4 "$mmc" bus-width u
expect "$hz" "$mmc" max-frequency u
expect 3300000 /regulator-3v3 regulator-min-microvolt u
expect peripheral /usb@ff740000 dr_mode s
expect host /usb@ff780000 dr_mode s
expect okay /rga@ff610000 status s
spi=/spi@ff130000
if [[ "${HW_ORB_WS2812:-0}" == 1 ]]; then
    expect okay "$spi" status s
    expect hw-orb,ws2812-spi "$spi/rgb@0" compatible s
    expect 2400000 "$spi/rgb@0" spi-max-frequency u
    echo 'Optional WS2812 variant selected'
else
    expect disabled "$spi" status s
    if fdtget -l "$blob" "$spi/rgb@0" >/dev/null 2>&1; then
        echo 'Unexpected LED chain node on RevF' >&2
        exit 1
    fi
    echo 'RevF SPI1 disabled, no LED chain'
fi
# Match the board wiring, resolving controller phandles from the compiled tree.
gpio_handle() {
    local node
    node=$(fdtget "$blob" /aliases "gpio$1")
    fdtget -t u "$blob" "$node" phandle
}
gpio0=$(gpio_handle 0)
gpio1=$(gpio_handle 1)
gpio2=$(gpio_handle 2)
io3v3=$(fdtget -t u "$blob" /regulator-3v3 phandle)
expect "$io3v3" "$mmc" vmmc-supply u
expect "$io3v3" "$mmc" vqmmc-supply u
expect "$gpio1 3 0" /speaker-amplifier sdmode-gpios u
expect "$gpio1 5 0" /regulator-wlan gpio u
expect "$gpio1 6 0" /extcon-usb vbus-gpio u
expect "$gpio0 16 6" /i2c-touch sda-gpios u
expect "$gpio0 17 6" /i2c-touch scl-gpios u
expect "$gpio0 15 0" /i2c-touch/touchscreen@5d irq-gpios u
expect "$gpio0 14 0" /i2c-touch/touchscreen@5d reset-gpios u
expect /serial@ff0a0000 /aliases serial0 s
expect goodix,gt911 /i2c-touch/touchscreen@5d compatible s
panel=/dsi@ff640000/panel@0
expect "$gpio2 0 1" "$panel" reset-gpios u
expect 2 "$panel" dsi,lanes u
expect 420 "$panel/display-timings/timing0" hactive u
expect 960 "$panel/display-timings/timing0" vactive u
expect 360 "$panel" hw-orb,visible-width u
expect 60 "$panel" hw-orb,visible-x-offset u
[[ -n $(fdtget -t bx "$blob" "$panel" panel-init-sequence) ]]
if [[ "${HW_ORB_M0:-0}" == 1 ]]; then
    expect '65011712 65536' /reserved-memory/m0-keys@3e00000 reg u
fi
echo "Linux DTS passed (4-bit eMMC, $hz Hz)"
if [[ -n "${UBOOT_DIR:-}" ]]; then
    compile_dts u-boot "$dts/u-boot/rk3506-hw-orb-uboot.dts" "$UBOOT_DIR" arch/arm/dts
    blob="$out/u-boot.dtb"
    expect 4 /mmc@ff480000 bus-width u
    expect 25000000 /mmc@ff480000 max-frequency u
    expect disabled /spi@ff130000 status s
    expect peripheral /usb@ff740000 dr_mode s
    echo 'U-Boot source DTS passed (4-bit eMMC, 25 MHz)'
fi
