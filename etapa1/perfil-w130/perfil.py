from pathlib import Path
p=Path('deps/mundo-X/pc-android/native/x86_cpu.hpp')
s=p.read_text()
def add(old,new):
    global s
    assert s.count(old)==1
    s=s.replace(old,new)
add('  static constexpr std::uint64_t kLocalApicAddress =',Path(__file__).with_name("muestra.inc").read_text()+'  static constexpr std::uint64_t kLocalApicAddress =')
add('      ++scalar_families_[family];',"""      ++scalar_families_[family];
      sample130_.note(op,second,third,part(3),unsigned(decoded_.size()),(rex_&8)!=0,
                      operand_override_,repeat_,before.segments[CS]&3,instructions);""")
p.write_text(s)
