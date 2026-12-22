#!/bin/sh
set -eu
export CC_LAN_RES=${CC_LAN_RES:-320x180}
base=http://192.168.1.2:8080/classicube
mkdir -p /tmp/classicube/texpacks
cd /tmp/classicube
if [ ! -x classicube-lan ]; then
    wget -O classicube-lan.part "$base/classicube-lan"
    chmod +x classicube-lan.part
    mv classicube-lan.part classicube-lan
fi
if [ ! -s texpacks/default.zip ]; then
    wget -O texpacks/default.zip.part "$base/default.zip"
    mv texpacks/default.zip.part texpacks/default.zip
fi
[ -e options.txt ] || printf 'viewdist=8\nfpslimit=Limit30FPS\ngfx-smoothlighting=False\n' > options.txt
exec ./classicube-lan --singleplayer
