// Intérprete Mundo X: lee cada tramo de código una vez, lo guarda como plan y lo
// ejecuta sin volver a leer ni descifrar sus bytes y sin el armazón por paso del
// intérprete escalar (copia completa de la CPU, oráculos, trazas, clasificación).
//
// Medido en el arranque de Reverse D Linux (Q3, servidor x86): un paso escalar costaba
// ~2640 instrucciones del host; leer sus bytes de uno en uno (fetch8), ~1000.
//
// Reglas de exactitud, las mismas del escalar:
//  - Cada operación usa las funciones del intérprete (alu, condition, shift, group3,
//    multiply_signed, put_reg/get_reg): el resultado y las banderas son los suyos.
//  - Todo lo que puede fallar (traducción, segmento, permiso) se resuelve ANTES de
//    cambiar estado. Si falla, el plan se corta antes de esa instrucción y el escalar
//    la vuelve a ejecutar y entrega la excepción, como siempre.
//  - Solo RAM ordinaria: un acceso a MMIO o a la ventana de Éter corta el plan antes.
//  - El plan es de una página física de código y se invalida por su versión de página.

inline unsigned Cpu::mx_page_slot(std::uint64_t physical) noexcept {
  const auto x = physical * 0x9e3779b97f4a7c15ULL;
  return unsigned(x >> 40) & (kMxSets - 1);  // the set; its two ways are 2*set and 2*set+1
}

inline bool Cpu::mx_ready() const noexcept {
  // Long mode, paging, nothing that watches every single instruction.
  return mx_enabled_ && is_long_mode() && !fault && !halted && !(eflags & TF) && !interrupt_shadow_ &&
      !stack_segment_shadow_ && !oracle_before_step && !step_trace_hook && !probe_user_retirement_ &&
      !boot_scalar_timing_ && !observed_loop_.active && !wim_stop_ &&
      (cr0 & 0x80000001U) == 0x80000001U && (efer & 0x400U);
}

