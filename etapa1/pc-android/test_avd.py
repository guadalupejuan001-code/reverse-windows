"""Seed a consent-only disk in the disposable CI AVD, then use the public UI."""
import re,json,os,time,subprocess as sp
from pathlib import Path
import xml.etree.ElementTree as xml
import sys
sys.path.insert(0, "etapa1/pc/tests")
import verify
app=os.environ['APP_PACKAGE']
work=Path('android-evidence')
work.mkdir(exist_ok=True)
def adb(*args):
    return sp.check_output(['adb',*map(str,args)],timeout=80,text=True).strip()
def shot(name):
    (work/(name+'.png')).write_bytes(sp.check_output(['adb','exec-out','screencap','-p']))
def dump():
    for _ in range(4):
        try:
            adb('shell','uiautomator','dump','/data/local/tmp/pc.xml')
            data=adb('exec-out','cat','/data/local/tmp/pc.xml')
            elem=xml.fromstring(data)
            (work/'visible.xml').write_text(data)
            return [(n.get('text','') or n.get('content-desc',''),list(map(int,re.findall(r'\d+',n.get('bounds',''))))) for n in elem.iter('node')]
        except (sp.CalledProcessError,xml.ParseError,sp.TimeoutExpired): time.sleep(.5)
    raise RuntimeError('Android UI')
