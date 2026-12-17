package com.reversewindows.android;

import android.annotation.TargetApi;
import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.Context;
import android.os.Build;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Process;
import android.os.SystemClock;
import android.util.AtomicFile;
import android.util.Base64;
import android.util.Base64OutputStream;
import android.util.Log;

import org.json.JSONException;
import org.json.JSONObject;

import java.io.DataInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.text.NumberFormat;

/** Stores a small observation of the guest, including when the VM or UI thread is blocked. */
final class VmProgressJournal {
    static final String SCHEMA = "reverse-windows-vm-progress-v1";
    private static final String TAG = "ReverseWindows";
    private static final long SAMPLE_MS = 2_000, DELAY_MS = 15_000;
    // Native-order record shared with pci_config_write_journal.hpp.
    private static final long PCI_WRITE_MAGIC = 0x5257504349573031L;
    private static final int PCI_WRITE_RECORD_BYTES = 7 * Long.BYTES;
    private static VmProgressJournal instance;

    enum State {
        STARTING("Abriendo la máquina virtual", true),
        RUNNING("Invitado en ejecución", true),
        WAITING_KEY("BIOS espera una tecla", true),
        WAITING_RAM("Esperando memoria disponible", true),
        WAITING_IRQ("El invitado espera una interrupción", true),
        CONSOLE_PAUSE("Pausa desde la consola", true),
        NOTIFICATION_PAUSE("Pausa desde la notificación", true),
        BACKGROUND_PAUSE("Pausa al salir de la consola", true),
        STOPPING("Guardando el QSSD y apagando la máquina", true),
        USER_STOP("Máquina apagada desde la consola", false),
        GUEST_STOP("El invitado se detuvo", false),
        SERVICE_STOP("Android detuvo el servicio de sesión", false),
        FAULT("Fallo de la máquina virtual", false);

        final String label;
        final boolean sessionOpen;
        State(String label, boolean sessionOpen) {
            this.label = label;
            this.sessionOpen = sessionOpen;
        }
    }

    enum Phase {
        OPENING("apertura de la ISO o el QSSD"),
        CPU("ejecución del invitado"),
        MEMORY("mantenimiento de memoria"),
        VIDEO("captura de video"),
        DIAGNOSTIC("lectura del diagnóstico"),
        FLUSH("confirmación de escrituras del QSSD");

        final String label;
        Phase(String label) { this.label = label; }
    }

    enum HostPhase { DIAGNOSTIC, IDLE }

    record Recovery(String text, String json) {}

    static final class Run {
        final long startedWall = System.currentTimeMillis();
        final int pid = Process.myPid();
        final int source;
        volatile State state = State.STARTING;
        volatile Phase phase = Phase.OPENING;
        volatile HostPhase hostPhase = HostPhase.IDLE;
        volatile Phase faultPhase;
        volatile long steps, phaseAt, lastAdvance;
        volatile ActivityManager.MemoryInfo memoryAtFault;
        volatile String detail = "";

        Run(int source) {
            this.source = source;
            phaseAt = lastAdvance = SystemClock.uptimeMillis();
        }

        void beginPhase(Phase next) {
            phaseAt = SystemClock.uptimeMillis();
            phase = next;
        }

        void retired(long delta, long now) {
            if (delta != 0) {
                steps += delta;
                lastAdvance = now;
            }
        }

        Phase recordedPhase(State observed) {
            return observed == State.FAULT ? faultPhase : phase;
        }

        String notice(long now) {
            Phase stage = phase;
            long phaseMs = now - phaseAt;
            State observed = state;
            if (stage != null && observed.sessionOpen && phaseMs >= DELAY_MS)
                return "Sin respuesta en " + stage.label + " · " + phaseMs / 1_000 + " s\n" + stepLabel(steps);
            if (observed == State.RUNNING) {
                if (now - lastAdvance >= DELAY_MS)
                    return "Sin nuevos pasos desde hace " + (now - lastAdvance) / 1_000 + " s\n" + stepLabel(steps);
                return "";
            }
            String reason = detail.isEmpty() ? observed.label : observed.label + " · " + detail;
            return reason + "\n" + stepLabel(steps);
        }
    }