// One plan: up to kMxOps instructions in one code page, ending at the first transfer
// (Jcc, JMP, CALL, RET) or before the first form the plan does not own.
inline void Cpu::mx_decode(MxPlan& plan, const std::uint8_t* bytes, unsigned avail) noexcept {
  plan.count = 0;
  plan.size = 0;
  plan.ended_by = 0;
  plan.bus_form = false;
  {
    // HLT at the start: a RAM lane gives this one to the bus. LOCK and XCHG
    // now run on the lane as host atomics (vCPU Mundo X), in the scalar step.
    unsigned at = 0;
    while (at < avail && (bytes[at] == 0xf0 || bytes[at] == 0x66 || bytes[at] == 0x64 || bytes[at] == 0x65 ||
                          bytes[at] == 0x2e || bytes[at] == 0x3e || bytes[at] == 0xf2 || bytes[at] == 0xf3 ||
                          (bytes[at] >= 0x40 && bytes[at] <= 0x4f)))
      ++at;
    plan.bus_form = at < avail && bytes[at] == 0xf4;
  }
  unsigned pos = 0;
  // Remember the first opcode byte(s) of the form that ends this plan (for coverage).
  const auto note_end = [&](unsigned at) {
    while (at < avail && (bytes[at] == 0x66 || bytes[at] == 0x64 || bytes[at] == 0x65 || bytes[at] == 0x2e ||
                          bytes[at] == 0x3e || bytes[at] == 0xf0 || bytes[at] == 0xf2 || bytes[at] == 0xf3 ||
                          (bytes[at] >= 0x40 && bytes[at] <= 0x4f)))
      ++at;
    if (at >= avail) return;
    plan.ended_by = bytes[at] == 0x0f && at + 1 < avail ? std::uint16_t(0x100U | bytes[at + 1]) : bytes[at];
  };
  while (plan.count < kMxOps && pos < avail) {
    const unsigned begin = pos;
    MxOp op{};
    op.begin = std::uint8_t(begin);
    unsigned seg = 0, rep = 0;
    bool word = false;
    unsigned rex = 0;
    // ENDBR64: no-op without CET.
    if (avail - pos >= 4 && bytes[pos] == 0xf3 && bytes[pos + 1] == 0x0f && bytes[pos + 2] == 0x1e &&
        (bytes[pos + 3] == 0xfa || bytes[pos + 3] == 0xfb)) {
      op.kind = MxKind::Nop;
      op.len = 4;
      plan.ops[plan.count++] = op;
      pos += 4;
      plan.size = std::uint8_t(pos);
      continue;
    }
    // Prefixes: FS/GS (segment base), 66 (16-bit operand), CS/DS/ES/SS (no effect in 64-bit).
    for (;;) {
      if (pos >= avail) return;
      const auto b = bytes[pos];
      if (b == 0x64 || b == 0x65) { seg = b == 0x64 ? FS : GS; ++pos; continue; }
      if (b == 0x66) { word = true; ++pos; continue; }
      if (b == 0xf2 || b == 0xf3) { rep = b; ++pos; continue; }
      if (b == 0x2e || b == 0x3e || b == 0x26 || b == 0x36) { ++pos; continue; }
      break;
    }
    if (pos >= avail) return;
    if (bytes[pos] >= 0x40 && bytes[pos] <= 0x4f) { rex = bytes[pos++]; if (pos >= avail) return; }
    unsigned opcode = bytes[pos++];
    if (opcode == 0x0f) {
      if (pos >= avail) return;
      opcode = 0x0f00U | bytes[pos++];
    }
    op.rex = std::uint8_t(rex);
    op.seg = std::uint8_t(seg);
    op.opcode = std::uint16_t(opcode);
    // Integer SSE/MMX moves and arithmetic the scalar executes exactly (no SIMD exceptions).
    const auto sse = [](unsigned code, unsigned rep_prefix, bool operand16) -> bool {
      if (code < 0x0f00) return false;
      const unsigned x = code & 0xff;
      if (rep_prefix == 0xf3) return x == 0x6f || x == 0x7f || x == 0x10 || x == 0x11 || x == 0x7e || x == 0xd6;
      if (rep_prefix == 0xf2) return x == 0x10 || x == 0x11 || x == 0x70;
      // Without 66 most of these codes are MMX (x87 state): only MOVUPS/MOVAPS then.
      if (!operand16) return x == 0x10 || x == 0x11 || x == 0x28 || x == 0x29;
      if (x == 0x10 || x == 0x11 || x == 0x28 || x == 0x29 || x == 0x6f || x == 0x7f || x == 0x6e || x == 0x7e ||
          x == 0xd6 || x == 0xef || x == 0xdb || x == 0xeb || x == 0xdf || (x >= 0x74 && x <= 0x76) ||
          (x >= 0x64 && x <= 0x66) || x == 0xd7 || (x >= 0x71 && x <= 0x73) || x == 0xd4 || x == 0xfb ||
          (x >= 0xfc && x <= 0xfe) || (x >= 0xf8 && x <= 0xfa) || (x >= 0x60 && x <= 0x62) ||
          (x >= 0x68 && x <= 0x6a) || x == 0x6c || x == 0x6d || x == 0x70 || x == 0xda || x == 0xde)
        return true;
      return false;
    };
    const bool sse_form = sse(opcode, rep, word);
    const bool scan_form = opcode == 0x0fbc || opcode == 0x0fbd;  // F3 BSF/BSR: no BMI1/ABM here
    if (rep && !sse_form && !scan_form) { note_end(begin); break; }
    const unsigned full = (rex & 8) ? 8 : word ? 2 : 4;
    op.width = std::uint8_t(full);
    // ModRM with SIB and displacement. The effective address is resolved at run time
    // from the registers; RIP-relative addresses use the end of the instruction.
    const auto modrm = [&]() -> bool {
      if (pos >= avail) return false;
      const auto m = bytes[pos++];
      const unsigned mod = m >> 6, rm = m & 7U;
      op.group = std::uint8_t((m >> 3) & 7U);
      op.reg = std::uint8_t(op.group + ((rex & 4) ? 8U : 0U));
      if (mod == 3) { op.mem = false; op.rm = std::uint8_t(rm + ((rex & 1) ? 8U : 0U)); return true; }
      op.mem = true;
      op.base = kMxNone; op.index = kMxNone; op.scale = 0;
      unsigned base = rm;
      if (rm == 4) {
        if (pos >= avail) return false;
        const auto sib = bytes[pos++];
        base = sib & 7U;
        const unsigned index = ((sib >> 3) & 7U) + ((rex & 2) ? 8U : 0U);
        if (index != 4) { op.index = std::uint8_t(index); op.scale = std::uint8_t(sib >> 6); }
      }
      std::uint32_t disp = 0;
      unsigned disp_bytes = mod == 1 ? 1 : mod == 2 ? 4 : 0;
      if (mod == 0 && base == 5) {
        disp_bytes = 4;
        if (rm == 5) op.rip = true; else op.base = kMxNone;
      } else {
        op.base = std::uint8_t(base + ((rex & 1) ? 8U : 0U));
      }
      if (disp_bytes > avail - pos) return false;
      for (unsigned i = 0; i < disp_bytes; ++i) disp |= std::uint32_t(bytes[pos++]) << (8 * i);
      op.disp = disp_bytes == 1 ? std::int32_t(std::int8_t(disp)) : std::int32_t(disp);
      return true;
    };
    const auto imm = [&](unsigned n, bool sign) -> bool {
      if (n > avail - pos) return false;
      std::uint64_t v = 0;
      for (unsigned i = 0; i < n; ++i) v |= std::uint64_t(bytes[pos++]) << (8 * i);
      if (sign && n < 8 && (v >> (8 * n - 1))) v |= UINT64_MAX << (8 * n);
      op.imm = v;
      return true;
    };
    bool ok = true, transfer = false;
    if (opcode <= 0x3d && (opcode & 7U) <= 5U && opcode != 0x0f) {
      op.alu = std::uint8_t(opcode >> 3);
      op.width = std::uint8_t((opcode & 1U) ? full : 1);
      if ((opcode & 7U) >= 4) {
        op.kind = MxKind::AluAccImm;
        ok = imm(op.width == 8 ? 4 : op.width, op.width == 8);
      } else {
        op.kind = (opcode & 2U) ? MxKind::AluRegRm : MxKind::AluRmReg;
        ok = modrm();
      }
    } else if (opcode >= 0x50 && opcode <= 0x5f) {
      if (word) break;
      op.kind = opcode < 0x58 ? MxKind::Push : MxKind::Pop;
      op.reg = std::uint8_t((opcode & 7U) + ((rex & 1) ? 8U : 0U));
    } else if (opcode == 0x63) {
      if (!(rex & 8)) break;
      op.kind = MxKind::Movsxd;
      ok = modrm();
    } else if (opcode == 0x68 || opcode == 0x6a) {
      if (word) break;
      op.kind = MxKind::PushImm;
      ok = imm(opcode == 0x68 ? 4 : 1, true);
    } else if (opcode == 0x69 || opcode == 0x6b) {
      op.kind = MxKind::ImulImm;
      ok = modrm() && imm(opcode == 0x6b ? 1 : (full == 8 ? 4 : full), true);
    } else if ((opcode >= 0x70 && opcode <= 0x7f) || (opcode >= 0x0f80 && opcode <= 0x0f8f)) {
      op.kind = MxKind::Jcc;
      op.alu = std::uint8_t(opcode & 15U);
      ok = imm(opcode < 0x80 ? 1 : 4, true);
      transfer = true;
    } else if (opcode == 0x80 || opcode == 0x81 || opcode == 0x83) {
      op.kind = MxKind::AluRmImm;
      op.width = std::uint8_t(opcode == 0x80 ? 1 : full);
      ok = modrm() && imm(opcode == 0x81 ? (full == 8 ? 4 : full) : 1, opcode != 0x80 || true);
      if (opcode == 0x80) op.imm &= 0xff;
      else if (opcode == 0x81 && full == 2) op.imm &= 0xffff;
      op.alu = op.group;
    } else if (opcode == 0x84 || opcode == 0x85) {
      op.kind = MxKind::TestRmReg;
      op.width = std::uint8_t(opcode == 0x84 ? 1 : full);
      ok = modrm();
    } else if (opcode >= 0x88 && opcode <= 0x8b) {
      op.kind = (opcode & 2U) ? MxKind::MovRegRm : MxKind::MovRmReg;
      op.width = std::uint8_t((opcode & 1U) ? full : 1);
      ok = modrm();
    } else if (opcode == 0x8d) {
      op.kind = MxKind::Lea;
      ok = modrm() && op.mem;
    } else if (opcode == 0x90) {
      if (rex & 1) break;
      op.kind = MxKind::Nop;
    } else if (opcode == 0x98 || opcode == 0x99) {
      op.kind = opcode == 0x98 ? MxKind::Cbw : MxKind::Cwd;
    } else if (opcode == 0xa8 || opcode == 0xa9) {
      op.kind = MxKind::TestAccImm;
      op.width = std::uint8_t(opcode == 0xa8 ? 1 : full);
      ok = imm(op.width == 8 ? 4 : op.width, op.width == 8);
    } else if (opcode >= 0xb0 && opcode <= 0xbf) {
      op.kind = MxKind::MovRegImm;
      op.reg = std::uint8_t((opcode & 7U) + ((rex & 1) ? 8U : 0U));
      op.width = std::uint8_t(opcode < 0xb8 ? 1 : full);
      ok = imm(op.width, false);
    } else if (opcode == 0xc0 || opcode == 0xc1 || (opcode >= 0xd0 && opcode <= 0xd3)) {
      op.kind = MxKind::Shift;
      op.width = std::uint8_t((opcode & 1U) ? full : 1);
      ok = modrm();
      if (ok && opcode < 0xd0) ok = imm(1, false);
      else op.imm = opcode < 0xd2 ? 1 : 0;
      op.alu = std::uint8_t(opcode >= 0xd2 ? 1 : 0);  // count in CL
    } else if (opcode == 0xc3 || opcode == 0xc2) {
      if (word) break;
      op.kind = MxKind::Ret;
      op.imm = 0;
      if (opcode == 0xc2) ok = imm(2, false);
      transfer = true;
    } else if (opcode == 0xc9) {
      if (word) break;
      op.kind = MxKind::Leave;
    } else if (opcode == 0xc6 || opcode == 0xc7) {
      op.kind = MxKind::MovRmImm;
      op.width = std::uint8_t(opcode == 0xc6 ? 1 : full);
      ok = modrm() && op.group == 0 && imm(op.width == 8 ? 4 : op.width, op.width == 8);
    } else if (opcode == 0xe8 || opcode == 0xe9 || opcode == 0xeb) {
      if (word) break;
      op.kind = opcode == 0xe8 ? MxKind::Call : MxKind::Jmp;
      ok = imm(opcode == 0xeb ? 1 : 4, true);
      transfer = true;
    } else if (opcode == 0xf6 || opcode == 0xf7) {
      op.width = std::uint8_t(opcode == 0xf6 ? 1 : full);
      ok = modrm();
      if (ok && (op.group == 0 || op.group == 1)) {
        op.kind = MxKind::TestRmImm;
        ok = imm(op.width == 8 ? 4 : op.width, op.width == 8);
      } else if (ok) {
        op.kind = MxKind::Group3;  // NOT, NEG, MUL, IMUL, DIV, IDIV: the interpreter's group3
      } else break;
    } else if (opcode == 0xfe || opcode == 0xff) {
      op.width = std::uint8_t(opcode == 0xfe ? 1 : full);
      ok = modrm();
      if (!ok) break;
      if (op.group <= 1) op.kind = MxKind::IncDec;
      else if (opcode == 0xff && !word && (op.group == 2 || op.group == 4 || op.group == 6)) {
        // CALL/JMP through a register or a pointer in RAM, PUSH r/m: always 64-bit here.
        op.width = 8;
        op.kind = op.group == 2 ? MxKind::CallInd : op.group == 4 ? MxKind::JmpInd : MxKind::PushRm;
        transfer = op.group != 6;
      } else {
        note_end(begin);
        break;
      }
    } else if (opcode == 0x0f1f || opcode == 0x0f18) {
      ok = modrm();
      if (!ok || (opcode == 0x0f18 ? (!op.mem || op.group > 3) : op.group != 0)) break;
      op.kind = MxKind::Nop;
    } else if (opcode >= 0x0f40 && opcode <= 0x0f4f) {
      op.kind = MxKind::Cmov;
      op.alu = std::uint8_t(opcode & 15U);
      ok = modrm();
    } else if (opcode >= 0x0f90 && opcode <= 0x0f9f) {
      op.kind = MxKind::Setcc;
      op.alu = std::uint8_t(opcode & 15U);
      op.width = 1;
      ok = modrm();
    } else if (opcode == 0x0faf) {
      op.kind = MxKind::Imul;
      ok = modrm();
    } else if (opcode == 0x0fb6 || opcode == 0x0fb7 || opcode == 0x0fbe || opcode == 0x0fbf) {
      op.kind = MxKind::MovExtend;
      ok = modrm();
    } else if (opcode == 0x0fa3 || opcode == 0x0fab || opcode == 0x0fb3 || opcode == 0x0fbb || opcode == 0x0fba) {
      op.kind = MxKind::BitTest;
      ok = modrm();
      if (ok && opcode == 0x0fba) {
        if (op.group < 4) { note_end(begin); break; }
        ok = imm(1, false);
        op.alu = op.group;
      } else {
        op.alu = std::uint8_t(4U + ((opcode - 0x0fa3U) >> 3));
      }
    } else if (scan_form) {
      op.kind = MxKind::BitScan;
      ok = modrm();
    } else if (sse_form) {
      // The scalar decodes and runs it; the plan only needs its length and memory operand.
      op.kind = MxKind::ScalarOp;
      op.alu = std::uint8_t(rep);
      ok = modrm();
      const unsigned x = opcode & 0xff;
      if (ok && (x == 0x70 || (x >= 0x71 && x <= 0x73))) ok = imm(1, false);
    } else {
      note_end(begin);
      break;
    }
    if (!ok || pos > avail) { note_end(begin); break; }
    op.len = std::uint8_t(pos - begin);
    plan.ops[plan.count++] = op;
    plan.size = std::uint8_t(pos);
    if (transfer) return;
  }
}

