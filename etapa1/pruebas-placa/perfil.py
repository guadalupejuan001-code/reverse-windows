"""Keep the pinned CPU immutable. Exercise both #GP paths on the current model."""
from pathlib import Path
import sys

prime=Path(sys.argv[1])
fixture=prime/'deps/mundo-X/pc-android/native/tests/x86_cpu_profile_test.cpp'
test=fixture.read_text()
old='cpu.fault->code == FaultCode::UnsupportedState &&\n             cpu.fault->reason.find("deadbeef")'
new='''cpu.fault->code == FaultCode::ProtectionFault &&
             cpu.unknown_msr_reads()==1 && cpu.unknown_msr_writes()==i &&
             cpu.last_unknown_msr()==0xdeadbeefU &&
             cpu.fault->reason.find("deadbeef")'''
if test.count(old)!=1 or test.count('#include "../x86_cpu.hpp"')!=1:
    raise RuntimeError("Review the pinned MSR fixture before adapting it")
(prime/'tests/pc_cpu_profile.cpp').write_text(test.replace(old,new).replace(
    '#include "../x86_cpu.hpp"', '#include "x86_cpu.hpp"'))
with (prime/'CMakeLists.txt').open('a') as f:
    f.write('\nset_property(TARGET reverse_windows_cpu_profile_test PROPERTY SOURCES tests/pc_cpu_profile.cpp)\n')
