#!/usr/bin/env bash
set -euo pipefail
work="$HOME/Dlink-linux"
export PATH="$work/host-tools/python2/bin:$PATH"
cd "$work/openwrt-19.07"

kernel_dir="build_dir/target-mips_mips32_musl/linux-brcm63xx_generic"
core="$kernel_dir/linux-4.14.275/drivers/mtd/mtdcore.c"
crc="target/linux/brcm63xx/base-files/etc/uci-defaults/09_fix_crc"
log="$work/openwrt-readonly-build.log"

python3 - "$core" "$crc" "$work" <<'PY'
import re
import shutil
import sys
from pathlib import Path

core, crc, work = map(Path, sys.argv[1:])
text = core.read_text()
crc.read_text()
marker = "D-Link RAM test: MTD writes disabled"
if marker not in text:
    for name in ("add_mtd_device", "mtd_device_parse_register"):
        pattern = r"(^int " + name + r"\([^;{}]*\)\s*\{\n(?:\t[^\n]*;\n)+)"
        patch = "\n\t/* " + marker + ". */\n\tmtd->flags &= ~MTD_WRITEABLE;\n"
        if name == "add_mtd_device":
            patch += '\tpr_notice("' + marker + '\\n");\n'
        text, count = re.subn(pattern, lambda m: m.group(1) + patch, text,
                              count=1, flags=re.MULTILINE)
        if count != 1:
            raise SystemExit(f"Could not locate {name}; no source files changed.")
    backup = work / "mtdcore.c.before-ram-readonly"
    if not backup.exists():
        shutil.copy2(core, backup)
    core.write_text(text)
backup = work / "09_fix_crc.before-ram-readonly"
if not backup.exists():
    shutil.copy2(crc, backup)
crc.write_text("#!/bin/sh\n# Disabled for the D-Link RAM-only Ethernet test.\ntrue\n")
print("MTD read-only guard applied; fixtrx startup script disabled.")
PY

printf 'Resuming OpenWrt build; output is going to %s\n' "$log"
if ! make -j2 V=s > "$log" 2>&1; then
  tail -n 40 "$log"
  exit 1
fi

if ! LC_ALL=C grep -aFq 'D-Link RAM test: MTD writes disabled' "$kernel_dir/vmlinux-initramfs"; then
  echo 'Flash guard marker missing from the built kernel. Do not boot this image.' >&2
  exit 1
fi
echo 'Verified flash guard marker in the rebuilt initramfs kernel.'
ls -lh bin/targets/brcm63xx/generic/*96328avng*initramfs.elf
echo 'Nothing was copied to TFTP.'
