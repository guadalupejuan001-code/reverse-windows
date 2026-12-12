#!/usr/bin/env python3
"""Un error de datos o un rechazo distinto debe suspender la prueba."""
from contextlib import redirect_stdout
from copy import deepcopy
import io
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from validar import storage

admin = [
    dict(queue=0, opcode=130, status=2, nsid=0, cdw10=16777472, cdw11=2048),
    dict(queue=0, opcode=6, status=11, nsid=0, cdw10=6, cdw11=0),
]
disk = dict(logical_bytes=2_000_000_000_000, transport='nvme', read_sectors=15, write_sectors=4, commits=2)
nvme = dict(attached=True, ready=True, last_fault='', errors=2,
            rejected_commands=dict(total=2, latest=admin), nvme_io_commands_completed=4)
usb = dict(usb_reads=23, xhci_errors=0, usb_scsi_errors=0)
base = dict(qssd_nvme=nvme, disk=disk, installer_media=usb)


def test(value, should_pass):
    try:
        with redirect_stdout(io.StringIO()):
            storage(value)
    except ValueError:
        if should_pass:
            raise
    else:
        if not should_pass:
            raise AssertionError(value)


test(base, True)
test(dict(base, qssd_nvme=dict(nvme, errors=0, rejected_commands=dict(total=0, latest=[]))), True)
for key, value in (('queue', 1), ('nsid', 1), ('opcode', 1), ('cdw11', 0), ('status', 1)):
    x = deepcopy(base)
    x['qssd_nvme']['rejected_commands']['latest'][0][key] = value
    test(x, False)
for overrides in [dict(errors=3), dict(ready=False), dict(last_fault='dma'),
                  dict(rejected_commands=dict(total=2, latest=[admin[1],admin[1]]))]:
    test(dict(base, qssd_nvme=dict(nvme, **overrides)), False)
test(dict(base, installer_media=dict(usb, xhci_errors=1)), False)
test(dict(base, disk=dict(disk, write_sectors=0)), False)
print('TX_STORAGE_GUARD_PASS cases=13')
