"""Reduced SMP guest. Keep the original setup and validation paths."""
from pathlib import Path
import subprocess,sys
source=Path(sys.argv[1])
prime=Path(sys.argv[2])
target=Path(sys.argv[3])
subprocess.run([sys.executable,source/'equipo.py',prime,target],check=True)
path=target/'equipo.cpp'
s=path.read_text()
def change(a,b):
 global s
 if s.count(a)!=1:raise ValueError(a)
 s=s.replace(a,b)
change("const auto active=2+next()%6;", "const unsigned active=2;")
change("const unsigned quantum=quanta[next()%6],cap=caps[next()%6];", "const unsigned quantum=32,cap=2;")
change("unsigned n=1+next()%3;", "unsigned n=1;")
change("const unsigned len=128*units[next()%12];", "const unsigned len=page_count*kPage;")
change("auto addr=kBase+(id-1)*3*kMiB+2*kMiB-(next()%3)*kPage+(next()%4)*128;", "auto addr=kBase+(id-1)*3*kMiB;")
change("const unsigned limit=turns%3==0 ? limits[next()%22] : 1+(next()%65536);","const unsigned limit=budget;")
change("unsigned current_mode=0;", "unsigned current_mode=0, page_count=8, budget=704;")
change("try {\n        for(unsigned i=0;i<count;++i) {", """if(argc>3)page_count=std::stoul(argv[3]);
    if(argc>4)budget=std::stoul(argv[4]);
    try {
        for(unsigned i=0;i<count;++i) {""")
path.write_text(s)
