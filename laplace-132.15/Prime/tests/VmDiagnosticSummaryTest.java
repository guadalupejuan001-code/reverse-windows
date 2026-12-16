package com.reversewindows.android;

import org.json.JSONArray;
import org.json.JSONObject;
import org.json.JSONTokener;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Iterator;
import java.util.Random;

/** Runs against the unmodified AOSP 15 JSON implementation, never SDK stubs. */
public final class VmDiagnosticSummaryTest {
    private static int checks;
    private static final String VERSION = "0.8.0-esp.12.13-share";
    private static final String OLD = "0.8.0-esp.12.8-qram256";
    private static final String APP = "com.reversewindows.android.eter.qramlab.esp124";
    private static final long SESSION = 1_790_000_000_123L;
    private static final long NOW = SESSION + 80_000;

    private static void require(boolean value, String reason) {
        ++checks;
        if (!value) throw new AssertionError(reason);
    }

    private static JSONObject object(String key, Object value) throws Exception {
        return new JSONObject().put(key, value);
    }

    private static JSONObject nativeReport(String version, long session) throws Exception {
        return new JSONObject().put("schema", "reverse-windows-diagnostic-v1")
                .put("app_version", version).put("app_version_code", version.equals(OLD) ? 49 : 54)
                .put("application_id", APP).put("mundo_x_sha", "5e8791f5144ebf735cf6fd15d9040d6b0a58575b")
                .put("journal_session_started_ms", session)
                .put("diagnostic_capture", object("captured_at_wall_ms", NOW - 50))
                .put("machine", new JSONObject().put("status", "running").put("cpu_mode", "long64")
                        .put("instructions", 6_986_502_299L).put("rip_hex", "0xfffff8021af3e8fc"))
                .put("ether_coverage", new JSONObject().put("phase_steps", 9_580_040_330L)
                        .put("translated_steps", 5_491_492_501L).put("batched_steps", 2_941_012_832L)
                        .put("projected_steps", 180_746_340L).put("interpreted_steps", 1_147_534_997L))
                .put("boot_progress", object("session_steps", 9_580_040_330L))
                .put("ether_arm64", new JSONObject().put("x86_virtual_space", object("translated_block_capacity", 32768))
                        .put("compiled_evictions", 17).put("translated", 9000).put("native_compile_ns", 133_229_045_52L))
                .put("worker_timing", new JSONObject().put("diagnostic_writes", 19).put("diagnostic_snapshots", 23))
                .put("ram_profile", object("access_pressure", object("backing_timing_enabled", false)))
                .put("cpu_topology", object("guest_tsc_hz", 6_500_000_000L))
                .put("irq", new JSONObject().put("clock_source", "active_vm_time")
                        .put("virtual_clock_hz", 3_579_545).put("active_clock_elapsed_ns", 59_980_908_633L)
                        .put("active_clock_ticks", 214_704_362L).put("lapic_timer_count", 321))
                .put("hal_observed", new JSONObject().put("acpi_pm_timer_reads", 98_765)
                        .put("lapic_lvt_timer_written_mask", 65535).put("lapic_initial_count_written_mask", 32769))
                .put("tsc_deadline", new JSONObject().put("enabled", true).put("msr_writes", 4)
                        .put("expirations", 2).put("signals", 2).put("armed_mask", 3))
                .put("frame_delivery", new JSONObject().put("packets", 18_724).put("applied", 18_724)
                        .put("timeouts", 0).put("pending", false).put("last_packet_age_ms", 41_873));
    }

    private static JSONObject envelope(String version, long session, Object steps, JSONObject machine) throws Exception {
        return new JSONObject().put("schema", "reverse-windows-session-report-v1").put("status", "current")
                .put("last_progress", new JSONObject().put("app_version", version).put("pid", 71)
                        .put("session_started_ms", session).put("recorded_at_ms", NOW - 10)
                        .put("session_steps", steps).put("state", "RUNNING").put("phase", "CPU")
                        .put("detail", "Invitado activo"))
                .put("last_machine_diagnostic", machine == null ? JSONObject.NULL : machine);
    }

    private static VmDiagnosticSummary.Prepared prepare(String raw, long active) {
        return VmDiagnosticSummary.prepare(raw, VERSION, 54, APP, active, NOW);
    }

