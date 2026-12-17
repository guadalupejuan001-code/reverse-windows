#include "c06_motherboard.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

// Shared memory between vCPUs on the C06 board, as a multithreaded Windows
// process uses it: every processor increments a counter with LOCK XADD, a
// second one inside an XCHG spinlock with plain MOV/ADD/MOV (code the
// translator takes), a third with a LOCK CMPXCHG retry loop, and a counter of
// its own, on its own cache line, with a plain ADD to memory. Each processor
// does this kIterations times. Whatever the host does in between (worker
// threads, bus hand-over, translated rounds off the bus, Laplace), no update
// may be lost and no neighbour's line may be touched.
namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using reverse_windows::PcMotherboardC06;
using Mode = Cpu::LaplaceCycleMode;
constexpr auto kLapic = PcMotherboardC06::kLocalApic;
constexpr std::uint8_t kStartupVector = 8;
constexpr std::uint64_t kGdtPointer = 0x8100, kBspEntry = 0x7200, kWorker = 0x50000;
constexpr std::uint64_t kShared = 0x40000, kPerCpu = 0x41000, kDone = 0x42000;
constexpr std::uint32_t kIterations = 6000;
unsigned checks = 0;
void require(bool condition, const std::string& problem) {
  ++checks;
  if (!condition) throw std::runtime_error(problem);
}
void imm(std::vector<std::uint8_t>& p, std::uint64_t value, unsigned bytes) {
  for (unsigned i = 0; i < bytes; ++i) p.push_back(std::uint8_t(value >> (8 * i)));
}
void rel32(std::vector<std::uint8_t>& p, std::uint64_t at, std::uint64_t target) {
  imm(p, std::uint32_t(target - (at + p.size() + 4)), 4);
}

std::vector<std::uint8_t> worker_code() {
  std::vector<std::uint8_t> w;
  const auto here = [&] { return kWorker + w.size(); };
  w.push_back(0xb8);                      // mov eax, FEE00020h (zero-extended)
  imm(w, std::uint32_t(kLapic + 0x20), 4);
  w.insert(w.end(), {0x8b, 0x00,          // mov eax, [rax]: the LAPIC ID
                     0xc1, 0xe8, 0x18,    // shr eax, 24
                     0xc1, 0xe0, 0x06,    // shl eax, 6: one 64-byte line per processor
                     0x48, 0x8d, 0xb8});  // lea rdi, [rax + kPerCpu]
  imm(w, kPerCpu, 4);
  w.insert(w.end(), {0x48, 0x8d, 0xb0});  // lea rsi, [rax + kDone]
  imm(w, kDone, 4);
  w.push_back(0xbb);                      // mov ebx, kShared
  imm(w, kShared, 4);
  w.push_back(0xb9);                      // mov ecx, kIterations
  imm(w, kIterations, 4);
  const auto loop = here();
  w.insert(w.end(), {0xb8, 1, 0, 0, 0,               // mov eax, 1
                     0xf0, 0x48, 0x0f, 0xc1, 0x03});  // lock xadd [rbx], rax
  const auto acquire = here();
  w.insert(w.end(), {0xb8, 1, 0, 0, 0,               // mov eax, 1
                     0x87, 0x43, 0x08,               // xchg [rbx+8], eax
                     0x85, 0xc0,                     // test eax, eax
                     0x0f, 0x85});                   // jnz spin
  const auto spin_patch = w.size();
  imm(w, 0, 4);
  w.insert(w.end(), {0x48, 0x8b, 0x53, 0x10,         // mov rdx, [rbx+16]
                     0x48, 0x83, 0xc2, 0x01,         // add rdx, 1
                     0x48, 0x89, 0x53, 0x10,         // mov [rbx+16], rdx
                     0xc7, 0x43, 0x08, 0, 0, 0, 0}); // mov dword [rbx+8], 0
  const auto cas = here();
  w.insert(w.end(), {0x48, 0x8b, 0x43, 0x18,         // mov rax, [rbx+24]
                     0x48, 0x8d, 0x50, 0x01,         // lea rdx, [rax+1]
                     0xf0, 0x48, 0x0f, 0xb1, 0x53, 0x18,  // lock cmpxchg [rbx+24], rdx
                     0x0f, 0x85});                   // jnz cas
  rel32(w, kWorker, cas);
  w.insert(w.end(), {0x48, 0x83, 0x07, 0x01,         // add qword [rdi], 1
                     0xff, 0xc9,                     // dec ecx
                     0x0f, 0x85});                   // jnz loop
  rel32(w, kWorker, loop);
  w.insert(w.end(), {0xc7, 0x06, 1, 0, 0, 0});       // mov dword [rsi], 1
  const auto parked = here();
  w.push_back(0xf4);                                 // hlt
  w.push_back(0xe9);
  rel32(w, kWorker, parked);
  const auto spin = here();
  for (unsigned i = 0; i < 4; ++i) w[spin_patch + i] = std::uint8_t(std::uint32_t(spin - (kWorker + spin_patch + 4)) >> (8 * i));
  w.insert(w.end(), {0xf3, 0x90,                     // pause
                     0x8b, 0x43, 0x08,               // mov eax, [rbx+8]
                     0x85, 0xc0,                     // test eax, eax
                     0x0f, 0x85});                   // jnz spin
  rel32(w, kWorker, spin);
  w.push_back(0xe9);                                 // jmp acquire
  rel32(w, kWorker, acquire);
  return w;
}

