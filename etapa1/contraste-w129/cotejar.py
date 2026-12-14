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
