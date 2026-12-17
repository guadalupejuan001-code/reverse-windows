// PROBE_ORACLE=path/to/oracle_child: every guest instruction that starts in
// 64-bit ring 3 (the first PROBE_ORACLE_PER_RIP times at each address) also
// runs on this host's processor, at the guest's own addresses and from the
// same registers and memory, single-stepped in a child process. Any other
// result is written to oracle.txt in the probe folder. Diagnosis only: the
// host must be x86-64 Linux; the guest runs about a thousand times slower.
#pragma once
#if defined(__x86_64__) && defined(__linux__) && !defined(__ANDROID__)
#include "oracle_shared.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

namespace probe_oracle {

class Native {
 public:
  oracle_shared* sh = nullptr;
  bool start(const std::string& child) {
    const int memfd = memfd_create("oracle", 0);
    if (memfd < 0 || ftruncate(memfd, sizeof(oracle_shared)) != 0) return false;
    void* p = mmap(nullptr, sizeof(oracle_shared), PROT_READ | PROT_WRITE, MAP_SHARED, memfd, 0);
    if (p == MAP_FAILED) return false;
    sh = static_cast<oracle_shared*>(p);
    int to_child[2], from_child[2];
    if (pipe(to_child) || pipe(from_child)) return false;
    pid_ = fork();
    if (pid_ == 0) {
      // Through fresh high descriptors first: the three may already sit on 3-5.
      const int shm = fcntl(memfd, F_DUPFD, 900), rq = fcntl(to_child[0], F_DUPFD, 900),
                rs = fcntl(from_child[1], F_DUPFD, 900);
      dup2(shm, ORACLE_SHM_FD); dup2(rq, ORACLE_REQ_FD); dup2(rs, ORACLE_RESP_FD);
      for (int fd = 6; fd < 1024; ++fd) close(fd);
      char* argv[] = {const_cast<char*>(child.c_str()), nullptr};
      char* envp[] = {nullptr};
      execve(child.c_str(), argv, envp);
      _exit(127);
    }
    close(memfd); close(to_child[0]); close(from_child[1]);
    req_ = to_child[1]; resp_ = from_child[0];
    char b;
    if (read(resp_, &b, 1) != 1 || sh->kind != ORACLE_READY) return false;
    return true;
  }
  bool call() {
    char b = 1;
    if (write(req_, &b, 1) != 1) return false;
    return read(resp_, &b, 1) == 1;
  }
 private:
  pid_t pid_ = -1;
  int req_ = -1, resp_ = -1;
};

class Checker {
 public:
  Checker(cosmic_pc::Cpu& cpu, const std::string& child, const std::string& log, unsigned per_rip)
      : cpu_(cpu), per_rip_(per_rip), log_(log) {
    ok_ = native_.start(child);
    log_ << "oracle " << (ok_ ? "ready" : "failed to start") << " per_rip=" << per_rip << std::endl;
  }
  bool ok() const { return ok_; }
  void before(cosmic_pc::Cpu& cpu) {
    pending_ = false;
    if (!ok_ || reported_ >= 60) return;
    const auto rip = cpu.eip;
    auto& count = seen_[rip];
    if (count >= per_rip_) return;
    ++count;
    std::uint8_t code[16]{};
    if (!read_linear(rip, code, 16) && !read_linear(rip, code, 4096 - unsigned(rip & 0xfff))) { ++skipped_; return; }
    if (!eligible(code)) { ++excluded_; return; }
    auto* sh = native_.sh;
    for (unsigned i = 0; i < 16; ++i) sh->gpr[i] = cpu.regs[i];
    sh->rip = rip; sh->rflags = cpu.eflags; sh->fs_base = cpu.fs_base; sh->gs_base = cpu.gs_base;
    fx_image(cpu, sh->fx);
    pages_.clear();
    add_page(rip & ~0xfffULL);
    if ((rip & 0xfff) > 4096 - 16) add_page((rip & ~0xfffULL) + 4096);
    for (unsigned round = 0; round < ORACLE_MAX_PAGES; ++round) {
      if (!send()) { ++skipped_; return; }
      if (sh->kind == ORACLE_NEED_PAGE) {
        const auto page = sh->fault_addr & ~0xfffULL;
        if (std::find(pages_.begin(), pages_.end(), page) != pages_.end() || !add_page(page)) {
          ++guest_absent_; return;  // the guest has no page there: the emulator must fault
        }
        continue;
      }
      if (sh->kind == ORACLE_CONFLICT) { ++conflicts_; return; }
      native_fault_ = sh->kind == ORACLE_SIGNAL;
      pending_ = true;
      std::memcpy(code_, code, 16);
      rip_ = rip;
      for (unsigned i = 0; i < 16; ++i) in_gpr_[i] = cpu.regs[i];
      in_flags_ = cpu.eflags;
      return;
    }
    ++skipped_;
  }
  void after(cosmic_pc::Cpu& cpu) {
    if (!pending_) return;
    pending_ = false;
    cpu.materialize_ether_flags();
    auto* sh = native_.sh;
    const bool emulator_left_user = !cpu.is_long_mode() || cpu.segments[cosmic_pc::Cpu::CS] != user_cs_(cpu) ||
                                    cpu.eip >= 0x800000000000ULL;
    if (native_fault_ || emulator_left_user) {
      if (native_fault_ && emulator_left_user) { ++both_faulted_; return; }
      if (emulator_left_user) { ++emulator_exception_; return; }  // demand paging, COW: not comparable
      report("native signal " + std::to_string(sh->signo) + " code " + std::to_string(sh->sicode) +
             " trap " + std::to_string(sh->trapno) + " but the emulator retired the instruction");
      return;
    }
    ++checked_;
    std::ostringstream d;
    d << std::hex;
    if (cpu.eip != sh->out_rip) d << " rip emu=" << cpu.eip << " cpu=" << sh->out_rip;
    static const char* names[16]{"rax","rcx","rdx","rbx","rsp","rbp","rsi","rdi","r8","r9","r10","r11","r12","r13","r14","r15"};
    for (unsigned i = 0; i < 16; ++i)
      if (cpu.regs[i] != sh->out_gpr[i])
        d << ' ' << names[i] << " emu=" << cpu.regs[i] << " cpu=" << sh->out_gpr[i] << " (in=" << in_gpr_[i] << ')';
    for (unsigned i = 0; i < 16; ++i)
      if (std::memcmp(cpu.xmm[i].data(), sh->out_fx + 160 + 16 * i, 16) != 0) {
        d << " xmm" << std::dec << i << std::hex << " emu=" << hex(cpu.xmm[i].data(), 16) << " cpu=" << hex(sh->out_fx + 160 + 16 * i, 16);
      }
    std::uint32_t native_mxcsr; std::memcpy(&native_mxcsr, sh->out_fx + 24, 4);
    if (cpu.mxcsr != native_mxcsr) d << " mxcsr emu=" << cpu.mxcsr << " cpu=" << native_mxcsr;
    for (std::size_t i = 0; i < pages_.size(); ++i) {
      std::uint8_t now[4096];
      if (!read_linear(pages_[i], now, 4096)) continue;
      for (unsigned b = 0; b < 4096; ++b)
        if (now[b] != sh->page_out[i][b]) {
          d << " mem@" << pages_[i] + b << " emu=" << hex(now + b, std::min(16U, 4096 - b))
            << " cpu=" << hex(sh->page_out[i] + b, std::min(16U, 4096 - b));
          break;
        }
    }
    const auto mask = 0xcd5ULL;
    const bool flags_differ = (cpu.eflags & mask) != (sh->out_rflags & mask);
    if (d.str().empty()) {
      if (flags_differ) {
        ++flags_only_;
        if (flags_reported_++ < 30) {
          std::ostringstream f;
          f << std::hex << " flags emu=" << (cpu.eflags & mask) << " cpu=" << (sh->out_rflags & mask) << " (in=" << (in_flags_ & mask) << ')';
          log_ << "FLAGS rip=" << std::hex << rip_ << " [" << hex(code_, 15) << "]" << f.str() << std::endl;
        }
      }
      return;
    }
    if (flags_differ) d << " flags emu=" << (cpu.eflags & mask) << " cpu=" << (sh->out_rflags & mask);
    report(d.str());
  }
  void summary(std::ostream& out) const {
    out << "[oracle] checked " << checked_ << ", mismatches " << reported_ << ", flags only " << flags_only_
        << ", excluded " << excluded_ << ", conflicts " << conflicts_ << ", guest pages absent " << guest_absent_
        << ", emulator exceptions " << emulator_exception_ << ", both faulted " << both_faulted_
        << ", skipped " << skipped_ << ", addresses " << seen_.size() << "\n";
  }
 private:
  static std::uint16_t user_cs_(const cosmic_pc::Cpu&) { return 0x33; }
  static std::string hex(const std::uint8_t* p, unsigned n) {
    std::ostringstream o; o << std::hex << std::setfill('0');
    for (unsigned i = 0; i < n; ++i) o << std::setw(2) << unsigned(p[i]);
    return o.str();
  }
  void report(const std::string& what) {
    ++reported_;
    log_ << "MISMATCH rip=" << std::hex << rip_ << " [" << hex(code_, 15) << "]" << what << std::dec << std::endl;
  }
  bool read_linear(std::uint64_t linear, std::uint8_t* out, unsigned bytes) {
    if (!bytes || bytes > 4096 - (linear & 0xfff)) return false;
    const auto physical = cpu_.firmware_ram_page(linear, bytes, false);
    if (!physical) return false;
    cpu_.memory.read_block(*physical, out, bytes);
    return true;
  }
  bool add_page(std::uint64_t page) {
    if (pages_.size() >= ORACLE_MAX_PAGES) return false;
    auto* sh = native_.sh;
    if (!read_linear(page, sh->page_in[pages_.size()], 4096)) return false;
    pages_.push_back(page);
    return true;
  }
  bool send() {
    auto* sh = native_.sh;
    sh->npages = unsigned(pages_.size());
    for (std::size_t i = 0; i < pages_.size(); ++i) sh->page_addr[i] = pages_[i];
    return native_.call();
  }
  static void fx_image(const cosmic_pc::Cpu& cpu, std::uint8_t* fx) {
    std::memset(fx, 0, 512);
    std::memcpy(fx + 0, &cpu.fpu_control, 2);
    std::memcpy(fx + 2, &cpu.fpu_status, 2);
    std::uint8_t abridged = 0;
    for (unsigned i = 0; i < 8; ++i) if (((cpu.fpu_tags >> (2 * i)) & 3U) != 3U) abridged |= std::uint8_t(1U << i);
    fx[4] = abridged;
    std::memcpy(fx + 24, &cpu.mxcsr, 4);
    const std::uint32_t mask = 0xffff; std::memcpy(fx + 28, &mask, 4);
    const unsigned top = (cpu.fpu_status >> 11) & 7U;
    for (unsigned i = 0; i < 8; ++i) std::memcpy(fx + 32 + 16 * i, cpu.x87[(top + i) & 7U].data(), 10);
    for (unsigned i = 0; i < 16; ++i) std::memcpy(fx + 160 + 16 * i, cpu.xmm[i].data(), 16);
  }
  // Instructions whose result is this host's own (CPUID, time, randomness),
  // that leave ring 3, change TF or segments, or repeat (string ops).
  static bool eligible(const std::uint8_t* c) {
    unsigned i = 0;
    bool rep = false;
    for (; i < 14; ++i) {
      const auto b = c[i];
      if (b == 0xf2 || b == 0xf3) { rep = true; continue; }
      if (b == 0x66 || b == 0x67 || b == 0xf0 || b == 0x2e || b == 0x36 || b == 0x3e || b == 0x26 ||
          b == 0x64 || b == 0x65 || (b >= 0x40 && b <= 0x4f)) continue;
      break;
    }
    const auto op = c[i];
    if (op == 0x0f) {
      const auto b2 = c[i + 1];
      switch (b2) {
        case 0x00: case 0x01: case 0x05: case 0x07: case 0x0b: case 0x34: case 0x35: case 0x31: case 0x33:
        case 0xa0: case 0xa1: case 0xa2: case 0xa8: case 0xa9: case 0x30: case 0x32: case 0x06: case 0x08:
        case 0x09: case 0x20: case 0x21: case 0x22: case 0x23:
          return false;
        case 0xae: {
          const auto m = c[i + 2]; const unsigned reg = (m >> 3) & 7;
          if ((m >> 6) == 3) return reg >= 5 && !rep;   // fences; F3 forms are RD/WRFSBASE
          return reg == 2 || reg == 3 || reg == 7;      // LDMXCSR, STMXCSR, CLFLUSH
        }
        case 0xc7: return ((c[i + 2] >> 6) != 3);       // CMPXCHG8B/16B; not RDRAND/RDSEED
        default: return true;
      }
    }
    switch (op) {
      case 0xcc: case 0xcd: case 0xce: case 0xcf: case 0xf1: case 0xf4: case 0x9c: case 0x9d:
      case 0x8c: case 0x8e: case 0xfa: case 0xfb: case 0x62: case 0xe4: case 0xe5: case 0xe6: case 0xe7:
      case 0xec: case 0xed: case 0xee: case 0xef: case 0x6c: case 0x6d: case 0x6e: case 0x6f:
      case 0x06: case 0x07: case 0x0e: case 0x16: case 0x17: case 0x1e: case 0x1f: case 0x27: case 0x2f:
      case 0x37: case 0x3f: case 0x60: case 0x61: case 0x9a: case 0xc8: case 0xd4: case 0xd5: case 0xd6:
      case 0xea:
        return false;
      case 0xa4: case 0xa5: case 0xa6: case 0xa7: case 0xaa: case 0xab: case 0xac: case 0xad: case 0xae: case 0xaf:
        return !rep;
      default: return true;
    }
  }
  cosmic_pc::Cpu& cpu_;
  Native native_;
  bool ok_ = false, pending_ = false, native_fault_ = false;
  unsigned per_rip_;
  std::ofstream log_;
  std::unordered_map<std::uint64_t, unsigned> seen_;
  std::vector<std::uint64_t> pages_;
  std::uint8_t code_[16]{};
  std::uint64_t rip_ = 0, in_gpr_[16]{}, in_flags_ = 0;
  std::uint64_t checked_ = 0, reported_ = 0, flags_only_ = 0, flags_reported_ = 0, excluded_ = 0, conflicts_ = 0;
  std::uint64_t guest_absent_ = 0, emulator_exception_ = 0, both_faulted_ = 0, skipped_ = 0;
};

}  // namespace probe_oracle
#endif
