"""Comprueba sonido.raw de la sonda: el pitido de `tono 440 1` (S16 estéreo a
48 kHz) llegó entero por virtio-snd y su frecuencia es 440 Hz. Uso: ARCHIVO."""
import array, sys

datos = array.array('h', open(sys.argv[1], 'rb').read())
izquierdo = datos[0::2]
while izquierdo and izquierdo[-1] == 0:  # el último periodo se rellena con silencio
    izquierdo.pop()
muestras = len(izquierdo)
cruces = sum(1 for a, b in zip(izquierdo, izquierdo[1:]) if (a < 0) != (b < 0))
hz = cruces / 2 / (muestras / 48000) if muestras else 0
pico = max((abs(x) for x in izquierdo), default=0)
print('sonido: %d muestras, pico %d, %.1f Hz' % (muestras, pico, hz))
assert muestras >= 48000, 'faltan muestras'
assert 11000 <= pico <= 12100, 'amplitud inesperada'
assert abs(hz - 440) < 5, 'frecuencia inesperada'
print('SONIDO_PASS')
