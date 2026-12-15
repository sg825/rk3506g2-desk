#!/usr/bin/env bash
# Use external dependencies only. Run host and ARM builds in separate trees.
set -euo pipefail
board=$(cd -- "$(dirname -- "$0")" && pwd)
src="$board/lvgl-desktop"
mode=${1:-host}
case "$mode" in
    host|arm) ;;
    *) echo 'usage: bash build.sh [host|arm]' >&2; exit 2 ;;
esac
build=${BUILD_DIR:-"$board/build/$mode"}
mkdir -p "$build"
build=$(cd -- "$build" && pwd)
cc=gcc
cxx=g++
flags=(-Os -ffunction-sections -fdata-sections)
libs=(-Wl,--gc-sections -lm)
warnings=(-Wall -Wextra -Werror=overflow -Wno-misleading-indentation -Wno-deprecated-declarations)
cmake_opts=()
if [[ "$mode" == arm ]]; then
    : "${CROSS_COMPILE:?set the ARM hard-float compiler prefix, ending with a dash}"
    cc="${CROSS_COMPILE}gcc"
    cxx="${CROSS_COMPILE}g++"
    flags+=(-mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard)
    cmake_opts+=(-DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=arm)
    if [[ -n "${SYSROOT:-}" ]]; then
        flags+=("--sysroot=$SYSROOT")
        cmake_opts+=("-DCMAKE_SYSROOT=$SYSROOT")
    fi
fi

# The three parser tests can be built without curl, LVGL, ALSA or jsmn.
if [[ "$mode" == host ]]; then
    for name in stock quote weather; do
        "$cc" "${flags[@]}" "${warnings[@]}" -D"${name^^}_NO_CURL" \
            "$src/$name-fetch.c" -o "$build/$name-parser" "${libs[@]}"
        "$build/$name-parser" --self-test
    done
    "$cc" "${flags[@]}" "${warnings[@]}" "$src/diagnostics/quote-protocol-test.c" \
        -o "$build/quote-protocol-test" "${libs[@]}"
    "$build/quote-protocol-test"
    if [[ "${PARSERS_ONLY:-0}" == 1 ]]; then exit 0; fi
fi
: "${LVGL_DIR:?set LVGL_DIR to a local LVGL 9.2.2 source directory}"
: "${JSMN_INCLUDE:?set JSMN_INCLUDE to the directory containing jsmn.h}"
[[ -f "$JSMN_INCLUDE/jsmn.h" ]] || { echo 'Missing external jsmn.h' >&2; exit 1; }
# Build only the LVGL library. No dependency download or installation.
cmake -S "$LVGL_DIR" -B "$build/lvgl" "${cmake_opts[@]}" \
    -DCMAKE_C_COMPILER="$cc" -DCMAKE_CXX_COMPILER="$cxx" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS_RELEASE=-DNDEBUG \
    -DCMAKE_C_FLAGS="${flags[*]}" -DLV_CONF_PATH="$src/lv_conf.h" \
    -DLV_CONF_BUILD_DISABLE_EXAMPLES=ON -DLV_CONF_BUILD_DISABLE_DEMOS=ON \
    -DLV_CONF_BUILD_DISABLE_THORVG_INTERNAL=ON
cmake --build "$build/lvgl" --target lvgl --parallel "${JOBS:-4}"

extra=()
backend=()
if [[ -n "${UI_FONT:-}" ]]; then
    font_args=(--ui "$UI_FONT" --output "$build/ui_font.c")
    if [[ -n "${NUMBER_FONT:-}" ]]; then font_args+=(--number "$NUMBER_FONT"); fi
    if [[ -n "${MONO_FONT:-}" ]]; then font_args+=(--mono "$MONO_FONT"); fi
    if [[ "${FULL_CJK:-0}" == 1 ]]; then font_args+=(--full); fi
    python3 "$src/make-font.py" "${font_args[@]}"
    extra+=(-DHWORB_CUSTOM_FONTS "$build/ui_font.c")
else
    echo 'Using Latin-only LVGL fallback. Set UI_FONT to render Chinese.' >&2
fi
if [[ "${RGA:-0}" == 1 ]]; then
    : "${RGA_DIR:?set RGA_DIR to the linux-rga source tree}"
    : "${RGA_LIB:?set RGA_LIB to a compatible librga.a}"
    extra+=(-DHWORB_USE_RGA -I"$RGA_DIR/im2d_api" -I"$RGA_DIR/include"
        -I"$RGA_DIR/core/3rdparty/libdrm/include" "$src/rga-display.c")
    backend+=("$RGA_LIB" -pthread)
fi
"$cc" "${flags[@]}" "${warnings[@]}" -DLV_CONF_INCLUDE_SIMPLE \
    -I"$src" -I"$LVGL_DIR" -I"$build/lvgl" -I"$JSMN_INCLUDE" \
    "$src/desktop.c" "${extra[@]}" "$build/lvgl/lib/liblvgl.a" \
    "${backend[@]}" "${libs[@]}" -o "$build/hw-orb-desktop"
if [[ "$mode" == host ]]; then
    # Match S99display so glibc per-thread caches cannot distort heap checks.
    GLIBC_TUNABLES=glibc.malloc.tcache_count=0 MALLOC_ARENA_MAX=1 \
        "$build/hw-orb-desktop" --self-test
fi

helper() {
    local name=$1
    shift
    "$cc" "${flags[@]}" "${warnings[@]}" "$@" "${libs[@]}" -o "$build/hw-orb-$name"
}
if [[ "${LOCAL_HELPERS:-0}" == 1 ]]; then
    helper wifi-connect "$src/wifi-connect.c" -lcrypto
    helper audio-meter "$board/audio/audio-meter.c" -lasound
    if [[ "$mode" == host ]]; then "$build/hw-orb-wifi-connect" --self-test; fi
fi
if [[ "${NETWORK_HELPERS:-0}" == 1 ]]; then
    helper weather-fetch "$src/weather-fetch.c" -lcurl
    helper stock-fetch "$src/stock-fetch.c" -lcurl
    helper quotes-fetch "$src/quote-fetch.c" -lcurl
    if [[ "$mode" == host ]]; then
        for name in stock quotes weather; do "$build/hw-orb-$name-fetch" --self-test; done
    fi
fi
if [[ "${CLOUD_VOICE:-0}" == 1 ]]; then
    voice_opts=()
    if [[ "$mode" == host ]]; then voice_opts+=(-DVOICE_TEST); fi
    helper voice "${voice_opts[@]}" "$board/voice/voice.c" -lasound -lcurl -lcrypto
    if [[ "$mode" == host ]]; then "$build/hw-orb-voice" --self-test; fi
fi
echo "Output directory: $build"
