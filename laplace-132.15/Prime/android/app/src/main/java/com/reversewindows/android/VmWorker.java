package com.reversewindows.android;

import android.content.ContentResolver;
import android.content.Context;
import android.net.Uri;
import android.os.Build;
import android.os.Debug;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.os.Process;
import android.os.SystemClock;
import android.util.AtomicFile;
import android.util.Log;
import android.view.Choreographer;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.io.BufferedReader;
import java.io.FileInputStream;
import java.io.FileReader;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.HashSet;
import java.util.Set;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.RejectedExecutionException;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;
import java.util.concurrent.atomic.AtomicReference;
import java.util.function.Consumer;
import java.util.function.BiConsumer;

final class VmWorker {
    enum DiskFormat { EMPTY, GPT_NTFS, DATA }

    interface Listener {
        default void onSessionStarting() {}
        default void onProgress(VmLiveProgress progress) {}
        void onState(String json, boolean running, boolean hasSession, boolean stopped, boolean detailed);
        boolean onFrame(Frame frame);
        void onError(String message, boolean hasSession);
        void onDiskCreated(DiskFormat format);
        void onHardwareChecked(String json);
        void onSavedDiagnostic(String json);
        default void onPreviousRun(VmProgressJournal.Recovery recovery) {}
        void onDiagnosticExported(boolean saved);
        void onSecureBootImported(String error);
    }

    static final class Frame {
        final int width;
        final int height;
        final byte[] text;
        final int[] video;

        Frame(int[] video, byte[] text) {
            this.width = video[0];
            this.height = video[1];
            this.text = video.length == 2 ? text.clone() : null;
            this.video = this.text == null ? video : null;
        }
    }

    private static final String TAG = "ReverseWindows";
    private static final AtomicLong NEXT_LIVE_SESSION = new AtomicLong();
    private static final String BUILD_METADATA =
            "\"app_version\":" + JSONObject.quote(BuildConfig.VERSION_NAME) +
            ",\"app_version_code\":" + BuildConfig.VERSION_CODE +
            ",\"application_id\":" + JSONObject.quote(BuildConfig.APPLICATION_ID) +
            ",\"mundo_x_sha\":" + JSONObject.quote(BuildConfig.MUNDO_X_SHA);
    private static final long DATA_DISK_BYTES = 1L << 53;
    private static final long TARGET_SLICE_NS = NativeMachine.engineWindowNs();
    private static final long MAX_SLICE_STEPS = NativeMachine.engineTargetHz() / 1_000_000_000L * TARGET_SLICE_NS;
    // Leave one millisecond of the turn for controls before asking Android to speed up the work.
    private static final long CPU_TARGET_NS = TARGET_SLICE_NS - 1_000_000L;
    private static final long HALTED_POLL_DELAY_MS = 35;
    private static final long DIAGNOSTIC_INTERVAL_MS = 5_000;
    private static final long ANDROID_SAMPLE_INTERVAL_MS = 10_000;
    private static final long FRAME_TIMEOUT_MS = 1_000;
    // Newer Android versions no longer send the running-low trim levels.
    private static final long RAM_SAMPLE_INTERVAL_MS = 10_000;
    private static final long RAM_RECLAIM_SAMPLE_INTERVAL_MS = 1_000;
    private static final long RAM_RECLAIM_INTERVAL_MS = 16;
    private static final String DIAGNOSTIC_FILE = "ultimo-diagnostico.json";
    private static final ExecutorService DIAGNOSTIC_EXPORT = Executors.newSingleThreadExecutor(
            task -> new Thread(task, "reverse-windows-export"));

    private final Context context;
    private final ContentResolver resolver;
    private final VmCpuPerformance cpuPerformance;
    private final File dataDisk;
    private final AtomicFile diagnosticFile;
    private final AtomicFile exportFile;
    private final VmProgressJournal progressJournal;
    private volatile VmProgressJournal.Run journalRun;
    private final Listener listener;
    private final HandlerThread thread = new HandlerThread("reverse-windows-vm");
    private final Handler worker;
    private final VmDiagnosticDispatch diagnosticDispatch;
    private final Handler main = new Handler(Looper.getMainLooper());
    private final VmLiveTicker liveTicker;
    private final AtomicBoolean liveUpdatePosted = new AtomicBoolean();
    private volatile LiveSession liveSession;
    // VM-owner fields; readers only receive the immutable LiveSession anchor.
    private long liveSessionId;
    private long liveStartedElapsed = -1, liveEndedElapsed = -1;
    private final Choreographer presentationClock;
    private final byte[] textCells = new byte[4000];
    final VbePresentationStats vbePresentation = new VbePresentationStats();

    private volatile boolean released;
    private volatile boolean foreground;
    private volatile boolean secureBootImporting;
    private volatile long handle;
    private volatile boolean kernelDebugArmed;
    private volatile KernelDebugBridge kernelDebugBridge;

    boolean armKernelDebug(boolean enabled) {
        if (released || handle != 0) return false;
        kernelDebugArmed = enabled;
        return true;
    }
    boolean kernelDebugArmed() { return kernelDebugArmed; }
    long kernelDebugSessionToken() { return handle; }
    String kernelDebugStatus() {
        KernelDebugBridge bridge = kernelDebugBridge;
        return bridge == null ? "COM1 KD desactivado" : bridge.status();
    }
    void requestKernelInspection(long expected, BiConsumer<KernelInspection, String> ready) {
        worker.post(() -> {
            try {
                checkKernelSession(expected);
                // The VM owner finishes its current turn before reading registers or guest pages.
                String sample = NativeMachine.kernelSnapshot(expected);
                if (sample == null) throw new IOException("La máquina no entregó la captura.");
                DIAGNOSTIC_EXPORT.execute(() -> {
                    try {
                        KernelInspection inspection = new KernelInspection(sample);
                        send(() -> ready.accept(inspection, null));
                    } catch (JSONException | RuntimeException | OutOfMemoryError e) {
                        Log.w(TAG, "Captura de depuración ilegible", e);
                        send(() -> ready.accept(null, "No se pudo leer la captura de la máquina."));
                    }
                });
            } catch (IOException | RuntimeException | LinkageError | OutOfMemoryError e) {
                Log.w(TAG, "No se pudo tomar la captura del kernel", e);
                send(() -> ready.accept(null, "No se pudo tomar la captura de esta sesión."));
            }
        });
    }
    private void checkKernelSession(long expected) throws IOException {
        if (released || expected == 0 || handle != expected) throw new IOException("La sesión ha terminado.");
    }
    void prepareKernelFile(long expected, KernelInspection inspection, int cpuId, boolean dump,
                           BiConsumer<String, String> ready) {
        worker.post(() -> {
            try {
                checkKernelSession(expected);
                // A minidump has its own coherent capture instant. JSON exports the sample on screen.
                byte[] dmp = dump ? NativeMachine.kernelMinidump(expected, cpuId) : null;
                if (dump && (dmp == null || dmp.length == 0)) throw new IOException("Volcado vacío.");
                DIAGNOSTIC_EXPORT.execute(() -> {
                    try {
                        byte[] payload = dump ? dmp : inspection.json.getBytes(StandardCharsets.UTF_8);
                        String token = new KernelExportFile(context.getCacheDir()).prepare(payload);
                        send(() -> ready.accept(token, null));
                    } catch (IOException | RuntimeException | OutOfMemoryError e) {
                        Log.w(TAG, "No se pudo preparar el archivo del kernel", e);
                        send(() -> ready.accept(null, "No se pudo preparar el archivo en Android."));
                    }
                });
            } catch (IOException | RuntimeException | LinkageError | OutOfMemoryError e) {
                Log.w(TAG, "No se pudo preparar la captura del kernel", e);
                String error = e.getMessage();
                send(() -> ready.accept(null, error == null ? "No se pudo obtener el archivo." : error));
            }
        });
    }
    void discardKernelFile(String token) {
        DIAGNOSTIC_EXPORT.execute(() -> new KernelExportFile(context.getCacheDir()).discard(token));
    }
    void exportKernelFile(String token, Uri destination) {
        DIAGNOSTIC_EXPORT.execute(() -> {
            KernelExportFile capture = new KernelExportFile(context.getCacheDir());
            boolean saved = false;
            try (InputStream in = capture.open(token)) {
                try (OutputStream out = resolver.openOutputStream(destination, "wt")) {
                    if (out == null) throw new IOException("Destino no disponible");
                    byte[] buf = new byte[8192];
                    int n;
                    while ((n = in.read(buf)) != -1) out.write(buf, 0, n);
                    out.flush();
                }
                saved = true;
            } catch (IOException | RuntimeException | OutOfMemoryError e) {
                Log.w(TAG, "No se pudo exportar la captura del kernel", e);
            } finally {
                capture.discard(token);
            }
            final boolean result = saved;
            send(() -> listener.onDiagnosticExported(result));
        });
    }
    private int outcome;
    private boolean running;
    private boolean debugSelfTest;
    private long lastDiagnosticSave;
    private long lastDiagnosticSaveAttempt;
    private long lastDiagnosticCommitWallMs = -1, lastDiagnosticCommitElapsedNs = -1;
    private String lastPersistedDiagnosticSource = "";
    private volatile long diagnosticRetryAfter;
    private long diagnosticCaptureNanos;
    // All publication counters, checkpoint clocks, host samples and ramHistory
    // are owned by diagnosticDispatch, including resets for a replacement session.
    private VmProgressJournal.Run diagnosticRun;
    private boolean diagnosticSamplesStarted;
    private long sessionStarted;
    private long sessionWorkerCpuStartNs = -1;
    private long sessionProcessCpuStartMs;
    private long nextAndroidSample;
    private final VmSessionClock sessionClock = new VmSessionClock();
    private boolean continueInBackground = true;
    private long androidPssKiB = -1, androidRssKiB = -1;
    private long hostTotalBytes = -1, hostAvailableBytes = -1;
    private boolean hostMemoryPressure;
    private long deviceSampleAt, lastProcessSampleMs, lastProcessCpu, processCpuPercent = -1;
    private long stepNanos;
    private long lastSliceNanos;
    private long lastSliceSteps;
    private long lastSliceCompleted;
    private long peakSliceCompleted;
    private long frameNanos;
    private long frameRequests;
    private long framePackets, frameApplied, frameTimeouts;
    private long lastFramePacket = -1, lastFrameApplied = -1;
    private long ramMaintenanceRounds;
    private long videoRamJoinedTurns;
    private long sliceRamJoinedTurns;
    private long statusNanos;
    private long statusSnapshots;
    private long diagnosticWrites;
    private long diagnosticWriteNanos;
    private boolean frameRequested; // Worker owns the capture until the UI applies or discards it.
    private boolean videoDirty;
    private long videoRetryAfter;
    private String lastLoggedStatus = "";
    private volatile DiagnosticResult lastDiagnosticResult;
    private volatile String persistedDiagnostic = "";
    private final AtomicBoolean diagnosticSharePending = new AtomicBoolean();
    private final AtomicReference<StateUpdate> queuedState = new AtomicReference<>();
    private final Runnable slice = this::runSlice;
    private final Runnable ramMaintenance = this::maintainRam;
    private final Runnable frameTimeout = this::onFrameTimeout;
    private final Set<Integer> heldScans = new HashSet<>();
    private final ArrayDeque<JSONObject> ramHistory = new ArrayDeque<>();
    private final Object pointerLock = new Object();
    private final ArrayDeque<PointerInput> pointerQueue = new ArrayDeque<>();
    private boolean pointerPosted;
    private final Runnable pointerDispatch = this::drainPointer;
    private boolean reclaimPending;
    private boolean hasRamReclaimBacking;
    private long nextRamSample;
    private long ramDueAtMs = Long.MAX_VALUE;
    private volatile long videoEpoch;

