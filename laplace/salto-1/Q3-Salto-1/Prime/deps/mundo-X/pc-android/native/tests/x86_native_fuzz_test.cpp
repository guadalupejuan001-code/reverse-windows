// Differential fuzzer: one random x86-64 instruction at a time, executed from
// the same registers, flags, XMM state, MXCSR and memory by this host's
// processor and by the Mundo X interpreter. The host only serves as the
// reference; it never executes guest work. x86-64 Linux hosts only.
//
// Both sides run the instruction at the same linear address and see the same
// 8 KiB data window at the same linear address, so memory operands, RIP-relative
// forms and address-size truncation are compared exactly. Flags that the SDM
// leaves undefined for the case are masked; so are destinations it leaves
// undefined (BSF/BSR of zero). Encodings for features that the guest CPUID does
// not advertise are reported apart: there the expected guest answer is #UD or
// an unimplemented-opcode stop, never a different result.
#include <iostream>

#if defined(__x86_64__) && defined(__linux__) && !defined(__ANDROID__) && \
    (defined(__GNUC__) || defined(__clang__))

#include <pc_machine.hpp>

#include <algorithm>
#include <array>
#include <csetjmp>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iomanip>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <cpuid.h>
#include <sys/mman.h>
#include <ucontext.h>

namespace native_fuzz {

struct alignas(64) State {
  std::uint64_t gpr[16];  // rax rcx rdx rbx rsp rbp rsi rdi r8..r15
  std::uint64_t rflags;
  std::uint32_t mxcsr, pad;
  std::uint8_t xmm[16][16];
};
static_assert(offsetof(State, rflags) == 0x80 && offsetof(State, mxcsr) == 0x88 &&
              offsetof(State, xmm) == 0x90 && sizeof(State) >= 0x190);

}  // namespace native_fuzz

extern "C" {
__attribute__((used)) native_fuzz::State fuzz_in, fuzz_out;
__attribute__((used)) std::uint64_t fuzz_host_rsp, fuzz_code_entry;
void fuzz_enter();
void fuzz_exit();
}

// Load every register from fuzz_in, jump to the instruction; the instruction is
// followed by JMP [RIP+0] to fuzz_exit, which stores every register before it
// touches the stack or the flags. Neither stub changes the guest-visible state.
__asm__(R"(
  .pushsection .text
  .globl fuzz_enter
  .type fuzz_enter,@function
fuzz_enter:
  push %rbx
  push %rbp
  push %r12
  push %r13
  push %r14
  push %r15
  mov %rsp, fuzz_host_rsp(%rip)
  ldmxcsr fuzz_in+0x88(%rip)
  movdqu fuzz_in+0x090(%rip), %xmm0
  movdqu fuzz_in+0x0a0(%rip), %xmm1
  movdqu fuzz_in+0x0b0(%rip), %xmm2
  movdqu fuzz_in+0x0c0(%rip), %xmm3
  movdqu fuzz_in+0x0d0(%rip), %xmm4
  movdqu fuzz_in+0x0e0(%rip), %xmm5
  movdqu fuzz_in+0x0f0(%rip), %xmm6
  movdqu fuzz_in+0x100(%rip), %xmm7
  movdqu fuzz_in+0x110(%rip), %xmm8
  movdqu fuzz_in+0x120(%rip), %xmm9
  movdqu fuzz_in+0x130(%rip), %xmm10
  movdqu fuzz_in+0x140(%rip), %xmm11
  movdqu fuzz_in+0x150(%rip), %xmm12
  movdqu fuzz_in+0x160(%rip), %xmm13
  movdqu fuzz_in+0x170(%rip), %xmm14
  movdqu fuzz_in+0x180(%rip), %xmm15
  pushq fuzz_in+0x80(%rip)
  popfq
  mov fuzz_in+0x00(%rip), %rax
  mov fuzz_in+0x08(%rip), %rcx
  mov fuzz_in+0x10(%rip), %rdx
  mov fuzz_in+0x18(%rip), %rbx
  mov fuzz_in+0x28(%rip), %rbp
  mov fuzz_in+0x30(%rip), %rsi
  mov fuzz_in+0x38(%rip), %rdi
  mov fuzz_in+0x40(%rip), %r8
  mov fuzz_in+0x48(%rip), %r9
  mov fuzz_in+0x50(%rip), %r10
  mov fuzz_in+0x58(%rip), %r11
  mov fuzz_in+0x60(%rip), %r12
  mov fuzz_in+0x68(%rip), %r13
  mov fuzz_in+0x70(%rip), %r14
  mov fuzz_in+0x78(%rip), %r15
  mov fuzz_in+0x20(%rip), %rsp
  jmp *fuzz_code_entry(%rip)
  .size fuzz_enter, .-fuzz_enter

  .globl fuzz_exit
  .type fuzz_exit,@function
fuzz_exit:
  mov %rax, fuzz_out+0x00(%rip)
  mov %rcx, fuzz_out+0x08(%rip)
  mov %rdx, fuzz_out+0x10(%rip)
  mov %rbx, fuzz_out+0x18(%rip)
  mov %rsp, fuzz_out+0x20(%rip)
  mov %rbp, fuzz_out+0x28(%rip)
  mov %rsi, fuzz_out+0x30(%rip)
  mov %rdi, fuzz_out+0x38(%rip)
  mov %r8, fuzz_out+0x40(%rip)
  mov %r9, fuzz_out+0x48(%rip)
  mov %r10, fuzz_out+0x50(%rip)
  mov %r11, fuzz_out+0x58(%rip)
  mov %r12, fuzz_out+0x60(%rip)
  mov %r13, fuzz_out+0x68(%rip)
  mov %r14, fuzz_out+0x70(%rip)
  mov %r15, fuzz_out+0x78(%rip)
  mov fuzz_host_rsp(%rip), %rsp
  pushfq
  popq fuzz_out+0x80(%rip)
  stmxcsr fuzz_out+0x88(%rip)
  movdqu %xmm0, fuzz_out+0x090(%rip)
  movdqu %xmm1, fuzz_out+0x0a0(%rip)
  movdqu %xmm2, fuzz_out+0x0b0(%rip)
  movdqu %xmm3, fuzz_out+0x0c0(%rip)
  movdqu %xmm4, fuzz_out+0x0d0(%rip)
  movdqu %xmm5, fuzz_out+0x0e0(%rip)
  movdqu %xmm6, fuzz_out+0x0f0(%rip)
  movdqu %xmm7, fuzz_out+0x100(%rip)
  movdqu %xmm8, fuzz_out+0x110(%rip)
  movdqu %xmm9, fuzz_out+0x120(%rip)
  movdqu %xmm10, fuzz_out+0x130(%rip)
  movdqu %xmm11, fuzz_out+0x140(%rip)
  movdqu %xmm12, fuzz_out+0x150(%rip)
  movdqu %xmm13, fuzz_out+0x160(%rip)
  movdqu %xmm14, fuzz_out+0x170(%rip)
  movdqu %xmm15, fuzz_out+0x180(%rip)
  cld
  pushq $0x1f80
  ldmxcsr (%rsp)
  add $8, %rsp
  pop %r15
  pop %r14
  pop %r13
  pop %r12
  pop %rbp
  pop %rbx
  ret
  .size fuzz_exit, .-fuzz_exit
  .popsection
)");