    private static JSONObject validate(String original, VmDiagnosticSummary.Prepared prepared) throws Exception {
        require(prepared != null, "prepare returned null");
        require(prepared.fullJson() == original, "fullJson must preserve the original String reference");
        if (original != null) require(java.util.Arrays.equals(original.getBytes(StandardCharsets.UTF_8),
                prepared.fullJson().getBytes(StandardCharsets.UTF_8)), "full report bytes changed");
        require(prepared.shortJson() != null && !prepared.shortJson().isBlank(), "missing short JSON");
        require(prepared.shortJson().length() <= 6_000, "short JSON exceeds UTF16 limit");
        require(prepared.shortJson().getBytes(StandardCharsets.UTF_8).length <= 8_192, "short JSON exceeds UTF8 limit");
        require(VmDiagnosticSummary.copyable(prepared.shortJson()), "short JSON not copyable");
        JSONTokener tokener = new JSONTokener(prepared.shortJson());
        Object parsed = tokener.nextValue();
        require(parsed instanceof JSONObject && tokener.nextClean() == 0, "short report is not one complete JSON object");
        require(prepared.description() != null && !prepared.description().isBlank(), "missing report description");
        JSONObject root = (JSONObject) parsed;
        require(root.getString("schema").equals("reverse-windows-diagnostic-summary-v1"), "summary schema missing");
        require(root.getJSONObject("exporter").getString("app_version").equals(VERSION), "exporter version missing");
        require(root.getJSONObject("exporter").getInt("app_version_code") == 54, "exporter version code missing");
        require(root.getJSONObject("exporter").getString("application_id").equals(APP), "exporter app ID missing");
        require(root.getJSONObject("exporter").getLong("prepared_at_wall_ms") == NOW, "export timestamp missing");
        require(root.get("summary_truncated") instanceof Boolean, "truncation status must be explicit");
        rejectArrays(root);
        return root;
    }

    private static void rejectArrays(JSONObject object) throws Exception {
        for (Iterator<String> keys = object.keys(); keys.hasNext();) {
            Object value = object.get(keys.next());
            require(!(value instanceof JSONArray), "array leaked into compact summary");
            if (value instanceof JSONObject nested) rejectArrays(nested);
        }
    }

    private static void normalAndHistorical(Path output) throws Exception {
        String literal = " \n" + envelope(VERSION, SESSION, 9_580_040_330L, nativeReport(VERSION, SESSION)).toString(2) + "\n ";
        var prepared = prepare(literal, SESSION);
        JSONObject summary = validate(literal, prepared);
        require(prepared.currentSession() && prepared.reportSessionStartedMs() == SESSION, "matching current report not recognized");
        require(prepared.timingKnown() && !prepared.timingEnabled(), "explicit timing false lost");
        require(summary.getJSONObject("timing").getBoolean("known") &&
                !summary.getJSONObject("timing").getBoolean("enabled"), "timing false became unknown");
        require(summary.getJSONObject("progress").getLong("session_steps") == 9_580_040_330L, "64-bit steps narrowed");
        require(summary.getJSONObject("cache").getLong("translated_block_capacity") == 32768 &&
                summary.getJSONObject("cache").getLong("compiled_evictions") == 17, "current cache configuration omitted");
        require(summary.getJSONObject("worker_timing").getLong("diagnostic_writes") == 19,
                "diagnostic writes counter missing");
        require(summary.getJSONObject("hal_observed").getLong("lapic_lvt_timer_written_mask") == 65535 &&
                summary.getJSONObject("hal_observed").getLong("lapic_initial_count_written_mask") == 32769,
                "observed LAPIC write masks missing");
        require(summary.getJSONObject("cpu_topology").getLong("guest_tsc_hz") == 6_500_000_000L, "nominal TSC omitted");
        require(summary.getJSONObject("irq").getLong("virtual_clock_hz") == 3_579_545, "peripheral clock omitted");
        require(summary.getJSONObject("irq").getLong("active_clock_elapsed_ns") == 59_980_908_633L, "active ns narrowed");
        require(!prepared.shortJson().contains("hz_per_active_second") && !prepared.shortJson().contains("measured_tsc"),
                "summary invented a measured TSC frequency");
        require(summary.getJSONObject("frame_delivery").getLong("timeouts") == 0 &&
                summary.getJSONObject("tsc_deadline").getBoolean("enabled"), "zero/Boolean telemetry discarded");
        Files.writeString(output.resolve("current-full.json"), literal);
        Files.writeString(output.resolve("current-short.json"), prepared.shortJson());

        String old = envelope(OLD, SESSION - 999_000, 42L, nativeReport(OLD, SESSION - 999_000)).toString();
        var history = prepare(old, SESSION);
        JSONObject historical = validate(old, history);
        require(!history.currentSession(), "historical report mislabeled current");
        require(historical.getJSONObject("report").getString("app_version").equals(OLD), "old report version relabeled as exporter");
        require(historical.getJSONObject("report").getInt("app_version_code") == 49, "old version code changed");
        require(historical.getJSONObject("progress").getString("app_version").equals(OLD), "old progress version changed");
        require(historical.getJSONObject("exporter").getString("app_version").equals(VERSION), "exporter not distinct from report");
        Files.writeString(output.resolve("historical-full.json"), old);
        Files.writeString(output.resolve("historical-short.json"), history.shortJson());

        String flat = nativeReport(VERSION, SESSION).toString();
        JSONObject flatSummary = validate(flat, prepare(flat, SESSION));
        require(flatSummary.getJSONObject("progress").getLong("session_steps") == 9_580_040_330L,
                "flat native boot_progress.session_steps fallback missing");
        String newer = envelope(VERSION, SESSION, 10_000_000_001L, nativeReport(VERSION, SESSION)).toString();
        JSONObject newerSummary = validate(newer, prepare(newer, SESSION));
        require(newerSummary.getJSONObject("progress").getLong("session_steps") == 10_000_000_001L,
                "old native boot progress overwrote newer envelope steps");
    }

