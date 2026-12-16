#pragma once
#include "pc_machine.hpp"
#include <mundo_x/laplace/public_power.hpp>
#include <array>
#include <cstring>

namespace cosmic_pc {

// A single-CPU, non-interruptible job owned by the isolated verifier. This
// adapter is deliberately absent from PcMachine::run and its device clocks.
// This code identity and stack layout do not describe a Windows DLL.
struct IsolatedPowerTransition {
  using Power = mundo_x::laplace::PublicPower65537;
  using U64 = std::uint64_t;
  using Path = Power::Path;
  static constexpr U64 code=0x10000, entry=code+0x340, exit=code+0x38e;
  static constexpr U64 sp=0x5f8b0, frame=sp-0x240, first=frame-32;
  static constexpr unsigned span=sp+0x510-first;
  inline static constexpr std::uint8_t program[]{
#include "guest_image.inc"
  };
  struct Receipt {
    U64 steps{};
    Path path=Path::Invalid;
    unsigned modular_products{};
    Power::Orders orders{};
  };

  // Costs are guest instructions, including REP elements. The 65 windows
  // initially cost eight each except the last, which skips the advance.
  static U64 cost(const Power::Image& v) noexcept {
    constexpr U64 body = 15+64+2 + 64*(9+64*11+5) + 2 + 65*8-1 + 1+64*5+8;
    constexpr U64 subtract = 9 + (10+64*16+5) + 3 + 1;
    constexpr U64 add = 5 + 64*9 + 2;
    return 16*42 + 10 + 17*body + v.rows*subtract + v.corrected*2 + v.additions*add;
  }
  // Includes the worst case of two add-backs at every nonzero estimate.
  static constexpr U64 grant=4000000;

  static Receipt apply(Cpu& c, Power& session, U64 budget) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    using R=Cpu;
    auto& r=c.regs;
    if (!R::kCiMulSub32HookCompiled || !c.ci_mulsub32_hook_enabled() || !c.laplace_arithmetic() ||
        c.eip!=entry || budget<grant || !c.is_long_mode() || !c.can_cache_translations() ||
        !(c.cr0&0x80000000U) || c.cpl()!=0 || c.halted || c.fault || c.transaction_ ||
        c.topology_.logical_processors()!=1 || c.interrupt_shadow_ || c.stack_segment_shadow_ ||
        (c.dr7_&0xffU) || (c.eflags&(R::DF|R::IF|R::TF|0x10000U|0x20000U)) ||
        c.step_trace_hook || c.irq_trace_hook || c.oracle_before_step || c.oracle_after_step ||
        c.decoded_.capacity()<1 || r[R::ESP]!=sp || r[R::EBP]!=sp+0x210 || r[R::EBX]!=sp+0x410 ||
        r[R::R12]!=16 || r[R::R13]!=sp+0x30 || r[R::R14]!=sp+0x310 || r[R::R15]>4095 ||
        c.instructions>UINT64_MAX-grant) return {};
    Receipt receipt{};
    Power::Result answer;
    try {
      auto exec=c.counted_loop_ram_address(R::CS,code,sizeof(program),R::Access::Execute);
      auto read=c.counted_loop_ram_address(R::DS,first,span,R::Access::Read);
      auto write=c.counted_loop_ram_address(R::SS,first,span,R::Access::Write);
      if (!exec || *exec!=code || !read || !write || *read!=first || *write!=first ||
          c.memory.may_touch_page_tables(first,span)) return {};
      std::array<std::uint8_t,sizeof(program)> live;
      c.memory.read_block(*exec,live.data(),live.size());
      if (std::memcmp(live.data(),program,sizeof(program))) return {};
      std::array<std::uint8_t,span> bytes;
      c.memory.read_block(first,bytes.data(),span);
      auto ptr=[&](U64 address){return bytes.data()+(address-first);};
      auto put=[&](U64 address,U64 x){std::memcpy(ptr(address),&x,8);};
      Power::Integer s,n;
      std::memcpy(s.data(),ptr(sp+0x310),256);
      std::memcpy(n.data(),ptr(sp+0x210),256);
      if (std::memcmp(s.data(),ptr(sp+0x410),256)) return {};
      answer=session.resolve(s,n);
      if (answer.path==Path::Invalid) return {};
      const auto& v=answer.value;
      receipt={cost(v),answer.path,answer.modular_products,answer.orders};
      if (receipt.steps>grant) return {};

      // All addresses and the message length come from this invocation.
      // Include the volatile bytes below RSP, even the final nested PUSHes.
      if (v.rows) {
        put(frame-32,v.last_subtracted ? 0 : r[R::R15]);
        put(frame-24,sp+0x30); put(frame-16,sp+0x210); put(frame-8,code+0x18a);
      }
      std::memcpy(ptr(frame+8),v.residue.data(),256);
      std::memset(ptr(frame+8+256),0,260);
      put(sp-48,sp+0x410); put(sp-40,sp+0x210); put(sp-32,0);
      put(sp-24,sp+0x30); put(sp-16,sp+0x610); put(sp-8,exit);
      std::memcpy(ptr(sp+8),ptr(sp),8);
      std::uint32_t len=std::uint32_t(r[R::R15]);
      std::memcpy(ptr(sp),&len,4);
      std::memcpy(ptr(sp+0x30),v.residue.data(),256);
      std::memcpy(ptr(sp+0x410),v.penultimate.data(),256);
      const auto pins=c.memory.pin_writes();
      c.memory.prepare_write(first,span);
      c.memory.write_block(first,bytes.data(),span);
      r[R::ESI]=v.last_corrected ? n.back() : (v.last_subtracted ? sp+0x210 : frame+0x108);
    } catch (const std::exception&) { return {}; }

