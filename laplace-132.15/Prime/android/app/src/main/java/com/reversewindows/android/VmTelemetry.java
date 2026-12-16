package com.reversewindows.android;

import android.content.res.ColorStateList;
import android.graphics.Typeface;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;

import org.json.JSONArray;
import org.json.JSONObject;

import java.util.Locale;

final class VmTelemetry extends LinearLayout {
    private static final long KIB = 1024;
    private static final long MIB = 1024 * KIB;
    private static final long GIB = 1024 * MIB;
    private static final long PIB = (1L << 20) * GIB;
    private static final String UNKNOWN = "—";

    private enum Category {
        RAM("RAM"), CPU("CPU"), DISK("Disco"), VIDEO("Video");

        final String label;

        Category(String label) {
            this.label = label;
        }
    }

    private final Button[] tabs = new Button[Category.values().length];
    private final TextView caption;
    private final TextView headline;
    private final TextView note;
    private final LinearLayout residentPanel;
    private final TextView resident;
    private final TextView occupancy;
    private final ProgressBar meter;
    private final LinearLayout[] rows = new LinearLayout[43];
    private final TextView[] keys = new TextView[rows.length];
    private final TextView[] values = new TextView[rows.length];

    private Category category = Category.RAM;
    private JSONObject snapshot;
    private JSONObject machine;
    private VmLiveProgress liveProgress;
    private long snapshotSessionStartedWallMs = -1;
    private String mode = "";
    private long steps = -1;
    private long stepRate = -1;
    private long motorRate = -1;
    private final VmStepRate usbRead = new VmStepRate();
    private final VmStepRate efiRead = new VmStepRate();
    private final VmStepRate targetRead = new VmStepRate();
    private final VmStepRate targetWrite = new VmStepRate();
    private final VmStepRate dataRead = new VmStepRate();
    private final VmStepRate dataWrite = new VmStepRate();
    private long efiReadBps, usbReadBps, targetReadBps, targetWriteBps, dataReadBps, dataWriteBps;

    VmTelemetry(MainActivity activity) {
        super(activity);
        setOrientation(VERTICAL);
        int padding = activity.dp(9);
        setPadding(padding, padding, padding, padding);
        setBackground(activity.panel(0x48376560, 10, MainActivity.BORDER));

        LinearLayout tabBar = activity.row(this);
        ((LayoutParams) tabBar.getLayoutParams()).topMargin = activity.dp(4);
        for (Category item : Category.values()) {
            Button tab = activity.action(item.label, false, () -> select(item));
            tab.setTextSize(12);
            tab.setPadding(activity.dp(2), activity.dp(4), activity.dp(2), activity.dp(4));
            activity.weighted(tabBar, tab, item.ordinal() == 0 ? 0 : 4);
            tabs[item.ordinal()] = tab;
        }

        caption = activity.label("", 12, MainActivity.TEXT);
        caption.setTypeface(Typeface.DEFAULT_BOLD);
        activity.add(this, caption, 5);
        headline = activity.label("", 25, MainActivity.ACCENT);
        headline.setTypeface(Typeface.MONOSPACE, Typeface.BOLD);
        headline.setIncludeFontPadding(false);
        addView(headline);
        note = activity.label("", 11, MainActivity.MUTED);
        addView(note);

        residentPanel = new LinearLayout(activity);
        residentPanel.setOrientation(VERTICAL);
        activity.add(this, residentPanel, 5);
        LinearLayout residentHeader = activity.row(residentPanel);
        TextView residentLabel = activity.label("QRAM residente / presupuesto físico", 12, MainActivity.TEXT);
        residentLabel.setTypeface(Typeface.DEFAULT_BOLD);
        residentHeader.addView(residentLabel, new LayoutParams(0, -2, 1));
        occupancy = activity.label("", 11, MainActivity.ERROR);
        occupancy.setTypeface(Typeface.MONOSPACE);
        residentHeader.addView(occupancy);
        resident = activity.label("", 15, MainActivity.TEXT);
        resident.setTypeface(Typeface.MONOSPACE);
        residentPanel.addView(resident);

        meter = new ProgressBar(activity, null, android.R.attr.progressBarStyleHorizontal);
        meter.setIndeterminate(false);
        meter.setMax(1000);
        meter.setProgressTintList(ColorStateList.valueOf(MainActivity.ERROR));
        meter.setProgressBackgroundTintList(ColorStateList.valueOf(0x6688b5b7));
        meter.setContentDescription("Ocupación del presupuesto de RAM residente");
        residentPanel.addView(meter, new LayoutParams(-1, activity.dp(5)));

        for (int index = 0; index < rows.length; index++) {
            LinearLayout row = activity.row(this);
            ((LayoutParams) row.getLayoutParams()).topMargin = activity.dp(3);
            row.setGravity(Gravity.CENTER_VERTICAL);
            TextView key = activity.label("", 11, MainActivity.MUTED);
            row.addView(key, new LayoutParams(0, -2, 1));
            TextView value = activity.label("", 11, MainActivity.TEXT);
            value.setTypeface(Typeface.MONOSPACE);
            value.setGravity(Gravity.END);
            value.setPadding(activity.dp(4), 0, 0, 0);
            row.addView(value, new LayoutParams(-2, -2));
            rows[index] = row;
            keys[index] = key;
            values[index] = value;
        }
        select(Category.RAM);
    }

