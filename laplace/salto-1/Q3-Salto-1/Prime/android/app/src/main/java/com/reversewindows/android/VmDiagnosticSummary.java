package com.reversewindows.android;

import org.json.JSONException;
import org.json.JSONObject;
import org.json.JSONTokener;

import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

/** A bounded export view. The original diagnostic remains the authoritative evidence. */
final class VmDiagnosticSummary {
    static final int MAX_COPY_CHARS = 6000;
    static final int MAX_COPY_UTF8_BYTES = 8192;
    private static final long MAX_EXACT_DOUBLE_INTEGER = 9_007_199_254_740_991L;
    private static final int MAX_ENVELOPES = 8;

    record Prepared(String fullJson, String shortJson, String description,
                    boolean timingKnown, boolean timingEnabled,
                    long reportSessionStartedMs, boolean currentSession) {}

    private VmDiagnosticSummary() {}

    /** Called on the export executor, never on the VM owner or UI thread. */
    static Prepared prepare(String json, String exporterVersion, int exporterVersionCode,
                            String applicationId, long activeSessionStartedMs, long preparedWallMs) {
        Builder b = new Builder();
        JSONObject root = null;
        try {
            if (json != null && !json.isBlank() && json.indexOf('\0') < 0) {
                JSONTokener parser = new JSONTokener(json);
                Object parsed = parser.nextValue();
                if (parsed instanceof JSONObject object && parser.nextClean() == 0 && !parser.more()) root = object;
            }
        } catch (JSONException | RuntimeException | StackOverflowError invalid) {
            // A malformed saved report is still exportable byte for byte as fullJson.
        }

        List<JSONObject> envelopes = new ArrayList<>();
        JSONObject source = root;
        boolean unresolvedEnvelope = false;
        if (source != null) {
            while (true) {
                envelopes.add(source);
                Object nested = source.opt("last_machine_diagnostic");
                if (!(nested instanceof JSONObject child)) {
                    unresolvedEnvelope = nested != null && nested != JSONObject.NULL;
                    break;
                }
                if (envelopes.size() == MAX_ENVELOPES) {
                    unresolvedEnvelope = true;
                    b.truncated = true;
                    break;
                }
                source = child;
            }
        }
        // Do not mistake an unwrapped envelope's metadata for an unavailable original payload.
        if (unresolvedEnvelope) source = null;
        JSONObject progress = object(root, "last_progress");
        if (progress == null && source != null && source.has("session_started_ms")) progress = source;
        boolean machineAvailable = hasDiagnostic(source);
        boolean available = machineAvailable || hasProgress(progress);

        Identity identity = new Identity(b);
        for (JSONObject envelope : envelopes) {
            identity.observe(envelope, "journal_session_started_ms");
            identity.observe(envelope, "session_started_ms");
            JSONObject sample = object(envelope, "last_progress");
            if (sample != null) identity.observe(sample, "session_started_ms");
            identity.metadata(envelope);
            if (sample != null) identity.metadata(sample);
        }
        // A progress sample cannot authenticate a native payload that has no own identity.
        if (machineAvailable && b.positiveLong(source.opt("journal_session_started_ms")) < 0)
            identity.uncertain = true;
        identity.uncertain |= unresolvedEnvelope;
        long reportStarted = identity.conflict ? -1 : identity.started;
        boolean current = available && !identity.conflict && !identity.uncertain
                && reportStarted > 0 && activeSessionStartedMs > 0
                && reportStarted == activeSessionStartedMs;
        String identityStatus = identity.conflict ? "conflict" : current ? "current"
                : !identity.uncertain && reportStarted > 0 && activeSessionStartedMs > 0
                    && reportStarted != activeSessionStartedMs ? "previous" : "unverified";

        JSONObject summary = new JSONObject();
        put(summary, "schema", "reverse-windows-diagnostic-summary-v1");
        put(summary, "summary_truncated", false);
        JSONObject exporter = new JSONObject();
        b.text(exporter, "app_version", exporterVersion, 96);
        if (exporterVersionCode >= 0) put(exporter, "app_version_code", exporterVersionCode);
        b.text(exporter, "application_id", applicationId, 128);
        if (preparedWallMs >= 0) put(exporter, "prepared_at_wall_ms", preparedWallMs);
        put(summary, "exporter", exporter);

        JSONObject report = new JSONObject();
        put(report, "valid_json", root != null);
        put(report, "available", available);
        if (unresolvedEnvelope) put(report, "nested_diagnostic_unavailable", true);
        b.texts(report, source, 80, "schema");
        if (report.has("schema")) put(report, "source_schema", report.remove("schema"));
        if (source != root) b.text(report, "envelope_schema", value(root, "schema"), 80);
        // Version metadata comes from the selected original report, never the exporting APK.
        JSONObject origin = source;
        if (!machineAvailable && progress != null && source == root) origin = progress;
        b.texts(report, origin, 96, "app_version");
        b.numbers(report, origin, "app_version_code");
        b.texts(report, origin, 128, "application_id");
        b.texts(report, origin, 64, "mundo_x_sha");
        if (!report.has("mundo_x_sha"))
            b.text(report, "mundo_x_sha", value(object(source, "ether_arm64"), "mundo_x_source_sha"), 64);
        put(report, "session_started_ms", reportStarted > 0 ? reportStarted : JSONObject.NULL);
        b.numbers(report, object(source, "diagnostic_capture"), "captured_at_wall_ms");
        put(report, "current_session", current);
        put(report, "session_identity_conflict", identity.conflict);
        put(report, "session_identity_status", identityStatus);
        put(summary, "report", report);

        Object timingValue = value(object(object(source, "ram_profile"), "access_pressure"),
                "backing_timing_enabled");
        boolean timingKnown = timingValue instanceof Boolean;
        boolean timingEnabled = Boolean.TRUE.equals(timingValue);
        JSONObject timing = new JSONObject();
        put(timing, "known", timingKnown);
        put(timing, "enabled", timingKnown ? timingEnabled : JSONObject.NULL);
        put(summary, "timing", timing);

        JSONObject p = new JSONObject();
        JSONObject progressSource = progress != null ? progress : source;
        b.texts(p, progressSource, 96, "app_version");
        b.numbers(p, progressSource, "pid", "session_started_ms", "recorded_at_ms",
                "session_steps", "elapsed_ms");
        if (progress == null && !p.has("session_steps"))
            b.numbers(p, object(source, "boot_progress"), "session_steps");
        if (!p.has("session_started_ms"))
            b.number(p, "session_started_ms", value(progressSource, "journal_session_started_ms"));
        b.texts(p, progressSource, 64, "state", "phase", "host_phase");
        b.texts(p, progressSource, 256, "detail");
        section(summary, "progress", p);

        JSONObject machine = new JSONObject();
        JSONObject m = object(source, "machine");
        b.texts(machine, m, 64, "status", "cpu_mode");
        b.texts(machine, m, 24, "rip_hex");
        b.numbers(machine, m, "instructions");
        b.booleans(machine, m, "windows_ready");
        section(summary, "machine", machine);

        b.numberSection(summary, "coverage", object(source, "ether_coverage"),
                "phase_steps", "translated_steps", "interpreted_steps", "batched_steps");
        JSONObject laplace = new JSONObject();
        JSONObject l = object(source, "laplace");
        b.texts(laplace, l, 16, "mode");
        b.numbers(laplace, object(l, "cycles"), "proofs", "repeated_steps", "turns_handed_over",
                "closed_form_answers");
        b.numbers(laplace, object(l, "steps"), "cycle_closed_form");
        section(summary, "laplace", laplace);
        b.numberSection(summary, "execution", object(source, "ether_execution"),
                "last_retired_steps", "mean_retired_steps", "last_active_ns");
        JSONObject cache = new JSONObject();
        JSONObject ether = object(source, "ether_arm64");
        b.numbers(cache, object(ether, "x86_virtual_space"), "translated_block_capacity");
        b.numbers(cache, ether, "translated", "compiled_evictions", "native_compile_ns");
        section(summary, "cache", cache);
        b.numberSection(summary, "worker_timing", object(source, "worker_timing"),
                "diagnostic_us", "diagnostic_capture_us", "diagnostic_snapshots",
                "diagnostic_writes", "diagnostic_write_us", "diagnostic_save_interval_ms", "last_slice_us", "step_us");
        b.numberSection(summary, "frame_delivery", object(source, "frame_delivery"),
                "last_packet_age_ms", "last_applied_age_ms", "applied", "timeouts");
        b.numberSection(summary, "ram", object(source, "ram_profile"),
                "resident_payload_bytes", "resident_budget_bytes", "resident_metadata_bytes");

        // These are recorded configuration/counters, not a measured TSC frequency.
        b.numberSection(summary, "cpu_topology", object(source, "cpu_topology"), "guest_tsc_hz");
        JSONObject irq = new JSONObject();
        b.texts(irq, object(source, "irq"), 64, "clock_source");
        b.numbers(irq, object(source, "irq"), "virtual_clock_hz", "active_clock_elapsed_ns",
                "active_clock_ticks", "lapic_timer_count");
        section(summary, "irq", irq);
        JSONObject hal = new JSONObject();
        JSONObject halSource = object(source, "hal_observed");
        b.numbers(hal, halSource, "acpi_pm_timer_reads", "acpi_pm_timer_ticks", "hpet_ticks",
                "hpet_mmio_reads", "hpet_mmio_writes", "lapic_lvt_timer_written_mask",
                "lapic_initial_count_written_mask", "acpi_pm_timer_reads_since_exit_boot_services",
                "hpet_mmio_reads_since_exit_boot_services");
        b.booleans(hal, halSource, "hpet_enabled");
        section(summary, "hal_observed", hal);
        b.numberSection(summary, "pci_config", object(source, "pci_config"),
                "pci_bus_scan_attempts", "pci_bus_scan_attempts_since_exit_boot_services",
                "write_attempts", "write_attempts_since_exit_boot_services", "writes_routed", "writes_rejected",
                "ecam_reads", "ecam_write_attempts", "ecam_writes_routed", "ecam_writes_rejected");
        JSONObject deadline = new JSONObject();
        b.booleans(deadline, object(source, "tsc_deadline"), "enabled");
        b.numbers(deadline, object(source, "tsc_deadline"), "msr_writes", "expirations", "signals", "armed_mask");
        section(summary, "tsc_deadline", deadline);

        // Optional, bounded scalar view. Older reports stay explicitly absent;
        // the full per-vCPU array remains in the saved diagnostic. Hex strings
        // preserve TSC precision without interpreting uint64 values as doubles.
        JSONObject timers = new JSONObject();
        JSONObject timerSource = object(source, "timer_probe");
        b.texts(timers, timerSource, 64, "schema", "sample_scope", "counter_scope",
                "legacy_irq_scope", "clock_source");
        b.texts(timers, timerSource, 16, "shared_tsc_hex");
        b.numbers(timers, timerSource, "active_clock_elapsed_ns", "active_clock_ticks",
                "board_clock_hz", "board_clock_ticks",
                "configured_tsc_hz", "countdown_clock_hz", "logical_processors", "started_mask",
                "global_enabled_mask", "software_enabled_mask", "masked_mask",
                "countdown_armed_mask", "deadline_armed_mask", "pending_irq_mask", "in_service_irq_mask",
                "countdown_expirations", "countdown_signals", "countdown_irr_latches",
                "deadline_expirations", "deadline_signals", "deadline_irr_latches");
        section(summary, "timer_probe", timers);

        if (b.precisionLimited) put(summary, "numeric_precision_limited", true);
        put(summary, "summary_truncated", b.truncated);
        String shortJson = bounded(summary);
        String version = text(report, "app_version");
        String producer = exporterVersion == null || exporterVersion.isBlank()
                ? "versión desconocida" : b.clip(exporterVersion, 64);
        String state = current ? "Sesión actual verificada" : identityStatus.equals("previous")
                ? "Sesión anterior" : "Sesión no verificada";
        String description = root == null
                ? "JSON de origen no disponible o inválido · " + state
                : (available ? "" : "Sin datos de diagnóstico · ") + state + " · "
                    + (version == null ? "Versión de origen desconocida" : "Diagnóstico " + version);
        description += " · APK exportadora " + producer;
        return new Prepared(json, shortJson, description, timingKnown, timingEnabled, reportStarted, current);
    }

