#!/usr/bin/env python3
"""Compare two full diagnostics or short summaries from one verified session.

Usage: python3 scripts/compare_timer_snapshots.py earlier.json later.json
Missing evidence is reported as unavailable, never replaced with a healthy zero.
"""
import argparse
import json
from pathlib import Path

U64_MASK = (1 << 64) - 1


def read(path):
    value = json.loads(Path(path).read_text(encoding="utf-8"))
    if not isinstance(value, dict):
        raise ValueError("The input must be a diagnostic JSON object")
    for _ in range(8):
        child = value.get("last_machine_diagnostic")
        if not isinstance(child, dict):
            break
        value = child
    if not isinstance(value, dict):
        raise ValueError("The input must be a diagnostic JSON object")
    return value


def integer(value):
    return value if type(value) is int and value >= 0 else None


def session(report):
    metadata = report.get("report", {})
    if metadata.get("session_identity_conflict"):
        raise ValueError("Conflicting session identity")
    return integer(report.get("journal_session_started_ms", metadata.get("session_started_ms")))


def delta(first, second, key):
    a, b = integer(first.get(key)), integer(second.get(key))
    if a is None or b is None:
        return {"available": False, "reason": "field absent or not an exact nonnegative integer"}
    if b < a:
        return {"available": False, "reason": "counter decreased; reset or lifetime boundary"}
    return {"available": True, "delta": b - a}


def compare(first, second):
    a_session, b_session = session(first), session(second)
    if not a_session or not b_session or a_session != b_session:
        raise ValueError("Two diagnostics with the same explicit session identity are required")
    result = {"session_started_ms": a_session, "scope": "same-session-window"}
    a, b = first.get("timer_probe"), second.get("timer_probe")
    result["tsc_frequency"] = {"available": False, "reason": "timer_probe missing"}
    if isinstance(a, dict) and isinstance(b, dict):
        active = delta(a, b, "active_clock_elapsed_ns")
        board = delta(a, b, "active_clock_ticks")
        result["active_elapsed_ns"] = active
        if active.get("delta", 0) > 0 and board.get("available"):
            result["board_hz"] = board["delta"] * 1_000_000_000 / active["delta"]
        ah, bh = a.get("shared_tsc_hex"), b.get("shared_tsc_hex")
        rate = integer(b.get("configured_tsc_hz"))
        coherent = (rate is not None and a.get("clock_source") == b.get("clock_source") == "host-active-monotonic"
                    and a.get("configured_tsc_hz") == rate)
        if coherent and active.get("delta", 0) > 0 and isinstance(ah, str) and isinstance(bh, str):
            if len(ah) != 16 or len(bh) != 16 or any(c not in "0123456789abcdefABCDEF" for c in ah + bh):
                raise ValueError("TSC samples must have exactly 16 hexadecimal digits")
            ticks = (int(bh, 16) - int(ah, 16)) & U64_MASK
            ns = active["delta"]
            measured = ticks * 1_000_000_000 / ns
            result["tsc_frequency"] = {"available": True,
                "clock_domain": "VM active time, not wall time", "delta_ticks": ticks,
                "delta_active_ns": ns, "measured_hz": measured, "configured_hz": rate}
            if rate:
                # The implementation quantizes to 64 TSC ticks per shared cycle.
                # Do not mask a real drift with a broad percentage tolerance.
                result["tsc_frequency"]["within_128_ticks"] = abs(ticks * 1_000_000_000 - ns * rate) <= 128_000_000_000
        elif a is not None:
            result["tsc_frequency"] = {"available": False,
                "reason": "no positive active-time window, coherent clock configuration, or exact shared TSC samples"}
        result["timer_events"] = {key: delta(a, b, key) for key in (
            "countdown_expirations", "countdown_signals", "countdown_irr_latches",
            "deadline_expirations", "deadline_signals", "deadline_irr_latches")}
        # Local APIC counters reset on INIT. A monotonically increasing endpoint
        # alone cannot prove that no reset took place between samples.
        sa = first.get("cpu_topology", {}).get("startup_ipis", {})
        sb = second.get("cpu_topology", {}).get("startup_ipis", {})
        init = delta(sa, sb, "init_targets_queued")
        result["timer_events_lifetime_check"] = (
            "no INIT targets queued in this window" if init.get("delta") == 0 else
            "INIT occurred; event deltas cannot be treated as complete window totals" if init.get("delta", 0) > 0 else
            "unknown: short summary or missing INIT counter; event deltas are provisional")
    ac = first.get("ether_coverage", first.get("coverage", {}))
    bc = second.get("ether_coverage", second.get("coverage", {}))
    coverage = {key: delta(ac, bc, key) for key in (
        "phase_steps", "translated_steps", "interpreted_steps", "batched_steps")}
    result["coverage"] = coverage
    steps = coverage["phase_steps"].get("delta", 0)
    for key in ("translated_steps", "interpreted_steps", "batched_steps"):
        if steps and coverage[key].get("available"):
            coverage[key]["share_of_window_steps"] = coverage[key]["delta"] / steps
    ae = first.get("ether_arm64", first.get("cache", {}))
    be = second.get("ether_arm64", second.get("cache", {}))
    result["cache"] = {key: delta(ae, be, key) for key in ("compiled_evictions", "native_compile_ns")}
    result["worker_timing"] = {key: delta(first.get("worker_timing", {}), second.get("worker_timing", {}), key)
                              for key in ("step_us", "diagnostic_us", "diagnostic_capture_us", "diagnostic_snapshots")}
    result["notes"] = ["A counter delta is not a wall-time rate.",
                       "IRQ requests and IRR latches are not CPU interrupt deliveries.",
                       "Neither an APIC count of zero nor zero deadline MSR writes proves failure."]
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("earlier", type=Path)
    parser.add_argument("later", type=Path)
    args = parser.parse_args()
    try:
        print(json.dumps(compare(read(args.earlier), read(args.later)), indent=2))
    except (ValueError, KeyError, TypeError, OSError) as error:
        parser.exit(2, "Cannot compare: " + str(error) + "\n")
