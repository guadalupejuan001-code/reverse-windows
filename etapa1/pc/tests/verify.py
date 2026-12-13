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
    assert {'acpi_tables','madt_topology','acpi_reset','ioapic_24','acpi_power_sci','ioapic_eoi'}<=set(c)
    assert len(c)==28 and c['iso_boot'] is None
    assert all(v is True for k,v in c.items() if k!='iso_boot'),c
    assert a.get('ether_x86_sessions',{'passed':True})['passed']
    print('POST_PASS',len(c)-1)
def scheduling(a,enabled=True):
    t=a['cpu_topology']
    limit=t['host_workers_capacity']
    assert 1<=t['host_workers']<=limit<=16
    assert t['threaded_execution']==(enabled and limit>=2)
    assert a['mundo_x_state']['causal_wait']['enabled']==t['threaded_execution']
    assert 0<=t['host_workers_peak_dispatch']<=t['host_workers']
def smp(a,enabled=True):
    hardware(a)
    scheduling(a,enabled)
    steps,ether,circuit=a['laplace']['steps'],a['ether_coverage'],a['laplace_circuit']
    families=a['mundo_x_state']['family_work']['familias_con_operador']
    ordered=sum(families[k]['gobernado'] for k in ('memoria_ciclos_en_orden','registros_ciclos_en_orden'))
    assert circuit['register_steps']+circuit['memory_steps']<=ordered==ether['ordered_laplace_steps']
    assert ordered<=ether['batched_steps']==steps['law']
    assert steps['phase']==sum(steps[k] for k in ('translated','interpreted','law','cycle_closed_form'))
    t=a['cpu_topology']
    assert t['started']==16 and a['status']=='powered_off' and a['pc_power']['s5']
    assert a['uefi_boot']['exited_boot_services'] and not a['uefi_boot']['qssd_block_writes']
    assert 'cpu_fault' not in a and a['kd_serial']['guest_tx']==len(b'PC_SMP_START PC_SMP_OK')
    if t['threaded_execution']:
        assert t['host_workers_peak_dispatch']>1 and t['multi_worker_dispatches']>0
        assert 0<t['multi_worker_guest_steps']<=t['threaded_guest_steps']
    else:
        assert t['multi_worker_dispatches']==0
    print('SMP_PASS',t['started'],t['host_workers_capacity'],t['host_workers_peak_dispatch'],t['multi_worker_guest_steps'])
def board(a):
    hardware(a)
    scheduling(a)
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
def power(a):
    hardware(a)
    scheduling(a)
    assert a['status']=='powered_off' and a['source']=='uefi-usb3' and 'cpu_fault' not in a
    boot=a['uefi_boot']
    assert boot['exited_boot_services'] and not boot['loader_returned'] and not boot['efi_unsupported_calls']
    assert not boot['qssd_block_writes'] and a['kd_serial']['guest_tx']==len(b'PC_POWER_READY PC_POWER_OK')
    p=a['pc_power']
    assert p['s5'] and not p['sci_active'] and not p['pm1_status']&256
    for k in ('power_requests','power_acknowledged','sci_deliveries','directed_eois','suppressed_eois','level_releases'):
        assert p[k]==1,(k,p)
    print('ACPI_POWER_AFTER_EXIT_PASS')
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
    power(load('acpi-power'))
    assert 'PC_POWER_READY PC_POWER_OK' in log
    reboot=load('acpi-reset')
    board(reboot)
    assert reboot['source']=='uefi-qssd' and reboot['boot_progress']['restarts']==1
    assert reboot['boot_progress']['last_restart']=='port92'
    print('ACPI_RESET_TO_DISK_PASS')
    print('QSSD_COLD_BOOT_WITHOUT_ISO_PASS',p.name)
