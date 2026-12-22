#!/usr/bin/env bash
set -euo pipefail
work="$HOME/Dlink-linux"
backend="$(cd -- "$(dirname -- "$0")" && pwd)/doomgeneric_av.c"
export STAGING_DIR="$work/openwrt-19.07/staging_dir/target-mips_mips32_musl"
tc="$work/openwrt-19.07/staging_dir/toolchain-mips_mips32_gcc-7.5.0_musl/bin"
cc="$tc/mips-openwrt-linux-musl-gcc"
[ -x "$cc" ] || cc="$tc/mips-openwrt-linux-gcc"
[ -x "$cc" ] || { echo "OpenWrt MIPS compiler not found in $tc"; exit 1; }
rev=e257a09527062bfb986b6e5e0780839b6cbd5b71
repo="$work/doomgeneric"
mkdir -p -- "$work"
if [ ! -e "$repo" ]; then
    checkout=$(mktemp -d "$work/.doomgeneric.XXXXXX")
    trap 'rm -rf -- "$checkout"' EXIT
    git clone --no-checkout https://github.com/ozkl/doomgeneric.git "$checkout"
    git -C "$checkout" checkout --detach "$rev"
    mv -T -- "$checkout" "$repo"
    trap - EXIT
fi
if [ ! -e "$repo/.git" ] || [ "$(git -C "$repo" rev-parse HEAD)" != "$rev" ]; then
    printf 'Existing DoomGeneric directory is not at %s. Move %s aside and rerun; it will not be overwritten.\n' "$rev" "$repo" >&2
    exit 1
fi
cd "$repo/doomgeneric"
cp -- "$backend" .
python3 - <<'PYTHON'
from pathlib import Path
text = Path("i_sound.c").read_text()
needle = "static sound_module_t *sound_modules[] = \n{"
if text.count(needle) != 1:
    raise SystemExit("Unexpected DoomGeneric i_sound.c; no sound source generated.")
text = text.replace(needle, "extern sound_module_t DL_sound_module;\n\n" + needle + "\n    &DL_sound_module,")
music_init = "#ifdef FEATURE_SOUND\n    music_module = &DG_music_module;\n#endif /* FEATURE_SOUND */"
if text.count(music_init) != 1:
    raise SystemExit("Unexpected DoomGeneric music initializer.")
text = text.replace(music_init, "    extern music_module_t DL_music_module;\n    music_module = &DL_music_module;")
Path("i_sound_av.c").write_text(text)

video = Path("i_video.c").read_text()
start = video.index("void I_FinishUpdate (void)\n{")
end = video.index("\n}\n", start) + len("\n}")
video = video[:start] + "void I_FinishUpdate (void)\n{\n    DG_DrawFrame();\n}" + video[end:]
marker = "void I_SetPalette (byte* palette)"
if video.count(marker) != 1:
    raise SystemExit("Unexpected DoomGeneric palette function.")
video = video.replace(marker, "extern void DL_PaletteEntry(int index, unsigned r, unsigned g, unsigned b);\n\n" + marker)
needle = "        colors[i].r = gammatable[usegamma][*palette++];\n        colors[i].g = gammatable[usegamma][*palette++];\n        colors[i].b = gammatable[usegamma][*palette++];"
if video.count(needle) != 1:
    raise SystemExit("Unexpected DoomGeneric palette layout.")
video = video.replace(needle, """        unsigned r = gammatable[usegamma][*palette++];
        unsigned g = gammatable[usegamma][*palette++];
        unsigned b = gammatable[usegamma][*palette++];
        colors[i].r = r;
        colors[i].g = g;
        colors[i].b = b;
        DL_PaletteEntry(i, r, g, b);""")
Path("i_video_av.c").write_text(video)

sound = Path("s_sound.c").read_text()
needle = "    handle = I_RegisterSong(music->data, W_LumpLength(music->lumpnum));"
if sound.count(needle) != 1:
    raise SystemExit("Unexpected DoomGeneric song registration.")
sound = sound.replace(needle, """    {
        extern void DL_MusicName(const char *name);
        M_snprintf(namebuf, sizeof(namebuf), "d_%s", DEH_String(music->name));
        DL_MusicName(namebuf);
    }
""" + needle)
Path("s_sound_av.c").write_text(sound)
PYTHON
objects="$(sed -n 's/^SRC_DOOM = //p' Makefile | sed -e 's/doomgeneric_xlib\.o/doomgeneric_av.o/' -e 's/\bi_sound\.o\b/i_sound_av.o/' -e 's/\bi_video\.o\b/i_video_av.o/' -e 's/\bs_sound\.o\b/s_sound_av.o/')"
log="$work/doom-av-build.log"
if ! make -j2 CC="$cc" SRC_DOOM="$objects" OBJDIR=build-dlink-av OUTPUT=doom-av \
  CFLAGS='-Os -std=gnu99 -D_GNU_SOURCE -DNORMALUNIX -DLINUX -DSNDSERV -DswapeLE16=swapLE16 -DDOOMGENERIC_RESX=320 -DDOOMGENERIC_RESY=200' \
  LDFLAGS='-static -s' LIBS='-lm' > "$log" 2>&1; then
    tail -n 35 "$log"
    exit 1
fi
mkdir -p "$work/app-share"
cp doom-av "$work/app-share/"
file "$work/app-share/doom-av"
