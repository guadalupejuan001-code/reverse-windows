#pragma once
#include <array>
#include <cstdint>

namespace cosmic_pc::retirement {
enum class Family : unsigned { Arithmetic, Logic, Bits, Registers, X87, Simd, Control, Stack, Flags, Strings, Crypto, Privilege, Atomic, Modes, Unknown, Cache, Size };
constexpr unsigned size = unsigned(Family::Size);
using Counts = std::array<std::uint64_t,size>;
inline constexpr std::array<const char*,size> ids{"CPU-01","CPU-02","CPU-03","CPU-04","CPU-05","CPU-06","CPU-07","CPU-08","CPU-09","CPU-10","CPU-11","CPU-12","CPU-13","CPU-14","sin_clasificar","MEM-05"};
inline constexpr std::array<const char*,size> labels{"Aritmética","Lógica","Bits","Registros","x87","SIMD","Control","Pila","Banderas","Cadenas","Cripto","Privilegio","Atómicas","Modos","Sin código CPU","Coherencia de caché"};

// Exactly one observed ordinary-dispatch outcome per successful scalar retirement
// in a family the translator can read. A family can contain unsupported forms.
enum class ScalarFallback : std::uint8_t {
  NoOrdinaryAttempt, HostUnavailable, DispatchState, InsufficientGrant, FetchBoundary,
  FetchGuard, UnreadForm, DispatchBoundary, RejectedSuffix, SingleInstruction,
  BlockOverGrant, DataGuard, Invalidated, SpeculativeException, ChangedEvidence, CanonicalLawTail, Count
};
inline constexpr std::array<const char*, unsigned(ScalarFallback::Count)> scalar_fallback_names{
    "sin_intento_ordinario_observado", "host_sin_jit_arm64", "despacho_no_habilitado",
    "concesion_menor_de_dos", "limite_de_lectura_de_codigo", "codigo_fuera_de_ram",
    "forma_inicial_no_decodificada", "frontera_explicita_de_despacho", "prefijo_rechazado_por_sufijo",
    "bloque_de_una_instruccion", "bloque_excede_concesion", "guarda_de_datos",
    "invalidacion_impidio_retiro", "excepcion_especulativa", "evidencia_de_codigo_insuficiente",
    "vuelta_final_escalar_de_ley"};
inline constexpr std::array<Family,5> scalar_probe_families{
    Family::Arithmetic, Family::Logic, Family::Bits, Family::Registers, Family::Control};
constexpr unsigned scalar_probe_row(Family family) noexcept {
  if (unsigned(family) <= unsigned(Family::Registers)) return unsigned(family);
  return family == Family::Control ? 4 : scalar_probe_families.size();
}
struct ScalarFallbackTotals {
  std::array<std::array<std::uint64_t, scalar_fallback_names.size()>, scalar_probe_families.size()> by_family{};
  void add(const ScalarFallbackTotals& other) noexcept {
    for (unsigned row = 0; row < by_family.size(); ++row)
      for (unsigned i = 0; i < by_family[row].size(); ++i)
        by_family[row][i] += other.by_family[row][i];
  }
};

constexpr Family alu(unsigned group) noexcept {
  return group==1 || group==4 || group==6 ? Family::Logic : Family::Arithmetic;
}
// Called only for a successful retirement. Prefixes have already been consumed.
// A missing discriminator (256) is also used to inspect historical coarse bins.
constexpr Family classify(unsigned op,unsigned second=256,unsigned third=256,unsigned fourth=256,
                          bool locked=false,unsigned repeat=0,bool long_mode=true) noexcept {
  using F=Family;
  if (locked) return F::Atomic;
  if (op==0x0f) {
    const auto b=second;
    if (b==0x38) {
      if (third==256) return F::Unknown;
      if ((third>=0xc8 && third<=0xcd) || (third>=0xdb && third<=0xdf)) return F::Crypto;
      if (third==0xf6) return F::Arithmetic; // ADCX / ADOX
      if (third==0xf0 || third==0xf1) return repeat==0xf2 ? F::Bits : F::Registers;
      return F::Simd; // remaining successfully retired map-38 handlers are SSE
    }
    if (b==0x3a) {
      if (third==256) return F::Unknown;
      if (third==0x44 || third==0xcc || third==0xdf) return F::Crypto;
      return F::Simd;
    }
    if (b==0x0d || b==0x18) {
      if (third >= 0xc0) return F::Unknown; // includes the missing ModRM sentinel
      const auto group = (third >> 3) & 7;
      if ((b == 0x0d && group == 1) || (b == 0x18 && group <= 3)) return F::Cache;
      return F::Unknown;
    }
    if (b==0xb0 || b==0xb1 || b==0xc0 || b==0xc1) return F::Atomic;
    if (b==0xc7) return third==256 ? F::Unknown :
        ((third>>3&7)==1 && third<0xc0 ? F::Atomic : F::Unknown);
    if (b==0xae) {
      if (third==256) return F::Unknown;
      const unsigned group=(third>>3)&7;
      if (third>=0xc0 && group>=5) return F::Atomic;
      if (third<0xc0 && group<=3) return F::Simd;
      if (third < 0xc0 && group == 7) return F::Cache; // CLFLUSH
      return F::Unknown;
    }
    if ((b>=0x40&&b<=0x4f)||(b>=0x80&&b<=0x9f)) return F::Control;
    if (b==0xa0||b==0xa1||b==0xa8||b==0xa9) return F::Stack;
    if (b==0xa3||b==0xa4||b==0xa5||b==0xab||b==0xac||b==0xad||b==0xb3||
        b==0xb8||b==0xba||b==0xbb||b==0xbc||b==0xbd||(b>=0xc8&&b<=0xcf)) return F::Bits;
    if (b==0xaf) return F::Arithmetic;
    if (b==0xb2||b==0xb4||b==0xb5) return F::Modes;
    // The current CPU treats these exact F3 landing pads as NOPs, like
    // 0F 1F. Do not infer a form when the prefix or ModRM is missing.
    if (b==0x1e && repeat==0xf3 && (third==0xfa || third==0xfb)) return F::Registers;
    if (b==0xb6||b==0xb7||b==0xbe||b==0xbf||b==0xc3||b==0x1f) return F::Registers;
    if ((b<=0x09 && b!=0x04) || (b>=0x20&&b<=0x23)||(b>=0x30&&b<=0x35)||b==0xa2||b==0xaa) return F::Privilege;
    if ((b>=0x10&&b<=0x17)||(b>=0x28&&b<=0x2f)||(b>=0x50&&b<=0x77)||(b>=0x7c&&b<=0x7f)||
        b==0xc2||(b>=0xc4&&b<=0xc6)||(b>=0xd0&&b<=0xfe)) return F::Simd;
    return F::Unknown;
  }
  if (op<0x40 && (op&7)<6) return alu(op>>3);
  if (op>=0x40&&op<=0x4f) return F::Arithmetic;
  if ((op>=0x50&&op<=0x61)||op==0x68||op==0x6a||op==0x8f||
      op==0xc8||op==0xc9||op==0x9c||op==0x9d||op==0x06||op==0x07||
      op==0x0e||op==0x16||op==0x17||op==0x1e||op==0x1f) return F::Stack;
  if (op>=0x80&&op<=0x83) return second==256 ? F::Unknown : alu((second>>3)&7);
  if (op==0x84||op==0x85||op==0xa8||op==0xa9) return F::Logic;
  if (op==0x86||op==0x87) return F::Atomic;
  if (op==0x8c||op==0x8e) return F::Modes;
  if (op==0x63) return long_mode ? F::Registers : F::Privilege;
  if ((op>=0x88&&op<=0x8d)||(op>=0x90&&op<=0x99)||
      (op>=0xa0&&op<=0xa3)||(op>=0xb0&&op<=0xbf)||op==0xc6||op==0xc7||op==0xd7) return F::Registers;
  if (op==0x69||op==0x6b||op==0xfe||op==0x27||op==0x2f||op==0x37||op==0x3f||
      op==0xd4||op==0xd5) return F::Arithmetic;
  if (op==0xf6||op==0xf7) return second==256 ? F::Unknown :
      ((second>>3&7)<=2 ? F::Logic : F::Arithmetic);
  if (op==0xff) {
    if (second==256) return F::Unknown;
    const auto group=second>>3&7;
    return group<2 ? F::Arithmetic : group<6 ? F::Control : group==6 ? F::Stack : F::Unknown;
  }
  if ((op>=0x70&&op<=0x7f)||(op>=0xe0&&op<=0xe3)||(op>=0xe8&&op<=0xeb)||
      op==0xc2||op==0xc3||op==0xca||op==0xcb||op==0x9a) return F::Control;
  if (op==0x9e||op==0x9f||op==0xf5||op==0xf8||op==0xf9||op==0xfc||op==0xfd) return F::Flags;
  if ((op>=0x6c&&op<=0x6f)||(op>=0xe4&&op<=0xe7)||(op>=0xec&&op<=0xef)||
      (op>=0xcc&&op<=0xcf)||op==0xf4||op==0xfa||op==0xfb) return F::Privilege;
  if ((op>=0xa4&&op<=0xa7)||(op>=0xaa&&op<=0xaf)) return F::Strings;
  if (op==0xc0||op==0xc1||(op>=0xd0&&op<=0xd3)) return F::Bits;
  if (op==0x9b||(op>=0xd8&&op<=0xdf)) return F::X87;
  if (op==0xc4||op==0xc5) {
    if (second!=256&&!long_mode&&second<0xc0) return F::Modes;
    if (op==0xc4 && (second&31)==2 && fourth==0xf6) return F::Arithmetic;
    if (op==0xc4 && (((second&31)==2 && (fourth==0xf5||fourth==0xf7)) ||
        ((second&31)==3&&fourth==0xf0))) return F::Bits;
  }
  return F::Unknown;
}
struct Escapes {
  std::array<std::array<std::uint64_t,256>,2> bins{};
};
// These are non-exclusive observations about instructions that retired. They
// never participate in the disjoint CPU-family ledger.
struct ExecutionContexts {
  std::uint64_t non_loop = 0, flags = 0, gpu = 0, smp = 0;
  void add(const ExecutionContexts& other) noexcept {
    non_loop += other.non_loop;
    flags += other.flags;
    gpu += other.gpu;
    smp += other.smp;
  }
};

constexpr bool call_or_return(unsigned op, unsigned modrm) noexcept {
  return op == 0xe8 || op == 0x9a || op == 0xc2 || op == 0xc3 || op == 0xca || op == 0xcb ||
         (op == 0xff && modrm < 256 && ((modrm >> 3 & 7) == 2 || (modrm >> 3 & 7) == 3));
}

// A lower bound even when the computed flags retain their previous values.
// Variable-count shifts and rotates may shift by zero and are not claimed.
constexpr bool definite_flag_writer(unsigned op, unsigned second, unsigned third, bool long_mode) noexcept {
  if ((op < 0x40 && (op & 7) < 6) || (!long_mode && op >= 0x40 && op <= 0x4f) ||
      (op >= 0x80 && op <= 0x85) || op == 0xa8 || op == 0xa9 ||
      op == 0x69 || op == 0x6b || op == 0xd0 || op == 0xd1 ||
      op == 0x9e || op == 0xf5 || (op >= 0xf8 && op <= 0xfd)) return true;
  const auto group = second >> 3 & 7;
  if (op == 0xfe || op == 0xff) return second < 256 && group <= 1;
  if (op == 0xf6 || op == 0xf7) return second < 256 && (group == 0 || (group >= 3 && group <= 5));
  return op == 0x0f && (second == 0xaf || second == 0xb0 || second == 0xb1 ||
                         second == 0xc0 || second == 0xc1 || (second == 0x38 && third == 0xf6));
}

// Only committed guest work outside step() and the native block cache enters
// this ledger. The RSA operator with a Laplace row has its own CPU-11 entry.
struct BatchTotals {
  Counts retired{};
  std::uint64_t cycle_without_kinds{}, rsa_without_laplace{}, fault_deliveries{};
  void note(Family family, std::uint64_t count) noexcept { retired[unsigned(family)] += count; }
  void add(const BatchTotals& other) noexcept {
    for (unsigned i = 0; i < size; ++i) retired[i] += other.retired[i];
    cycle_without_kinds += other.cycle_without_kinds;
    rsa_without_laplace += other.rsa_without_laplace;
    fault_deliveries += other.fault_deliveries;
  }
};
// Static admission outcomes for the register-law composer. Each committed
// native instruction in CPU-02 or CPU-04 which did not use a projection has
// exactly one of these outcomes. An eligible plan does not identify the
// dynamic reason why an individual native round was executed.
enum class NativeLawScope : std::uint8_t {
  ComposerDisabled, OutsideLongMode, NoSelfBackedge, UsesMemory, NotRepeatable,
  ResolvablePlan, Incomplete, NoBranch, Memory, Effects, Untracked, NoDomain,
  NoExit, TooLarge, MemoryCarried, MemoryExit, Count
};
inline constexpr std::array<const char*, unsigned(NativeLawScope::Count)> native_law_scopes{
    "compositor_desactivado", "fuera_de_long64", "bloque_sin_salto_a_su_inicio", "autobucle_con_memoria",
    "autobucle_de_registros_no_repetible_por_eter", "plan_resoluble_sin_proyeccion_en_este_retiro",
    "ley_incompleta", "plan_sin_rama", "plan_memoria", "plan_con_efectos", "plan_destino_no_seguido",
    "plan_sin_dominio_cerrado", "plan_sin_salida_afin", "plan_excede_presupuesto",
    "plan_con_estado_dependiente_de_memoria", "plan_con_salida_dependiente_de_memoria"};
inline constexpr std::array<Family,2> closure_families{Family::Logic, Family::Registers};
struct NativeLawCoverage {
  using Row = std::array<std::uint64_t, unsigned(NativeLawScope::Count)>;
  std::array<Row, closure_families.size()> unprojected{};
  void add(const NativeLawCoverage& other) noexcept {
    for (unsigned f = 0; f < unprojected.size(); ++f)
      for (unsigned cause = 0; cause < unprojected[f].size(); ++cause)
        unprojected[f][cause] += other.unprojected[f][cause];
  }
};
struct BlockTotals {
  Counts retired{}, closed{}, expressed{}, governed{};
  ExecutionContexts contexts{};
  NativeLawCoverage native_law{};
  void add(const BlockTotals& other) noexcept {
    contexts.add(other.contexts);
    native_law.add(other.native_law);
    for (unsigned i=0;i<size;++i) {
      retired[i]+=other.retired[i]; closed[i]+=other.closed[i];
      expressed[i]+=other.expressed[i]; governed[i]+=other.governed[i];
    }
  }
};
} // namespace cosmic_pc::retirement
