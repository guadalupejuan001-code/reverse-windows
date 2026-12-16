"""Public vectors only. Exponents taken from the fixed verification profile."""
import sys,hashlib
from pathlib import Path
from cryptography.hazmat.primitives.asymmetric import rsa,padding
from cryptography.hazmat.primitives import hashes
from cryptography.exceptions import InvalidSignature
def extra(path):
 out=[]
 for bits in [3072,4096]:
  key=rsa.generate_private_key(public_exponent=65537,key_size=bits)
  n=key.public_key().public_numbers().n
  for i in range(4):
   m=hashlib.shake_256(f'wide-{bits}-{i}'.encode()).digest([1,55,128,576][i])
   s=key.sign(m,padding.PKCS1v15(),hashes.SHA256())
   out.append(f'w{bits}_{i} 1 {m.hex()} {s.hex()} {n:x}')
   out.append(f'w{bits}_{i}_mod 0 {m.hex()}01 {s.hex()} {n:x}')
 path.write_text('\n'.join(out)+'\n')
if __name__=='__main__':
 wide=Path('wide-public.txt')
 if not wide.is_file():extra(wide)
 out=[];skip=0;count=0
 for src in ['cases.txt','edges.txt',wide]:
  for line in Path(src).read_text().splitlines():
   name,ok,m,s,n=line.split()
   sig=bytes.fromhex(s);msg=bytes.fromhex('' if m=='-' else m)
   x=int(s,16);mod=int(n,16);L=len(n)//2;R=1<<(8*L)
   verify=rsa.RSAPublicNumbers(65537,mod).public_key()
   try:verify.verify(sig,msg,padding.PKCS1v15(),hashes.SHA256());v=1
   except InvalidSignature:v=0
   assert v==int(ok)
   if len(sig)!=L or x>=mod:skip+=1;continue
   assert L in [256,384,512] and mod%2 and mod>> (L*8-1)==1
   digest=hashlib.sha256(msg).digest()
   encoded=b'\x00\x01'+b'\xff'*(L-54)+bytes.fromhex('003031300d060960864801650304020105000420')+digest
   assert len(encoded)==L
   assert (int.from_bytes(encoded,'big')==pow(x,65537,mod))==bool(v)
   def le(a):return a.to_bytes(L,'little').hex()
   inv=(-pow(mod,-1,1<<64))%(1<<64)
   out.append(' '.join([name,ok,str(L),hex(inv),le(mod),le(R%mod),le((R*x)%mod),le(pow(x,65537,mod)),encoded.hex()]))
   count+=v
 Path('input.txt').write_text('\n'.join(out)+'\n')
 print(f'OPENSSL_PYTHON_PASS total={len(out)+skip} power={len(out)} early={skip} accepted={count} rejected_in_range={len(out)-count}')
