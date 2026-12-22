package com.reversewindows.android;

import android.app.ActivityManager;
import android.content.Context;
import android.os.ParcelFileDescriptor;
import android.os.SystemClock;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.locks.LockSupport;

/**
 * La máquina Linux de Terminal-X, una por proceso. Vive aparte de la pantalla:
 * la actividad se conecta y se desconecta, y un servicio en primer plano
 * mantiene vivo el proceso, así Linux sigue corriendo fuera de la app o con
 * la pantalla apagada hasta que se pulse APAGAR.
 */
final class TerminalMachine {
    static final String ISO_ASSET = "linux/terminal-x.iso";
    static final String READY = "root@mundo-x:";
    // Reverse Linux abre su consola de root en COM1 como root@reverse.
    static final String READY_REVERSE = "root@reverse:";
    // GOP modes of Prime's UEFI; the Linux EFI stub picks one with video=efifb:WxH.
    static final String[] RESOLUTIONS = {"1024x768", "1280x720", "1920x1080", "2340x1080"};
    static final String PREFS = "terminal-x", RESOLUTION = "resolucion";
    // The engine Windows gets: Laplace acts (closed cycles retire at once), Éter
    // prepares both sides of branches, the processor born today (invariant TSC,
    // fast REP MOVSB) and the ISO read through Éter's connectors. The 16 guest
    // processors run in parallel on worker lanes; Laplace's stream service serves them all.
    static final int ENGINE = 2 /* Laplace act */ | 1 << 2 /* branches prepare */ | 4 << 4 /* identity */
            | 0x80 /* optical through Éter */;

    static String resolution(Context context) {
        return context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getString(RESOLUTION, "1280x720");
    }

    /** La siguiente resolución de la lista; se aplica al volver a arrancar Linux. */
    static String nextResolution(Context context) {
        String now = resolution(context);
        int at = 0;
        for (int i = 0; i < RESOLUTIONS.length; i++) if (RESOLUTIONS[i].equals(now)) at = i;
        String next = RESOLUTIONS[(at + 1) % RESOLUTIONS.length];
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putString(RESOLUTION, next).apply();
        return next;
    }

    /** Lo que la pantalla necesita saber; se llama desde el hilo de Linux. */
    interface Listener {
        void output();
        void status(String text);
        void stopped();
        /** Un aviso corto para el usuario (archivo recibido o guardado). */
        default void notice(String text) { }
        default void snapshot(String json) { }
    }

    private static TerminalMachine instance;

    static synchronized TerminalMachine get() {
        if (instance == null) instance = new TerminalMachine();
        return instance;
    }

    final TerminalEmulator emulator = new TerminalEmulator(80, 24);
    private final ConcurrentLinkedQueue<byte[]> input = new ConcurrentLinkedQueue<>();
    private final ConcurrentLinkedQueue<TerminalKeys.Event> keys = new ConcurrentLinkedQueue<>();
    private final ConcurrentLinkedQueue<int[]> pointers = new ConcurrentLinkedQueue<>();
    private volatile Listener listener;
    private volatile Thread worker;
    /** "Apagar": Linux se duerme (S3) y su RAM se guarda; la próxima apertura despierta ahí. */
    private volatile boolean sleepRequested;
    private volatile File workDir;
    /** Tiempo que Linux tiene para dormirse tras el botón; si no, apagado normal como antes. */
    private static final long SLEEP_WAIT_MS = 20_000;
    private volatile boolean running, screenMode;
    private volatile TerminalFrames display;
    private static final TerminalFrames.Source VIDEO = TerminalNative::video;
    private volatile String lastStatus = "Preparando Linux";
    /** Por qué se detuvo la última vez, en palabras de persona (null si no hubo error). */
    private volatile String lastError;
    private volatile TerminalFiles files;
    private volatile boolean linuxReady;
    private final java.util.concurrent.atomic.AtomicBoolean snapshotRequested =
            new java.util.concurrent.atomic.AtomicBoolean();

    void requestSnapshot() {
        if (!running) { notice("La máquina está detenida"); return; }
        snapshotRequested.set(true);
        wake();
    }

    private TerminalMachine() {
        emulator.setReply(this::serial);  // answers to the guest always go to COM1
    }