// RAM access of the plan: page-local ordinary RAM only, resolved before any change.
inline bool Cpu::mx_resolve(std::uint64_t linear, unsigned bytes, Access access, std::uint64_t& bus) {
  if ((linear & 0xfffU) + bytes > 0x1000U) return false;
  const auto page = linear >> 12;
  auto& slot = mx_tlb_[(page ^ (page >> 6)) & 63U];
  const auto epoch = memory.page_table_epoch();
  const auto policy = paging_policy(access);
  std::uint64_t physical;
  if (epoch && slot.linear == page && slot.epoch == epoch && slot.cr3 == cr3 && slot.policy == policy) {
    ++mx_stats_.tlb_hits;
    physical = slot.physical | (linear & 0xfffU);
  } else {
    ++mx_stats_.tlb_misses;
    bool ordinary = false;
    physical = translate(linear, access, &ordinary);
    if (!ordinary) return false;
    // translate() cached this walk only if it can (watched tables): then the epoch guards it here too.
    const auto now = memory.page_table_epoch();
    if (now && can_cache_translations()) slot = {page, physical & ~std::uint64_t{0xfff}, now, cr3, policy};
  }
  if (!bulk_memory_range(physical, bytes, access == Access::Write)) return false;
  bus = bus_address(physical);
  // On a RAM lane: a page-table walk the lane may not do, or a page it may not write, needs the bus.
  if (ram_lane_ && (tls_lane_violation || (access == Access::Write && !memory.lane_can_write(bus, bytes))))
    return false;
  return true;
}

