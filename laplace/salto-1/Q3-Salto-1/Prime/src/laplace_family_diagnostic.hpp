#pragma once

#include "x86_retirement_family.hpp"
#include "native_family_closure_diagnostic.hpp"
#include <array>
#include <cstdint>
#include <optional>
#include <ostream>

namespace reverse_windows::family_diagnostic {

using Count = std::uint64_t;
using Known = std::optional<Count>;

namespace cpu = cosmic_pc::retirement;
using Family = cpu::Family;
inline constexpr auto& names = cpu::ids;

// Fallback for a historic histogram without the retired instruction operands.
inline Family opcode_family(unsigned opcode) noexcept {
  if (opcode == 0xc4) return Family::Unknown;
  if (opcode >= 512 || opcode == 0xc5) return Family::Unknown;
  return opcode < 256 ? cpu::classify(opcode) : cpu::classify(0x0f,opcode-256);
}

inline void number(std::ostream& out, Known value) {
  if (value) out << *value;
  else out << "null";
}

struct Snapshot {
  Count retired{}, counting{}, composed{}, memory{}, memory_scan{}, zero{}, cyclic{}, rsa{};
  Count read_proof{}, column{}, convergence{}, suffix{}, column_identity{};
  Count ordered_memory{}, ordered_registers{}, memory_rule_sum{}, data_search{}, data_search_rule{}, fixed_word_rmw{};
  struct ObservedPlanWork { Count ordered{}, scalar{}, translated{}, decoded{}; };
  ObservedPlanWork nonaffine_exit_work{}, outside_domain_work{};
  Count overlap_copy_steps{}, gapped_store_steps{}, layout_witnessed_steps{};
  Count products{}, carry{}, nvme_reads{}, nvme_rules{}, parks{}, polls{};
  Count translated{}, usb_commands{}, firmware_calls{}, acpi_timer_reads{}, irqs{}, video_bytes{};
  std::array<Count,512> bins{};
  cpu::Counts scalar{}, scalar_minimum{};
  cpu::Escapes escapes{};
  cpu::BlockTotals blocks{};
  cpu::BatchTotals batches{};
  cpu::ScalarFallbackTotals scalar_fallbacks{};
  cpu::ExecutionContexts contexts{};
  std::array<Count,3> memory_family_retired{}, memory_family_projected{}, memory_family_closed{}, memory_family_specialized{};
  bool has_instruction_detail=false;
  bool android_laplace_arithmetic = false;

  Count memory_steps_walked() const noexcept { return ordered_memory + memory_scan + data_search + column + suffix; }
  Count memory_steps_closed() const noexcept { return memory_rule_sum + data_search_rule + fixed_word_rmw + read_proof + convergence + column_identity; }
  Count memory_steps_with_unknown_traversal() const noexcept {
    const auto walked = memory_steps_walked();
    const auto closed = memory_steps_closed();
    return walked <= memory && closed <= memory - walked ? memory - walked - closed : 0;
  }