    boolean running() { return running; }
    /** Linux terminó de arrancar (ya hay consola para teclear comandos). */
    boolean linuxReady() { return linuxReady; }
    /** Segundos desde que se encendió la máquina hasta que Linux quedó listo; -1 si aún no. */
    long bootSeconds() { return bootSeconds; }
    private volatile long bootSeconds = -1;
    /** La puerta de archivos con Linux (null hasta que arranca la máquina). */
    TerminalFiles files() { return files; }
    String lastStatus() { return lastStatus; }
    String lastError() { return lastError; }

    /** Una excepción en palabras de persona: sin nombres de clases de Java. */
    static String explain(Throwable error) {
        String m = error.getMessage();
        if (m == null || m.isEmpty()) m = error.getClass().getSimpleName();
        if (m.contains("payload budget exceeded") || error instanceof OutOfMemoryError)
            return "el teléfono se quedó sin RAM libre para la máquina. Cierra otras apps y vuelve a abrirla.";
        if (m.contains("No space left") || m.contains("ENOSPC"))
            return "no queda espacio en el teléfono. Libera espacio y vuelve a abrirla.";
        return m;
    }

    void attach(Listener l) {
        if (listener != l) display = null;
        listener = l;
        l.status(lastStatus);
        l.output();
    }

    void detach(Listener l) {
        if (listener == l) { display = null; listener = null; }
    }

    void setScreenMode(boolean on) {
        screenMode = on;
        wake();
    }

    // UI thread. A newly visible screen always starts with a full packet.
    void showDisplay(Listener owner, boolean visible) {
        if (listener != owner) return;
        if (!visible) display = null;
        else if (display == null) { display = new TerminalFrames(); wake(); }
    }

    void present(Listener owner, TerminalFrames.Sink sink) {
        TerminalFrames frames = display;
        if (owner == listener && frames != null) frames.vsync(sink);
    }

    synchronized void start(Context app) {
        if (running) return;
        if (display != null) display = new TerminalFrames();
        running = true;
        Thread t = new Thread(() -> run(app), "Terminal-X");
        worker = t;
        t.start();
    }

    /**
     * "Apagar": pide a Linux dormirse (botón de dormir de ACPI) y guarda su estado; la
     * próxima apertura despierta donde quedó. Sin respuesta en SLEEP_WAIT_MS se apaga como stop().
     * No bloquea: al terminar, run() libera la máquina y detiene el servicio.
     */
    void suspend() {
        if (!running) return;
        sleepRequested = true;
        wake();
    }

    /** Apaga Linux y libera la máquina; la próxima apertura arranca de nuevo. */
    void stop() {
        running = false;
        wake();
        Thread t = worker;
        if (t != null && t != Thread.currentThread()) {
            try { t.join(5000); } catch (InterruptedException e) { Thread.currentThread().interrupt(); }
        }
    }

    /** Lo que se teclea: a COM1 en modo terminal, al teclado PS/2 en modo pantalla. */
    void type(byte[] bytes) {
        if (screenMode) {
            keys.addAll(TerminalKeys.translate(bytes));
            wake();
        } else {
            serial(bytes);
        }
    }

    /** Una tecla física (teclado Bluetooth o USB, o un botón del mando) directo al PS/2. */
    void key(int ascii, int scan, boolean down) {
        keys.add(new TerminalKeys.Event(ascii, scan, down));
        wake();
    }

    /** Ratón o palanca del mando: movimiento relativo y botones, al ratón PS/2. */
    void pointer(int dx, int dy, int buttons) {
        pointers.add(new int[]{dx, dy, buttons});
        wake();
    }

    void serial(byte[] bytes) {
        input.add(bytes);
        wake();
    }

    private void wake() {
        Thread t = worker;
        if (t != null) LockSupport.unpark(t);
    }

    private void show(String text) {
        byte[] b = text.replace("\n", "\r\n").getBytes(StandardCharsets.UTF_8);
        emulator.write(b, 0, b.length);
        Listener l = listener;
        if (l != null) l.output();
    }

    private void say(String text) {
        lastStatus = text;
        Listener l = listener;
        if (l != null) l.status(text);
    }

