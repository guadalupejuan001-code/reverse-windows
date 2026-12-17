// Generate operands first, then independently encode and interpret them.
// No x86-Cpu decoder, ALU, or arithmetic helpers are used by the oracle.
#include "x86_quantum_carry.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <random>
#include <stdexcept>
#include <vector>

namespace {
namespace q = cosmic_pc::quantum_x86;
namespace ret = cosmic_pc::retirement;
using U = std::uint64_t;
using Wide = __int128;
using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;
using Regs = std::array<U,16>;
using Clock = std::chrono::steady_clock;
constexpr auto unlimited = Clock::time_point::max();
constexpr unsigned programs = 8192;
unsigned sample = 0;

void check(bool ok, const char* why) {
  if (!ok) throw std::runtime_error(why);
}
struct Instruction {
  unsigned op, dst, src, bits;
  int literal;
  bool immediate, reversed;
};
U mask(unsigned bits) { return bits == 64 ? UINT64_MAX : UINT32_MAX; }
void encode(Bytes& bytes, const Instruction& in) {
  const unsigned r = in.immediate ? in.op : in.reversed ? in.dst : in.src;
  const unsigned m = (in.immediate || !in.reversed) ? in.dst : in.src;
  const unsigned rex = 0x40 | (in.bits == 64 ? 8 : 0) | (r >= 8 ? 4 : 0) | (m >= 8);
  if (rex != 0x40) bytes.push_back(Byte(rex));
  bytes.push_back(in.immediate ? 0x83 : Byte(in.op*8 + (in.reversed ? 3 : 1)));
  bytes.push_back(Byte(0xc0 + (r%8)*8 + m%8));
  if (in.immediate) bytes.push_back(Byte(in.literal));
}
void branch(Bytes& bytes, bool near) {
  const unsigned n = unsigned(bytes.size()) + (near ? 6 : 2);
  if (near) bytes.insert(bytes.end(), {0x0f,0x85,Byte(0u-n),0xff,0xff,0xff});
  else bytes.insert(bytes.end(), {0x75,Byte(0u-n)});
}
void reference(Regs& r, const Instruction& in, bool& cf) {
  const U m = mask(in.bits);
  const Wide a = r[in.dst] & m;
  const Wide b = (in.immediate ? U(in.literal) : r[in.src]) & m;
  Wide value = 0;
  switch (in.op) {
    case 0: value = a+b; break;
    case 1: value = a|b; break;
    case 2: value = a+b+cf; break;
    case 3: value = a-b-cf; break;
    case 4: value = a&b; break;
    case 5: case 7: value = a-b; break;
    case 6: value = a^b; break;
    default: throw std::runtime_error("bad test op");
  }
  cf = value < 0 || value > Wide(m);
  if (in.op != 7) r[in.dst] = U(value)&m;
}
struct Ledger {
  ret::Counts counts{};
  void note(ret::Family f, unsigned n) { counts[unsigned(f)] += n; }
};
bool same(const q::Stats& a, const q::Stats& b) {
  return a.operations==b.operations && a.alu_calls==b.alu_calls && a.fallbacks==b.fallbacks &&
      a.alu_input_sites==b.alu_input_sites && a.phase_flips==b.phase_flips &&
      a.graphs==b.graphs && a.peak_qubits==b.peak_qubits && a.peak_sign_bytes==b.peak_sign_bytes &&
      a.loop_steps==b.loop_steps && a.loop_batches==b.loop_batches && a.simd==b.simd &&
      a.joint_graphs==b.joint_graphs && a.qrams==b.qrams && a.peak_rule_qubits==b.peak_rule_qubits &&
      a.carry_batches==b.carry_batches && a.carry_steps==b.carry_steps && a.carry_data==b.carry_data;
}
void unchanged(const q::CarryLoop& loop, Regs r, unsigned budget, Clock::time_point when) {
  const auto saved = r;
  q::Stats stats;
  stats.graphs=5; stats.alu_calls=7; stats.operations[3]=7; stats.carry_steps=13;
  const auto before = stats;
  check(!loop.execute(r,budget,when,stats) && saved==r && same(before,stats),
        "rejected or timed out batch published work");
}

void valid() {
  std::mt19937_64 random(0x5838364341525259ULL);
  std::array<std::array<unsigned,8>,2> coverage{};
  q::Stats stats;
  U steps=0, data=0, extended=0, immediates=0, split=0, carry_reads=0;
  for (sample=0; sample<programs; ++sample) {
    const unsigned ctr = (sample/8)%16;
    const unsigned bits = sample&1 ? 32 : 64;
    const bool cmp = sample&2, near = sample&4;
    const unsigned n = 2 + random()%11;
    const auto reg = [&] { const unsigned v=random()%15; return v+(v>=ctr); };
    std::vector<Instruction> body;
    Bytes code;
    unsigned logical=0;
    for (unsigned i=0;i<n;++i) {
      unsigned op=random()%8;
      if (!i && (op==2 || op==3)) op=7;
      if (i==1) op=2+unsigned(random()%2);
      Instruction in{op, reg(), reg(), random()&1 ? 64u : 32u,
                     int(random()%256)-128, random()%3==0, bool(random()&1)};
      logical += op==1 || op==4 || op==6;
      extended += in.dst>=8 || (!in.immediate && in.src>=8);
      immediates += in.immediate;
      ++coverage[in.bits==64][op];
      body.push_back(in);
      encode(code,in);
    }
    encode(code,{5,ctr,0,bits,1,true,false});
    if (cmp) encode(code,{7,ctr,0,bits,0,true,false});
    branch(code,near);
    q::CarryLoop loop;
    const unsigned count=n+2+unsigned(cmp);
    check(code.size()<=64 && loop.compile(code.data(),unsigned(code.size())) &&
          loop.count()==count, "valid code rejected");
    Regs r{};
    constexpr U edges[]={0,1,UINT64_MAX,UINT32_MAX,U(1)<<63,U(1)<<31,(U(1)<<32)+1};
    for (auto& x:r) x=random()&1 ? random() : edges[random()%7];
    const U iters = (sample%11==0) ? mask(bits) : 8+random()%143;
    r[ctr]=iters|(random()&~mask(bits));
    const unsigned allowed=8+random()%171;
    const unsigned budget=count*allowed+random()%count;
    const auto expected=unsigned(std::min<U>(iters,allowed))-1;
    split+=iters>allowed;
    if (!(sample%32)) {
      unchanged(loop,r,8*count-1,unlimited);
      unchanged(loop,r,budget,Clock::now()-std::chrono::seconds(1));
      auto tiny=r; tiny[ctr]=7; unchanged(loop,tiny,budget,unlimited);
      tiny[ctr]=0; unchanged(loop,tiny,budget,unlimited);
    }
    auto ref=r;
    auto operations=stats.operations;
    for(unsigned j=0;j<expected;++j) {
      // The first gate must overwrite CF, even when it starts high.
      bool carry=bool(j&1);
      for(const auto& in:body) {
        carry_reads+=carry && (in.op==2 || in.op==3);
        reference(ref,in,carry);
        ++operations[in.op];
      }
      ref[ctr]=(ref[ctr]-1)&mask(bits);
    }
    const unsigned done=loop.execute(r,budget,unlimited,stats);
    check(done==expected && r==ref, "wide arithmetic, counter or register mismatch");
    steps+=U(done)*count;
    data+=U(done)*n;
    check(stats.operations==operations && stats.carry_steps==steps && stats.carry_data==data &&
          stats.alu_calls==data && stats.carry_batches==sample+1 && !stats.fallbacks && !stats.loop_steps,
          "incorrect simulated or skipped steps");
    Ledger ledger;
    loop.account(ledger,done);
    ret::Counts expected_counts{};
    expected_counts[unsigned(ret::Family::Control)]=done;
    expected_counts[unsigned(ret::Family::Logic)]=logical*done;
    expected_counts[unsigned(ret::Family::Arithmetic)]=(n-logical+1+unsigned(cmp))*done;
    check(ledger.counts==expected_counts,"family accounting");
  }
  for (const auto& width:coverage) for (auto n:width) check(n,"missing op/width pair");
  check(extended && immediates && carry_reads && split && split<programs,"missing coverage");
  std::cout<<"CARRY_DIFFERENTIAL_PASS programs="<<programs<<" widths_ops=16 steps="<<steps
           <<" data="<<data<<" extended="<<extended<<" immediates="<<immediates
           <<" carry_inputs_one="<<carry_reads<<" partial_grants="<<split<<" differences=0\n";
}

void invalid() {
  // ADD EAX,EDX; ADC EBX,EAX; SUB ECX,1; CMP ECX,0; JNZ.
  Bytes model{0x01,0xd0,0x11,0xc3,0x83,0xe9,1,0x83,0xf9,0};
  branch(model,false);
  Regs state{}; state.fill(0x101);
  q::CarryLoop loop;
  unsigned refused=0;
  const auto reject=[&](const Bytes& malformed) {
    check(loop.compile(model.data(),unsigned(model.size())),"valid fixture");
    check(!loop.compile(malformed.data(),unsigned(malformed.size())) && !loop.count(),
          "invalid code accepted or stale decoder");
    unchanged(loop,state,4096,unlimited);
    ++refused;
  };
  for (unsigned i=0;i<model.size();++i) reject(Bytes(model.begin(),model.begin()+i));
  const std::array<std::pair<unsigned,Byte>,13> changes{{
      {0,0x11},{0,0x19}, // CF live at entry
      {0,0x00},{1,0x10}, // byte operation, memory operand
      {1,0xc8},{1,0xd1}, // reads and writes ECX
      {2,0x01},{5,0xc1},{6,2}, // no carry, increment, bad stride
      {8,0xfa},{9,1}, // comparison on EDX or nonzero comparison
      {10,0x74},{11,0xff}}}; // wrong condition or target
  for(auto [offset,value]:changes) {
    auto bad=model; bad[offset]=value; reject(bad);
  }
  auto bad=model; bad.insert(bad.begin()+7,0x48); bad.back()=Byte(0u-bad.size());
  reject(bad); // Wrong counter width on CMP.
  bad.assign(model.begin(),model.end()-2); branch(bad,true);
  bad.back()=0; reject(bad);
  reject(Bytes(65,0));
  check(loop.compile(model.data(),unsigned(model.size())),"deadline fixture");
  // Even with a large remaining horizon, a short host deadline must leave
  // the previously published state and counters unchanged.
  state[1]=UINT32_MAX;
  unchanged(loop,state,UINT32_MAX,Clock::now()+std::chrono::milliseconds(1));
  std::cout<<"CARRY_GUARDS_PASS invalid="<<refused
           <<" short_or_zero=768 expired=256 timed_large=1 published_changes=0\n";
}
} // namespace

int main() try {
  valid();
  invalid();
  std::cout<<"QUANTUM_X86_CARRY_PASS\n";
  return 0;
} catch (const std::exception& e) {
  std::cerr<<"QUANTUM_X86_CARRY_FAIL index="<<sample<<" "<<e.what()<<'\n';
  return 1;
}