    private static void identityAndTiming() throws Exception {
        String conflict = envelope(VERSION, SESSION, 123L, nativeReport(VERSION, SESSION - 1)).toString();
        var mismatch = prepare(conflict, SESSION);
        JSONObject root = validate(conflict, mismatch);
        require(!mismatch.currentSession() && mismatch.reportSessionStartedMs() == -1, "conflicting session IDs accepted");
        require(root.getJSONObject("report").getBoolean("session_identity_conflict"), "identity conflict not reported");

        String crossedVersions = envelope(VERSION, SESSION, 123L, nativeReport(OLD, SESSION)).toString();
        var versions = prepare(crossedVersions, SESSION);
        validate(crossedVersions, versions);
        require(!versions.currentSession(), "crossed report/progress versions accepted as current");

        JSONObject crossedMundo = nativeReport(VERSION, SESSION);
        crossedMundo.getJSONObject("ether_arm64").put("mundo_x_source_sha", "another-mundo-commit");
        String crossed = crossedMundo.toString();
        var crossedPrepared = prepare(crossed, SESSION);
        validate(crossed, crossedPrepared);
        require(!crossedPrepared.currentSession(), "contradictory Mundo source identity accepted");

        String unknown = new JSONObject().put("schema", "reverse-windows-diagnostic-v1").toString();
        var unknownPrepared = prepare(unknown, SESSION);
        validate(unknown, unknownPrepared);
        require(!unknownPrepared.currentSession() && unknownPrepared.reportSessionStartedMs() == -1, "missing session ID invented");
        require(!unknownPrepared.timingKnown(), "missing timing flag invented");

        for (Object value : new Object[]{true, false, "true", "false", 0, 1, JSONObject.NULL}) {
            JSONObject nativeJson = nativeReport(VERSION, SESSION);
            nativeJson.getJSONObject("ram_profile").getJSONObject("access_pressure").put("backing_timing_enabled", value);
            String raw = nativeJson.toString();
            var p = prepare(raw, SESSION);
            JSONObject shortJson = validate(raw, p);
            boolean known = value instanceof Boolean;
            require(p.timingKnown() == known, "timing flag coerced from non-Boolean");
            if (known) require(p.timingEnabled() == (Boolean) value, "Boolean timing value changed");
            else require(shortJson.getJSONObject("timing").isNull("enabled"), "unknown timing must remain null");
        }
        String raw = nativeReport(VERSION, SESSION).toString();
        var closed = prepare(raw, -1);
        validate(raw, closed);
        require(!closed.currentSession(), "closed/no active session labeled current");

        JSONObject nested = nativeReport(VERSION, SESSION);
        for (int i = 0; i < 20; ++i) nested = object("last_machine_diagnostic", nested);
        raw = nested.toString();
        var deep = prepare(raw, SESSION);
        validate(raw, deep);
        require(!deep.currentSession(), "identity asserted beyond unwrap limit");
    }

