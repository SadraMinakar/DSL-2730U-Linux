#!/bin/sh
set -eu
base=http://192.168.1.2:8080/routerdesk
mkdir -p /tmp/routerdesk/games /tmp/routerdesk/bin
cd /tmp/routerdesk
wget -O routerdesk.part "$base/routerdesk"
chmod +x routerdesk.part
mv routerdesk.part routerdesk
for game in doom classicube nes-v2; do
    script="games/$game.sh"
    if [ ! -s "$script" ]; then
        wget -O "$script.part" "$base/$script"
        mv "$script.part" "$script"
    fi
done
wget -O bin/deskfetch.part "$base/bin/deskfetch"
chmod +x bin/deskfetch.part
mv bin/deskfetch.part bin/deskfetch
ln -sf deskfetch bin/fetch
export NES_LAN_VIDEO_STEP=${NES_LAN_VIDEO_STEP:-4}
exec ./routerdesk /tmp/routerdesk/games
