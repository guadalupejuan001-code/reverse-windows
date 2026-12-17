#!/usr/bin/env python3
"""Dibuja los iconos propios de las APK Laboratorio y Terminal (originales, sin marcas de terceros)."""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

FONT = '/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf'
DENS = {'mdpi': (48, 108), 'hdpi': (72, 162), 'xhdpi': (96, 216), 'xxhdpi': (144, 324), 'xxxhdpi': (192, 432)}
VARIANTES = {
    'laboratorio': dict(bg=(6, 14, 18), panel=(10, 26, 30), ink=(124, 245, 166), acc=(60, 170, 120),
                        prompt='>_', tag='LAB'),
    'terminal': dict(bg=(20, 12, 4), panel=(34, 22, 8), ink=(255, 184, 77), acc=(190, 120, 40),
                     prompt='$_', tag='x86'),
}

def dibujar(v, size):
    s = 1024
    im = Image.new('RGBA', (s, s), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    d.rounded_rectangle([0, 0, s - 1, s - 1], radius=220, fill=v['bg'] + (255,))
    # chip: cuerpo y patas
    x0, y0, x1, y1 = 250, 250, 774, 774
    for i in range(6):
        p = 300 + i * 85
        for a, b in (((p, 180), (p + 40, 250)), ((p, 774), (p + 40, 844))):
            d.rectangle([a, b], fill=v['acc'] + (255,))
        for a, b in (((180, p), (250, p + 40)), ((774, p), (844, p + 40))):
            d.rectangle([a, b], fill=v['acc'] + (255,))
    d.rounded_rectangle([x0, y0, x1, y1], radius=60, fill=v['panel'] + (255,), outline=v['acc'] + (255,), width=18)
    big = ImageFont.truetype(FONT, 230)
    small = ImageFont.truetype(FONT, 110)
    w = d.textlength(v['prompt'], font=big)
    d.text(((s - w) / 2, 330), v['prompt'], font=big, fill=v['ink'] + (255,))
    w = d.textlength(v['tag'], font=small)
    d.text(((s - w) / 2, 590), v['tag'], font=small, fill=v['ink'] + (255,))
    return im.resize((size, size), Image.LANCZOS)

aqui = Path(__file__).resolve().parent / 'iconos'
for nombre, v in VARIANTES.items():
    for dens, (icon, fg) in DENS.items():
        out = aqui / nombre / f'mipmap-{dens}'
        out.mkdir(parents=True, exist_ok=True)
        dibujar(v, icon).save(out / 'ic_launcher.png', optimize=True)
        # adaptativo: el arte ocupa la zona segura central (72 de 108)
        lienzo = Image.new('RGBA', (fg, fg), (0, 0, 0, 0))
        arte = dibujar(v, round(fg * 72 / 108))
        o = (fg - arte.width) // 2
        lienzo.paste(arte, (o, o), arte)
        lienzo.save(out / 'ic_launcher_foreground.png', optimize=True)
    print(nombre, 'ok')