    private final Context context;
    private final AtomicFile file;
    private final File pciWriteJournal;
    private final Handler writer;
    private final Runnable sample = this::sample;
    private volatile Run current;
    // Owned by the journal's writer thread.
    private Run lastRun;
    private long lastSteps = -1;
    private State lastState;
    private Phase lastPhase;
    private HostPhase lastHostPhase;
    private String lastDetail = "";

    static synchronized VmProgressJournal get(Context context) {
        if (instance == null) instance = new VmProgressJournal(context.getApplicationContext());
        return instance;
    }

    private VmProgressJournal(Context context) {
        this.context = context;
        file = new AtomicFile(new File(context.getFilesDir(), "ultimo-avance-vm.json"));
        pciWriteJournal = new File(context.getFilesDir(), "ultimo-pci-vm.bin");
        HandlerThread thread = new HandlerThread("reverse-windows-progress", Process.THREAD_PRIORITY_BACKGROUND);
        thread.start();
        writer = new Handler(thread.getLooper());
    }

    String pciWriteJournalPath() { return pciWriteJournal.getAbsolutePath(); }

    private JSONObject pciAttemptsFor(JSONObject progress) {
        byte[] bytes = new byte[PCI_WRITE_RECORD_BYTES];
        try (DataInputStream input = new DataInputStream(new FileInputStream(pciWriteJournal))) {
            input.readFully(bytes);
            ByteBuffer data = ByteBuffer.wrap(bytes).order(ByteOrder.nativeOrder());
            if (data.getLong() != PCI_WRITE_MAGIC
                    || data.getLong() != progress.optLong("session_started_ms", -1)
                    || data.getLong() != progress.optInt("pid", -1)) return null;
            return new JSONObject().put("gpu", data.getLong()).put("nvme", data.getLong())
                    .put("xhci", data.getLong()).put("other", data.getLong());
        } catch (IOException | JSONException error) {
            return null;
        }
    }

    Run start(int source) {
        Run run = new Run(source);
        current = run;
        // Establish the recovery ticket before the first native window.
        if (persistSnapshot(run, 0, State.STARTING, Phase.OPENING, ""))
            writer.postDelayed(sample, SAMPLE_MS);
        else saveSoon(run);
        return run;
    }

    void saveSoon(Run run) {
        if (run != null && run == current) writer.post(sample);
    }

    private void sample() {
        writer.removeCallbacks(sample);
        Run run = current;
        if (run == null) return;
        long steps = run.steps;
        State state = run.state;
        Phase phase = run.recordedPhase(state);
        HostPhase hostPhase = run.hostPhase;
        String detail = run.detail;
        if (run != lastRun || steps != lastSteps || state != lastState || phase != lastPhase ||
                hostPhase != lastHostPhase ||
                !detail.equals(lastDetail)) {
            if (persistSnapshot(run, steps, state, phase, detail)) {
                lastRun = run;
                lastSteps = steps;
                lastState = state;
                lastPhase = phase;
                lastHostPhase = hostPhase;
                lastDetail = detail;
            }
        }
        if (run.state.sessionOpen) writer.postDelayed(sample, SAMPLE_MS);
    }

    private boolean persistSnapshot(Run run, long steps, State state, Phase phase, String detail) {
        try {
            byte[] bytes = snapshot(run, steps, state, phase, detail)
                    .toString().getBytes(StandardCharsets.UTF_8);
            synchronized (file) {
                if (run != current) return false;
                FileOutputStream output = file.startWrite();
                try {
                    output.write(bytes);
                    file.finishWrite(output);
                } catch (IOException | RuntimeException | OutOfMemoryError error) {
                    file.failWrite(output);
                    throw error;
                }
            }
            return true;
        } catch (IOException | JSONException | RuntimeException | OutOfMemoryError error) {
            Log.w(TAG, "No se pudo guardar la muestra del invitado", error);
            return false;
        }
    }

