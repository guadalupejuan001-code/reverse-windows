package com.reversewindows.android;

import android.graphics.Canvas;
import android.graphics.Paint;
import android.os.Build;
import android.os.SystemClock;
import android.text.TextUtils;
import android.view.FrameMetrics;
import android.view.View;
import android.view.Window;
import android.widget.LinearLayout;
import android.widget.TextView;

import org.json.JSONObject;

import java.text.DateFormat;
import java.util.Date;
import java.util.Locale;

final class ConsoleMetrics {
    private final MainActivity activity;
    private final PresentationHistory history = new PresentationHistory();
    private final TextView sessionState, sessionTimes, sessionIo, physicalRam, process, androidStatus;
    private final TextView fps, intervals, goalValue, videoEvents;
    final LinearLayout motor;
    private final Plot plot;
    private JSONObject snapshot;
    private VmLiveProgress liveProgress;
    private String stateLabel = "Máquina apagada";
    private String bootPhase = "", sessionIoLabel = "—";
    private long snapshotSessionStartedWallMs = -1;
    private long snapshotElapsedMs = -1, snapshotResumedMs = -1, snapshotBackgroundMs = -1;
    private boolean snapshotContinuesInBackground;
    private long lastPresentedElapsedMs = -1, windowFrames, lateFrames;
    private int cap;
    private boolean running, foreground;

    private final Window.OnFrameMetricsAvailableListener frameTimes = (window, metrics, dropped) -> {
        if (!foreground || Build.VERSION.SDK_INT < 31) return;
        long deadline = metrics.getMetric(FrameMetrics.DEADLINE);
        long total = metrics.getMetric(FrameMetrics.TOTAL_DURATION);
        if (total >= 0 && deadline > 0) {
            ++windowFrames;
            if (total > deadline) ++lateFrames;
        }
    };

    ConsoleMetrics(MainActivity activity, ConsolePage window, int cap) {
        this.activity = activity;
        this.cap = cap;
        LinearLayout session = window.tab("Resumen", "Estado de la sesión");
        sessionState = metricCard(session, "Ejecución");
        sessionTimes = metricCard(session, "Tiempo real");
        sessionIo = metricCard(session, "Arranque y almacenamiento");
        motor = window.tab("Máquina", "Recursos virtuales");
        LinearLayout phone = window.tab("Android", "Recursos del dispositivo");
        physicalRam = metricCard(phone, "RAM del dispositivo");
        process = metricCard(phone, "Proceso de Windows Reverse");
        androidStatus = metricCard(phone, "Carga y pantalla");
        physicalRam.setOnClickListener(v -> explain("RAM del dispositivo",
                "La cifra en uso se estima restando la memoria disponible al total que reporta Android."));
        process.setOnClickListener(v -> explain("RAM del proceso",
                "RSS cuenta las páginas residentes del proceso. PSS distribuye las páginas compartidas entre los procesos que las usan. La CPU de proceso se mide por tiempo real y el 100 % equivale a un núcleo completo."));

        LinearLayout video = window.tab("Vídeo", "Fluidez de la consola");
        LinearLayout cards = activity.row(video);
        fps = tile(cards, "FPS presentados");
        goalValue = tile(cards, "Objetivo efectivo");
        intervals = tile(cards, "Intervalo P95");
        intervals.setOnClickListener(v -> {
            var sample = history.samples.peekLast();
            explain("Intervalos entre imágenes", sample == null ? "Sin muestras." :
                    "Mediana " + n(sample.p50) + " ms · P95 " + n(sample.p95) + " ms · "
                            + sample.intervals + " intervalos observados.");
        });
        plot = new Plot(activity);
        video.addView(plot, new LinearLayout.LayoutParams(-1, activity.dp(122)));
        videoEvents = metricCard(video, "Presentación");
        videoEvents.setOnClickListener(v -> showEpisodes());
        render();
    }

    private TextView tile(LinearLayout row, String name) {
        LinearLayout tile = activity.column();
        tile.setPadding(activity.dp(9), activity.dp(7), activity.dp(6), activity.dp(7));
        tile.setBackground(activity.panel(MainActivity.PANEL, 7, MainActivity.BORDER));
        activity.weighted(row, tile, activity.dp(4));
        tile.addView(activity.label(name, 12, MainActivity.MUTED));
        TextView value = activity.label("—", 20, MainActivity.ACCENT);
        tile.addView(value);
        return value;
    }

