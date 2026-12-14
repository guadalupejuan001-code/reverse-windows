from pathlib import Path
import json,os,subprocess
tmp=Path(os.environ["RUNNER_TEMP"])
guest=tmp/"laplace-v11/Fuentes/Prime/tests/data/laplace_codec/guest.bin"
out=tmp/"registro"
measures=[]
for wim in ("boot.wim","install.wim"):
    report=json.loads((out/(wim+".json")).read_text())
    def run(version,n,enabled,series):
        args=[tmp/f'test{version}',guest,tmp/(wim+".bin"),str(n),str(enabled)]
        result=subprocess.run(args,capture_output=True,text=True,timeout=240)
        print(wim,series,result.stdout.strip(),result.stderr[-180:],flush=True)
        result.check_returncode()
        row={k:int(v) for k,v in (pair.split('=') for pair in result.stdout.split())}
        assert row["rev"]==version and row["native"]==1 and row["output_checked"]==1
        assert not row["mismatches"] and row["calls"]==12*n and row["on"]==enabled
        measures.append(dict(wim=wim,series=series,**row))
        (out/"huesped.json").write_text(json.dumps(measures,indent=2))
    for version in (127,128):run(version,1,1,"warmup")
    for n in (1,8):
        for version in (127,128,128,127,127,128,128,127):
            run(version,n,1,"paired")
    # Medir por separado la respuesta sin intercepción de descompresiones.
    for enabled in (0,1,1,0):
        run(128,1,enabled,"control")
    assert all(info['matches']==report['compressed'] for info in report['versions'].values())
