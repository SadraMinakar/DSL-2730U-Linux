#!/bin/sh
set -eu
cd /tmp
[ -x /tmp/doom-av ] || wget -O /tmp/doom-av http://192.168.1.2:8080/doom-av
chmod +x /tmp/doom-av
[ -s /tmp/doom1.wad ] || wget -O /tmp/doom1.wad http://192.168.1.2:8080/doom1.wad
exec /tmp/doom-av -iwad /tmp/doom1.wad -warp 1 1 -gfxmode rgb565 -mb 6 -config /tmp/doom-av.cfg
