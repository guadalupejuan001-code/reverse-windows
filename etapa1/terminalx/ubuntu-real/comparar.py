#!/usr/bin/env python3
"""Compara JSON de Terminal X y Windows Reverse. Sólo lee contadores de la VM."""
from pathlib import Path
import argparse
import json
import re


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

    def pnp(device):
        if read('windows_pnp.status') != 'complete':
            return None
        key = 'windows_pnp.' + device
        service = read(key + '.service')
        problem = read(key + '.problem')
        if not isinstance(service, str) or not isinstance(problem, int):
            return None
        return f'{service or "sin servicio"} · problema {problem}'

    def rejected():
        log = read('qssd_nvme.rejected_commands')
        if not isinstance(log, dict) or not isinstance(log.get('latest'), list):
            return None
        items = []
        for event in log['latest']:
            keys = ('queue', 'opcode', 'status', 'cdw10')
            if not isinstance(event, dict) or any(type(event.get(k)) is not int for k in keys):
                return None
            queue, op, code, cdw10 = (event[k] for k in keys)
            items.append(f'Q{queue} 0x{op:02X} / {code} / 0x{cdw10:08X}')
        if log.get('total') != len(items):
            items.append('historial incompleto')
        return ', '.join(items) or 'ninguno'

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
        'Hilos del motor, incluidos auxiliares': read('cpu_topology.host_workers'),
        'Ejecución SMP en varios hilos': read('cpu_topology.threaded_execution'),
        'Trabajo SMP en paralelo (pasos)': read('cpu_topology.threaded_guest_steps'),
        'Inicio del mapa MMIO (bytes)': read('cpu_topology.mmio_start'),
        'Fin exclusivo del mapa MMIO (bytes)': read('cpu_topology.mmio_end_exclusive'),
        'Salió de UEFI': read('uefi_boot.exited_boot_services'),
        'Pantalla GOP': read('uefi_boot.gop_active'),
        'VRAM lógica (GB)': ratio('guest_gpu.logical_vram_bytes', 10**9),
        'VRAM residente (MiB)': ratio('guest_gpu.resident_vram_bytes', 2**20),
        'Escrituras MMIO de la GPU': read('guest_gpu.gpu_mmio_writes'),
        '3D del vídeo base de PcMachine (campo fijo)': read('machine.graphics_3d_ready'),
        'Renderizador C08 preparado al encender': read('guest_gpu.renderer_ready_at_power_on'),
        'Renderizador de la C08': read('guest_gpu.renderer') or None,
        'Aceleración física declarada por el renderizador': read('guest_gpu.hardware_reported'),
        'Cuadros por el puerto de Laplace': read('guest_gpu.laplace_frame_ok'),
        'Cuadros devueltos por DMA': read('guest_gpu.frame_dma_completions'),
        'Datos de cuadros por DMA (bytes)': read('guest_gpu.frame_dma_bytes'),
        'Cuadros renderizados': read('guest_gpu.backend_frames'),
        'Cuadros reutilizados': read('guest_gpu.replayed_frames'),
        'Errores de renderizado': read('guest_gpu.renderer_failures'),
        'GPU en Windows (PnP)': pnp('gpu'),
        'NVMe en Windows (PnP)': pnp('nvme'),
        'xHCI en Windows (PnP)': pnp('xhci'),
        'Medio de origen': read('installer_media.source_filesystem'),
        'Sistema presentado por USB': read('installer_media.guest_filesystem'),
        'Datos leídos por USB (bytes)': read('installer_media.usb_bytes'),
        'Errores xHCI': read('installer_media.xhci_errors'),
        'QSSD lógico (TB)': ratio('disk.logical_bytes', 10**12),
        'NVMe listo': read('qssd_nvme.ready'),
        'Errores NVMe': read('qssd_nvme.errors'),
        'Rechazos NVMe (cola, orden / estado / CDW10)': rejected(),
        'Confirmaciones del QSSD': read('disk.commits'),
        'Sectores leídos del QSSD': read('disk.read_sectors'),
        'Sectores escritos al QSSD': read('disk.write_sectors'),
        'Paquetes enviados por la VM': read('network.tx_frames'),
        'Paquetes recibidos por la VM': read('network.rx_frames'),
        'Audio reproducido (contador played)': read('sound.played'),
        'Interrupciones LAPIC': read('irq.lapic_delivered'),
        'Reloj configurado (pasos/s virtual)': read('hal_observed.work_clock.configured_steps_per_second'),
        'Reloj activo (pasos/s virtual)': read('hal_observed.work_clock.steps_per_second'),
        'Modo Laplace': read('laplace.mode'),
        'Pasos contabilizados': phase,
        'Resueltos por leyes': laws,
        'Porcentaje resuelto por leyes': round(100*laws/phase, 3) if phase and laws is not None else None,
        'Sin recorrer confirmados': read(r+'desglose_resolucion.sin_recorrer_confirmados'),
        'Transformaciones CPU y memoria': read(r+'joint_transformations.processor_and_memory'),
        'Transformaciones disco y memoria': read(r+'joint_transformations.disk_and_memory'),
        'Pasos agrupados': read('ether_coverage.batched_steps'),
        'Pasos traducidos con Éter': read('ether_coverage.translated_steps'),
        'Pasos por ciclos cerrados': read('laplace.steps.cycle_closed_form'),
        'Copias periódicas (bytes)': read('laplace_periodic.bytes'),
        'Gzip finalizados': read('laplace_stream.gzip_ok'),
        'Gunzip finalizados': read('laplace_stream.gunzip_ok'),
        'Solicitudes de flujo rechazadas': read('laplace_stream.rejected'),
    }


def devices(log):
    """Sólo datos del inventario de maquina. Un contador en cero no identifica el controlador."""
    text = re.sub(r'\x1b\[[0-9;?]*[a-zA-Z]', '', log)
    rows = {}
    for line in text.splitlines():
        m = re.fullmatch(r'[0-9a-f:.]+\s+0x([0-9a-f]{6})\s+0x([0-9a-f]{4}):0x([0-9a-f]{4})\s+([\w.-]+)', line.strip())
        if not m:
            continue
        pci_class, vendor, device, driver = m.groups()
        name = {'030200':'GPU 3D', '010802':'NVMe', '0c0330':'USB xHCI',
                '020000':'Red', '040100':'Audio'}.get(pci_class)
        if name:
            rows[(name, vendor + ':' + device)] = driver
    if not rows:
        raise ValueError('Se necesita la salida del comando maquina en la consola de Ubuntu')
    yield '### Dispositivos declarados por Ubuntu'
    yield ''
    yield '| Función | PCI | Controlador en el bus PCI |'
    yield '| --- | --- | --- |'
    for (name, pci), driver in rows.items():
        yield f'| {name} | {pci} | {driver} |'
    if 'simpledrmdrmfb' in text.splitlines():
        yield ''
        yield 'La consola usa simpledrm. El estado del controlador 3D figura por separado.'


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
    ap.add_argument('--serie-ubuntu', type=Path, help='registro opcional de la consola que contiene maquina')
    args = ap.parse_args()
    print(*table(args.diagnosticos), sep='\n')
    if args.serie_ubuntu:
        print()
        print(*devices(args.serie_ubuntu.read_text(encoding='utf-8', errors='replace')), sep='\n')