    private void select(Category next) {
        category = next;
        for (Category item : Category.values()) {
            tabs[item.ordinal()].setSelected(item == category);
        }
        render();
    }

    void update(JSONObject diagnostic, JSONObject guest, String modeName,
                long instructions, long instructionsPerSecond, long motorInstructionsPerSecond,
                boolean executing, long sampleUs) {
        long sessionStarted = number(diagnostic, "journal_session_started_ms");
        if (liveProgress != null && sessionStarted >= 0 &&
                sessionStarted != liveProgress.sessionStartedWallMs()) return;
        snapshot = diagnostic;
        snapshotSessionStartedWallMs = sessionStarted;
        machine = guest;
        mode = modeName;
        if (liveProgress == null) {
            steps = instructions;
            stepRate = instructionsPerSecond;
        }
        motorRate = motorInstructionsPerSecond;
        JSONObject media = diagnostic.optJSONObject("installer_media");
        JSONObject disk = diagnostic.optJSONObject("disk");
        JSONObject data = diagnostic.optJSONObject("data_disk");
        usbReadBps = usbRead.sample(executing, number(media, "usb_bytes"), sampleUs);
        efiReadBps = efiRead.sample(executing, firmwareReadBytes(diagnostic), sampleUs);
        targetReadBps = targetRead.sample(executing, sectorBytes(disk, "read_sectors"), sampleUs);
        targetWriteBps = targetWrite.sample(executing, sectorBytes(disk, "write_sectors"), sampleUs);
        dataReadBps = dataRead.sample(executing, sectorBytes(data, "read_sectors"), sampleUs);
        dataWriteBps = dataWrite.sample(executing, sectorBytes(data, "write_sectors"), sampleUs);
        if (isShown()) render();
    }

    void progress(VmLiveProgress progress) {
        if (progress == null || !progress.isNewerThan(liveProgress)) return;
        boolean replaced = liveProgress != null && liveProgress.sessionId() != progress.sessionId();
        boolean oldDetails = snapshot != null && snapshotSessionStartedWallMs != progress.sessionStartedWallMs();
        if (replaced || oldDetails) clearData();
        liveProgress = progress;
        steps = progress.sessionSteps();
        stepRate = progress.stepsPerSecond();
        if (!isShown()) return;
        if (category == Category.CPU) {
            residentPanel.setVisibility(View.GONE);
            renderCpuProgress();
            if (snapshot == null) showRows(1);
        } else if (replaced || oldDetails) render();
    }

    private void clearData() {
        snapshot = null;
        machine = null;
        snapshotSessionStartedWallMs = -1;
        mode = "";
        steps = stepRate = motorRate = -1;
        usbRead.reset();
        efiRead.reset();
        targetRead.reset();
        targetWrite.reset();
        dataRead.reset();
        dataWrite.reset();
        efiReadBps = usbReadBps = targetReadBps = targetWriteBps = dataReadBps = dataWriteBps = -1;
    }

    void clear() {
        clearData();
        liveProgress = null;
        render();
    }

    void render() {
        residentPanel.setVisibility(snapshot != null && category == Category.RAM ? View.VISIBLE : View.GONE);
        if (snapshot == null) {
            if (liveProgress != null && category == Category.CPU) {
                renderCpuProgress();
                showRows(1);
            } else {
                heading(category.label, UNKNOWN, liveProgress == null ? "Sin sesión" : "Esperando diagnóstico");
                showRows(0);
            }
            return;
        }
        switch (category) {
            case RAM -> renderRam();
            case CPU -> renderCpu();
            case DISK -> renderDisk();
            case VIDEO -> renderVideo();
        }
    }