    private record StateUpdate(String json, boolean running, boolean session, boolean stopped,
                               boolean detailed, VmProgressJournal.Run run) {}
    private record DiagnosticResult(VmProgressJournal.Run run, String json) {}

    private record LiveSession(VmProgressJournal.Run run, long id, long startedElapsed,
                               long sampledElapsed, long endedElapsed, long resumedMs, long backgroundMs,
                               boolean running, boolean hasSession, boolean terminal,
                               boolean foreground, boolean continuesInBackground, String state, String detail) {}

    private String lastDiagnostic() {
        DiagnosticResult result = lastDiagnosticResult;
        return result != null && result.run() == journalRun ? result.json() : "";
    }

    private static final class PointerInput {
        int dx, dy;
        final int buttons;
        PointerInput(int dx, int dy, int buttons) {
            this.dx = dx;
            this.dy = dy;
            this.buttons = buttons;
        }
    }

    VmWorker(Context context, File dataDisk, Listener listener) {
        this.context = context.getApplicationContext();
        this.resolver = this.context.getContentResolver();
        this.cpuPerformance = new VmCpuPerformance(this.context, CPU_TARGET_NS);
        this.dataDisk = dataDisk;
        this.diagnosticFile = new AtomicFile(new File(this.context.getFilesDir(), DIAGNOSTIC_FILE));
        this.exportFile = new AtomicFile(new File(this.context.getCacheDir(), "session-diagnostic-export.json"));
        this.progressJournal = VmProgressJournal.get(this.context);
        this.listener = listener;
        presentationClock = Choreographer.getInstance(); // Constructed by the activity on the main thread.
        thread.start();
        worker = new Handler(thread.getLooper());
        liveTicker = new VmLiveTicker(new VmLiveTicker.Scheduler() {
            @Override public void postDelayed(Runnable action, long delayMs) {
                main.postDelayed(action, delayMs);
            }
            @Override public void removeCallbacks(Runnable action) {
                main.removeCallbacks(action);
            }
        }, SystemClock::elapsedRealtime, this::sampleLiveProgress, listener::onProgress,
                error -> Log.w(TAG, "La consola no pudo mostrar el progreso", error));
        diagnosticDispatch = new VmDiagnosticDispatch(action -> {
            if (!worker.post(action)) throw new RejectedExecutionException("VM worker closed");
        });
        diagnosticDispatch.start(DIAGNOSTIC_INTERVAL_MS, () -> {
            if (!released && handle != 0) queueDiagnostic(true);
        });
    }

