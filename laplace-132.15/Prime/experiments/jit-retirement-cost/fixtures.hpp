#pragma once
#include "pc-android/native/pc_machine.hpp"
#include <array>
#include <stdexcept>
#include <vector>

namespace jit_cost {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
constexpr unsigned sites = 96;
constexpr std::uint64_t code = 0x20000, data = 0x90000, stack = 0x81000;
struct Workload {
  const char* name;
  std::vector<std::uint8_t> bytes;
  unsigned steps;
  bool single_native_block;
};
const Workload registers{
    "registers", {0x48,0x83,0xc0,1, 0x48,0x31,0xc3, 0x49,0x89,0xda,
                  0x48,0x8d,0x7f,8, 0x48,0x85,0xc0, 0x75,2, 0xf4}, 6, true};
const Workload read_write{
    "memory", {0x48,0x8b,0x06, 0x48,0x03,0xc3, 0x48,0x31,0xc8,
               0x48,0x89,0x06, 0x48,0x39,0xd8, 0x75,2, 0xf4}, 6, true};
// Each of CALL and RET retires in the interpreter with translation enabled.
const Workload boundaries{"call_ret", {0xe8,2,0,0,0, 0xf4,0xf4, 0xc3,0xf4}, 2, false};

inline void check(bool passed, const char* reason) {
  if (!passed) throw std::runtime_error(reason);
}
} // namespace jit_cost