    static boolean copyable(String text) {
        return text != null && text.length() <= MAX_COPY_CHARS && !text.isBlank()
                && text.getBytes(StandardCharsets.UTF_8).length <= MAX_COPY_UTF8_BYTES;
    }

    private static JSONObject object(JSONObject source, String key) {
        return source == null ? null : source.optJSONObject(key);
    }

    private static Object value(JSONObject source, String key) {
        return source == null ? null : source.opt(key);
    }

    private static String text(JSONObject source, String key) {
        Object value = value(source, key);
        return value instanceof String string && !string.isEmpty() ? string : null;
    }

    private static boolean hasDiagnostic(JSONObject source) {
        if (source == null) return false;
        for (String key : new String[]{"machine", "ether_coverage", "ether_execution", "ether_arm64",
                "worker_timing", "ram_profile", "cpu_topology", "irq", "frame_delivery", "hal_observed", "pci_config"})
            if (object(source, key) != null) return true;
        return false;
    }

    private static boolean hasProgress(JSONObject source) {
        return source != null && (source.has("session_started_ms") || source.has("session_steps")
                || source.has("state") || source.has("phase"));
    }

    private static void put(JSONObject destination, String key, Object value) {
        try {
            destination.put(key, value);
        } catch (JSONException invalid) {
            throw new IllegalArgumentException("Invalid summary scalar", invalid);
        }
    }

