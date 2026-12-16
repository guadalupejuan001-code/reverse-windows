#!/usr/bin/env python3
"""Reconcile a versionCode 110 diagnostic without reassigning missing opcode evidence."""

import argparse
import json
from pathlib import Path


def require(condition, message):
    if not condition:
        raise ValueError(message)


def audit(report):
    machine = report.get("last_machine_diagnostic", report)
    state = machine["mundo_x_state"]
    family = state["family_work"]
    require(machine["app_version_code"] == 110 and family["version"] == 2 and
            machine["mundo_x_sha"] == "986362bcb834f3a85deb61739e361ea0e494fd18",
            "expected the versionCode 110 / family_work v2 build")
    cpu = family["cpu_por_familia"]
    translated = family["eter"]["desglose_por_instruccion"]
    operator = {name: value["gobernado"] for name, value in family["familias_con_operador"].items()}
    total = family["retirados"]
    cpu_only = sum(cpu[f"CPU-{i:02}"]["retiros_clasificados"] for i in range(1, 15))
    cache = family["otras_familias"]["MEM-05"]
    mem05 = cache["retiros_clasificados"]
    jit_unknown = translated["sin_clasificar"]["retirados"] - cache["traducidos"]
    require(jit_unknown >= 0, "invalid translated MEM-05 subset")
    require(total - cpu_only == family["retiros_sin_codigo_cpu"], "CPU retirement mismatch")
    require(mem05 <= cpu["sin_clasificar"]["retiros_clasificados"], "invalid MEM-05 subset")
    require(sum(row["retirados"] for row in translated.values()) == family["eter"]["pasos_traducidos"],
            "translated retirement mismatch")
    require(sum(operator.values()) == family["gobernados_atribuidos"], "operator total mismatch")

    # Memory projections and ordered register projections are outside JIT and scalar
    # prefixes. RSA also appears under CPU-11. For counting exits, only a portable
    # register projection could have avoided the 110 JIT's CPU-family counts.
    definite = (state["resolution"]["of_them"]["composed_memory_laws"] +
                operator["memoria_ceros_por_region"] + operator["registros_ciclos_en_orden"])
    counting = operator["enteros_ciclos_de_conteo"]
    portable = machine["ether_coverage"]["interpreter_projected_steps"]
    # Other closed register laws may have run in the JIT, the portable interpreter,
    # or the independent multi-block path. A cycle skip is not attributed by Kind.
    minimum_exclusive = definite + operator["ciclos_repetidos_demostrados"]
    maximum_exclusive = (minimum_exclusive + min(counting, portable + jit_unknown) +
                         operator["registros_ciclos_compuestos"])
    outside = total - cpu_only - mem05
    require(0 <= minimum_exclusive <= maximum_exclusive <= outside, "invalid overlap bounds")

    raw = machine["ether_next"]

    def paired(name):
        return raw["boot_" + name] + raw["secondary_" + name]

    batches = {
        "rep": paired("rep_elements"),
        "shift": paired("shift_loop_steps"),
        "zero": paired("zero_loop_steps"),
        "scan": paired("scan_loop_steps"),
        "forward_copy": raw["boot_forward_copy_loop_steps"],
        "counter": raw["boot_counter_loop_steps"],
        "wide_multiply_secondary": raw["secondary_wide_multiply_loop_steps"],
        "pe_checksum": paired("pe_checksum_loop_steps"),
        "sha256": paired("sha256_loop_steps"),
        "mulx_adx": paired("mulx_adx_chain_steps"),
        "rsa_secondary": raw["secondary_ci_crypto_fastpath_steps"],
        "rsa_power_secondary": raw.get("secondary_ci_power_steps", 0),
        "rsa_pieces_secondary": raw.get("secondary_ci_laplace_piece_steps", 0),
        "affine_ram_rotate": raw["boot_affine_ram_rotate_steps"],
        "movntdq": paired("movntdq_store_steps"),
        "state_vector_interpreter": machine["ether_coverage"]["state_vector_interpreter_steps"],
    }
    reported_batched = machine["laplace"]["steps"]["law"]
    require(sum(batches.values()) == reported_batched, "batched route total mismatch")
    return {
        "retirados": total,
        "CPU-01..14": cpu_only,
        "MEM-05": mem05,
        "RSA_ya_en_CPU-11": operator["rsa_filas_de_reduccion"],
        "sin_codigo_ni_operador_minimo": outside - maximum_exclusive,
        "sin_codigo_ni_operador_maximo": outside - minimum_exclusive,
        "laplace_steps_law": reported_batched,
        "origen_de_los_lotes": batches,
        "few_rounds_intentos_memoria": state["composer"]["memory"]["not_answered"]["few_rounds"],
        "few_rounds_intentos_registros": state["composer"]["not_answered"]["few_rounds"],
        "few_rounds_pasos_asociados": None,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("diagnostic", type=Path)
    args = parser.parse_args()
    try:
        print(json.dumps(audit(json.loads(args.diagnostic.read_text())), indent=2, ensure_ascii=False))
    except (KeyError, OSError, TypeError, ValueError) as error:
        parser.exit(1, f"Cannot reconcile diagnostic: {error}\n")


if __name__ == "__main__":
    main()