    private TextView metricCard(LinearLayout parent, String name) {
        LinearLayout card = activity.column();
        card.setPadding(activity.dp(11), activity.dp(8), activity.dp(11), activity.dp(8));
        card.setBackground(activity.panel(MainActivity.PANEL, 8, MainActivity.BORDER));
        card.addView(activity.label(name, 12, MainActivity.MUTED));
        TextView value = activity.label("—", 15, MainActivity.TEXT);
        activity.add(card, value, 4);
        activity.add(parent, card, 8);
        return value;
    }

    private void explain(String title, String detail) {
        activity.panelDialog().setTitle(title).setMessage(detail)
                .setPositiveButton("Cerrar", null).show();
    }

    private static String n(double value) {
        return Double.isFinite(value) ? String.format(Locale.getDefault(), "%.1f", value) : "—";
    }

    private static String time(long wall) {
        return DateFormat.getTimeInstance(DateFormat.MEDIUM).format(new Date(wall));
    }

    private float refresh() {
        var display = activity.getWindowManager().getDefaultDisplay();
        return display == null ? 0 : display.getRefreshRate();
    }

    void cap(int fps) { cap = fps; }
    void running(boolean value) {
        if (liveProgress == null) running = value;
    }
    void signal(JSONObject diagnostic, CharSequence label) {
        long sessionStarted = number(diagnostic, "journal_session_started_ms");
        if (liveProgress != null && sessionStarted >= 0 &&
                sessionStarted != liveProgress.sessionStartedWallMs()) return;
        snapshot = diagnostic;
        snapshotSessionStartedWallMs = sessionStarted;
        if (liveProgress == null) stateLabel = label.toString();
        JSONObject runtime = diagnostic.optJSONObject("session_runtime");
        snapshotElapsedMs = number(diagnostic, "elapsed_ms");
        snapshotResumedMs = number(runtime, "resumed_ms");
        snapshotBackgroundMs = number(runtime, "background_ms");
        snapshotContinuesInBackground = runtime != null && runtime.optBoolean("continues_in_background");
        bootPhase = VmTelemetry.bootPhase(diagnostic);
        sessionIoLabel = "ISO por UEFI " + VmTelemetry.storage(VmTelemetry.firmwareReadBytes(diagnostic))
                + " · " + VmTelemetry.qssdInterface(diagnostic)
                + " · " + VmTelemetry.qssdControllerState(diagnostic);
        render();
    }

    void progress(VmLiveProgress progress, CharSequence label) {
        if (progress == null || !progress.isNewerThan(liveProgress)) return;
        boolean replaced = liveProgress != null && liveProgress.sessionId() != progress.sessionId();
        boolean oldDetails = snapshot != null && snapshotSessionStartedWallMs != progress.sessionStartedWallMs();
        if (replaced || oldDetails) {
            clearSnapshot();
            windowFrames = lateFrames = 0;
            lastPresentedElapsedMs = -1;
            history.clear();
        }
        liveProgress = progress;
        stateLabel = label.toString();
        boolean wasRunning = running;
        running = progress.executing();
        if (wasRunning && !running) history.reset(System.currentTimeMillis());
        if (replaced || oldDetails) render();
        else if (sessionState.isShown()) renderSessionProgress();
    }

    private void clearSnapshot() {
        snapshot = null;
        snapshotSessionStartedWallMs = -1;
        snapshotElapsedMs = snapshotResumedMs = snapshotBackgroundMs = -1;
        snapshotContinuesInBackground = false;
        bootPhase = "";
        sessionIoLabel = "—";
    }

    void clear() {
        clearSnapshot();
        liveProgress = null;
        stateLabel = "Máquina apagada";
        running = false;
        lastPresentedElapsedMs = -1;
        windowFrames = lateFrames = 0;
        history.clear();
        render();
    }

    void input() {
        if (foreground && running) history.input(SystemClock.elapsedRealtimeNanos());
    }

    void presented() {
        if (foreground && running) {
            lastPresentedElapsedMs = SystemClock.elapsedRealtime();
            history.presented(SystemClock.elapsedRealtimeNanos());
        }
    }

