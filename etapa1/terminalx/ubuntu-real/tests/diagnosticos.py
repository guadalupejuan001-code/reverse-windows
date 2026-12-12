"""Regresión de los campos presentes, ausentes y ambiguos de Prime."""
import json
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from comparar import devices, diagnostic, summary

d = dict(ram_profile={'usable_bytes':64 << 30}, cpu_topology={'threaded_execution':False},
         laplace={'mode':'act'}, guest_gpu={'gpu_mmio_writes':0})
r = summary(d)
assert r['QRAM lógica (GiB)'] == 64
assert r['GPU en Windows (PnP)'] is None
assert r['Ejecución SMP en varios hilos'] is False
assert r['Escrituras MMIO de la GPU'] == 0
assert r['Sin recorrer confirmados'] is None
try:
    list(devices('sin inventario'))
    raise AssertionError('aceptó un log sin PCI')
except ValueError:
    pass
pci='0000:00:03.0  0x030200  0x1b36:0xc083  sin-controlador\r\nsimpledrmdrmfb\r\n'
t='\n'.join(devices(pci))
assert '1b36:c083 | sin-controlador' in t and 'simpledrm' in t
d['windows_pnp']={'status':'complete','gpu':{'service':'','problem':1}}
assert summary(d)['GPU en Windows (PnP)']=='sin servicio · problema 1'
d['windows_pnp']['status']='identity_unavailable'
assert summary(d)['GPU en Windows (PnP)'] is None
d['qssd_nvme']={'rejected_commands':{'latest':[dict(queue=0,opcode=6,status=11,cdw10=6)],'total':2}}
assert 'Q0 0x06 / 11 / 0x00000006, historial incompleto' in summary(d)['Rechazos NVMe (cola, orden / estado / CDW10)']
with tempfile.TemporaryDirectory() as temp:
    path=Path(temp)/'registro.json'
    for item in [d,dict(last_machine_diagnostic=d),dict(last_machine_diagnostic=json.dumps(d))]:
        path.write_text(json.dumps(item))
        assert diagnostic(path)==d
assert r['Cuadros devueltos por DMA'] is None
d['guest_gpu'].update(hardware_reported=False,renderer='llvmpipe',laplace_frame_ok=6,frame_dma_completions=6)
d['machine']={'graphics_3d_ready':False}
d['guest_gpu']['renderer_ready_at_power_on']=True
r=summary(d)
assert r['3D del vídeo base de PcMachine (campo fijo)'] is False
assert r['Renderizador C08 preparado al encender'] is True
assert r['Aceleración física declarada por el renderizador'] is False
assert r['Cuadros por el puerto de Laplace']==r['Cuadros devueltos por DMA']==6
assert '1b36:c083 | prime_c08' in '\n'.join(devices(pci.replace('sin-controlador','prime_c08')))
print('TX_COMPARE_PASS')
