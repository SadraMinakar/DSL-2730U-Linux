#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
work="$HOME/Dlink-linux"
source_dir="$work/classicube-lan-1.4.0-src"
archive="$work/classicube-1.4.0.tar.gz"
share="$work/app-share"
tc="$work/openwrt-19.07/staging_dir/toolchain-mips_mips32_gcc-7.5.0_musl/bin"
export STAGING_DIR="$work/openwrt-19.07/staging_dir/target-mips_mips32_musl"
cc="$tc/mips-openwrt-linux-musl-gcc"
[ -x "$cc" ] || cc="$tc/mips-openwrt-linux-gcc"
[ -x "$cc" ] || { echo "OpenWrt MIPS compiler not found in $tc" >&2; exit 1; }
mkdir -p -- "$work" "$share"
if [ ! -f "$archive" ]; then
    curl --fail --location --retry 2 -o "$archive.part" https://codeload.github.com/ClassiCube/ClassiCube/tar.gz/refs/tags/1.4.0
    mv -- "$archive.part" "$archive"
fi
printf '%s  %s\n' 8f249f435fcce4dac083664c43077073c32c5382a485de3bcd81badf1816143f "$archive" | sha256sum -c
if [ ! -f "$source_dir/src/Core.h" ]; then
    mkdir -p -- "$source_dir"
    tar -xzf "$archive" --strip-components=1 -C "$source_dir"
fi
python3 "$here/classicube-lan-patch.py" "$source_dir"
cd "$source_dir"
flags='-Os -DCC_LAN_PORT -DCC_WIN_BACKEND=CC_WIN_BACKEND_TERMINAL -DCC_GFX_BACKEND=CC_GFX_BACKEND_SOFTFP -DCC_SSL_BACKEND=CC_SSL_BACKEND_NONE -DCC_BUILD_LOWMEM -DCC_BUILD_NOSOUNDS -DCC_BUILD_NOMUSIC'
log="$work/classicube-lan-build.log"
if ! make -f misc/makefiles/linux.mk -j2 CC="$cc" SOURCE_DIRS=src TARGET=classicube-lan BUILD_DIR=build/dlink-lan RELEASE=1 CFLAGS="$flags" LDFLAGS="-static -s -Wl,-Map,$work/classicube-lan.map" LIBS='-lpthread -ldl -lm' >"$log" 2>&1; then
    tail -n 35 "$log"
    exit 1
fi
mkdir -p -- "$share/classicube"
install -m 0755 classicube-lan "$share/classicube/classicube-lan"
install -m 0644 misc/cc_textures.zip "$share/classicube/default.zip"
file "$share/classicube/classicube-lan"
printf 'Crash symbol map: %s\n' "$work/classicube-lan.map"
