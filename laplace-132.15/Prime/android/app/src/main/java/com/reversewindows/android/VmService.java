package com.reversewindows.android;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Binder;
import android.os.Build;
import android.os.IBinder;
import android.os.PowerManager;
import android.util.Log;

import java.io.File;

public final class VmService extends Service implements VmWorker.Listener {
    private static final String CHANNEL = "reverse-windows-session";
    private static final int SESSION_NOTIFICATION = 41;
    private static final String PAUSE = "com.reversewindows.action.PAUSE";
    private static final String RESUME = "com.reversewindows.action.RESUME";

    final class ConsoleBinding extends Binder {
        VmService service() { return VmService.this; }
    }

    private final ConsoleBinding binding = new ConsoleBinding();
    private VmWorker worker;
    private VmWorker.Listener console;
    private NotificationManager notifications;
    private PowerManager.WakeLock wake;
    private boolean promoted, requested, resumable;
    private Runnable pendingBoot;
    private boolean running, hasSession, stopped, detailed;
    private VmLiveProgress progress;
    private boolean awaitingNewSession;
    private long startingAfterSessionId = -1;
    private long failedProgressSessionId = -1;
    private boolean failedProgressHadSession, failedBeforeNewSession;
    private String state = "", error = "", savedDiagnostic = "";
    private VmProgressJournal.Recovery previousRun;
    private String notificationStatus = "";

