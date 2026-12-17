"""Create public-only verifier inputs and an independent OpenSSL verdict for each."""
import hashlib
import re
import subprocess
import sys
import tempfile
import warnings
from pathlib import Path
from cryptography import x509
from cryptography.hazmat.primitives import serialization,hashes
from cryptography.hazmat.primitives.asymmetric import padding,rsa
from cryptography.utils import CryptographyDeprecationWarning

here=Path(__file__).resolve().parent
def vectors():
    source=(here/'../../src/rsa_probe/vectors.hpp').read_text()
    def get(name):
        data=re.search(r'\b'+name+r'\{([^}]+)\}',source).group(1)
        return bytes.fromhex(''.join(re.findall(r'0x([a-f0-9]{2})',data)))
    msg,sig,key=get('message'),get('signature'),get('modulus')
    return [('valid',1,msg,sig,key),('empty',1,b'',get('empty_signature'),key),
            ('message_xor',0,flip(msg),sig,key),('signature_xor',0,msg,flip(sig),key),
            ('padding',0,msg,get('bad_padding'),key),('oid',0,msg,get('bad_oid'),key),
            ('truncated',0,msg,sig[:-1],key),('equal_n',0,msg,key,key),
            ('zero',0,msg,bytes(256),key),('one',0,msg,bytes(255)+bytes([1]),key),
            ('max',0,msg,bytes([255])*256,key),('extended',0,msg,b'\0'+sig,key)]
def flip(msg):return msg[:-1]+bytes([msg[-1]^1])
def add(cases,tag,msg,sig,pub):
    n=pub.public_numbers().n.to_bytes(256,'big')
    cases.extend([(tag,1,msg,sig,n),(tag+'_sig',0,msg,flip(sig),n),
                  (tag+'_msg',0,flip(msg) if msg else b'X',sig,n)])
def generate():
    cases=vectors()
    # A public certificate's to-be-signed portion is a real RSA message. This
    # checks a signature, never trust policy, expiration or chain validation.
    for path in sorted(Path('/usr/share/ca-certificates/mozilla').glob('*.crt')):
        with warnings.catch_warnings():
            warnings.simplefilter('ignore',CryptographyDeprecationWarning)
            cert=x509.load_pem_x509_certificate(path.read_bytes())
        pub=cert.public_key()
        if (cert.issuer==cert.subject and cert.signature_algorithm_oid.dotted_string=='1.2.840.113549.1.1.11'
            and isinstance(pub,rsa.RSAPublicKey) and pub.key_size==2048 and pub.public_numbers().e==65537):
            add(cases,'cert_'+path.stem,cert.tbs_certificate_bytes,cert.signature,pub)
    # Fresh RSA keys stay in this process. Include both SHA padding edges.
    for group in range(2):
        sk=rsa.generate_private_key(public_exponent=65537,key_size=2048)
        for n in [0,1,55,56,63,64,65,119,120,127,128,129,1024,4095]:
            msg=hashlib.shake_256(f'{group}-{n}'.encode()).digest(n)
            sig=sk.sign(msg,padding.PKCS1v15(),hashes.SHA256())
            add(cases,f'key{group}_{n}',msg,sig,sk.public_key())
    return cases
def check(cases):
    with tempfile.TemporaryDirectory() as temp:
        pub=Path(temp)/'public.pem'; sig=Path(temp)/'signature.bin'
        for label,expected,msg,signature,mod in cases:
            number=int.from_bytes(mod,'big')
            key=rsa.RSAPublicNumbers(65537,number).public_key()
            pub.write_bytes(key.public_bytes(serialization.Encoding.PEM,serialization.PublicFormat.SubjectPublicKeyInfo))
            sig.write_bytes(signature)
            cp=subprocess.run(['openssl','dgst','-sha256','-verify',str(pub),'-signature',str(sig)],
                              input=msg,capture_output=True)
            # Independent exponentiation and the entire DigestInfo block.
            em=pow(int.from_bytes(signature,'big'),65537,number).to_bytes(256,'big')
            digest_info=bytes.fromhex('3031300d060960864801650304020105000420')+hashlib.sha256(msg).digest()
            verdict=(len(signature)==256 and int.from_bytes(signature,'big')<number and
                    em==b'\0\1'+b'\xff'*(253-len(digest_info))+b'\0'+digest_info)
            if cp.returncode not in (0,1) or (cp.returncode==0)!=bool(expected) or verdict!=bool(expected):
                raise ValueError('reference disagreement '+label)
    print(f'RSA_REFERENCE_PASS total={len(cases)} accepted={sum(r[1] for r in cases)} '
          f'rejected={sum(not r[1] for r in cases)} keys={len(set(r[-1] for r in cases))} '
          f'certificates={sum(r[0].startswith("cert_") and r[1] for r in cases)}')
if __name__=='__main__':
    dest=Path(sys.argv[1])
    if dest.exists():
        data=[(name,int(v),*(bytes.fromhex(t if t!='-' else '') for t in (msg,sig,key)))
              for name,v,msg,sig,key in (s.split() for s in dest.read_text().splitlines())]
        check(data)
    else:
        data=generate()
        check(data)
        dest.write_text(''.join(f'{label} {v} {msg.hex() or "-"} {sig.hex()} {key.hex()}\n'
                                for label,v,msg,sig,key in data))