inline std::uint64_t Cpu::mx_address(const MxOp& op, std::uint64_t next) const noexcept {
  std::uint64_t offset = std::uint64_t(std::int64_t(op.disp));
  if (op.rip) offset += next;
  else if (op.base != kMxNone) offset += regs[op.base];
  if (op.index != kMxNone) offset += regs[op.index] << op.scale;
  return offset;
}

// The plan already held for RIP, without reading or replacing anything (nullptr if none).
inline Cpu::MxPlan* Cpu::mx_peek_plan(std::uint64_t linear) {
  if (mx_plans_.empty()) return nullptr;
  try {
    bool ordinary = false;
    const auto physical = translate_instruction(linear, ordinary);
    if (!ordinary) return nullptr;
    const auto set = mx_page_slot(physical);
    for (unsigned way = 0; way < 2; ++way)
      if (mx_plans_[2 * set + way].physical == physical && mx_plans_[2 * set + way].size)
        return &mx_plans_[2 * set + way];
  } catch (const Trap&) {
  }
  return nullptr;
}

// Chained plans: one call runs plan after plan within the caller's grant (it already ends at
// the next device event), without going back to the machine loop between tramos. It returns at
// a loop head (a taken backward jump) so the Laplace laws and series can take the loop there,
// and before any instruction outside the plans.
inline unsigned Cpu::try_mundo_x_block(unsigned budget) {
  mx_bus_form_ = false;
  if (budget < 2 || !mx_ready() || laplace_codec_stop(eip)) return 0;
  mx_back_edge_ = false;
  // Called again at the loop head the chain returned at: the laws and series had their turn there.
  const bool laws_passed = eip == mx_returned_at_;
  mx_returned_at_ = ~std::uint64_t{0};
  unsigned total = 0;
  for (bool first = true;; first = false) {
    const auto head = eip;
    const auto n = mx_plan_run(budget - total);
    if (first && laws_passed && mx_plan_ && mx_plan_->laws_declined < 255) ++mx_plan_->laws_declined;
    total += n;
    if (!n || mx_stopped_ || total + 1 >= budget || halted || fault || laplace_codec_stop(eip)) break;
    if (mx_back_edge_) {
      // A loop Laplace keeps declining runs on from its plan; any other loop head goes back to the laws.
      const auto* next = mx_peek_plan(eip);
      if (!next || next->laws_declined < kMxLawPatience) {
        ++mx_stats_.back_edges;
        mx_returned_at_ = eip;
        break;
      }
      ++mx_stats_.loops_through;
    }
    ++mx_stats_.chained;
    (void)head;
  }
  return total;
}

inline unsigned Cpu::mx_plan_run(unsigned budget) {
  if (mx_plans_.empty()) {
    if (ram_lane_) return 0;  // the plans and code versions are set up on the bus first
    mx_plans_.resize(kMxPlans);
    mx_recent_.assign(kMxSets, 0);
    memory.enable_code_page_versions(true);
  }
  // Fetch: the physical page at RIP, with the same execute translation the scalar uses.
  std::uint64_t code_physical = 0;
  try {
    bool ordinary = false;
    code_physical = translate_instruction(eip, ordinary);
    if (!ordinary) return 0;
  } catch (const Trap&) {
    return 0;  // The scalar takes the fault.
  }
  if (!bulk_memory_range(code_physical, 1, false)) { mx_stopped_ = true; return 0; }
  const auto set = mx_page_slot(code_physical);
  const auto version = memory.watch_code_page(code_physical & ~std::uint64_t{0xfff});
  // Two ways per set: the one holding this address, else the one used less recently.
  unsigned way = mx_plans_[2 * set].physical == code_physical ? 0U
               : mx_plans_[2 * set + 1].physical == code_physical ? 1U : unsigned(!mx_recent_[set]);
  mx_recent_[set] = std::uint8_t(way);
  auto& plan = mx_plans_[2 * set + way];
  const unsigned avail = std::min<unsigned>(kMxBytes, 0x1000U - unsigned(code_physical & 0xfffU));
  bool hit = plan.physical == code_physical && plan.size && version && plan.version == version;
  if (!hit && plan.physical == code_physical && plan.size && !version) {
    // No version for this page: compare the exact bytes the plan was read from.
    std::array<std::uint8_t, kMxBytes> now{};
    memory.read_block(bus_address(code_physical), now.data(), plan.size);
    hit = std::memcmp(now.data(), plan.bytes.data(), plan.size) == 0;
  }
  if (!hit && plan.physical == code_physical && !plan.size && version && plan.version == version) {
    ++mx_stats_.empty;  // read before: the first instruction here is not in the plan's forms
    mx_bus_form_ = ram_lane_ && plan.bus_form;
    return 0;
  }
  if (!hit) {
    ++mx_stats_.plans;
    if (plan.physical != code_physical) ++mx_stats_.collisions;
    else if (!version) ++mx_stats_.unversioned;
    else ++mx_stats_.stale;
    memory.read_block(bus_address(code_physical), plan.bytes.data(), avail);
    plan.physical = code_physical;
    plan.version = version;
    mx_decode(plan, plan.bytes.data(), avail);
    mx_mark_flags(plan);
    if (plan.ended_by) ++mx_stats_.ended_by[plan.ended_by & 0x1ffU];
    if (!plan.count) { ++mx_stats_.empty; mx_bus_form_ = ram_lane_ && plan.bus_form; mx_plan_ = nullptr; return 0; }
  } else {
    ++mx_stats_.hits;
  }
  mx_plan_ = &plan;
  // Even one instruction from the plan costs far less than the scalar step.
  return mx_run(plan, budget);
}

