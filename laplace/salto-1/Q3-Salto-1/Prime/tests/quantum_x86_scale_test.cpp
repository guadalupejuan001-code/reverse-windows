#include "x86_quantum_alu.hpp"
#include <mundo_x/compact_core.hpp>
#include <mundo_x/ether_seed_page.hpp>
#include <mundo_x/state/rule.hpp>
#include <array>
#include <cstdint>
#include <iostream>
#include <random>
#include <stdexcept>
#include <vector>

namespace {
namespace qx = cosmic_pc::quantum_x86;
using U = std::uint64_t;
using Byte = std::uint8_t;
using Rule = mundo_x::state::Rule;
void check(bool ok, const char* reason) {
  if (!ok) throw std::runtime_error(reason);
}

// Compare the complete signed Pauli generator matrix without eliminating it.
// For a path graph, row i is +/- Z_(i-1) X_i Z_(i+1), dropping absent sites.
void compare_tableau() {
  constexpr unsigned n=12288, words=n/64;
  qx::Register<words> reg;
  check(reg.begin(n), "joint register initialization");
  mundo_x::CompactCore core(n);
  for (unsigned i=0;i<n;++i) core.hadamard(i);
  for (unsigned i=1;i<n;++i) core.controlled_z(i-1,i);
  std::mt19937_64 random(0x58434c5553544552ULL);
  for (unsigned w=0;w<words;++w) {
    const U x=random() | (U{1}<<63) | 1, z=random();
    reg.x(w,x);
    reg.z(w,z);
    for (unsigned k=0;k<64;++k) {
      if ((x>>k)&1) core.pauli_x(w*64+k);
      if ((z>>k)&1) core.pauli_z(w*64+k);
    }
  }
  for (unsigned i=0;i<n;++i) {
    const auto g=core.generator_packed(i);
    const unsigned sign=(reg.observe(i/64)>>(i%64))&1;
    check(g.phase==2*sign, "signed generator disagrees with graph register");
    for (unsigned w=0;w<words;++w) {
      const auto at=[w](unsigned q) -> U { return q/64==w ? U{1}<<(q%64) : 0; };
      const U z=(i ? at(i-1) : 0) | (i+1<n ? at(i+1) : 0);
      check(g.x[w]==at(i) && g.z[w]==z, "generator support outside graph");
    }
  }
  std::cout << "QUANTUM_TABLEAU_PASS qubits=" << n << " generators_checked=" << n
            << " sign_payload_bytes=" << n/8 << " tableau_payload_bytes=" << core.state_bytes()
            << " differences=0\n";
}

// A classical bit-at-a-time check of each sign against its two controls.
// The register, masks and oracle are separate allocations.
void compare_packed() {
  constexpr unsigned words=16384,n=64*words;
  qx::Register<words> reg;
  check(reg.begin(n), "wide register initialization");
  std::mt19937_64 random(0x4d58434f4e45ULL);
  std::vector<U> x(words), z(words);
  for (unsigned w=0;w<words;++w) {
    x[w]=random() | ((w&1) ? U{1} : U{1}<<63);
    z[w]=random();
    reg.z(w,z[w]);
    reg.x(w,x[w]);
  }
  const auto bit=[](const std::vector<U>& a,unsigned i) { return (a[i/64]>>(i%64))&1; };
  U set=0;
  for (unsigned w=0;w<words;++w) {
    const U value=reg.observe(w);
    for (unsigned k=0;k<64;++k) {
      const unsigned i=64*w+k;
      U expected=bit(z,i);
      if (i) expected^=bit(x,i-1);
      if (i+1<n) expected^=bit(x,i+1);
      check(((value>>k)&1)==expected,"wide graph sign mismatch");
      set+=expected;
    }
  }
  std::cout << "QUANTUM_PACKED_PASS qubits=" << n << " bits_checked=" << n
            << " sign_payload_bytes=" << n/8 << " register_object_bytes=" << sizeof(reg)
            << " observed_ones=" << set << " differences=0\n";
}

// Treat 64 GiB as a symbolic byte domain. Only the distinct sample ranges
// below are read. The seed and correction rules are not dense allocations.
void compare_field() {
  constexpr U bytes=U{64}<<30, n=8*bytes, seed=0x584554484552ULL, start=13;
  constexpr std::array<Byte,7> pattern{{0x81,0x7e,0x32,0xd9,0x00,0xaa,0xb4}};
  constexpr U boundary=U{1}<<32;
  constexpr U sites[]={0,7,8,63,64,8*4096-1,8*4096,8*boundary-1,8*boundary,
                       n/2-1,n/2,n-65,n-64,n-1};
  const auto source=Rule::seed(seed,start,bytes);
  qx::Field field(source);
  check(field.qubits()==n,"wrong symbolic range");
  for (U site:sites) field.x(site);
  field.z(Rule::pattern(pattern.data(),pattern.size(),bytes));
  const auto before=field.decoded();
  bool refused=false;
  try {field.x(n);} catch(const std::out_of_range&) {refused=true;}
  check(refused && before.same(field.decoded()),"invalid X changed field");
  constexpr U slice=4096;
  std::array<Byte,slice> original{}, actual{}, delta{};
  U verified=0, windows=0;
  const auto sample=[&](U pos) {
    check(source.read(pos,original.data(),slice) && field.decoded().read(pos,actual.data(),slice),
          "failed to project field");
    delta.fill(0);
    for (U site:sites) {
      const auto toggle=[&](U q) {
        if (q/8>=pos && q/8<pos+slice) delta[q/8-pos]^=Byte(1u<<(q%8));
      };
      if (site) toggle(site-1);
      if (site+1<n) toggle(site+1);
    }
    for (U k=0;k<slice;++k) {
      const U p=start+pos+k;
      const Byte expected=Byte(mundo_x::ether_seed_word_v1(seed,p/8)>>(8*(p%8)));
      check(original[k]==expected,"source changed");
      check(actual[k]==Byte(expected ^ delta[k] ^ pattern[(pos+k)%pattern.size()]),
            "field projection mismatch");
    }
    verified+=slice;
    ++windows;
  };
  sample(0);
  sample(slice);
  sample(boundary-9);
  sample(bytes/2-11);
  sample(bytes-slice);
  // One unaligned interior range per stratum. The five samples above are
  // at stratum boundaries, far from these independent interior windows.
  constexpr U strata=512, stride=bytes/strata;
  std::mt19937_64 random(0x534545444d58ULL);
  for (U i=0;i<strata;++i) sample(i*stride + 3*slice + random()%(stride-6*slice));
  std::cout << "QUANTUM_FIELD_PASS logical_bytes=" << bytes
            << " symbolic_sites=" << field.qubits() << " sample_windows=" << windows
            << " verified_bytes=" << verified << " metadata_bytes=" << field.decoded().metadata_bytes()
            << " differences=0\n";
}
} // namespace

int main() {
  try {
    compare_tableau();
    compare_packed();
    compare_field();
    std::cout << "QUANTUM_X86_SCALE_PASS\n";
    return 0;
  } catch(const std::exception& e) {
    std::cerr << "QUANTUM_X86_SCALE_FAIL " << e.what() << '\n';
    return 1;
  }
}
