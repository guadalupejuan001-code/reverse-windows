"""Verify QRAM references at El Torito launch and after an INT 13h read."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tests"))
from c09_synthetic_iso import BOOT, CATALOG, SECTOR, generate, u16, u64


def test_image():
    iso = generate()
    start = BOOT * SECTOR
    u16(iso, CATALOG * SECTOR + 38, 8)  # Load exactly one QRAM page at 0x20000.
    iso[start:start + 2 * SECTOR] = bytes(2 * SECTOR)

    # Copy-on-write the initial image. Then ask the BIOS to read those same
    # sectors again and check that the optical source still has its first byte.
    program = bytearray(b"\xfa\x0e\x1f"                 # CLI; PUSH CS; POP DS.
                        b"\x80\x3e\x00\x08\x5a\x75\x00"  # CMP [0800h],5Ah; JNE failure.
                        b"\xc6\x06\x00\x08\xa5"        # MOV [0800h],A5h.
                        b"\x80\x3e\x00\x08\xa5\x75\x00"  # CMP [0800h],A5h; JNE failure.
                        b"\xbe\x00\x01\xb4\x42\xcd\x13\x72\x00"  # INT 13h AH42; JC failure.
                        b"\xb8\x00\x30\x8e\xc0"        # MOV AX,3000h; MOV ES,AX.
                        b"\x26\x80\x3e\x00\x08\x5a\x75\x00"  # CMP ES:[0800h],5Ah.
                        b"\xb8Y\x0e\xcd\x10\xf4")     # Print Y through the BIOS and halt.
    for displacement in (9, 21, 30, 43):
        assert program[displacement] == 0
        program[displacement] = len(program) - displacement - 1
    program.append(0xf4)
    iso[start:start + len(program)] = program
    iso[start + SECTOR] = 0x5A
    iso[start + 0x100] = 16
    u16(iso, start + 0x102, 2)
    u16(iso, start + 0x106, 0x3000)
    u64(iso, start + 0x108, BOOT)
    return iso


def main():
    with tempfile.TemporaryDirectory() as work:
        medium = Path(work) / "qram-firmware.iso"
        data = test_image()
        medium.write_bytes(data)
        result = subprocess.run(
            [sys.argv[1], "--qram", "--qram-iso-references", "--iso", str(medium), "--steps", "2000"],
            check=True, capture_output=True, text=True, timeout=20,
        )
        evidence = json.loads(result.stdout)
        bios = evidence["storage_io"]["bios_boot_media"]
        assert evidence["vga_text"].startswith("Y"), evidence["machine"]
        assert evidence["machine"]["ram_usable_bytes"] == 64 << 30
        assert bios["boot_image_reference_pages"] == 1 and bios["reads"] == 1, bios
        assert evidence["qram_paginas_referenciadas_iso"] == 1, bios
        assert evidence["guest_supervisor"]["handoff_step"] is None
        assert medium.read_bytes() == data
        print(json.dumps({"e820_bytes": 64 << 30, "boot_pages": bios["boot_image_reference_pages"],
                          "bios_disk_reads": bios["reads"], "private_write_preserved_source": True}))


if __name__ == "__main__":
    main()
