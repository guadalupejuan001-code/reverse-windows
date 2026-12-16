#pragma once

#include "x86_retirement_family.hpp"
#include <ostream>

namespace reverse_windows::family_diagnostic {

// These two families can retire via three disjoint routes. A specialized
// batch may be exact without documenting whether this particular operation
// was walked, so it has its own bucket rather than a guessed closure count.
inline void write_native_family_closure(std::ostream& out, const cosmic_pc::retirement::Counts& scalar,
                                        const cosmic_pc::retirement::BlockTotals& native,
                                        const cosmic_pc::retirement::BatchTotals& batches) {
  namespace retirement = cosmic_pc::retirement;
  out << '{';
  for (unsigned row = 0; row < retirement::closure_families.size(); ++row) {
    const unsigned f = unsigned(retirement::closure_families[row]);
    const auto& causes = native.native_law.unprojected[row];
    const bool valid_closed = native.closed[f] <= native.retired[f];
    const auto unprojected = valid_closed ? native.retired[f] - native.closed[f] : 0;
    std::uint64_t accounted = 0;
    out << (row ? "," : "") << '"' << retirement::ids[f] << "\":{\"retiros_escalares_sin_cierre\":" << scalar[f]
        << ",\"retiros_traducidos_con_cierre\":" << native.closed[f]
        << ",\"retiros_traducidos_sin_cierre\":";
    if (valid_closed) out << unprojected;
    else out << "null";
    out << ",\"retiros_en_lotes_sin_desglose_de_cierre\":" << batches.retired[f]
        << ",\"forma_o_plan_de_los_traducidos_sin_cierre\":{";
    for (unsigned i = 0; i < causes.size(); ++i) {
      out << (i ? "," : "") << '"' << retirement::native_law_scopes[i] << "\":" << causes[i];
      accounted += causes[i];
    }
    out << "},\"desglose_nativo_completo\":" << (valid_closed && accounted == unprojected ? "true" : "false") << '}';
  }
  out << '}';
}

}  // namespace reverse_windows::family_diagnostic