    private static void timerProbe(Path output) throws Exception {
        JSONObject report = nativeReport(VERSION, SESSION);
        String oldRaw = envelope(VERSION, SESSION, 100, report).toString();
        require(!validate(oldRaw, prepare(oldRaw, SESSION)).has("timer_probe"),
                "old report invented timer evidence");
        JSONObject timers = new JSONObject()
                .put("schema", "reverse-windows-timers-v1")
                .put("sample_scope", "frozen-between-vm-runs")
                .put("counter_scope", "current-local-apic-lifetimes")
                .put("legacy_irq_scope", "bsp")
                .put("clock_source", "host-active-monotonic")
                .put("shared_tsc_hex", "ffffffffffffffc0")
                .put("active_clock_elapsed_ns", 60_000_000_000L)
                .put("active_clock_ticks", 214_772_700L)
                .put("configured_tsc_hz", 6_500_000_000L)
                .put("countdown_clock_hz", 3_579_545L)
                .put("logical_processors", 16)
                .put("started_mask", 65535).put("software_enabled_mask", 31)
                .put("countdown_expirations", 7).put("countdown_signals", 4)
                .put("countdown_irr_latches", 1)
                .put("cpus", new JSONArray().put(object("id", 0)));
        report.put("timer_probe", timers);
        String raw = envelope(VERSION, SESSION, 100, report).toString();
        var prepared = prepare(raw, SESSION);
        JSONObject summary = validate(raw, prepared);
        JSONObject selected = summary.getJSONObject("timer_probe");
        require(selected.getString("shared_tsc_hex").equals("ffffffffffffffc0"),
                "TSC uint64 was rounded or truncated");
        require(selected.getLong("active_clock_elapsed_ns") == 60_000_000_000L &&
                selected.getLong("configured_tsc_hz") == 6_500_000_000L,
                "timer units changed");
        require(selected.getInt("countdown_expirations") == 7 &&
                selected.getInt("countdown_signals") == 4 &&
                selected.getInt("countdown_irr_latches") == 1,
                "expiration, eligible request, and IRR latch were conflated");
        require(!selected.has("cpus"), "unbounded CPU array leaked into short summary");
        require(!summary.getBoolean("summary_truncated"), "normal timer summary exceeded copy budget");
        Files.writeString(output.resolve("timer-probe-short.json"), prepared.shortJson());
    }

    private static void platformCounters() throws Exception {
        JSONObject report = nativeReport(VERSION, SESSION);
        String historical = report.toString();
        JSONObject old = validate(historical, prepare(historical, SESSION));
        require(!old.has("pci_config") && !old.getJSONObject("hal_observed").has("hpet_ticks"),
                "older report acquired platform telemetry");
        report.getJSONObject("hal_observed").put("hpet_ticks", 7_500_000_000L).put("hpet_enabled", true)
                .put("acpi_pm_timer_ticks", 2_548_370).put("acpi_pm_timer_reads_since_exit_boot_services", 72);
        report.put("pci_config", new JSONObject().put("pci_bus_scan_attempts", 8)
                .put("pci_bus_scan_attempts_since_exit_boot_services", 3)
                .put("write_attempts", 1).put("write_attempts_since_exit_boot_services", 1)
                .put("writes_routed", 1).put("writes_rejected", 0).put("ecam_reads", 8)
                .put("ecam_write_attempts", 1).put("ecam_writes_routed", 1));
        String raw = report.toString();
        JSONObject summary = validate(raw, prepare(raw, SESSION));
        JSONObject hal = summary.getJSONObject("hal_observed");
        JSONObject pci = summary.getJSONObject("pci_config");
        require(hal.getLong("acpi_pm_timer_reads") == 98_765 && hal.getLong("hpet_ticks") == 7_500_000_000L
                        && hal.getInt("acpi_pm_timer_reads_since_exit_boot_services") == 72
                        && hal.getBoolean("hpet_enabled"), "platform timer counters changed in Android summary");
        require(pci.getInt("pci_bus_scan_attempts") == 8
                        && pci.getInt("pci_bus_scan_attempts_since_exit_boot_services") == 3
                        && pci.getInt("ecam_writes_routed") == 1 && pci.getInt("writes_rejected") == 0,
                "PCI scan and routing counters changed in Android summary");
    }

    private static void numbers() throws Exception {
        for (long value : new long[]{0, 2_147_483_648L, 9_007_199_254_740_993L, Long.MAX_VALUE}) {
            String raw = envelope(VERSION, SESSION, value, nativeReport(VERSION, SESSION)).toString();
            JSONObject out = validate(raw, prepare(raw, SESSION));
            Object saved = out.getJSONObject("progress").get("session_steps");
            require(saved instanceof Long || saved instanceof Integer, "exact integer converted to float");
            require(((Number) saved).longValue() == value, "exact 64-bit integer rounded");
        }
        for (String lexeme : new String[]{"18446744073709551615", "9223372036854775808", "9007199254740992.0", "1e40"}) {
            String raw = envelope(VERSION, SESSION, 123456789L, nativeReport(VERSION, SESSION)).toString()
                    .replace("\"session_steps\":123456789", "\"session_steps\":" + lexeme);
            JSONObject out = validate(raw, prepare(raw, SESSION));
            require(out.getJSONObject("progress").isNull("session_steps"), "unsafe floating/unsigned counter was rounded into summary");
            require(out.optBoolean("numeric_precision_limited"), "unsafe counter omission not disclosed");
        }
        String raw = envelope(VERSION, SESSION, 123456789L, nativeReport(VERSION, SESSION)).toString()
                .replace("\"session_steps\":123456789", "\"session_steps\":9007199254740991.0");
        JSONObject safe = validate(raw, prepare(raw, SESSION));
        require(safe.getJSONObject("progress").getLong("session_steps") == 9_007_199_254_740_991L,
                "safe integral Double lost");
    }