  void write(std::ostream& out) const {
    constexpr auto cpu_rows = unsigned(Family::Unknown) + 1;
    // Each projected CPU step belongs to exactly one committed dispatch.
    // Individual word products/carries can occur inside a larger dispatch.
    // Device commands and host polls have different units. Keep both apart.
    Count remainder = retired;
    bool consistent = true;
    for (const auto steps : {counting,composed,memory,zero,cyclic,rsa}) {
      if (steps > remainder) { consistent = false; break; }
      remainder -= steps;
    }
    out << "{\"version\":3,\"alcance\":\"arranque_actual_todas_las_vcpu\","
           "\"unidad\":\"pasos_retirados_del_huesped\",\"retirados\":" << retired
        << ",\"gobernados_atribuidos\":";
    number(out, consistent ? Known{retired-remainder} : Known{});
    out << ",\"sin_atribucion_de_gobierno\":";
    number(out, consistent ? Known{remainder} : Known{});
    out << ",\"familias_con_operador\":{";
    const auto metrics = [&](Known expressed, Known governed, Known closed) {
      out << "\"expresado\":"; number(out, expressed);
      out << ",\"gobernado\":"; number(out, governed);
      out << ",\"resuelto_sin_recorrer\":"; number(out, closed);
    };
    const auto row = [&](const char* label, Count steps, Known closed) {
      out << '"' << label << "\":{"; metrics(steps,steps,closed); out << '}';
    };
    row("enteros_ciclos_de_conteo",counting,counting); out << ',';
    const Count closed_registers = composed >= ordered_registers ? composed - ordered_registers : 0;
    row("registros_ciclos_compuestos",closed_registers,closed_registers); out << ',';
    row("registros_ciclos_en_orden",ordered_registers,0); out << ',';
    row("ciclos_repetidos_demostrados",cyclic,cyclic); out << ',';
    // A bulk copy may still visit every byte. Existing counters give guest
    // steps projected, without distinguishing dense copies from QRAM rules.
    const auto other_memory = memory_steps_with_unknown_traversal();
    row("memoria_regiones_compuestas",other_memory,other_memory ? Known{} : Known{0}); out << ',';
    row("memoria_acumuladores_por_barrido",memory_scan,0); out << ',';
    row("memoria_ciclos_en_orden",ordered_memory,0); out << ',';
    row("memoria_convergencia",convergence,convergence); out << ',';
    row("memoria_sufijo",suffix,0); out << ',';
    row("memoria_identidad",column_identity,column_identity); out << ',';
    row("memoria_columnas",column,0); out << ',';
    row("memoria_lectura_verificada",read_proof,read_proof); out << ',';
    row("memoria_acumuladores_por_regla",memory_rule_sum,memory_rule_sum); out << ',';
    row("memoria_busquedas_por_barrido",data_search,0); out << ',';
    row("memoria_busquedas_por_regla",data_search_rule,data_search_rule); out << ',';
    row("memoria_actualizacion_de_palabra_fija",fixed_word_rmw,fixed_word_rmw); out << ',';
    row("memoria_ceros_por_region",zero,zero); out << ',';
    row("rsa_filas_de_reduccion",rsa,0);
    out << "},\"interprete_por_familia\":{";
    auto totals=scalar;
    if (!has_instruction_detail)
      for (unsigned i=0;i<bins.size();++i) totals[unsigned(opcode_family(i))]+=bins[i];
    // Keep the aggregate outside the fourteen CPU codes for consumers of the
    // original schema. Its MEM-05 subset is identified explicitly below.
    const Count cache_hints = totals[unsigned(Family::Cache)];
    totals[unsigned(Family::Unknown)] += cache_hints;
    Count scalar_carries=0;
    if (android_laplace_arithmetic)
      for (unsigned j=0;j<6;++j) scalar_carries+=bins[0x10+j] + bins[0x18+j];
    const auto identity = [&](unsigned i) {
      out << "\"codigo\":";
      if (i==unsigned(Family::Unknown)) out<<"null"; else out<<'"'<<names[i]<<'"';
      out<<",\"nombre\":\""<<cpu::labels[i]<<'"';
    };
    for (unsigned i=0; i<cpu_rows; ++i) {
      if (i) out<<',';
      out<<'"'<<names[i]<<"\":{\"canonicas_observadas\":"<<totals[i]<<',';
      const auto minimum=has_instruction_detail?scalar_minimum[i]:(i==unsigned(Family::Arithmetic)?scalar_carries:Count{});
      const bool canonical_crypto = has_instruction_detail && i == unsigned(Family::Crypto);
      const Known proved = totals[i] == minimum || canonical_crypto ? Known{minimum} : Known{};
      metrics(proved,proved,0);
      out<<",\"expresado_minimo\":"<<minimum<<",\"gobernado_minimo\":"<<minimum<<',';
      identity(i);out<<'}';
    }
    const auto mem = unsigned(Family::Cache);
    const auto outside = unsigned(Family::Unknown);
    auto cpu_blocks = blocks;
    for (auto* counts : {&cpu_blocks.retired, &cpu_blocks.expressed, &cpu_blocks.governed, &cpu_blocks.closed})
      (*counts)[outside] += (*counts)[mem];
    out << "},\"otras_familias\":{\"MEM-05\":{\"codigo\":\"MEM-05\",\"nombre\":\"Coherencia de caché\","
           "\"interpretados\":";
    number(out, has_instruction_detail ? Known{cache_hints} : Known{});
    out << ",\"traducidos\":" << blocks.retired[mem] << ",\"retiros_clasificados\":";
    number(out, has_instruction_detail ? Known{cache_hints + blocks.retired[mem] + batches.retired[mem]} : Known{}); out << ',';
    out << "\"en_lotes\":" << batches.retired[mem] << ',';
    metrics(has_instruction_detail && !batches.retired[mem] && blocks.retired[mem] == blocks.expressed[mem] ? Known{blocks.expressed[mem]} : Known{},
            has_instruction_detail && !batches.retired[mem] ? Known{blocks.governed[mem]} : Known{}, batches.retired[mem] ? Known{} : Known{blocks.closed[mem]});
    out << ",\"expresado_minimo\":" << blocks.expressed[mem] << ",\"gobernado_minimo\":" << blocks.governed[mem];
    out << "}},\"familias_sin_contador_de_retiro\":{},\"familias_con_contador_de_retiro\":{";
    // These are overlapping observations of retired code. Only the exclusive ledger below sums to the machine total.
    const auto observed_row = [&](const char* name, Count observed, Known governed, Known closed,
                                  const char* scope, Known specialized = {}) {
      out << '"' << name << "\":{\"retirados_observados\":" << observed << ",\"alcance\":\"" << scope
          << "\",\"aditivo\":false,";
      metrics(governed, governed, closed);
      if (specialized)
        out << ",\"retirados_en_operadores_especializados\":" << *specialized
            << ",\"alcance_gobierno\":\"solo_compositor_de_etapa_1\"";
      out << '}';
    };
    constexpr std::array<const char*,3> memory_names{
        "memoria_acumuladores_y_listas", "memoria_salidas_por_dato", "memoria_leer_operar_escribir"};
    for (unsigned i = 0; i < memory_names.size(); ++i) {
      observed_row(memory_names[i], memory_family_retired[i], memory_family_projected[i], memory_family_closed[i],
                   "ciclos_observados_por_el_compositor_o_por_un_operador_de_firma_verificada", memory_family_specialized[i]);
      out << ',';
    }
    observed_row("codigo_fuera_de_ciclos", contexts.non_loop, {}, {}, "bloques_traducidos_sin_salto_hacia_atras_y_llamadas_o_retornos_escalares");
    out << ',';
    observed_row("efectos_de_banderas", contexts.flags, {}, {}, "escrituras_de_banderas_observadas_o_demostradas");
    out << ',';
    observed_row("gpu_vram", contexts.gpu, {}, {}, "instrucciones_escalares_con_acceso_mmio_gpu_confirmado");
    out << ',';
    observed_row("planificacion_smp", contexts.smp, {}, {}, "instrucciones_escalares_pause_hlt_o_envio_ipi");
    out << "},\"memoria_etapa_1_subpartes_4_y_5\":";
    if (has_instruction_detail) {
      const auto by_plan = [&](const ObservedPlanWork& work) {
        out << "{\"compositor_en_orden\":" << work.ordered << ",\"escalar_observado\":" << work.scalar
            << ",\"eter_observado\":" << work.translated << ",\"bloque_portatil_observado\":" << work.decoded << '}';
      };
      out << "{\"salidas_y_registros\":{\"alcance\":\"cuerpos_completos_observados_con_primera_causa_de_rechazo_del_plan_cerrado\","
             "\"salida_no_afin\":";
      by_plan(nonaffine_exit_work);
      out << ",\"registro_fuera_de_dominio\":";
      by_plan(outside_domain_work);
      out << "},\"disposicion_memoria\":{\"alcance\":\"prefijos_retirados_por_el_compositor_en_orden_con_una_escritura_por_vuelta\","
             "\"copias_solapadas\":" << overlap_copy_steps
          << ",\"escrituras_con_huecos\":" << gapped_store_steps
          << ",\"retiros_con_al_menos_una_disposicion_probada\":" << layout_witnessed_steps
          << ",\"retiros_totales_del_compositor_memoria_en_orden\":" << ordered_memory
          << ",\"consistente\":"
          << (overlap_copy_steps <= layout_witnessed_steps && gapped_store_steps <= layout_witnessed_steps &&
                  layout_witnessed_steps <= overlap_copy_steps + gapped_store_steps &&
                  layout_witnessed_steps <= ordered_memory ? "true" : "false")
          << ",\"prueba_del_solapamiento\":\"interseccion_de_fuente_y_destino_en_ram_fisica_para_copia_directa\""
          << ",\"prueba_del_hueco\":\"hueco_demostrado_entre_escrituras_lineales_del_invitado\""
          << ",\"etiquetas_solapables\":true}}";
    } else {
      out << "null";
    }
    out << ",\"operaciones_internas\":{";
    row("productos_anchos",products,0); out << ',';
    row("palabras_con_acarreo",carry,0);
    out << "},\"dispositivos_y_tiempo\":{";
    out << "\"lecturas_nvme\":{\"unidad\":\"lecturas\",\"observadas\":" << nvme_reads << ',';
    // One published relation may include materialized pieces. Only the
    // subset transferred under a rule is known to have a law.
    out << "\"subconjunto_por_regla\":{"; metrics(nvme_rules,nvme_rules,nvme_rules ? Known{} : Known{0}); out << "}},";
    const auto external = [&](const char* name,const char* unit,Known observed) {
      out << '"' << name << "\":{\"unidad\":\"" << unit << "\",\"observadas\":";
      number(out,observed); out << ',';
      const Known no_work = observed && *observed == 0 ? Known{0} : Known{};
      metrics(no_work,no_work,no_work); out << '}';
    };
    external("usb_xhci","comandos",usb_commands); out << ',';
    external("uefi","llamadas",firmware_calls); out << ',';
    external("video_vga","bytes_de_actualizacion_planificados",video_bytes); out << ',';
    external("temporizador_acpi","lecturas",acpi_timer_reads); out << ',';
    external("interrupciones","entregas",irqs); out << ',';
    out << "\"esperas_causales\":{\"unidad\":\"estacionamientos\",";
    metrics(parks,parks,0);
    out << ",\"turnos_omitidos\":" << polls << "}},\"eter\":{\"pasos_traducidos\":" << translated
        << ",\"desglose_por_instruccion\":{";
    for (unsigned i=0;i<cpu_rows;++i) {
      if (i) out<<',';
      out<<'"'<<names[i]<<"\":{";identity(i);out<<",\"retirados\":"<<cpu_blocks.retired[i]<<',';
      metrics(cpu_blocks.retired[i]==cpu_blocks.expressed[i]?Known{cpu_blocks.expressed[i]}:Known{},
              cpu_blocks.governed[i],cpu_blocks.closed[i]);
      out<<",\"expresado_minimo\":"<<cpu_blocks.expressed[i]<<'}';
    }
    out<<"}},\"escapes_retirados\":{";
    for (unsigned map=0;map<2;++map) {
      if (map) out<<',';
      out<<(map?"\"0f3a\":{":"\"0f38\":{");
      bool first=true;
      constexpr char digits[]="0123456789abcdef";
      for (unsigned b=0;b<256;++b) if (escapes.bins[map][b]) {
        if (!first) out<<',';
        first=false;out<<'"'<<digits[b>>4]<<digits[b&15]<<"\":"<<escapes.bins[map][b];
      }
      out<<'}';
    }
    out<<"},\"cpu_por_familia\":{";
    // Disjoint retirement sources. The guest RSA helper rows never retire through step() or JIT.
    // Specialized loop operators with no per-instruction evidence stay outside this subtotal.
    for (unsigned i=0;i<cpu_rows;++i) {
      if (i) out<<',';
      const Count rsa_rows=i==unsigned(Family::Crypto)?rsa:0;
      const Count lower=has_instruction_detail?scalar_minimum[i]:(i==unsigned(Family::Arithmetic)?scalar_carries:0);
      const Count batch = batches.retired[i] + (i == outside ? batches.retired[mem] : 0);
      const Count n=totals[i]+cpu_blocks.retired[i]+rsa_rows+batch;
      const Count e=lower+cpu_blocks.expressed[i]+rsa_rows, g=lower+cpu_blocks.governed[i]+rsa_rows;
      out<<'"'<<names[i]<<"\":{";identity(i);
      out<<",\"retiros_clasificados\":"<<n<<',';
      // Scalar AES, SHA and PCLMUL are canonical opcode handlers. Only the separate,
      // observed RSA dispatch credits the Laplace governor for CPU-11.
      const bool canonical_crypto = has_instruction_detail && i == unsigned(Family::Crypto);
      const bool exact_expression = n == e || (!batch && canonical_crypto && cpu_blocks.retired[i] == cpu_blocks.expressed[i]);
      metrics(exact_expression ? Known{e} : Known{}, !batch && (totals[i] == lower || canonical_crypto) ? Known{g} : Known{},
              batch ? Known{} : Known{cpu_blocks.closed[i]});
      out<<",\"expresado_minimo\":"<<e<<",\"gobernado_minimo\":"<<g
         <<",\"retiros_en_lotes_con_cuerpo_identificado\":"<<batch<<'}';
    }
    // Assign every machine step to at most one source, irrespective of its Laplace governor.
    // Subtract each contribution from the remaining budget to catch an overlapping or corrupt snapshot.
    Count left = retired;
    bool partition_ok = has_instruction_detail;
    const auto take = [&](Count n) {
      if (n > left) partition_ok = false;
      else left -= n;
    };
    take(rsa);
    for (unsigned i = 0; i < outside; ++i) {
      take(scalar[i]); take(blocks.retired[i]); take(batches.retired[i]);
    }
    const Count classified = retired - left;
    const Count no_cpu = left;
    take(scalar[mem]); take(blocks.retired[mem]); take(batches.retired[mem]);
    const Count mem05 = no_cpu - left;
    const Count before_operators = left;
    take(batches.cycle_without_kinds);
    take(batches.rsa_without_laplace);
    take(batches.retired[outside]);
    const Count operators_only = before_operators - left;
    take(batches.fault_deliveries);
    const Count unattributed = left;
    take(scalar[outside]); take(blocks.retired[outside]);
    const Count unexplained = left;
    const auto exclusive = [&](Count n) { number(out, partition_ok ? Known{n} : Known{}); };
    out << "},\"causas_de_cierre_por_familia\":";
    if (has_instruction_detail) write_native_family_closure(out, scalar, blocks, batches);
    else out << "null";
    out << ",\"retiros_sin_codigo_cpu\":";
    exclusive(no_cpu);
    out << ",\"cobertura\":\"" << (!partition_ok ? "inconsistente" : unattributed ? "parcial" : "total") << '"';
    out << ",\"atribucion_exclusiva\":{\"consistente\":" << (partition_ok ? "true" : "false")
        << ",\"denominador_pasos_maquina\":" << retired << ",\"con_codigo_cpu\":";
    exclusive(classified);
    out << ",\"sin_codigo_cpu\":"; exclusive(no_cpu);
    out << ",\"mem05\":"; exclusive(mem05);
    out << ",\"sin_codigo_con_operador\":"; exclusive(operators_only);
    out << ",\"pasos_sin_retiro\":"; exclusive(batches.fault_deliveries);
    out << ",\"sin_atribuir\":"; exclusive(unattributed);
    out << ",\"motivos_sin_atribuir\":{\"opcode_escalar_sin_familia\":"; exclusive(scalar[outside]);
    out << ",\"instruccion_traducida_sin_familia\":"; exclusive(blocks.retired[outside]);
    out << ",\"incremento_del_contador_de_maquina_sin_origen_registrado\":"; exclusive(unexplained);
    out << "},\"operadores_sin_codigo\":{\"ciclo_demostrado_sin_cuerpo\":"; exclusive(batches.cycle_without_kinds);
    out << ",\"rsa_fuera_de_laplace\":"; exclusive(batches.rsa_without_laplace);
    out << ",\"operador_con_instruccion_sin_codigo\":"; exclusive(batches.retired[outside]);
    out << "},\"pasos_sin_retiro_por_entrega_de_fallo\":"; exclusive(batches.fault_deliveries);
    out << "},\"scalar_fallback_by_family\":{\"scope\":\"successful_scalar_retirements_in_five_families\","
           "\"rows\":{";
    for (std::size_t i = 0; i < cpu::scalar_probe_families.size(); ++i) {
      const auto family = unsigned(cpu::scalar_probe_families[i]);
      const auto& by_cause = scalar_fallbacks.by_family[i];
      out << (i ? "," : "") << '"' << names[family] << "\":{\"retired\":" << scalar[family] << ",\"by_cause\":{";
      Count attributed = 0;
      for (std::size_t cause = 0; cause < by_cause.size(); ++cause) {
        out << (cause ? "," : "") << '"' << cpu::scalar_fallback_names[cause] << "\":" << by_cause[cause];
        attributed += by_cause[cause];
      }
      out << "},\"reconciles\":" << (has_instruction_detail && attributed == scalar[family] ? "true" : "false") << '}';
    }
    out << "}},\"null_significa\":\"sin evidencia suficiente\"}";
  }
};

} // namespace reverse_windows::family_diagnostic
