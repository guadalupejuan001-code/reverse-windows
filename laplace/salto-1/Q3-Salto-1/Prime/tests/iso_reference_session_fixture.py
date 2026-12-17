"""Self-authored El Torito guest. Two MOV AL,[0011h] read the same BIOS DMA page."""
import pathlib
import sys
from c09_synthetic_iso import BOOT, SECTOR, generate, u16, u32

image = generate()
boot = BOOT * SECTOR
data_sector = 30
image[data_sector * SECTOR:] = bytes((i * 37 + i // 7) & 255 for i in range(2 * SECTOR))
code = bytes.fromhex(
    "0e 1f be 0001 b442 cd13"  # DS=CS, SI=0100h, BIOS EDD read from CD.
    " b80030 8ed8"             # DS=3000h, destination from the DAP.
    " a01100 a01100"           # Read same byte in two consecutive step(1) calls.
    " 3c"                      # Check source value.
) + bytes([image[data_sector * SECTOR + 17]]) + bytes.fromhex(
    " 7402 0f0b b0d1 a21100 a01100 3cd1 7402 0f0b fa f4"
)
image[boot:boot + len(code)] = code
dap = boot + 0x100
image[dap:dap + 16] = bytes(16)
image[dap] = 16
u16(image, dap + 2, 2)
u16(image, dap + 6, 0x3000)
u32(image, dap + 8, data_sector)
pathlib.Path(sys.argv[1]).write_bytes(image)
