#!/usr/bin/env python3
"""Stream NES indices and omit display-only work on frames we don't send."""
import sys
from pathlib import Path
root = Path(sys.argv[1]) / 'src'
p = root / 'drivers/libretro/libretro.c'
s = p.read_text()
old = '   extern bool neslan_video_enabled(void);\n   if (neslan_video_enabled()) retro_run_blit(gfx);'
indexed = '''   extern bool neslan_video_enabled(void);
   extern void neslan_indexed(const uint8_t *, const uint8_t *, const uint32_t *, bool, bool);
   if (neslan_video_enabled())
      neslan_indexed(gfx, XDBuf, retro_palette, use_raw_palette, GameInfo->type == GIT_NSF);'''
if 'int neslan_skip_presentation;' in s and ('neslan_skip_presentation = neslan_fast_present()' not in s or 'neslan_indexed(gfx, XDBuf, retro_palette,' not in s):
    raise SystemExit('Incomplete NES LAN patch in cached FCEUmm source.')
if 'int neslan_skip_presentation;' not in s and indexed not in s:
    s = s.replace(old, '   retro_run_blit(gfx);', 1)
    needle = '   retro_run_blit(gfx);'
    if s.count(needle) != 1:
        raise SystemExit('Unexpected FCEUmm video source; wrong pinned revision.')
    s = s.replace(needle, indexed, 1)
if 'int neslan_skip_presentation;' not in s:
    needle = 'void retro_run(void)\n{'
    if s.count(needle) != 1 or s.count(indexed) != 1:
        raise SystemExit('Unexpected FCEUmm frame loop; wrong pinned revision.')
    s = s.replace(needle, '''/* Used only for display-side compositing, not for emulation timing. */
int neslan_skip_presentation;
void retro_run(void)
{
   extern bool neslan_video_enabled(void);
   extern bool neslan_fast_present(void);
   extern void neslan_indexed(const uint8_t *, const uint8_t *, const uint32_t *, bool, bool);''', 1)
    s = s.replace('   FCEUI_Emulate(&gfx, &sound, &ssize, 0);', '''   neslan_skip_presentation = neslan_fast_present() && !neslan_video_enabled();
   FCEUI_Emulate(&gfx, &sound, &ssize, 0);''', 1)
    s = s.replace(indexed, '''   if (neslan_video_enabled())
      neslan_indexed(gfx, XDBuf, retro_palette, use_raw_palette, GameInfo->type == GIT_NSF);''', 1)
if s != p.read_text():
    p.write_text(s)

p = root / 'ppu.c'
s = p.read_text()
marker = 'extern int neslan_skip_presentation;'
if marker not in s:
    a = s.index('static void DoLine(void)\n{')
    a = s.index('\n\tif (rendis & 2)', a)
    b = s.index('\n    sphitx = 0x100;', a)
    s = s[:a] + '''
	/* Background evaluation, sprite-0 hit, sprite fetches, and mapper IRQs
	 * must still run on dropped frames. Only skip final pixel composition.
	 * Keep the ordinary path for devices that sample scanline pixels. */
	if (neslan_skip_presentation && !InputScanlineHook) {
		if (SpriteON) spork = 0; /* Same state transition as CopySprites. */
	} else {
''' + s[a:b] + '\t}\n' + s[b:]
    s = s.replace('static void DoLine(void)\n{', marker + '\nstatic void DoLine(void)\n{', 1)
    p.write_text(s)
