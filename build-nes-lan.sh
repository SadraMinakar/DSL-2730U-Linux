#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
work="$HOME/Dlink-linux"
rev=fb919fb6fa881aaa6279b765d480220579e5c606
archive="$work/fceumm-$rev.tar.gz"
src="$work/fceumm-nes-lan-$rev"
share="$work/app-share/nes"
openwrt="$work/openwrt-19.07"
tc="$openwrt/staging_dir/toolchain-mips_mips32_gcc-7.5.0_musl/bin"
export STAGING_DIR="$openwrt/staging_dir/target-mips_mips32_musl"
cc="$tc/mips-openwrt-linux-musl-gcc"
[ -x "$cc" ] || cc="$tc/mips-openwrt-linux-gcc"
[ -x "$cc" ] || { echo "OpenWrt MIPS compiler not found in $tc" >&2; exit 1; }
ar="$tc/mips-openwrt-linux-musl-ar"
[ -x "$ar" ] || ar="$tc/mips-openwrt-linux-ar"
[ -x "$ar" ] || { echo "OpenWrt MIPS archiver not found in $tc" >&2; exit 1; }
mkdir -p -- "$work" "$share"
if [ ! -f "$archive" ]; then
    if [ -f "$here/source/fceumm-$rev.tar.gz" ]; then
        cp -- "$here/source/fceumm-$rev.tar.gz" "$archive"
    else
        curl --fail --location --retry 2 -o "$archive.part" "https://codeload.github.com/libretro/libretro-fceumm/tar.gz/$rev"
        mv -- "$archive.part" "$archive"
    fi
fi
printf '%s  %s\n' 2e4c1dd61f20d5686d1dc6f7484ff7bad1e8140c5b17254b59c846e908f689a2 "$archive" | sha256sum -c
if [ ! -f "$src/Makefile.libretro" ]; then
    mkdir -p -- "$src"
    tar -xzf "$archive" --strip-components=1 -C "$src"
fi
python3 "$here/patch-nes-core.py" "$src"
cd "$src"
log="$work/nes-lan-build.log"
if ! make -f "$here/nes-core.mk" -j2 nes-lan-core.a CC="$cc" AR="$ar" platform=unix fpic= \
    HAVE_HDPACK=0 HAVE_NTSC=0 WANT_32BPP=0 SIGNED_CHAR=1 ENDIANNESS_DEFINES=-DMSB_FIRST >"$log" 2>&1; then
    tail -n 36 "$log"; exit 1
fi
if ! "$cc" -O2 -Wall -Wextra -static -s -I src/drivers/libretro/libretro-common/include \
    "$here/nes-lan.c" nes-lan-core.a -lm -o nes-lan >>"$log" 2>&1; then
    tail -n 25 "$log"; exit 1
fi
install -m 0755 nes-lan "$share/nes-lan"
file "$share/nes-lan"
printf 'HTTP files: %s\n' "$share"