    @Override public void onCreate() {
        super.onCreate();
        notifications = getSystemService(NotificationManager.class);
        notifications.createNotificationChannel(new NotificationChannel(
                CHANNEL, "Máquina Windows", NotificationManager.IMPORTANCE_LOW));
        PowerManager power = getSystemService(PowerManager.class);
        if (power != null) wake = power.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "REVERSE:VM");
        if (wake != null) wake.setReferenceCounted(false);
        worker = new VmWorker(this, new File(getFilesDir(), "windows-data.rqvd"), this);
        worker.setContinueInBackground(getSharedPreferences("vm", MODE_PRIVATE)
                .getBoolean("continue_in_background", true));
        worker.loadDiagnostic();
    }

    @Override public IBinder onBind(Intent intent) { return binding; }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        if (!promote()) {
            requested = false;
            pendingBoot = null;
            onError("Android no pudo mantener la sesión en segundo plano.", hasSession);
            return START_NOT_STICKY;
        }
        if (pendingBoot != null) {
            Runnable boot = pendingBoot;
            pendingBoot = null;
            boot.run();
        }
        if (intent != null) {
            if (PAUSE.equals(intent.getAction()))
                worker.setRunning(false, VmProgressJournal.State.NOTIFICATION_PAUSE);
            if (RESUME.equals(intent.getAction())) worker.setRunning(true);
        }
        if (!requested && !hasSession) stopForegroundSession();
        return START_NOT_STICKY;
    }

    VmWorker worker() { return worker; }

    void attach(VmWorker.Listener listener) {
        console = listener;
        boolean replayProgress = progress != null && acceptsProgress(progress);
        if (!awaitingNewSession && replayProgress) listener.onProgress(progress);
        if (awaitingNewSession || progress == null && requested && !hasSession && error.isEmpty())
            listener.onSessionStarting();
        else if (progress == null || replayProgress) listener.onState(state, running, hasSession, stopped, detailed);
        if (!error.isEmpty()) listener.onError(error, hasSession);
        if (!savedDiagnostic.isEmpty()) listener.onSavedDiagnostic(savedDiagnostic);
        if (previousRun != null) listener.onPreviousRun(previousRun);
        worker.setForeground(true);
        if (promoted) updateNotification();
    }

    void detach(VmWorker.Listener listener) {
        if (console != listener) return;
        console = null;
        worker.setForeground(false);
        if (promoted) updateNotification();
    }

    boolean startMachine(File disk, int source, android.net.Uri iso, boolean debug, VmBootOptions options) {
        if (requested || hasSession || worker.secureBootImporting()) return false;
        requested = true;
        awaitingNewSession = true;
        startingAfterSessionId = progress == null ? -1 : progress.sessionId();
        failedProgressSessionId = -1;
        state = savedDiagnostic = "";
        detailed = false;
        error = "";
        pendingBoot = () -> worker.start(disk, source, iso, debug, options);
        try {
            // Called from a visible console. Android owns the started service
            // after Home, task dismissal or an Activity recreation.
            startForegroundService(new Intent(this, VmService.class));
        } catch (RuntimeException failure) {
            requested = false;
            pendingBoot = null;
            onError("Android bloqueó la ejecución en segundo plano.", false);
            return false;
        }
        return true;
    }

    private boolean promote() {
        if (promoted) return true;
        try {
            Notification notification = notification("Iniciando Windows…");
            if (Build.VERSION.SDK_INT >= 34)
                startForeground(SESSION_NOTIFICATION, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
            else
                startForeground(SESSION_NOTIFICATION, notification);
            promoted = true;
            updateNotification();
            return true;
        } catch (RuntimeException error) {
            Log.e("ReverseWindows", "No se pudo iniciar el servicio de sesión", error);
            return false;
        }
    }

    private PendingIntent action(String action, int code) {
        return PendingIntent.getService(this, code, new Intent(this, VmService.class).setAction(action),
                PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
    }

    private Notification notification(String text) {
        PendingIntent open = PendingIntent.getActivity(this, 0,
                new Intent(this, MainActivity.class).addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP | Intent.FLAG_ACTIVITY_SINGLE_TOP),
                PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
        Notification.Builder view = new Notification.Builder(this, CHANNEL)
                .setContentTitle("Windows Reverse")
                .setContentText(text)
                .setSmallIcon(android.R.drawable.ic_menu_view)
                .setContentIntent(open)
                .setOnlyAlertOnce(true)
                .setOngoing(true)
                .setCategory(Notification.CATEGORY_SERVICE);
        if (Build.VERSION.SDK_INT >= 31)
            view.setForegroundServiceBehavior(Notification.FOREGROUND_SERVICE_IMMEDIATE);
        if (resumable) view.addAction(new Notification.Action.Builder(
                android.graphics.drawable.Icon.createWithResource(this,
                        running ? android.R.drawable.ic_media_pause : android.R.drawable.ic_media_play),
                running ? "Pausar" : "Continuar", running ? action(PAUSE, 1) : action(RESUME, 2)).build());
        return view.build();
    }

    private void updateNotification() {
        updateWake(promoted && (running || requested));
        if (!promoted) return;
        String text = !error.isEmpty() ? "Sesión detenida por un fallo"
                : stopped ? "Invitado detenido"
                : progress != null && "STOPPING".equals(progress.state()) ? "Guardando el QSSD y apagando la máquina"
                : running ? (console == null ? "Máquina virtual en segundo plano" : "Máquina virtual en ejecución")
                : hasSession ? "Máquina en pausa" : "Iniciando Windows…";
        if (text.equals(notificationStatus)) return;
        notificationStatus = text;
        try {
            notifications.notify(SESSION_NOTIFICATION, notification(text));
        } catch (RuntimeException failure) {
            Log.w("ReverseWindows", "No se pudo actualizar la notificación de la sesión", failure);
        }
    }

    private void updateWake(boolean keepRunning) {
        if (wake == null || wake.isHeld() == keepRunning) return;
        try {
            if (keepRunning) wake.acquire();
            else wake.release();
        } catch (RuntimeException failure) {
            Log.w("ReverseWindows", "No se pudo ajustar el bloqueo de suspensión", failure);
        }
    }

    private void stopForegroundSession() {
        updateWake(false);
        if (promoted) {
            promoted = false;
            notificationStatus = "";
            stopForeground(STOP_FOREGROUND_REMOVE);
        }
        stopSelf();
    }

    @Override public void onState(String json, boolean active, boolean session, boolean terminal, boolean full) {
        if (awaitingNewSession || progress != null && !acceptsProgress(progress)) return;
        state = json;
        detailed = full;
        if (full && !json.isEmpty()) savedDiagnostic = json;
        if (progress == null) {
            boolean changed = running != active || hasSession != session || stopped != terminal || !error.isEmpty();
            running = active;
            hasSession = session;
            stopped = terminal;
            resumable = session && !terminal;
            error = "";
            if (session || !active) requested = false;
            if (changed) {
                if (session) updateNotification();
                else stopForegroundSession();
            }
        }
        // Progress is sampled immediately before this callback. A slower JSON
        // publication may add details, but cannot restore an earlier run state.
        if (console != null) console.onState(json, running, hasSession, stopped, full);
    }

    @Override public void onProgress(VmLiveProgress sample) {
        if (sample == null || !sample.isNewerThan(progress)) return;
        if (awaitingNewSession && sample.sessionId() <= startingAfterSessionId) return;
        if (!acceptsProgress(sample)) return;
        boolean replaced = progress == null || sample.sessionId() != progress.sessionId();
        boolean stateChanged = replaced || running != sample.running() || hasSession != sample.hasSession()
                || stopped != sample.terminal() || !progress.state().equals(sample.state())
                || !progress.detail().equals(sample.detail());
        if (replaced) {
            state = savedDiagnostic = "";
            detailed = false;
            failedProgressSessionId = -1;
            error = "";
        }
        progress = sample;
        awaitingNewSession = false;
        running = sample.running();
        hasSession = sample.hasSession();
        stopped = sample.terminal();
        boolean starting = "STARTING".equals(sample.state());
        boolean stopping = "STOPPING".equals(sample.state());
        requested = starting || stopping;
        resumable = hasSession && !stopped && !starting && !stopping;
        error = "FAULT".equals(sample.state())
                ? !sample.detail().isEmpty() ? sample.detail()
                    : !error.isEmpty() ? error : "Fallo de la máquina virtual"
                : "";
        if (sample.sessionId() == failedProgressSessionId && !"FAULT".equals(sample.state()))
            failedProgressSessionId = -1;
        if (stateChanged) {
            // STOPPING may already have no native handle while QSSD flush is
            // still in progress. Keep the service until a final stop/fault.
            if (hasSession || starting || stopping) updateNotification();
            else stopForegroundSession();
        }
        if (console != null) console.onProgress(sample);
    }

    private boolean acceptsProgress(VmLiveProgress sample) {
        if (sample.sessionId() != failedProgressSessionId) return true;
        // A new sampling timestamp does not make an old owner-state anchor new.
        // In particular, a failed promotion must keep its error instead of
        // accepting USER_STOP from the preceding, already closed session.
        if (failedBeforeNewSession) return false;
        if ("FAULT".equals(sample.state())) return true;
        return failedProgressHadSession && ("STOPPING".equals(sample.state())
                || "USER_STOP".equals(sample.state()) || "SERVICE_STOP".equals(sample.state()));
    }

    @Override public void onError(String message, boolean session) {
        failedProgressSessionId = progress == null ? startingAfterSessionId : progress.sessionId();
        failedProgressHadSession = session;
        failedBeforeNewSession = awaitingNewSession;
        awaitingNewSession = false;
        error = message;
        requested = running = resumable = false;
        hasSession = session;
        if (session) updateNotification();
        else stopForegroundSession();
        if (console != null) console.onError(message, session);
    }

    @Override public boolean onFrame(VmWorker.Frame frame) {
        return console != null && console.onFrame(frame);
    }
    @Override public void onDiskCreated(VmWorker.DiskFormat format) {
        if (console != null) console.onDiskCreated(format);
    }
    @Override public void onHardwareChecked(String json) {
        if (console != null) console.onHardwareChecked(json);
    }
    @Override public void onSavedDiagnostic(String json) {
        savedDiagnostic = json;
        if (console != null) console.onSavedDiagnostic(json);
    }
    @Override public void onPreviousRun(VmProgressJournal.Recovery recovery) {
        previousRun = recovery;
        if (console != null) console.onPreviousRun(recovery);
    }
    @Override public void onDiagnosticExported(boolean saved) {
        if (console != null) console.onDiagnosticExported(saved);
    }
    @Override public void onSecureBootImported(String error) {
        if (console != null) console.onSecureBootImported(error);
    }

    @Override public void onTaskRemoved(Intent rootIntent) {
        worker.releaseInput();
        worker.flushInBackground();
    }

    @Override @SuppressWarnings("deprecation")
    public void onTrimMemory(int level) {
        super.onTrimMemory(level);
        if (level >= TRIM_MEMORY_RUNNING_LOW && level < TRIM_MEMORY_UI_HIDDEN)
            worker.trimRam();
    }

    @Override public void onLowMemory() {
        super.onLowMemory();
        worker.trimRam();
    }

    @Override public void onDestroy() {
        console = null;
        updateWake(false);
        worker.release();
        super.onDestroy();
    }
}
