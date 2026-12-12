#!/usr/bin/env python3
"""Compara JSON de Terminal X y Windows Reverse. Sólo lee contadores de la VM."""
from pathlib import Path
import argparse
import json


def diagnostic(path):
    doc = json.loads(Path(path).read_text(encoding='utf-8-sig'))
    d = doc.get('last_machine_diagnostic', doc)
    if isinstance(d, str):
        d = json.loads(d)
    if not isinstance(d, dict) or not {'cpu_topology', 'ram_profile', 'laplace'} <= d.keys():
        raise ValueError(f'{path} no contiene el diagnóstico de Prime')
    return d


def summary(d):
    def read(key):
        item = d
        for field in key.split('.'):
            if not isinstance(item, dict):
                return None
            item = item.get(field)
        return item

    def ratio(k, divisor):
        value = read(k)
        return round(value/divisor, 2) if isinstance(value, (int, float)) else None

    r = 'mundo_x_state.resolution.'
    phase, laws = read(r+'governed_steps'), read(r+'resolved_by_law_steps')
    return {
        'QRAM lógica (GiB)': ratio('ram_profile.usable_bytes', 2**30),
        'Motor de RAM': read('ram_profile.memory_backend'),
        'Semilla': read('ram_profile.ram_seed_hex'),
        'Escrituras por semilla': read('ram_profile.field_writes'),
        'Bus de RAM (bits)': read('ram_profile.ram_bus_width_bits'),
        'QRAM residente (MiB)': ratio('ram_profile.resident_bytes', 2**20),
        'Respaldo de RAM en disco': read('ram_profile.spill_mode'),
        'vCPU configuradas': read('cpu_topology.logical_processors'),
        'vCPU iniciadas': read('cpu_topology.started'),
        'Hilos de ejecución del motor': read('cpu_topology.host_workers'),
        'Trabajo SMP en paralelo (pasos)': read('cpu_topology.threaded_guest_steps'),
        'Salió de UEFI': read('uefi_boot.exited_boot_services'),
        'Pantalla GOP': read('uefi_boot.gop_active'),
        'VRAM lógica (GB)': ratio('guest_gpu.logical_vram_bytes', 10**9),
        'Escrituras MMIO de la GPU': read('guest_gpu.gpu_mmio_writes'),
        'Motor 3D listo': read('machine.graphics_3d_ready'),
        'Medio de origen': read('installer_media.source_filesystem'),
        'Sistema presentado por USB': read('installer_media.guest_filesystem'),
        'Datos leídos por USB (bytes)': read('installer_media.usb_bytes'),
        'Errores xHCI': read('installer_media.xhci_errors'),
        'QSSD lógico (TB)': ratio('disk.logical_bytes', 10**12),
        'NVMe listo': read('qssd_nvme.ready'),
        'Errores NVMe': read('qssd_nvme.errors'),
        'Sectores leídos del QSSD': read('disk.read_sectors'),
        'Sectores escritos al QSSD': read('disk.write_sectors'),
        'Paquetes enviados por la VM': read('network.tx_frames'),
        'Paquetes recibidos por la VM': read('network.rx_frames'),
        'Audio reproducido (contador played)': read('sound.played'),
        'Interrupciones LAPIC': read('irq.lapic_delivered'),
        'Frecuencia del reloj de trabajo (pasos/s)': read('hal_observed.work_clock.steps_per_second'),
        'Modo Laplace': read('laplace.mode'),
        'Pasos contabilizados': phase,
        'Resueltos por leyes': laws,
        'Porcentaje resuelto por leyes': round(100*laws/phase, 3) if phase and laws is not None else None,
        'Sin recorrer confirmados': read(r+'desglose_resolucion.sin_recorrer_confirmados'),
        'Pasos agrupados': read('ether_coverage.batched_steps'),
        'Pasos traducidos con Éter': read('ether_coverage.translated_steps'),
        'Pasos por ciclos cerrados': read('laplace.steps.cycle_closed_form'),
        'Copias periódicas (bytes)': read('laplace_periodic.bytes'),
        'Gzip finalizados': read('laplace_stream.gzip_ok'),
        'Gunzip finalizados': read('laplace_stream.gunzip_ok'),
        'Solicitudes de flujo rechazadas': read('laplace_stream.rejected'),
    }


def display(value):
    if value is None:
        return 'sin dato'
    if isinstance(value, bool):
        return 'sí' if value else 'no'
    return str(value).replace('|', r'\|').replace('\n', ' ')


def table(files):
    rows = [summary(diagnostic(f)) for f in files]
    headings = ['Indicador'] + [Path(f).name for f in files]
    def line(values):
        return '| ' + ' | '.join(map(display, values)) + ' |'
    yield line(headings)
    yield line(['---'] * len(headings))
    for label in rows[0]:
        yield line([label] + [r[label] for r in rows])


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('diagnosticos', nargs='+', type=Path)
    args = ap.parse_args()
    print(*table(args.diagnosticos), sep='\n')