namespace native_fuzz {
namespace {

using cosmic_pc::Cpu;
using cosmic_pc::FaultCode;
using cosmic_pc::PcMachine;
using cosmic_pc::StepResult;

constexpr std::uint64_t kData = 0x100000, kDataBytes = 0x2000, kCode = 0x180000;
constexpr std::uint64_t kMargin = 0x300;
constexpr std::uint32_t kArith = Cpu::CF | Cpu::PF | Cpu::AF | Cpu::ZF | Cpu::SF | Cpu::OF;
constexpr std::uint32_t kCompared = kArith | Cpu::DF;
enum Reg : unsigned { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15 };
constexpr const char* kRegNames[16]{"rax","rcx","rdx","rbx","rsp","rbp","rsi","rdi",
                                    "r8","r9","r10","r11","r12","r13","r14","r15"};

// ---------------------------------------------------------------- native side

sigjmp_buf g_jump;
volatile sig_atomic_t g_signal = 0;
volatile std::uint64_t g_trapno = 0, g_error = 0, g_address = 0;
native_fuzz::State g_fault_state;  // registers where the host stopped on a fault
std::uint64_t g_fault_rip = 0;
std::uint8_t* g_data = nullptr;
std::uint8_t* g_code = nullptr;

void on_signal(int signal, siginfo_t* info, void* raw) {
  const auto* context = static_cast<const ucontext_t*>(raw);
  g_signal = signal;
  g_trapno = std::uint64_t(context->uc_mcontext.gregs[REG_TRAPNO]);
  g_error = std::uint64_t(context->uc_mcontext.gregs[REG_ERR]);
  g_address = reinterpret_cast<std::uint64_t>(info->si_addr);
  const auto& gr = context->uc_mcontext.gregs;
  static constexpr int order[16]{REG_RAX, REG_RCX, REG_RDX, REG_RBX, REG_RSP, REG_RBP, REG_RSI, REG_RDI,
                                 REG_R8, REG_R9, REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15};
  for (int i = 0; i < 16; ++i) g_fault_state.gpr[i] = std::uint64_t(gr[order[i]]);
  g_fault_state.rflags = std::uint64_t(gr[REG_EFL]);
  g_fault_rip = std::uint64_t(gr[REG_RIP]);
  if (context->uc_mcontext.fpregs) {
    g_fault_state.mxcsr = context->uc_mcontext.fpregs->mxcsr;
    std::memcpy(g_fault_state.xmm, context->uc_mcontext.fpregs->_xmm, sizeof g_fault_state.xmm);
  }
  siglongjmp(g_jump, 1);
}

void install_native() {
  g_data = static_cast<std::uint8_t*>(mmap(reinterpret_cast<void*>(kData), kDataBytes, PROT_READ | PROT_WRITE,
      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0));
  g_code = static_cast<std::uint8_t*>(mmap(reinterpret_cast<void*>(kCode), 0x1000,
      PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0));
  if (g_data != reinterpret_cast<std::uint8_t*>(kData) || g_code != reinterpret_cast<std::uint8_t*>(kCode))
    throw std::runtime_error("cannot map the fixed native data/code windows");
  static std::vector<std::uint8_t> alternate(1 << 16);
  stack_t stack{};
  stack.ss_sp = alternate.data();
  stack.ss_size = alternate.size();
  if (sigaltstack(&stack, nullptr) != 0) throw std::runtime_error("sigaltstack failed");
  struct sigaction action{};
  action.sa_sigaction = on_signal;
  action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
  sigemptyset(&action.sa_mask);
  for (int signal : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP})
    if (sigaction(signal, &action, nullptr) != 0) throw std::runtime_error("sigaction failed");
}

__attribute__((noinline)) bool native_call() {
  if (sigsetjmp(g_jump, 1) != 0) return false;
  fuzz_enter();
  return true;
}

// ---------------------------------------------------------------- host

// Features of the reference processor. A case that needs one the host lacks
// is skipped: the host could not answer it.
enum Feature : std::uint32_t {
  kSse3 = 1, kPclmul = 2, kSsse3 = 4, kSse42 = 8, kMovbe = 16, kPopcnt = 32, kAes = 64,
  kBmi2 = 128, kAdx = 256, kSha = 512
};
std::uint32_t host_features() {
  unsigned a = 0, b = 0, c = 0, d = 0;
  std::uint32_t features = 0;
  if (__get_cpuid(1, &a, &b, &c, &d)) {
    if (c & (1U << 0)) features |= kSse3;
    if (c & (1U << 1)) features |= kPclmul;
    if (c & (1U << 9)) features |= kSsse3;
    if (c & (1U << 20)) features |= kSse42;
    if (c & (1U << 22)) features |= kMovbe;
    if (c & (1U << 23)) features |= kPopcnt;
    if (c & (1U << 25)) features |= kAes;
  }
  if (__get_cpuid_count(7, 0, &a, &b, &c, &d)) {
    if (b & (1U << 8)) features |= kBmi2;
    if (b & (1U << 19)) features |= kAdx;
    if (b & (1U << 29)) features |= kSha;
  }
  return features;
}

// ---------------------------------------------------------------- cases

struct Case {
  std::string name;
  std::vector<std::uint8_t> code, native_code;  // native_code empty: the same bytes
  State in{};
  std::array<std::uint8_t, kDataBytes> data{};
  std::uint32_t undefined_flags = 0;
  std::uint16_t ignore_gpr = 0;
  std::uint16_t fixed = 0;      // registers constrained by an operand
  bool advertised = true;       // the guest CPUID advertises the feature
  bool repeat = false;          // a REP string instruction: step until it leaves
  bool absent = false;          // --split-pages: the window's second page is not present
  std::uint32_t requires = 0;   // host features needed to answer the case
};

struct Outcome {
  bool faulted = false;
  int vector = -1;  // -2: the interpreter stopped on an unimplemented encoding
  std::string reason;
  std::uint64_t rip = 0;
  State state{};
  std::array<std::uint8_t, kDataBytes> data{};
  bool fault_state = false;  // state, rip and data hold the machine at the fault
};

Outcome run_native(const Case& c) {
  Outcome out;
  std::memcpy(g_data, c.data.data(), kDataBytes);
  const auto& code = c.native_code.empty() ? c.code : c.native_code;
  std::memset(g_code, 0xcc, 0x1000);
  std::memcpy(g_code, code.data(), code.size());
  const std::uint8_t jump[6]{0xff, 0x25, 0, 0, 0, 0};
  std::memcpy(g_code + code.size(), jump, sizeof(jump));
  const auto exit = reinterpret_cast<std::uint64_t>(&fuzz_exit);
  std::memcpy(g_code + code.size() + sizeof(jump), &exit, sizeof(exit));
  fuzz_in = c.in;
  fuzz_code_entry = kCode;
  g_signal = 0;
  if (c.absent) mprotect(g_data + 0x1000, 0x1000, PROT_NONE);
  if (native_call()) {
    out.state = fuzz_out;
    out.rip = kCode + c.code.size();
  } else {
    out.faulted = true;
    out.vector = int(g_trapno);
    out.reason = "signal " + std::to_string(int(g_signal));
    out.state = g_fault_state;
    out.rip = g_fault_rip;
    out.fault_state = true;
  }
  if (c.absent) mprotect(g_data + 0x1000, 0x1000, PROT_READ | PROT_WRITE);
  std::memcpy(out.data.data(), g_data, kDataBytes);
  return out;
}

int vector_of(FaultCode code) {
  switch (code) {
    case FaultCode::DivideError: return 0;
    case FaultCode::DebugException: return 1;
    case FaultCode::InvalidInstruction: return 6;
    case FaultCode::DeviceNotAvailable: return 7;
    case FaultCode::SegmentNotPresent: return 11;
    case FaultCode::StackFault: return 12;
    case FaultCode::ProtectionFault: case FaultCode::SegmentLimit: return 13;
    case FaultCode::PageFault: return 14;
    case FaultCode::X87FloatingPoint: return 16;
    case FaultCode::SimdFloatingPoint: return 19;
    default: return -2;
  }
}

struct Guest {
  PcMachine machine;
  // --split-pages: the window's second 4 KiB page lives in a distant physical
  // frame, as in any process under Linux. Operands that straddle the two pages
  // then reach two unrelated frames (the identity map hides that case).
  static constexpr std::uint64_t kAlias = 0x9f0000, kTables = 0xa00000, kAbsentTables = 0xa10000;
  bool split = false, absent_loaded = false;
  std::uint64_t physical_of(std::uint64_t linear) const {
    return split && linear >= kData + 0x1000 && linear < kData + 0x2000 ? kAlias + (linear - kData - 0x1000) : linear;
  }
  void split_pages() {
    auto& cpu = machine.cpu;
    const auto pml4 = kTables, pdpt = kTables + 0x1000, pd = kTables + 0x2000, pt = kTables + 0x3000;
    std::vector<std::uint8_t> zero(0x4000, 0);
    cpu.memory.write_block(pml4, zero.data(), zero.size());
    cpu.write64(pml4, pdpt | 3);
    cpu.write64(pdpt, pd | 3);
    cpu.write64(pd, pt | 3);                                       // 0-2 MiB in 4 KiB pages
    for (std::uint64_t i = 1; i < 8; ++i) cpu.write64(pd + 8 * i, (i << 21) | 0x83);  // 2-16 MiB
    for (std::uint64_t i = 0; i < 512; ++i) cpu.write64(pt + 8 * i, (i << 12) | 3);
    cpu.write64(pt + 8 * ((kData + 0x1000) >> 12), kAlias | 3);
    // The same map with the second page not present (bit 0 clear).
    cpu.memory.write_block(kAbsentTables, zero.data(), zero.size());
    cpu.write64(kAbsentTables, (kAbsentTables + 0x1000) | 3);
    cpu.write64(kAbsentTables + 0x1000, (kAbsentTables + 0x2000) | 3);
    cpu.write64(kAbsentTables + 0x2000, (kAbsentTables + 0x3000) | 3);
    for (std::uint64_t i = 1; i < 8; ++i) cpu.write64(kAbsentTables + 0x2000 + 8 * i, (i << 21) | 0x83);
    for (std::uint64_t i = 0; i < 512; ++i) cpu.write64(kAbsentTables + 0x3000 + 8 * i, (i << 12) | 3);
    cpu.write64(kAbsentTables + 0x3000 + 8 * ((kData + 0x1000) >> 12), kAlias);
    load_cr3(pml4);
    split = true;
  }
  // MOV CR3, RAX through the instruction itself: it drops every cached walk.
  void load_cr3(std::uint64_t tables) {
    auto& cpu = machine.cpu;
    const std::uint8_t code[] = {0x0f, 0x22, 0xd8, 0xf4};
    cpu.memory.write_block(kCode, code, sizeof code);
    cpu.regs[RAX] = tables;
    cpu.eip = kCode;
    cpu.halted = false;
    cpu.fault.reset();
    if (cpu.step() != StepResult::Executed || cpu.fault || cpu.cr3 != tables)
      throw std::runtime_error("could not load the split page tables");
    absent_loaded = tables == kAbsentTables;
  }
  void write_window(const std::uint8_t* data) {
    machine.cpu.memory.write_block(kData, data, 0x1000);
    machine.cpu.memory.write_block(physical_of(kData + 0x1000), data + 0x1000, 0x1000);
  }
  void read_window(std::uint8_t* data) {
    machine.cpu.memory.read_block(kData, data, 0x1000);
    machine.cpu.memory.read_block(physical_of(kData + 0x1000), data + 0x1000, 0x1000);
  }
  Guest() {
    machine.boot_long_mode_demo();
    machine.run(4000);
    auto& cpu = machine.cpu;
    if (!cpu.is_long_mode() || !cpu.halted || cpu.fault) throw std::runtime_error("guest fixture did not reach long mode");
    cpu.enable_page_translation_cache();
    cpu.use_windows_x64_profile();       // The CPUID and features Windows sees.
    cpu.cr0 = (cpu.cr0 & ~0xcU) | 0x2U;  // MP, no EM/TS: SSE is usable.
    cpu.cr4 |= 0x600U;                   // OSFXSR, OSXMMEXCPT.
    cpu.idtr = {0, 0};                   // Exceptions stop the step instead of being delivered.
  }
  Outcome run(const Case& c) {
    auto& cpu = machine.cpu;
    Outcome out;
    if (split && c.absent != absent_loaded) load_cr3(c.absent ? kAbsentTables : kTables);
    cpu.fault.reset();
    cpu.halted = false;
    for (unsigned i = 0; i < 16; ++i) cpu.regs[i] = c.in.gpr[i];
    cpu.eflags = std::uint32_t(c.in.rflags & kCompared) | 2U;
    cpu.mxcsr = c.in.mxcsr;
    for (unsigned i = 0; i < 16; ++i) for (unsigned j = 0; j < 16; ++j) cpu.xmm[i][j] = c.in.xmm[i][j];
    write_window(c.data.data());
    std::vector<std::uint8_t> code = c.code;
    code.resize(code.size() + 16, 0xf4);
    cpu.memory.write_block(kCode, code.data(), code.size());
    cpu.eip = kCode;
    unsigned steps = 0;
    for (;;) {
      const auto result = cpu.step();
      ++steps;
      if (result == StepResult::Faulted || cpu.fault) {
        out.faulted = true;
        out.vector = cpu.fault ? vector_of(cpu.fault->code) : -2;
        out.reason = cpu.fault ? cpu.fault->describe() : "faulted";
        out.fault_state = true;
        break;
      }
      if (!c.repeat || cpu.eip != kCode || steps > 4096) break;
      // The production board batches the remaining iterations when it can.
      if (cpu.rep_batch_candidate()) (void)cpu.try_rep_batch(1U + unsigned(c.in.gpr[RCX] & 63U));
      if (cpu.eip != kCode) break;
    }
    cpu.materialize_ether_flags();
    out.rip = cpu.eip;
    for (unsigned i = 0; i < 16; ++i) out.state.gpr[i] = cpu.regs[i];
    out.state.rflags = cpu.eflags;
    out.state.mxcsr = cpu.mxcsr;
    for (unsigned i = 0; i < 16; ++i) for (unsigned j = 0; j < 16; ++j) out.state.xmm[i][j] = cpu.xmm[i][j];
    read_window(out.data.data());
    return out;
  }
};

// ---------------------------------------------------------------- generator

struct Rng {
  std::uint64_t s;
  std::uint64_t next() {
    s += 0x9e3779b97f4a7c15ULL;
    auto z = s;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
  }
  unsigned below(unsigned n) { return unsigned(next() % n); }
  bool chance(unsigned percent) { return below(100) < percent; }
};

std::uint64_t interesting(Rng& r) {
  static constexpr std::uint64_t table[]{
      0, 1, 2, 3, 7, 8, 0xf, 0x10, 0x1f, 0x20, 0x21, 0x3f, 0x40, 0x41, 0x7f, 0x80, 0x81, 0xff, 0x100,
      0x7fff, 0x8000, 0xffff, 0x10000, 0x7fffffff, 0x80000000, 0xffffffff, 0x100000000ULL,
      0x7fffffffffffffffULL, 0x8000000000000000ULL, 0xffffffffffffffffULL, 0xfffffffffffffffeULL,
      0x8000000000000001ULL, 0xffffffff80000000ULL, 0x00000000ffff0000ULL, 0x0000ffff00000000ULL};
  switch (r.below(6)) {
    case 0: return table[r.below(sizeof(table) / sizeof(table[0]))];
    case 1: return r.next() & 0xff;
    case 2: return r.next() >> r.below(64);
    case 3: return ~(r.next() >> r.below(64));
    default: return r.next();
  }
}

void random_lane(Rng& r, std::uint8_t* lane16) {
  static constexpr std::uint32_t floats[]{0, 0x80000000U, 0x3f800000U, 0xbf800000U, 0x7f800000U, 0xff800000U,
      0x7fc00000U, 0xffc00000U, 0x7fa00000U, 0x00000001U, 0x807fffffU, 0x7f7fffffU, 0x4f000000U, 0xcf000000U,
      0x5f000000U, 0x3effffffU, 0x3f000000U};
  static constexpr std::uint64_t doubles[]{0, 0x8000000000000000ULL, 0x3ff0000000000000ULL,
      0xbff0000000000000ULL, 0x7ff0000000000000ULL, 0xfff0000000000000ULL, 0x7ff8000000000000ULL,
      0x7ff4000000000000ULL, 0x0000000000000001ULL, 0x800fffffffffffffULL, 0x41e0000000000000ULL,
      0xc1e0000000000000ULL, 0x43e0000000000000ULL, 0x3fe0000000000000ULL, 0x3fdfffffffffffffULL};
  switch (r.below(4)) {
    case 0:
      for (unsigned i = 0; i < 16; i += 4) {
        const auto v = r.chance(50) ? floats[r.below(sizeof(floats) / 4)] : std::uint32_t(r.next());
        std::memcpy(lane16 + i, &v, 4);
      }
      break;
    case 1:
      for (unsigned i = 0; i < 16; i += 8) {
        const auto v = r.chance(50) ? doubles[r.below(sizeof(doubles) / 8)] : r.next();
        std::memcpy(lane16 + i, &v, 8);
      }
      break;
    case 2:
      for (unsigned i = 0; i < 16; ++i) lane16[i] = std::uint8_t(r.chance(30) ? (r.chance(50) ? 0 : 0xff) : r.next());
      break;
    default:
      for (unsigned i = 0; i < 16; i += 8) { const auto v = r.next(); std::memcpy(lane16 + i, &v, 8); }
  }
}

void random_state(Rng& r, Case& c) {
  for (auto& v : c.in.gpr) v = interesting(r);
  c.in.rflags = 0x202ULL | (r.next() & kArith) | (r.chance(20) ? Cpu::DF : 0);
  std::uint32_t mxcsr = 0x1f80U | (std::uint32_t(r.below(4)) << 13) | (r.chance(25) ? 0x8000U : 0) |
                        (r.chance(25) ? 0x40U : 0) | std::uint32_t(r.next() & 0x3fU);
  if (r.chance(3)) mxcsr &= ~(0x80U << r.below(6));
  c.in.mxcsr = mxcsr;
  for (auto& reg : c.in.xmm) random_lane(r, reg);
  switch (r.below(4)) {
    case 0: for (auto& b : c.data) b = std::uint8_t(r.next() & 0x3); break;
    default:
      for (std::size_t i = 0; i < c.data.size(); i += 8) {
        const auto v = r.chance(20) ? interesting(r) : r.next();
        std::memcpy(c.data.data() + i, &v, 8);
      }
  }
}

struct Insn {
  std::vector<std::uint8_t> prefixes;
  bool w = false, rex_force = false;
  bool vex = false, vex_l = false;
  unsigned vex_map = 0, vex_pp = 0, vex_v = 0;
  std::vector<std::uint8_t> opcode;
  bool modrm = false;
  unsigned mod = 3, reg = 0, rm = 0;  // full register numbers
  bool sib = false;
  unsigned ss = 0, index = 4, base = 0;
  unsigned disp_bytes = 0;
  std::uint32_t disp = 0;
  bool rip_relative = false;
  std::uint64_t rip_target = 0;
  std::vector<std::uint8_t> imm;