    static final String ISO_ELEGIDA = "reverse-linux.iso";
    /**
     * Reverse D Linux v8+: una vez instalado en el QSSD, Linux arranca sólo con el arranque
     * pequeño (kernel + initrd, ARRANQUE.ISO dentro de la ISO completa). La ISO completa
     * privada sigue disponible hasta que el primer arranque en frío reducido llega a la consola.
     */
    static final String ARRANQUE = "arranque.iso", ARRANQUE_LISTO = "arranque.listo", MEDIO_LIBRE = "medio.libre";
    private volatile File isoFile;
    private volatile Context appContext;

    /** ¿Hay sistema que arrancar? La ISO que trae la APK o la que X eligió. */
    static boolean hasIso(Context app) {
        File dir = new File(app.getFilesDir(), "linux");
        if (new File(dir, ISO_ELEGIDA).isFile()) return true;
        if (InstallProof.diskPresent(dir) && new File(dir, ARRANQUE).isFile() && new File(dir, ARRANQUE_LISTO).isFile()) return true;
        try (InputStream in = app.getAssets().open(ISO_ASSET)) { return true; } catch (IOException e) { return false; }
    }

    private static InputStream puertoAsset(Context app) throws IOException {
        try { return app.getAssets().open(PuertoIso.ASSET); }
        catch (java.io.FileNotFoundException missing) { return null; }
    }

    private static final Object ISO_IMPORT = new Object();

    /** Publica únicamente una copia privada completa. Una importación fallida conserva el medio y la sesión. */
    static String importIso(Context app, android.net.Uri uri, boolean puerto, PuertoIso.Progress progreso) throws IOException {
        synchronized (ISO_IMPORT) {
            File dir = new File(app.getFilesDir(), "linux");
            if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("No se pudo crear " + dir);
            File iso = new File(dir, ISO_ELEGIDA), ready = new File(dir, ARRANQUE_LISTO);
            File boot = new File(dir, ARRANQUE);
            File reduced = InstallProof.diskPresent(dir) && !new File(dir, InstallProof.TRIAL).exists()
                    && ready.isFile() && boot.isFile() && "elegida".equals(read(ready).trim()) ? boot : null;
            File part = new File(dir, ISO_ELEGIDA + ".part");
            try {
                PuertoIso.Result result;
                try (InputStream raw = app.getContentResolver().openInputStream(uri);
                     InputStream asset = puertoAsset(app)) {
                    result = PuertoIso.prepare(raw, asset, puerto, part, iso, reduced, progreso);
                }
                TerminalMachine machine = get();
                synchronized (machine) {
                    if (machine.running()) throw new IOException("Apaga Linux antes de cambiar de ISO.");
                    if (!result.installed) {
                        if (!part.renameTo(iso)) throw new IOException("No se pudo guardar la ISO.");
                        // Medio nuevo. Se conserva el QSSD y se descarta el arranque de la versión anterior.
                        boot.delete();
                        ready.delete();
                        new File(dir, InstallProof.TRIAL).delete();
                        new File(dir, MEDIO_LIBRE).delete();
                        new File(dir, "estado.s3").delete();
                    }
                    app.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit()
                            .putBoolean(PuertoIso.PREF, result.puerto).apply();
                }
                return result.name;
            } finally {
                part.delete();
            }
        }
    }