// Flags as a joint transformation of the plan: an op's arithmetic flags are only computed if
// something can observe them. A later op of the same plan that writes every one of them, with no
// reader and no op that could stop (memory, faults, calls) in between, makes them unobserved.
// The last writer of the plan is always observed: the next plan, a device or an exception sees it.
inline void Cpu::mx_mark_flags(MxPlan& plan) noexcept {
  constexpr unsigned all = CF | PF | AF | ZF | SF | OF, logical = CF | PF | ZF | SF | OF, incdec = PF | AF | ZF | SF | OF;
  struct Use { unsigned writes; bool reads, may_stop; };
  const auto use = [&](const MxOp& op) -> Use {
    switch (op.kind) {
      case MxKind::AluRegRm: case MxKind::AluRmReg: case MxKind::AluRmImm: case MxKind::AluAccImm:
        if (op.alu == 2 || op.alu == 3) return {all, true, op.mem};
        return {(op.alu == 1 || op.alu == 4 || op.alu == 6) ? logical : all, false, op.mem};
      case MxKind::TestRmReg: case MxKind::TestRmImm: case MxKind::TestAccImm: return {logical, false, op.mem};
      case MxKind::IncDec: return {incdec, false, op.mem};
      case MxKind::Nop: case MxKind::MovRegImm: case MxKind::MovRmReg: case MxKind::MovRmImm: case MxKind::MovRegRm:
      case MxKind::Lea: case MxKind::Movsxd: case MxKind::MovExtend: case MxKind::Cbw: case MxKind::Cwd:
        return {0, false, op.mem};
      default: return {0, true, true};   // readers, and everything that may leave the plan early
    }
  };
  for (unsigned i = 0; i < plan.count; ++i) {
    auto& op = plan.ops[i];
    op.flags_by = 0;
    const unsigned mine = use(op).writes;
    if (!mine) continue;
    for (unsigned k = i + 1; k < plan.count; ++k) {
      const auto u = use(plan.ops[k]);
      if (u.reads || u.may_stop) break;
      if ((u.writes & mine) == mine) { op.flags_by = std::uint8_t(k); break; }
    }
  }
}

