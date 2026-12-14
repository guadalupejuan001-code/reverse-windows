from pathlib import Path
import sys
p=Path(sys.argv[1]); f=p/'x86_cpu.hpp'
s='#include <fstream>\n'+f.read_text()
s=s.replace('  struct LaplaceCodecStats {',Path(__file__).with_name('observar-wim.inc').read_text()+'\n  struct LaplaceCodecStats {')
s=s.replace('    if (!codec_armed_) return false;', '    if (probe_return(rip))return true;\n    if (!codec_armed_) return false;')
s=s.replace('    if (laplace_codec_stop(eip) && laplace_codec_step())','    if(probe_return(eip))trcheck();\n    if (laplace_codec_stop(eip) && laplace_codec_step())')
needle='if (codec_enabled_ && cpl() == 3) laplace_codec_call(eip, return_ip);'
for fn,t in [(f,s),(p/'x86_ether_arm64.inc',(p/'x86_ether_arm64.inc').read_text())]:
 assert t.count(needle)==1
 fn.write_text(t.replace(needle,'trcall(eip,return_ip);\n    '+needle))
# Anclar la variante de observación por separado. Conservar el control de CMake.
import subprocess,os
def git(*args):
 return subprocess.check_output(['git','-C','deps/mundo-X',*args],text=True).strip()
before=git('rev-parse','HEAD')
git('add','pc-android/native/x86_cpu.hpp','pc-android/native/x86_ether_arm64.inc')
git('-c','user.name=Codex','-c','user.email=codex@users.noreply.github.com','commit','-qm','Observación temporal de llamadas WIM')
after=git('rev-parse','HEAD')
lock=Path('config/dependencies.lock.json')
assert lock.read_text().count(before)==1
lock.write_text(lock.read_text().replace(before,after))
(Path(os.environ['RUNNER_TEMP'])/'registro'/'sonda.sha').write_text(after+'\n')