    /** Copia la ISO de la APK a los archivos de la app (una vez por versión instalada). */
    private static File installIso(Context app) throws IOException {
        File dir = new File(app.getFilesDir(), "linux");
        File arranque = new File(dir, ARRANQUE), listo = new File(dir, ARRANQUE_LISTO);
        File elegida = new File(dir, ISO_ELEGIDA);
        if (arranque.isFile() && listo.isFile()) {
            String origen = read(listo).trim();
            boolean puerto = app.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getBoolean(PuertoIso.PREF, false);
            boolean usable = origen.equals("elegida") || origen.equals("apk:" + apkVersion(app));
            if (usable && puerto) {
                try (InputStream asset = puertoAsset(app)) {
                    boolean canUpdate = origen.equals("elegida") && InstallProof.diskPresent(dir)
                            && !new File(dir, InstallProof.TRIAL).exists();
                    usable = canUpdate
                            ? PuertoIso.bootOrUpgrade(arranque, asset, new File(dir, "estado.s3").isFile())
                            : PuertoIso.checkBootCopy(arranque, asset);
                } catch (IOException invalid) {
                    // Si todavía existe el medio completo, conserva la ruta de recuperación.
                    if (!elegida.isFile()) throw invalid;
                    usable = false;
                }
            }
            if (usable && InstallProof.diskPresent(dir)
                    && (!elegida.isFile() || !new File(dir, InstallProof.TRIAL).exists())) return arranque;
            if (!elegida.isFile() && origen.equals("elegida"))
                throw new IOException("No se pudo validar el arranque del QSSD. Vuelve a elegir la ISO completa de RDL.");
            // Un arranque en frío interrumpido vuelve a la copia completa. El QSSD se conserva.
            new File(dir, MEDIO_LIBRE).delete();
            listo.delete();
        }
        if (elegida.isFile()) return elegida;
        if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("No se pudo crear " + dir);
        File iso = new File(dir, "terminal-x.iso");
        File stamp = new File(dir, "terminal-x.version");
        String version = apkVersion(app);
        if (iso.isFile() && stamp.isFile() && version.equals(read(stamp))) return iso;
        File part = new File(dir, "terminal-x.iso.part");
        try (InputStream in = app.getAssets().open(ISO_ASSET); OutputStream out = new FileOutputStream(part)) {
            byte[] buffer = new byte[1 << 16];
            for (int n; (n = in.read(buffer)) > 0; ) out.write(buffer, 0, n);
        }
        if (!part.renameTo(iso)) throw new IOException("No se pudo guardar la ISO de Linux.");
        try (OutputStream out = new FileOutputStream(stamp)) { out.write(version.getBytes(StandardCharsets.UTF_8)); }
        return iso;
    }

    private static String apkVersion(Context app) {
        try {
            return String.valueOf(app.getPackageManager().getPackageInfo(app.getPackageName(), 0).lastUpdateTime);
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            return "0";
        }
    }

    /** Recibo de la raíz montada y consola de la misma sesión, nunca un despertar S3. */
    private void keepBootOnly(Context app, InstallProof proof) {
        File src = isoFile, dir = workDir;
        if (src == null || dir == null || !proof.confirmed() || !InstallProof.diskPresent(dir)
                || !app.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getBoolean(PuertoIso.PREF, false)) return;
        File part = new File(dir, ARRANQUE + ".part");
        try {
            if (src.getName().equals(ARRANQUE)) {
                File full = new File(dir, ISO_ELEGIDA);
                long size = full.length();
                if (proof.finishTrial(dir, full))
                    show("\n[FRANKY] Arranque desde el QSSD confirmado. Se liberaron " + (size >> 20) + " MiB.\n");
                return;
            }
            long[] at = TerminalIso.find(src, ARRANQUE);
            if (at == null) return;
            TerminalIso.copy(src, at[0], at[1], part);
            if (!TerminalIso.isIso(part)) return;
            try (InputStream asset = puertoAsset(app)) {
                if (!PuertoIso.checkBootCopy(part, asset)) {
                    throw new IOException("El arranque reducido no coincide con Puerto Corsario");
                }
            }
            File arranque = new File(dir, ARRANQUE);
            if (!part.renameTo(arranque)) throw new IOException("No se pudo guardar el arranque");
            File trial = new File(dir, InstallProof.TRIAL);
            if (trial.exists() && !trial.delete()) throw new IOException("No se pudo preparar el reinicio");
            InstallProof.mark(dir, MEDIO_LIBRE, "");
            InstallProof.mark(dir, ARRANQUE_LISTO, "elegida");
            show("\n[FRANKY] RDL instalado en el QSSD. El próximo encendido usará el arranque reducido.\n");
        } catch (IOException e) {
            show("\n[Terminal-X] no se pudo dejar sólo el arranque (" + e.getMessage() + "). La ISO completa sigue disponible.\n");
        } finally {
            part.delete();
        }
    }

    private static String read(File f) throws IOException {
        try (InputStream in = new FileInputStream(f)) {
            byte[] b = new byte[64];
            int n = in.read(b);
            return n > 0 ? new String(b, 0, n, StandardCharsets.UTF_8) : "";
        }
    }