    void start() {
        if (foreground) return;
        foreground = true;
        activity.getWindow().addOnFrameMetricsAvailableListener(frameTimes,
                new android.os.Handler(android.os.Looper.getMainLooper()));
        timer.run();
    }

    void stop() {
        if (!foreground) return;
        foreground = false;
        activity.getWindow().removeOnFrameMetricsAvailableListener(frameTimes);
        activity.getWindow().getDecorView().removeCallbacks(timer);
        lastPresentedElapsedMs = -1;
        history.reset(System.currentTimeMillis());
    }

    private final Runnable timer = new Runnable() {
        @Override public void run() {
            if (!foreground) return;
            long now = SystemClock.elapsedRealtime();
            int goal = Math.max(1, Math.min(cap, Math.round(refresh())));
            boolean sourceAlive = liveProgress != null && recent(now, liveProgress.sampleElapsedMs())
                    || recent(now, lastPresentedElapsedMs);
            history.tick(SystemClock.elapsedRealtimeNanos(), System.currentTimeMillis(), goal,
                    running, sourceAlive);
            render();
            activity.getWindow().getDecorView().postDelayed(this, 1000);
        }
    };

    private static boolean recent(long now, long sample) {
        return sample >= 0 && now >= sample && now - sample < 3500;
    }

    void render() {
        if (sessionState.isShown()) renderSession();
        if (physicalRam.isShown()) renderAndroid();
        if (fps.isShown()) renderVideo();
    }

    private void renderSession() {
        renderSessionProgress();
        put(sessionIo, sessionIoLabel);
    }

    private void renderSessionProgress() {
        if (snapshot == null && liveProgress == null) {
            put(sessionState, "Máquina apagada");
            put(sessionTimes, "—");
            return;
        }
        long now = SystemClock.elapsedRealtime();
        boolean continues = liveProgress == null ? snapshotContinuesInBackground : liveProgress.continuesInBackground();
        put(sessionState, stateLabel + (bootPhase.isEmpty() ? "" : " · " + bootPhase)
                + "\n" + (continues
                    ? "Al salir, la VM continúa en segundo plano" : "Al salir, la VM entra en pausa"));
        long elapsed = liveProgress == null ? snapshotElapsedMs : liveProgress.elapsedAt(now);
        long resumed = liveProgress == null ? snapshotResumedMs : liveProgress.resumedAt(now);
        long background = liveProgress == null ? snapshotBackgroundMs : liveProgress.backgroundAt(now);
        put(sessionTimes, "Transcurrido " + VmTelemetry.duration(elapsed)
                + " · Reanudada " + VmTelemetry.duration(resumed)
                + "\nEjecutada en segundo plano " + VmTelemetry.duration(background));
    }

    private void renderAndroid() {
        JSONObject device = snapshot == null ? null : snapshot.optJSONObject("android_device");
        JSONObject host = snapshot == null ? null : snapshot.optJSONObject("host_cpu");
        long processCpu = number(device, "process_cpu_percent");
        put(physicalRam, "En uso " + VmTelemetry.storage(number(device, "ram_used_bytes"))
                + " de " + VmTelemetry.storage(number(device, "ram_total_bytes"))
                + "\nDisponible " + VmTelemetry.storage(number(device, "ram_available_bytes"))
                + (device != null && device.optBoolean("ram_low") ? " · Presión alta" : ""));
        put(process, "PSS " + kib(number(device, "process_pss_kib"))
                + " · RSS " + kib(number(device, "process_rss_kib"))
                + "\nCPU " + (processCpu < 0 ? "—" : processCpu + " % · 100 % equivale a un núcleo"));
        long low = number(host, "min_reported_khz"), high = number(host, "max_reported_khz");
        String clocks = high <= 0 ? "—" : n(high / 1000.0) + " MHz";
        if (low > 0 && low < high) clocks = n(low / 1000.0) + "–" + clocks;
        put(androidStatus, "Térmico " + thermal(number(snapshot, "android_thermal_status"))
                + " · CPU física " + clocks + "\nPantalla " + n(refresh()) + " Hz");
    }

