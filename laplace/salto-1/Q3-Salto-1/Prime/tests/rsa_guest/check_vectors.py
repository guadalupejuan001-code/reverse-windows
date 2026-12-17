"""Check the APK's public fixtures against the OpenSSL command line."""
from pathlib import Path
import hashlib
import re
import subprocess
import tempfile

here = Path(__file__).resolve().parent
source = (here / '../../src/rsa_probe/vectors.hpp').read_text()
def vector(name):
    data = re.search(r'\b' + name + r'\{([^}]+)\}', source).group(1)
    return bytes(int(x, 16) for x in re.findall(r'0x([0-9a-f]{2})', data))

message = vector('message')
signature = vector('signature')
modulus = vector('modulus')
public = str(here / 'public.pem.txt')
key_modulus = subprocess.check_output(['openssl', 'rsa', '-pubin', '-in', public,
                                       '-noout', '-modulus'], text=True).strip().split('=')[1]
assert int(key_modulus, 16) == int.from_bytes(modulus, 'big')
def flip_last(value):
    return value[:-1] + bytes([value[-1] ^ 1])
cases = [
    ('valid', message, signature, True),
    ('empty', b'', vector('empty_signature'), True),
    ('message_changed', flip_last(message), signature, False),
    ('signature_changed', message, flip_last(signature), False),
    ('padding_changed', message, vector('bad_padding'), False),
    ('algorithm_changed', message, vector('bad_oid'), False),
    ('truncated', message, signature[:-1], False),
    ('representative_equal_to_n', message, modulus, False),
]
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / 'signature.bin'
    for label, data, sig, expected in cases:
        path.write_bytes(sig)
        check = subprocess.run(['openssl','dgst','-sha256','-verify',public,'-signature',str(path)],
                               input=data, capture_output=True)
        if (check.returncode == 0) != expected:
            raise ValueError(f'{label}: {check.stdout!r} {check.stderr!r}')
        print(label, 'accepted' if expected else 'rejected')
def recovered(sig):
    return pow(int.from_bytes(sig, 'big'), 65537, int.from_bytes(modulus, 'big')).to_bytes(256, 'big')
encoded = recovered(signature)
assert encoded[-32:] == hashlib.sha256(message).digest()
for name, offset in [('bad_padding', 8), ('bad_oid', 219)]:
    modified = bytearray(encoded)
    modified[offset] ^= 1
    assert recovered(vector(name)) == modified