    private void renderRam() {
        JSONObject ram = snapshot.optJSONObject("ram_profile");
        long usable = number(ram, "usable_bytes", number(machine, "ram_usable_bytes"));
        long used = residentWorkingSet(ram, machine);
        long limit = residentBudget(ram, machine);
        long populated = number(ram, "populated_virtual_bytes");
        boolean knownOccupancy = used >= 0 && limit > 0;
        double ratio = knownOccupancy ? (double) used / limit : 0;
        heading("RAM virtual usada", storage(populated),
                "Capacidad del invitado " + ramCapacity(usable) + " · Páginas con estado");
        put(resident, residentUsage(used, limit));
        put(occupancy, knownOccupancy ? String.format(Locale.getDefault(), "%.1f %%", ratio * 100) : "");
        meter.setVisibility(knownOccupancy ? View.VISIBLE : View.GONE);
        if (knownOccupancy) meter.setProgress((int) Math.round(Math.min(ratio, 1) * 1000));

        int row = 0;
        long busBits = number(ram, "ram_bus_width_bits");
        long busBytes = number(ram, "ram_bus_transfer_bytes");
        if (busBits > 0 && busBytes > 0) {
            metric(row++, "Bus QRAM", busBits + " bits · " + busBytes + " bytes");
        }
        JSONObject caudal = ram == null ? null : ram.optJSONObject("ram_bus_caudal");
        if (caudal != null) {
            metric(row++, "Caudal medido del bus", busCaudal(caudal));
        }
        if (ram != null && ram.has("ram_rule_mode")) {
            metric(row++, "Reglas de RAM", "seeded".equals(ram.optString("ram_rule_mode"))
                    ? "Por semilla · " + ram.optString("ram_seed_hex", UNKNOWN)
                    : "Compactas · fondo cero");
        }
        if (ram != null && ram.has("ram_read32_enabled")) {
            metric(row++, "Lectura compacta de 32 bytes",
                    ram.optBoolean("ram_read32_enabled") ? "Conectada" : "No disponible");
        }
        if (ram != null && ram.optBoolean("ram_read_spans_enabled")) {
            metric(row++, "Lecturas de reglas con semilla",
                    ram.optBoolean("ram_read_spans_session_eligible")
                            ? "Activas en este perfil" : "Disponibles al elegir el perfil por semilla");
        }
        JSONObject transportProbe = snapshot.optJSONObject("ram_transport_probe");
        if (transportProbe != null) {
            metric(row++, "Autoprueba del bus",
                    transportProbe.optBoolean("passed") ? "Correcta" : "No superada");
        }
        metric(row++, "Datos en RAM física", storage(number(ram, "resident_payload_bytes")));
        metric(row++, "Caché en RAM física", storage(number(ram, "resident_cache_bytes")));
        metric(row++, "Metadatos en RAM física", storage(number(ram, "resident_metadata_bytes")));
        metric(row++, "Datos respaldados por referencias a la ISO", storage(number(ram, "iso_reference_bytes")));
        metric(row++, "Páginas virtuales con estado", count(number(ram, "page_state_vectors")));
        metric(row++, "Tope físico configurado", storage(number(ram, "resident_ceiling_bytes")));
        JSONObject pressure = ram == null ? null : ram.optJSONObject("access_pressure");
        if (pressure != null) {
            metric(row++, "Reintentos de memoria / fallos", count(number(pressure, "forced_reclaims"))
                    + " / " + count(number(pressure, "forced_failures")));
            metric(row++, "Mayor demora al liberar espacio",
                    units(number(pressure, "forced_reclaim_max_ns"), 1_000_000, "ms", 2));
        }
        if (ram != null && "file".equals(ram.optString("spill_mode"))) {
            metric(row++, "RAM virtual en respaldo QSSD", storage(number(ram, "spilled_bytes")));
            metric(row++, "Archivo temporal QSSD", storage(number(ram, "spill_file_payload_bytes")));
        }
        showRows(row);
    }

    static void appendRamSummary(StringBuilder text, JSONObject ram) {
        if (ram == null) return;
        text.append("\nRAM virtual · ").append(ramCapacity(number(ram, "usable_bytes")))
                .append("\nRAM residente · ")
                .append(residentUsage(residentWorkingSet(ram, null), residentBudget(ram, null)));
        long busBits = number(ram, "ram_bus_width_bits");
        long busBytes = number(ram, "ram_bus_transfer_bytes");
        if (busBits > 0 && busBytes > 0) {
            text.append("\nBus QRAM · ").append(busBits).append(" bits · ")
                    .append(busBytes).append(" bytes");
        }
        if ("seeded".equals(ram.optString("ram_rule_mode"))) {
            text.append("\nReglas por semilla · ").append(ram.optString("ram_seed_hex", UNKNOWN));
        }
    }

    static long residentWorkingSet(JSONObject ram, JSONObject machine) {
        long workingSet = number(ram, "resident_working_set_bytes");
        if (workingSet >= 0) return workingSet;
        long payload = number(ram, "resident_bytes", number(machine, "ram_allocated_bytes"));
        return payload < 0 ? payload : payload + number(ram, "spill_cache_bytes", 0);
    }

    static long residentBudget(JSONObject ram, JSONObject machine) {
        return number(ram, "resident_budget_bytes",
                number(ram, "backing_budget_bytes", number(machine, "ram_budget_bytes")));
    }

    private static String residentUsage(long used, long limit) {
        return units(used, MIB, "MiB", 1) + " / " + units(limit, MIB, "MiB", 1);
    }

    private static String ramCapacity(long bytes) {
        if (bytes >= GIB && bytes % GIB == 0) return units(bytes, GIB, "GiB", 0);
        return storage(bytes);
    }

    private void renderCpuProgress() {
        // Use the same observation for the numerator and elapsed time. Only the
        // session clock advances between observations; guest steps never do.
        long elapsed = liveProgress == null ? number(snapshot, "elapsed_ms")
                : liveProgress.elapsedAt(liveProgress.sampleElapsedMs());
        long sessionRate = elapsed > 0 && steps >= 0 ? Math.round(steps * 1000.0 / elapsed) : -1;
        String modeLabel = mode.isEmpty() ? "Esperando datos de la máquina" : mode;
        if (stepRate >= 0) {
            String active = motorRate >= 0 ? (liveProgress == null ? "Dentro del motor " : "Motor, última muestra ")
                    + formatRate(motorRate) + " pasos/s · " : "";
            heading("Pasos/s en tiempo real", formatRate(stepRate),
                    active + "Desde el inicio " + formatRate(sessionRate) + " pasos/s · " + modeLabel);
        } else {
            heading("Pasos/s desde el inicio", formatRate(sessionRate), modeLabel);
        }
        metric(0, "Pasos x86 de la sesión", count(steps));
    }