inline unsigned Cpu::mx_run(const MxPlan& plan, unsigned budget) {
  mx_stopped_ = mx_back_edge_ = false;
  const auto memory_writes = memory.pin_writes();
  struct FinishBulkWrites {
    MemoryFabric& memory;
    ~FinishBulkWrites() noexcept { memory.finish_bulk_writes(); }
  } bulk_writes{memory};
  materialize_ether_flags();
  transaction_ = false;
  lock_prefix_ = false;
  operand_override_ = address_override_ = false;
  override_ = -1;
  repeat_ = 0;
  failed_idt_count_ = 0;
  const auto start = eip;
  unsigned retired = 0;
  for (unsigned i = 0; i < plan.count && retired < budget; ++i) {
    const auto& op = plan.ops[i];
    const auto here = start + op.begin;
    const auto next = here + op.len;
    // The scalar helpers read these: byte registers (REX), RIP-relative and return addresses.
    rex_ = op.rex;
    op32_ = true;
    operand_override_ = op.width == 2;
    start_ip_ = here;
    cursor_ = next;
    opcode_ = op.opcode;
    const unsigned w = op.width;
    const unsigned seg = op.seg ? op.seg : DS;
    // On a lane an escalation can still come from RAM: undo this instruction's registers and flags.
    std::array<std::uint64_t, 16> lane_regs;
    std::uint32_t lane_flags = 0, lane_mxcsr = 0;
    decltype(xmm) lane_xmm;
    if (ram_lane_) { lane_regs = regs; lane_flags = eflags; }
    // the op that overwrites these flags runs in this same call: they are never observed
    const bool unobserved = op.flags_by && unsigned(op.flags_by - i) < budget - retired;
    try {
      switch (op.kind) {
        case MxKind::Nop: break;
        case MxKind::MovRegImm: put_reg(op.reg, w, op.imm); break;
        case MxKind::MovRmReg:
        case MxKind::MovRmImm: {
          const auto value = op.kind == MxKind::MovRmReg ? get_reg(op.reg, w) : op.imm;
          if (!op.mem) { put_reg(op.rm, w, value); break; }
          std::uint64_t bus;
          if (!mx_resolve(segment_linear(seg, mx_address(op, next), w, Access::Write), w, Access::Write, bus))
            goto stop;
          write_ram_word(bus, w, value);
          break;
        }
        case MxKind::MovRegRm: {
          std::uint64_t value;
          if (!op.mem) value = get_reg(op.rm, w);
          else {
            std::uint64_t bus;
            if (!mx_resolve(segment_linear(seg, mx_address(op, next), w, Access::Read), w, Access::Read, bus))
              goto stop;
            value = read_ram_span(bus, w);
          }
          put_reg(op.reg, w, value);
          break;
        }
        case MxKind::AluRegRm:
        case MxKind::AluRmReg:
        case MxKind::AluRmImm:
        case MxKind::TestRmReg:
        case MxKind::TestRmImm: {
          const bool test = op.kind == MxKind::TestRmReg || op.kind == MxKind::TestRmImm;
          const unsigned operation = test ? 4U : op.alu;
          const bool writes_rm = !test && operation != 7 && op.kind != MxKind::AluRegRm;
          std::uint64_t rm_value, bus = 0;
          if (!op.mem) rm_value = get_reg(op.rm, w);
          else {
            const auto access = writes_rm ? Access::Write : Access::Read;
            if (!mx_resolve(segment_linear(seg, mx_address(op, next), w, access), w, access, bus)) goto stop;
            rm_value = read_ram_span(bus, w);
          }
          const auto other = (op.kind == MxKind::AluRmImm || op.kind == MxKind::TestRmImm) ? op.imm
                                                                                             : get_reg(op.reg, w);
          if (unobserved) ++mx_stats_.flags_unobserved;
          ++mx_stats_.flag_writers;
          if (op.kind == MxKind::AluRegRm) {
            const auto a = get_reg(op.reg, w);
            const auto result = unobserved ? alu_value(operation, a, rm_value, w) : alu(operation, a, rm_value, w);
            if (operation != 7) put_reg(op.reg, w, result);
          } else {
            const auto result = unobserved ? alu_value(operation, rm_value, other, w) : alu(operation, rm_value, other, w);
            if (writes_rm) {
              if (!op.mem) put_reg(op.rm, w, result);
              else write_ram_word(bus, w, result);
            }
          }
          break;
        }
        case MxKind::AluAccImm: {
          ++mx_stats_.flag_writers;
          if (unobserved) ++mx_stats_.flags_unobserved;
          const auto result = unobserved ? alu_value(op.alu, get_reg(EAX, w), op.imm, w) : alu(op.alu, get_reg(EAX, w), op.imm, w);
          if (op.alu != 7) put_reg(EAX, w, result);
          break;
        }
        case MxKind::TestAccImm:
          ++mx_stats_.flag_writers;
          if (unobserved) ++mx_stats_.flags_unobserved;   // TEST only makes flags: nothing to do
          else (void)alu(4, get_reg(EAX, w), op.imm, w);
          break;
        case MxKind::IncDec: {
          std::uint64_t value, bus = 0;
          if (!op.mem) value = get_reg(op.rm, w);
          else {
            if (!mx_resolve(segment_linear(seg, mx_address(op, next), w, Access::Write), w, Access::Write, bus))
              goto stop;
            value = read_ram_span(bus, w);
          }
          ++mx_stats_.flag_writers;
          std::uint64_t result;
          if (unobserved) {
            ++mx_stats_.flags_unobserved;
            result = alu_value(op.group == 0 ? 0 : 5, value, 1, w);
          } else {
            const bool old_cf = flag(CF);
            result = alu(op.group == 0 ? 0 : 5, value, 1, w);
            set_flag(CF, old_cf);
          }
          if (!op.mem) put_reg(op.rm, w, result);
          else write_ram_word(bus, w, result);
          break;
        }
        case MxKind::Lea: put_reg(op.reg, w, mx_address(op, next)); break;
        case MxKind::Push:
        case MxKind::PushImm: {
          const auto value = op.kind == MxKind::Push ? regs[op.reg] : op.imm;
          const auto sp = regs[ESP] - 8;
          std::uint64_t bus;
          if (!mx_resolve(segment_linear(SS, sp, 8, Access::Write), 8, Access::Write, bus)) goto stop;
          write_ram_word(bus, 8, value);
          regs[ESP] = sp;
          break;
        }
        case MxKind::Pop: {
          const auto sp = regs[ESP];
          std::uint64_t bus;
          if (!mx_resolve(segment_linear(SS, sp, 8, Access::Read), 8, Access::Read, bus)) goto stop;
          const auto value = read_ram_span(bus, 8);
          regs[ESP] = sp + 8;
          regs[op.reg] = value;
          break;
        }
        case MxKind::Movsxd: {
          std::uint64_t value;
          if (!op.mem) value = get_reg(op.rm, 4);
          else {
            std::uint64_t bus;
            if (!mx_resolve(segment_linear(seg, mx_address(op, next), 4, Access::Read), 4, Access::Read, bus))
              goto stop;
            value = read_ram_span(bus, 4);
          }
          put_reg(op.reg, 8, std::uint64_t(signed_value(value, 4)));
          break;
        }
        case MxKind::MovExtend: {
          const unsigned source_width = (op.opcode & 1U) ? 2 : 1;
          std::uint64_t value;
          if (!op.mem) value = get_reg(op.rm, source_width);
          else {
            std::uint64_t bus;
            if (!mx_resolve(segment_linear(seg, mx_address(op, next), source_width, Access::Read), source_width,
                            Access::Read, bus)) goto stop;
            value = read_ram_span(bus, source_width);
          }
          put_reg(op.reg, w, (op.opcode & 8U) ? std::uint64_t(signed_value(value, source_width)) : value);
          break;
        }
        case MxKind::Cbw: put_reg(EAX, w, std::uint64_t(signed_value(get_reg(EAX, w / 2), w / 2))); break;
        case MxKind::Cwd: put_reg(EDX, w, (get_reg(EAX, w) & sign_bit(w)) ? mask(w) : 0); break;
        case MxKind::Imul:
        case MxKind::ImulImm: {
          std::uint64_t value;
          if (!op.mem) value = get_reg(op.rm, w);
          else {
            std::uint64_t bus;
            if (!mx_resolve(segment_linear(seg, mx_address(op, next), w, Access::Read), w, Access::Read, bus))
              goto stop;
            value = read_ram_span(bus, w);
          }
          if (op.kind == MxKind::Imul) multiply_signed(op.reg, get_reg(op.reg, w), value, w);
          else multiply_signed(op.reg, value, op.imm, w);
          break;
        }
        case MxKind::Cmov: {
          std::uint64_t value;
          if (!op.mem) value = get_reg(op.rm, w);
          else {
            std::uint64_t bus;
            if (!mx_resolve(segment_linear(seg, mx_address(op, next), w, Access::Read), w, Access::Read, bus))
              goto stop;
            value = read_ram_span(bus, w);
          }
          if (condition(op.alu)) put_reg(op.reg, w, value);
          else if (w == 4) put_reg(op.reg, w, get_reg(op.reg, w));
          break;
        }
        case MxKind::Setcc: {
          const std::uint64_t value = condition(op.alu) ? 1 : 0;
          if (!op.mem) { put_reg(op.rm, 1, value); break; }
          std::uint64_t bus;
          if (!mx_resolve(segment_linear(seg, mx_address(op, next), 1, Access::Write), 1, Access::Write, bus))
            goto stop;
          write_ram_word(bus, 1, value);
          break;
        }
        case MxKind::Shift:
        case MxKind::Group3: {
          // The interpreter's own SHL/SHR/SAR/ROL/ROR/RCL/RCR and NOT/NEG, on a resolved operand.
          ModRM m{op.reg, Operand{true, op.rm, DS, 0, false, false}, op.group};
          if (op.mem) {
            const auto offset = mx_address(op, next);
            const auto access = op.kind == MxKind::Group3 && op.group >= 4 ? Access::Read : Access::Write;
            std::uint64_t bus;
            if (!mx_resolve(segment_linear(seg, offset, w, access), w, access, bus)) goto stop;
            m.rm = Operand{false, 0, seg, offset, false, false};
          }
          if (op.kind == MxKind::Shift) shift(m, w, op.alu ? unsigned(regs[ECX] & 0xffU) : unsigned(op.imm));
          else group3(m, w);
          break;
        }
        case MxKind::BitTest: {
          // The interpreter's BT/BTS/BTR/BTC: CF only, register index addresses a bit string in RAM.
          const unsigned operation = op.alu;
          const auto index = op.opcode == 0x0fba ? op.imm : get_reg(op.reg, w);
          const unsigned bits = 8U * w, bit = unsigned(index & (bits - 1));
          const auto bit_mask = std::uint64_t{1} << bit;
          std::uint64_t value, bus = 0;
          if (!op.mem) value = get_reg(op.rm, w);
          else {
            auto offset = mx_address(op, next);
            if (op.opcode != 0x0fba) offset += std::uint64_t((signed_value(index, w) - bit) / std::int64_t(bits)) * w;
            const auto access = operation == 4 ? Access::Read : Access::Write;
            if (!mx_resolve(segment_linear(seg, offset, w, access), w, access, bus)) goto stop;
            value = read_ram_span(bus, w);
          }
          set_flag(CF, (value & bit_mask) != 0);
          if (operation != 4) {
            const auto result = operation == 5 ? value | bit_mask : operation == 6 ? value & ~bit_mask
                                                                                   : value ^ bit_mask;
            if (!op.mem) put_reg(op.rm, w, result);
            else write_ram_word(bus, w, result);
          }
          break;
        }
        case MxKind::BitScan: {
          std::uint64_t source;
          if (!op.mem) source = get_reg(op.rm, w);
          else {
            std::uint64_t bus;
            if (!mx_resolve(segment_linear(seg, mx_address(op, next), w, Access::Read), w, Access::Read, bus))
              goto stop;
            source = read_ram_span(bus, w);
          }
          set_flag(ZF, source == 0);
          if (source) put_reg(op.reg, w, op.opcode == 0x0fbc ? unsigned(__builtin_ctzll(source))
                                                              : 63U - unsigned(__builtin_clzll(source)));
          break;
        }
        case MxKind::ScalarOp: {
          if (op.mem) {
            // Up to 16 bytes, ordinary RAM in one page: the scalar's access can then not fault or reach a device.
            const auto offset = mx_address(op, next);
            const unsigned x = op.opcode & 0xff;
            const bool store = x == 0x11 || x == 0x29 || x == 0x7f || x == 0x7e || x == 0xd6;
            const auto access = store ? Access::Write : Access::Read;
            std::uint64_t bus;
            if (!mx_resolve(segment_linear(seg, offset, 16, access), 16, access, bus)) goto stop;
          }
          if (ram_lane_) { lane_xmm = xmm; lane_mxcsr = mxcsr; }
          if (!mx_scalar_op(here, next)) {
            if (cursor_ == here) goto stop;  // nothing ran
            // The scalar read a different length: the instruction retired, the plan ends after it.
            if (!ip_written_) eip = cursor_ & code_mask();
            eflags |= 2;
            ++instructions;
            ++retired;
            goto done;
          }
          if (ram_lane_ && tls_lane_violation) {
            regs = lane_regs; eflags = lane_flags; xmm = lane_xmm; mxcsr = lane_mxcsr;
            goto stop;
          }
          break;
        }
        case MxKind::Jcc:
          if (condition(op.alu)) {
            const auto target = next + op.imm;
            (void)segment_linear(CS, target, 1, Access::Execute);
            eip = target;
            mx_back_edge_ = target <= here;
          } else {
            eip = next;
          }
          ++instructions;
          ++retired;
          goto done;
        case MxKind::Jmp: {
          const auto target = next + op.imm;
          (void)segment_linear(CS, target, 1, Access::Execute);
          eip = target;
          mx_back_edge_ = target <= here;
          ++instructions;
          ++retired;
          goto done;
        }
        case MxKind::Call: {
          const auto target = next + op.imm;
          (void)segment_linear(CS, target, 1, Access::Execute);
          const auto sp = regs[ESP] - 8;
          std::uint64_t bus;
          if (!mx_resolve(segment_linear(SS, sp, 8, Access::Write), 8, Access::Write, bus)) goto stop;
          write_ram_word(bus, 8, next);
          regs[ESP] = sp;
          eip = target;
          last_relative_call_return_ip_ = next;
          // The same watchers as the scalar CALL: the Laplace codec (user) and the WIM reader (kernel).
          if (codec_enabled_ && cpl() == 3) laplace_codec_call(eip, next);
          else if (wim_source_ && codec_enabled_ && cpl() == 0) wim_call(eip, next);
          if ((here >> 63) && cpl() == 0)
            record_near_call({here, eip, next, regs[ESP], {regs[ECX], regs[EDX], regs[R8], regs[R9]}});
          ++instructions;
          ++retired;
          goto done;
        }
        case MxKind::Leave: {
          // RSP = RBP, then POP RBP (the scalar's order).
          const auto sp = regs[EBP];
          std::uint64_t bus;
          if (!mx_resolve(segment_linear(SS, sp, 8, Access::Read), 8, Access::Read, bus)) goto stop;
          const auto value = read_ram_span(bus, 8);
          regs[ESP] = sp + 8;
          regs[EBP] = value;
          break;
        }
        case MxKind::PushRm: {
          std::uint64_t value;
          if (!op.mem) value = regs[op.rm];
          else {
            std::uint64_t bus;
            if (!mx_resolve(segment_linear(seg, mx_address(op, next), 8, Access::Read), 8, Access::Read, bus))
              goto stop;
            value = read_ram_span(bus, 8);
          }
          const auto sp = regs[ESP] - 8;
          std::uint64_t bus;
          if (!mx_resolve(segment_linear(SS, sp, 8, Access::Write), 8, Access::Write, bus)) goto stop;
          write_ram_word(bus, 8, value);
          regs[ESP] = sp;
          break;
        }
        case MxKind::CallInd:
        case MxKind::JmpInd: {
          std::uint64_t target;
          if (!op.mem) target = regs[op.rm];
          else {
            std::uint64_t bus;
            if (!mx_resolve(segment_linear(seg, mx_address(op, next), 8, Access::Read), 8, Access::Read, bus))
              goto stop;
            target = read_ram_span(bus, 8);
          }
          (void)segment_linear(CS, target, 1, Access::Execute);
          if (op.kind == MxKind::CallInd) {
            const auto sp = regs[ESP] - 8;
            std::uint64_t bus;
            if (!mx_resolve(segment_linear(SS, sp, 8, Access::Write), 8, Access::Write, bus)) goto stop;
            write_ram_word(bus, 8, next);
            regs[ESP] = sp;
            eip = target;
            if (codec_enabled_ && cpl() == 3) laplace_codec_call(eip, next);
            else if (wim_source_ && codec_enabled_ && cpl() == 0) wim_call(eip, next);
            if ((here >> 63) && cpl() == 0)
              record_near_call({here, eip, next, regs[ESP], {regs[ECX], regs[EDX], regs[R8], regs[R9]}});
          } else {
            eip = target;
          }
          ++instructions;
          ++retired;
          goto done;
        }
        case MxKind::Ret: {
          const auto sp = regs[ESP];
          std::uint64_t bus;
          if (!mx_resolve(segment_linear(SS, sp, 8, Access::Read), 8, Access::Read, bus)) goto stop;
          const auto target = read_ram_span(bus, 8);
          (void)segment_linear(CS, target, 1, Access::Execute);
          regs[ESP] = sp + 8 + op.imm;
          eip = target;
          ++instructions;
          ++retired;
          goto done;
        }
      }
    } catch (const Trap&) {
      goto stop;  // nothing of this instruction was committed; the scalar delivers the fault
    } catch (const LaneEscalation&) {
      if (!ram_lane_) throw;
      regs = lane_regs;
      eflags = lane_flags;
      if (op.kind == MxKind::ScalarOp) { xmm = lane_xmm; mxcsr = lane_mxcsr; }
      goto stop;
    }
    if (fault) goto stop;
    eflags |= 2;
    eip = next;
    ++instructions;
    ++retired;
    continue;
  stop:
    eip = here;
    ++mx_stats_.stops;
    mx_stopped_ = true;
    break;
  }
done:
  rex_ = 0;
  mx_stats_.steps += retired;
  if (ram_lane_) mx_stats_.lane_steps += retired;
  if (retired) ++mx_stats_.blocks;
  return retired;
}