    private static JSONObject snapshot(Run run, long steps, State state, Phase phase, String detail)
            throws JSONException {
        JSONObject report = new JSONObject().put("schema", SCHEMA)
                .put("app_version", BuildConfig.VERSION_NAME)
                .put("pid", run.pid)
                .put("boot_source", run.source)
                .put("session_started_ms", run.startedWall)
                .put("recorded_at_ms", System.currentTimeMillis())
                .put("recorded_elapsed_realtime_ns", Long.toString(SystemClock.elapsedRealtimeNanos()))
                .put("session_steps", steps)
                .put("state", state.name())
                .put("phase", phase == null ? JSONObject.NULL : phase.name())
                .put("host_phase", run.hostPhase.name())
                .put("detail", detail);
        ActivityManager.MemoryInfo memory = run.memoryAtFault;
        if (state == State.FAULT && memory != null)
            report.put("android_memory_at_fault", new JSONObject()
                    .put("available_bytes", memory.availMem)
                    .put("low_threshold_bytes", memory.threshold)
                    .put("low_memory", memory.lowMemory));
        return report;
    }

    String currentReport(Run run, String detailed) {
        if (run == null) return detailed;
        try {
            State state = run.state;
            JSONObject progress = snapshot(run, run.steps, state, run.recordedPhase(state), run.detail);
            return envelope("current", progress, "", null, detailedForRun(detailed, run.startedWall));
        } catch (JSONException | OutOfMemoryError error) {
            return detailed;
        }
    }

    Recovery recover(String diagnostic) {
        try {
            JSONObject prior;
            synchronized (file) {
                prior = new JSONObject(new String(file.readFully(), StandardCharsets.UTF_8));
            }
            if (!SCHEMA.equals(prior.optString("schema"))) return recoverLegacy(diagnostic);
            Run live = current;
            long started = prior.getLong("session_started_ms");
            if (live != null && live.startedWall == started && live.state.sessionOpen) return null;
            long steps = prior.getLong("session_steps");
            int pid = prior.getInt("pid");
            long recorded = prior.getLong("recorded_at_ms");
            State state = State.valueOf(prior.getString("state"));
            JSONObject exit = state.sessionOpen && Build.VERSION.SDK_INT >= 30
                    ? androidExit(pid, Math.max(started, recorded)) : null;
            String reason;
            if (state.sessionOpen) {
                reason = exit == null ? "Causa del cierre sin registro coincidente"
                        : exit.optString("summary");
            } else {
                String detail = prior.optString("detail");
                reason = detail.isEmpty() ? state.label : state.label + " · " + detail;
            }
            String headline = state.sessionOpen ? "Sesión anterior interrumpida" : "Última sesión";
            String trace = exit != null && exit.has("native_trace_bytes")
                    ? "\nTraza nativa guardada. Incluida al exportar el informe." : "";
            return new Recovery(headline + " · " + stepLabel(steps) + "\n" + reason + trace,
                    envelope(state.sessionOpen ? "interrupted" : "ended", prior, reason, exit,
                            detailedForRun(diagnostic, started)));
        } catch (FileNotFoundException ignored) {
            return recoverLegacy(diagnostic);
        } catch (IOException | JSONException | RuntimeException error) {
            Log.w(TAG, "No se pudo leer el registro de la sesión anterior", error);
            return recoverLegacy(diagnostic);
        }
    }

    private static Recovery recoverLegacy(String diagnostic) {
        if (diagnostic.isEmpty()) return null;
        try {
            JSONObject root = new JSONObject(diagnostic);
            long steps = recordedSteps(root);
            if (steps < 0) return null;
            String version = root.optString("app_version");
            String detail = root.optString("message");
            if (detail.isEmpty() && "fault".equals(root.optString("status"))) detail = faultDetail(root);
            String text = "Último diagnóstico" + (version.isEmpty() ? "" : " · " + version) +
                    "\n" + stepLabel(steps);
            if (!detail.isEmpty()) text += "\n" + detail;
            return new Recovery(text, diagnostic);
        } catch (JSONException | OutOfMemoryError error) {
            return null;
        }
    }

