"""Check the fresh boot's CI dispatch fields by JSON path and scalar type."""
import json
import sys


def verify(snapshot, compiled):
    expected = {
        ("ci_crypto_hook_compiled",): compiled,
        ("ci_crypto_fastpath_hits",): 0,
        ("ci_laplace_entry_hits",): 0,
        ("ci_laplace_short_grants",): 0,
        ("ci_laplace_single_limbs",): 0,
        ("ci_laplace_row_ends",): 0,
        ("laplace_word_product_limbs",): 0,
        ("laplace_word_products",): 0,
        ("laplace_word_correction_limbs",): 0,
        ("laplace_word_corrections",): 0,
        ("laplace_word_steps",): 0,
        ("ci_crypto_fastpath_misses",): 0,
        ("ci_crypto_foreign_loops",): 0,
        ("ci_crypto_miss_reasons", "budget"): 0,
        ("ci_crypto_joint_representation",): "host_basis_permutation_not_qpu",
    }
    for keys, wanted in expected.items():
        path = ".".join(("ether_next", *keys))
        value = snapshot
        for key in ("ether_next", *keys):
            if not isinstance(value, dict) or key not in value:
                raise ValueError(f"{path}: missing field")
            value = value[key]
        if type(value) is not type(wanted) or value != wanted:
            raise ValueError(f"{path}: expected {wanted!r}, got {value!r}")


if __name__ == "__main__":
    with open(sys.argv[1], encoding="utf-8") as stream:
        verify(json.load(stream), {"on": True, "off": False}[sys.argv[2]])