// One instruction through the scalar decoder and execute(), without the scalar step's frame:
// the plan already checked that its memory operand is ordinary RAM in one page.
inline bool Cpu::mx_scalar_op(std::uint64_t here, std::uint64_t next) {
  start_ip_ = here; start_cs_ = segments[CS]; cursor_ = here;
  instruction_bytes_.valid = false; fetch_window_count_ = 0;
  decoded_.clear(); opcode_ = 0;
  operand_override_ = address_override_ = lock_prefix_ = false; rex_ = 0;
  op32_ = true; addr32_ = false; repeat_ = 0; override_ = -1;
  ip_written_ = false; transaction_ = false;
  pending_simd_flags_ = 0;
  std::uint8_t op;
  for (;;) {
    op = fetch8();
    if (op >= 0x40 && op <= 0x4f) { rex_ = op; continue; }
    if (op == 0x66) { operand_override_ = true; rex_ = 0; continue; }
    if (op == 0x67) { address_override_ = true; rex_ = 0; continue; }
    if (op == 0xf2 || op == 0xf3) { repeat_ = op; rex_ = 0; continue; }
    if (op == 0x26) { override_ = ES; rex_ = 0; continue; }
    if (op == 0x2e) { override_ = CS; rex_ = 0; continue; }
    if (op == 0x36) { override_ = SS; rex_ = 0; continue; }
    if (op == 0x3e) { override_ = DS; rex_ = 0; continue; }
    if (op == 0x64) { override_ = FS; rex_ = 0; continue; }
    if (op == 0x65) { override_ = GS; rex_ = 0; continue; }
    opcode_ = op;
    break;
  }
  op32_ = true != operand_override_;
  addr32_ = address_override_;
  execute(op);
  if (fault) fail(fault->reason, fault->code);
  if (!ip_written_) eip = cursor_ & code_mask();
  return cursor_ == next && !ip_written_;
}
