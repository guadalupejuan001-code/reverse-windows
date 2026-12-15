"""Verify every byte position, including overlapping word comparisons, under sanitizers."""
from pathlib import Path
import tempfile,subprocess,sys
src=Path(sys.argv[1])/'deps/mundo-X/pc-android/native/x86_laplace_terminal.hpp'
s=src.read_text()
body=s[s.index('    template<class T> static bool same_ends'):s.index('    bool identify(')]
code="""#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <iostream>
using U=std::uint64_t;
"""+body+"""
int main(){
 unsigned checks=0;
 for(unsigned n=1;n<=256;++n)for(unsigned offset=0;offset<8;++offset){
   auto a=std::make_unique<std::uint8_t[]>(n+offset);
   auto b=std::make_unique<std::uint8_t[]>(n+7-offset);
   auto p=a.get()+offset;auto q=b.get()+7-offset;
   for(unsigned k=0;k<n;++k)p[k]=q[k]=std::uint8_t(k*197+n);
   if(!same_code(p,q,n))return 1;
   ++checks;
   for(unsigned k=0;k<n;++k){
     q[k]^=std::uint8_t(1u<<(k&7));
     if(same_code(p,q,n))return 2;
     ++checks;
     q[k]=p[k];
   }
 }
 std::cout<<"COMPARE_PASS lengths=256 alignments=8 checks="<<checks<<" mismatches=0"<<std::endl;
}
"""
with tempfile.TemporaryDirectory() as d:
 p=Path(d)/'compare.cpp'
 p.write_text(code)
 subprocess.run(['g++','-std=c++17','-O3','-g','-fno-omit-frame-pointer','-fsanitize=address,undefined','-fno-sanitize-recover=all',str(p),'-o',str(p.with_suffix(''))],check=True)
 subprocess.run([str(p.with_suffix(''))],check=True)
