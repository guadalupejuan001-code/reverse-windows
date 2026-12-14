"""Force every admissible call down the original guest path in a test copy."""
from pathlib import Path
import sys
base=Path(sys.argv[1])
p=base/'x86_laplace_wim.inc'
s=p.read_text()
key='const bool observe=gate.confirmations<4 || gate.since>=63;'
line='try { same=wim_same(); } catch(const Trap&) {}'
assert s.count(key)==s.count(line)==1
s=s.replace(key,'const bool observe=true;')
s=s.replace(line,line+"""
      // Only numerical evidence leaves this run. Nothing from the guest buffers.
      { static std::ofstream audit("cotejos.csv");
        audit<<w.bytes<<','<<same<<','<<(instructions-w.start)<<std::endl; }
""")
p.write_text(s)
h=base/'x86_cpu.hpp'
h.write_text('#include <fstream>\n'+h.read_text())
# Pin the instrumented CPU separately. CMake verifies the new SHA too.
import os, subprocess
prime=base.parents[3]
mx=prime/'deps/mundo-X'
assert mx==base.parents[1]
os.environ.update(GIT_AUTHOR_NAME='Codex',GIT_AUTHOR_EMAIL='codex@users.noreply.github.com',
                  GIT_COMMITTER_NAME='Codex',GIT_COMMITTER_EMAIL='codex@users.noreply.github.com',
                  GIT_AUTHOR_DATE='2026-12-14T16:40:00Z',GIT_COMMITTER_DATE='2026-12-14T16:40:00Z')
def git(*args):
    return subprocess.check_output(['git','-C',mx,*args],text=True).strip()
before=git('rev-parse','HEAD')
assert before=='d16be47d49162bdb553ec3dca5787e28137716c8'
git('add','pc-android/native/x86_cpu.hpp','pc-android/native/x86_laplace_wim.inc')
git('-c','commit.gpgsign=false','commit','-qm','Test only: compare each LZX payload to the original Windows return')
after=git('rev-parse','HEAD')
assert not git('status','--porcelain')
lock=prime/'config/dependencies.lock.json'
assert lock.read_text().count(before)==1
lock.write_text(lock.read_text().replace(before,after))
(Path(os.environ['RUNNER_TEMP'])/'registro'/'cotejo.sha').write_text(after+'\n')
