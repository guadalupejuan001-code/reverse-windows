"""Hardware mutation tests for the new scalar decoder and the ARM64 commit ledger."""
from pathlib import Path
import os, subprocess, sys, tempfile
P=Path(os.environ['P']).resolve()
N=P/'deps/mundo-X/pc-android/native'
T=P/'tests/laplace_family_diagnostic_test.cpp'
mutations=[
 ('closed_not_governed','x86_ether_arm64.hpp','archived->governed[i] += closed;','archived->governed[i] += 0;','countdown closed work must also be expressed and governed'),
 ('hint_as_nop','x86_ether_arm64.hpp','return opcode == 0x0f18 ? F::Cache : F::Registers;','return F::Registers;','PREFETCH and NOP family differential'),
 ('atomic_exchange','x86_retirement_family.hpp','if (op==0x86||op==0x87) return F::Atomic;','if (op==0x86||op==0x87) return F::Registers;','family differential'),
 ('collapse_third_byte','x86_cpu.hpp','++retired_escapes_.bins[second==0x3a][third];','++retired_escapes_.bins[second==0x3a][0];','three-byte retirement'),
 ('one_round_per_dispatch','x86_ether_arm64.inc','entry.decoded->committed_rounds += rounds;','entry.decoded->committed_rounds += 1;','translated per-family differential'),
 ('drop_eviction_history','x86_ether_arm64.hpp','~DecodedBlock() { archive(); --*live; }','~DecodedBlock() { --*live; }','borrowed and copied translation totals after eviction'),
]
with tempfile.TemporaryDirectory() as raw:
    executable=Path(raw)/'test'
    for label,file,anchor,mutation,message in mutations:
        path=N/file; original=path.read_bytes(); text=original.decode()
        assert text.count(anchor)==1,(file,anchor)
        try:
            path.write_text(text.replace(anchor,mutation))
            subprocess.run(['bash',sys.argv[1],str(T),str(executable),'-lz'],check=True)
            result=subprocess.run([str(executable)],capture_output=True,text=True)
            assert result.returncode==1 and result.stderr.rstrip()==message,(label,result.returncode,result.stdout,result.stderr)
            print(label,'DETECTED',message,flush=True)
        finally:
            path.write_bytes(original)