  std::vector<std::uint8_t> encode() const {
    std::vector<std::uint8_t> out = prefixes;
    const unsigned r = (reg >> 3) & 1U;
    const unsigned x = sib ? (index >> 3) & 1U : 0U;
    const unsigned b = modrm ? ((sib ? base : rm) >> 3) & 1U : (rm >> 3) & 1U;
    if (vex) {
      out.push_back(0xc4);
      out.push_back(std::uint8_t((((~r) & 1U) << 7) | (((~x) & 1U) << 6) | (((~b) & 1U) << 5) | vex_map));
      out.push_back(std::uint8_t((w ? 0x80U : 0U) | (((~vex_v) & 15U) << 3) | (vex_l ? 4U : 0U) | vex_pp));
    } else {
      const unsigned rex = 0x40U | (w ? 8U : 0U) | (r << 2) | (x << 1) | b;
      if (rex != 0x40U || rex_force) out.push_back(std::uint8_t(rex));
    }
    out.insert(out.end(), opcode.begin(), opcode.end());
    if (modrm) {
      out.push_back(std::uint8_t((mod << 6) | ((reg & 7U) << 3) | ((sib ? 4U : rm) & 7U)));
      if (sib) out.push_back(std::uint8_t((ss << 6) | ((index & 7U) << 3) | (base & 7U)));
      auto value = disp;
      if (rip_relative) {
        const auto end = kCode + out.size() + 4 + imm.size();
        value = std::uint32_t(rip_target - end);
      }
      for (unsigned i = 0; i < disp_bytes; ++i) out.push_back(std::uint8_t(value >> (8 * i)));
    }
    out.insert(out.end(), imm.begin(), imm.end());
    return out;
  }
};

void push_imm(Insn& in, std::uint64_t value, unsigned bytes) {
  for (unsigned i = 0; i < bytes; ++i) in.imm.push_back(std::uint8_t(value >> (8 * i)));
}

// The register operand of a ModRM form.
void register_operand(Rng& r, Insn& in) {
  in.modrm = true;
  in.mod = 3;
  in.rm = r.below(16);
}

struct MemoryTarget { std::uint64_t address = 0; };

// With --split-pages, half of the addresses start just below the window's page
// boundary so the operand (span bytes) straddles the two physical frames.
bool g_straddle = false;
std::uint64_t window_address(Rng& r, unsigned span) {
  if (g_straddle && r.chance(50)) {
    const unsigned reach = std::max(2U, std::min(span, 64U));
    return kData + 0x1000 - 1 - r.below(reach - 1);
  }
  return kData + kMargin + r.below(unsigned(kDataBytes - 2 * kMargin - span));
}

// A memory operand that lands on a random address inside the data window.
// The values of its base and index registers are derived from that address.
MemoryTarget memory_operand(Rng& r, Case& c, Insn& in, unsigned span, std::uint16_t avoid,
                            unsigned alignment = 1, bool allow_addr32 = true) {
  MemoryTarget target;
  auto address = window_address(r, span);
  const bool straddles = (address & 0xfffU) + span > 0x1000U;
  if (alignment > 1) {
    if (r.chance(75)) address &= ~std::uint64_t(alignment - 1);
  } else if (!straddles && r.chance(30)) address &= ~std::uint64_t(7);
  in.modrm = true;
  const bool addr32 = allow_addr32 && r.chance(12);
  if (addr32) in.prefixes.insert(in.prefixes.begin(), 0x67);
  const auto pick = r.below(100);
  if (pick < 8) {
    in.mod = 0;
    in.rm = r.chance(50) ? 5 : 13;  // REX.B does not change RIP-relative addressing.
    in.rip_relative = true;
    in.rip_target = address;
    in.disp_bytes = 4;
    target.address = address;
    return target;
  }
  if (pick < 12) {
    in.mod = 0;
    in.sib = true;
    in.base = r.chance(50) ? 5 : 13;  // no base with mod 00
    in.index = 4;                     // no index
    in.ss = r.below(4);
    in.disp_bytes = 4;
    in.disp = std::uint32_t(address);
    target.address = address;
    return target;
  }
  unsigned base;
  do base = r.below(16); while (avoid & (1U << base));
  const bool use_index = r.chance(45);
  unsigned index = 4;
  if (use_index) do index = r.below(16); while (index == 4 || (avoid & (1U << index)));
  in.ss = r.below(4);
  in.mod = (base & 7U) == 5U ? 1U + r.below(2) : r.below(3);
  std::int64_t disp = 0;
  if (in.mod == 1) { disp = std::int8_t(r.next()); in.disp_bytes = 1; }
  if (in.mod == 2) {
    disp = r.chance(70) ? std::int64_t(std::int16_t(r.next())) : std::int64_t(std::int32_t(r.next()));
    in.disp_bytes = 4;
  }
  in.disp = std::uint32_t(disp);
  in.sib = (base & 7U) == 4U || use_index || r.chance(10);
  in.base = base;
  in.index = index;
  in.rm = base;
  const std::uint64_t scale = 1ULL << in.ss;
  if (use_index && index == base) {
    const auto factor = std::int64_t(scale + 1);
    const auto v = (std::int64_t(address) - disp) / factor;
    address = std::uint64_t(v * factor + disp);
    c.in.gpr[base] = std::uint64_t(v);
    if (addr32) c.in.gpr[base] = std::uint32_t(v) | (r.next() << 32);
  } else {
    std::uint64_t index_value = 0;
    if (use_index) {
      index_value = r.chance(50) ? std::uint64_t(std::int64_t(std::int16_t(r.next()))) : interesting(r);
      c.in.gpr[index] = index_value;
    }
    auto base_value = address - index_value * scale - std::uint64_t(disp);
    if (addr32) base_value = std::uint32_t(address - std::uint32_t(index_value) * scale - std::uint64_t(disp)) |
                             (r.next() << 32);
    c.in.gpr[base] = base_value;
  }
  c.fixed |= std::uint16_t(1U << base);
  if (use_index) c.fixed |= std::uint16_t(1U << index);
  target.address = address;
  return target;
}

std::uint64_t data_value(const Case& c, std::uint64_t address, unsigned bytes) {
  std::uint64_t value = 0;
  for (unsigned i = 0; i < bytes; ++i) value |= std::uint64_t(c.data[address - kData + i]) << (8 * i);
  return value;
}

unsigned pick_width(Rng& r, bool byte_form) {
  if (byte_form) return 1;
  const auto choice = r.below(10);
  return choice < 2 ? 2U : choice < 6 ? 4U : 8U;
}

void apply_width(Rng& r, Insn& in, unsigned width) {
  if (width == 2) in.prefixes.push_back(0x66);
  if (width == 8) {
    in.w = true;
    if (r.chance(5)) in.prefixes.push_back(0x66);  // REX.W wins over 66.
  }
  if (width == 1 && r.chance(40)) in.rex_force = true;
}

// Either a register or a memory r/m operand of `bytes` bytes.
MemoryTarget rm_operand(Rng& r, Case& c, Insn& in, unsigned bytes, unsigned memory_percent = 40,
                        std::uint16_t avoid = 0, unsigned alignment = 1) {
  if (r.chance(memory_percent)) return memory_operand(r, c, in, bytes, avoid, alignment);
  register_operand(r, in);
  return {};
}

std::uint64_t operand_mask(unsigned width) { return width == 8 ? ~0ULL : (1ULL << (8 * width)) - 1; }

// Value of a register operand as the instruction reads it (high-byte aware).
std::uint64_t register_value(const Case& c, const Insn& in, unsigned reg, unsigned width) {
  const bool rex = in.w || in.rex_force || reg >= 8 || in.reg >= 8 || in.rm >= 8 || (in.sib && in.index >= 8);
  if (width == 1 && !rex && reg >= 4 && reg < 8) return (c.in.gpr[reg - 4] >> 8) & 0xff;
  return c.in.gpr[reg] & operand_mask(width);
}

// ---------------------------------------------------------------- forms

using Form = std::function<void(Rng&, Case&)>;
struct FormEntry { const char* family; unsigned weight; Form make; };

std::string hex_byte(unsigned value) {
  std::ostringstream out;
  out << std::hex << std::setw(2) << std::setfill('0') << value;
  return out.str();
}

void finish(Case& c, const Insn& in, const std::string& name) {
  c.code = in.encode();
  c.name = name;
}

constexpr std::array<const char*, 8> kAluNames{"ADD", "OR", "ADC", "SBB", "AND", "SUB", "XOR", "CMP"};
bool logical(unsigned op) { return op == 1 || op == 4 || op == 6; }

std::vector<FormEntry> forms() {
  std::vector<FormEntry> list;

  // ALU r/m,reg and reg,r/m (00..3B) with optional LOCK on memory destinations.
  list.push_back({"alu", 12, [](Rng& r, Case& c) {
    Insn in;
    const unsigned op = r.below(8);
    const bool byte_form = r.chance(25), to_reg = r.chance(50);
    const unsigned width = pick_width(r, byte_form);
    apply_width(r, in, width);
    in.reg = r.below(16);
    const auto memory = rm_operand(r, c, in, width);
    if (memory.address && !to_reg && op != 7 && r.chance(20)) in.prefixes.insert(in.prefixes.begin(), 0xf0);
    in.opcode = {std::uint8_t(op * 8 + (to_reg ? 2 : 0) + (byte_form ? 0 : 1))};
    if (logical(op)) c.undefined_flags = Cpu::AF;
    finish(c, in, std::string(kAluNames[op]) + (to_reg ? " r,rm" : " rm,r") + std::to_string(width * 8));
  }});

  list.push_back({"alu", 3, [](Rng& r, Case& c) {  // AL/eAX, imm
    Insn in;
    const unsigned op = r.below(8);
    const bool byte_form = r.chance(30);
    const unsigned width = pick_width(r, byte_form);
    apply_width(r, in, width);
    in.opcode = {std::uint8_t(op * 8 + 4 + (byte_form ? 0 : 1))};
    push_imm(in, interesting(r), width == 8 ? 4 : width);
    if (logical(op)) c.undefined_flags = Cpu::AF;
    finish(c, in, std::string(kAluNames[op]) + " acc,imm" + std::to_string(width * 8));
  }});

  list.push_back({"alu", 10, [](Rng& r, Case& c) {  // 80/81/83 group 1
    Insn in;
    const unsigned op = r.below(8);
    const unsigned kind = r.below(3);  // 80, 81, 83
    const unsigned width = pick_width(r, kind == 0);
    apply_width(r, in, width);
    in.reg = op;
    const auto memory = rm_operand(r, c, in, width);
    if (memory.address && op != 7 && r.chance(20)) in.prefixes.insert(in.prefixes.begin(), 0xf0);
    in.opcode = {std::uint8_t(kind == 0 ? 0x80 : kind == 1 ? 0x81 : 0x83)};
    push_imm(in, interesting(r), kind == 1 ? (width == 2 ? 2 : 4) : 1);
    if (logical(op)) c.undefined_flags = Cpu::AF;
    finish(c, in, std::string(kAluNames[op]) + " rm,imm (" + hex_byte(in.opcode[0]) + ")" + std::to_string(width * 8));
  }});

  list.push_back({"test", 4, [](Rng& r, Case& c) {
    Insn in;
    const unsigned kind = r.below(3);
    const bool byte_form = r.chance(30);
    const unsigned width = pick_width(r, byte_form);
    apply_width(r, in, width);
    if (kind == 0) {  // 84/85
      in.reg = r.below(16);
      rm_operand(r, c, in, width);
      in.opcode = {std::uint8_t(byte_form ? 0x84 : 0x85)};
    } else if (kind == 1) {  // A8/A9
      in.opcode = {std::uint8_t(byte_form ? 0xa8 : 0xa9)};
      push_imm(in, interesting(r), width == 8 ? 4 : width);
    } else {  // F6/F7 /0
      in.reg = 0;
      rm_operand(r, c, in, width);
      in.opcode = {std::uint8_t(byte_form ? 0xf6 : 0xf7)};
      push_imm(in, interesting(r), width == 8 ? 4 : width);
    }
    c.undefined_flags = Cpu::AF;
    finish(c, in, "TEST form" + std::to_string(kind) + " " + std::to_string(width * 8));
  }});

  list.push_back({"group3", 6, [](Rng& r, Case& c) {  // NOT NEG MUL IMUL DIV IDIV
    Insn in;
    const unsigned op = 2 + r.below(6);
    const bool byte_form = r.chance(25);
    const unsigned width = pick_width(r, byte_form);
    apply_width(r, in, width);
    in.reg = op;
    const auto memory = rm_operand(r, c, in, width, 40, (1U << RAX) | (1U << RDX));
    if (memory.address && op <= 3 && r.chance(20)) in.prefixes.insert(in.prefixes.begin(), 0xf0);
    in.opcode = {std::uint8_t(byte_form ? 0xf6 : 0xf7)};
    if (op >= 6 && r.chance(75)) {
      // Keep most divisions representable so their results, not #DE, are compared.
      const auto mask = operand_mask(width);
      const std::uint64_t divisor = memory.address ? data_value(c, memory.address, width)
                                                   : register_value(c, in, in.rm, width);
      if (byte_form) {
        auto ax = c.in.gpr[RAX] & 0xffff;
        if (divisor & 0xff) ax %= ((divisor & 0xff) << 7) | 1;
        c.in.gpr[RAX] = (c.in.gpr[RAX] & ~0xffffULL) | ax;
      } else if (divisor & mask) {
        const auto high = (c.in.gpr[RDX] & mask) % ((divisor & mask) >> 1 | 1);
        if (!(c.fixed & (1U << RDX))) c.in.gpr[RDX] = (c.in.gpr[RDX] & ~mask) | high;
      }
    }
    if (op == 4 || op == 5) c.undefined_flags = Cpu::SF | Cpu::ZF | Cpu::AF | Cpu::PF;
    if (op >= 6) c.undefined_flags = kArith;
    static constexpr const char* names[]{"", "", "NOT", "NEG", "MUL", "IMUL1", "DIV", "IDIV"};
    finish(c, in, std::string(names[op]) + std::to_string(width * 8));
  }});

  list.push_back({"incdec", 3, [](Rng& r, Case& c) {
    Insn in;
    const bool byte_form = r.chance(25);
    const unsigned width = pick_width(r, byte_form);
    apply_width(r, in, width);
    in.reg = r.below(2);
    const auto memory = rm_operand(r, c, in, width);
    if (memory.address && r.chance(20)) in.prefixes.insert(in.prefixes.begin(), 0xf0);
    in.opcode = {std::uint8_t(byte_form ? 0xfe : 0xff)};
    finish(c, in, std::string(in.reg ? "DEC" : "INC") + std::to_string(width * 8));
  }});

  list.push_back({"imul", 4, [](Rng& r, Case& c) {
    Insn in;
    const unsigned kind = r.below(3);
    const unsigned width = pick_width(r, false);
    apply_width(r, in, width);
    in.reg = r.below(16);
    rm_operand(r, c, in, width);
    if (kind == 0) in.opcode = {0x0f, 0xaf};
    else if (kind == 1) { in.opcode = {0x69}; push_imm(in, interesting(r), width == 2 ? 2 : 4); }
    else { in.opcode = {0x6b}; push_imm(in, interesting(r), 1); }
    c.undefined_flags = Cpu::SF | Cpu::ZF | Cpu::AF | Cpu::PF;
    finish(c, in, "IMUL" + std::to_string(kind + 1) + "op " + std::to_string(width * 8));
  }});

  list.push_back({"shift", 12, [](Rng& r, Case& c) {
    Insn in;
    unsigned op;
    do op = r.below(8); while (op == 6);
    const bool byte_form = r.chance(25);
    const unsigned width = pick_width(r, byte_form);
    apply_width(r, in, width);
    in.reg = op;
    const unsigned kind = r.below(3);  // imm8, 1, CL
    rm_operand(r, c, in, width, 30, 1U << RCX);
    unsigned count = 1;
    if (kind == 0) {
      in.opcode = {std::uint8_t(byte_form ? 0xc0 : 0xc1)};
      count = r.chance(70) ? r.below(width * 8 + 2) : r.below(256);
      push_imm(in, count, 1);
    } else if (kind == 1) {
      in.opcode = {std::uint8_t(byte_form ? 0xd0 : 0xd1)};
    } else {
      in.opcode = {std::uint8_t(byte_form ? 0xd2 : 0xd3)};
      if (r.chance(70)) c.in.gpr[RCX] = (c.in.gpr[RCX] & ~0xffULL) | r.below(width * 8 + 2);
      count = unsigned(c.in.gpr[RCX] & 0xff);
    }
    const unsigned masked = count & (width == 8 ? 63U : 31U);
    if (masked) {
      if (op <= 3) c.undefined_flags = masked == 1 ? 0 : Cpu::OF;
      else {
        c.undefined_flags = Cpu::AF | (masked == 1 ? 0 : Cpu::OF);
        if ((op == 4 || op == 5) && masked >= width * 8) c.undefined_flags |= Cpu::CF;
      }
    }
    static constexpr const char* names[]{"ROL", "ROR", "RCL", "RCR", "SHL", "SHR", "SAL", "SAR"};
    static constexpr const char* kinds[]{"imm", "1", "CL"};
    finish(c, in, std::string(names[op]) + " " + kinds[kind] + " " + std::to_string(width * 8));
  }});

  list.push_back({"double_shift", 5, [](Rng& r, Case& c) {
    Insn in;
    const bool left = r.chance(50), immediate = r.chance(50);
    const unsigned width = pick_width(r, false);
    apply_width(r, in, width);
    in.reg = r.below(16);
    rm_operand(r, c, in, width, 30, 1U << RCX);
    unsigned count;
    if (immediate) {
      count = width == 2 ? r.below(17) : r.chance(80) ? r.below(width * 8) : r.below(256);
      if (width == 2 && r.chance(30)) count += 32 * r.below(8);  // masked to 5 bits
      push_imm(in, count, 1);
    } else {
      const auto low = width == 2 ? r.below(17) : r.below(256);
      if (in.reg != RCX && !(c.fixed & (1U << RCX))) c.in.gpr[RCX] = (c.in.gpr[RCX] & ~0xffULL) | low;
      count = unsigned(c.in.gpr[RCX] & 0xff);
    }
    const unsigned masked = count & (width == 8 ? 63U : 31U);
    if (width == 2 && masked > 16) { c.undefined_flags = kArith; c.ignore_gpr = 0xffff; }  // result undefined
    else if (masked) c.undefined_flags = Cpu::AF | (masked == 1 ? 0 : Cpu::OF);
    in.opcode = {0x0f, std::uint8_t((left ? 0xa4 : 0xac) + (immediate ? 0 : 1))};
    finish(c, in, std::string(left ? "SHLD" : "SHRD") + (immediate ? " imm " : " CL ") + std::to_string(width * 8));
    if (width == 2 && masked > 16) c.name += " (undefined)";
  }});

  list.push_back({"bit_test", 7, [](Rng& r, Case& c) {
    Insn in;
    const unsigned op = r.below(4);  // BT BTS BTR BTC
    const bool immediate = r.chance(40);
    const unsigned width = pick_width(r, false);
    apply_width(r, in, width);
    if (immediate) {
      in.reg = 4 + op;
      const auto memory = rm_operand(r, c, in, width);
      if (memory.address && op && r.chance(20)) in.prefixes.insert(in.prefixes.begin(), 0xf0);
      in.opcode = {0x0f, 0xba};
      push_imm(in, r.below(256), 1);
    } else {
      in.reg = r.below(16);
      if (r.chance(45)) {
        // A register bit offset addresses memory beyond the operand: keep it small.
        const auto memory = memory_operand(r, c, in, width, std::uint16_t(1U << in.reg));
        (void)memory;
        const auto offset = std::int64_t(r.below(2400)) - 1200;
        c.in.gpr[in.reg] = std::uint64_t(offset) | (width == 8 ? 0 : (r.next() << 32 & ~operand_mask(width)));
        if (width == 2) c.in.gpr[in.reg] = (c.in.gpr[in.reg] & ~0xffffULL) | (std::uint64_t(offset) & 0xffff);
        if (width == 4) c.in.gpr[in.reg] = (c.in.gpr[in.reg] & ~0xffffffffULL) | (std::uint64_t(offset) & 0xffffffff);
        c.fixed |= std::uint16_t(1U << in.reg);
        if (op && r.chance(20)) in.prefixes.insert(in.prefixes.begin(), 0xf0);
      } else {
        register_operand(r, in);
      }
      in.opcode = {0x0f, std::uint8_t(0xa3 + 8 * op)};
    }
    c.undefined_flags = Cpu::OF | Cpu::SF | Cpu::AF | Cpu::PF;
    static constexpr const char* names[]{"BT", "BTS", "BTR", "BTC"};
    finish(c, in, std::string(names[op]) + (immediate ? " imm " : " reg ") + std::to_string(width * 8));
  }});

  list.push_back({"bit_scan", 6, [](Rng& r, Case& c) {
    Insn in;
    const bool reverse = r.chance(50);
    const unsigned encoding = r.below(3);  // BSF/BSR, F3 (TZCNT/LZCNT bytes), POPCNT
    const unsigned width = pick_width(r, false);
    apply_width(r, in, width);
    in.reg = r.below(16);
    if (r.chance(25)) {  // a zero source is the interesting edge
      if (r.chance(50)) c.in.gpr[r.below(16)] &= ~operand_mask(width);
    }
    const auto memory = rm_operand(r, c, in, width, 35);
    if (encoding == 1) in.prefixes.insert(in.prefixes.begin(), 0xf3);
    if (encoding == 2) {
      in.prefixes.insert(in.prefixes.begin(), 0xf3);
      in.opcode = {0x0f, 0xb8};
      c.requires = kPopcnt;
      finish(c, in, "POPCNT" + std::to_string(width * 8));
      return;
    }
    in.opcode = {0x0f, std::uint8_t(reverse ? 0xbd : 0xbc)};
    const auto source = memory.address ? data_value(c, memory.address, width) : register_value(c, in, in.rm, width);
    c.undefined_flags = Cpu::CF | Cpu::OF | Cpu::SF | Cpu::AF | Cpu::PF;
    if (!source) c.ignore_gpr = std::uint16_t(1U << in.reg);
    finish(c, in, std::string(encoding ? (reverse ? "REP BSR (LZCNT bytes)" : "REP BSF (TZCNT bytes)")
                                       : (reverse ? "BSR" : "BSF")) + std::to_string(width * 8));
    if (encoding == 1) {
      // The guest has neither BMI1 nor LZCNT: these bytes must act as BSF/BSR,
      // which is what a processor without those features does.
      Insn plain = in;
      plain.prefixes.erase(std::find(plain.prefixes.begin(), plain.prefixes.end(), std::uint8_t(0xf3)));
      c.native_code = plain.encode();
    }
  }});

  list.push_back({"move", 10, [](Rng& r, Case& c) {
    Insn in;
    const unsigned kind = r.below(6);
    if (kind <= 1) {  // 88/89/8A/8B
      const bool byte_form = r.chance(25), to_reg = kind == 1;
      const unsigned width = pick_width(r, byte_form);
      apply_width(r, in, width);
      in.reg = r.below(16);
      rm_operand(r, c, in, width, 50);
      in.opcode = {std::uint8_t(0x88 + (to_reg ? 2 : 0) + (byte_form ? 0 : 1))};
      finish(c, in, std::string("MOV ") + (to_reg ? "r,rm" : "rm,r") + std::to_string(width * 8));
    } else if (kind == 2) {  // C6/C7 /0
      const bool byte_form = r.chance(25);
      const unsigned width = pick_width(r, byte_form);
      apply_width(r, in, width);
      in.reg = 0;
      rm_operand(r, c, in, width, 50);
      in.opcode = {std::uint8_t(byte_form ? 0xc6 : 0xc7)};
      push_imm(in, interesting(r), width == 8 ? 4 : width);
      finish(c, in, "MOV rm,imm" + std::to_string(width * 8));
    } else if (kind == 3) {  // B0+r / B8+r
      const bool byte_form = r.chance(30);
      const unsigned width = pick_width(r, byte_form);
      apply_width(r, in, width);
      in.rm = r.below(16);
      in.opcode = {std::uint8_t((byte_form ? 0xb0 : 0xb8) + (in.rm & 7))};
      push_imm(in, interesting(r), width);
      finish(c, in, "MOV r,imm" + std::to_string(width * 8));
    } else if (kind == 4) {  // MOVZX/MOVSX
      const unsigned op = r.below(4);
      const unsigned width = pick_width(r, false);
      apply_width(r, in, width);
      in.reg = r.below(16);
      rm_operand(r, c, in, (op & 1) ? 2 : 1, 40);
      if (!(op & 1) && r.chance(40)) in.rex_force = true;
      in.opcode = {0x0f, std::uint8_t((op & 2 ? 0xbe : 0xb6) + (op & 1))};
      static constexpr const char* names[]{"MOVZX8", "MOVZX16", "MOVSX8", "MOVSX16"};
      finish(c, in, std::string(names[op]) + " -> " + std::to_string(width * 8));
    } else {  // MOVSXD with and without REX.W
      const bool wide = r.chance(70);
      in.w = wide;
      if (!wide && r.chance(30)) in.prefixes.push_back(0x66);
      in.reg = r.below(16);
      rm_operand(r, c, in, 4, 40);
      in.opcode = {0x63};
      finish(c, in, std::string("MOVSXD") + (wide ? " W" : " noW") + (in.prefixes.size() && in.prefixes.back() == 0x66 ? "16" : ""));
    }
  }});

  list.push_back({"lea", 5, [](Rng& r, Case& c) {
    Insn in;
    const unsigned width = pick_width(r, false);
    apply_width(r, in, width);
    in.reg = r.below(16);
    // LEA never touches memory: use arbitrary register values.
    const auto saved = c.in.gpr;
    memory_operand(r, c, in, 1, 0);
    if (r.chance(50)) {
      for (unsigned i = 0; i < 16; ++i) if (i != in.reg) c.in.gpr[i] = saved[i];
    }
    in.opcode = {0x8d};
    finish(c, in, std::string("LEA") + std::to_string(width * 8) +
                      (!in.prefixes.empty() && in.prefixes.front() == 0x67 ? " addr32" : ""));
  }});

  list.push_back({"exchange", 5, [](Rng& r, Case& c) {
    Insn in;
    const unsigned kind = r.below(4);
    if (kind <= 1) {  // 86/87 r/m,reg
      const bool byte_form = r.chance(25);
      const unsigned width = pick_width(r, byte_form);
      apply_width(r, in, width);
      in.reg = r.below(16);
      const auto memory = rm_operand(r, c, in, width, 40);
      if (memory.address && r.chance(20)) in.prefixes.insert(in.prefixes.begin(), 0xf0);
      in.opcode = {std::uint8_t(byte_form ? 0x86 : 0x87)};
      finish(c, in, "XCHG rm,r" + std::to_string(width * 8));
    } else if (kind == 2) {  // 90+r
      const unsigned width = pick_width(r, false);
      apply_width(r, in, width);
      in.rm = r.below(16);
      if (in.rm == 0 && width != 2 && !in.w) in.rm = 8;  // plain 90 is NOP
      in.opcode = {std::uint8_t(0x90 + (in.rm & 7))};
      finish(c, in, "XCHG rAX,r" + std::to_string(width * 8));
    } else {  // XADD / CMPXCHG
      const bool exchange_add = r.chance(50), byte_form = r.chance(25);
      const unsigned width = pick_width(r, byte_form);
      apply_width(r, in, width);
      in.reg = r.below(16);
      const auto memory = rm_operand(r, c, in, width, 50);
      if (memory.address && r.chance(50)) in.prefixes.insert(in.prefixes.begin(), 0xf0);
      if (!exchange_add && r.chance(40)) {  // make the comparison succeed sometimes
        const auto current = memory.address ? data_value(c, memory.address, width)
                                            : register_value(c, in, in.rm, width);
        if (!(c.fixed & 1U)) c.in.gpr[RAX] = (c.in.gpr[RAX] & ~operand_mask(width)) | current;
      }
      in.opcode = {0x0f, std::uint8_t((exchange_add ? 0xc0 : 0xb0) + (byte_form ? 0 : 1))};
      finish(c, in, std::string(exchange_add ? "XADD" : "CMPXCHG") + std::to_string(width * 8));
    }
  }});

  list.push_back({"cmpxchg_wide", 2, [](Rng& r, Case& c) {
    Insn in;
    const bool wide = r.chance(50);
    in.w = wide;
    in.reg = 1;
    const auto memory = memory_operand(r, c, in, 16, (1U << RAX) | (1U << RDX) | (1U << RBX) | (1U << RCX),
                                       wide ? 16 : 8);
    if (r.chance(40)) in.prefixes.insert(in.prefixes.begin(), 0xf0);
    if (r.chance(50)) {
      c.in.gpr[RAX] = data_value(c, memory.address, wide ? 8 : 4) | (wide ? 0 : c.in.gpr[RAX] & ~0xffffffffULL);
      c.in.gpr[RDX] = data_value(c, memory.address + (wide ? 8 : 4), wide ? 8 : 4) |
                      (wide ? 0 : c.in.gpr[RDX] & ~0xffffffffULL);
    }
    in.opcode = {0x0f, 0xc7};
    finish(c, in, wide ? "CMPXCHG16B" : "CMPXCHG8B");
  }});

  list.push_back({"cmov_setcc", 7, [](Rng& r, Case& c) {
    Insn in;
    const unsigned cc = r.below(16);
    if (r.chance(55)) {
      const unsigned width = pick_width(r, false);
      apply_width(r, in, width);
      in.reg = r.below(16);
      rm_operand(r, c, in, width, 35);
      in.opcode = {0x0f, std::uint8_t(0x40 + cc)};
      finish(c, in, "CMOV" + std::to_string(cc) + " " + std::to_string(width * 8));
    } else {
      in.reg = r.below(8);  // ignored
      if (r.chance(40)) in.rex_force = true;
      rm_operand(r, c, in, 1, 35);
      in.opcode = {0x0f, std::uint8_t(0x90 + cc)};
      finish(c, in, "SETcc" + std::to_string(cc));
    }
  }});

  list.push_back({"bswap_movbe_crc", 5, [](Rng& r, Case& c) {
    Insn in;
    const unsigned kind = r.below(3);
    if (kind == 0) {
      const bool wide = r.chance(50);
      in.w = wide;
      in.rm = r.below(16);
      in.opcode = {0x0f, std::uint8_t(0xc8 + (in.rm & 7))};
      finish(c, in, std::string("BSWAP") + (wide ? "64" : "32"));
    } else if (kind == 1) {
      const unsigned width = pick_width(r, false);
      apply_width(r, in, width);
      in.reg = r.below(16);
      const bool load = r.chance(50);
      memory_operand(r, c, in, width, 0);
      in.opcode = {0x0f, 0x38, std::uint8_t(load ? 0xf0 : 0xf1)};
      c.requires = kMovbe;
      finish(c, in, std::string("MOVBE ") + (load ? "load" : "store") + std::to_string(width * 8));
    } else {
      const bool byte_source = r.chance(35);
      unsigned width = byte_source ? 1 : pick_width(r, false);
      in.prefixes.push_back(0xf2);
      if (width == 2) in.prefixes.insert(in.prefixes.begin(), 0x66);
      if (width == 8 || (byte_source && r.chance(40))) in.w = true;
      in.reg = r.below(16);
      rm_operand(r, c, in, width, 40);
      in.opcode = {0x0f, 0x38, std::uint8_t(byte_source ? 0xf0 : 0xf1)};
      c.requires = kSse42;
      finish(c, in, "CRC32 " + std::to_string(width * 8) + (in.w ? " W" : ""));
    }
  }});

  list.push_back({"adx", 3, [](Rng& r, Case& c) {
    Insn in;
    const bool overflow = r.chance(50);
    in.prefixes.push_back(overflow ? 0xf3 : 0x66);
    in.w = r.chance(60);
    in.reg = r.below(16);
    rm_operand(r, c, in, in.w ? 8 : 4, 35);
    in.opcode = {0x0f, 0x38, 0xf6};
    c.requires = kAdx;
    finish(c, in, std::string(overflow ? "ADOX" : "ADCX") + (in.w ? "64" : "32"));
  }});

  list.push_back({"bmi2", 6, [](Rng& r, Case& c) {
    Insn in;
    in.vex = true;
    in.w = r.chance(55);
    in.vex_l = r.chance(3);
    in.reg = r.below(16);
    in.vex_v = r.below(16);
    const unsigned width = in.w ? 8 : 4;
    const unsigned kind = r.below(8);
    rm_operand(r, c, in, width, 35);
    c.requires = kBmi2;
    static constexpr const char* names[]{"SHLX", "SARX", "SHRX", "BZHI", "PDEP", "PEXT", "MULX", "RORX"};
    in.vex_map = kind == 7 ? 3 : 2;
    switch (kind) {
      case 0: in.vex_pp = 1; in.opcode = {0xf7}; break;
      case 1: in.vex_pp = 2; in.opcode = {0xf7}; break;
      case 2: in.vex_pp = 3; in.opcode = {0xf7}; break;
      case 3: in.vex_pp = 0; in.opcode = {0xf5}; c.undefined_flags = Cpu::AF | Cpu::PF; break;
      case 4: in.vex_pp = 3; in.opcode = {0xf5}; break;
      case 5: in.vex_pp = 2; in.opcode = {0xf5}; break;
      case 6: in.vex_pp = 3; in.opcode = {0xf6}; break;
      default: in.vex_pp = 3; in.opcode = {0xf0}; in.vex_v = 0; push_imm(in, r.below(256), 1); break;
    }
    if (kind == 3 && !(c.fixed & (1U << in.vex_v)) && r.chance(60))
      c.in.gpr[in.vex_v] = (c.in.gpr[in.vex_v] & ~0xffULL) | r.below(width * 8 + 8);
    finish(c, in, std::string(names[kind]) + std::to_string(width * 8) + (in.vex_l ? " L1" : ""));
  }});

  list.push_back({"bmi1", 2, [](Rng& r, Case& c) {  // not advertised: #UD expected
    Insn in;
    in.vex = true;
    in.w = r.chance(50);
    in.reg = r.below(16);
    in.vex_v = r.below(16);
    in.vex_map = 2;
    const unsigned kind = r.below(5);
    rm_operand(r, c, in, in.w ? 8 : 4, 35);
    static constexpr const char* names[]{"ANDN", "BEXTR", "BLSR", "BLSMSK", "BLSI"};
    if (kind == 0) { in.vex_pp = 0; in.opcode = {0xf2}; }
    else if (kind == 1) { in.vex_pp = 0; in.opcode = {0xf7}; }
    else { in.vex_pp = 0; in.opcode = {0xf3}; in.reg = kind - 1; }
    c.advertised = false;
    c.undefined_flags = Cpu::AF | Cpu::PF;
    finish(c, in, names[kind]);
  }});

  list.push_back({"misc", 5, [](Rng& r, Case& c) {
    Insn in;
    const unsigned kind = r.below(7);
    switch (kind) {
      case 0: { const unsigned width = pick_width(r, false); apply_width(r, in, width); in.opcode = {0x98};
                finish(c, in, "CBW/CWDE/CDQE " + std::to_string(width * 8)); break; }
      case 1: { const unsigned width = pick_width(r, false); apply_width(r, in, width); in.opcode = {0x99};
                finish(c, in, "CWD/CDQ/CQO " + std::to_string(width * 8)); break; }
      case 2: in.opcode = {0x9e}; finish(c, in, "SAHF"); break;
      case 3: in.opcode = {0x9f}; finish(c, in, "LAHF"); break;
      case 4: { static constexpr std::uint8_t ops[]{0xf5, 0xf8, 0xf9, 0xfc, 0xfd};
                in.opcode = {ops[r.below(5)]}; finish(c, in, "flag op " + hex_byte(in.opcode[0])); break; }
      case 5: {  // XLAT
                in.w = r.chance(70);
                const auto address = kData + kMargin + r.below(unsigned(kDataBytes - 2 * kMargin));
                c.in.gpr[RBX] = address - (c.in.gpr[RAX] & 0xff);
                in.opcode = {0xd7}; finish(c, in, "XLAT"); break; }
      default: {  // LEAVE
                const auto address = window_address(r, 16);
                c.in.gpr[RBP] = address & ~7ULL;
                if (r.chance(20)) in.prefixes.push_back(0x66);
                in.opcode = {0xc9}; finish(c, in, "LEAVE"); break; }
    }
  }});

  list.push_back({"stack", 6, [](Rng& r, Case& c) {
    Insn in;
    const unsigned kind = r.below(7);
    const bool word = r.chance(15);
    if (word) in.prefixes.push_back(0x66);
    const auto stack = window_address(r, 16) & ~(r.chance(80) ? 7ULL : 0ULL);
    c.in.gpr[RSP] = stack;
    c.fixed |= 1U << RSP;
    switch (kind) {
      case 0: in.rm = r.below(16); in.opcode = {std::uint8_t(0x50 + (in.rm & 7))}; finish(c, in, "PUSH r"); break;
      case 1: in.rm = r.below(16); in.opcode = {std::uint8_t(0x58 + (in.rm & 7))}; finish(c, in, "POP r"); break;
      case 2: in.opcode = {0x6a}; push_imm(in, r.below(256), 1); finish(c, in, "PUSH imm8"); break;
      case 3: in.opcode = {0x68}; push_imm(in, interesting(r), word ? 2 : 4); finish(c, in, "PUSH imm"); break;
      case 4: in.reg = 6; memory_operand(r, c, in, 8, 1U << RSP); in.opcode = {0xff}; finish(c, in, "PUSH rm"); break;
      case 5: in.reg = 0; memory_operand(r, c, in, 8, 1U << RSP); in.opcode = {0x8f}; finish(c, in, "POP rm"); break;
      default: {  // POP/PUSH [RSP+disp8]: POP addresses with the incremented RSP.
        const bool pop = r.chance(50);
        in.modrm = true; in.mod = 1; in.rm = RSP; in.sib = true; in.base = RSP; in.index = 4;
        in.disp_bytes = 1; in.disp = std::uint32_t(std::int8_t(int(r.below(64)) - 32));
        in.reg = pop ? 0 : 6;
        in.opcode = {std::uint8_t(pop ? 0x8f : 0xff)};
        finish(c, in, pop ? "POP [rsp+d8]" : "PUSH [rsp+d8]");
      }
    }
    if (word) c.name += " 16";
  }});

  list.push_back({"string", 8, [](Rng& r, Case& c) {
    Insn in;
    static constexpr std::uint8_t ops[]{0xa4, 0xaa, 0xac, 0xae, 0xa6};
    static constexpr const char* names[]{"MOVS", "STOS", "LODS", "SCAS", "CMPS"};
    const unsigned kind = r.below(5);
    const bool byte_form = r.chance(40);
    const unsigned width = pick_width(r, byte_form);
    apply_width(r, in, width);
    const unsigned rep = r.below(4);  // none, F3, F2
    if (rep == 1 || rep == 3) in.prefixes.insert(in.prefixes.begin(), 0xf3);
    if (rep == 2) in.prefixes.insert(in.prefixes.begin(), 0xf2);
    const bool addr32 = r.chance(15);
    if (addr32) in.prefixes.insert(in.prefixes.begin(), 0x67);
    // With 32-bit addressing and ECX = 0, whether a processor still clears the
    // upper halves of RCX/RSI/RDI is model-specific (Intel does for MOVS/STOS).
    const auto count = rep ? std::uint64_t(r.below(24) + (addr32 ? 1 : 0)) : 0;
    const auto span = std::uint64_t(24 * 8 + 16);
    const auto place = [&](unsigned reg) {
      auto address = g_straddle && r.chance(50) ? kData + 0x1000 - r.below(64)
                                                : kData + kMargin + r.below(unsigned(kDataBytes - 2 * kMargin));
      if (address < kData + span) address += span;
      if (r.chance(50)) address &= ~std::uint64_t(width - 1);
      c.in.gpr[reg] = addr32 ? (address | (r.next() << 32)) : address;
    };
    place(RSI);
    place(RDI);
    if (kind == 4 && r.chance(40)) {  // compare equal prefixes so REPE runs longer
      const auto src = c.in.gpr[RSI] & 0xffffffffULL, dst = c.in.gpr[RDI] & 0xffffffffULL;
      std::memcpy(c.data.data() + (dst - kData), c.data.data() + (src - kData), std::size_t(r.below(64)));
    }
    if (rep) c.in.gpr[RCX] = addr32 ? (count | (r.next() << 32)) : count;
    c.fixed |= (1U << RSI) | (1U << RDI) | (1U << RCX);
    c.repeat = rep != 0;
    in.opcode = {std::uint8_t(ops[kind] + (byte_form ? 0 : 1))};
    if (kind >= 3) c.undefined_flags = 0;
    static constexpr const char* reps[]{"", "REP ", "REPNE ", "REP "};
    finish(c, in, std::string(reps[rep]) + names[kind] + std::to_string(width * 8) + (addr32 ? " addr32" : ""));
  }});

  return list;
}

// ---------------------------------------------------------------- SSE forms

struct SseOp {
  const char* name;
  std::uint8_t prefix;  // 0, 0x66, 0xf2, 0xf3
  std::uint8_t map;     // 1: 0F, 2: 0F38, 3: 0F3A
  std::uint8_t opcode;
  std::uint8_t memory;  // memory operand bytes (0: register only)
  bool aligned;
  bool imm;
  std::uint8_t kind;    // 0 xmm<-xmm/m, 1 xmm<-gpr/m, 2 gpr<-xmm(reg), 3 xmm/m<-xmm (store), 4 gpr/m<-xmm, 5 shift group
  std::uint8_t group;
  bool advertised;
  std::uint32_t defined_flags;  // arithmetic flags the instruction writes
};

std::vector<SseOp> sse_ops() {
  std::vector<SseOp> ops;
  const auto add = [&](const char* name, std::uint8_t prefix, std::uint8_t map, std::uint8_t opcode,
                       std::uint8_t memory, bool aligned, bool imm = false, std::uint8_t kind = 0,
                       std::uint8_t group = 0, bool advertised = true, std::uint32_t flags = 0) {
    ops.push_back({name, prefix, map, opcode, memory, aligned, imm, kind, group, advertised, flags});
  };
  // Moves.
  add("MOVUPS", 0, 1, 0x10, 16, false); add("MOVUPS st", 0, 1, 0x11, 16, false, false, 3);
  add("MOVUPD", 0x66, 1, 0x10, 16, false); add("MOVUPD st", 0x66, 1, 0x11, 16, false, false, 3);
  add("MOVSS", 0xf3, 1, 0x10, 4, false); add("MOVSS st", 0xf3, 1, 0x11, 4, false, false, 3);
  add("MOVSD", 0xf2, 1, 0x10, 8, false); add("MOVSD st", 0xf2, 1, 0x11, 8, false, false, 3);
  add("MOVLPS/MOVHLPS", 0, 1, 0x12, 8, false); add("MOVLPS st", 0, 1, 0x13, 8, false, false, 3);
  add("MOVLPD", 0x66, 1, 0x12, 8, false); add("MOVLPD st", 0x66, 1, 0x13, 8, false, false, 3);
  add("MOVDDUP", 0xf2, 1, 0x12, 8, false); add("MOVSLDUP", 0xf3, 1, 0x12, 16, true);
  add("UNPCKLPS", 0, 1, 0x14, 16, true); add("UNPCKHPS", 0, 1, 0x15, 16, true);
  add("UNPCKLPD", 0x66, 1, 0x14, 16, true); add("UNPCKHPD", 0x66, 1, 0x15, 16, true);
  add("MOVHPS/MOVLHPS", 0, 1, 0x16, 8, false); add("MOVHPS st", 0, 1, 0x17, 8, false, false, 3);
  add("MOVHPD", 0x66, 1, 0x16, 8, false); add("MOVHPD st", 0x66, 1, 0x17, 8, false, false, 3);
  add("MOVSHDUP", 0xf3, 1, 0x16, 16, true);
  add("MOVAPS", 0, 1, 0x28, 16, true); add("MOVAPS st", 0, 1, 0x29, 16, true, false, 3);
  add("MOVAPD", 0x66, 1, 0x28, 16, true); add("MOVAPD st", 0x66, 1, 0x29, 16, true, false, 3);
  add("MOVNTPS", 0, 1, 0x2b, 16, true, false, 3);
  add("MOVD/Q xmm,r/m", 0x66, 1, 0x6e, 4, false, false, 1);
  add("MOVD/Q r/m,xmm", 0x66, 1, 0x7e, 4, false, false, 4);
  add("MOVQ xmm,xmm/m64", 0xf3, 1, 0x7e, 8, false);
  add("MOVQ xmm/m64,xmm", 0x66, 1, 0xd6, 8, false, false, 3);
  add("MOVDQA", 0x66, 1, 0x6f, 16, true); add("MOVDQA st", 0x66, 1, 0x7f, 16, true, false, 3);
  add("MOVDQU", 0xf3, 1, 0x6f, 16, false); add("MOVDQU st", 0xf3, 1, 0x7f, 16, false, false, 3);
  add("MOVNTDQ", 0x66, 1, 0xe7, 16, true, false, 3);
  add("LDDQU", 0xf2, 1, 0xf0, 16, false);
  add("MOVMSKPS", 0, 1, 0x50, 0, false, false, 2); add("MOVMSKPD", 0x66, 1, 0x50, 0, false, false, 2);
  add("PMOVMSKB", 0x66, 1, 0xd7, 0, false, false, 2);
  add("PEXTRW", 0x66, 1, 0xc5, 0, false, true, 2);
  add("PINSRW", 0x66, 1, 0xc4, 2, false, true, 1);
  // Scalar/packed floating point.
  static constexpr std::uint8_t arith[]{0x51, 0x58, 0x59, 0x5c, 0x5d, 0x5e, 0x5f};
  static constexpr const char* arith_names[]{"SQRT", "ADD", "MUL", "SUB", "MIN", "DIV", "MAX"};
  for (unsigned i = 0; i < 7; ++i) {
    add(arith_names[i], 0, 1, arith[i], 16, true);
    add(arith_names[i], 0x66, 1, arith[i], 16, true);
    add(arith_names[i], 0xf3, 1, arith[i], 4, false);
    add(arith_names[i], 0xf2, 1, arith[i], 8, false);
  }
  add("ANDPS", 0, 1, 0x54, 16, true); add("ANDNPS", 0, 1, 0x55, 16, true);
  add("ORPS", 0, 1, 0x56, 16, true); add("XORPS", 0, 1, 0x57, 16, true);
  add("ANDPD", 0x66, 1, 0x54, 16, true); add("XORPD", 0x66, 1, 0x57, 16, true);
  add("CMPPS", 0, 1, 0xc2, 16, true, true); add("CMPPD", 0x66, 1, 0xc2, 16, true, true);
  add("CMPSS", 0xf3, 1, 0xc2, 4, false, true); add("CMPSD", 0xf2, 1, 0xc2, 8, false, true);
  add("SHUFPS", 0, 1, 0xc6, 16, true, true); add("SHUFPD", 0x66, 1, 0xc6, 16, true, true);
  add("UCOMISS", 0, 1, 0x2e, 4, false, false, 0, 0, true, kArith);
  add("COMISS", 0, 1, 0x2f, 4, false, false, 0, 0, true, kArith);
  add("UCOMISD", 0x66, 1, 0x2e, 8, false, false, 0, 0, true, kArith);
  add("COMISD", 0x66, 1, 0x2f, 8, false, false, 0, 0, true, kArith);
  add("CVTSI2SS", 0xf3, 1, 0x2a, 4, false, false, 1); add("CVTSI2SD", 0xf2, 1, 0x2a, 4, false, false, 1);
  add("CVTTSS2SI", 0xf3, 1, 0x2c, 4, false, false, 2); add("CVTSS2SI", 0xf3, 1, 0x2d, 4, false, false, 2);
  add("CVTTSD2SI", 0xf2, 1, 0x2c, 8, false, false, 2); add("CVTSD2SI", 0xf2, 1, 0x2d, 8, false, false, 2);
  add("CVTPS2PD", 0, 1, 0x5a, 8, false); add("CVTPD2PS", 0x66, 1, 0x5a, 16, true);
  add("CVTSS2SD", 0xf3, 1, 0x5a, 4, false); add("CVTSD2SS", 0xf2, 1, 0x5a, 8, false);
  add("CVTDQ2PS", 0, 1, 0x5b, 16, true); add("CVTPS2DQ", 0x66, 1, 0x5b, 16, true);
  add("CVTTPS2DQ", 0xf3, 1, 0x5b, 16, true);
  add("CVTTPD2DQ", 0x66, 1, 0xe6, 16, true); add("CVTPD2DQ", 0xf2, 1, 0xe6, 16, true);
  add("CVTDQ2PD", 0xf3, 1, 0xe6, 8, false);
  add("ADDSUBPD", 0x66, 1, 0xd0, 16, true); add("ADDSUBPS", 0xf2, 1, 0xd0, 16, true);
  add("HADDPD", 0x66, 1, 0x7c, 16, true); add("HADDPS", 0xf2, 1, 0x7c, 16, true);
  add("HSUBPD", 0x66, 1, 0x7d, 16, true); add("HSUBPS", 0xf2, 1, 0x7d, 16, true);
  // Packed integer.
  for (unsigned opcode = 0x60; opcode <= 0x6d; ++opcode) add("PUNPCK/PACK/PCMPGT", 0x66, 1, std::uint8_t(opcode), 16, true);
  add("PSHUFD", 0x66, 1, 0x70, 16, true, true); add("PSHUFHW", 0xf3, 1, 0x70, 16, true, true);
  add("PSHUFLW", 0xf2, 1, 0x70, 16, true, true);
  for (unsigned group : {2U, 4U, 6U}) add("PSxW imm", 0x66, 1, 0x71, 0, false, true, 5, std::uint8_t(group));
  for (unsigned group : {2U, 4U, 6U}) add("PSxD imm", 0x66, 1, 0x72, 0, false, true, 5, std::uint8_t(group));
  for (unsigned group : {2U, 3U, 6U, 7U}) add("PSxQ/DQ imm", 0x66, 1, 0x73, 0, false, true, 5, std::uint8_t(group));
  add("PCMPEQB", 0x66, 1, 0x74, 16, true); add("PCMPEQW", 0x66, 1, 0x75, 16, true);
  add("PCMPEQD", 0x66, 1, 0x76, 16, true);
  for (unsigned opcode = 0xd1; opcode <= 0xfe; ++opcode) {
    if (opcode == 0xd6 || opcode == 0xd7 || opcode == 0xe6 || opcode == 0xe7 || opcode == 0xf0 || opcode == 0xf7)
      continue;
    add("packed integer", 0x66, 1, std::uint8_t(opcode), 16, true);
  }
  // SSSE3.
  for (unsigned opcode = 0x00; opcode <= 0x0b; ++opcode) add("SSSE3", 0x66, 2, std::uint8_t(opcode), 16, true);
  for (unsigned opcode = 0x1c; opcode <= 0x1e; ++opcode) add("PABS", 0x66, 2, std::uint8_t(opcode), 16, true);
  add("PALIGNR", 0x66, 3, 0x0f, 16, true, true);
  // SSE4.2, AES, PCLMUL, SHA.
  add("PCMPGTQ", 0x66, 2, 0x37, 16, true);
  for (unsigned opcode = 0x60; opcode <= 0x63; ++opcode)
    add("PCMPxSTRx", 0x66, 3, std::uint8_t(opcode), 16, false, true, 0, 0, true, kArith);
  for (unsigned opcode = 0xdb; opcode <= 0xdf; ++opcode) add("AES", 0x66, 2, std::uint8_t(opcode), 16, true);
  add("AESKEYGENASSIST", 0x66, 3, 0xdf, 16, true, true);
  add("PCLMULQDQ", 0x66, 3, 0x44, 16, true, true);
  for (unsigned opcode = 0xc8; opcode <= 0xcd; ++opcode) add("SHA", 0, 2, std::uint8_t(opcode), 16, true);
  add("SHA1RNDS4", 0, 3, 0xcc, 16, true, true);
  // SSE4.1 is not advertised by the guest CPUID.
  for (unsigned opcode : {0x10U, 0x14U, 0x15U, 0x17U, 0x20U, 0x21U, 0x23U, 0x25U, 0x28U, 0x29U, 0x2bU,
                          0x30U, 0x31U, 0x33U, 0x35U, 0x38U, 0x39U, 0x3aU, 0x3bU, 0x3cU, 0x3dU, 0x3eU,
                          0x3fU, 0x40U, 0x41U})
    add("SSE4.1", 0x66, 2, std::uint8_t(opcode), 16, true, false, 0, 0, false);
  for (unsigned opcode : {0x08U, 0x09U, 0x0aU, 0x0bU, 0x0cU, 0x0dU, 0x0eU, 0x40U, 0x41U, 0x42U})
    add("SSE4.1 imm", 0x66, 3, std::uint8_t(opcode), 16, true, true, 0, 0, false);
  // Inserts and extracts: a GPR operand is r32/r64 even for bytes (PINSRB EDI
  // reads DIL, never BH). OpenCode's musl build stopped on exactly that.
  add("PEXTRB", 0x66, 3, 0x14, 1, false, true, 4, 0, false);
  add("PEXTRW r/m", 0x66, 3, 0x15, 2, false, true, 4, 0, false);
  add("PEXTRD/Q", 0x66, 3, 0x16, 4, false, true, 4, 0, false);
  add("EXTRACTPS", 0x66, 3, 0x17, 4, false, true, 4, 0, false);
  add("PINSRB", 0x66, 3, 0x20, 1, false, true, 1, 0, false);
  add("INSERTPS", 0x66, 3, 0x21, 4, false, true, 0, 0, false);
  add("PINSRD/Q", 0x66, 3, 0x22, 4, false, true, 1, 0, false);
  return ops;
}

void sse_case(Rng& r, Case& c, const SseOp& op) {
  Insn in;
  if (op.prefix) in.prefixes.push_back(op.prefix);
  in.opcode = {0x0f};
  if (op.map == 2) in.opcode.push_back(0x38);
  if (op.map == 3) in.opcode.push_back(0x3a);
  in.opcode.push_back(op.opcode);
  in.reg = r.below(16);
  if (r.chance(15)) in.w = true;  // ignored except where it selects 64-bit GPRs
  const bool gpr_rm = op.kind == 1 || op.kind == 4;
  if (op.kind == 5) { in.reg = op.group; register_operand(r, in); }
  else if (op.kind == 2) register_operand(r, in);
  else if (op.memory && r.chance(45)) {
    unsigned bytes = op.memory;
    if (gpr_rm && in.w) bytes = 8;
    memory_operand(r, c, in, std::max(16U, unsigned(bytes)), 0, op.aligned ? 16 : 1);
  } else register_operand(r, in);
  if (op.imm) {
    auto value = r.below(256);
    if (op.opcode == 0xc2 && op.map == 1 && r.chance(80)) value &= 7;
    push_imm(in, value, 1);
  }
  c.advertised = op.advertised;
  c.undefined_flags = 0;
  const std::string name = op.name;
  if (op.advertised) {
    if (name == "AES" || name == "AESKEYGENASSIST") c.requires = kAes;
    else if (name == "PCLMULQDQ") c.requires = kPclmul;
    else if (name.rfind("SHA", 0) == 0) c.requires = kSha;
    else if (name == "PCMPGTQ" || name == "PCMPxSTRx") c.requires = kSse42;
    else if (op.map >= 2) c.requires = kSsse3;
    else if (name == "MOVDDUP" || name == "MOVSLDUP" || name == "MOVSHDUP" || name == "LDDQU" ||
             name.rfind("ADDSUB", 0) == 0 || name.rfind("HADD", 0) == 0 || name.rfind("HSUB", 0) == 0)
      c.requires = kSse3;
  }
  (void)gpr_rm;
  finish(c, in, std::string(op.name) + " " + (op.prefix ? hex_byte(op.prefix) + " " : "") +
                    (op.map == 2 ? "0f38 " : op.map == 3 ? "0f3a " : "0f ") + hex_byte(op.opcode) +
                    (in.mod == 3 ? " reg" : " mem") + (in.w ? " W" : ""));
}

// ---------------------------------------------------------------- comparison

std::string bytes_hex(const std::vector<std::uint8_t>& bytes) {
  std::ostringstream out;
  for (std::size_t i = 0; i < bytes.size(); ++i) out << (i ? " " : "") << hex_byte(bytes[i]);
  return out.str();
}

std::string flag_names(std::uint32_t flags) {
  std::string out;
  const std::pair<std::uint32_t, const char*> names[]{{Cpu::CF, "CF"}, {Cpu::PF, "PF"}, {Cpu::AF, "AF"},
      {Cpu::ZF, "ZF"}, {Cpu::SF, "SF"}, {Cpu::OF, "OF"}, {Cpu::DF, "DF"}};
  for (const auto& [bit, name] : names) if (flags & bit) out += std::string(out.empty() ? "" : ",") + name;
  return out.empty() ? "-" : out;
}

// Empty when equal; otherwise a description of every difference.
std::string compare(const Case& c, const Outcome& host, const Outcome& guest) {
  std::ostringstream out;
  out << std::hex;
  if (c.absent && host.faulted && guest.faulted && host.vector == 14 && guest.vector == 14) {
    // A page fault must leave a restartable machine: RIP at the instruction,
    // registers as before it (a REP string keeps the elements it finished) and
    // no partial stores except those finished REP elements. Only the present
    // page is compared.
    if (guest.rip != host.rip) out << " fault rip " << guest.rip << " != " << host.rip;
    for (unsigned i = 0; i < 16; ++i) {
      if (c.ignore_gpr & (1U << i)) continue;
      if (guest.state.gpr[i] != host.state.gpr[i])
        out << ' ' << kRegNames[i] << " guest=" << guest.state.gpr[i] << " host=" << host.state.gpr[i]
            << " (in=" << c.in.gpr[i] << ')';
    }
    const auto fmask = kCompared;
    if ((guest.state.rflags & fmask) != (host.state.rflags & fmask))
      out << " flags guest=" << flag_names(std::uint32_t(guest.state.rflags & fmask))
          << " host=" << flag_names(std::uint32_t(host.state.rflags & fmask));
    for (unsigned i = 0; i < 16; ++i)
      if (std::memcmp(guest.state.xmm[i], host.state.xmm[i], 16) != 0) out << " xmm" << std::dec << i << std::hex;
    for (std::size_t i = 0; i < 0x1000; ++i)
      if (guest.data[i] != host.data[i]) { out << " memory@" << (kData + i) << " differs at the fault"; break; }
    return out.str();
  }
  if (host.faulted || guest.faulted) {
    if (host.faulted && guest.faulted && host.vector == guest.vector) return {};
    out << "host " << (host.faulted ? "fault #" + std::to_string(host.vector) : std::string("executed"))
        << ", guest " << (guest.faulted ? "fault #" + std::to_string(guest.vector) + " (" + guest.reason + ")"
                                        : std::string("executed"));
    return out.str();
  }
  if (guest.rip != host.rip) out << " rip " << guest.rip << " != " << host.rip;
  for (unsigned i = 0; i < 16; ++i) {
    if (c.ignore_gpr & (1U << i)) continue;
    if (guest.state.gpr[i] != host.state.gpr[i])
      out << ' ' << kRegNames[i] << " guest=" << guest.state.gpr[i] << " host=" << host.state.gpr[i]
          << " (in=" << c.in.gpr[i] << ')';
  }
  const auto mask = kCompared & ~c.undefined_flags;
  if ((guest.state.rflags & mask) != (host.state.rflags & mask))
    out << " flags guest=" << flag_names(std::uint32_t(guest.state.rflags & mask))
        << " host=" << flag_names(std::uint32_t(host.state.rflags & mask))
        << " (in=" << flag_names(std::uint32_t(c.in.rflags & kCompared)) << ')';
  if (guest.state.mxcsr != host.state.mxcsr)
    out << " mxcsr guest=" << guest.state.mxcsr << " host=" << host.state.mxcsr << " (in=" << c.in.mxcsr << ')';
  for (unsigned i = 0; i < 16; ++i) {
    if (std::memcmp(guest.state.xmm[i], host.state.xmm[i], 16) == 0) continue;
    out << " xmm" << std::dec << i << std::hex << " guest=";
    for (int j = 15; j >= 0; --j) out << std::setw(2) << std::setfill('0') << unsigned(guest.state.xmm[i][j]);
    out << " host=";
    for (int j = 15; j >= 0; --j) out << std::setw(2) << std::setfill('0') << unsigned(host.state.xmm[i][j]);
  }
  for (std::size_t i = 0; i < kDataBytes; ++i) {
    if (guest.data[i] == host.data[i]) continue;
    std::size_t end = i;
    while (end < kDataBytes && end < i + 16 && guest.data[end] != host.data[end]) ++end;
    out << " memory@" << (kData + i) << " guest=";
    for (auto j = i; j < end; ++j) out << std::setw(2) << std::setfill('0') << unsigned(guest.data[j]);
    out << " host=";
    for (auto j = i; j < end; ++j) out << std::setw(2) << std::setfill('0') << unsigned(host.data[j]);
    break;
  }
  return out.str();
}

std::string family_of(const std::string& name) {
  // Group reports by mnemonic and width/form, not by operand registers.
  return name;
}

}  // namespace
}  // namespace native_fuzz