    private static void section(JSONObject destination, String key, JSONObject value) {
        if (value.length() > 0) put(destination, key, value);
    }

    private static String bounded(JSONObject summary) {
        String encoded = summary.toString();
        if (copyable(encoded)) return encoded;
        put(summary, "summary_truncated", true);
        JSONObject progress = object(summary, "progress");
        if (progress != null) progress.remove("detail");
        // Keep report/exporter identity and timing provenance even for pathological strings.
        for (String optional : new String[]{"ram", "frame_delivery", "execution", "worker_timing", "timer_probe", "laplace",
                "progress", "machine", "cache", "coverage", "tsc_deadline", "irq", "cpu_topology",
                "hal_observed", "pci_config"}) {
            encoded = summary.toString();
            if (copyable(encoded)) return encoded;
            summary.remove(optional);
        }
        // The remaining fixed keys and capped identity strings are below both limits.
        return summary.toString();
    }

    private static final class Builder {
        boolean truncated;
        boolean precisionLimited;

        String clip(String value, int maxChars) {
            int end = Math.min(value.length(), maxChars);
            if (end < value.length() && end > 0 && Character.isHighSurrogate(value.charAt(end - 1))) --end;
            truncated |= end < value.length();
            StringBuilder safe = new StringBuilder(end);
            for (int i = 0; i < end; ++i) {
                char c = value.charAt(i);
                if (Character.isHighSurrogate(c) && i + 1 < end && Character.isLowSurrogate(value.charAt(i + 1))) {
                    safe.append(c).append(value.charAt(++i));
                } else if (Character.isSurrogate(c)) {
                    safe.append('\ufffd');
                    truncated = true;
                } else safe.append(c);
            }
            return safe.toString();
        }

