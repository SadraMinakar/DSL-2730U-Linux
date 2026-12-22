#!/bin/sh
set -eu
export NES_LAN_FORMAT=${NES_LAN_FORMAT:-indexed}
export NES_LAN_VIDEO_STEP=${NES_LAN_VIDEO_STEP:-4}
base=http://192.168.1.2:8080/nes
mkdir -p /tmp/nes-lan
cd /tmp/nes-lan
if [ "$#" -gt 0 ]; then
    rom=$1
    case "$rom" in /tmp/*.nes|/tmp/*.NES) ;; *) echo 'Select a .nes file inside /tmp' >&2; exit 2 ;; esac
    [ -f "$rom" ] || { echo 'ROM missing' >&2; exit 2; }
else
    # The trusted PC viewer stages only the selected cartridge at this fixed URL.
    if ! wget -q -O routerdesk-rom.part "$base/.routerdesk-selected.nes"; then
        rm -f routerdesk-rom.part
        echo 'Put a .nes ROM in app-share/nes on the PC; click Play again.' >&2
        exit 2
    fi
    mv routerdesk-rom.part routerdesk-rom.nes
    rom=/tmp/nes-lan/routerdesk-rom.nes
fi
if [ ! -x /tmp/nes-lan/nes-lan ]; then
    wget -O nes-lan.part "$base/nes-lan"
    chmod +x nes-lan.part
    mv nes-lan.part nes-lan
fi
exec ./nes-lan "$rom"
