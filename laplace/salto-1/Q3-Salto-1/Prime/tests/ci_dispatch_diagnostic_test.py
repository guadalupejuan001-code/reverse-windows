"""Exercise the fresh-session contract against changes to a real boot report."""
import copy
import json
import sys

from ci_dispatch_diagnostic import verify


def main(evidence, compiled):
    with open(evidence, encoding="utf-8") as stream:
        snapshot = json.load(stream)["before_restart"]
    fields = snapshot["ether_next"]
    # Insert an unrelated value between hits and misses and reverse every object,
    # including miss_reasons, where budget previously had to appear first.
    ordered = {}
    for key, value in fields.items():
        ordered[key] = value
        if key == "ci_crypto_fastpath_hits":
            ordered["future_dispatch_counter"] = 17
    snapshot["ether_next"] = ordered
    reordered = json.loads(json.dumps(snapshot, indent=2),
                           object_pairs_hook=lambda pairs: dict(reversed(pairs)))
    verify(reordered, compiled)

    mutations = (
        (("ci_crypto_fastpath_hits",), 1),
        (("ci_crypto_fastpath_misses",), "0"),
        (("ci_crypto_foreign_loops",), False),
        (("ci_crypto_miss_reasons", "budget"), 1),
        (("ci_crypto_hook_compiled",), not compiled),
        (("ci_crypto_joint_representation",), "unexpected"),
    )
    for path, wrong in mutations:
        for remove in (False, True):
            changed = copy.deepcopy(reordered)
            parent = changed["ether_next"]
            for key in path[:-1]:
                parent = parent[key]
            if remove:
                # A correct value under another parent must never satisfy this path.
                changed[path[-1]] = parent.pop(path[-1])
            else:
                parent[path[-1]] = wrong
            try:
                verify(changed, compiled)
            except ValueError as exc:
                if ".".join(("ether_next", *path)) not in str(exc):
                    raise
            else:
                raise AssertionError(f"Accepted invalid {path}, removed={remove}")
    print(f"CI_DISPATCH_FIELDS_PASS reordered=1 mutations_rejected={2 * len(mutations)}")


if __name__ == "__main__":
    main(sys.argv[1], {"on": True, "off": False}[sys.argv[2]])
