"""Validate both synthetic test dumps using an independent MDMP reader.

Install minidump==0.0.24, then pass the reports directory produced by
reverse_windows_windows_bugcheck_capture_test. The fixtures contain no user
TEB or PEB. This reader logs the expected missing PEB probe to stderr.
"""
import argparse
import sys
from importlib.metadata import version
from pathlib import Path

from minidump.minidumpfile import MinidumpFile


def verify(path, verified):
    with path.open("rb") as handle:
        dump = MinidumpFile.parse_external(handle, str(path))
        assert dump.header.Version == 0xA793
        assert dump.header.NumberOfStreams == 5
        assert dump.sysinfo.ProcessorArchitecture.name == "AMD64"
        assert dump.sysinfo.NumberOfProcessors == 16
        assert dump.exception is None and dump.peb is None
        [thread] = dump.threads.threads
        assert thread.ThreadId == 4 and thread.Teb == 0
        context = thread.ContextObject
        assert context.ContextFlags == 0x100007 and context.EFlags == 0x247
        names = "Rax Rcx Rdx Rbx Rsp Rbp Rsi Rdi R8 R9 R10 R11 R12 R13 R14 R15".split()
        rsp, rip = 0xFFFFA00000000FF8, 0xFFFFF804468BC880
        for i, name in enumerate(names):
            assert getattr(context, name) == (rsp if name == "Rsp" else 0xFEDCBA9800000000 + i)
        assert context.Rip == rip
        assert "source CR3=0x1ad000" in dump.comment_a.data
        reader = dump.get_reader()
        assert reader.read(rip, 4) == bytes.fromhex("48 31 c0 c3")
        stack = bytes.fromhex("08 07 06 05 04 03 02 01 18 17 16 15 14 13 12 11")
        ranges = dump.memory_segments.memory_segments
        assert sum(segment.size for segment in ranges) == (5 if verified else 2) * 4096
        assert thread.Stack.StartOfMemoryRange == rsp
        if verified:
            [module] = dump.modules.modules
            assert (module.name, module.baseaddress) == ("ntoskrnl.exe", 0xFFFFF80446400000)
            assert module.size == 0x1046000 and module.checksum == 0xA6A325
            assert thread.Stack.DataSize == 4104 and reader.read(rsp, 16) == stack
            assert reader.read(0xFFFFB00000000120, 1) == b"\x42"
        else:
            assert not dump.modules.modules
            assert thread.Stack.DataSize == 8 and reader.read(rsp, 8) == stack[:8]
            assert not any(segment.inrange(rsp + 8) for segment in ranges)
        print(f"PASS {path.name} vCPU=3 TID=4 RIP={rip:#018x} RSP={rsp:#018x} "
              f"RFLAGS={context.EFlags:#x} GPR=16 memory_bytes={sum(s.size for s in ranges)} "
              f"ranges={len(ranges)} modules={len(dump.modules.modules)}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reports", type=Path)
    args = parser.parse_args()
    print(f"Independent reader: minidump {version('minidump')}")
    verify(args.reports / "vcpu3-synthetic.dmp", True)
    verify(args.reports / "vcpu3-unmatched.dmp", False)


if __name__ == "__main__":
    if not __debug__:
        sys.exit("Run without -O to enable assertions.")
    main()
