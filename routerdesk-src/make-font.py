#!/usr/bin/env python3
"""Generate 6x10 raster glyphs from DejaVu Sans Mono (optional at rebuild time)."""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont
font = ImageFont.truetype('/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf', 9)
rows = ['/* 6x10 raster glyphs from DejaVu Sans Mono; see FONT-COPYRIGHT. */',
        'static const unsigned char glyphs[95][10] = {']
for n in range(32, 127):
    img = Image.new('L',(6,10))
    ImageDraw.Draw(img).text((0,-1), chr(n), fill=255, font=font)
    masks = [sum((img.getpixel((x,y)) >= 75)<<x for x in range(6)) for y in range(10)]
    rows.append('    {' + ','.join(f'0x{v:02x}' for v in masks) + '},')
rows.append('};')
Path(__file__).with_name('font.h').write_text('\n'.join(rows)+'\n')