    /** Owner only. Copy a few scalar clock/state anchors, never guest memory or diagnostic JSON. */
    private void publishLiveSession() {
        try {
            captureLiveSession();
        } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
            // Console allocation/queue failures must never become guest CPU faults.
            liveSession = null;
            logLiveFailure(error);
        }
    }

    private void captureLiveSession() {
        VmProgressJournal.Run run = journalRun;
        if (run == null) return;
        long now = SystemClock.elapsedRealtime();
        boolean hasSession = handle != 0;
        boolean terminal = run.state != VmProgressJournal.State.STARTING
                && (isTerminal() || run.state == VmProgressJournal.State.FAULT
                || run.state == VmProgressJournal.State.GUEST_STOP);
        if (liveStartedElapsed >= 0 && liveEndedElapsed < 0 && (!hasSession || terminal))
            liveEndedElapsed = now;
        long at = liveEndedElapsed < 0 ? now : liveEndedElapsed;
        liveSession = new LiveSession(run, liveSessionId, liveStartedElapsed, now, liveEndedElapsed,
                liveStartedElapsed < 0 ? -1 : sessionClock.activeAt(at),
                liveStartedElapsed < 0 ? -1 : sessionClock.backgroundAt(at),
                running && hasSession && !terminal, hasSession, terminal, foreground, continueInBackground,
                run.state.name(), run.detail);
        requestLiveProgress();
    }

    private void requestLiveProgress() {
        // Coalesce transitions while main is busy; the callback reads the newest anchor.
        if (liveUpdatePosted.compareAndSet(false, true)) {
            try {
                if (!main.post(() -> {
                    liveUpdatePosted.set(false);
                    if (!released) liveTicker.refresh();
                })) liveUpdatePosted.set(false);
            } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
                // Keep the anchor: the regular heartbeat can still consume it.
                liveUpdatePosted.set(false);
                logLiveFailure(error);
            }
        }
    }

    private static void logLiveFailure(Throwable error) {
        try {
            Log.w(TAG, "Se omitió una actualización de progreso", error);
        } catch (RuntimeException | LinkageError | OutOfMemoryError ignored) {
            // Logging is optional under memory pressure too.
        }
    }

    /** Main only. The existing journal already publishes retired steps with a volatile write. */
    private VmLiveProgress sampleLiveProgress(long now) {
        LiveSession sample = liveSession;
        if (released || sample == null || sample.run() != journalRun) return null;
        long delta = sample.running() && sample.endedElapsed() < 0
                ? Math.max(0, now - sample.sampledElapsed()) : 0;
        return new VmLiveProgress(sample.id(), sample.run().startedWall, sample.startedElapsed(), now,
                sample.endedElapsed(), sample.run().steps, -1,
                sample.resumedMs() < 0 ? -1 : sample.resumedMs() + delta,
                sample.backgroundMs() < 0 ? -1 : sample.backgroundMs() + (sample.foreground() ? 0 : delta),
                sample.running(), sample.hasSession(), sample.terminal(), sample.foreground(),
                sample.continuesInBackground(), sample.state(), sample.detail());
    }

    void loadDiagnostic() {
        diagnosticDispatch.publish(() -> {
            try {
                String json = new String(diagnosticFile.readFully(), StandardCharsets.UTF_8);
                persistedDiagnostic = json;
            } catch (FileNotFoundException ignored) {
                // The app has not recorded a VM session yet.
            } catch (IOException | OutOfMemoryError error) {
                Log.w(TAG, "No se pudo leer el último diagnóstico", error);
            }
            VmProgressJournal.Recovery recovered = progressJournal.recover(persistedDiagnostic);
            if (recovered != null) send(() -> listener.onPreviousRun(recovered));
            else if (!persistedDiagnostic.isEmpty()) {
                String json = persistedDiagnostic;
                send(() -> listener.onSavedDiagnostic(json));
            }
        });
    }

    String sessionNotice() {
        VmProgressJournal.Run run = journalRun;
        return run == null ? "" : run.notice(SystemClock.uptimeMillis());
    }

    /** Main only. Capture references here; inspect full JSON only on the export executor. */
    void prepareDiagnosticShare(String fallbackJson, boolean preferCurrent,
                                Consumer<VmDiagnosticSummary.Prepared> ready) {
        if (released || !diagnosticSharePending.compareAndSet(false, true)) {
            ready.accept(null);
            return;
        }
        final VmProgressJournal.Run requestedRun = journalRun;
        final long requestedHandle = handle;
        final DiagnosticResult cached = lastDiagnosticResult;
        final String persisted = persistedDiagnostic;
        final String fallback = fallbackJson == null ? "" : fallbackJson;
        try {
            DIAGNOSTIC_EXPORT.execute(() -> {
                VmDiagnosticSummary.Prepared prepared = null;
                try {
                    if (!released && journalRun == requestedRun && handle == requestedHandle) {
                        String json = fallback;
                        if (preferCurrent && requestedRun != null) {
                            String latest = cached != null && cached.run() == requestedRun
                                    ? cached.json() : "";
                            json = progressJournal.currentReport(requestedRun,
                                    latest.isEmpty() ? persisted : latest);
                        }
                        prepared = VmDiagnosticSummary.prepare(json, BuildConfig.VERSION_NAME,
                                BuildConfig.VERSION_CODE, BuildConfig.APPLICATION_ID,
                                requestedRun != null && requestedHandle != 0 ? requestedRun.startedWall : -1,
                                System.currentTimeMillis());
                    }
                } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
                    logDiagnosticShareFailure(error);
                } finally {
                    finishDiagnosticShare(requestedRun, requestedHandle, prepared, ready);
                }
            });
        } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
            diagnosticSharePending.set(false);
            logDiagnosticShareFailure(error);
            ready.accept(null);
        }
    }

    private void finishDiagnosticShare(VmProgressJournal.Run run, long session,
                                       VmDiagnosticSummary.Prepared prepared,
                                       Consumer<VmDiagnosticSummary.Prepared> ready) {
        boolean posted = false;
        try {
            posted = main.post(() -> {
                diagnosticSharePending.set(false);
                try {
                    // Release the UI's busy state even if the worker closed while preparing.
                    ready.accept(!released && journalRun == run && handle == session ? prepared : null);
                } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
                    logDiagnosticShareFailure(error);
                }
            });
        } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
            logDiagnosticShareFailure(error);
        } finally {
            if (!posted) diagnosticSharePending.set(false);
        }
    }

    private static void logDiagnosticShareFailure(Throwable error) {
        try {
            Log.w(TAG, "No se pudo preparar el diagnóstico para compartir", error);
        } catch (RuntimeException | LinkageError | OutOfMemoryError ignored) {
            // Reporting an observation failure must not fault the guest under memory pressure.
        }
    }

    private void exportDiagnostic(Uri destination) {
        try (FileInputStream input = exportFile.openRead();
             OutputStream stream = resolver.openOutputStream(destination, "wt")) {
            if (stream == null) throw new IOException("El destino no se pudo abrir.");
            byte[] buffer = new byte[16_384];
            for (int count; (count = input.read(buffer)) != -1;) stream.write(buffer, 0, count);
        } catch (IOException | RuntimeException error) {
            Log.w(TAG, "No se pudo guardar el diagnóstico", error);
            send(() -> listener.onDiagnosticExported(false));
            return;
        }
        send(() -> listener.onDiagnosticExported(true));
    }

    void requestDiagnostic(Consumer<String> ready) {
        worker.post(() -> queueDiagnostic(true, false, null, ready));
    }

    void prepareDiagnosticExport(String json, Consumer<Boolean> ready) {
        DIAGNOSTIC_EXPORT.execute(() -> {
            FileOutputStream stream = null;
            try {
                stream = exportFile.startWrite();
                progressJournal.writeDiagnosticExport(json, stream);
                exportFile.finishWrite(stream);
                send(() -> ready.accept(true));
            } catch (IOException | RuntimeException | OutOfMemoryError error) {
                if (stream != null) exportFile.failWrite(stream);
                send(() -> ready.accept(false));
                logDiagnosticShareFailure(error);
            }
        });
    }

    void exportPreparedDiagnostic(Uri destination) {
        DIAGNOSTIC_EXPORT.execute(() -> exportDiagnostic(destination));
    }

    boolean secureBootImporting() {
        return secureBootImporting;
    }

    boolean importSecureBootPolicy(Uri document) {
        if (released || handle != 0 || secureBootImporting) return false;
        secureBootImporting = true;
        if (worker.post(() -> {
            String error = null;
            try {
                if (released || handle != 0)
                    throw new IOException("Detén la máquina para cambiar el perfil de Secure Boot.");
                SecureBootProfile.importFrom(context, document);
                if (!SecureBootProfile.setEnabled(context.getSharedPreferences("vm", Context.MODE_PRIVATE), true))
                    throw new IOException("No se pudo guardar la selección de Secure Boot.");
            } catch (IOException | RuntimeException | LinkageError | OutOfMemoryError failure) {
                Log.w(TAG, "No se pudo importar el perfil de Secure Boot", failure);
                error = failure.getMessage();
                if (error == null || error.isEmpty()) error = "No se pudo importar el perfil de Secure Boot.";
            } finally {
                secureBootImporting = false;
            }
            String result = error;
            send(() -> listener.onSecureBootImported(result));
        })) return true;
        secureBootImporting = false;
        return false;
    }

    void setBackingReadTiming(boolean enabled, Consumer<String> ready) {
        final long requestedHandle = handle;
        boolean posted = worker.post(() -> {
            // An action queued for a closed session must not configure its replacement.
            if (released || requestedHandle == 0 || handle != requestedHandle) {
                send(() -> ready.accept(""));
                return;
            }
            try {
                NativeMachine.setBackingReadTiming(requestedHandle, enabled);
                queueDiagnostic(true, false, null, ready);
            } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
                send(() -> ready.accept(""));
                logDiagnosticShareFailure(error);
            }
        });
        if (!posted) send(() -> ready.accept(""));
    }

    void createDisk(File disk, DiskFormat format) {
        worker.post(() -> {
            if (released || handle != 0) return;
            try {
                if (format == DiskFormat.GPT_NTFS) {
                    NativeMachine.createNtfsDisk(context, disk.getAbsolutePath());
                } else {
                    File image = format == DiskFormat.DATA ? dataDisk : disk;
                    NativeMachine.createDisk(image.getAbsolutePath(),
                            format == DiskFormat.DATA ? DATA_DISK_BYTES : NativeMachine.defaultSystemDiskBytes());
                }
                send(() -> listener.onDiskCreated(format));
            } catch (IOException | RuntimeException | LinkageError error) {
                report(error);
            }
        });
    }

    void checkHardware(File disk, Uri iso, VmBootOptions options) {
        worker.post(() -> {
            if (released || handle != 0) return;
            try {
                String diskPath = disk.exists() ? disk.getAbsolutePath() : "";
                String result;
                if (iso == null) {
                    result = NativeMachine.checkHardware(context, diskPath, -1, 0, null, options);
                } else {
                    ParcelFileDescriptor selected = null;
                    String issue = "Android no pudo abrir la ISO.";
                    try {
                        selected = openIso(iso);
                    } catch (IOException error) {
                        if (error.getMessage() != null) issue = error.getMessage();
                    }
                    if (selected == null) {
                        result = NativeMachine.checkHardware(context, diskPath, -1, 0, issue, options);
                    } else {
                        try (ParcelFileDescriptor fd = selected) {
                            result = NativeMachine.checkHardware(context, diskPath, fd.getFd(),
                                    fd.getStatSize(), null, options);
                        }
                    }
                }
                String json = withBuildMetadata(result);
                send(() -> listener.onHardwareChecked(json));
            } catch (IOException | RuntimeException | LinkageError error) {
                report(error);
            }
        });
    }

    static boolean isIsoDocument(Uri uri) {
        return uri != null && ContentResolver.SCHEME_CONTENT.equals(uri.getScheme())
                && uri.getAuthority() != null && !uri.getAuthority().isEmpty();
    }

    private ParcelFileDescriptor openIso(Uri iso) throws IOException {
        if (!isIsoDocument(iso))
            throw new IOException("Selecciona la imagen ISO o RISO desde el selector de archivos de Android.");
        final ParcelFileDescriptor fd;
        try {
            fd = resolver.openFileDescriptor(iso, "r");
        } catch (IOException | SecurityException error) {
            throw new IOException("Android no pudo abrir la ISO. Vuelve a elegir el archivo local.", error);
        }
        if (fd == null) throw new IOException("El proveedor devolvió un descriptor vacío.");
        // Never trust provider metadata to supply a missing file size. The
        // native owner independently validates its own duplicate before I/O.
        boolean valid = false;
        try {
            android.system.StructStat st = android.system.Os.fstat(fd.getFileDescriptor());
            if (!android.system.OsConstants.S_ISREG(st.st_mode) || st.st_size <= 0)
                throw new IOException("Elige un archivo ISO o RISO local con tamaño conocido.");
            valid = true;
            return fd;
        } catch (android.system.ErrnoException error) {
            throw new IOException("No se pudo comprobar la imagen seleccionada.", error);
        } finally {
            if (!valid) fd.close();
        }
    }

    void start(File disk, int source, Uri iso, boolean debug, VmBootOptions options) {
        worker.post(() -> {
            if (released || handle != 0) return;
            try {
                journalRun = progressJournal.start(source);
                liveSessionId = NEXT_LIVE_SESSION.incrementAndGet();
                liveStartedElapsed = liveEndedElapsed = -1;
                publishLiveSession();
                debugSelfTest = debug;
                lastDiagnosticResult = null;
                boolean selfTest = source == NativeMachine.BOOT_SELF_TEST;
                boolean useKd = kernelDebugArmed && !selfTest;
                kernelDebugArmed = false; // explicit one-session opt-in
                String path = selfTest ? "" : disk.getAbsolutePath();
                String dataPath = !selfTest && dataDisk.isFile() ? dataDisk.getAbsolutePath() : "";
                String pciWriteJournal = progressJournal.pciWriteJournalPath();
                if (source == NativeMachine.BOOT_ISO) {
                    if (iso == null) throw new IOException("Elige primero una imagen ISO.");
                    try (ParcelFileDescriptor fd = openIso(iso)) {
                        long createBytes = disk.exists() ? 0 : NativeMachine.defaultSystemDiskBytes();
                        handle = NativeMachine.open(context, path, createBytes, fd.getFd(),
                                fd.getStatSize(), source, options, dataPath,
                                pciWriteJournal, journalRun.startedWall);
                    }
                } else {
                    handle = NativeMachine.open(context, path, 0, -1, 0, source, options, dataPath,
                            pciWriteJournal, journalRun.startedWall);
                }
                if (handle == 0) throw new IllegalStateException("La máquina no se pudo iniciar.");
                if (useKd) {
                    NativeMachine.enableKernelDebug(handle);
                    kernelDebugBridge = new KernelDebugBridge(handle);
                }
                outcome = NativeMachine.RUNNING;
                diagnosticRetryAfter = 0;
                sessionStarted = SystemClock.elapsedRealtime();
                liveStartedElapsed = sessionStarted;
                sessionWorkerCpuStartNs = Debug.threadCpuTimeNanos();
                sessionProcessCpuStartMs = Process.getElapsedCpuTime();
                stepNanos = frameNanos = diagnosticCaptureNanos = 0;
                frameRequests = ramMaintenanceRounds = videoRamJoinedTurns = sliceRamJoinedTurns = 0;
                framePackets = frameApplied = frameTimeouts = 0;
                lastFramePacket = lastFrameApplied = -1;
                lastSliceNanos = 0;
                lastSliceSteps = 0;
                lastSliceCompleted = 0;
                peakSliceCompleted = 0;
                videoDirty = true;
                running = !useKd && (foreground || continueInBackground);
                sessionClock.reset(sessionStarted, running, foreground);
                endPhase();
                recordState(running ? VmProgressJournal.State.RUNNING :
                        useKd ? VmProgressJournal.State.CONSOLE_PAUSE : VmProgressJournal.State.BACKGROUND_PAUSE, "");
                queueDiagnostic(true);
                reclaimPending = false;
                hasRamReclaimBacking = NativeMachine.hasRamReclaimBacking(handle);
                nextRamSample = 0;
                scheduleRam(0);
                requestFrame();
                enqueueSlice(0);
            } catch (IOException | RuntimeException | LinkageError | OutOfMemoryError error) {
                report(error);
            }
        });
    }

    void setContinueInBackground(boolean enabled) {
        worker.post(() -> {
            continueInBackground = enabled;
            publishLiveSession();
        });
    }

    void setForeground(boolean visible) {
        // This timer belongs to main, so a long native slice cannot stall the console clock.
        main.post(() -> {
            if (released) return;
            if (visible) liveTicker.start();
            else liveTicker.stop();
        });
        worker.post(() -> {
            // A new console has no copy of the previous console's framebuffer
            // even if Android attached it before detaching the old console.
            if (!visible && !foreground) return;
            if (visible && !foreground) cpuPerformance.retryOnForeground();
            foreground = visible;
            if (handle != 0) sessionClock.change(SystemClock.elapsedRealtime(), running, visible);
            publishLiveSession();
            videoEpoch++;
            clearFrameRequest();
            videoRetryAfter = 0;
            if (!visible) {
                releaseHeldInput();
                if (!continueInBackground && running && handle != 0)
                    setRunningOnWorker(false, VmProgressJournal.State.BACKGROUND_PAUSE);
            } else if (handle != 0) {
                refreshVideo();
                queueDiagnostic(false);
            }
        });
    }

    void trimRam() {
        worker.post(() -> {
            if (released || handle == 0 || isTerminal()) return;
            nextRamSample = 0;
            cancelRamMaintenance();
            maintainRam();
        });
    }


    void setRunning(boolean resume) {
        setRunning(resume, VmProgressJournal.State.CONSOLE_PAUSE);
    }

    void setRunning(boolean resume, VmProgressJournal.State pause) {
        worker.post(() -> setRunningOnWorker(resume, pause));
    }

    private void setRunningOnWorker(boolean resume, VmProgressJournal.State pause) {
        if (handle == 0 || isTerminal()) return;
        if (!resume) releaseHeldInput();
        running = resume;
        sessionClock.change(SystemClock.elapsedRealtime(), running, foreground);
        if (!resume) cpuPerformance.pause();
        worker.removeCallbacks(slice);
        if (running) {
            scheduleRam(0);
            enqueueSlice(0);
            journalRun.lastAdvance = SystemClock.uptimeMillis();
        }
        recordState(resume ? guestState() : pause, "");
        try {
            requestFrame();
            queueDiagnostic(true);
        } catch (RuntimeException | LinkageError error) {
            report(error);
        }
    }

    void pointer(int dx, int dy, int buttons) {
        synchronized (pointerLock) {
            PointerInput last = pointerQueue.peekLast();
            if (last != null && last.buttons == buttons) {
                last.dx = Math.max(-255, Math.min(255, last.dx + dx));
                last.dy = Math.max(-255, Math.min(255, last.dy + dy));
            } else {
                if (pointerQueue.size() == 32) pointerQueue.removeFirst();
                pointerQueue.addLast(new PointerInput(dx, dy, buttons));
            }
            if (!pointerPosted) pointerPosted = worker.post(pointerDispatch);
        }
    }

    private void drainPointer() {
        PointerInput event;
        synchronized (pointerLock) {
            event = pointerQueue.pollFirst();
            pointerPosted = !pointerQueue.isEmpty() && worker.post(pointerDispatch);
        }
        if (event == null || handle == 0 || !running || !foreground || isTerminal()) return;
        try {
            NativeMachine.pointer(handle, event.dx, event.dy, event.buttons);
        } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
            Log.w(TAG, "Se descartó un movimiento del ratón", error);
        }
    }

    void releaseInput() {
        synchronized (pointerLock) {
            worker.removeCallbacks(pointerDispatch);
            pointerQueue.clear();
            pointerPosted = false;
        }
        worker.post(this::releaseHeldInput);
    }

    private void releaseHeldInput() {
        if (handle != 0 && !isTerminal()) {
            try {
                for (int scan : heldScans) NativeMachine.key(handle, 0, scan, false);
                NativeMachine.pointer(handle, 0, 0, 0);
            } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
                Log.w(TAG, "No se pudo soltar toda la entrada de la consola", error);
            }
        }
        heldScans.clear();
    }

    void key(int ascii, int scan, boolean pressed) {
        worker.post(() -> {
            if (handle == 0 || !running || !foreground || isTerminal()) return;
            try {
                boolean wokeBios = NativeMachine.key(handle, ascii, scan, pressed);
                if (scan != 0) {
                    if (pressed) heldScans.add(scan);
                    else heldScans.remove(scan);
                }
                requestFrame();
                if (outcome == NativeMachine.WAITING_KEY && wokeBios) {
                    outcome = NativeMachine.RUNNING;
                    journalRun.lastAdvance = SystemClock.uptimeMillis();
                    recordState(VmProgressJournal.State.RUNNING, "");
                    enqueueSlice(0);
                }
            } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
                Log.w(TAG, "Se descartó un evento del teclado", error);
            }
        });
    }

    void flushInBackground() {
        worker.post(() -> {
            if (released || handle == 0) return;
            try {
                queueDiagnostic(true);
                beginPhase(VmProgressJournal.Phase.FLUSH);
                NativeMachine.flush(handle);
            } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
                Log.w(TAG, "No se pudo confirmar el QSSD al salir de la consola", error);
            } finally {
                endPhase();
            }
        });
    }

    void stop() {
        worker.post(() -> {
            boolean preserveFault = journalRun != null && journalRun.state == VmProgressJournal.State.FAULT;
            // Native capture owns its values, so serialization can finish after closeMachine().
            queueDiagnostic(true, true, null, null);
            try {
                if (!preserveFault) recordState(VmProgressJournal.State.STOPPING, "");
                closeMachine();
                if (!preserveFault) recordState(VmProgressJournal.State.USER_STOP, "");
            } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
                report(error);
            }
        });
    }

    void release() {
        released = true;
        main.post(liveTicker::close);
        worker.post(() -> {
            try {
                closeMachine();
                if (journalRun != null && journalRun.state.sessionOpen)
                    recordState(VmProgressJournal.State.SERVICE_STOP, "");
            } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
                Log.w(TAG, "No se pudo cerrar el volumen QSSD", error);
                if (journalRun != null && journalRun.state.sessionOpen)
                    recordState(VmProgressJournal.State.FAULT, "Falló el cierre del QSSD");
            } finally {
                diagnosticDispatch.close();
                thread.quitSafely();
            }
        });
    }

    private void enqueueSlice(long delay) {
        if (!released && running && handle != 0 &&
                outcome != NativeMachine.WAITING_KEY && !isTerminal()) {
            // Rejoin the ordinary queue after each slice so pending controls can run.
            if (delay == 0) worker.post(slice);
            else worker.postDelayed(slice, delay);
        }
    }

    private void scheduleRam(long delay) {
        if (released || handle == 0 || isTerminal()) {
            cancelRamMaintenance();
            return;
        }
        long due = SystemClock.uptimeMillis() + delay;
        if (ramDueAtMs == due) return;
        cancelRamMaintenance();
        if (worker.postAtTime(ramMaintenance, due)) ramDueAtMs = due;
    }

    private void cancelRamMaintenance() {
        if (ramDueAtMs == Long.MAX_VALUE) return;
        worker.removeCallbacks(ramMaintenance);
        ramDueAtMs = Long.MAX_VALUE;
    }

    private boolean joinDueRam(long turnStarted) {
        if (released || !running || isTerminal()) return false;
        long now = SystemClock.uptimeMillis();
        if (!VmRamMaintenance.canJoinTurn(SystemClock.elapsedRealtimeNanos() - turnStarted,
                TARGET_SLICE_NS, now, ramDueAtMs, nextRamSample)) return false;
        cancelRamMaintenance();
        maintainRam();
        return true;
    }

    private void maintainRam() {
        ramDueAtMs = Long.MAX_VALUE;
        if (released || handle == 0 || isTerminal()) return;
        ++ramMaintenanceRounds;
        try {
            beginPhase(VmProgressJournal.Phase.MEMORY);
            final long now = SystemClock.uptimeMillis();
            final boolean more;
            if (now >= nextRamSample) {
                more = NativeMachine.refreshRamPressure(context, handle, false);
                nextRamSample = now + RAM_SAMPLE_INTERVAL_MS;
            } else {
                more = reclaimPending && NativeMachine.maintainRamBudget(handle);
            }
            reclaimPending = more;
            if (more) {
                nextRamSample = Math.min(nextRamSample, now + RAM_RECLAIM_SAMPLE_INTERVAL_MS);
                scheduleRam(RAM_RECLAIM_INTERVAL_MS);
            } else {
                final boolean preparing = running && hasRamReclaimBacking && NativeMachine.prepareRamReclaim(handle);
                final long untilSample = Math.max(0, nextRamSample - SystemClock.uptimeMillis());
                scheduleRam(VmRamMaintenance.delayMillis(running && hasRamReclaimBacking, preparing, untilSample));
            }
            if (outcome == NativeMachine.WAITING_RAM) {
                worker.removeCallbacks(slice);
                enqueueSlice(0);
            }
        } catch (OutOfMemoryError error) {
            report(error);
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "No se pudo ajustar el respaldo de RAM", error);
            scheduleRam(RAM_SAMPLE_INTERVAL_MS);
        } finally {
            endPhase();
        }
    }

    private void runSlice() {
        if (released || !running || handle == 0) return;
        try {
            beginPhase(VmProgressJournal.Phase.CPU);
            long turnStarted = SystemClock.elapsedRealtimeNanos();
            int previous = outcome;
            if (outcome == NativeMachine.RUNNING) cpuPerformance.beforeWork(handle);
            long started = SystemClock.elapsedRealtimeNanos();
            lastSliceSteps = MAX_SLICE_STEPS;
            long step = NativeMachine.step(handle, TARGET_SLICE_NS, cpuPerformance.coordinatorForSharedBus());
            int updated = (int) (step & 0x1ff);
            lastSliceCompleted = step >>> 9;
            peakSliceCompleted = Math.max(peakSliceCompleted, lastSliceCompleted);
            outcome = updated & ~NativeMachine.STEP_VIDEO_DIRTY;
            videoDirty = (updated & NativeMachine.STEP_VIDEO_DIRTY) != 0;
            long elapsed = Math.max(1, SystemClock.elapsedRealtimeNanos() - started);
            lastSliceNanos = elapsed;
            stepNanos += elapsed;
            long now = SystemClock.uptimeMillis();
            journalRun.retired(lastSliceCompleted, now);
            if (outcome == NativeMachine.FAULT) journalRun.faultPhase = VmProgressJournal.Phase.CPU;
            journalRun.state = guestState();
            endPhase();
            if (isTerminal()) progressJournal.saveSoon(journalRun);
            if (outcome != NativeMachine.RUNNING) cpuPerformance.pause();
            else if (lastSliceCompleted > 0) {
                cpuPerformance.report(elapsed);
                cpuPerformance.retired(elapsed, lastSliceCompleted);
            }
            requestFrame();
            if (isTerminal()) {
                running = false;
                sessionClock.change(SystemClock.elapsedRealtime(), false, foreground);
                cancelRamMaintenance();
                publishLiveSession();
                queueDiagnostic(true);
                return;
            }
            if (outcome != previous) {
                publishLiveSession();
                queueDiagnostic(true);
            }
            if (outcome == NativeMachine.RUNNING) {
                long engineWaitNs = lastSliceCompleted == lastSliceSteps ? NativeMachine.engineDelayNs(handle) : 0;
                long delayMs = cpuPerformance.pacing().delayMillis(engineWaitNs,
                        Math.min(elapsed, TARGET_SLICE_NS), lastSliceCompleted > 0);
                enqueueSlice(delayMs);
                if (lastSliceCompleted > 0 && !frameRequested && joinDueRam(turnStarted))
                    ++sliceRamJoinedTurns;
            } else if (outcome == NativeMachine.WAITING_RAM && previous != outcome) {
                nextRamSample = 0;
                scheduleRam(0);
            } else if (outcome == NativeMachine.HALTED) {
                enqueueSlice(HALTED_POLL_DELAY_MS);
            }
        } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
            report(error);
        } finally {
            endPhase();
        }
    }

    private volatile int presentationTarget=60;
    // Main thread only. Keep phase on displays whose refresh is not a multiple of the cap.
    private long nextPresentation;
    void setPresentationTarget(int fps){presentationTarget=fps;nextPresentation=0;}
    private void awaitPresentation(long session, long epoch, long frameTime) {
        if (released || !foreground || handle != session || videoEpoch != epoch) return;
        long period=1_000_000_000L/presentationTarget;
        if(frameTime+500_000 < nextPresentation){
            presentationClock.postFrameCallback(t -> awaitPresentation(session, epoch, t));
            return;
        }
        nextPresentation=(frameTime-nextPresentation>=period?frameTime:nextPresentation)+period;
        worker.post(() -> captureFrame(session, epoch));
    }
    private void requestFrame() {
        if (released || !foreground || handle == 0 || frameRequested || !videoDirty ||
                SystemClock.uptimeMillis() < videoRetryAfter) return;
        long session = handle;
        long epoch = videoEpoch;
        frameRequested = true;
        ++frameRequests;
        worker.postDelayed(frameTimeout, FRAME_TIMEOUT_MS);
        presentationClock.postFrameCallback(frameTime -> awaitPresentation(session, epoch, frameTime));
    }

    private void clearFrameRequest() {
        frameRequested = false;
        worker.removeCallbacks(frameTimeout);
    }

    private void onFrameTimeout() {
        if (released || !foreground || handle == 0 || !frameRequested) return;
        // A lost display callback or packet must not keep later frames locked out.
        ++frameTimeouts;
        videoEpoch++;
        clearFrameRequest();
        refreshVideo();
    }

    private void captureFrame(long session, long epoch) {
        if (released || !foreground || handle != session || videoEpoch != epoch) return;
        long started = SystemClock.elapsedRealtimeNanos();
        boolean queued = false;
        try {
            beginPhase(VmProgressJournal.Phase.VIDEO);
            int[] video = NativeMachine.captureVideo(session, textCells);
            videoDirty = false;
            if (video == null) {
                finishFrame(session, epoch, false);
                return;
            }
            ++framePackets;
            lastFramePacket = SystemClock.uptimeMillis();
            Frame frame = new Frame(video, textCells);
            queued = main.post(() -> displayFrame(session, epoch, frame));
            if (!queued) {
                clearFrameRequest();
                NativeMachine.retryVideo(session);
                videoDirty = true;
            }
        } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
            recoverVideo(session, epoch, error);
        } finally {
            endPhase();
            frameNanos += SystemClock.elapsedRealtimeNanos() - started;
        }
        if (queued && joinDueRam(started)) ++videoRamJoinedTurns;
    }

    private void displayFrame(long session, long epoch, Frame frame) {
        if (released || !foreground || handle != session || videoEpoch != epoch) return;
        try {
            boolean applied = listener.onFrame(frame);
            worker.post(() -> finishFrame(session, epoch, applied));
        } catch (RuntimeException | OutOfMemoryError error) {
            worker.post(() -> recoverVideo(session, epoch, error));
        }
    }

    private void finishFrame(long session, long epoch, boolean applied) {
        if (released || handle != session || videoEpoch != epoch) return;
        clearFrameRequest();
        if (applied) {
            ++frameApplied;
            lastFrameApplied = SystemClock.uptimeMillis();
        }
        try {
            requestFrame();
        } catch (RuntimeException | LinkageError error) {
            recoverVideo(session, epoch, error);
        }
    }

    private void refreshVideo() {
        try {
            NativeMachine.retryVideo(handle);
            videoDirty = true;
            requestFrame();
        } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
            recoverVideo(handle, videoEpoch, error);
        }
    }

    private void recoverVideo(long session, long epoch, Throwable error) {
        if (released || handle != session || videoEpoch != epoch) return;
        Log.w(TAG, "Se descartó un cuadro; el invitado sigue ejecutándose", error);
        clearFrameRequest();
        videoRetryAfter = SystemClock.uptimeMillis() + 1000;
        worker.postDelayed(() -> {
            if (handle == session && videoEpoch == epoch && foreground) refreshVideo();
        }, 1000);
    }

    private record FrameDelivery(long packets, long applied, long timeouts, boolean pending,
                                 long packetAgeMs, long appliedAgeMs) {
        String json() {
            return "{\"packets\":" + packets + ",\"applied\":" + applied
                    + ",\"timeouts\":" + timeouts + ",\"pending\":" + pending
                    + ",\"last_packet_age_ms\":" + (packetAgeMs < 0 ? "null" : packetAgeMs)
                    + ",\"last_applied_age_ms\":" + (appliedAgeMs < 0 ? "null" : appliedAgeMs) + "}";
        }
    }

    private record SessionSample(VmProgressJournal.Run run, VmProgressJournal.Phase phase,
                                 long capturedMs, long startedMs, long processCpuStartMs,
                                 long resumedMs, long backgroundMs, boolean foreground,
                                 boolean continueInBackground, boolean active, boolean hasSession,
                                 boolean stopped, int outcome, boolean debug) {}

    private record WorkerTiming(long stepNanos, long sampledUs, long workerCpuUs,
                                long frameNanos, long frameRequests, long ramMaintenanceRounds,
                                long videoRamJoinedTurns, long sliceRamJoinedTurns,
                                long lastSliceSteps, long lastSliceCompleted, long peakSliceCompleted,
                                long lastSliceNanos, long captureNanos) {}

    private record CaptureTime(long startedWallMs, long startedElapsedNs,
                               long completedWallMs, long completedElapsedNs) {}

    private record DiagnosticSnapshot(long nativeSnapshot, SessionSample session, WorkerTiming timing,
                                      FrameDelivery frames, VmCpuPerformance.Snapshot performance,
                                      CaptureTime captureTime) {}

    /** VM owner thread only. Copies counters and leases a detached native snapshot, never JSON/pages. */
    private DiagnosticSnapshot captureDiagnostic(boolean closing) {
        long captureStartedWallMs = System.currentTimeMillis();
        long captureStarted = SystemClock.elapsedRealtimeNanos();
        long nativeSnapshot = NativeMachine.captureDiagnostic(handle, true);
        if (nativeSnapshot == 0) throw new IllegalStateException("No se pudo capturar el diagnóstico.");
        try {
            long now = SystemClock.elapsedRealtime();
            long uptime = SystemClock.uptimeMillis();
            long workerCpuNs = Debug.threadCpuTimeNanos();
            long workerCpuUs = sessionWorkerCpuStartNs >= 0 && workerCpuNs >= sessionWorkerCpuStartNs
                    ? (workerCpuNs - sessionWorkerCpuStartNs) / 1000 : -1;
            SessionSample session = new SessionSample(journalRun, journalRun.phase, now, sessionStarted,
                    sessionProcessCpuStartMs, sessionClock.activeAt(now), sessionClock.backgroundAt(now),
                    foreground, continueInBackground, !closing && running && !isTerminal(),
                    !closing, !closing && isTerminal(), outcome, debugSelfTest);
            FrameDelivery frames = new FrameDelivery(framePackets, frameApplied, frameTimeouts,
                    frameRequested, lastFramePacket < 0 ? -1 : uptime - lastFramePacket,
                    lastFrameApplied < 0 ? -1 : uptime - lastFrameApplied);
            VmCpuPerformance.Snapshot performance = cpuPerformance.snapshot();
            long captureCompleted = SystemClock.elapsedRealtimeNanos();
            CaptureTime captureTime = new CaptureTime(captureStartedWallMs, captureStarted,
                    System.currentTimeMillis(), captureCompleted);
            diagnosticCaptureNanos += captureCompleted - captureStarted;
            WorkerTiming timing = new WorkerTiming(stepNanos, captureCompleted / 1000,
                    workerCpuUs, frameNanos, frameRequests, ramMaintenanceRounds, videoRamJoinedTurns,
                    sliceRamJoinedTurns, lastSliceSteps, lastSliceCompleted, peakSliceCompleted,
                    lastSliceNanos, diagnosticCaptureNanos);
            return new DiagnosticSnapshot(nativeSnapshot, session, timing, frames, performance, captureTime);
        } catch (RuntimeException | LinkageError | OutOfMemoryError failure) {
            NativeMachine.releaseDiagnostic(nativeSnapshot);
            throw failure;
        }
    }

    private void queueDiagnostic(boolean saveNow) {
        queueDiagnostic(saveNow, false, null, null);
    }

    /** Called only at VM owner-thread boundaries, including explicit stop/export requests. */
    private void queueDiagnostic(boolean saveNow, boolean closing, String errorMessage,
                                 Consumer<String> ready) {
        VmProgressJournal.Run run = journalRun;
        if (handle == 0 || run == null || SystemClock.uptimeMillis() < diagnosticRetryAfter) {
            queueCachedDiagnostic(run, closing, errorMessage, ready);
            return;
        }
        try {
            DiagnosticSnapshot snapshot = captureDiagnostic(closing);
            boolean submitted = false;
            try {
                Runnable publication = () -> publishState(snapshot, saveNow, errorMessage, ready);
                submitted = closing || errorMessage != null || ready != null
                        ? diagnosticDispatch.publish(publication)
                        : diagnosticDispatch.publishLatest(publication,
                                () -> NativeMachine.releaseDiagnostic(snapshot.nativeSnapshot()));
                if (!submitted && ready != null)
                    send(() -> ready.accept(run == journalRun ? lastDiagnostic() : ""));
            } finally {
                // Also release if executor queue allocation fails, not only after shutdown.
                if (!submitted) NativeMachine.releaseDiagnostic(snapshot.nativeSnapshot());
            }
        } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
            // A failed observation must not stop an otherwise healthy guest.
            Log.w(TAG, "No se pudo capturar una muestra de diagnóstico", error);
            queueCachedDiagnostic(run, closing, errorMessage, ready);
        }
    }

    private void resetDiagnosticSession(SessionSample session) {
        resetDiagnosticSession(session.run());
        if (diagnosticSamplesStarted) return;
        diagnosticSamplesStarted = true;
        lastProcessSampleMs = session.startedMs();
        lastProcessCpu = session.processCpuStartMs();
        nextAndroidSample = session.startedMs();
    }

    private void resetDiagnosticSession(VmProgressJournal.Run run) {
        if (diagnosticRun == run) return;
        diagnosticRun = run;
        diagnosticSamplesStarted = false;
        ramHistory.clear();
        lastDiagnosticSave = lastDiagnosticSaveAttempt = diagnosticRetryAfter = 0;
        lastDiagnosticCommitWallMs = lastDiagnosticCommitElapsedNs = -1;
        lastPersistedDiagnosticSource = "";
        statusNanos = statusSnapshots = diagnosticWrites = diagnosticWriteNanos = 0;
        lastLoggedStatus = "";
        lastProcessSampleMs = lastProcessCpu = 0;
        processCpuPercent = androidPssKiB = androidRssKiB = hostTotalBytes = hostAvailableBytes = -1;
        nextAndroidSample = 0;
    }

    /** Diagnostic thread only. No access to mutable guest/session state while formatting. */
    private String buildDiagnostic(DiagnosticSnapshot snapshot) {
        SessionSample session = snapshot.session();
        WorkerTiming timing = snapshot.timing();
        long now = SystemClock.elapsedRealtime();
        if (now >= nextAndroidSample) {
            sampleHostMemory(now);
            nextAndroidSample = now + ANDROID_SAMPLE_INTERVAL_MS;
        }
        String workerCpuUs = timing.workerCpuUs() < 0 ? "null" : Long.toString(timing.workerCpuUs());
        long processCpu = Process.getElapsedCpuTime();
        long processCpuMs = processCpu - session.processCpuStartMs();
        if (now - lastProcessSampleMs >= 400) {
            processCpuPercent = 100 * Math.max(0, processCpu - lastProcessCpu) / (now - lastProcessSampleMs);
            lastProcessSampleMs = now;
            lastProcessCpu = processCpu;
        }
        ++statusSnapshots;
        String report = withBuildMetadata(NativeMachine.serializeDiagnostic(snapshot.nativeSnapshot()),
                ",\"journal_session_started_ms\":" + session.run().startedWall
                + ",\"elapsed_ms\":" + (session.capturedMs() - session.startedMs())
                + ",\"phase\":" + (session.phase() == null ? "null" : JSONObject.quote(session.phase().name()))
                + ",\"host_phase\":\"DIAGNOSTIC\""
                + ",\"android_pss_kib\":" + androidPssKiB
                // Share of the device RAM this process holds, 0..100. The S22+ run
                // of 2026-12-07 was killed by the system at 57.
                + ",\"oom_risk_score\":" + (hostTotalBytes > 0 && androidPssKiB >= 0
                        ? Math.min(100L, androidPssKiB * 1024L * 100L / hostTotalBytes) : -1)
                + ",\"session_runtime\":{\"resumed_ms\":" + session.resumedMs()
                + ",\"background_ms\":" + session.backgroundMs()
                + ",\"console_attached\":" + session.foreground()
                + ",\"continues_in_background\":" + session.continueInBackground() + "}"
                + ",\"android_device\":{\"manufacturer\":" + JSONObject.quote(Build.MANUFACTURER)
                + ",\"model\":" + JSONObject.quote(Build.MODEL)
                + ",\"hardware\":" + JSONObject.quote(Build.HARDWARE)
                + (Build.VERSION.SDK_INT >= 31 ? ",\"soc_manufacturer\":" + JSONObject.quote(Build.SOC_MANUFACTURER)
                        + ",\"soc_model\":" + JSONObject.quote(Build.SOC_MODEL) : "")
                + ",\"ram_total_bytes\":" + hostTotalBytes
                + ",\"ram_available_bytes\":" + hostAvailableBytes
                + ",\"ram_used_bytes\":" + (hostTotalBytes >= 0 && hostAvailableBytes >= 0
                        ? Math.max(0, hostTotalBytes - hostAvailableBytes) : -1)
                + ",\"ram_low\":" + hostMemoryPressure
                + ",\"process_pss_kib\":" + androidPssKiB + ",\"process_rss_kib\":" + androidRssKiB
                + ",\"process_cpu_percent\":" + processCpuPercent
                + ",\"memory_sample_age_ms\":" + Math.max(0, now - deviceSampleAt) + "}"
                + snapshot.performance().diagnosticFields()
                + ",\"host_vbe\":" + vbePresentation.json()
                + ",\"frame_delivery\":" + snapshot.frames().json()
                + ",\"worker_timing\":{\"step_us\":" + timing.stepNanos() / 1000
                + ",\"sample_elapsed_us\":" + timing.sampledUs()
                + ",\"host_thread_cpu_us\":" + workerCpuUs
                + ",\"host_process_cpu_ms\":" + processCpuMs
                + ",\"frame_us\":" + timing.frameNanos() / 1000
                + ",\"frame_requests\":" + timing.frameRequests()
                + ",\"ram_maintenance_rounds\":" + timing.ramMaintenanceRounds()
                + ",\"video_ram_joined_turns\":" + timing.videoRamJoinedTurns()
                + ",\"slice_ram_joined_turns\":" + timing.sliceRamJoinedTurns()
                + ",\"diagnostic_us\":" + statusNanos / 1000
                + ",\"diagnostic_capture_us\":" + timing.captureNanos() / 1000
                + ",\"diagnostic_snapshots\":" + statusSnapshots
                + ",\"diagnostic_writes\":" + diagnosticWrites
                + ",\"diagnostic_write_us\":" + diagnosticWriteNanos / 1000
                + ",\"diagnostic_last_commit_wall_ms\":"
                + (lastDiagnosticCommitWallMs < 0 ? "null" : lastDiagnosticCommitWallMs)
                + ",\"diagnostic_last_commit_elapsed_realtime_ns\":"
                + (lastDiagnosticCommitElapsedNs < 0 ? "null" : "\"" + lastDiagnosticCommitElapsedNs + "\"")
                + ",\"last_slice_steps_requested\":" + timing.lastSliceSteps()
                + ",\"last_slice_steps_completed\":" + timing.lastSliceCompleted()
                + ",\"peak_slice_steps_completed\":" + timing.peakSliceCompleted()
                + ",\"last_slice_us\":" + timing.lastSliceNanos() / 1000
                + ",\"next_slice_steps_requested\":" + MAX_SLICE_STEPS
                + ",\"max_steps_per_slice\":" + MAX_SLICE_STEPS
                + ",\"target_slice_us\":" + TARGET_SLICE_NS / 1000
                + ",\"diagnostic_save_interval_ms\":" + DIAGNOSTIC_INTERVAL_MS + "}");
        CaptureTime captured = snapshot.captureTime();
        // Capture timestamps describe the owner-thread observation; serialization
        // and fsync may finish later on this independent diagnostic executor.
        return VmDiagnosticCheckpoint.captured(addRamHistory(report, session),
                captured.startedWallMs(), captured.startedElapsedNs(),
                captured.completedWallMs(), captured.completedElapsedNs());
    }

    private void sampleHostMemory(long now) {
        deviceSampleAt = now;
        try {
            long pss = Debug.getPss();
            androidPssKiB = pss > 0 ? pss : -1;
            android.app.ActivityManager.MemoryInfo memory = NativeMachine.memoryInfo(context);
            hostTotalBytes = memory != null && memory.totalMem > 0 ? memory.totalMem : -1;
            hostAvailableBytes = memory != null ? memory.availMem : -1;
            hostMemoryPressure = memory != null && memory.lowMemory;
        } catch (RuntimeException unavailable) {
            androidPssKiB = hostTotalBytes = hostAvailableBytes = -1;
            hostMemoryPressure = false;
        }
        androidRssKiB = -1;
        try (BufferedReader status = new BufferedReader(new FileReader("/proc/self/status"))) {
            for (String line; (line = status.readLine()) != null;) {
                if (!line.startsWith("VmRSS:")) continue;
                androidRssKiB = Long.parseLong(line.substring(6).trim().split("\\s+", 2)[0]);
                break;
            }
        } catch (IOException | SecurityException | NumberFormatException unavailable) {
            // Some Android system images restrict access to process counters.
        }
    }

    private String addRamHistory(String report, SessionSample session) {
        try {
            JSONObject root = new JSONObject(report);
            long actualSteps = VmProgressJournal.recordedSteps(root);
            String faultDetail = session.outcome() == NativeMachine.FAULT
                    ? VmProgressJournal.faultDetail(root) : "";
            worker.post(() -> {
                if (journalRun != session.run()) return;
                if (actualSteps > journalRun.steps) journalRun.steps = actualSteps;
                if (!faultDetail.isEmpty() && journalRun.detail.isEmpty()) {
                    journalRun.detail = faultDetail;
                    publishLiveSession();
                    progressJournal.saveSoon(journalRun);
                }
            });
            JSONObject ram = root.optJSONObject("ram_profile");
            JSONObject boot = root.optJSONObject("boot_progress");
            if (ram == null || boot == null) return report;
            long elapsed = root.optLong("elapsed_ms");
            String state = root.optString("status");
            JSONObject previous = ramHistory.peekLast();
            if (previous == null || elapsed - previous.optLong("elapsed_ms") >= DIAGNOSTIC_INTERVAL_MS ||
                    !state.equals(previous.optString("status"))) {
                JSONObject row = new JSONObject();
                row.put("elapsed_ms", elapsed);
                row.put("session_steps", boot.optLong("session_steps"));
                row.put("status", state);
                copySample(root, row, "iso_bytes", "android_pss_kib");
                copySample(root.optJSONObject("android_device"), row, "ram_used_bytes", "process_rss_kib");
                copySample(ram, row, "populated_virtual_bytes", "resident_payload_bytes", "resident_metadata_bytes",
                        "resident_cache_bytes", "resident_budget_bytes", "resident_dense_pages",
                        "field_write_coefficient_pages", "field_write_saved_bytes",
                        "field_write_overwritten_connectors", "field_write_overwritten_dense_pages",
                        "pressure_released_resident_bytes", "pressure_status");
                copySample(ram.optJSONObject("access_pressure"), row, "forced_failures", "forced_reclaim_max_ns");
                copySample(root.optJSONObject("machine"), row, "cpu_mode", "rip_hex");
                if (ramHistory.size() == 24) ramHistory.removeFirst();
                ramHistory.addLast(row);
            }
            return report.substring(0, report.length() - 1) +
                    ",\"ram_history\":" + new JSONArray(ramHistory) + "}";
        } catch (JSONException error) {
            return report;
        }
    }

    private static void copySample(JSONObject from, JSONObject into, String... fields) throws JSONException {
        if (from == null) return;
        for (String field : fields) {
            if (from.has(field)) into.put(field, from.get(field));
        }
    }

    /** Single diagnostic executor only. The native lease survives VM close and is always released. */
    private void publishState(DiagnosticSnapshot snapshot, boolean saveNow, String errorMessage,
                              Consumer<String> ready) {
        SessionSample session = snapshot.session();
        long started = SystemClock.elapsedRealtimeNanos();
        boolean current = session.run() == journalRun;
        try {
            if (!current) {
                if (ready != null) send(() -> ready.accept(""));
                return;
            }
            resetDiagnosticSession(session);
            session.run().hostPhase = VmProgressJournal.HostPhase.DIAGNOSTIC;
            progressJournal.saveSoon(session.run());
            String json = buildDiagnostic(snapshot);
            // Opening a replacement while formatting must not publish an old session over it.
            if (session.run() != journalRun) {
                if (ready != null) send(() -> ready.accept(""));
                return;
            }
            if (errorMessage != null) json = errorDiagnostic(session.run(), errorMessage, json);
            lastDiagnosticResult = new DiagnosticResult(session.run(), json);
            if (session.debug() && !Integer.toString(session.outcome()).equals(lastLoggedStatus)) {
                Log.i(TAG, json);
                lastLoggedStatus = Integer.toString(session.outcome());
            }
            // A failed atomic checkpoint leaves the last-success clock intact.
            // Retry ordinary publication at most once a second without relabeling a stale file.
            long now = SystemClock.uptimeMillis();
            boolean checkpointDue = now - lastDiagnosticSave >= DIAGNOSTIC_INTERVAL_MS
                    && (lastDiagnosticSaveAttempt == 0 || now - lastDiagnosticSaveAttempt >= 1_000);
            // Console state is independent of the durability checkpoint and its fsync latency.
            if (errorMessage == null)
                postState(new StateUpdate(json, session.active(), session.hasSession(), session.stopped(), true, session.run()));
            if (saveNow || checkpointDue)
                saveDiagnostic(json);
            String result = json;
            if (errorMessage != null) send(() -> {
                if (session.run() == journalRun) listener.onSavedDiagnostic(result);
            });
            if (ready != null) send(() -> ready.accept(session.run() == journalRun ? result : ""));
        } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
            if (session.run() == journalRun)
                diagnosticRetryAfter = SystemClock.uptimeMillis() + DIAGNOSTIC_INTERVAL_MS;
            Log.w(TAG, "Se omitió una actualización de diagnóstico", error);
            if (ready != null) send(() -> ready.accept(session.run() == journalRun ? lastDiagnostic() : ""));
        } finally {
            try {
                if (current) {
                    statusNanos += SystemClock.elapsedRealtimeNanos() - started;
                    session.run().hostPhase = VmProgressJournal.HostPhase.IDLE;
                    progressJournal.saveSoon(session.run());
                }
            } finally {
                NativeMachine.releaseDiagnostic(snapshot.nativeSnapshot());
            }
        }
    }

    private void queueCachedDiagnostic(VmProgressJournal.Run run, boolean closing, String errorMessage,
                                       Consumer<String> ready) {
        String latest = lastDiagnostic();
        String cached = latest.isEmpty() && run == null ? persistedDiagnostic : latest;
        Runnable publication = () -> {
            if (run != journalRun) {
                if (ready != null) send(() -> ready.accept(""));
                return;
            }
            try {
                resetDiagnosticSession(run);
                if (run != null) run.hostPhase = VmProgressJournal.HostPhase.DIAGNOSTIC;
                String json = errorMessage == null || run == null ? cached : errorDiagnostic(run, errorMessage, cached);
                if (errorMessage != null || closing) {
                    lastDiagnosticResult = new DiagnosticResult(run, json);
                    if (errorMessage == null)
                        postState(new StateUpdate(json, false, false, false, true, run));
                    saveDiagnostic(json);
                    if (errorMessage != null) send(() -> {
                        if (run == journalRun) listener.onSavedDiagnostic(json);
                    });
                }
                if (ready != null) send(() -> ready.accept(run == journalRun ? json : ""));
            } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
                Log.w(TAG, "No se pudo publicar el diagnóstico conservado", error);
                if (ready != null) send(() -> ready.accept(run == journalRun ? cached : ""));
            } finally {
                if (run != null) {
                    run.hostPhase = VmProgressJournal.HostPhase.IDLE;
                    progressJournal.saveSoon(run);
                }
            }
        };
        boolean submitted = closing || errorMessage != null || ready != null
                ? diagnosticDispatch.publish(publication)
                : diagnosticDispatch.publishLatest(publication, () -> {});
        if (!submitted && ready != null)
            send(() -> ready.accept(run == journalRun ? cached : ""));
    }

    private static String errorDiagnostic(VmProgressJournal.Run run, String message, String snapshot) {
        return withBuildMetadata("{\"schema\":\"reverse-windows-android-error-v1\","
                + "\"status\":\"fault\",\"message\":" + JSONObject.quote(message)
                + ",\"journal_session_started_ms\":" + run.startedWall
                + ",\"host_phase\":\"DIAGNOSTIC\""
                + ",\"last_machine_diagnostic\":" + (snapshot.isEmpty() ? "null" : snapshot) + "}");
    }

    private void postState(StateUpdate state) {
        if (queuedState.getAndSet(state) == null) send(() -> {
            StateUpdate last = queuedState.getAndSet(null);
            if (last != null && last.run() == journalRun) {
                // A late full snapshot may update details, never overwrite fresher control state.
                liveTicker.refresh();
                listener.onState(last.json(), last.running(), last.session(), last.stopped(), last.detailed());
            }
        });
    }

    private VmProgressJournal.State guestState() {
        return switch (outcome) {
            case NativeMachine.WAITING_KEY -> VmProgressJournal.State.WAITING_KEY;
            case NativeMachine.WAITING_RAM -> VmProgressJournal.State.WAITING_RAM;
            case NativeMachine.HALTED -> VmProgressJournal.State.WAITING_IRQ;
            case NativeMachine.FAULT -> VmProgressJournal.State.FAULT;
            case NativeMachine.STOPPED -> VmProgressJournal.State.GUEST_STOP;
            default -> VmProgressJournal.State.RUNNING;
        };
    }

    private void recordState(VmProgressJournal.State state, String detail) {
        if (journalRun == null) return;
        journalRun.detail = detail;
        journalRun.state = state;
        publishLiveSession();
        progressJournal.saveSoon(journalRun);
    }

    private void beginPhase(VmProgressJournal.Phase phase) {
        if (journalRun != null) journalRun.beginPhase(phase);
    }

    private void endPhase() {
        if (journalRun != null) journalRun.phase = null;
    }

    private static String withBuildMetadata(String json) {
        return withBuildMetadata(json, "");
    }

    private static String withBuildMetadata(String json, String extraFields) {
        if (json == null || !json.startsWith("{\"")) {
            throw new IllegalStateException("El diagnóstico de la máquina virtual no es válido.");
        }
        // Preserve the native JSON's full 64-bit register values.
        return "{" + BUILD_METADATA + "," + json.substring(1, json.length() - 1) + extraFields + "}";
    }

    private void saveDiagnostic(String json) {
        if (json.isEmpty() || json.equals(persistedDiagnostic) || json.equals(lastPersistedDiagnosticSource)) return;
        lastDiagnosticSaveAttempt = SystemClock.uptimeMillis();
        long started = SystemClock.elapsedRealtimeNanos();
        try {
            String stored = VmDiagnosticCheckpoint.persisted(json, System.currentTimeMillis(), started,
                    DIAGNOSTIC_INTERVAL_MS, lastDiagnosticCommitWallMs, lastDiagnosticCommitElapsedNs,
                    new VmDiagnosticCheckpoint.AtomicSink() {
                        @Override public OutputStream begin() throws IOException { return diagnosticFile.startWrite(); }
                        @Override public void commit(OutputStream output) throws IOException {
                            FileOutputStream fileOutput = (FileOutputStream) output;
                            // Surface a failed data sync before AtomicFile publishes
                            // the replacement; a failed sync retains the old file.
                            fileOutput.flush();
                            fileOutput.getFD().sync();
                            diagnosticFile.finishWrite(fileOutput);
                        }
                        @Override public void rollback(OutputStream output) {
                            diagnosticFile.failWrite((FileOutputStream) output);
                        }
                    });
            // These times are known only after finishWrite. The stored file
            // labels its earlier timestamp as write-start, not commit-end.
            lastDiagnosticCommitWallMs = System.currentTimeMillis();
            lastDiagnosticCommitElapsedNs = SystemClock.elapsedRealtimeNanos();
            lastDiagnosticSave = SystemClock.uptimeMillis();
            ++diagnosticWrites;
            persistedDiagnostic = stored;
            lastPersistedDiagnosticSource = json;
        } catch (IOException | RuntimeException | OutOfMemoryError error) {
            Log.w(TAG, "No se pudo conservar el último diagnóstico", error);
        } finally {
            diagnosticWriteNanos += SystemClock.elapsedRealtimeNanos() - started;
        }
    }

    private boolean isTerminal() {
        return outcome == NativeMachine.FAULT || outcome == NativeMachine.STOPPED;
    }

    private void closeMachine() {
        KernelDebugBridge bridge = kernelDebugBridge;
        kernelDebugBridge = null;
        if (bridge != null) bridge.close();
        cpuPerformance.pause();
        worker.removeCallbacks(slice);
        cancelRamMaintenance();
        running = false;
        sessionClock.change(SystemClock.elapsedRealtime(), false, foreground);
        clearFrameRequest();
        videoDirty = false;
        releaseHeldInput();
        videoEpoch++;
        videoRetryAfter = 0;
        if (handle == 0) {
            publishLiveSession();
            return;
        }
        long current = handle;
        handle = 0;
        publishLiveSession();
        beginPhase(VmProgressJournal.Phase.FLUSH);
        try {
            try {
                NativeMachine.flush(current);
            } finally {
                NativeMachine.close(current);
            }
        } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
            if (journalRun != null) journalRun.faultPhase = VmProgressJournal.Phase.FLUSH;
            throw error;
        } finally {
            endPhase();
        }
    }

    private void report(Throwable error) {
        cpuPerformance.pause();
        worker.removeCallbacks(slice);
        cancelRamMaintenance();
        running = false;
        sessionClock.change(SystemClock.elapsedRealtime(), false, foreground);
        String detail = error.getMessage();
        String message = detail == null || detail.isEmpty() ? error.getClass().getSimpleName() : detail;
        boolean hasSession = handle != 0;
        boolean belongsToRun = hasSession || journalRun != null && journalRun.state.sessionOpen;
        if (hasSession) outcome = NativeMachine.FAULT;
        if (belongsToRun) {
            if (journalRun.phase != null) journalRun.faultPhase = journalRun.phase;
            if (error instanceof OutOfMemoryError) {
                try {
                    journalRun.memoryAtFault = NativeMachine.memoryInfo(context);
                } catch (RuntimeException | OutOfMemoryError ignored) {
                    // Keep the step count and failed operation even without an Android memory sample.
                }
            }
            recordState(VmProgressJournal.State.FAULT, message);
        }
        endPhase();
        queuedState.set(null);
        VmProgressJournal.Run errorRun = journalRun;
        send(() -> {
            if (errorRun != journalRun) return;
            liveTicker.refresh();
            listener.onError(message, hasSession);
        });
        if (!belongsToRun) return;
        if (hasSession && !(error instanceof OutOfMemoryError)) {
            queueDiagnostic(true, false, message, null);
        } else {
            queueCachedDiagnostic(journalRun, false, message, null);
        }
    }

    private void send(Runnable action) {
        main.post(() -> {
            if (released) return;
            try {
                action.run();
            } catch (RuntimeException | OutOfMemoryError error) {
                Log.w(TAG, "La consola no pudo mostrar una actualización", error);
            }
        });
    }
}