        void text(JSONObject destination, String key, Object value, int maxChars) {
            if (value instanceof String string && !string.isEmpty()) put(destination, key, clip(string, maxChars));
        }

        void texts(JSONObject destination, JSONObject source, int maxChars, String... fields) {
            for (String key : fields) text(destination, key, value(source, key), maxChars);
        }

        void number(JSONObject destination, String key, Object raw) {
            Object number = number(raw);
            if (number != null) put(destination, key, number);
            else if (raw == JSONObject.NULL) put(destination, key, JSONObject.NULL);
        }

        Object number(Object raw) {
            if (raw instanceof Byte || raw instanceof Short || raw instanceof Integer || raw instanceof Long)
                return ((Number) raw).longValue() >= 0 ? raw : null;
            if (raw instanceof Number number) {
                double value = number.doubleValue();
                if (!Double.isFinite(value) || Math.abs(value) > MAX_EXACT_DOUBLE_INTEGER) {
                    // Android's parser uses Double for an integer outside signed 64-bit range.
                    // Its original decimal lexeme is available only in the untouched full JSON.
                    precisionLimited = truncated = true;
                    return null;
                }
                return value >= 0 ? number : null;
            }
            if (raw instanceof String string && decimalInteger(string)) return string;
            return null;
        }

        long positiveLong(Object raw) {
            Object safe = number(raw);
            if (safe instanceof Number number) {
                double value = number.doubleValue();
                long integer = number.longValue();
                return integer > 0 && (number instanceof Long || number instanceof Integer
                        || value == integer) ? integer : -1;
            }
            if (safe instanceof String string) {
                try {
                    long integer = Long.parseLong(string);
                    return integer > 0 ? integer : -1;
                } catch (NumberFormatException ignored) {}
            }
            return -1;
        }

