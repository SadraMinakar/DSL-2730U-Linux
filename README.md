# RouterDesk — a C desktop running on a D-Link DSL‑2730U C1

RouterDesk runs on the modem itself: it draws a 480×272 indexed framebuffer, manages files in `/tmp`, and provides a real OpenWrt shell through a PTY. A Python/Tk viewer on a Linux PC displays framebuffer updates and relays the keyboard and mouse. Optional Doom, ClassiCube and NES builds also run on the modem; the PC displays their video and plays supported audio.

![RouterDesk terminal](routerdesk-preview.png)
![Classicube](classicube-example.png)


**Tested hardware:** DSL‑2730U **C1**, ME‑1.00, stock board ID `963281TAVNG`, Broadcom BCM6328B0, 32 MiB RAM, 8 MiB SPI flash. This project uses the OpenWrt `96328avng-generic` profile for its RAM boot. The profile name is not the stock board ID. Other revisions can have entirely different hardware. The author confirmed the desktop update on the physical modem; game performance depends on the workload.

> **RAM boot only. Do not flash any image from this project.** Use a direct, trusted Ethernet link. The desktop protocol is not authenticated or encrypted, and its shell has the privileges of the OpenWrt serial shell. OpenWrt 19.07 is end-of-life; keep this modem isolated from the internet and untrusted networks. The flash guard protects the Linux MTD path; it does not make CFE flash commands safe.

## 1. Set up the Linux build PC

The project was built natively on Linux Mint. No Docker or system Python changes are required. Commands below assume this repository is cloned as `~/Dlink-linux/routerdesk`. The OpenWrt tree, TFTP files and HTTP share go **outside** that checkout, under `~/Dlink-linux`.

On the **PC**:

```bash
sudo apt update
sudo apt install build-essential gcc-multilib g++-multilib git gawk gettext flex bison libncurses-dev libssl-dev zlib1g-dev libelf-dev rsync unzip wget curl file patch python3 python3-tk xz-utils minicom dnsmasq-base
mkdir -p ~/Dlink-linux/tftp ~/Dlink-linux/app-share
git clone https://github.com/SadraMinakar/DSL-2730U-Linux.git
mv DSL-2730U-Linux routerdesk
cp -r $HOME/routerdesk $HOME/Dlink-linux
```

OpenWrt 19.07 expects Python 2 for some host tools. If Python 2.7 is not already installed in the private prefix below, build it from the official source. Use it only for this legacy build, not for internet-facing services. Do not change `/usr/bin/python`.

```bash
cd ~/Dlink-linux
curl -fLO https://www.python.org/ftp/python/2.7.18/Python-2.7.18.tgz
tar -xzf Python-2.7.18.tgz
cd Python-2.7.18
./configure --prefix="$HOME/Dlink-linux/host-tools/python2"
make -j2
make install
export PATH="$HOME/Dlink-linux/host-tools/python2/bin:$PATH"
python2 --version
```

Expected: `Python 2.7.18`. Re-export that `PATH` in every new terminal used to build OpenWrt.

## 2. Build OpenWrt and apply the flash guard

On the **PC**, start from the pinned firmware source. Do not reuse an unrelated OpenWrt `.config`.

```bash
cd ~/Dlink-linux
git clone --branch v19.07.10 --depth 1 https://github.com/openwrt/openwrt.git openwrt-19.07
cd openwrt-19.07
make menuconfig
```

Select **Broadcom BCM63xx → Generic → Generic 96328avng** for target system, subtarget and profile. Under **Target Images**, enable **ramdisk** (initramfs) and use the default compression. Leave optional packages out; this is a 32 MiB board. Save and exit. Basic RouterDesk does not require installing external OpenWrt feeds.

```bash
make defconfig
grep -E '^(CONFIG_TARGET_brcm63xx|CONFIG_TARGET_ROOTFS_INITRAMFS)' .config
make -j2 download
make -j2 V=s > "$HOME/Dlink-linux/openwrt-first-build.log" 2>&1
```

Check that the config has `CONFIG_TARGET_brcm63xx=y`, `CONFIG_TARGET_brcm63xx_generic=y`, the `96328avng-generic` device, and `CONFIG_TARGET_ROOTFS_INITRAMFS=y`. The first build takes time and populates the cross-toolchain and kernel source. **Do not boot its unguarded image.** If this step fails, use the log to fix the first build error; do not use `FORCE=1` to skip prerequisites.