void install(PcMachine& pc) {
  auto& cpu = pc.cpu;
  cpu.write64(0x2000 + 3 * 8, 0x6003);
  cpu.write64(0x6000 + ((kLapic >> 21) & 511) * 8, kLapic | 0x83);
  const auto worker = worker_code();
  cpu.memory.write_block(kWorker, worker.data(), worker.size());
  // BSP: INIT, deassert and SIPI to all but self, then the worker.
  std::vector<std::uint8_t> bsp{0xbb, 0x00, 0x00, 0xe0, 0xfe,
                                0xc7, 0x83, 0x00, 0x03, 0, 0, 0x00, 0xc5, 0x0c, 0x00,
                                0xc7, 0x83, 0x00, 0x03, 0, 0, 0x00, 0x85, 0x0c, 0x00,
                                0xc7, 0x83, 0x00, 0x03, 0, 0, kStartupVector, 0x06, 0x0c, 0x00,
                                0xe9};
  rel32(bsp, kBspEntry, kWorker);
  cpu.memory.write_block(kBspEntry, bsp.data(), bsp.size());
  // AP: real mode to long mode on the BSP's GDT and page tables, then the worker.
  constexpr std::uint64_t base = std::uint64_t(kStartupVector) << 12;
  std::vector<std::uint8_t> ap{0xfa, 0x31, 0xc0, 0x8e, 0xd8, 0x66, 0x0f, 0x01, 0x16};
  imm(ap, kGdtPointer, 2);
  ap.insert(ap.end(), {0x0f, 0x20, 0xc0, 0x0c, 0x01, 0x0f, 0x22, 0xc0, 0x66, 0xea});
  const auto protected_pointer = ap.size();
  imm(ap, 0, 4);
  imm(ap, 0x08, 2);
  const auto protected_entry = ap.size();
  ap.insert(ap.end(), {0x66, 0xb8, 0x10, 0x00, 0x8e, 0xd8, 0x8e, 0xc0, 0x8e, 0xd0,
                       0xb8, 0x20, 0, 0, 0, 0x0f, 0x22, 0xe0,
                       0xb8, 0x00, 0x10, 0, 0, 0x0f, 0x22, 0xd8,
                       0xb9, 0x80, 0, 0, 0xc0, 0x0f, 0x32,
                       0x0d, 0x00, 0x01, 0, 0, 0x0f, 0x30,
                       0x0f, 0x20, 0xc0, 0x0d, 0x00, 0x00, 0x01, 0x80, 0x0f, 0x22, 0xc0,
                       0xea});
  const auto long_pointer = ap.size();
  imm(ap, 0, 4);
  imm(ap, 0x18, 2);
  const auto long_entry = ap.size();
  ap.push_back(0xe9);
  {
    std::vector<std::uint8_t> jump;
    imm(jump, std::uint32_t(kWorker - (base + ap.size() + 4)), 4);
    ap.insert(ap.end(), jump.begin(), jump.end());
  }
  for (unsigned i = 0; i < 4; ++i) {
    ap[protected_pointer + i] = std::uint8_t((base + protected_entry) >> (8 * i));
    ap[long_pointer + i] = std::uint8_t((base + long_entry) >> (8 * i));
  }
  cpu.memory.write_block(base, ap.data(), ap.size());
  std::vector<std::uint8_t> pointer;
  imm(pointer, cpu.gdtr.limit, 2);
  imm(pointer, cpu.gdtr.base, 4);
  cpu.memory.write_block(kGdtPointer, pointer.data(), pointer.size());
  cpu.eip = kBspEntry;
  cpu.halted = false;
  cpu.eflags = 2;
  cpu.a20_enabled = true;
}