    static long recordedSteps(JSONObject json) {
        JSONObject previous = json.optJSONObject("last_machine_diagnostic");
        JSONObject report = previous == null ? json : previous;
        JSONObject boot = report.optJSONObject("boot_progress");
        return boot == null ? -1 : boot.optLong("session_steps", -1);
    }

    static String faultDetail(JSONObject json) {
        JSONObject fault = json.optJSONObject("cpu_fault");
        String message = fault == null ? "" : fault.optString("message");
        if (!message.isEmpty()) return message;
        JSONObject machine = json.optJSONObject("machine");
        return machine == null ? json.optString("message") : machine.optString("message");
    }

    private static String detailedForRun(String diagnostic, long started) {
        if (!diagnostic.isEmpty()) {
            try {
                JSONObject root = new JSONObject(diagnostic);
                JSONObject prior = root.optJSONObject("last_machine_diagnostic");
                if (root.optLong("journal_session_started_ms", -1) == started ||
                        (prior != null && prior.optLong("journal_session_started_ms", -1) == started))
                    return diagnostic;
            } catch (JSONException | OutOfMemoryError ignored) {}
        }
        return "";
    }

    private String envelope(String status, JSONObject progress, String reason, JSONObject exit,
                                   String detailed) {
        // Keep the original register values and counters byte for byte.
        String header = "{\"schema\":\"reverse-windows-session-report-v1\",\"status\":" + JSONObject.quote(status)
                + ",\"last_progress\":" + progress + ",\"reason\":" + JSONObject.quote(reason)
                + ",\"android_exit\":" + exit
                + ",\"pci_config_write_attempts_by_device\":" + pciAttemptsFor(progress)
                + ",\"checkpoint_recovery\":" + checkpointRecovery(detailed, exit, progress)
                + ",\"last_machine_diagnostic\":";
        if (!detailed.isEmpty()) {
            try {
                return header + detailed + "}";
            } catch (OutOfMemoryError ignored) {
                // The small progress report can still be exported.
            }
        }
        return header + "null}";
    }

    private static String checkpointRecovery(String detailed, JSONObject exit, JSONObject progress) {
        long captureWallMs = -1, writeWallMs = -1, intervalMs = -1;
        if (!detailed.isEmpty()) {
            try {
                JSONObject root = new JSONObject(detailed);
                JSONObject nested = root.optJSONObject("last_machine_diagnostic");
                JSONObject report = nested == null ? root : nested;
                JSONObject capture = report.optJSONObject("diagnostic_capture");
                JSONObject checkpoint = report.optJSONObject("diagnostic_checkpoint");
                if (capture != null) captureWallMs = capture.optLong("captured_at_wall_ms", -1);
                if (checkpoint != null) {
                    writeWallMs = checkpoint.optLong("write_started_at_wall_ms", -1);
                    intervalMs = checkpoint.optLong("expected_interval_ms", -1);
                }
            } catch (JSONException | OutOfMemoryError ignored) {
                // Keep the small progress record even if a full report cannot
                // be inspected. Never reserialize the original native JSON.
            }
        }
        return VmDiagnosticCheckpoint.recovery(captureWallMs, writeWallMs, intervalMs,
                exit == null ? -1 : exit.optLong("timestamp_ms", -1), System.currentTimeMillis(),
                progress == null ? -1 : progress.optLong("recorded_at_ms", -1));
    }

