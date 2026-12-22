# RouterDesk — a tiny C desktop for the DSL-2730U C1

RouterDesk is the executable that draws the desktop and owns the windows, directory operations, game launchers, and terminal. It runs on the D-Link. The EliteBook viewer displays the 480×272 indexed framebuffer patches and forwards keyboard and mouse input. No X server, desktop packages, kernel changes, or swap are required. The desktop sleeps while idle and transmits only a dirty rectangle when the pixels change.

## Start

1. Extract `routerdesk-kit.zip` in `~/Downloads` and run `bash ~/Downloads/routerdesk-kit/setup-routerdesk.sh`. It copies the prebuilt MIPS executable and scripts to the existing `~/Dlink-linux/app-share/routerdesk` directory. Keep the HTTP server running on port 8080.
2. Stop any game launched separately on the modem, and close the old game-viewer windows so RouterDesk can use their ports. Run `python3 ~/Downloads/routerdesk-kit/routerdesk-viewer.py`. It listens on `192.168.1.2:9093` for the router at `192.168.1.1`.
3. At the D-Link’s OpenWrt Minicom prompt, run `wget -O /tmp/run-routerdesk.sh http://192.168.1.2:8080/routerdesk/run.sh && sh /tmp/run-routerdesk.sh`. The desktop, game scripts, and newly downloaded apps live in `/tmp`. The shell is a real shell with the same privileges as the OpenWrt prompt; use it on the direct, trusted Ethernet link only. The viewer protocol is not intended for a public or untrusted network.

## Apps

- **F1 — Files.** Browse `/tmp`, open folders, edit `.txt`, `.sh`, `.md`, `.conf`, `.cfg`, `.ini`, and `.log` files up to 8 KiB, and open `.nes` ROMs already on the router. `+ Text` creates a new editable file. Use arrows/Home/End, Enter, Backspace and Delete to edit, Ctrl+S to save, and Esc to go back. Unsaved changes prompt before closing. Executable permissions are kept when saving; newly created files are not executable by default. Text outside the tiny font’s ASCII range is retained in UTF-8 but rendered as `?`. Up and Refresh are on the toolbar. New creates a directory. Rename and Delete work on the selection; Delete asks first and never recursively removes directories. PgUp/PgDn change pages. Symlinks aren't followed by the file browser. This is not a sandbox for commands typed into the shell.
- **F2 — Shell.** `/bin/sh` in `/tmp` with a Linux PTY, 59×18 cells, ANSI/VT handling, and Ctrl+C. F1–F3 always switch desktop apps. The first build has a compact ASCII glyph set and does not include scrollback or clipboard integration. If the shell ends, press Restart. Run `deskfetch` (or `fetch`) for local OpenWrt, board, kernel, CPU, uptime, RAM, and `/tmp` information. No external package or internet access is needed.
- **F3 — Games.** Start one game at a time. The desktop asks its PC viewer to open the matching game window before the router-side script runs. Close the game window or click Stop to return; the desktop connection stays open. The bundled viewer copies are used, so you do not need to launch the old ones separately. NES Play checks `~/Dlink-linux/app-share/nes/` on the EliteBook for `.nes` cartridge ROMs and opens a chooser. Put your own uncompressed ROMs there and click Play again if the folder is empty; there is no demo fallback. Empty files, files over 8 MiB, and non-iNES files are rejected.

## Game files and scripts

Scripts are copied to `/tmp/routerdesk/games/` on first run. Edit them there if you want to change arguments. The new NES launcher uses `nes-v2.sh` so upgrades do not overwrite any earlier edits to `nes.sh`. Delete a script from that directory and restart the desktop to fetch its default copy. A cached executable for an existing game is used when present; after a RAM reboot the scripts can download it from the original HTTP location.

| App | HTTP files if not cached | Viewer port |
| --- | --- | --- |
| Doom | `app-share/doom-av`, `app-share/doom1.wad` | 9090 |
| ClassiCube | `app-share/classicube/classicube-lan`, `app-share/classicube/default.zip` | 9091 |
| NES | `app-share/nes/nes-lan`, and a user-selected `.nes` cartridge staged by the viewer | 9092 |

The kit does not include the games or WADs; it reuses the versions built earlier. Doom uses the DLK2 AV build, ClassiCube uses the CCL2 build, and NES accepts the earlier and newer LAN formats. Doom SFX/music use the same Python pygame and SoundFont setup as before, and NES audio uses `aplay`; `--mute-nes` disables PC audio for NES if needed. The desktop itself has no pygame or audio dependency.

## Source and build

`bash build-routerdesk.sh` rebuilds the static executable with the same OpenWrt GCC 7.5.0/musl toolchain and stages it for HTTP. Source is included for the C desktop, the Python relay, the shell scripts, and the dependencies integrated into the binary (libvterm and font notices). The cross-compiled big-endian executable was tested under QEMU MIPS with the Tk relay, including the PTY, file operations, all three viewer handshakes, and an actual NES launch. Physical hardware compatibility and game performance still need to be verified on the D-Link.
