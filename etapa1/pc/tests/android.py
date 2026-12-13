"""Exercise normal user controls on a clean test device. No private app access."""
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
            adb('shell','uiautomator','dump','/sdcard/pc.xml')
            data=adb('exec-out','cat','/sdcard/pc.xml')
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
    adb('push','media/PLACA.ISO','/sdcard/Download/PLACA.ISO')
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
    assert locate('^Arrancar desde ISO$',click=False)
    shot('iso')
    tap('^Arrancar desde ISO$')
    assert locate('(Apagada|Detenida).*USB.*pasos',15,False)
    shot('uefi')
    tap('^COM1$')
    shot('serial')
    if not locate('^JSON$',1):
        adb('shell','input','swipe',int(w*.91),int(h*.09),int(w*.13),int(h*.09),480)
        tap('^JSON$')
    d=read_report('usb')
    verify.board(d)
    assert d['source']=='uefi-usb3' and d['uefi_boot']['qssd_block_writes']==0
    tap('^Panel$')
    tap('^Expulsar$')
    adb('shell','am','force-stop',app)
    launch()
    assert locate('^Sin ISO$',click=False)
    tap('^Arrancar desde QSSD$')
    assert locate('cargador|vacío',15,False)
    shot('sin-medio')
    print('PRIME_PC_ANDROID_PASS')
finally:
    shot('final')
    (work/'crash.log').write_text(adb('logcat','-b','crash','-d'))