    /** DNS IPv4 de la red activa del teléfono, como enteros en orden de host. */
    private static int[] phoneDns(Context app) {
        try {
            android.net.ConnectivityManager cm =
                    (android.net.ConnectivityManager) app.getSystemService(Context.CONNECTIVITY_SERVICE);
            android.net.Network network = cm == null ? null : cm.getActiveNetwork();
            android.net.LinkProperties link = network == null ? null : cm.getLinkProperties(network);
            if (link == null) return new int[0];
            java.util.ArrayList<Integer> out = new java.util.ArrayList<>();
            for (java.net.InetAddress a : link.getDnsServers()) {
                byte[] b = a.getAddress();
                if (b.length == 4)
                    out.add((b[0] & 0xff) << 24 | (b[1] & 0xff) << 16 | (b[2] & 0xff) << 8 | (b[3] & 0xff));
            }
            int[] result = new int[out.size()];
            for (int i = 0; i < result.length; i++) result[i] = out.get(i);
            return result;
        } catch (RuntimeException e) {
            return new int[0];
        }
    }

    private void run(Context app) {
        ParcelFileDescriptor iso = null;
        long handle = 0;
        TerminalAudio audio = null;
        try {
            lastError = null;
            show("\u001b[38;5;214mReverse D Linux\u001b[0m · x86-64 · Mundo X · Laplace · QSSD\n"
                    + "⋮ → Apagar guarda tu sesión: al volver, sigue donde la dejaste.\n\n");
            appContext = app;
            File file = installIso(app);
            isoFile = file;
            iso = ParcelFileDescriptor.open(file, ParcelFileDescriptor.MODE_READ_ONLY);
            File work = new File(app.getFilesDir(), "linux");
            workDir = work;
            new File(work, "linux-vram.rqvd").delete();
            ActivityManager am = (ActivityManager) app.getSystemService(Context.ACTIVITY_SERVICE);
            ActivityManager.MemoryInfo memory = new ActivityManager.MemoryInfo();
            am.getMemoryInfo(memory);
            final int[] dns = phoneDns(app);
            final String screen = resolution(app);
            // Record the first cold attempt before JNI opens the QSSD. On a
            // failed open the full private image remains available next time.
            boolean reduced = file.getName().equals(ARRANQUE);
            boolean cold = reduced && !new File(work, "estado.s3").isFile();
            if (cold && !InstallProof.launchTrial(work, new File(work, ISO_ELEGIDA)))
                throw new IOException("No se pudo preparar el arranque del QSSD");
            handle = TerminalNative.open(work.getAbsolutePath(), iso.getFd(), file.length(),
                    memory.availMem, memory.threshold, memory.lowMemory, dns, "video=efifb:" + screen,
                    ENGINE | (reduced ? 0x400 : 0));
            audio = new TerminalAudio(handle);
            audio.start();
            openFiles(app);
            if (TerminalNative.resumed(handle)) {
                linuxReady = true;
                bootSeconds = 0;
                show("Linux despertó donde lo dejaste (estado guardado). Pulsa Enter si no ves el prompt.\n\n");
            } else {
                if (reduced && !cold && !InstallProof.launchTrial(work, new File(work, ISO_ELEGIDA)))
                    throw new IOException("No se pudo preparar el arranque del QSSD");
                show("Máquina lista · 64 GiB de QRAM · pantalla " + screen + " · red y sonido.\n" +
                        (reduced ? "Iniciando RDL desde el QSSD…\n\n" : "Arrancando Reverse D Linux…\n\n"));
            }
            loop(handle, am, memory);
        } catch (Throwable error) {
            android.util.Log.e("TerminalX", "la máquina se detuvo", error);
            lastError = explain(error);
            show("\n\u001b[31m[Terminal-X] La máquina se detuvo: " + lastError + "\u001b[0m\n");
            say("Error · toca para ver");
        } finally {
            TerminalFiles gate = files;
            files = null;
            if (gate != null) gate.stop();
            if (audio != null) audio.stop();
            if (handle != 0) TerminalNative.close(handle);
            if (iso != null) try { iso.close(); } catch (IOException ignored) { }
            running = false;
            linuxReady = false;
            bootSeconds = -1;
            snapshotRequested.set(false);
            sleepRequested = false;
            worker = null;
            // Without Linux there is nothing to keep alive in the background.
            try { app.stopService(new android.content.Intent(app, TerminalService.class)); }
            catch (RuntimeException ignored) { }
            Listener l = listener;
            if (l != null) l.stopped();
        }
    }