    private void renderCpu() {
        renderCpuProgress();
        JSONObject ether = snapshot.optJSONObject("ether_arm64");
        JSONObject topology = snapshot.optJSONObject("cpu_topology");
        long nativeSteps = number(topology, "phase_ether_arm64_steps");
        metric(1, nativeSteps >= 0 ? "Pasos Éter ARM64 de la fase" : "Pasos Éter ARM64 de la vCPU de arranque",
                count(nativeSteps >= 0 ? nativeSteps : number(ether, "guest_steps")));
        metric(2, "Pasos proyectados por vectores", count(number(topology, "phase_projected_steps")));
        metric(3, "Bloques encadenados en paralelo", count(number(topology, "parallel_register_continuations")));
        metric(4, "vCPU iniciadas / configuradas", count(number(topology, "started")) + " / "
                + count(number(topology, "logical_processors")));
        metric(5, "Reloj TSC del invitado", frequency(number(topology, "guest_tsc_hz")));
        metric(6, "Núcleos × hilos invitados", count(number(topology, "cores")) + " × "
                + count(number(topology, "threads_per_core")));
        JSONObject host = snapshot.optJSONObject("host_cpu");
        long threads = number(host, "hint_threads", 0);
        String hint = switch (host == null ? "" : host.optString("hint_state")) {
            case "ACTIVE" -> threads == 1 ? "1 hilo" : count(threads) + " hilos";
            case "VM_THREAD_ONLY" -> "Hilo principal de Prime";
            case "THERMAL" -> "Solicitud suspendida por temperatura";
            case "THERMAL_UNAVAILABLE" -> "En espera de lectura térmica";
            case "NOT_GRANTED" -> "Android no concedió la solicitud · Reintento automático";
            case "REPORT_FAILED" -> "Sesión de rendimiento perdida · Reintento automático";
            default -> "Inactiva";
        };
        metric(7, "Solicitud a Android", hint);
        JSONObject loops = snapshot.optJSONObject("ether_next");
        int row = 8;
        JSONObject identity = snapshot.optJSONObject("processor_identity");
        if (identity != null) {
            metric(row++, "Identidad ante Windows", processorIdentity(identity));
            metric(row++, "Lecturas del reloj del procesador", count(number(identity, "identity_timestamp_reads")));
        }
        JSONObject state = snapshot.optJSONObject("mundo_x_state");
        if (state != null) {
            JSONObject adopted = state.optJSONObject("ram_adoption");
            JSONObject waits = state.optJSONObject("causal_wait");
            if (adopted != null)
                metric(row++, "Disco a memoria sin fabricar bytes", count((number(adopted, "constant_bytes")
                        + number(adopted, "pattern_bytes") + number(adopted, "seed_bytes")
                        + number(adopted, "reference_bytes")) >> 10) + " KiB · fabricados "
                        + count(number(adopted, "produced_bytes") >> 10) + " KiB");
            if (waits != null)
                metric(row++, "Esperas causales", count(number(waits, "parks")) + " · turnos no gastados "
                        + count(number(waits, "polls_while_parked")));
            JSONObject evolution = state.optJSONObject("evolution");
            if (evolution != null) {
                JSONObject zeros = evolution.optJSONObject("zero_regions");
                metric(row++, "Laplace calcula", count(number(evolution, "counting_loops_answered"))
                        + " cuentas · " + count(number(evolution, "steps_not_executed")) + " pasos sin ejecutar");
                if (zeros != null)
                    metric(row++, "Ceros por región", count(number(zeros, "regions")) + " regiones · "
                            + count(number(zeros, "region_pages")) + " páginas");
            }
            JSONObject composer = state.optJSONObject("composer");
            if (composer != null)
                metric(row++, "Compositor de leyes", count(number(composer, "laws_composed")) + " leyes · "
                        + count(number(composer, "loops_resolved")) + " ciclos · "
                        + count(number(composer, "steps_not_executed")) + " pasos sin ejecutar");
        }
        JSONObject composer = state == null ? null : state.optJSONObject("composer");
        if (composer != null && composer.has("binary_doubling_steps"))
            metric(row++, "Ciclos con escala binaria · pasos por ley", count(number(composer, "binary_doubling_steps")));
        JSONObject memory = composer == null ? null : composer.optJSONObject("memory");
        if (memory != null) {
            metric(row++, "Memoria por ley · relleno / copia",
                    count(number(memory, "fill_bytes")) + " / " + count(number(memory, "copy_bytes")) + " B");
            metric(row++, "Páginas enteras por ley", count(number(memory, "whole_pages")));
        }
        JSONObject operators = loops == null ? null : loops.optJSONObject("mundo_x_operator_steps");
        if (operators != null) {
            metric(row++, "SHA-256 por bloques · pasos", count(number(operators, "sha256_block")));
            metric(row++, "Cadenas MULX / ADX · pasos", count(number(operators, "mulx_adx_chain")));
            if (operators.has("laplace_ci_row"))
                metric(row++, "CI.dll · pasos de Laplace", count(number(operators, "laplace_ci_row")));
            else
                metric(row++, "CI.dll · pasos de InfiniteCore", count(number(operators, "infinite_core_ci_row")));
        }
        if (loops != null && loops.has("ci_laplace_row_ends")) {
            metric(row++, "CI.dll · finales de fila", count(number(loops, "ci_laplace_row_ends")));
            metric(row++, "CI.dll · entradas anticipadas", count(number(loops, "ci_laplace_entry_hits")));
            metric(row++, "CI.dll · turnos de 16 a 31 pasos", count(number(loops, "ci_laplace_short_grants")));
            metric(row++, "Laplace · pasos de producto y corrección", count(number(loops, "laplace_word_steps")));
        }
        if (loops != null && (loops.has("laplace_native_wide_products_boot") || loops.has("laplace_joint_wide_products_boot"))) {
            String prefix = loops.has("laplace_native_wide_products_boot") ? "laplace_native_wide_products_" : "laplace_joint_wide_products_";
            long products = number(loops, prefix + "boot")
                    + number(loops, prefix + "secondary");
            long carries = number(loops, "laplace_carry_words_boot")
                    + number(loops, "laplace_carry_words_secondary");
            metric(row++, "Laplace · productos de 128 bits", count(products));
            metric(row++, "Laplace · operaciones con acarreo", count(carries));
        }
        JSONObject execution = snapshot.optJSONObject("ether_execution");
        metric(row++, "Objetivo virtual del motor", frequency(number(execution, "target_virtual_cycles_per_second")));
        if (number(execution, "windows", 0) > 0) {
            metric(row++, "Pasos por ventana · media / pico", count(number(execution, "mean_retired_steps"))
                    + " / " + count(number(execution, "peak_retired_steps")));
        }
        JSONObject coverage = snapshot.optJSONObject("ether_coverage");
        if (number(coverage, "interpreter_blocks") >= 0) {
            metric(row++, "Bloques del intérprete", count(number(coverage, "interpreter_blocks")));
            metric(row++, "Pasos interpretados en bloque", count(number(coverage, "interpreter_decoded_steps")));
            metric(row++, "Mayor tanda decodificada", count(number(coverage, "interpreter_largest_decoded_batch_steps"))
                    + " / " + count(number(coverage, "interpreter_decoded_batch_limit_steps")) + " pasos");
            metric(row++, "Pasos proyectados por bits", count(number(coverage, "interpreter_bitwise_projected_steps")));
        }
        if (number(loops, "loop_time_samples", 0) > 0) {
            metric(row++, "Último bloque Éter muestreado", units(number(loops, "loop_last_ns"), 1_000_000, "ms", 6)
                    + " · " + count(number(loops, "loop_last_steps")) + " pasos");
        }
        if (number(topology, "off_bus_ram_steps") >= 0) {
            metric(row++, "Pasos de RAM ejecutados fuera del bus", count(number(topology, "off_bus_ram_steps")));
            metric(row++, "Bloques de RAM descartados por conflicto", count(number(topology, "ram_view_conflicts")));
        }
        long samples = number(topology, "sampled_bus_grants", 0);
        if (samples > 0) {
            long busy = number(topology, "sampled_bus_contentions", 0);
            metric(row++, "Intentos con bus ocupado (muestra)", count(busy) + " / " + count(samples));
            if (busy > 0) {
                metric(row++, "Espera media al encontrar el bus ocupado",
                        units(number(topology, "sampled_bus_wait_ns") / busy, 1_000_000, "ms", 6));
            }
        }
        // Laplace: closed cycles it proved, and what it did with them.
        JSONObject laplace = snapshot.optJSONObject("laplace");
        JSONObject cycles = laplace == null ? null : laplace.optJSONObject("cycles");
        if (cycles != null && row + 2 <= rows.length) {
            String mode = switch (laplace.optString("mode")) {
                case "act" -> "Activo";
                case "observe" -> "Solo observa";
                default -> "Apagado";
            };
            metric(row++, "Laplace · ciclos probados", mode + " · " + count(number(cycles, "proofs"))
                    + " en " + count(number(cycles, "processors_with_proofs")) + " vCPU");
            metric(row++, "Laplace · turnos cedidos / pasos saltados", count(number(cycles, "turns_handed_over"))
                    + " / " + count(number(laplace.optJSONObject("steps"), "cycle_closed_form")));
        }
        // What Windows handed to user-mode exception handlers. The severe
        // list keeps the errors apart from thousands of handled exceptions;
        // its last entry is the line worth reading after a failure.
        JSONObject exceptions = snapshot.optJSONObject("windows_user_exceptions");
        if (exceptions != null && row + 2 <= rows.length) {
            metric(row++, "Excepciones de usuario en Windows", exceptions.optBoolean("dispatcher_resolved")
                    ? exceptions.optString("total", UNKNOWN) + " · graves " + exceptions.optString("severe_total", "0")
                    : "En espera del núcleo de Windows");
            JSONObject error = lastError(exceptions.optJSONArray("severe"));
            if (error == null) error = lastError(exceptions.optJSONArray("events"));
            if (error != null) {
                String module = error.optString("module");
                String offset = shortHex(error.optString("module_offset"));
                metric(row++, "Último error de usuario", error.optString("code")
                        + (module.isEmpty() ? " en " + error.optString("address") : " en " + module + "+" + offset)
                        + imageSuffix(error));
            }
        }
        // The same access violation handed back as a status by a system call
        // that could not use a buffer of its caller.
        JSONObject services = snapshot.optJSONObject("windows_service_failures");
        JSONArray serviceEvents = services == null ? null : services.optJSONArray("events");
        if (serviceEvents != null && serviceEvents.length() > 0 && row + 1 <= rows.length) {
            JSONObject last = serviceEvents.optJSONObject(serviceEvents.length() - 1);
            if (last != null) {
                long service = last.optLong("service", -1);
                String module = last.optString("module");
                metric(row++, "Llamadas al sistema con 0xC0000005", services.optString("total", UNKNOWN)
                        + " · última " + (service < 0 ? "?" : "#" + Long.toHexString(service))
                        + (module.isEmpty() ? " desde " + last.optString("caller")
                                            : " desde " + module + "+" + shortHex(last.optString("module_offset")))
                        + imageSuffix(last));
            }
        }
        showRows(row);
    }