int main(int argc, char** argv) {
  using namespace native_fuzz;
  std::uint64_t seed = 0x6d756e646f58ULL, cases = 200000;
  unsigned show = 3;
  bool split_pages = false;
  for (int i = 1; i + 1 < argc; i += 2) {
    const std::string flag = argv[i];
    if (flag == "--seed") seed = std::strtoull(argv[i + 1], nullptr, 0);
    else if (flag == "--cases") cases = std::strtoull(argv[i + 1], nullptr, 0);
    else if (flag == "--show") show = unsigned(std::strtoul(argv[i + 1], nullptr, 0));
    else if (flag == "--split-pages") split_pages = std::strtoul(argv[i + 1], nullptr, 0) != 0;
  }
  try {
    // The guest CPUID says GenuineIntel: only an Intel processor is its
    // reference for what the SDM leaves to the implementation.
    unsigned leaf = 0, vendor[3]{};
    __get_cpuid(0, &leaf, &vendor[0], &vendor[2], &vendor[1]);
    if (std::memcmp(vendor, "GenuineIntel", 12) != 0) {
      std::cout << "SKIP: the native oracle needs an Intel processor; this host is "
                << std::string(reinterpret_cast<const char*>(vendor), 12) << ".\n";
      return 77;
    }
    install_native();
    const auto host = host_features();
    Guest guest;
    if (split_pages) { guest.split_pages(); g_straddle = true; }
    const auto integer_forms = forms();
    const auto sse = sse_ops();
    unsigned total_weight = 0;
    for (const auto& form : integer_forms) total_weight += form.weight;
    Rng rng{seed};
    struct Tally { std::uint64_t cases = 0, mismatches = 0; unsigned shown = 0; };
    std::map<std::string, Tally> failures, unadvertised;
    std::uint64_t executed = 0, both_faulted = 0, mismatched = 0, unsupported = 0, unadvertised_cases = 0;
    std::uint64_t unadvertised_wrong = 0, host_lacks = 0;
    for (std::uint64_t n = 0; n < cases; ++n) {
      Case c;
      random_state(rng, c);
      if (rng.chance(30)) sse_case(rng, c, sse[rng.below(unsigned(sse.size()))]);
      else {
        auto pick = rng.below(total_weight);
        for (const auto& form : integer_forms) {
          if (pick < form.weight) { form.make(rng, c); break; }
          pick -= form.weight;
        }
      }
      if (c.requires & ~host) { ++host_lacks; continue; }
      if (split_pages && rng.chance(40)) c.absent = true;
      const auto native = run_native(c);
      const auto guest_outcome = guest.run(c);
      if (!c.advertised) {
        ++unadvertised_cases;
        auto& tally = unadvertised[c.name.substr(0, c.name.find(' '))];
        ++tally.cases;
        // Without the feature the guest must refuse the encoding.
        const bool refused = guest_outcome.faulted && (guest_outcome.vector == 6 || guest_outcome.vector == -2);
        if (!refused && !compare(c, native, guest_outcome).empty()) {
          ++unadvertised_wrong;
          ++tally.mismatches;
          if (tally.shown++ < show)
            std::cout << "UNADVERTISED-DIFFERENT " << c.name << " [" << bytes_hex(c.code) << "] "
                      << compare(c, native, guest_outcome) << '\n';
        }
        continue;
      }
      if (guest_outcome.faulted && guest_outcome.vector == -2 && !native.faulted) {
        ++unsupported;
        auto& tally = failures["unimplemented: " + c.name];
        ++tally.cases; ++tally.mismatches;
        if (tally.shown++ < show)
          std::cout << "UNIMPLEMENTED " << c.name << " [" << bytes_hex(c.code) << "] " << guest_outcome.reason << '\n';
        continue;
      }
      const auto difference = compare(c, native, guest_outcome);
      if (native.faulted && guest_outcome.faulted && difference.empty()) ++both_faulted;
      else if (difference.empty()) ++executed;
      if (difference.empty()) continue;
      ++mismatched;
      auto& tally = failures[family_of(c.name)];
      ++tally.cases; ++tally.mismatches;
      if (tally.shown++ < show) {
        std::cout << "MISMATCH " << c.name << " [" << bytes_hex(c.code) << "]";
        if (!c.native_code.empty()) std::cout << " host bytes [" << bytes_hex(c.native_code) << "]";
        std::cout << difference << '\n';
      }
    }
    std::cout << "native differential fuzz: seed=0x" << std::hex << seed << std::dec << " cases=" << cases
              << (split_pages ? " split_pages=1" : "")
              << " equal_executed=" << executed << " equal_faults=" << both_faulted
              << " mismatches=" << mismatched << " unimplemented=" << unsupported
              << " unadvertised=" << unadvertised_cases << " unadvertised_different=" << unadvertised_wrong
              << " skipped_host_lacks_feature=" << host_lacks << '\n';
    for (const auto& [name, tally] : failures)
      std::cout << "  " << name << ": " << tally.mismatches << '\n';
    return mismatched || unadvertised_wrong ? 1 : 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}

#else

int main() {
  std::cout << "SKIP: the native differential fuzzer needs an x86-64 Linux host.\n";
  return 77;
}

#endif