    private void loop(long handle, ActivityManager am, ActivityManager.MemoryInfo memory) {
        long sampledAt = SystemClock.elapsedRealtime();
        final byte[] buffer = new byte[4096];
        final long start = SystemClock.elapsedRealtime();
        long lastStatusAt = 0, lastSteps = 0;
        int sentCols = 0, sentRows = 0;
        boolean ready = linuxReady;
        InstallProof proof = new InstallProof();
        String tail = "";
        final VmBusPolicy bus = new VmBusPolicy();
        long sleepDeadline = 0;
        while (running) {
            if (sleepRequested && sleepDeadline == 0) {
                sleepDeadline = SystemClock.elapsedRealtime() + SLEEP_WAIT_MS;
                TerminalNative.sleepButton(handle);
                show("\n[Terminal-X] guardando el estado de Linux...\n");
                say("Guardando estado");
            }
            for (byte[] b; (b = input.peek()) != null; ) {
                int taken = TerminalNative.offer(handle, b, 0, b.length);
                if (taken >= b.length) input.poll();
                else {
                    if (taken > 0) { input.poll(); input.add(java.util.Arrays.copyOfRange(b, taken, b.length)); }
                    break;
                }
            }
            // A few key events per window, so the PS/2 queue never overflows.
            for (int n = 0; n < 6; n++) {
                TerminalKeys.Event k = keys.poll();
                if (k == null) break;
                TerminalNative.key(handle, k.ascii, k.scan, k.down);
            }
            // Mouse: consecutive moves with the same buttons go out as one.
            for (int[] p; (p = pointers.poll()) != null; ) {
                int dx = p[0], dy = p[1];
                for (int[] q; (q = pointers.peek()) != null && q[2] == p[2]; pointers.poll()) { dx += q[0]; dy += q[1]; }
                while (dx != 0 || dy != 0 || p[2] >= 0) {
                    int sx = Math.max(-255, Math.min(255, dx)), sy = Math.max(-255, Math.min(255, dy));
                    TerminalNative.pointer(handle, sx, sy, p[2]);
                    dx -= sx; dy -= sy;
                    if (dx == 0 && dy == 0) break;
                }
            }
            // The terminal's size goes to Linux (tamano applies it to ttyS0), also after rotating.
            int cols = emulator.cols(), rows = emulator.rows();
            if (cols != sentCols || rows != sentRows) {
                TerminalNative.size(handle, cols, rows);
                sentCols = cols; sentRows = rows;
            }
            // C06 gives joint laws and independent work first refusal. Only
            // the shared-bus fallback is selected by these timed trials.
            boolean coordinator = bus.coordinator();
            long windowStart = System.nanoTime();
            long window = TerminalNative.stepMeasured(handle, 5_000_000L, coordinator);
            bus.record(System.nanoTime() - windowStart, window >>> 8);
            int result = (int) (window & 255);
            long tick = SystemClock.elapsedRealtime();
            Listener l = listener;
            // Sample between windows. The guest RAM map stays at 64 GiB.
            if (tick - sampledAt >= 5000) {
                sampledAt = tick;
                am.getMemoryInfo(memory);
                TerminalNative.sampleRamPressure(handle, memory.availMem, memory.threshold, memory.lowMemory);
            }
            if (l != null && snapshotRequested.getAndSet(false)) {
                try {
                    String json = TerminalNative.diagnostic(handle);
                    TerminalFrames frames = display;
                    int end = json.lastIndexOf('}');
                    if (end > 0)
                        json = json.substring(0, end) + ",\"terminal_bus_policy\":" + bus.json()
                                + (frames == null ? "" : ",\"terminal_display\":" + frames.metrics()) + "}";
                    l.snapshot(json);
                }
                catch (RuntimeException | OutOfMemoryError e) { notice("No se pudo leer el diagnóstico"); }
            }
            TerminalFrames frames = display;
            if (frames != null) {
                try { frames.pump(handle, VIDEO); }
                catch (RuntimeException | OutOfMemoryError e) {
                    android.util.Log.w("TerminalX", "Se reintentará la captura de pantalla", e);
                }
            }
            boolean wrote = false;
            for (int n; (n = TerminalNative.drain(handle, buffer)) > 0; ) {
                emulator.write(buffer, 0, n);
                wrote = true;
                if (!ready) {
                    String fragment = new String(buffer, 0, n, StandardCharsets.ISO_8859_1);
                    proof.feed(fragment);
                    tail += fragment;
                    if (tail.contains(READY) || tail.contains(READY_REVERSE)) {
                        ready = true;
                        linuxReady = true;
                        bootSeconds = (SystemClock.elapsedRealtime() - start) / 1000;
                        keepBootOnly(appContext, proof);
                    }
                    if (tail.length() > 256) tail = tail.substring(tail.length() - 64);
                }
            }
            if (wrote && l != null) l.output();
            if (tick - lastStatusAt > 1000) {
                long steps = TerminalNative.steps(handle);
                double rate = lastStatusAt == 0 ? 0 : (steps - lastSteps) * 1000.0 / Math.max(1, tick - lastStatusAt);
                lastStatusAt = tick;
                lastSteps = steps;
                long secs = (tick - start) / 1000;
                // Dos renglones para la barra de arriba: qué hace y qué tan rápido va.
                long boot = bootSeconds;
                say(String.format(java.util.Locale.ROOT, "%s · %d:%02d\n%.1f M/s · %,d M pasos",
                        ready ? String.format(java.util.Locale.ROOT, "Linux listo en %d:%02d", boot / 60, boot % 60)
                              : proof.status(), secs / 60, secs % 60, rate / 1e6,
                        steps / 1_000_000));
            }
            // Asleep by "Apagar", or because Linux itself suspended (systemctl suspend): save it too.
            if ((sleepDeadline != 0 || result == TerminalNative.POWERED_OFF) && TerminalNative.sleeping(handle)) {
                long bytes = TerminalNative.saveSleep(handle, workDir.getAbsolutePath());
                show("\n[Terminal-X] estado guardado (" + (bytes >> 20) + " MiB): la próxima vez despierta aquí.\n");
                say("Estado guardado");
                return;
            }
            if (sleepDeadline != 0 && SystemClock.elapsedRealtime() > sleepDeadline) {
                show("\n[Terminal-X] Linux no se durmió a tiempo: apagado sin guardar el estado.\n");
                say("Apagada");
                return;
            }
            if (result == TerminalNative.FAULT || result == TerminalNative.HALTED) {
                String why = TerminalNative.diagnostic(handle);
                show("\n\u001b[31m[Terminal-X] la máquina se detuvo (estado " + result + ")\u001b[0m\n"
                        + message(why) + "\n");
                say("Detenida");
                return;
            }
            if (result == TerminalNative.POWERED_OFF) {
                show("\n[Terminal-X] Linux se apagó.\n");
                say("Apagada");
                return;
            }
            // Con Linux en reposo el motor pide esperar: se duerme hasta entonces
            // o hasta que llegue una tecla.
            long wait = TerminalNative.delayNs(handle);
            if (wait > 0 && input.isEmpty() && keys.isEmpty() && pointers.isEmpty())
                LockSupport.parkNanos(Math.min(wait, 20_000_000L));
        }
        show("\n[Terminal-X] apagada.\n");
        say("Apagada");
    }