    private static JSONObject lastError(JSONArray events) {
        for (int index = events == null ? -1 : events.length() - 1; index >= 0; index--) {
            JSONObject event = events.optJSONObject(index);
            if (event != null && event.optString("code").startsWith("0xc")) return event;
        }
        return null;
    }

    private static String shortHex(String value) {
        return value.replaceFirst("^0x0+(?=[0-9a-f])", "0x");
    }

    private static String imageSuffix(JSONObject event) {
        String image = event.optString("image");
        image = image.substring(image.lastIndexOf('\\') + 1);
        return image.isEmpty() ? "" : " · " + image;
    }

    static String formatRate(long stepsPerSecond) {
        return stepsPerSecond >= 1_000_000
                ? units(stepsPerSecond, 1_000_000, "M", 2) : count(stepsPerSecond);
    }

    private static long sectorBytes(JSONObject disk, String field) {
        long sectors = number(disk, field);
        return sectors < 0 || sectors > Long.MAX_VALUE / 512 ? -1 : sectors * 512;
    }

    private void renderDisk() {
        JSONObject disk = snapshot.optJSONObject("disk");
        JSONObject uefi = snapshot.optJSONObject("uefi_boot");
        JSONObject installer = snapshot.optJSONObject("installer_media");
        String bus = qssdInterface(snapshot);
        JSONObject controller = qssdController(snapshot);
        boolean usb = installer != null && "usb3".equals(installer.optString("transport"));
        int row = 0;
        if (usb) {
            heading("ISO por USB 3.0", storage(number(snapshot, "iso_bytes")),
                    installer.optBoolean("usb_configured") ? "xHCI activo" : "Acceso del firmware por UEFI");
            metric(row++, "Lectura de la ISO por UEFI", storage(firmwareReadBytes(snapshot)));
            metric(row++, "Caudal actual del firmware", units(efiReadBps, MIB, "MiB/s", 2));
            metric(row++, "Lectura por el controlador xHCI", storage(number(installer, "usb_bytes")));
            if (installer.optBoolean("usb_configured"))
                metric(row++, "Caudal actual por xHCI", units(usbReadBps, MIB, "MiB/s", 2));
        } else {
            heading("QSSD de sistema", storage(number(disk, "logical_bytes")), "Interfaz " + bus);
        }
        if (disk != null && number(disk, "logical_bytes", 0) > 0) {
            if (usb) metric(row++, "Capacidad lógica del QSSD", storage(number(disk, "logical_bytes")));
            metric(row++, "Estado de " + bus, qssdControllerState(snapshot));
            metric(row++, "QSSD leído por UEFI", storage(number(uefi, "qssd_block_bytes")));
            metric(row++, "QSSD leído / escrito por " + bus, storage(sectorBytes(disk, "read_sectors"))
                    + " / " + storage(sectorBytes(disk, "write_sectors")));
            metric(row++, "Caudal de lectura / escritura por " + bus, units(targetReadBps, MIB, "MiB/s", 2)
                    + " / " + units(targetWriteBps, MIB, "MiB/s", 2));
            metric(row++, "Comandos / errores", count(number(controller, "commands")) + " / "
                    + count(number(controller, "errors")));
            metric(row++, "Tamaño del archivo QSSD en el teléfono", storage(number(disk, "physical_bytes")));
        }
        JSONObject dataDisk = snapshot.optJSONObject("data_disk");
        if (dataDisk != null) {
            metric(row++, "QSSD de datos · capacidad lógica", storage(number(dataDisk, "logical_bytes")));
            metric(row++, "QSSD de datos · lectura / escritura", units(dataReadBps, MIB, "MiB/s", 2)
                    + " / " + units(dataWriteBps, MIB, "MiB/s", 2));
        }
        showRows(row);
    }

