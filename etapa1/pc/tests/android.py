"""Seed a consent-only disk in the disposable CI AVD, then use the public UI."""
import re,json,os,time,subprocess as sp
from pathlib import Path
import xml.etree.ElementTree as xml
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
seen=set()
try:
    w,h=map(int,re.findall(r'\d+',adb('shell','wm','size'))[-2:])
    print(adb('install','-r',next(Path('apk').glob('*.apk'))))
    print(adb('install','-t','fixture/seed-avd.apk'))
    stage=adb('shell','am','instrument','-w','test.primepc/test.primepc.Seed')
    print(stage,flush=True)
    assert 'NEW_EMPTY_TEST_DISK' in stage
    adb('push','media/vendor.iso' ,'/sdcard/Download/PLACA.ISO')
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
    if not locate('^PLACA(\\.ISO)?$',2):
        if not locate('^Downloads?$',1):
            tap('Show roots|Open navigation drawer|Mostrar raíces|Abrir.*navegación|Show navigation')
            tap('^Downloads?$|Descargas')
        tap('^PLACA(\\.ISO)?$')
    for _ in range(3):
        if locate('^Arrancar desde ISO$',2,False): break
        if not locate(r'^PLACA(\.ISO)?$',1): break
    assert locate('^Arrancar desde ISO$',click=False)
    shot('iso')
    tap('^Arrancar desde ISO$')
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
    (work/'crash.log').write_text(adb('logcat','-b','crash','-d'))