    const auto& v=answer.value;
    r[R::EAX]=sp+0x30; r[R::ECX]=v.difference; r[R::EDX]=v.residue.back();
    r[R::EDI]=v.last_subtracted ? v.high : v.old_word;
    r[R::R8]=v.last_subtracted ? v.borrow : sp+0x410;
    r[R::R9]=v.last_subtracted ? v.carry : sp+0x310;
    r[R::R10]=v.penultimate.back(); r[R::R11]=64; r[R::R12]=0;
    r[R::R14]=sp+0x610; r[R::R15]=0;
    c.alu(0,frame,0x210,8); // ADD RSP before the POPs and RET
    c.start_cs_=c.segments[R::CS]; c.start_ip_=code+0x224;
    c.cursor_=code+0x225; c.opcode_=0xc3; c.decoded_.resize(1);
    c.decoded_[0]=0xc3; c.ip_written_=true; c.eip=exit;
    c.retire_guest_work(receipt.steps);
    return receipt;
#else
    return {};
#endif
  }

  // Stop before the power. Two ordinary endian conversion loops can be
  // contracted by the same guest dispatcher used in the boot machine.
  static void reach_power(Cpu& c) {
    for (unsigned used=0; used<4096 && !c.fault && !c.halted && c.eip!=entry;) {
      if (c.laplace_word_loop_candidate()) {
        if (const auto steps=c.try_laplace_word_loop(4096-used)) {
          used+=steps;
          continue;
        }
      }
      if (c.step()!=StepResult::Executed) break;
      ++used;
    }
  }

  // Never borrow a scheduler slice. The isolated caller grants one complete
  // interval or continues with the regular dispatcher and its own limits.
  static Receipt run(PcMachine& machine, Power& session, U64 allowance=grant) {
    auto& c=machine.cpu;
    Receipt done{};
    reach_power(c);
    if (c.eip==entry) done=apply(c,session,allowance);
    for (unsigned i=0; i<200 && !c.halted && !c.fault; ++i) {
      const auto before=c.instructions;
      machine.run(PcMachine::kDefaultRunSteps);
      if (c.instructions==before) break;
    }
    return done;
  }
};
// Detect even accidental regeneration with another toolchain. Runtime
// eligibility still compares every byte of the live program.
static_assert([]() constexpr {
  std::uint64_t h=14695981039346656037ULL;
  for (auto b:IsolatedPowerTransition::program) h=(h^b)*1099511628211ULL;
  return h==0x00cdb9e81aacba9eULL;
}(), "Guest layout changed. Revalidate the transfer and its instruction costs.");
} // namespace cosmic_pc