        void numbers(JSONObject destination, JSONObject source, String... fields) {
            for (String key : fields) number(destination, key, value(source, key));
        }

        void booleans(JSONObject destination, JSONObject source, String... fields) {
            for (String key : fields) {
                Object value = value(source, key);
                if (value instanceof Boolean || value == JSONObject.NULL) put(destination, key, value);
            }
        }

        void numberSection(JSONObject destination, String key, JSONObject source, String... fields) {
            JSONObject section = new JSONObject();
            numbers(section, source, fields);
            section(destination, key, section);
        }

        private static boolean decimalInteger(String text) {
            if (text.isEmpty() || text.length() > 40) return false;
            for (int i = 0; i < text.length(); ++i)
                if (text.charAt(i) < '0' || text.charAt(i) > '9') return false;
            return true;
        }
    }

    private static final class Identity {
        final Builder builder;
        long started = -1;
        boolean conflict;
        boolean uncertain;
        String version;
        String application;
        String mundo;
        long versionCode = -1;

        Identity(Builder builder) { this.builder = builder; }

        void observe(JSONObject object, String key) {
            Object raw = value(object, key);
            if (raw == null || raw == JSONObject.NULL) return;
            long value = builder.positiveLong(raw);
            if (value < 0) uncertain = true;
            else if (started > 0 && started != value) conflict = true;
            else started = value;
        }

        void metadata(JSONObject object) {
            version = reconcile(version, text(object, "app_version"));
            application = reconcile(application, text(object, "application_id"));
            mundo = reconcile(mundo, text(object, "mundo_x_sha"));
            mundo = reconcile(mundo, text(VmDiagnosticSummary.object(object, "ether_arm64"), "mundo_x_source_sha"));
            long code = builder.positiveLong(value(object, "app_version_code"));
            if (code > 0) {
                if (versionCode > 0 && versionCode != code) conflict = true;
                versionCode = code;
            }
        }

        private String reconcile(String prior, String next) {
            if (next == null) return prior;
            if (prior != null && !prior.equals(next)) conflict = true;
            return next;
        }
    }
}