struct Session {
  PcMachine pc{4U << 20, 64U << 20};
  std::unique_ptr<PcMotherboardC06> board;
  unsigned processors;
  Session(unsigned cores, unsigned threads, Mode mode, bool threaded) : processors(cores * threads) {
    pc.boot_long_mode_demo();
    pc.run(4000);
    require(pc.cpu.is_long_mode() && pc.cpu.halted && !pc.cpu.fault, "long64 fixture");
    pc.enable_boot_acceleration();
    pc.cpu.enable_page_translation_cache();
    pc.cpu.enable_ether_arm64_blocks();
    install(pc);
    board.reset(new PcMotherboardC06(pc, nullptr, {}, 0, {}, nullptr, {cores, threads}));
    if (threaded) board->enable_threaded_smp(processors);
    board->set_laplace_cycle_mode(mode);
  }
  bool done() const {
    for (unsigned id = 0; id < processors; ++id)
      if (pc.cpu.read32(kDone + 64 * id) != 1) return false;
    return true;
  }
  void run_to_end(const std::string& name) {
    for (unsigned round = 0; round < 200000 && !done(); ++round) {
      board->run(8192);
      if (const auto* fault = board->faulted_cpu()) throw std::runtime_error(name + ": " + fault->fault->describe());
    }
    require(done(), name + ": the processors did not finish (started " +
                        std::to_string(board->processors_started()) + ")");
  }
  void verify(const std::string& name) const {
    const auto total = std::uint64_t(processors) * kIterations;
    const auto xadd = pc.cpu.read64(kShared), locked = pc.cpu.read64(kShared + 16),
               cas = pc.cpu.read64(kShared + 24);
    std::string per_cpu;
    bool own = true;
    for (unsigned id = 0; id < processors; ++id) {
      const auto mine = pc.cpu.read64(kPerCpu + 64 * id);
      per_cpu += " " + std::to_string(mine);
      own = own && mine == kIterations;
      for (unsigned word = 1; word < 8; ++word) own = own && pc.cpu.read64(kPerCpu + 64 * id + 8 * word) == 0;
    }
    require(xadd == total && locked == total && cas == total && pc.cpu.read32(kShared + 8) == 0 && own,
            name + ": lost or foreign updates: xadd=" + std::to_string(xadd) + " spinlock=" + std::to_string(locked) +
                " cmpxchg=" + std::to_string(cas) + " per_cpu=" + per_cpu + " expected " + std::to_string(total));
  }
};

void run_case(unsigned cores, unsigned threads, Mode mode, bool threaded) {
  const auto name = std::to_string(cores * threads) + " vCPU " + (threaded ? "threaded" : "serialized") +
                    (mode == Mode::Act ? " Laplace Act" : " Laplace Off");
  Session session(cores, threads, mode, threaded);
  session.run_to_end(name);
  session.verify(name);
  std::uint64_t translated = 0;
  for (unsigned id = 0; id < session.processors; ++id) translated += session.board->processor_steps(id);
  std::cout << "SMP_MEMORY_ORDER_CASE " << name << " steps=" << translated
            << " pause_yields=" << session.board->pause_yields() << "\n";
}
}  // namespace

int main() {
  try {
    for (const bool threaded : {false, true})
      for (const auto mode : {Mode::Off, Mode::Act}) {
        run_case(1, 2, mode, threaded);
        run_case(2, 2, mode, threaded);
      }
    std::cout << "SMP_MEMORY_ORDER_PASS {\"checks\":" << checks << ",\"arm64_blocks\":"
              << (Cpu::ether_arm64_host() ? "true" : "false") << "}\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "SMP_MEMORY_ORDER_FAIL " << e.what() << "\n";
    return 1;
  }
}