    static String qssdInterface(JSONObject snapshot) {
        JSONObject disk = snapshot.optJSONObject("disk");
        return switch (disk == null ? "" : disk.optString("transport")) {
            case "ahci" -> "SATA AHCI";
            case "nvme" -> "NVMe";
            case "ata-pio" -> "IDE";
            default -> UNKNOWN;
        };
    }

    static JSONObject qssdController(JSONObject snapshot) {
        JSONObject ahci = snapshot.optJSONObject("qssd_ahci");
        return ahci == null ? snapshot.optJSONObject("qssd_nvme") : ahci;
    }

    static String qssdControllerState(JSONObject snapshot) {
        JSONObject controller = qssdController(snapshot);
        if (controller == null) return UNKNOWN;
        return controller.optBoolean("ready") || controller.optLong("identifies") > 0
                ? "Controlador invitado activo" : "Conectado";
    }

    static long firmwareReadBytes(JSONObject snapshot) {
        JSONObject firmware = snapshot.optJSONObject("uefi_boot");
        return firmware == null ? -1 : number(firmware, "block_bytes", 0) + number(firmware, "file_bytes", 0);
    }

    static String bootPhase(JSONObject snapshot) {
        JSONObject firmware = snapshot.optJSONObject("uefi_boot");
        if (firmware == null) return "Preparando VM";
        if (firmware.optBoolean("loader_returned")) return "Cargador EFI finalizado";
        if (firmware.optBoolean("exited_boot_services")) return "Control del invitado";
        return number(firmware, "loader_image_bytes", 0) > 0 ? "Cargador EFI" : "Firmware UEFI";
    }

