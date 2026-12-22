#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
openwrt="$HOME/Dlink-linux/openwrt-19.07"
tc="$openwrt/staging_dir/toolchain-mips_mips32_gcc-7.5.0_musl/bin"
export STAGING_DIR="$openwrt/staging_dir/target-mips_mips32_musl"
cc="$tc/mips-openwrt-linux-musl-gcc"
[ -x "$cc" ] || cc="$tc/mips-openwrt-linux-gcc"
[ -x "$cc" ] || { echo "OpenWrt MIPS compiler not found in $tc" >&2; exit 1; }
archive="$here/vendor/libvterm-0.3.3.tar.gz"
printf '%s  %s\n' 09156f43dd2128bd347cbeebe50d9a571d32c64e0cf18d211197946aff7226e0 "$archive" | sha256sum -c
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
tar -xzf "$archive" --strip-components=1 -C "$work"
# The SDK uses musl; forkpty is in libc there. No X11, SDL, or system libvterm.
"$cc" -Os -static -s -I"$work/include" "$here/routerdesk.c" "$work"/src/*.c -o "$work/routerdesk"
mkdir -p -- "$here/router"
install -m 0755 "$work/routerdesk" "$here/router/routerdesk"
bash "$here/setup-routerdesk.sh"
