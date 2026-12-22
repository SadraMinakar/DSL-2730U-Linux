#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
share="$HOME/Dlink-linux/app-share/routerdesk"
mkdir -p -- "$share/games" "$share/bin"
install -m 0755 "$here/router/routerdesk" "$share/routerdesk"
install -m 0644 "$here/run-router.sh" "$share/run.sh"
for game in doom classicube nes-v2; do
    install -m 0644 "$here/games/$game.sh" "$share/games/$game.sh"
done
install -m 0644 "$here/bin/deskfetch" "$share/bin/deskfetch"
file "$share/routerdesk"
printf 'RouterDesk HTTP files: %s\n' "$share"
