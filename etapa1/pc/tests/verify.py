import json,sys
from pathlib import Path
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
    assert len(c)==22 and c['iso_boot'] is None
    assert all(v is True for k,v in c.items() if k!='iso_boot'),c
    assert a.get('ether_x86_sessions',{'passed':True})['passed']
    print('POST_PASS',len(c)-1)
def board(a):
    hardware(a)
    assert a['guest_gpu']['pci']['device_id']==0xc083
    assert a['disk']['logical_bytes']==2000000000000
    assert a['qssd_nvme']['attached'] and a['qssd_nvme']['errors']==0
    assert a['laplace']['mode']=='act' and a['laplace']['steps']['phase']>0
    boot=a['uefi_boot']
    assert boot['mode']=='native-x64' and not boot['legacy_bios']
    assert a['status']=='halted' and boot['loader_returned'] and not boot['loader_return_status']
    assert not boot['efi_unsupported_calls'] and not boot['last_efi_status']
    if a['source']=='uefi-qssd':
        assert boot['qssd_esp_filesystem'] and boot['qssd_esp_lba']==2048
        assert not boot['qssd_block_writes'] and a['kd_serial']['guest_tx']==len(b'PC_COLD_BOOT_OK')
if __name__=='__main__':
    p=Path(sys.argv[1])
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
    assert all(token in log for token in ['INVALID_MEDIA_REJECTED','PC_INSTALL_OK','PC_COLD_BOOT_OK','PRIME_PC_CYCLE_PASS'])
    if (p/'post-installed.json').exists():
        post(load('post-installed'))
        assert 'POST_PRESERVED_STORAGE_PASS' in log
    print('QSSD_COLD_BOOT_WITHOUT_ISO_PASS',p.name)