    @TargetApi(30)
    private JSONObject androidExit(int pid, long recorded) {
        if (pid <= 0 || recorded <= 0) return null;
        try {
            ActivityManager manager = context.getSystemService(ActivityManager.class);
            if (manager == null) return null;
            String process = context.getApplicationInfo().processName;
            ApplicationExitInfo selected = null;
            for (ApplicationExitInfo exit : manager.getHistoricalProcessExitReasons(null, pid, 8)) {
                if (exit.getPid() == pid && process.equals(exit.getProcessName()) &&
                        exit.getTimestamp() >= recorded &&
                        (selected == null || exit.getTimestamp() < selected.getTimestamp())) selected = exit;
            }
            if (selected == null) return null;
            int signal = selected.getStatus();
            String text = switch (selected.getReason()) {
                case ApplicationExitInfo.REASON_LOW_MEMORY -> "Android terminó el proceso por presión de memoria";
                case ApplicationExitInfo.REASON_ANR -> "Android registró que la app dejó de responder";
                case ApplicationExitInfo.REASON_CRASH -> "Android registró un fallo de la app";
                case ApplicationExitInfo.REASON_CRASH_NATIVE -> "Android registró un fallo del código nativo";
                case ApplicationExitInfo.REASON_SIGNALED -> "Proceso terminado por señal " + signal;
                case ApplicationExitInfo.REASON_USER_REQUESTED -> "Android registró una detención solicitada";
                case ApplicationExitInfo.REASON_PACKAGE_UPDATED -> "Android cerró la app por una actualización";
                default -> "Android registró una salida del proceso (código " + selected.getReason() + ")";
            };
            JSONObject report = new JSONObject().put("pid", selected.getPid()).put("reason_code", selected.getReason())
                    .put("status", signal).put("timestamp_ms", selected.getTimestamp())
                    .put("pss_kib", selected.getPss()).put("description", selected.getDescription())
                    .put("summary", text);
            if (Build.VERSION.SDK_INT >= 31 && selected.getReason() == ApplicationExitInfo.REASON_CRASH_NATIVE) {
                long bytes = preserveNativeTrace(selected);
                if (bytes > 0) report.put("native_trace_bytes", bytes);
            }
            return report;
        } catch (JSONException | RuntimeException error) {
            Log.w(TAG, "Android no pudo devolver el motivo de la salida", error);
            return null;
        }
    }

    private File nativeTrace(int pid, long timestamp) {
        return new File(context.getFilesDir(), "native-exit-" + pid + "-" + timestamp + ".pb");
    }

    @TargetApi(31)
    private long preserveNativeTrace(ApplicationExitInfo exit) {
        File destination = nativeTrace(exit.getPid(), exit.getTimestamp());
        if (destination.length() > 0) return destination.length();
        AtomicFile archive = new AtomicFile(destination);
        FileOutputStream output = null;
        try (InputStream input = exit.getTraceInputStream()) {
            if (input == null) return 0;
            output = archive.startWrite();
            byte[] buffer = new byte[16_384];
            long bytes = 0;
            for (int count; (count = input.read(buffer)) != -1; bytes += count) {
                output.write(buffer, 0, count);
            }
            archive.finishWrite(output);
            return bytes;
        } catch (IOException | RuntimeException error) {
            if (output != null) archive.failWrite(output);
            Log.w(TAG, "No se pudo conservar la traza nativa", error);
            return 0;
        }
    }

    void writeDiagnosticExport(String json, FileOutputStream output) throws IOException {
        File trace = null;
        try {
            JSONObject exit = new JSONObject(json).optJSONObject("android_exit");
            if (exit != null && exit.optLong("native_trace_bytes") > 0) {
                File source = nativeTrace(exit.getInt("pid"), exit.getLong("timestamp_ms"));
                if (source.length() == exit.getLong("native_trace_bytes")) trace = source;
            }
        } catch (JSONException ignored) {
            // Legacy diagnostic text is still written byte-for-byte.
        }
        if (trace == null) {
            output.write(json.getBytes(StandardCharsets.UTF_8));
            return;
        }
        int end = json.lastIndexOf('}');
        output.write(json.substring(0, end).getBytes(StandardCharsets.UTF_8));
        output.write(",\"native_trace_format\":\"android-tombstone-protobuf\",\"native_trace_base64\":\""
                .getBytes(StandardCharsets.UTF_8));
        try (InputStream input = new FileInputStream(trace);
             Base64OutputStream encoded = new Base64OutputStream(output, Base64.NO_WRAP | Base64.NO_CLOSE)) {
            byte[] buffer = new byte[16_384];
            for (int count; (count = input.read(buffer)) != -1;) encoded.write(buffer, 0, count);
        }
        output.write('"');
        output.write(json.substring(end).getBytes(StandardCharsets.UTF_8));
    }

    private static String stepLabel(long steps) {
        return NumberFormat.getIntegerInstance().format(steps) + " pasos registrados";
    }
}
