#pragma once

#include "pc_machine.hpp"
#include "rsa_probe/vectors.hpp"
#include "rsa_probe/public_transition.hpp"
#include <array>
#include <memory>
#include <sstream>
#include <string>

namespace reverse_windows::laplace_probe {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using cosmic_pc::StepResult;
using Bytes = std::array<std::uint8_t, 16>;
constexpr unsigned entry = 0xa000;

inline void require(bool passed, const char* why) {
  if (!passed) throw std::runtime_error(why);
}

inline void initialize_guest(PcMachine& machine) {
  machine.run(4000);
  auto& c = machine.cpu;
  require(c.halted && c.is_long_mode() && !c.fault, "inicio x64");
  c.halted = false;
  c.use_windows_x64_profile();
  c.enable_page_translation_cache();
  // The isolated sample uses the portable guest dispatcher on every phone.
  // The normal boot keeps its configured translated blocks and its own counters.
  c.enable_ether_arm64_blocks(false);
  c.set_law_composer(true);
  c.set_evolution_law(true);
  c.cr4 |= 0x200;
}

inline std::unique_ptr<PcMachine> guest() {
  auto machine = std::make_unique<PcMachine>();
  machine->boot_long_mode_demo();
  initialize_guest(*machine);
  return machine;
}

// A retired guest instruction, with its actual decode, SIMD state and operand reads.
inline void instruction(Cpu& c, std::initializer_list<std::uint8_t> bytes) {
  c.memory.write_block(entry, bytes.begin(), bytes.size());
  c.eip = entry;
  const auto retired = c.instructions;
  require(c.step() == StepResult::Executed && !c.fault && c.instructions == retired + 1 &&
          c.eip == entry + bytes.size(), "retiro x64");
}

inline Bytes words(std::uint64_t low, std::uint64_t high) {
  Bytes bytes{};
  for (unsigned i = 0; i < 8; ++i) {
    bytes[i] = std::uint8_t(low >> (i * 8));
    bytes[8 + i] = std::uint8_t(high >> (i * 8));
  }
  return bytes;
}

inline std::uint64_t aes() {
  auto m = guest();
  auto& c = m->cpu;
  const auto state = words(0x7766554433221100ULL, 0xffeeddccbbaa9988ULL);
  const auto key = words(0x319bf2ee78c6115aULL, 0xfd2c981d400afe33ULL);
  // Known answers from the native AES-NI oracle used by Mundo X.
  const Bytes answers[] = {
      words(0xc46a70689ffb0796ULL, 0x6b93a60abba91085ULL),
      words(0x4760951aa1206839ULL, 0x5ea673cfb436f89eULL),
      words(0xf2b31cf56e6aed39ULL, 0x171f1a56b5993ff7ULL),
      words(0x59a283ccb9c6f687ULL, 0x4d6d617ee33cf03bULL),
      words(0xcf0211687aa4d808ULL, 0x9bff613a3d9e13a4ULL),
      words(0x28c7147ac7148928ULL, 0xa45471b5547146a4ULL)};
  for (unsigned i = 0; i < 6; ++i) {
    c.xmm[1] = state; c.xmm[2] = key;
    if (i == 5) instruction(c, {0x66,0x0f,0x3a,0xdf,0xca,0xf3});
    else instruction(c, {0x66,0x0f,0x38,std::uint8_t(0xdb + i),0xca});
    require(c.xmm[1] == answers[i] && c.xmm[2] == key, "vector AES-NI");
  }
  return 6;
}

inline std::uint64_t sha_instructions() {
  auto m = guest();
  auto& c = m->cpu;
  const auto left = words(0x11223344f0e1d2c3ULL, 0xdeadbeef55aa7711ULL);
  c.xmm[2] = words(0xffffffff01020304ULL, 0x1020304077889900ULL);
  c.xmm[0] = words(0x2718281831415926ULL, 0x12345678abcdef01ULL);
  c.xmm[1] = left;
  instruction(c, {0x0f,0x3a,0xcc,0xca,0x02});
  require(c.xmm[1] == words(0xc7de2cde31a58f96ULL,0xfd05f8ab66fe9f5aULL), "vector SHA1RNDS4");
  c.xmm[1] = left;
  instruction(c, {0x0f,0x38,0xcb,0xca});
  require(c.xmm[1] == words(0xbe569c2778cfa5fdULL,0x8e413d1e8097747dULL), "vector SHA256RNDS2");
  return 2;
}

inline std::uint64_t sha_block() {
  using namespace cosmic_pc::sha256_loop;
  const State initial{0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
  const State abc{0xba7816bf,0x8f01cfea,0x414140de,0x5dae2223,0xb00361a3,0x96177a9c,0xb410ff61,0xf20015ad};
  std::array<std::uint8_t, 64> block{'a','b','c',0x80};
  block.back() = 24;
  Schedule schedule;
  auto digest = native_compressor()(initial, block.data(), sha256_constants, schedule);
  for (unsigned i = 0; i < digest.size(); ++i) digest[i] += initial[i];
  require(digest == abc, "SHA-256 de abc");
  return 1;
}

inline std::uint64_t polynomial() {
  auto m = guest();
  auto& c = m->cpu;
  const auto a = words(UINT64_MAX, 1ULL << 63);
  c.xmm[2] = words(3, 1ULL << 63);
  const Bytes expected[] = {words(1,1), words(1ULL<<63,1), words(1ULL<<63,(1ULL<<63)-1), words(0,1ULL<<62)};
  for (unsigned i = 0; i < 4; ++i) {
    c.xmm[1] = a;
    instruction(c, {0x66,0x0f,0x3a,0x44,0xca,std::uint8_t((i & 1) | ((i & 2) << 3))});
    require(c.xmm[1] == expected[i], "producto GF(2)");
  }
  return 4;
}

inline std::uint64_t multiprecision() {
  auto m = guest();
  auto& c = m->cpu;
  c.regs[Cpu::EDX] = UINT64_MAX;
  c.regs[Cpu::ECX] = 3;
  instruction(c, {0xc4,0xe2,0xfb,0xf6,0xd9}); // MULX rbx, rax, rcx
  require(c.regs[Cpu::EBX] == 2 && c.regs[Cpu::EAX] == UINT64_MAX - 2, "producto de 128 bits");
  c.eflags = 2 | Cpu::OF;
  instruction(c, {0x66,0x48,0x0f,0x38,0xf6,0xc1}); // ADCX rax, rcx
  require(c.regs[Cpu::EAX] == 0 && c.flag(Cpu::CF) && c.flag(Cpu::OF), "cadena CF");
  instruction(c, {0xf3,0x48,0x0f,0x38,0xf6,0xd9}); // ADOX rbx, rcx
  require(c.regs[Cpu::EBX] == 6 && c.flag(Cpu::CF) && !c.flag(Cpu::OF), "cadena OF");
  return 3;
}

inline std::uint64_t laplace_row() {
  using namespace mundo_x::crypto_detail;
  std::array<std::uint32_t, 32> a{}, modulus{};
  for (unsigned i = 0; i < a.size(); ++i) {
    a[i] = 0x10203040U * (i + 1);
    modulus[i] = 0xfedcba98U - i;
  }
  auto expected = a;
  const auto chains = mulsub32_row(expected.data(), modulus.data(), a.size(), 0xfffffffb, {7,1});
  const auto result = mundo_x::laplace::resolve_mulsub32(a.data(), modulus.data(), a.size(), 0xfffffffb, {7,1});
  require(a == expected && chains.carry == result.chains.carry && chains.borrow == result.chains.borrow,
          "fila multiprecision");
  return a.size();
}

// AES xtime. Compile a guest loop through the ordinary machine dispatcher.
// Both integer forms of doubling must compose in the binary domain.
inline std::uint64_t xtime(bool multiply) {
  constexpr unsigned rounds = 4099;
  std::vector<std::uint8_t> code{0x89,0xc2, 0xc1,0xe2,24, 0xc1,0xfa,31, 0x83,0xe2,0x1b};
  if (multiply) code.insert(code.end(), {0x6b,0xc0,2}); // imul eax,eax,2
  else code.insert(code.end(), {0x01,0xc0});             // add eax,eax
  code.insert(code.end(), {0x25,0xff,0,0,0, 0x31,0xd0, 0xff,0xc9, 0x75});
  code.push_back(std::uint8_t(0 - (code.size() + 1)));
  code.push_back(0xf4);
  auto fast = guest(), scalar = guest();
  for (auto* machine : {fast.get(), scalar.get()}) {
    auto& c = machine->cpu;
    c.memory.write_block(entry, code.data(), code.size());
    c.eip = entry; c.eflags = 2;
    c.regs[Cpu::ECX] = rounds; c.regs[Cpu::EAX] = 0x83;
  }
  fast->enable_boot_acceleration();
  fast->run(rounds * 9 + 1);
  for (unsigned i = 0; i < rounds * 9 + 1 && !scalar->cpu.halted; ++i) scalar->cpu.step();
  auto& a = fast->cpu;
  const auto& b = scalar->cpu;
  std::uint8_t answer = 0x83;
  for (unsigned i = 0; i < rounds; ++i)
    answer = std::uint8_t((answer << 1) ^ ((answer & 0x80) ? 0x1b : 0));
  require(a.halted && b.halted && !a.fault && !b.fault && a.regs == b.regs && a.eip == b.eip &&
          a.eflags == b.eflags && a.instructions == b.instructions && a.regs[Cpu::EAX] == answer, "estado x64 / xtime");
  require(a.evolution_stats().composed_steps > 0 &&
          a.evolution_stats().binary_doubling_steps == a.evolution_stats().composed_steps &&
          b.evolution_stats().binary_doubling_steps == 0, "el compositor no resolvio el ciclo");
  return a.evolution_stats().composed_steps;
}

inline std::uint64_t memory_region(bool copy) {
  constexpr unsigned count = 4099, source = 0x30000, target = 0x50000;
  auto machine = guest();
  auto& c = machine->cpu;
  c.regs[Cpu::ESI] = source; c.regs[Cpu::EDI] = target; c.regs[Cpu::ECX] = count;
  c.regs[Cpu::EAX] = 0x33221100; c.regs[Cpu::EBX] = 0x77665544;
  for (unsigned i = 0; i < count; ++i) c.write64(source + i*8, i * 0x11223344556677ULL);
  c.write8(target - 1, 0x91); c.write8(target + count*8, 0xb5);
  std::vector<std::uint8_t> code;
  if (copy) code = {0x8b,0x06, 0x8b,0x5e,4, 0x48,0x83,0xc6,8};
  code.insert(code.end(), {0x89,0x07, 0x89,0x5f,4, 0x48,0x83,0xc7,8, 0x48,0xff,0xc9, 0x75});
  code.push_back(std::uint8_t(0 - (code.size() + 1))); code.push_back(0xf4);
  c.memory.write_block(entry, code.data(), code.size());
  c.eip = entry;
  machine->enable_boot_acceleration();
  machine->run(count * (copy ? 8 : 5) + 1);
  require(c.halted && !c.fault && c.regs[Cpu::EDI] == target + count*8 && c.regs[Cpu::ECX] == 0, "fin de region");
  require(c.read8(target - 1) == 0x91 && c.read8(target + count*8) == 0xb5, "limites de region");
  for (unsigned i = 0; i < count; ++i)
    require(c.read64(target + i*8) == (copy ? i * 0x11223344556677ULL : 0x7766554433221100ULL), "contenido QRAM");
  const auto& stats = c.evolution_stats();
  const auto bytes = copy ? stats.memory_copy_bytes : stats.memory_fill_bytes;
  require(bytes > 0 && bytes <= count*8 && stats.memory_batches > 0, "region sin ley");
  return bytes;
}

struct RsaResult {
    unsigned accepted = 0, rejected = 0;
    mundo_x::laplace::PublicPower65537::Orders orders{};
    unsigned powers = 0, reused = 0, identities = 0, host_products = 0;
    std::uint64_t power_steps = 0, conversion_steps = 0;
    std::uint64_t rows = 0, limbs = 0, retired = 0, joint_rows = 0;
    std::uint64_t products = 0, corrections = 0, sub_ends = 0, short_grants = 0, entries = 0;
    std::uint64_t product_limbs = 0, correction_limbs = 0, accelerated = 0;
};

inline RsaResult rsa_verify_suite() {
    using namespace rsa_vectors;
    constexpr unsigned code = 0x10000, message_at = 0x22000, signature_at = 0x23000,
                       modulus_at = 0x24000, stack_top = 0x60000;
    using Op=cosmic_pc::IsolatedPowerTransition;
    const auto& image=Op::program;
    Op::Power session;
    RsaResult result;
    auto machine=guest();
    // Keep the allocation and mounted demo only. Each new public job gets
    // a full architectural, memory and device reset, then an x64 bootstrap.
    // Only the explicitly isolated arithmetic cache survives outside the VM.
    const auto check = [&](const auto& input, const auto& signature_bytes, unsigned signature_length,
                           bool expected, bool enters_rsa) {
        if (result.accepted || result.rejected) {
            machine->enable_boot_acceleration(false);
            machine->reset();
            initialize_guest(*machine);
        }
        auto& c = machine->cpu;
        require(!c.ci_mulsub32_stats().piece_steps && !c.ci_mulsub32_stats().hits &&
                !c.ci_mulsub32_stats().conversion_steps() && !c.ci_mulsub32_stats().word_steps(),
                "per-job counters");
        c.memory.write_block(code, image, sizeof(image));
        if (!input.empty()) c.memory.write_block(message_at, input.data(), input.size());
        c.memory.write_block(signature_at, signature_bytes.data(), signature_bytes.size());
        c.memory.write_block(modulus_at, modulus.data(), modulus.size());
        c.eip = code;
        c.regs[Cpu::ESP] = stack_top;
        c.regs[Cpu::EDI] = message_at;
        c.regs[Cpu::ESI] = input.size();
        c.regs[Cpu::EDX] = signature_at;
        c.regs[Cpu::ECX] = signature_length;
        c.regs[Cpu::R8] = modulus_at;
        machine->enable_boot_acceleration();
        const auto before = c.instructions;
        const auto receipt=Op::run(*machine,session);
        const bool full=receipt.steps!=0;
        result.powers += full;
        result.reused += receipt.path==Op::Path::Reused;
        result.identities += receipt.path==Op::Path::Identity;
        result.host_products += receipt.modular_products;
        const auto& k=receipt.orders;
        if (full && receipt.path!=Op::Path::Reused) {
            require(k.squares+k.products+k.identities+k.shared_squares==17, "Incomplete director");
            require(receipt.modular_products==k.squares+k.products, "Invalid native counter");
        }
        result.orders.squares+=k.squares;
        result.orders.products+=k.products;
        result.orders.identities+=k.identities;
        result.orders.shared_squares+=k.shared_squares;
        result.orders.reductions+=k.reductions;
        result.orders.subtractions+=k.subtractions;
        result.orders.corrections+=k.corrections;
        result.power_steps += receipt.steps;
        require(c.halted && !c.fault && c.eip == code + 6, "RSA workload did not return");
        require(c.regs[Cpu::EAX] == unsigned(expected), "RSA verification verdict");
        const auto& stats = c.ci_mulsub32_stats();
        if (full)
            require(enters_rsa && !stats.hits && !stats.word_steps(), "RSA duplicate retirement");
        require(stats.joint.ops == 0 && stats.joint.tiles == 0, "RSA dispatched to InfiniteCore");
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        if (Cpu::kCiMulSub32HookCompiled) {
            require(full==enters_rsa, "Incomplete RSA transition");
            require(receipt.steps + stats.steps + stats.piece_steps + stats.word_steps() +
                    stats.conversion_steps() <= c.instructions - before, "RSA double count");
        }
#endif
        result.conversion_steps += stats.conversion_steps();
        result.products += stats.products;
        result.product_limbs += stats.product_limbs;
        result.corrections += stats.corrections;
        result.correction_limbs += stats.correction_limbs;
        result.sub_ends += stats.row_ends;
        result.entries += stats.entry_hits;
        result.short_grants += stats.short_grants;
        result.accelerated += receipt.steps + stats.conversion_steps() + stats.word_steps() + stats.laplace_limbs * cosmic_pc::ci_mulsub32::steps_per_limb;
        result.rows += stats.laplace_rows;
        result.limbs += stats.laplace_limbs;
        result.joint_rows += stats.joint.ops;
        result.retired += c.instructions - before;
        if (expected) ++result.accepted;
        else ++result.rejected;
    };
    check(message, signature, signature.size(), true, true);
    check(std::array<std::uint8_t, 0>{}, empty_signature, empty_signature.size(), true, true);
    auto changed_message = message;
    changed_message.back() ^= 1;
    check(changed_message, signature, signature.size(), false, true);
    auto changed_signature = signature;
    changed_signature.back() ^= 1;
    check(message, changed_signature, changed_signature.size(), false, true);
    check(message, bad_padding, bad_padding.size(), false, true);
    check(message, bad_oid, bad_oid.size(), false, true);
    check(message, signature, signature.size() - 1, false, false);
    check(message, modulus, modulus.size(), false, false);
    return result;
}

struct Case { const char* id; std::uint64_t (*run)(); };
inline std::string report() {
  const Case cases[] = {{"aes",aes},{"sha_ni",sha_instructions},{"sha256_block",sha_block},
    {"pclmul",polynomial},{"mulx_adx",multiprecision},{"laplace_mulsub32",laplace_row},
    {"xtime_add",[] { return xtime(false); }},{"xtime_imul",[] { return xtime(true); }},
    {"region_fill",[] { return memory_region(false); }},{"region_copy",[] { return memory_region(true); }}};
  std::ostringstream out;
  out << R"({"schema":"laplace-crypto-probe-v2","scope":"isolated","cases":[)";
  unsigned passed = 0;
  for (const auto& item : cases) {
    if (&item != cases) out << ',';
    out << "{\"id\":\"" << item.id << '"';
    try {
      const auto units = item.run();
      out << ",\"ok\":true,\"units\":" << units;
      ++passed;
    } catch (const std::runtime_error&) {
      out << ",\"ok\":false";
    }
    out << '}';
  }
  out << R"(,{"id":"rsa2048_pkcs1_sha256")";
  try {
    const auto rsa = rsa_verify_suite();
    out << R"(,"ok":true,"units":)" << rsa.accepted + rsa.rejected
        << R"(,"accepted":)" << rsa.accepted << R"(,"rejected":)" << rsa.rejected
        << R"(,"whole_powers":)" << rsa.powers << R"(,"power_reuses":)" << rsa.reused
        << R"(,"power_identities":)" << rsa.identities << R"(,"host_modular_products":)" << rsa.host_products
        << R"(,"conversion_steps":)" << rsa.conversion_steps
        << R"(,"power_steps":)" << rsa.power_steps
        << R"(,"isolated_native_orders":{"squares":)" << rsa.orders.squares
        << R"(,"products":)" << rsa.orders.products
        << R"(,"identities":)" << rsa.orders.identities
        << R"(,"shared_squares":)" << rsa.orders.shared_squares
        << R"(,"reductions":)" << rsa.orders.reductions
        << R"(,"subtractions":)" << rsa.orders.subtractions
        << R"(,"corrections":)" << rsa.orders.corrections << '}'
        << R"(,"laplace_rows":)" << rsa.rows << R"(,"laplace_limbs":)" << rsa.limbs
        << R"(,"laplace_product_batches":)" << rsa.products << R"(,"product_limbs":)" << rsa.product_limbs
        << R"(,"laplace_correction_batches":)" << rsa.corrections << R"(,"correction_limbs":)" << rsa.correction_limbs
        << R"(,"laplace_reduction_ends":)" << rsa.sub_ends
        << R"(,"laplace_entries":)" << rsa.entries << R"(,"laplace_short_grants":)" << rsa.short_grants
        << R"(,"laplace_arithmetic_steps":)" << rsa.accelerated
        << R"(,"joint_rows":)" << rsa.joint_rows
        << R"(,"guest_steps":)" << rsa.retired;
    ++passed;
  } catch (const std::runtime_error&) {
    out << R"(,"ok":false)";
  }
  out << "}],\"passed\":" << passed << ",\"total\":" << (std::size(cases) + 1) << '}';
  return out.str();
}
} // namespace reverse_windows::laplace_probe
