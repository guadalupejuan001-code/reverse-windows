"""Derive an SMP regression guest from Prime's zero-fill test without altering Prime."""
from pathlib import Path
from subprocess import run
import platform,re
import sys
tests=Path(sys.argv[1]).resolve()/'tests'
out=Path(sys.argv[2]).resolve()
guest=(tests/'zero_fill_guest.s').read_text()
# Each AP receives an independent parameter record at 0x30000+id*128.
# The fill instructions, entry trampoline and final register capture stay unchanged.
guest=guest[:guest.index('    cmp esi, 1')]+"""    cmp esi, 0
    jz sleep
    cmp esi, [rbp + 0x48]
    ja sleep
    mov eax, esi
    shl eax, 7
    add ebp, eax
    jmp zero
sleep:
    sti
    hlt
    jmp sleep
"""+guest[guest.index('\nzero:'):]
(out/'equipo.s').write_text(guest)
# Build the same x86 guest on native ARM64 without a cross assembler.
original=bytes(int(x,16) for x in re.findall(r'0x([a-fA-F0-9]{2})',(tests/'zero_fill_guest.inc').read_text()))
start=original.index(bytes.fromhex("83fe017422"))
end=original.index(bytes.fromhex("0f20e0"))
data=original[:start]+bytes.fromhex("83fe00740e3b7548770989f0c1e00701c5eb04fbf4ebfc")+original[end:]
if platform.machine()=='x86_64':
    run(['as','--64','-o','equipo.o','equipo.s'],cwd=out,check=True)
    run(['ld','-Ttext=0x8100','--oformat','binary','-o','equipo.bin','equipo.o'],cwd=out,check=True)
    if data!=(out/'equipo.bin').read_bytes():raise ValueError("SMP guest mismatch")
s=(tests/'zero_fill_burst_test.cpp').read_text()
s=s.replace('#include "zero_fill_guest.inc"',','.join(hex(x) for x in data))
s=s[:s.index('struct Outcome')]+(Path(__file__).with_name('equipo.inc').read_text().replace('/*STARTUP*/',s[s.index('    PcMachine pc(kRamBytes);'):s.index('    for (unsigned offset = 0;')]).replace('/*SIPI*/',s[s.index('    cpu.write32(kLapic + 0xf0'):s.index('    const auto start = Clock::now();')]))
s=s.replace('cpu.enable_ether_arm64_blocks();','board.set_ether_blocks(threaded);')
s=s.replace('    if (threaded) board.enable_threaded_smp(kHostWorkers);','''    if(threaded)board.enable_threaded_smp(kHostWorkers);
    if(threaded){
        board.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);
        board.set_law_composer(true,true);
        board.enable_laplace_circuit(true);
        board.enable_adaptive_bus(true,true);
    }''')
s=s.replace('    board.enable_work_clock(32\'000\'000);',"""    board.enable_work_clock(32'000'000);
    board.set_work_clock_turn_steps(quantum);""")
s=s.replace(' ? kBurstPages : 1);',' ? cap : 1);')
s=s.replace('0x5eed2026, kMiB','0x5eed2026 ^ initial, kMiB')
assert 'enable_adaptive_bus(true,true)' in s and ' ? cap : 1' in s
(out/'equipo.cpp').write_text(s)