    private void renderVideo() {
        JSONObject gpu = snapshot.optJSONObject("guest_gpu");
        JSONObject vbe = snapshot.optJSONObject("vbe");
        JSONObject host = snapshot.optJSONObject("host_vbe");
        String backend = host == null ? "" : host.optString("last_backend");
        String renderer = gpu == null ? "" : gpu.optString("renderer");
        JSONObject uefi = snapshot.optJSONObject("uefi_boot");
        boolean gop = uefi != null && uefi.optBoolean("gop_active");
        JSONObject display = gpu == null ? null : gpu.optJSONObject("display");
        boolean c08Display = display != null && display.optBoolean("owned");
        heading("Resolución del invitado", c08Display
                ? display.optInt("width") + " × " + display.optInt("height") : resolution(machine),
                c08Display ? "Pantalla C08" : gop ? "UEFI GOP" : machine.optString("video_kind"));
        metric(0, "Cuadros del invitado", count(number(vbe, "frames")));
        metric(1, "Framebuffer del invitado", "vbe32".equals(machine.optString("video_kind"))
                ? storage(number(machine, "video_bytes")) : UNKNOWN);
        metric(2, "Último dibujo en Android", switch (backend) {
            case "render_nodes" -> "HWUI por franjas";
            case "hardware_canvas" -> "Canvas acelerado";
            case "software_canvas" -> "Canvas por software";
            default -> UNKNOWN;
        });
        metric(3, "Reloj virtual de la GPU C08", frequency(number(gpu, "virtual_clock_hz")));
        metric(4, "VRAM lógica C08", units(number(gpu, "logical_vram_bytes"), 1_000_000_000, "GB", 1));
        metric(5, "Caché VRAM residente C08", storage(number(gpu, "resident_vram_bytes")));
        metric(6, "Dibujos 3D completados por C08", count(number(gpu, "draws")));
        if (renderer.isEmpty() && number(gpu, "draw_requests") == 0 &&
                number(gpu, "scheduler_submissions") == 0) renderer = "Sin solicitudes";
        metric(7, "GPU anfitriona (GLES)", renderer.isEmpty() ? UNKNOWN : renderer);
        if (gpu == null || !gpu.has("qssd_ready")) { showRows(8); return; }
        metric(8, "Caché de captura de vídeo", storage(number(vbe, "scanout_cache_bytes")));
        metric(9, "Respaldo qSSD de VRAM", gpu.optBoolean("qssd_ready")
                ? storage(number(gpu, "qssd_backing_bytes")) : "No disponible");
        metric(10, "Reloj virtual de VRAM", frequency(number(gpu, "vram_clock_hz")));
        JSONObject quantum = gpu.optJSONObject("quantum_vram");
        metric(11, "Bytes de base Éter guardados / restaurados", storage(number(quantum, "saved_bytes"))
                + " / " + storage(number(quantum, "restored_bytes")));
        if (!gpu.has("renderer_ready_at_power_on")) { showRows(12); return; }
        metric(12, "GLES al encender la placa", gpu.optBoolean("renderer_ready_at_power_on")
                ? "Listo antes de la primera instrucción" : "Sin preparar");
        metric(13, "Estados compartidos guardados / restaurados", count(number(quantum, "state_saves"))
                + " / " + count(number(quantum, "state_restores")));
        metric(14, "Último estado Éter transferido", storage(number(quantum, "last_state_bytes")));
        if (!gpu.has("backend_frames")) { showRows(15); return; }
        metric(15, "Cuadros enviados a GLES / reutilizados", count(number(gpu, "backend_frames"))
                + " / " + count(number(gpu, "replayed_frames")));
        metric(16, "Lecturas de píxeles evitadas", storage(number(gpu, "avoided_readback_bytes")));
        metric(17, "Triángulos omitidos por la máscara Éter", count(number(gpu, "ether_mask_rejected_triangles")));
        if (host == null || !host.has("background_pixels_skipped")) { showRows(18); return; }
        metric(18, "Píxeles de fondo omitidos", count(number(host, "background_pixels_skipped")));
        JSONObject pci = gpu.optJSONObject("pci");
        if (pci == null) { showRows(19); return; }
        metric(19, "GPU invitada PrimeVGC", String.format(Locale.ROOT, "PCI %04X:%04X",
                pci.optInt("vendor_id"), pci.optInt("device_id")));
        metric(20, "Lecturas del invitado PCI / BAR", count(number(pci, "id_reads"))
                + " / " + count(number(pci, "bar_magic_reads")));
        JSONObject delivery = snapshot.optJSONObject("frame_delivery");
        if (delivery == null) { showRows(21); return; }
        metric(21, "Cuadros entregados a la consola", count(number(delivery, "applied")));
        metric(22, "Reintentos por espera de vídeo", count(number(delivery, "timeouts")));
        JSONObject effects = gpu.optJSONObject("effects");
        if (effects == null) { showRows(23); return; }
        metric(23, "Población lógica de efectos", effects.optString("logical_population", UNKNOWN));
        metric(24, "Efectos dibujados / agrupados", count(number(effects, "submitted"))
                + " / " + count(number(effects, "merged")));
        if (display == null) { showRows(25); return; }
        metric(25, "Salida del monitor", c08Display ? "C08 · superficie propia" : "Framebuffer de arranque");
        metric(26, "Memoria de pantalla C08", storage(number(display, "resident_bytes")));
        metric(27, "Bytes escritos a pantalla C08", storage(number(display, "bar_write_bytes")));
        JSONObject pnp = snapshot.optJSONObject("windows_pnp");
        JSONObject gpuNode = pnp == null ? null : pnp.optJSONObject("gpu");
        String service = gpuNode == null ? "" : gpuNode.optString("service", "");
        metric(28, "Controlador de la GPU en Windows", gpuNode == null ? "Sin datos PnP"
                : service.isEmpty() ? "Sin servicio asignado" : service);
        metric(29, "Problema PnP de la GPU", gpuNode == null ? UNKNOWN
                : String.format(Locale.ROOT, "%d · estado 0x%08X",
                        gpuNode.optInt("problem"), gpuNode.optLong("problem_status")));
        showRows(30);
    }

