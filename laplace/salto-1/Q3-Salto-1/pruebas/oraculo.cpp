// C++17. El oráculo genera operandos antes de emitir bytes. Interpreta cada
// instrucción escalar sin usar decodificador, ALU ni reglas de Mundo X.
// La prueba de horizontes enormes usa otra referencia, una matriz de 7 x 7.
#include "x86_quantum_carry.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <numeric>
#include <random>
#include <stdexcept>
#include <vector>

namespace {
namespace q = cosmic_pc::quantum_x86;
using Clock = std::chrono::steady_clock;
constexpr auto forever = Clock::time_point::max();
using U = std::uint64_t;
using B = std::uint8_t;
using Code = std::vector<B>;
using Regs = std::array<U,16>;
constexpr unsigned IMM = 16;
constexpr U seed = 0x58513373616c746fULL;
unsigned sample = 0, rejected = 0;
void check(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
U mask(unsigned w) { return w == 32 ? UINT32_MAX : UINT64_MAX; }

struct Op {
  unsigned fn, dst, src, width;
  int literal = 0;
  bool reversed = false;
};
using Body = std::vector<Op>;
void emit(Code& c, Op op) {
  const bool imm = op.src == IMM;
  const unsigned a = imm ? op.fn : op.reversed ? op.dst : op.src;
  const unsigned b = !imm && op.reversed ? op.src : op.dst;
  const unsigned rex = 0x40 | (op.width == 64 ? 8 : 0) | (a >= 8 ? 4 : 0) | (b >= 8);
  if (rex != 0x40) c.push_back(B(rex));
  c.push_back(imm ? B(0x83) : B(8 * op.fn + (op.reversed ? 3 : 1)));
  c.push_back(B(0xc0 | ((a & 7) << 3) | (b & 7)));
  if (imm) c.push_back(B(op.literal));
}
Code encode(const Body& body, unsigned ctr, unsigned width, bool cmp, bool long_jump) {
  Code c;
  for (auto op : body) emit(c,op);
  emit(c,{5,ctr,IMM,width,1});
  if (cmp) emit(c,{7,ctr,IMM,width,0});
  const unsigned size = unsigned(c.size()) + (long_jump ? 6 : 2);
  if (long_jump) c.insert(c.end(),{0x0f,0x85,B(0u-size),255,255,255});
  else c.insert(c.end(),{0x75,B(0u-size)});
  return c;
}
// Todas las operaciones se hacen a lo ancho de UNA instrucción. La bandera
// CF de entrada se envenena alternativamente para detectar dependencias.
U carries = 0, borrows = 0;
void interpret(Regs& r, const Body& body, unsigned ctr, unsigned width, unsigned rounds) {
  for (unsigned i = 0; i < rounds; ++i) {
    bool cf = (i & 1) != 0;
    for (auto op : body) {
      const U m = mask(op.width), a = r[op.dst] & m;
      const U b = (op.src == IMM ? U(op.literal) : r[op.src]) & m;
      const U cin = (op.fn == 2 || op.fn == 3) && cf;
      if (op.fn == 0 || op.fn == 2) {
        carries += cin;
        const U t = (a+b)&m;
        cf = (t < a) || (cin && t == m);
        r[op.dst] = (t+cin)&m;
      } else {
        check(op.fn == 5 || op.fn == 3, "operador del oráculo");
        borrows += cin;
        cf = (a < b) || (a == b && cin);
        r[op.dst] = (a-b-cin)&m;
      }
    }
    r[ctr] = (r[ctr]-1)&mask(width);
  }
}

void reject(const q::CarryLoop& loop, Regs r, unsigned grant,
            Clock::time_point deadline = forever) {
  const auto original = r;
  q::Stats s{};
  s.alu_calls = 13; s.carry_steps = 71; s.operations[5] = 17;
  s.salto_batches = 19; s.salto_steps = 23;
  std::array<unsigned char,sizeof(s)> image;
  std::memcpy(image.data(),&s,sizeof(s));
  check(loop.project(r,grant,deadline,s) == 0, "salto indebido");
  check(r == original && !std::memcmp(image.data(),&s,sizeof(s)), "rechazo con efectos");
  ++rejected;
}

void differential() {
  constexpr unsigned cases = 8192;
  std::mt19937_64 rnd(seed);
  constexpr U edges[] = {0,1,127,128,UINT64_MAX,UINT32_MAX,U(1)<<63,U(1)<<31,(U(1)<<32)+1};
  U steps = 0, extended = 0, immediate = 0, before = 0, after = 0, partial = 0;
  q::Stats stats{};
  for (sample = 0; sample < cases; ++sample) {
    const unsigned w = sample&1 ? 64 : 32, wc = sample&2 ? 64 : 32;
    const bool cmp = sample&4, long_jump = sample&8;
    const unsigned pairs = 1 + unsigned((sample/16)%6);
    const unsigned vars = 1 + unsigned(rnd()%pairs);
    std::array<unsigned,16> reg;
    std::iota(reg.begin(),reg.end(),0u);
    std::shuffle(reg.begin(),reg.end(),rnd);
    const unsigned ctr = reg[15];
    // El rango de cada fuente mutable es menor que el de su destino.
    // Se permuta el orden de las operaciones, incluidas escrituras repetidas.
    std::array<unsigned,6> order{};
    for (unsigned j = 0; j < pairs; ++j) order[j] = j<vars ? j : unsigned(rnd()%vars);
    std::shuffle(order.begin(),order.begin()+pairs,rnd);
    std::array<bool,6> written{};
    Body body;
    for (unsigned j = 0; j < pairs; ++j) {
      const unsigned d = order[j];
      const bool sub = rnd()&1, dep = d && rnd()%4;
      const unsigned src = dep ? unsigned(rnd()%d) : 0;
      if (dep) { if (written[src]) ++after; else ++before; }
      for (unsigned h = 0; h < 2; ++h) {
        const unsigned dst = reg[2*d+h];
        const unsigned from = dep ? reg[2*src+h] :
          rnd()&1 ? IMM : reg[2*vars + rnd()%(15-2*vars)];
        const int literal = int(rnd()%256)-128;
        const unsigned fn = h ? (sub?3u:2u) : (sub?5u:0u);
        body.push_back({fn,dst,from,w,literal,bool(rnd()&1)});
        extended += dst>=8 || (from!=IMM && from>=8);
        immediate += from==IMM;
      }
      written[d] = true;
    }
    const Code c = encode(body,ctr,wc,cmp,long_jump);
    const unsigned cost = 2*pairs+2+unsigned(cmp);
    q::CarryLoop loop;
    check(c.size()<=64 && loop.compile(c.data(),unsigned(c.size())) && loop.count()==cost,
          "decodificación de caso válido");
    Regs r;
    for (auto& x : r) x = rnd()&1 ? rnd() : edges[rnd()%9];
    const U count = sample%13 == 0 ? mask(wc) : 8 + rnd()%409;
    r[ctr] = count | (rnd()&~mask(wc));
    const unsigned limit = sample%17 == 0 ? 8 : 8+unsigned(rnd()%540);
    const unsigned grant = limit*cost+unsigned(rnd()%cost);
    const unsigned n = unsigned(std::min<U>(limit,count));
    partial += count > limit;
    if (sample%31 == 0) {
      reject(loop,r,8*cost-1);
      reject(loop,r,grant,Clock::now()-std::chrono::seconds(1));
      auto tmp = r;
      tmp[ctr] = 7 | (tmp[ctr]&~mask(wc)); reject(loop,tmp,grant);
      tmp[ctr] &= ~mask(wc); reject(loop,tmp,grant);
    }
    auto expected = r;
    interpret(expected,body,ctr,wc,n);
    const unsigned done = loop.project(r,grant,forever,stats);
    check(done == n && r == expected,"diferencia en registros, contador o vueltas");
    steps += U(n)*cost;
    check(stats.salto_steps == steps && stats.salto_batches == sample+1,
          "contabilidad de la proyección");
  }
  check(extended && immediate && carries && borrows && before && after && partial && partial<cases,
        "cobertura incompleta");
  std::cout << "SALTO_DIFFERENTIAL_PASS programs=" << cases << " projected_steps=" << steps
            << " partial_grants=" << partial << " extended_operands=" << extended
            << " immediate_operands=" << immediate << " carry_in=" << carries
            << " borrow_in=" << borrows << " source_not_yet_written=" << before
            << " source_already_written=" << after << " differences=0\n";
}

// Referencia de grandes horizontes. Seis enteros y un 1 homogéneo.
// Aritmética unsigned módulo 2^128. Truncar luego a 64 es exacto porque
// 2^64 divide a 2^128. No hay combinatorios ni diferencias finitas aquí.
using W = unsigned __int128;
using Matrix = std::array<std::array<W,7>,7>;
Matrix product(const Matrix& a, const Matrix& b) {
  Matrix c{};
  for (unsigned i=0;i<7;++i) for (unsigned j=0;j<7;++j)
    for (unsigned k=0;k<7;++k) c[i][j] += a[i][k]*b[k][j];
  return c;
}
void huge() {
  std::mt19937_64 rng(seed+1);
  q::Stats stats{};
  U steps = 0;
  for (sample=0;sample<24;++sample) {
    const unsigned w = sample&1 ? 32 : 64, wc = sample&2 ? 32 : 64;
    const bool cmp = sample&4;
    Regs r{};
    for (auto& x:r) x = rng();
    r[15] = UINT64_MAX;
    const auto pack = [&](unsigned d) {
      return (W(r[2*d+1]&mask(w))<<w) | (r[2*d]&mask(w));
    };
    Matrix trans{}, power{};
    for (unsigned i=0;i<=6;++i) trans[i][i]=power[i][i]=1;
    Body b;
    for (unsigned i=0;i<6;++i) {
      const unsigned j = sample<8 ? i : sample<16 ? 5-i : (i+3)%6;
      const bool sub = (rng()&1)!=0;
      const unsigned from = j ? j-1 : 6;
      for (unsigned h=0;h<2;++h)
        b.push_back({h ? (sub?3u:2u) : (sub?5u:0u),2*j+h,2*from+h,w});
      const W factor = (sub ? W(0)-1 : 1) * (j ? 1 : pack(6));
      for (unsigned col=0;col<7;++col) trans[j][col] += factor*trans[from][col];
    }
    const Code c = encode(b,15,wc,cmp,true);
    q::CarryLoop loop;
    check(loop.compile(c.data(),unsigned(c.size())) && loop.count()==14+unsigned(cmp),
          "cadena de grado seis");
    const unsigned grant = UINT32_MAX - 371*sample;
    const unsigned n = grant/loop.count();
    for (unsigned k=n;k;k>>=1) {
      if (k&1) power=product(power,trans);
      trans=product(trans,trans);
    }
    auto expected = r;
    for (unsigned i=0;i<6;++i) {
      W value=power[i][6];
      for (unsigned j=0;j<6;++j) value+=power[i][j]*pack(j);
      expected[2*i]=U(value)&mask(w);
      expected[2*i+1]=U(value>>w)&mask(w);
    }
    expected[15]=mask(wc)-n;
    check(loop.project(r,grant,forever,stats)==n && r==expected,
          "error de grado seis o desbordamiento de coeficientes");
    steps += U(n)*loop.count();
    check(stats.salto_steps==steps && stats.salto_batches==sample+1, "total a 64 bits");
  }
  std::cout << "SALTO_MATRIX_PASS programs=24 degree=6 projected_steps=" << steps
            << " differences=0\n";
}

void cycles() {
  // X += 2Y, luego Y += 2X. En esta cadena A-I = 2 * [[0,1],[1,2]].
  // La segunda matriz es invertible módulo 2. Si X = 2^(2w-j) e Y = 0,
  // la primera diferencia nula es exactamente la j, para el MISMO código.
  // Con j=7 se permite el grado 6. Con j=8 hay que volver a Q3.
  const unsigned previous = rejected;
  unsigned projected = 0;
  for (const unsigned w : {32u,64u}) {
    const Body b = {{0,0,2,w},{2,1,3,w},{0,0,2,w},{2,1,3,w},
                    {0,2,0,w},{2,3,1,w},{0,2,0,w},{2,3,1,w}};
    const Code c = encode(b,15,64,false,false);
    q::CarryLoop loop;
    check(loop.compile(c.data(),unsigned(c.size())),"ciclo de datos");
    for (const unsigned j : {1u,7u,8u,w}) {
      ++sample;
      Regs r{};
      r.fill(~mask(w));
      r[1] |= U(1)<<(w-j);
      r[15] = 256;
      auto expected = r;
      interpret(expected,b,15,64,j<=7 ? 256 : 255);
      q::Stats s{};
      if (j<=7) {
        check(loop.project(r,2560,forever,s)==256 && r==expected &&
              s.salto_max_degree==j-1 && s.salto_steps==2560,
              "ciclo con certificado válido");
        ++projected;
      } else {
        reject(loop,r,2560);
        check(loop.execute(r,2560,forever,s)==255 && r==expected &&
              !s.salto_steps && s.carry_steps==2550, "retorno a Q3 tras ciclo no resuelto");
      }
    }
  }
  std::cout << "SALTO_CYCLES_PASS projected=" << projected << " fallback=" << rejected-previous
            << " differences=0\n";
}

void guards() {
  const unsigned previous = rejected;
  // Cada cuerpo es decodificable por el ejecutor de acarreos. Eso no basta
  // para justificar un salto. Ningún rechazo puede publicar trabajo parcial.
  const Body valid = {{0,0,4,64},{2,1,5,64},{5,2,0,64},{3,3,1,64}};
  Regs r{};
  for (unsigned i=0;i<16;++i) r[i]=(U(i)+17)*0x739a48bdef123451ULL;
  r[15]=1000;
  auto invalid = [&](Body b) {
    ++sample;
    const auto c=encode(b,15,64,false,false);
    q::CarryLoop loop;
    check(loop.compile(c.data(),unsigned(c.size())),"rechazo inesperado del decodificador Q3");
    reject(loop,r,6000);
  };
  auto b=valid; b[1].dst=0; invalid(b);                    // misma mitad dos veces
  b=valid; b[2].dst=1; invalid(b);                         // destinos parcialmente solapados
  b=valid; b[2].dst=1; b[3].dst=0; invalid(b);             // pareja invertida
  b=valid; b[2].src=1; b[3].src=0; invalid(b);             // fuente invertida
  b=valid; b[3].src=6; invalid(b);                         // solo la mitad baja es mutable
  b=valid; b[0].src=2; invalid(b);                         // alias oculto por escritura posterior
  b=valid; b[3].src=IMM; invalid(b);                       // fuente mutable e inmediato
  b=valid; b[1].width=32; invalid(b);                      // ancho mixto en una pareja
  b=valid; b[2].width=b[3].width=32; invalid(b);           // anchos distintos entre parejas
  b=valid; b[1].fn=3; invalid(b);                          // ADD seguido de SBB
  b=valid; b[2].fn=6; invalid(b);                          // XOR seguido de SBB
  b=valid; b.pop_back(); invalid(b);                       // operación huérfana
  q::CarryLoop loop;
  auto c=encode(valid,15,64,false,false);
  check(loop.compile(c.data(),unsigned(c.size())), "caso base");
  c.back()=0xff;                                           // destino de salto incorrecto
  check(!loop.compile(c.data(),unsigned(c.size())) && !loop.count(),"plan antiguo activo");
  reject(loop,r,6000);
  std::cout << "SALTO_GUARDS_PASS domain_and_stale=" << rejected-previous
            << " deadline_or_short=" << previous << " published_changes=0\n";
}
} // namespace

int main() try {
  differential(); huge(); guards(); cycles();
  return 0;
} catch (const std::exception& e) {
  std::cerr << "SALTO_FAIL seed=" << seed << " sample=" << sample << " " << e.what() << '\n';
  return 1;
}
