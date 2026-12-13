import json,sys
from pathlib import Path
p=Path(sys.argv[1])
def load(n):
    return json.loads((p/(n+'.json')).read_text())
def hardware(a):
    r,t=a['ram_profile'],a['cpu_topology']
    assert r['usable_bytes']==64<<30 and r['ram_bus_width_bits']==512
    assert r['memory_backend']=='qram-seeded' and r['spill_mode']=='disabled'
    assert (t['cores'],t['threads_per_core'],t['logical_processors'])==(8,2,16)
def post(a):
    hardware(a)
    c=a['checks']
    assert c['iso_boot'] is None
    assert all(v is True for k,v in c.items() if k!='iso_boot'),c
    assert a.get('ether_x86_sessions',{'passed':True})['passed']
    print('POST_PASS',len(c)-1)
def board(a):
    hardware(a)
    assert a['guest_gpu']['pci']['device_id']==0xc083
    assert a['disk']['logical_bytes']==2000000000000
    assert a['qssd_nvme']['attached'] and a['qssd_nvme']['errors']==0
    assert a['laplace']['mode']=='act' and a['laplace']['steps']['phase']>0
    assert a['uefi_boot']['mode']=='native-x64'
if __name__=='__main__':
    post(load('post'))
    u,d=load('usb'),load('disk')
    board(u);board(d)
    assert u['source']=='uefi-usb3' and u['uefi_boot']['qssd_block_writes']==3
    assert d['source']=='uefi-qssd' and not d['iso_bytes'] and not d['iso_file_pread_calls']
    assert 'installer_media' not in d
    im=u['installer_media']
    assert im['read_only'] and im['controller']=='xhci'
    assert im['boot_from_esp']==(p.name in ('torito','hybrid'))
    log=(p/'serie.log').read_text()
    if p.name in ('vendor','torito','hybrid'): assert 'PC_NVRAM_OK' in log
    if p.name=='hybrid':
        assert im['guest_filesystem']=='original' and im['logical_bytes']==2097152
        assert 'HYBRID_USB_PASS' in log
    assert 'INVALID_MEDIA_REJECTED' in log
    print('QSSD_COLD_BOOT_WITHOUT_ISO_PASS',p.name)
