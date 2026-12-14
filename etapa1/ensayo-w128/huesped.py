"""Adaptación del banco de PcMachine a 12 bloques WIM reales de 32 KiB."""
from pathlib import Path
import re,sys
text=Path(sys.argv[1]).read_text()
def once(old,new):
    global text
    assert text.count(old)==1,old
    text=text.replace(old,new)
once('cpu.set_laplace_codec_sampling(1);','// Muestreo predeterminado de la CPU.')
once('unsigned repeat) {','unsigned repeat, bool enabled) {')
once('cpu.enable_laplace_codecs(true);','cpu.enable_laplace_codecs(enabled);')
once('i<30000','i<150000')
once('const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>', 'const auto usec = std::chrono::duration_cast<std::chrono::microseconds>')
once('require(argc == 3, "usage: guest.bin casos.bin");','require(argc == 5, "guest.bin casos.bin vueltas activo");')
text=text[:text.index('  std::cout << "AB_WIM')] + r'''
  std::cout << "rev=" << REV << " native=" << native << " us=" << usec;
#if REV >= 128
  const auto& d=cpu.laplace_dispatch_stats().control;
  std::cout << " reuse=" << d.reuse_hits << " stores=" << d.reuse_stores << " reuse_bytes=" << d.reuse_bytes;
#endif
''' + text[text.index('  return {cpu.instructions'):]
text=text[:text.index('    require(cases.size()')] + r'''
    require(cases.size() == 12 && p==raw.size(),"input");
    const auto repeat=std::stoul(argv[3]);
    bool enabled=std::stoul(argv[4])>0;
    require(repeat==1 || repeat==8, "repeat");
    const auto data=run(guest,cases,repeat,enabled);
    const auto& m=data.stats;
    std::cout << " on=" << enabled << " calls=" << cases.size()*repeat << " sampled=" << m.sampled
              << " takeovers=" << m.takeovers << " verified=" << m.verified << " mismatches=" << m.mismatches
              << " gates=" << m.gates << " steps=" << data.steps << " bytes=" << m.takeover_bytes
              << " unsafe=" << m.unsafe << " declined=" << m.declined << " output_checked=1" << std::endl;
    require(!m.mismatches && (enabled || !m.takeovers), "guest decoder mismatch");
''' + text[text.index('    return 0;\n  } catch'):]
text=text[text.index('#include <chrono>'):]
Path(sys.argv[2]).write_text(text)