    /** La puerta de archivos: 10.0.2.2:5151 en Linux (recibir, al-telefono). */
    private void openFiles(Context app) {
        TerminalFiles gate = new TerminalFiles(new TerminalDownloads(app));
        gate.setEvents(new TerminalFiles.Events() {
            @Override public void delivered(String name, long bytes) {
                notice("Linux recibió " + name + " (" + kb(bytes) + ")");
            }
            @Override public void saved(String where, long bytes) {
                notice("Guardado en " + where + " (" + kb(bytes) + ")");
            }
        });
        try {
            gate.start(TerminalFiles.PORT);
            files = gate;
        } catch (IOException e) {
            show("[Terminal-X] sin puerta de archivos (puerto " + TerminalFiles.PORT + "): " + e.getMessage() + "\n");
        }
    }

    private void notice(String text) {
        Listener l = listener;
        if (l != null) l.notice(text);
    }

    static String kb(long bytes) {
        return bytes >= 10L << 20 ? (bytes >> 20) + " MB" : Math.max(1, bytes >> 10) + " KB";
    }

    /** El campo machine.message del diagnóstico, sin depender de un lector JSON. */
    static String message(String json) {
        if (json == null) return "";
        int at = json.indexOf("\"message\":\"");
        if (at < 0) return json.length() > 600 ? json.substring(0, 600) : json;
        int from = at + 11, end = from;
        while (end < json.length() && !(json.charAt(end) == '"' && json.charAt(end - 1) != '\\')) end++;
        return json.substring(from, end);
    }
}
