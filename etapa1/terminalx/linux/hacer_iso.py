#!/usr/bin/env python3
"""ISO con catálogo El Torito EFI (imagen FAT con \\EFI\\BOOT\\BOOTX64.EFI), como las de
Windows, y el mismo archivo en el árbol ISO 9660/Joliet. El núcleo Linux lleva stub EFI e initramfs."""
import io, os, subprocess, sys, tempfile, pycdlib
kernel, salida = sys.argv[1], sys.argv[2]
data = open(kernel, 'rb').read()
with tempfile.TemporaryDirectory() as t:
    img = os.path.join(t, 'efiboot.img')
    kib = ((len(data) + (1 << 20)) // (1 << 20) + 1) * 1024  # núcleo + 1 MiB, en MiB enteros
    subprocess.run(['mkfs.fat', '-C', '-n', 'MUNDOXEFI', img, str(kib)], check=True, capture_output=True)
    env = dict(os.environ, MTOOLS_SKIP_CHECK='1')
    subprocess.run(['mmd', '-i', img, '::/EFI', '::/EFI/BOOT'], check=True, env=env)
    subprocess.run(['mcopy', '-i', img, kernel, '::/EFI/BOOT/BOOTX64.EFI'], check=True, env=env)
    fat = open(img, 'rb').read()
iso = pycdlib.PyCdlib()
iso.new(interchange_level=3, joliet=3, vol_ident='MUNDOX_LINUX')
iso.add_fp(io.BytesIO(fat), len(fat), '/EFIBOOT.IMG;1', joliet_path='/efiboot.img')
iso.add_eltorito('/EFIBOOT.IMG;1', bootcatfile='/BOOT.CAT;1', joliet_bootcatfile='/boot.cat',
                 media_name='noemul', efi=True)
iso.add_directory('/EFI', joliet_path='/EFI')
iso.add_directory('/EFI/BOOT', joliet_path='/EFI/BOOT')
iso.add_fp(io.BytesIO(data), len(data), '/EFI/BOOT/BOOTX64.EFI;1', joliet_path='/EFI/BOOT/BOOTX64.EFI')
leeme = b'Terminal Linux x86 para Mundo X. Nucleo Linux con stub EFI en EFI/BOOT/BOOTX64.EFI.\n'
iso.add_fp(io.BytesIO(leeme), len(leeme), '/LEEME.TXT;1', joliet_path='/LEEME.TXT')
iso.write(salida); iso.close()
print(salida, 'nucleo', len(data), 'imagen EFI', len(fat), 'bytes')

# pycdlib deja la plataforma de la entrada inicial en 0x00 (BIOS). Marcarla EFI (0xEF),
# recalcular la suma de la entrada de validación y declarar el tamaño real de la imagen.
import struct
with open(salida, 'r+b') as f:
    f.seek(17 * 2048); brvd = f.read(2048)
    assert brvd[7:30] == b'EL TORITO SPECIFICATION'
    lba = struct.unpack_from('<I', brvd, 0x47)[0]
    f.seek(lba * 2048); cat = bytearray(f.read(64))
    cat[1] = 0xEF
    cat[28:30] = b'\0\0'
    s = sum(struct.unpack_from('<16H', cat, 0)) & 0xffff
    struct.pack_into('<H', cat, 28, (-s) & 0xffff)
    assert sum(struct.unpack_from('<16H', cat, 0)) & 0xffff == 0
    assert cat[32] == 0x88 and cat[33] & 15 == 0
    struct.pack_into('<H', cat, 32 + 6, min(len(fat) // 512, 0xffff))
    f.seek(lba * 2048); f.write(cat)
print('catalogo El Torito: plataforma EFI, imagen', len(fat) // 512, 'sectores de 512')