    private static void invalidInputs() throws Exception {
        for (String raw : new String[]{null, "", "   \n", "not json", "{", "[]", "null", "42", "{} trailing", "{} {}"}) {
            var prepared = prepare(raw, SESSION);
            JSONObject root = validate(raw, prepared);
            require(!root.getJSONObject("report").getBoolean("valid_json"), "invalid object input accepted: " + raw);
            require(!prepared.currentSession() && !prepared.timingKnown(), "invalid input fabricated identity/timing");
        }
    }

    private static void boundsAndAdversarial(Path output) throws Exception {
        require(!VmDiagnosticSummary.copyable(null) && !VmDiagnosticSummary.copyable("") &&
                !VmDiagnosticSummary.copyable(" \n\t"), "empty copy accepted");
        require(VmDiagnosticSummary.copyable("a".repeat(6000)) && !VmDiagnosticSummary.copyable("a".repeat(6001)),
                "ASCII UTF16 boundary incorrect");
        require(VmDiagnosticSummary.copyable("é".repeat(4096)) && !VmDiagnosticSummary.copyable("é".repeat(4097)),
                "UTF8 boundary incorrect");
        require(VmDiagnosticSummary.copyable("😀".repeat(2048)) && !VmDiagnosticSummary.copyable("😀".repeat(2049)),
                "supplementary Unicode byte boundary incorrect");
        require(!VmDiagnosticSummary.copyable("😀".repeat(3000)), "UTF16-safe but UTF8-oversized copy accepted");

        String noisy = ("😀漢字ñ\n\t\r\b\f\"\\\u0000").repeat(20_000);
        JSONObject huge = envelope(VERSION, SESSION, 7, nativeReport(VERSION, SESSION));
        huge.getJSONObject("last_progress").put("detail", noisy).put("state", noisy).put("phase", noisy);
        huge.getJSONObject("last_machine_diagnostic").put("schema", noisy).put("application_id", noisy)
                .put("mundo_x_sha", noisy).put("app_version", noisy);
        huge.getJSONObject("last_machine_diagnostic").getJSONObject("machine").put("rip", noisy).put("message", noisy);
        huge.put("unselected_payload", new JSONArray().put(noisy).put(new JSONObject().put("large", noisy)));
        String raw = huge.toString();
        var prepared = prepare(raw, SESSION);
        JSONObject summary = validate(raw, prepared);
        require(summary.getBoolean("summary_truncated"), "giant strings truncated without a marker");
        require(!summary.has("unselected_payload"), "unselected payload leaked");
        Files.writeString(output.resolve("bounded-adversarial-short.json"), prepared.shortJson());

        Random random = new Random(0x12_13_700L);
        String[] pieces = {"a", "ñ", "漢", "😀", "\"", "\\", "\n", "\t", "\u0000"};
        for (int trial = 0; trial < 200; ++trial) {
            StringBuilder value = new StringBuilder();
            for (int i = 0, length = random.nextInt(8000); i < length; ++i)
                value.append(pieces[random.nextInt(pieces.length)]);
            JSONObject input = envelope(VERSION, SESSION, random.nextLong() & Long.MAX_VALUE,
                    nativeReport(VERSION, SESSION));
            input.getJSONObject("last_progress").put("detail", value.toString());
            input.getJSONObject("last_machine_diagnostic").getJSONObject("machine").put("message", value.toString());
            raw = input.toString();
            validate(raw, prepare(raw, SESSION));
        }
    }

    public static void main(String[] args) throws Exception {
        Path output = Path.of(args[0]);
        Files.createDirectories(output);
        normalAndHistorical(output);
        identityAndTiming();
        timerProbe(output);
        platformCounters();
        numbers();
        invalidInputs();
        boundsAndAdversarial(output);
        System.out.println("VM_DIAGNOSTIC_SUMMARY_PASS checks=" + checks + " parser=AOSP_Android15 seed=1213700");
    }
}