def locate(pattern,limit=5,click=True):
    for i in range(limit):
        items=dump()
        # API 30 sometimes stalls its launcher during AVD cold start. Only
        # acknowledge this exact system dialog, never a Prime PC ANR.
        if any(s=="Pixel Launcher isn't responding" for s,b in items):
            button=next((b for s,b in items if s=='Wait' and len(b)==4),None)
            if button:
                x,y,x2,y2=button
                shot('avd-launcher-wait')
                print('AVD waiting for Pixel Launcher',flush=True)
                adb('shell','input','tap',(x+x2)//2,(y+y2)//2)
                time.sleep(2)
                continue
        for text,b in items:
            if len(b)==4 and b[3]>b[1] and re.search(pattern,text,re.I):
                print(text,flush=True)
                if click:
                    adb('shell','input','tap',(b[0]+b[2])//2,(b[1]+b[3])//2)
                    time.sleep(1)
                return True
        time.sleep(.7)
    print('Visible', [s[:90] for s,b in items if s][:23],flush=True)
    return False
def tap(pattern,limit=5):
    assert locate(pattern,limit),pattern
def swipe(sign=1):
    a,b=(.78,.25) if sign>0 else (.25,.78)
    adb('shell','input','swipe',w//2,int(h*a),w//2,int(h*b),440)
    time.sleep(1)
def read_report(name):
    for i in range(20):
        paths=set(adb('shell','find /sdcard/Download -name "Prime-PC-*.json"').splitlines())-seen
        if paths:
            f=sorted(paths)[-1]
            seen.add(f)
            dest=work/(name+'.json')
            adb('pull',f,dest)
            return json.loads(dest.read_text())
        time.sleep(1)
    raise RuntimeError('JSON export '+name)
def launch():
    adb('shell','am','start','-W','-n',app+'/com.reversewindows.android.TerminalActivity')
    time.sleep(2)
def choose_media():
    method='downloads' if (power_case or smp_case) else os.getenv('METHOD','keyboard')
    def fileitem():
        for label,b in dump():
            if re.fullmatch(r'PLACA(\.ISO)?',label,re.I):
                return (b[0]+b[2])//2,(b[1]+b[3])//2
    def opened():
        items=dump()
        print("Picker", [label[:70] for label,b in items if label][:12],flush=True)
        return any(label=='Arrancar desde ISO' for label,b in items)
    def keyboard():
        key='KEYCODE_TAB'
        for _ in range(15):
            adb('shell','input','keyevent',key)
            if opened():return True
            key='KEYCODE_TAB'
            for n in xml.parse(work/'visible.xml').iter('node'):
                if n.get('focused')!='true' or not n.get('resource-id','').endswith('/item_root'): continue
                titles=[c.get('text','') for c in n.iter('node') if c.get('resource-id','').endswith('/title')]
                print('Focus',titles,flush=True)
                if any(re.fullmatch(r'PLACA(\.ISO)?',label,re.I) for label in titles):
                    adb('shell','input','keyevent','KEYCODE_ENTER')
                    time.sleep(1)
                    return opened()
                key='KEYCODE_DPAD_DOWN'
        return False
    time.sleep(2)
    shot('picker')
    # AVD may initially show an empty Recent list. Use the Downloads root.
    if not fileitem() or method=='downloads':
        if not locate('^Downloads?$',1):
            tap('Show roots|Open navigation drawer|Mostrar raíces|Abrir.*navegación|Show navigation')
            tap('^Downloads?$|Descargas')
    time.sleep(1)
    point=fileitem()
    if not point and opened():return
    assert point, 'ISO file not listed'
    x,y=point
    print('Selected row',x,y,flush=True)
    if method=='keyboard':
        assert keyboard(), 'Keyboard selection'
    elif method=='downloads':
        out=adb('shell','am','instrument','-w','-e','x',x,'-e','y',y,
                'test.primepc.touch/.Finger')
        print(out,flush=True)
        assert 'finger=delivered' in out
        time.sleep(2)
        shot('after-touch')
        assert opened(), 'Finger selection'
    else:
        raise ValueError(method)
    print('ISO_PICKED',method,flush=True)
power_case=os.getenv('METHOD')=='power'
smp_case=os.getenv('METHOD') in ('smp','hints','ram')
seen=set()
try:
    w,h=map(int,re.findall(r'\d+',adb('shell','wm','size'))[-2:])
    if os.getenv('METHOD') in ('downloads','power','smp','hints','ram'):sp.run(['bash','etapa1/pc-android/touch.sh'],check=True)
    print(adb('install','-r',next(Path('apk').glob('*.apk'))))
    if not power_case and not smp_case:
        print(adb('install','-t','fixture/seed-avd.apk'))
        stage=adb('shell','am','instrument','-w','test.primepc/test.primepc.Seed')
        print(stage,flush=True)
        assert 'NEW_EMPTY_TEST_DISK' in stage
    adb('push','media/acpi-power.iso' if power_case else 'media/ram.iso' if os.getenv('METHOD')=='ram' else 'media/smp.iso' if smp_case else 'media/vendor.iso' ,'/sdcard/Download/PLACA.ISO')
    adb('shell','am','broadcast','-a','android.intent.action.MEDIA_SCANNER_SCAN_FILE','-d','file:///sdcard/Download/PLACA.ISO')
    launch()
    assert locate('^Sin ISO$',click=False)
    shot('inicio')
    swipe()
    tap('^Comprobar placa$')
    time.sleep(3)
    swipe()
    tap('^Guardar JSON$',15)
    verify.post(read_report('post'))
    swipe(-1)
    shot('post')
    tap('^Elegir ISO$')
    choose_media()
    shot('iso')
    tap('^Arrancar desde ISO$')
    if smp_case:
        assert locate('^Apagada .*USB.*pasos',65,False)
        tap('^COM1$')
        shot('smp')
        tap('^Panel$')
        swipe()
        tap('^Guardar JSON$')
        d=read_report('smp')
        verify.smp(d)
        host=d['android_host']
        assert host['windows'] and host['serial_bytes']==len(b'PC_SMP_START PC_SMP_OK')
        assert host['worker_threads']==d['cpu_topology']['host_workers']
        circuit=d['laplace_circuit']
        assert circuit['cpus']>0
        if os.getenv('METHOD')=='ram':
            assert circuit['memory_steps'] and 0<circuit['feedback_loads']<=circuit['folded_stores']<=4096*16
        else:
            assert circuit['register_steps']>0
        if os.getenv('METHOD')=='hints':
            assert host['api']==34 and host['hint_state']!='API_UNAVAILABLE'
        else:
            assert host['api']==30 and host['hint_state']=='API_UNAVAILABLE'
        print('ANDROID_HOST',host)
        tap('^Ver resultados$')
        shot('hilos')
        print('ANDROID_MULTIPROCESSOR_PASS')
    elif power_case:
        assert locate('^USB .*pasos',15,False)
        tap('^COM1$')
        shot('pulsacion-antes')
        tap('^Apagar$')
        shot('apagar')
        tap('^Pulsar botón ACPI$')
        assert locate('^Apagada .*USB.*pasos',15,False)
        shot('s5')
        tap('^Panel$')
        swipe()
        tap('^Guardar JSON$')
        verify.power(read_report('acpi-power'))
        print('ANDROID_ACPI_S5_PASS')
    else:
        assert locate('(Apagada|Detenida).*USB.*pasos',15,False)
        shot('uefi')
        tap('^COM1$')
        shot('serial')
        tap('^Panel$')
        swipe()
        tap('^Guardar JSON$')
        d=read_report('usb')
        verify.board(d)
        assert d['source']=='uefi-usb3' and d['uefi_boot']['qssd_block_writes']==3
        swipe(-1)
        tap('^Expulsar$')
        assert locate('^Sin ISO$',click=False)
        adb('shell','am','force-stop',app)
        adb('shell','rm','/sdcard/Download/PLACA.ISO')
        launch()
        assert locate('^Sin ISO$',click=False)
        tap('^Arrancar desde QSSD$')
        assert locate('(Apagada|Detenida).*QSSD.*pasos',15,False)
        shot('sin-medio')
        tap('^COM1$')
        shot('serie-disco')
        tap('^Panel$')
        swipe()
        tap('^Guardar JSON$')
        disk=read_report('disk')
        verify.board(disk)
        assert disk['source']=='uefi-qssd' and not disk['iso_bytes'] and not disk['iso_file_pread_calls']
        assert 'installer_media' not in disk
        print('ANDROID_DISK_ONLY_PASS',disk['source'],disk['iso_bytes'],flush=True)
    print('PRIME_PC_ANDROID_PASS')
finally:
    shot('final')
    (work/'picker.log').write_text('\n'.join(line[:550] for line in adb('logcat','-d','-t','3000').splitlines() if any(t in line for t in ('Documents','primepc','PLACA.ISO','Stagefright','ActivityTaskManager','AndroidRuntime','FilePicker'))))
    (work/'crash.log').write_text(adb('logcat','-b','crash','-d'))
