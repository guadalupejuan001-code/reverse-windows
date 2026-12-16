"""Exercise tricky residue, message-length and modulus changes in the same session."""
from pathlib import Path
import sys
line=Path(sys.argv[1]).read_text().splitlines()[0]
tag,ok,msg,sig,mod=line.split()
assert tag=='valid' and ok=='1'
s=int(sig,16)
n=int(mod,16)
new=n^(1<<512)
assert s<new
rows=[line, f'longer_msg 0 {msg}00 {sig} {mod}',f'changed_key 0 {msg} {sig} {new:0512x}']
for i,x in enumerate([2,3,15,31,(1<<32)-1,1<<512,1<<1024,n-1,n-2,n-3,n-4,n//2,(1<<2047)-1]):
    rows.append(f'limit_{i} 0 {msg} {x:0512x} {mod}')
for i,m in enumerate([2**2047+1,2**2048-1,2**2047+2**2016-1,2**2047+2**1024+1]):
    for j,x in enumerate([m-1,m-2,2**2046,2**1984-1]):
        rows.append(f'boundary_{i}_{j} 0 {msg} {x:0512x} {m:0512x}')
Path(sys.argv[2]).write_text('\n'.join(rows)+'\n')
