// Laplace director, wide level: which instructions Éter cannot read may still
// run inside a translated dispatch. Plain integer, bit and SSE work may; I/O,
// interrupts, system registers, far transfers, REP strings, HLT and PAUSE must
// go back to the scheduler.
#include "../pc_machine.hpp"

#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <vector>

namespace {
unsigned failures = 0, cases = 0;

void expect(std::initializer_list<std::uint8_t> bytes, bool plain, const char* what) {
  const std::vector<std::uint8_t> b(bytes);
  ++cases;
  if (cosmic_pc::Cpu::director_plain_form(b.data(), unsigned(b.size()), true) != plain) {
    ++failures;
    std::cerr << "FALLA " << what << "\n";
  }
}
}  // namespace

int main() {
  expect({0xc3}, true, "RET");
  expect({0x48, 0x92}, true, "XCHG RAX,RDX");
  expect({0x48, 0x98}, true, "CDQE");
  expect({0x0f, 0x94, 0xc0}, true, "SETE AL");
  expect({0x48, 0x0f, 0xba, 0x30, 0x01}, true, "BTR QWORD [RAX],1");
  expect({0x48, 0x0f, 0xa3, 0xd1}, true, "BT RCX,RDX");
  expect({0xf3, 0x48, 0x0f, 0xbc, 0xc0}, true, "TZCNT RAX,RAX");
  expect({0x65, 0x48, 0x03, 0x0d, 0, 0, 0, 0}, true, "ADD RCX,GS:[...]");
  expect({0xf7, 0xf6}, true, "DIV ESI");
  expect({0x90}, true, "NOP");
  // OpenCode (Bun) on ARM64: SSSE3/SSE4 maps 0F 38 and 0F 3A are plain computation.
  expect({0x66, 0x0f, 0x38, 0x00, 0xc1}, true, "PSHUFB");
  expect({0x66, 0x0f, 0x3a, 0x14, 0xc0, 0x01}, true, "PEXTRB");
  expect({0xf2, 0x0f, 0x38, 0xf1, 0xc1}, true, "CRC32");
  expect({0x66, 0x0f, 0x38, 0xdc, 0xc1}, true, "AESENC");
  expect({0x66, 0x0f, 0xef, 0xc0}, true, "PXOR");
  expect({0x96}, true, "XCHG ESI,EAX");
  expect({0xf0, 0x48, 0x0f, 0xb1, 0x0a}, true, "LOCK CMPXCHG");
  expect({0xf3, 0x90}, false, "PAUSE");
  expect({0xf4}, false, "HLT");
  expect({0xfa}, false, "CLI");
  expect({0xfb}, false, "STI");
  expect({0x9d}, false, "POPF");
  expect({0x48, 0xcf}, false, "IRETQ");
  expect({0xcd, 0x80}, false, "INT 80h");
  expect({0xe6, 0x80}, false, "OUT 80h,AL");
  expect({0xec}, false, "IN AL,DX");
  expect({0xf3, 0x48, 0xab}, false, "REP STOSQ");
  expect({0xf3, 0xa4}, false, "REP MOVSB");
  expect({0x0f, 0x01, 0xd0}, false, "XGETBV (0F 01)");
  expect({0x0f, 0x05}, false, "SYSCALL");
  expect({0x0f, 0x30}, false, "WRMSR");
  expect({0x0f, 0x32}, false, "RDMSR");
  expect({0x0f, 0x22, 0xd8}, false, "MOV CR3,RAX");
  expect({0x0f, 0xa2}, false, "CPUID");
  expect({0x8e, 0xd8}, false, "MOV DS,AX");
  expect({0xc4, 0xe2, 0x79}, false, "VEX");
  expect({0x66}, false, "prefijo solo");
  expect({0x48}, false, "REX solo");
  if (failures) {
    std::cerr << "X86_DIRECTOR_FORM_FAIL " << failures << " de " << cases << "\n";
    return 1;
  }
  std::cout << "X86_DIRECTOR_FORM_PASS " << cases << "\n";
  return 0;
}