### Troubleshooting the first kernel build: CMake fails at `cmWorkerPool.cxx.o`

On Linux, the first OpenWrt build can stop while compiling the bundled CMake 3.15.1 (around 71% of **CMake's** build), with errors around `std::int64_t` or `ExitStatus` and a failing `cmWorkerPool.cxx.o` target. This is a host compiler compatibility issue. The following fix was confirmed on my own system.

**On your system**, patch the already-extracted header:

```bash
sed -i 's/^#include <stdint\.h>$/#include <cstdint>/' "$HOME/Dlink-linux/openwrt-19.07/build_dir/host/cmake-3.15.1/Source/cmWorkerPool.h"
```

Resume the first build **without running `make clean`**. This preserves compiled files and writes a separate log:

```bash
cd "$HOME/Dlink-linux/openwrt-19.07" && PATH="$HOME/Dlink-linux/host-tools/python2/bin:$PATH" make -j2 V=s > "$HOME/Dlink-linux/openwrt-resume.log" 2>&1
```

If the diagnostic points to a different header: the bundled CMake 3.15.1 can fail to compile `Source/cmServerProtocol.h` with newer GCC because a fixed-width integer type is not declared. If the error points there, add `#include <cstdint>` near the other includes in the extracted header under `build_dir/host/cmake-3.15.1/Source/`, then rerun the build. A clean/re-extract discards that local fix. Modern host versions may have other compatibility differences; this guide is not a build guarantee for every distro.

After the kernel sources are present, run the project's guard script **on the PC**:

```bash
bash "$HOME/Dlink-linux/routerdesk/rebuild-openwrt-readonly.sh"
```

It clears `MTD_WRITEABLE` during Linux MTD registration, disables the board family's startup `09_fix_crc` script (which can invoke `mtd fixtrx linux`), rebuilds OpenWrt and checks for the guard marker. Expect `Verified flash guard marker in the rebuilt initramfs kernel.` If the script fails or the device/image name differs, stop rather than substituting another binary. Reapply the guards after starting from fresh kernel sources.

Only after verification, stage the **single** `96328avng` initramfs ELF as `openwrt-ram-ro.elf`:

```bash
cd ~/Dlink-linux/openwrt-19.07
ls -lh bin/targets/brcm63xx/generic/*96328avng*initramfs.elf
cp bin/targets/brcm63xx/generic/*96328avng*initramfs.elf ~/Dlink-linux/tftp/openwrt-ram-ro.elf
file ~/Dlink-linux/tftp/openwrt-ram-ro.elf
```

Expect a **32-bit big-endian MIPS ELF**. Never substitute `squashfs`, `sysupgrade` or `cfe-*.bin` for this file.

## 3. Boot the guarded image over Ethernet

1. Connect the PC's wired Ethernet directly to modem **LAN2**. On Linux Mint, open **Network Settings → Wired → gear icon → IPv4**, select **Manual**, and enter **192.168.1.2** with netmask **255.255.255.0** (prefix **/24**). Leave **Gateway** blank. Turn **Automatic DNS** off for this wired profile and leave the DNS field blank. If offered, enable **Use this connection only for resources on its network**. Save and reconnect the wired connection. The **modem** is **192.168.1.1/24**; do not assign that address to the PC. Turn **Wi‑Fi off** for the isolated modem session to avoid a conflicting route or exposing the legacy setup to another network. Download build dependencies first and re-enable Wi‑Fi when you are done. On the PC, run `ip -4 -br addr` and confirm the wired interface shows `192.168.1.2/24` (the test EliteBook used `enp0s25`).
2. Connect a **3.3 V TTL** USB serial adapter to the modem's serial console: common ground, adapter TX to board RX and vice versa. Do not connect the adapter's VCC, use 5 V logic or use an RS-232 cable. Verify the board's pinout first. In Minicom select the adapter's actual device (often `/dev/ttyUSB0`), **115200, 8N1**, with hardware and software flow control off. If Linux denies access, use the distro's serial-device permission setup (typically the `dialout` group, then log out and back in).
3. Serve the staged ELF via TFTP on the **EliteBook**. Use only one TFTP server on UDP port 69; stop any existing one before starting this command. Keep this terminal open until OpenWrt boots:

   ```bash
   sudo dnsmasq --no-daemon --port=0 --listen-address=192.168.1.2 --bind-interfaces --enable-tftp --tftp-root="$HOME/Dlink-linux/tftp"
   ```

   `--port=0` disables DNS, not TFTP. This command serves the guarded ELF over the wired link; it does not start the HTTP server or RouterDesk viewer.
4. Interrupt autoboot using the key shown by CFE over serial. At **`CFE>`** (not the stock CLI or a Linux prompt), enter:

   ```text
   r 192.168.1.2:openwrt-ram-ro.elf
   ```

   On this unit, `r` loads the ELF into RAM. **Never use `f` or a stock firmware-upgrade command.** If CFE cannot retrieve the file, first check the PC IP, TFTP root, firewall, cable and filename rather than trying another CFE command.
5. Watch Minicom for **`D-Link RAM test: MTD writes disabled`** and the OpenWrt console. At the **OpenWrt shell** you can confirm the marker with `dmesg | grep -F 'D-Link RAM test: MTD writes disabled'`. If it is absent, do not proceed. On the PC, `ping -c 2 192.168.1.1` should work after OpenWrt's network comes up. Once OpenWrt has booted, stop TFTP with Ctrl+C in the TFTP terminal. TFTP is for CFE only; the desktop uses HTTP after Linux boots.

A RAM boot doesn't persist. After a power cycle you must RAM-boot again; changes made under `/tmp` are lost. Starting or updating RouterDesk does not itself require a reboot.

## 4. Build and launch RouterDesk

**PC — build and stage:**

```bash
bash "$HOME/Dlink-linux/routerdesk/routerdesk-src/build-routerdesk.sh"
```

This builds a stripped, static, big-endian MIPS32 executable using the OpenWrt GCC 7.5.0/musl toolchain, then stages the desktop and its scripts under `~/Dlink-linux/app-share/routerdesk/`. No games are required to start the desktop. To skip the desktop compile, extract the matching `routerdesk-kit.zip` release into `~/Downloads` and run `bash "$HOME/Downloads/routerdesk-kit/setup-routerdesk.sh"` instead. The prebuilt desktop does **not** replace the guarded OpenWrt boot image.

**PC — HTTP server**, in a dedicated terminal. Keep Wi-Fi off and disconnect any other network links: this command listens on all local interfaces.

```bash
python3 -m http.server 8080 --directory "$HOME/Dlink-linux/app-share"
```

**PC — viewer**, in another terminal:

```bash
python3 "$HOME/Dlink-linux/routerdesk/routerdesk-src/routerdesk-viewer.py"
```

If using the ZIP, run the viewer from `~/Downloads/routerdesk-kit/` instead so it matches the desktop version. Expect it to listen on **192.168.1.2:9093**. Close any old RouterDesk or standalone game viewers before launching the new one.

**Minicom — OpenWrt shell**, one line:

```sh
wget -O /tmp/run-routerdesk.sh http://192.168.1.2:8080/routerdesk/run.sh && sh /tmp/run-routerdesk.sh
```

Expect the desktop in the PC viewer. If the download fails, verify the HTTP server is serving `app-share` on **8080**. If the download succeeds but the desktop does not connect, check the viewer and firewall on **9093**, not the TFTP settings. The PC receives connections from the router: desktop **9093**, Doom **9090**, ClassiCube **9091**, NES **9092**. Do not expose these ports outside the wired link.

## 5. Use the desktop

- **F1 — Files:** Browse `/tmp`; use **+ Dir** to create a folder and **+ Text** to create an editable file. Open a supported text or `.sh` file (up to 8 KiB), type, save with **Ctrl+S**, and leave with **Esc**. Saving preserves existing executable permissions; a new script can be run with `sh name.sh`. Edits aren't persistent across reboot. Symlinks aren't followed by the file browser, and directory deletion is not recursive.
- **F2 — Shell:** A real `/bin/sh` session. Run `deskfetch` (or `fetch`) for board, kernel, uptime, RAM and `/tmp` usage. With no CPU frequency driver, the clock is **320 MHz nominal**, not measured. The tested unit didn't expose a readable CPU temperature through Linux's standard interfaces. There is no overclock control.
- **F3 — Games:** Run one game at a time. Its PC viewer opens automatically. Close the game window or click **Stop** to return. Games need the separate, compatible builds below, not desktop or stock binaries with similar names.

## 6. Optional: build and stage games

Run these commands **on the PC**, using the same OpenWrt toolchain. The desktop kit bundles the matching PC viewers, not the games, Doom WADs or NES cartridges. Depending on the build, music or sound may require PC packages:

```bash
sudo apt install python3-pygame fluid-soundfont-gm alsa-utils
```

| Game | Required HTTP files under `~/Dlink-linux/app-share` |
| --- | --- |
| Doom (DLK2 AV) | `doom-av`, `doom1.wad` |
| ClassiCube (CCL2) | `classicube/classicube-lan`, `classicube/default.zip` |
| NES (FCEUmm LAN) | `nes/nes-lan`, plus your own `.nes` files in `nes/` |

**Doom:** `bash ~/Dlink-linux/routerdesk/build-doom-av.sh` clones the pinned DoomGeneric source on first run and stages `doom-av`. Place a legitimately obtained compatible `doom1.wad` in `app-share` yourself; the builder does not download game data. If the script finds an existing checkout at another revision, it stops rather than overwriting it.

**ClassiCube:** `bash ~/Dlink-linux/routerdesk/build-classicube-lan.sh` downloads and checks the pinned 1.4.0 source and stages the executable and textures. The low-memory build defaults to 320×180. Click the game window to capture the mouse; F8 releases it.

**NES:** `bash ~/Dlink-linux/routerdesk/build-nes-lan.sh` builds and stages the pinned FCEUmm-based emulator. The repository build does not generate a test ROM. Put your own uncompressed iNES/NES 2.0 `.nes` files in `~/Dlink-linux/app-share/nes/`. Click NES **Play** to open the chooser. If there are no ROMs, copy one there and click **Play** again. Alternatively, open a ROM already in the router's `/tmp` via Files. Indexed video is the default, with `NES_LAN_VIDEO_STEP=4` (one transmitted frame per four emulated frames). On the tested modem this raised NES emulation from roughly 55 FPS to a steady 60 FPS in the tested workload, while sending roughly 15 FPS to the PC. Set `NES_LAN_VIDEO_STEP=3` before starting RouterDesk for more frequent picture updates at higher CPU cost. Emulation FPS and transmitted/displayed FPS are different; a video frame cap is not a promise of full emulation speed. The PC viewer accepts `--mute-nes` if audio output is unavailable.

## Credits and upstream sources

| Project | Used for |
| --- | --- |
| [OpenWrt contributors](https://github.com/openwrt/openwrt/tree/v19.07.10) and [Linux kernel contributors](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/tree/?h=v4.14.275) | OpenWrt 19.07.10, the BCM63xx platform, and Linux 4.14.275, the base for the guarded RAM boot. RouterDesk's flash guard is a local change, not an upstream feature. |
| [Paul “LeoNerd” Evans and libvterm contributors](https://www.leonerd.org.uk/code/libvterm/) | libvterm 0.3.3, used for ANSI/VT terminal emulation in the C desktop. |
| [DejaVu Fonts contributors](https://dejavu-fonts.github.io/) and Bitstream | DejaVu Sans Mono, derived from Bitstream Vera. RouterDesk's small bitmap glyphs are rasterized from this font. |
| [DoomGeneric contributors](https://github.com/ozkl/doomgeneric/tree/e257a09527062bfb986b6e5e0780839b6cbd5b71) and [id Software](https://github.com/id-Software/DOOM) | The Doom engine and portable backend adapted for RouterDesk's LAN video and audio. Doom game data is supplied separately by the user. |
| [ClassiCube contributors](https://github.com/ClassiCube/ClassiCube/tree/1.4.0) | ClassiCube 1.4.0, including its software renderer and default texture pack, used by the low-memory LAN port. |
| [FCEUmm and libretro contributors](https://github.com/libretro/libretro-fceumm/tree/fb919fb6fa881aaa6279b765d480220579e5c606) | The NES emulator core. RouterDesk adds a LAN frontend and a patch to skip display-only work on frames that aren't sent. NES ROMs are supplied by the user. |
| [Python](https://www.python.org/), [Tcl/Tk](https://www.tcl-lang.org/), [pygame](https://www.pygame.org/), and [Pillow](https://python-pillow.org/) | Python and Tk for the PC desktop viewer, pygame for the Doom viewer, and Pillow to generate the desktop bitmap font. |

Thanks to the upstream authors and maintainers. See `routerdesk-src/vendor/libvterm-LICENSE`, `routerdesk-src/FONT-COPYRIGHT`, and the respective upstream projects for license and copyright notices. This credits section does not replace those notices or grant rights to game data.
