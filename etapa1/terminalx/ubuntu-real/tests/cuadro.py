#!/usr/bin/env python3
"""Recupera el PPM original del invitado sin volver a dibujar la escena."""
import argparse
import base64
import gzip
import hashlib
from collections import Counter
from io import BytesIO
from pathlib import Path

HEADER = b"P6\n640 400\n255\n"
SIZE = len(HEADER) + 640*400*3


def decode(data):
    lines = [line.strip() for line in data.splitlines()]
    if lines.count(b"TX_FRAME_BEGIN") != 1 or lines.count(b"TX_FRAME_END") != 1:
        raise ValueError("Se requiere un solo cuadro completo de la sonda")
    a, b = lines.index(b"TX_FRAME_BEGIN"), lines.index(b"TX_FRAME_END")
    blob = b''.join(lines[a+1:b])
    if not 0 < len(blob) <= 2 * SIZE:
        raise ValueError("longitud de la transferencia")
    raw = base64.b64decode(blob, validate=True)
    with gzip.GzipFile(fileobj=BytesIO(raw)) as stream:
        ppm = stream.read(SIZE+1)
    if len(ppm) != SIZE or not ppm.startswith(HEADER):
        raise ValueError("dimensiones o cabecera PPM")
    p = ppm[len(HEADER):]
    colors = Counter(p[i:i+3] for i in range(0,len(p),3))
    bg = bytes((12,18,35))
    palette = {(52,210,212),(42,134,240),(92,64,198),(246,193,91),(17,109,164),(222,88,75)}
    if any(p[i:i+3] != bg for i in (0,639*3,640*399*3,len(p)-3)):
        raise ValueError("fondo incorrecto")
    faces = sum(colors[bytes(v)]>1000 for v in palette)
    if faces != 3 or not 120000 < colors[bg] < 240000:
        raise ValueError("se esperaban tres caras visibles y un fondo")
    return ppm, faces, len(p)//3 - colors[bg]


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('serie', type=Path)
    parser.add_argument('salida', type=Path)
    args = parser.parse_args()
    ppm, faces, pixels = decode(args.serie.read_bytes())
    with args.salida.open('xb') as output:
        output.write(ppm)
    print('TX_FRAME_PASS', '640x400', 'faces='+str(faces), 'pixels='+str(pixels),
          'sha256='+hashlib.sha256(ppm).hexdigest())
