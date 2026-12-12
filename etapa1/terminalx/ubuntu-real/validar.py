#!/usr/bin/env python3
"""Comprobaciones del motor para el arranque completo de Ubuntu en Prime."""
import sys
from comparar import diagnostic


def expect(ok, label):
    if not ok:
        raise ValueError(label)


def storage(d):
    nvme = d["qssd_nvme"]
    disk = d["disk"]
    rejected = nvme["rejected_commands"]
    # La cola de administración (0) tiene sus propios códigos. La versión de
    # QSSD de esta rama sólo responde al protocolo de información 0 y a CNS
    # 0..3. Dejar visibles los rechazos. Nunca eximir una cola de datos.
    probes = {
        (0, 0x82, 2, 0, 0x01000100, 2048): 'Security Receive 01h, página 1',
        (0, 0x06, 11, 0, 6, 0): 'Identify CNS 6',
    }
    fields = ('queue', 'opcode', 'status', 'nsid', 'cdw10', 'cdw11')
    expect(nvme['attached'] and nvme['ready'] and not nvme['last_fault'], 'estado de NVMe')
    expect(nvme["errors"] == rejected["total"] == len(rejected["latest"]), 'historial de rechazos incompleto')
    for item in rejected['latest']:
        key = tuple(item[k] for k in fields)
        label = probes.pop(key, None)
        expect(label is not None, f'NVMe rechazó una orden inesperada o repetida {item}')
        print('NVME_ADMIN_UNSUPPORTED', label, item)
    expect(disk['logical_bytes'] == 2_000_000_000_000 and disk['transport'] == 'nvme', 'QSSD')
    expect(disk['read_sectors'] > 0 and disk['write_sectors'] > 0 and disk['commits'] > 0, 'falta E/S persistente')
    expect(nvme['nvme_io_commands_completed'] > 0, 'sin órdenes de E/S terminadas')
    usb = d['installer_media']
    expect(usb['usb_reads'] > 0 and usb['xhci_errors'] == usb['usb_scsi_errors'] == 0, 'USB de instalación')
    print('UBUNTU_STORAGE_PASS', disk['read_sectors'], disk['write_sectors'], disk['commits'])


def validate(d):
    r, c = d['ram_profile'], d['cpu_topology']
    expect(r['usable_bytes'] == 64 * 2**30 and r['memory_backend'] == 'qram-seeded', 'perfil QRAM')
    expect(r['field_seeded'] and r['field_writes'] and r['field_seed'] == 0, 'semilla QRAM')
    expect(r['ram_bus_width_bits'] == 512 and r['spill_mode'] == 'disabled', 'bus o respaldo')
    expect((c['cores'], c['threads_per_core'], c['logical_processors'], c['started']) == (8, 2, 16, 16), 'vCPU')
    expect(d['uefi_boot']['exited_boot_services'], 'UEFI')
    expect(d['hal_observed']['work_clock']['steps_per_second'] == 128000000, 'reloj de trabajo')
    storage(d)
    expect(c.get('mmio_end_exclusive') == 1 << 32 and c.get('mmio_start') == 0xe0000000, 'mapa MMIO')
    gpu=d['guest_gpu']
    expect(gpu['pci']['memory_enabled'] and gpu['pci']['bus_master_enabled'], 'PCI C08')
    expect(gpu['laplace_frame_enabled'] and gpu['laplace_frame_ok'] >= 5, 'puerto de Laplace')
    expect(gpu['frame_dma_completions'] >= 5 and gpu['backend_frames'] >= 3 and
           gpu['replayed_frames'] >= 1 and gpu['renderer'] and not gpu['renderer_failures'], 'dibujos C08')
    expect(d['laplace_periodic']['bytes'] > 0, 'copia solapada')
    print('TX_GPU_PASS',gpu['renderer'],gpu['frame_dma_completions'],gpu['replayed_frames'])
    expect(d['network']['rx_frames'] > 0 and d['network']['tx_frames'] > 0, 'NAT')
    expect(d['laplace']['mode'] == 'act', 'modo de Laplace')
    stream = d['laplace_stream']
    expect(stream['gzip_ok'] > 0 and stream['gunzip_ok'] > 0, 'ruta nativa de gzip')
    print('UBUNTU_LAPLACE_PASS', stream, d['laplace_periodic'])


if __name__ == '__main__':
    validate(diagnostic(sys.argv[1]))