    private void heading(String title, String value, String hint) {
        put(caption, title);
        put(headline, value);
        put(note, hint);
        note.setVisibility(hint.isEmpty() ? View.GONE : View.VISIBLE);
    }

    private void metric(int index, String name, String value) {
        put(keys[index], name);
        put(values[index], value);
    }

    private void showRows(int count) {
        for (int index = 0; index < rows.length; index++) {
            rows[index].setVisibility(index < count ? View.VISIBLE : View.GONE);
        }
    }

    private static void put(TextView view, String value) {
        if (!TextUtils.equals(view.getText(), value)) view.setText(value);
    }

    static long number(JSONObject object, String key) {
        return number(object, key, -1);
    }

    static long number(JSONObject object, String key, long fallback) {
        return object == null ? fallback : object.optLong(key, fallback);
    }

    // The largest transfer measured on this device: what the host's copy and
    // the 512-bit mover carry, and up to what size the bulk mover is in use.
    static String busCaudal(JSONObject caudal) {
        JSONArray transfers = caudal.optJSONArray("caudal_transfers");
        JSONObject largest = transfers == null ? null : transfers.optJSONObject(transfers.length() - 1);
        if (largest == null) return UNKNOWN;
        return String.format(Locale.getDefault(), "Anfitrión %.1f GiB/s · 512 bits %.1f GiB/s · masivo hasta %s",
                largest.optLong("host_mib_s") / 1024.0, largest.optLong("bus512_mib_s") / 1024.0,
                storage(caudal.optLong("caudal_bulk512_limit_bytes")));
    }

    // What the processor told Windows it is: always a physical one.
    static String processorIdentity(JSONObject identity) {
        String level = switch (identity.optInt("identity_level", -1)) {
            case 0 -> "Clásica";
            case 1, 2, 3 -> "Nivel " + identity.optInt("identity_level");
            case 4 -> "Nacido hoy";
            default -> "A medida";
        };
        return level + " · familia " + identity.optInt("identity_family") + ", modelo "
                + identity.optInt("identity_model") + ", revisión " + identity.optInt("identity_stepping");
    }

    static String count(long value) {
        return value < 0 ? UNKNOWN : String.format(Locale.getDefault(), "%,d", value);
    }

    private static String formatted(long value, long divisor, int decimals) {
        return value < 0 ? UNKNOWN : String.format(Locale.getDefault(), "%,." + decimals + "f",
                (double) value / divisor);
    }

    private static String units(long value, long divisor, String name, int decimals) {
        return value < 0 ? UNKNOWN : formatted(value, divisor, decimals) + " " + name;
    }

    private static String frequency(long hz) {
        if (hz >= 1_000_000_000_000L) return units(hz, 1_000_000_000_000L, "THz", 1);
        if (hz >= 1_000_000_000L) return units(hz, 1_000_000_000L, "GHz", 3);
        return units(hz, 1_000_000, "MHz", 2);
    }

    static String storage(long bytes) {
        if (bytes >= PIB) return units(bytes, PIB, "PiB", 1);
        if (bytes >= GIB) return units(bytes, GIB, "GiB", 1);
        if (bytes >= MIB) return units(bytes, MIB, "MiB", 1);
        if (bytes >= KIB) return units(bytes, KIB, "KiB", 1);
        return bytes < 0 ? UNKNOWN : count(bytes) + " B";
    }

    static String resolution(JSONObject machine) {
        long width = number(machine, "video_width");
        long height = number(machine, "video_height");
        return width > 0 && height > 0 ? width + " × " + height : UNKNOWN;
    }

    static String duration(long milliseconds) {
        if (milliseconds < 0) return UNKNOWN;
        long seconds = milliseconds / 1000;
        return String.format(Locale.getDefault(), "%02d:%02d:%02d",
                seconds / 3600, seconds / 60 % 60, seconds % 60);
    }
}