    private void renderVideo() {
        PresentationHistory.Sample sample = history.samples.peekLast();
        put(fps, (sample == null ? "—" : n(sample.fps)) + " FPS");
        put(intervals, (sample == null ? "—" : n(sample.p95)) + " ms");
        put(goalValue, Math.min(cap, Math.round(refresh())) + " FPS");
        PresentationHistory.Episode last = history.episodes.peekLast();
        String timing = windowFrames == 0 ? "—" : n(100.0 * lateFrames / windowFrames) + " %";
        put(videoEvents, "Cuadros tardíos de Android " + timing
                + "\n" + (last == null ? "Sin episodios de baja fluidez"
                    : "Última caída " + time(last.start) + " · " + n(last.worst) + " FPS mínimos"));
        plot.invalidate();
    }

    private void showEpisodes() {
        StringBuilder detail = new StringBuilder();
        for (PresentationHistory.Episode episode : history.episodes)
            detail.append(time(episode.start)).append(" · ")
                    .append(episode.end == 0 ? "En curso" : (episode.end - episode.start) / 1000 + " s")
                    .append(" · mínimo ").append(n(episode.worst)).append(" FPS\n");
        explain("Fluidez", detail.length() == 0 ? "Sin episodios registrados." : detail.toString());
    }

    private static void put(TextView target, String text) {
        if (!TextUtils.equals(target.getText(), text)) target.setText(text);
    }

    static String kib(long value) {
        return VmTelemetry.storage(value < 0 ? -1 : value * 1024);
    }

    private static long number(JSONObject object, String key) {
        return VmTelemetry.number(object, key);
    }

    private static String thermal(long status) {
        return switch ((int) status) {
            case 0 -> "normal";
            case 1 -> "leve";
            case 2 -> "moderado";
            case 3 -> "severo";
            case 4 -> "crítico";
            case 5 -> "emergencia";
            case 6 -> "apagado";
            default -> "—";
        };
    }

    private final class Plot extends View{
        final Paint paint=new Paint(Paint.ANTI_ALIAS_FLAG);
        Plot(MainActivity a){super(a);setContentDescription("Últimos 60 intervalos de FPS y P95");}
        @Override protected void onDraw(Canvas c){
            float w=getWidth(),h=getHeight(),d=getResources().getDisplayMetrics().density;
            float left=43*d,right=w-8*d,top=10*d,bottom=h-16*d,half=(bottom-top)/2;
            c.drawColor(MainActivity.PANEL);paint.setTextSize(9*d);
            float[] origin={top,top+half};int[] colors={0xff75e5c2,0xffb9b1ff};
            for(int channel=0;channel<2;channel++){
                float high=origin[channel]+4*d,base=origin[channel]+half-4*d,mid=(high+base)/2;
                paint.setStrokeWidth(d);paint.setColor(0xff465661);c.drawLine(left,base,right,base,paint);
                PresentationHistory.Sample last=history.samples.peekLast();int target=last==null?Math.max(1,Math.min(cap,Math.round(refresh()))):last.target;
                paint.setColor(colors[channel]);c.drawText(channel==0?"FPS":"P95 ms",3*d,high+4*d,paint);
                paint.setColor(0xffa8bac6);c.drawText(channel==0?""+target:n(1000.0/target),3*d,mid+5*d,paint);
                for(float x=left;x<right;x+=9*d)c.drawLine(x,mid,Math.min(x+4*d,right),mid,paint);
                int i=60-history.samples.size();float px=0,py=Float.NaN;
                for(PresentationHistory.Sample sample:history.samples){
                    float x=left+(right-left)*i++/59f;
                    float ratio=channel==0?(float)(sample.fps/(2*sample.target)):(float)(sample.p95*sample.target/2000);
                    float y=base-(base-high)*Math.min(1,ratio);
                    if(channel==0 && Double.isFinite(sample.fps) && sample.fps<sample.target*.8){
                        paint.setColor(0x38694e31);c.drawRect(x-(right-left)/118,high,x+(right-left)/118,base,paint);
                    }
                    paint.setStrokeWidth(1.5f*d);paint.setColor(colors[channel]);
                    if(Float.isFinite(y)){if(Float.isFinite(py))c.drawLine(px,py,x,y,paint);else c.drawPoint(x,y,paint);}
                    px=x;py=y;
                }
            }
            paint.setColor(0xffa8bac6);
            for(int t=0;t<=60;t+=15)c.drawText(t+" s",left+(right-left)*t/60-(t==60?14*d:0),h-2*d,paint);

        }
    }
}
