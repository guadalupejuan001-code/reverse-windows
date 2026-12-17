package com.reversewindows.android;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.ComponentName;
import android.content.Intent;
import android.content.ServiceConnection;
import android.content.SharedPreferences;
import android.content.res.ColorStateList;
import android.content.res.Configuration;
import android.database.Cursor;
import android.graphics.Rect;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.net.Uri;
import android.hardware.input.InputManager;
import android.os.Build;
import android.os.Bundle;
import android.os.IBinder;
import android.os.SystemClock;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.text.InputType;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.Switch;
import android.widget.TextView;
import android.widget.Toast;

import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.util.Locale;

public final class MainActivity extends Activity implements VmWorker.Listener, GuestMonitor.Input {
    private static final int ISO_PICKER = 21;
    private static final int DIAGNOSTIC_PICKER = 22;
    private static final int SECURE_BOOT_PICKER = 23;
    private static final int KD_SNAPSHOT_PICKER = 24;
    private KernelDebugPanel kernelPanel;
    private String kdFileToken;
    private boolean kdPickerReturned;
    private Uri pendingKdDestination;
    private static final int SETTINGS_LOG_TAB = 4;
    private static final int PAGE_CONSOLE = 0;
    private static final int PAGE_SETTINGS = 1;
    private static final int PAGE_METRICS = 2;
    private static final int PAGE_MORE = 3;
    private static final String RAM_RULE_MODE_PREF = "qram_ram_rule_mode";
    private static final String RAM_SEED_PREF = "qram_ram_seed";
    private static final int BG = 0xff101a20;
    static final int PANEL = 0xb0132026;
    static final int BORDER = 0x66c4e4eb;
    static final int TEXT = 0xfff1f7f8;
    static final int MUTED = 0xffd6e4e8;
    static final int ACCENT = 0xffbaf6e5;
    static final int ERROR = 0xffffe0bb;
    private static final String[][] HARDWARE_CHECKS = {
            {"cpu_x64", "CPU x64"}, {"cpu_mmx", "MMX"}, {"cpu_sse", "SSE"},
            {"cpu_sse2", "SSE2"}, {"cpu_x87", "x87"},
            {"cpu_pae", "PAE"}, {"cpu_nx", "NX"}, {"cpu_cx16", "CMPXCHG16B"},
            {"cpu_lahf_sahf", "LAHF/SAHF"}, {"cpu_prefetchw", "PREFETCHW"}, {"cpu_fxsr", "FXSR"},
            {"lapic", "Controlador local de interrupciones (xAPIC)"},
            {"ether_quantum_block", "Bloque cuántico Éter · par de Bell"},
            {"quantum_ram_guest", "RAM Éter · lectura y escritura x86"},
            {"ram", "RAM"}, {"pci_usb3", "USB 3.0 xHCI"}, {"pci_nvme", "PCI NVMe"}, {"pci_ahci", "PCI SATA AHCI"},
            {"vga", "Consola del firmware"},
            {"iso_boot", "Arranque desde ISO"}, {"qssd", "Archivo QSSD"},
            {"qssd_nvme", "Capacidad del QSSD por NVMe"}, {"qssd_ahci", "Capacidad del QSSD por AHCI"},
    };

    private File disk;
    private File previousDisk, disk2Tb, ntfsDisk2Tb;
    private File dataDisk;
    private SharedPreferences prefs;
    private Uri iso;
    private String isoName;
    private VmWorker worker;
    private VmService vm;
    private boolean bound, notificationRequested;
    private HostGuestInput hostInput;
    private InputManager inputDevices;
    private final int[] videoLocation = new int[2];
    private final ServiceConnection connection = new ServiceConnection() {
        @Override public void onServiceConnected(ComponentName name, IBinder token) {
            if (!bound) return;
            vm = ((VmService.ConsoleBinding) token).service();
            worker = vm.worker();
            monitor.bindPresentationStats(worker.vbePresentation);
            pending = false;
            worker.setPresentationTarget(prefs.getInt("presentation_fps", 60));
            vm.attach(MainActivity.this);
            finishKernelPicker();
            if (pendingDiagnosticDestination != null) {
                worker.exportPreparedDiagnostic(pendingDiagnosticDestination);
                pendingDiagnosticDestination = null;
            }
            if (pendingSecureBootDocument != null) {
                Uri document = pendingSecureBootDocument;
                pendingSecureBootDocument = null;
                importSecureBootPolicy(document);
            }
            updateControls();
            if (BuildConfig.DEBUG && getIntent().getBooleanExtra(
                    "com.reversewindows.android.SELF_TEST", false)) {
                getIntent().removeExtra("com.reversewindows.android.SELF_TEST");
                start(NativeMachine.BOOT_SELF_TEST, true);
            }
        }
        @Override public void onServiceDisconnected(ComponentName name) {
            closeKernelPanel();
            cancelDiagnosticUi();
            vm = null;
            worker = null;
            pending = true;
            status.setText("Reconectando a la máquina…");
            updateControls();
        }
    };
    private GuestMonitor monitor;
    private FrameLayout pages;
    private ScrollView metricPage;
    private ConsoleDeck console;
    private ConsolePage settingsWindow,metricsWindow;
    private FrameLayout moreWindow;
    private ConsoleMetrics liveMetrics;
    private TextView displayValues;
    private int page;
    private VmTelemetry telemetry;
    private TextView media;
    private TextView storage;
    private TextView status;
    private TextView stats;
    private TextView previousSession;
    private TextView source;
    private Button selectIso;
    private Button ejectIso;
    private Button createDisk;
    private Button selectBootDisk, storageInterface, secureBoot, rtcProfile, laplaceProfile, identityProfile, stateProfile;
    private Switch quantumX86;
    private Button createDataDisk;
    private Button bootIso;
    private Button bootDisk;
    private Button biosTest;
    private Button pause;
    private Button stop;
    private Button evidence;
    private Button hardwareCheck;
    private Button cryptoProbe;
    private boolean checkingCrypto;
    private Button ramProfile, cpuProfile, residentLimit;
    private Button ramRuleProfile, ramRuleSeed, guestRamDiagnostic;
    private static final String GUEST_RAM_DIAGNOSTIC_PREF = "diagnostic_guest_ram_4_gib";
    private static final int GUEST_RAM_DIAGNOSTIC_GIB = 4;
    private Button backgroundMode, displayAwake, overlayMode;
    private String overlayText = "", overlayDevice = "";
    private boolean androidKeyboardVisible;

    private TextView hardwareResult;
    private LinearLayout controls;
    private LinearLayout primaryActions;
    private LinearLayout setupPanel;
    private boolean pending;
    private boolean session;
    private boolean running;
    private boolean fault;
    private boolean terminal;
    private boolean checkingHardware;
    private boolean requestingDiagnostic;
    private long diagnosticRequestId;
    private AlertDialog diagnosticDialog;
    private boolean blankTextFrame;
    private boolean primeRam;
    private String lastJson = "";
    private VmLiveProgress liveProgress;
    private String cachedBootPhase = "", cachedBootDetails = "", cachedRip = "";
    private String cachedOverlayRam = "", cachedFaultDetail = "";
    private boolean cachedHandedOff;
    private long cachedElapsedMs = -1, cachedSteps = -1, lastDetailSampleUs = -1;
    private String previousRunNotice = "";
    private final Runnable runStatus = new Runnable() {
        @Override public void run() {
            refreshRunNotice();
            status.postDelayed(this, 1_000);
        }
    };
    private boolean diagnosticToExport;
    private Uri pendingDiagnosticDestination;
    private Uri pendingSecureBootDocument;
    private final VmStepRate motorRate = new VmStepRate();

    @Override
    public void onCreate(Bundle savedState) {
        super.onCreate(savedState);
        getWindow().setStatusBarColor(BG);
        getWindow().setNavigationBarColor(BG);
        previousDisk = new File(getFilesDir(), "windows.rqvd");
        disk2Tb = new File(getFilesDir(), "windows-2tb.rqvd");
        ntfsDisk2Tb = new File(getFilesDir(), "windows-2tb-ntfs.rqvd");
        dataDisk = new File(getFilesDir(), "windows-data.rqvd");
        prefs = getSharedPreferences("vm", MODE_PRIVATE);
        disk = prefs.getBoolean("boot_qssd_ntfs", false) && ntfsDisk2Tb.isFile() ? ntfsDisk2Tb
                : !prefs.getBoolean("boot_qssd_2tb", true) && previousDisk.isFile() ? previousDisk : disk2Tb;
        primeRam = BuildConfig.QRAM_LAB || prefs.getBoolean("prime_ram_64_gib", true);
        String savedIso = prefs.getString("iso", "");
        if (!savedIso.isEmpty()) {
            Uri saved = Uri.parse(savedIso);
            if (VmWorker.isIsoDocument(saved)) {
                iso = saved;
                isoName = prefs.getString("iso_name", "ISO");
            }
        }
        if (savedState != null) {
            kdFileToken = savedState.getString("kdFileToken");
            kdPickerReturned = savedState.getBoolean("kdPickerReturned");
            String kdUri = savedState.getString("kdDestination");
            if (kdUri != null) pendingKdDestination = Uri.parse(kdUri);
            diagnosticToExport = savedState.getBoolean("diagnosticToExport", false);
            String document = savedState.getString("pendingSecureBootDocument");
            if (document != null) pendingSecureBootDocument = Uri.parse(document);
        }
        inputDevices = getSystemService(InputManager.class);
        pending = true;
        hostInput = new HostGuestInput(new HostGuestInput.Output() {
            @Override public void pointer(int dx, int dy, int buttons) {
                if (!canQueueGuestInput()) return;
                liveMetrics.input();
                worker.pointer(dx, dy, buttons);
            }
            @Override public void key(int ascii, int scan, boolean down) {
                if (!canQueueGuestInput()) return;
                if (down) liveMetrics.input();
                worker.key(ascii, scan, down);
            }
            @Override public void reset() {
                if (worker != null) worker.releaseInput();
                if (monitor != null && monitor.hasPointerCapture()) monitor.releasePointerCapture();
            }
        });
        buildScreen();
        updateControls();
    }

    private void buildScreen() {
        pages=new FrameLayout(this);
        pages.setBackgroundColor(0xff171c22);
        getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_LAYOUT_STABLE |
                View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION |
                View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
        if(Build.VERSION.SDK_INT>=28){
            WindowManager.LayoutParams lp=getWindow().getAttributes();
            lp.layoutInDisplayCutoutMode=WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(lp);
        }
        pages.setOnApplyWindowInsetsListener((v,in)->{
            if(Build.VERSION.SDK_INT>=30){
                boolean keyboardNowVisible = in.isVisible(WindowInsets.Type.ime());
                if (androidKeyboardVisible && !keyboardNowVisible && monitor != null) monitor.softInputClosed();
                androidKeyboardVisible = keyboardNowVisible;
                android.graphics.Insets safe=in.getInsets(WindowInsets.Type.displayCutout()|
                        WindowInsets.Type.systemBars()|WindowInsets.Type.ime());
                v.setPadding(safe.left,safe.top,safe.right,safe.bottom);
            }else{
                int left=in.getSystemWindowInsetLeft(),top=in.getSystemWindowInsetTop(),right=in.getSystemWindowInsetRight(),bottom=in.getSystemWindowInsetBottom();
                if(Build.VERSION.SDK_INT>=28&&in.getDisplayCutout()!=null){
                    left=Math.max(left,in.getDisplayCutout().getSafeInsetLeft());right=Math.max(right,in.getDisplayCutout().getSafeInsetRight());
                    top=Math.max(top,in.getDisplayCutout().getSafeInsetTop());bottom=Math.max(bottom,in.getDisplayCutout().getSafeInsetBottom());
                }
                v.setPadding(left,top,right,bottom);
            }
            return in;
        });
        monitor=new GuestMonitor(this,this,new VbePresentationStats());

        ScrollView scroll=new ScrollView(this);
        settingsWindow=new ConsolePage(this,scroll,"Configuración",()->showPage(PAGE_CONSOLE),
                "Métricas",()->showPage(PAGE_METRICS));
        settingsWindow.setId(R.id.vm_panel_settings);
        LinearLayout body=settingsWindow.tab("Arranque","Arranque de la máquina");
        status=label("Máquina apagada",15,TEXT);status.setId(R.id.vm_status);
        panelLabel(status);
        status.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);add(body,status,5);
        previousSession=label("", 13, MUTED);add(body,previousSession,4);
        panelLabel(previousSession);
        previousSession.setVisibility(View.GONE);
        source=label(BuildConfig.VERSION_NAME+" · Motor local Éter · Invitado x86-64 · Carriles de RAM siempre activos",13,ACCENT);add(body,source,3);
        panelLabel(source);
        evidence=action("Diagnóstico",false,this::showDiagnostic);evidence.setId(R.id.vm_copy_diagnostic);add(body,evidence,5);
        add(body,action("Inspector del kernel NT",false,this::showKernelDebug),5);
        setupPanel=card(body,8);
        controls=card(body,8);
        primaryActions=row(controls);
        pause=action("Pausar",false,this::togglePause);
        stop=action("Apagar",false,this::confirmStop);pair(primaryActions,pause,stop);
        LinearLayout equipment = card(settingsWindow.tab("Equipo", "Equipo virtual"), 8);
        buildMachineSettings(equipment);
        LinearLayout display=card(settingsWindow.tab("Pantalla","Pantalla y fluidez"),8);display.addView(label("Señal de vídeo",16,TEXT));
        displayValues=label("",13,MUTED);add(display,displayValues,4);
        int fps=prefs.getInt("presentation_fps",60);
        Button target=action("Objetivo del presentador · "+fps+" FPS",false,()->{});add(display,target,4);
        target.setOnClickListener(v->panelDialog().setTitle("Objetivo del presentador")
                .setItems(new String[]{"30 FPS","60 FPS","90 FPS"},(dialog,index)->{
                    int value=new int[]{30,60,90}[index];prefs.edit().putInt("presentation_fps",value).apply();
                    if (worker != null) worker.setPresentationTarget(value);
                    liveMetrics.cap(value);target.setText("Objetivo del presentador · "+value+" FPS");
                }).show());
        displayAwake = action("", false, () -> {
            prefs.edit().putBoolean("keep_console_screen_on", !prefs.getBoolean("keep_console_screen_on", true)).apply();
            updateControls();
        });
        add(display, displayAwake, 6);
        overlayMode = action("", false, this::chooseOverlay);
        add(display, overlayMode, 6);
        addSlider(display, "Opacidad del medidor", prefs.getInt("overlay_opacity", 48),
                85, 20, " %", "overlay_opacity");
        LinearLayout inputCard=card(settingsWindow.tab("Controles","Teclado y puntero"),8);
        inputCard.addView(label("Distribución española · ISO de 105 teclas",16,TEXT));
        String initial=prefs.getString("rgb_default_mode","ABC");
        RgbKeyboard.Mode initialMode;
        try{initialMode=RgbKeyboard.Mode.valueOf(initial);}catch(IllegalArgumentException e){initialMode=RgbKeyboard.Mode.ABC;}
        Button initialButton=action("Vista inicial · "+initialMode,false,()->{});add(inputCard,initialButton,4);
        initialButton.setOnClickListener(v->panelDialog().setTitle("Vista inicial del teclado")
                .setItems(new String[]{"Completo · 105 teclas","ABC · Pulgares","Núm · Pulgares","Fn · Pulgares"},(dialog,index)->{
                    RgbKeyboard.Mode m=RgbKeyboard.Mode.values()[index];prefs.edit().putString("rgb_default_mode",m.name()).apply();
                    console.keyboard.setMode(m);initialButton.setText("Vista inicial · "+m);
                }).show());
        int light=prefs.getInt("rgb_light",70),speed=prefs.getInt("rgb_pointer_speed",10);
        addSlider(inputCard,"Intensidad RGB",light,100,0," %","rgb_light");
        addSlider(inputCard,"Sensibilidad del puntero",speed,20,5,"×","rgb_pointer_speed");
        add(inputCard, action("Abrir teclado Android", false, () -> {
            showPage(PAGE_CONSOLE);
            monitor.showKeyboard();
        }), 7);
        LinearLayout log=settingsWindow.tab("Diagnóstico","Registro de arranque");
        stats=label("",12,MUTED);
        panelLabel(stats);
        stats.setTypeface(Typeface.MONOSPACE);
        stats.setTextIsSelectable(true);
        add(log,stats,6);
        metricPage=new ScrollView(this);
        metricsWindow=new ConsolePage(this,metricPage,"Métricas",()->showPage(PAGE_CONSOLE),
                "Configuración",()->showPage(PAGE_SETTINGS));
        metricsWindow.setId(R.id.vm_panel_metrics);
        liveMetrics=new ConsoleMetrics(this,metricsWindow,fps);
        LinearLayout metrics=liveMetrics.motor;
        telemetry=new VmTelemetry(this);add(metrics,telemetry,10);
        console=new ConsoleDeck(this,monitor,new ConsoleDeck.Input(){
            public void key(int ascii,int scan,boolean down){if(canQueueGuestInput()){if(down)liveMetrics.input();worker.key(ascii,scan,down);}}
            public void pointer(int dx,int dy,int buttons){if(canQueueGuestInput()){liveMetrics.input();worker.pointer(dx,dy,buttons);}}
        },initialMode,light,speed/10f,()->togglePage(PAGE_SETTINGS),()->togglePage(PAGE_METRICS),
                ()->togglePage(PAGE_MORE),this::openLog,()->showPage(PAGE_CONSOLE));
        monitor.setOnCapturedPointerListener((view, event) ->
                canForwardPhysicalInput() && hostInput.mouse(event, true));
        console.setSessionActions(this::togglePause, this::goToBackground, this::toggleMouseCapture);
        refreshOverlay();
        metricsWindow.changed(()->{telemetry.render();liveMetrics.render();});
        settingsWindow.changed(this::updateDisplayValues);
        moreWindow = buildMorePanel();
        pages.addView(console);
        addConsolePanel(settingsWindow);
        addConsolePanel(metricsWindow);
        addConsolePanel(moreWindow);

        LinearLayout setup = setupPanel;
        TextView bootTitle = label("Arranque", 16, TEXT);
        bootTitle.setTypeface(Typeface.DEFAULT_BOLD);
        setup.addView(bootTitle);
        media = label("", 13, MUTED);
        media.setSingleLine(true);
        media.setEllipsize(TextUtils.TruncateAt.MIDDLE);
        add(setup, media, 10);
        LinearLayout mediaRow = row(setup);
        ((LinearLayout.LayoutParams) mediaRow.getLayoutParams()).topMargin = dp(5);
        selectIso = action("Elegir ISO o RISO", false, this::pickIso);
        selectIso.setId(R.id.vm_select_iso);
        ejectIso = action("Expulsar ISO", false, this::clearIso);
        pair(mediaRow, selectIso, ejectIso);

        storage = label("", 13, MUTED);
        add(setup, storage, 9);
        storageInterface = action("", false, this::chooseStorageInterface);
        add(setup, storageInterface, 6);
        selectBootDisk = action("", false, this::chooseBootDisk);
        add(setup, selectBootDisk, 6);
        secureBoot = action("", false, this::chooseSecureBootPolicy);
        add(setup, secureBoot, 6);
        rtcProfile = action("", false, this::chooseRtcProfile);
        add(setup, rtcProfile, 6);
        laplaceProfile = action("", false, this::chooseLaplaceMode);
        add(setup, laplaceProfile, 6);
        quantumX86 = new Switch(this);
        quantumX86.setId(R.id.vm_quantum_x86);
        quantumX86.setSaveEnabled(false);
        quantumX86.setText("Simulación cuántica x86");
        quantumX86.setTextSize(14);
        quantumX86.setTextColor(TEXT);
        quantumX86.setMinHeight(dp(48));
        quantumX86.setSwitchPadding(dp(12));
        quantumX86.setOnCheckedChangeListener((toggle, enabled) -> {
            boolean saved = prefs.getBoolean(VmBootOptions.QUANTUM_X86_PREF, false);
            if (enabled == saved) return;
            if (worker == null || session || pending || worker.secureBootImporting()) {
                toggle.setChecked(saved);
                return;
            }
            prefs.edit().putBoolean(VmBootOptions.QUANTUM_X86_PREF, enabled).apply();
            clearHardwareResult();
        });
        add(setup, quantumX86, 6);
        add(setup, label("Usa Éter para simular registros, operaciones SIMD y bucles con Laplace activo. "
                + "Puede ralentizar el arranque y el uso de Windows.", 13, MUTED), 0);
        identityProfile = action("", false, this::chooseProcessorIdentity);
        add(setup, identityProfile, 6);
        stateProfile = action("", false, this::chooseStateLevel);
        add(setup, stateProfile, 6);
        cryptoProbe = action("Probar Laplace y criptografía", false, this::runCryptoProbe);
        add(setup, cryptoProbe, 6);
        bootIso = action("Arrancar ISO por USB 3.0", true, () -> start(NativeMachine.BOOT_ISO, false));
        bootIso.setId(R.id.vm_boot_iso);
        add(setup, bootIso, 12);
        LinearLayout bootRow = row(setup);
        ((LinearLayout.LayoutParams) bootRow.getLayoutParams()).topMargin = dp(6);
        bootDisk = action("", false, () -> start(NativeMachine.BOOT_QSSD, false));
        bootDisk.setId(R.id.vm_boot_disk);
        biosTest = action("Probar UEFI", false, () -> start(NativeMachine.BOOT_SELF_TEST, false));
        biosTest.setId(R.id.vm_bios_test);
        add(bootRow, bootDisk, 0);
        add(equipment, biosTest, 8);

        createDisk = action("Crear QSSD de 2 TB", false, this::prepareSystemDisk);
        createDisk.setId(R.id.vm_create_disk);
        add(equipment, createDisk, 6);
        createDataDisk = action("Añadir QSSD de datos de 8 PiB", false, this::prepareDataDisk);
        createDataDisk.setId(R.id.vm_create_data_disk);
        add(equipment, createDataDisk, 6);

        hardwareCheck = action("Comprobar equipo virtual", false, this::checkHardware);
        hardwareCheck.setId(R.id.vm_hardware_check);
        add(setup, hardwareCheck, 12);
        hardwareResult = label("", 13, MUTED);
        hardwareResult.setId(R.id.vm_hardware_result);
        hardwareResult.setVisibility(View.GONE);
        hardwareResult.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        add(setup, hardwareResult, 6);
        setContentView(pages);
        showPage(PAGE_CONSOLE);
    }

    private void addConsolePanel(View panel) {
        panel.setClickable(true);
        panel.setFocusableInTouchMode(true);
        FrameLayout.LayoutParams bounds = new FrameLayout.LayoutParams(-1, -1);
        bounds.setMarginEnd(console.railWidth());
        pages.addView(panel, bounds);
    }

    private FrameLayout buildMorePanel() {
        FrameLayout panel = new FrameLayout(this);
        panel.setId(R.id.vm_panel_more);
        if (Build.VERSION.SDK_INT >= 28) panel.setAccessibilityPaneTitle("Más controles");
        LinearLayout menu = column();
        menu.setPadding(dp(8), dp(4), dp(8), dp(8));
        menu.setBackground(panel(PANEL, 10, BORDER));
        add(menu, action("Diagnóstico", false, this::openLog), 4);
        add(menu, action("Pantalla completa", false, () -> {
            showPage(PAGE_CONSOLE);
            console.enterFullScreen();
        }), 4);
        FrameLayout.LayoutParams bounds = new FrameLayout.LayoutParams(-2, -2,
                Gravity.CENTER_VERTICAL | Gravity.END);
        bounds.setMarginEnd(dp(8));
        panel.addView(menu, bounds);
        return panel;
    }

    private VmBootOptions bootOptions() {
        boolean savedRamMode = BuildConfig.QRAM_LAB && prefs.contains(RAM_RULE_MODE_PREF);
        int ruleMode = BuildConfig.QRAM_LAB
                ? prefs.getInt(RAM_RULE_MODE_PREF, VmBootOptions.RAM_RULE_SEEDED)
                : VmBootOptions.RAM_RULE_PACKED;
        long seed = savedRamMode ? prefs.getLong(RAM_SEED_PREF, 0L) : 0L;
        return VmBootOptions.fromSettings(BuildConfig.QRAM_LAB || primeRam, prefs.getInt("guest_cores", 8),
                prefs.getInt("resident_limit_mib", 0), prefs.getBoolean("sata_ahci", false),
                SecureBootProfile.enabled(prefs), prefs.getBoolean("rtc_extended", false), ruleMode, seed,
                getIntent().getStringExtra(VmBootOptions.ETHER_BRANCH_MODE_EXTRA),
                prefs.getInt(VmBootOptions.LAPLACE_PREF, VmBootOptions.LAPLACE_ACT),
                prefs.getInt(VmBootOptions.IDENTITY_PREF, VmBootOptions.IDENTITY_BORN_TODAY),
                prefs.getBoolean(VmBootOptions.QUANTUM_X86_PREF, false));
    }

    private void buildMachineSettings(LinearLayout equipment) {
        cpuProfile = action("", false, () -> chooseGuestCores());
        residentLimit = action("", false, () -> chooseResidentLimit());
        add(equipment, cpuProfile, 6);
        add(equipment, residentLimit, 6);
        if (BuildConfig.QRAM_LAB) {
            ramRuleProfile = action("", false, this::chooseRamRuleProfile);
            ramRuleSeed = action("", false, this::chooseRamSeed);
            add(equipment, ramRuleProfile, 6);
            add(equipment, ramRuleSeed, 6);
            guestRamDiagnostic = action("", false, () -> {
                boolean enabled = !prefs.getBoolean(GUEST_RAM_DIAGNOSTIC_PREF, false);
                prefs.edit().putBoolean(GUEST_RAM_DIAGNOSTIC_PREF, enabled).apply();
                clearHardwareResult();
                updateControls();
            });
            add(equipment, guestRamDiagnostic, 6);
            add(equipment, label("64 GiB virtuales sin respaldo de páginas. Perfil, semilla, CPU y tope físico se aplican al encender."
                    + " La RAM de 4 GiB es solo para diagnóstico: compara la misma ISO con 64 y con 4.",
                    13, MUTED), 7);
        } else {
            ramProfile = action("", false, () -> {
                primeRam = !primeRam;
                prefs.edit().putBoolean("prime_ram_64_gib", primeRam).apply();
                clearHardwareResult();
                updateControls();
            });
            add(equipment, ramProfile, 6);
        }
        backgroundMode = action("", false, () -> {
            boolean enabled = !prefs.getBoolean("continue_in_background", true);
            prefs.edit().putBoolean("continue_in_background", enabled).apply();
            if (worker != null) worker.setContinueInBackground(enabled);
            updateControls();
        });
        add(equipment, backgroundMode, 9);
    }

    private boolean canEditRamRuleProfile() {
        return BuildConfig.QRAM_LAB && worker != null && !session && !pending && !checkingHardware
                && !worker.secureBootImporting();
    }

    private void chooseRamRuleProfile() {
        if (!canEditRamRuleProfile()) return;
        int current = bootOptions().ramRuleMode();
        panelDialog().setTitle("Perfil de QRAM · 64 GiB")
                .setSingleChoiceItems(new String[]{"Compacta", "Generada por semilla"}, current,
                        (dialog, mode) -> {
                            if (canEditRamRuleProfile()) {
                                prefs.edit().putInt(RAM_RULE_MODE_PREF, mode).apply();
                                clearHardwareResult();
                                updateControls();
                            }
                            dialog.dismiss();
                        }).setNegativeButton("Cancelar", null).show();
    }

    private void chooseRamSeed() {
        if (!canEditRamRuleProfile() || bootOptions().ramRuleMode() != VmBootOptions.RAM_RULE_SEEDED) return;
        LinearLayout content = column();
        content.setPadding(dp(20), dp(6), dp(20), dp(6));
        add(content, label("Hasta 16 dígitos hexadecimales (64 bits). Dejar vacío usa 0. Se aplicará al iniciar la siguiente sesión.",
                13, MUTED), 4);
        EditText input = new EditText(this);
        input.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        input.setSingleLine(true);
        input.setTextColor(TEXT);
        input.setHintTextColor(MUTED);
        input.setTypeface(Typeface.MONOSPACE);
        input.setText("0x" + VmBootOptions.formatRamSeed(bootOptions().ramSeed()));
        input.setHint("0");
        input.setSelectAllOnFocus(true);
        add(content, input, 8);
        AlertDialog dialog = panelDialog().setTitle("Semilla de QRAM")
                .setView(content).setPositiveButton("Guardar", null)
                .setNegativeButton("Cancelar", null).create();
        dialog.setOnShowListener(ignored -> dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(view -> {
            if (!canEditRamRuleProfile() || bootOptions().ramRuleMode() != VmBootOptions.RAM_RULE_SEEDED) {
                dialog.dismiss();
                return;
            }
            try {
                long seed = VmBootOptions.parseRamSeed(input.getText().toString());
                prefs.edit().putInt(RAM_RULE_MODE_PREF, VmBootOptions.RAM_RULE_SEEDED)
                        .putLong(RAM_SEED_PREF, seed).apply();
                clearHardwareResult();
                updateControls();
                dialog.dismiss();
            } catch (IllegalArgumentException error) {
                input.setError(error.getMessage());
            }
        }));
        dialog.show();
    }

    private void chooseGuestCores() {
        if (session || pending) return;
        int current = bootOptions().cores();
        panelDialog().setTitle("Procesador virtual")
                .setSingleChoiceItems(new String[]{"2 núcleos · 4 hilos", "4 núcleos · 8 hilos", "8 núcleos · 16 hilos"},
                        current == 2 ? 0 : current == 4 ? 1 : 2, (dialog, index) -> {
                            prefs.edit().putInt("guest_cores", new int[]{2, 4, 8}[index]).apply();
                            clearHardwareResult();
                            updateControls();
                            dialog.dismiss();
                        }).setNegativeButton("Cancelar", null).show();
    }

    private void chooseStorageInterface() {
        if (session || pending) return;
        panelDialog().setTitle("Controlador del QSSD")
                .setSingleChoiceItems(new String[]{"NVMe", "SATA AHCI"}, bootOptions().sataAhci() ? 1 : 0,
                        (dialog, index) -> {
                            prefs.edit().putBoolean("sata_ahci", index == 1).apply();
                            clearHardwareResult();
                            updateControls();
                            dialog.dismiss();
                        }).setNegativeButton("Cancelar", null).show();
    }

    private void chooseRtcProfile() {
        if (session || pending) return;
        panelDialog().setTitle("Reloj virtual RTC")
                .setSingleChoiceItems(new String[]{"Estándar", "Ampliado experimental · hasta 131 072 Hz"},
                        bootOptions().extendedRtc() ? 1 : 0, (dialog, index) -> {
                            prefs.edit().putBoolean("rtc_extended", index == 1).apply();
                            updateControls();
                            dialog.dismiss();
                        }).setNegativeButton("Cancelar", null).show();
    }

    private static final String[] LAPLACE_LABELS = {"Apagado · igual que alpha v1", "Solo observa · cuenta los ciclos",
            "Activo · cede el turno o salta los ciclos"};

    private void chooseLaplaceMode() {
        if (session || pending) return;
        panelDialog().setTitle("Laplace en cada vCPU")
                .setSingleChoiceItems(LAPLACE_LABELS, bootOptions().laplaceMode(), (dialog, index) -> {
                    prefs.edit().putInt(VmBootOptions.LAPLACE_PREF, index).apply();
                    updateControls();
                    dialog.dismiss();
                }).setNegativeButton("Cancelar", null).show();
    }

    // What the processor tells Windows about itself, from the most to the
    // least. Windows always sees a physical processor. If a boot stops with
    // one, the one below it promises one thing less.
    private static final String[] IDENTITY_LABELS = {
            "Clásica · Intel de 2008, como hasta ahora",
            "1 · Sin la falla de 2018 y copia de bloques en una orden",
            "2 · Lo anterior y reloj que nunca se atrasa",
            "3 · Lo anterior y temporizadores que no duermen",
            "4 · Todo, y nacido hoy"};
    private static final String[] IDENTITY_SHORT = {"Clásica 2008", "Nivel 1", "Nivel 2", "Nivel 3", "Nacido hoy"};

    private static final String STATE_PREF = "mundo_x_state_level";
    private static final String[] STATE_LABELS = {
            "Apagado · todo viaja y espera como antes",
            "1 · El disco entrega reglas a la memoria",
            "2 · Lo anterior y el que espera no gasta turnos",
            "3 · Lo anterior y Laplace calcula: cuentas de un golpe y ceros por región",
            "4 · Lo anterior y el compositor: Laplace deduce leyes nuevas"};
    private static final String[] STATE_SHORT = {"Apagado", "Disco por reglas", "Reglas y espera causal",
            "Laplace calcula", "Compositor de leyes"};

    private int stateLevel() {
        int level = prefs.getInt(STATE_PREF, 4);
        return level < 0 || level > 4 ? 4 : level;
    }

    private void runCryptoProbe() {
        if (checkingCrypto || session || pending) return;
        checkingCrypto = true;
        cryptoProbe.setText("Comprobando operaciones…");
        updateControls();
        new Thread(() -> {
            String json;
            try {
                json = NativeMachine.cryptoProbe();
            } catch (RuntimeException | LinkageError | OutOfMemoryError failure) {
                json = null;
            }
            final String report = json;
            runOnUiThread(() -> {
                if (isFinishing() || isDestroyed()) return;
                checkingCrypto = false;
                cryptoProbe.setText("Probar Laplace y criptografía");
                updateControls();
                if (report == null) {
                    Toast.makeText(this, "No se pudo completar la prueba nativa.", Toast.LENGTH_LONG).show();
                    return;
                }
                try {
                    JSONObject result = new JSONObject(report);
                    org.json.JSONArray cases = result.getJSONArray("cases");
                    StringBuilder body = new StringBuilder("Prueba aislada · ")
                            .append(result.getInt("passed")).append(" de ").append(cases.length()).append(" correctas");
                    for (int i = 0; i < cases.length(); i++) {
                        JSONObject item = cases.getJSONObject(i);
                        String id = item.getString("id");
                        String name = switch (id) {
                            case "aes" -> "AES-NI · cifrado, descifrado y claves";
                            case "sha_ni" -> "Rondas SHA-1 y SHA-256";
                            case "sha256_block" -> "SHA-256 completo de «abc»";
                            case "pclmul" -> "Producto binario PCLMUL";
                            case "mulx_adx" -> "Multiplicación y acarreos MULX/ADX";
                            case "laplace_mulsub32" -> "Laplace · fila de 32 palabras";
                            case "rsa2048_pkcs1_sha256" -> "Firma RSA-2048 · PKCS#1 v1.5 y SHA-256";
                            case "xtime_add" -> "Laplace · xtime con ADD";
                            case "xtime_imul" -> "Laplace · xtime con IMUL";
                            case "region_fill" -> "QRAM · relleno por ley";
                            case "region_copy" -> "QRAM · copia por ley";
                            default -> id;
                        };
                        boolean ok = item.getBoolean("ok");
                        body.append("\n\n").append(ok ? "✓ " : "Falló · ").append(name);
                        if (ok && id.equals("rsa2048_pkcs1_sha256"))
                            body.append(" · ").append(item.getInt("accepted")).append(" válidas aceptadas, ")
                                    .append(item.getInt("rejected")).append(" rechazadas")
                                    .append("\nVerificador local · potencias completas · ").append(item.getLong("whole_powers"))
                                    .append("\nResultados reutilizados · ").append(item.getLong("power_reuses"))
                                    .append(" · Identidades · ").append(item.getLong("power_identities"))
                                    .append("\nProductos modulares del anfitrión · ").append(item.getLong("host_modular_products"))
                                    .append("\nPasos x86 sustituidos por potencias · ").append(item.getLong("power_steps"))
                                    .append(" de ").append(item.getLong("guest_steps"));
                        if (ok && id.startsWith("xtime_"))
                            body.append(" · ").append(item.getLong("units")).append(" pasos por ley");
                        if (ok && id.startsWith("region_"))
                            body.append(" · ").append(item.getLong("units")).append(" B");
                    }
                    panelDialog().setTitle("Laplace y criptografía").setMessage(body.toString())
                            .setPositiveButton("Cerrar", null)
                            .setNeutralButton("Copiar JSON", (dialog, which) -> copyEvidence(report, false)).show();
                } catch (JSONException error) {
                    Toast.makeText(this, "Resultado de prueba ilegible.", Toast.LENGTH_LONG).show();
                }
            });
        }, "laplace-crypto-probe").start();
    }

    private void chooseStateLevel() {
        if (session || pending) return;
        panelDialog().setTitle("Mundo X gobierna la máquina")
                .setSingleChoiceItems(STATE_LABELS, stateLevel(), (dialog, index) -> {
                    prefs.edit().putInt(STATE_PREF, index).apply();
                    updateControls();
                    dialog.dismiss();
                }).setNegativeButton("Cancelar", null).show();
    }

    private void chooseProcessorIdentity() {
        if (session || pending) return;
        panelDialog().setTitle("Identidad del procesador ante Windows")
                .setSingleChoiceItems(IDENTITY_LABELS, bootOptions().processorIdentity(), (dialog, index) -> {
                    prefs.edit().putInt(VmBootOptions.IDENTITY_PREF, index).apply();
                    updateControls();
                    dialog.dismiss();
                }).setNegativeButton("Cancelar", null).show();
    }

    private void chooseResidentLimit() {
        if (session || pending) return;
        int current = (int) (bootOptions().residentCeiling() >> 20);
        panelDialog().setTitle("Presupuesto de QRAM residente")
                .setSingleChoiceItems(new String[]{"Automático según Android", "512 MiB", "1 GiB", "2 GiB"},
                        switch (current) { case 512 -> 1; case 1024 -> 2; case 2048 -> 3; default -> 0; },
                        (dialog, index) -> {
                            prefs.edit().putInt("resident_limit_mib", new int[]{0, 512, 1024, 2048}[index]).apply();
                            clearHardwareResult();
                            updateControls();
                            dialog.dismiss();
                        }).setNegativeButton("Cancelar", null).show();
    }

    private String overlayLabel() {
        return switch (prefs.getInt("overlay_mode", 2)) {
            case 0 -> "Oculto";
            case 1 -> "Solo máquina virtual";
            default -> "Máquina y Android";
        };
    }

    private void chooseOverlay() {
        panelDialog().setTitle("Medidor sobre la consola")
                .setSingleChoiceItems(new String[]{"Oculto", "Solo máquina virtual", "Máquina y Android"},
                        prefs.getInt("overlay_mode", 2), (dialog, index) -> {
                            prefs.edit().putInt("overlay_mode", index).apply();
                            updateControls();
                            dialog.dismiss();
                        }).setNegativeButton("Cerrar", null).show();
    }

    private void addSlider(LinearLayout parent,String title,int value,int max,int min,String unit,String preference){
        boolean speed="rgb_pointer_speed".equals(preference);
        TextView label=label("",13,MUTED);add(parent,label,8);
        SeekBar bar=new SeekBar(this);bar.setContentDescription(title);bar.setMax(max-min);add(parent,bar,2);
        java.util.function.IntConsumer show=n->label.setText(title+" · "+(speed?String.format(Locale.getDefault(),"%.1f",n/10f):Integer.toString(n))+unit);
        show.accept(value);bar.setProgress(value-min);
        bar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener(){
            public void onStartTrackingTouch(SeekBar b){}
            public void onStopTrackingTouch(SeekBar b){}
            public void onProgressChanged(SeekBar b,int n,boolean user){
                if(!user)return;int level=n+min;show.accept(level);
                prefs.edit().putInt(preference,level).apply();
                if (speed) console.sensitivity(level / 10f);
                else if ("overlay_opacity".equals(preference)) refreshOverlay();
                else console.keyboard.light(level);
            }
        });
    }
    private void togglePage(int target) {
        showPage(page == target ? PAGE_CONSOLE : target);
    }

    private void showPage(int next) {
        if (page == PAGE_CONSOLE && next != PAGE_CONSOLE) {
            monitor.hideKeyboard();
            console.dismissInputs();
            releasePhysicalInput();
            console.leaveFullScreen();
        }
        page = next;
        settingsWindow.setVisibility(next == PAGE_SETTINGS ? View.VISIBLE : View.GONE);
        metricsWindow.setVisibility(next == PAGE_METRICS ? View.VISIBLE : View.GONE);
        moreWindow.setVisibility(next == PAGE_MORE ? View.VISIBLE : View.GONE);
        if (next == PAGE_SETTINGS) {
            settingsWindow.requestFocus();
            settingsWindow.select(0);
        } else if (next == PAGE_METRICS) {
            metricsWindow.requestFocus();
            metricsWindow.select(0);
        } else if (next == PAGE_MORE) {
            moreWindow.requestFocus();
        } else {
            restoreGuestFocus();
        }
    }
    private void updateDisplayValues(){
        String value = "Salida del invitado · " + monitor.dimensions() + "    Pantalla Android · " +
                getResources().getDisplayMetrics().widthPixels + " × " +
                getResources().getDisplayMetrics().heightPixels + " px";
        if (!TextUtils.equals(displayValues.getText(), value)) displayValues.setText(value);
    }
    private void togglePause() {
        if (worker == null || !session || pending || fault || terminal) return;
        console.release();
        releasePhysicalInput();
        worker.setRunning(!running);
    }

    private void goToBackground() {
        console.release();
        releasePhysicalInput();
        moveTaskToBack(true);
    }

    private boolean canForwardPhysicalInput() {
        return canQueueGuestInput() && running && monitor.isShown() && hasWindowFocus();
    }

    private void toggleMouseCapture() {
        if (monitor.hasPointerCapture()) {
            releasePhysicalInput();
            return;
        }
        if (!canForwardPhysicalInput()) return;
        monitor.requestFocus();
        monitor.requestPointerCapture();
    }

    private void releasePhysicalInput() {
        if (hostInput != null) hostInput.reset();
        if (monitor != null && monitor.hasPointerCapture()) monitor.releasePointerCapture();
    }
    @Override public void onBackPressed(){
        if(page!=PAGE_CONSOLE){showPage(PAGE_CONSOLE);return;}
        if(console.dismissInputs()){restoreGuestFocus();return;}
        if (monitor.hasPointerCapture()) {
            releasePhysicalInput();
            return;
        }
        if (console.leaveFullScreen()) return;
        goToBackground();
    }
    private void openLog(){
        showPage(PAGE_SETTINGS);
        settingsWindow.select(SETTINGS_LOG_TAB);
    }
    @Override public void onPresented(){liveMetrics.presented();}

    private void pickIso() {
        Intent picker = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        picker.addCategory(Intent.CATEGORY_OPENABLE);
        picker.setType("*/*");
        picker.putExtra(DocumentsContract.EXTRA_INITIAL_URI,
                DocumentsContract.buildDocumentUri("com.android.externalstorage.documents", "primary:Download"));
        picker.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
        try {
            startActivityForResult(picker, ISO_PICKER);
        } catch (android.content.ActivityNotFoundException error) {
            Toast.makeText(this, "Android no encontró un selector de archivos.", Toast.LENGTH_LONG).show();
        }
    }

    private void chooseSecureBootPolicy() {
        if (worker == null || session || pending || worker.secureBootImporting()) return;
        boolean enabled = SecureBootProfile.enabled(prefs);
        AlertDialog.Builder dialog = panelDialog().setTitle("Secure Boot")
                .setMessage("Elige un perfil RWSB de confianza para validar los cargadores UEFI a partir del próximo arranque.")
                .setPositiveButton("Elegir perfil", (window, item) -> pickSecureBootPolicy())
                .setNegativeButton("Cancelar", null);
        if (enabled || SecureBootProfile.hasSaved(this)) {
            dialog.setNeutralButton(enabled ? "Usar arranque estándar" : "Activar perfil guardado",
                    (window, item) -> {
                        if (worker == null || session || pending || worker.secureBootImporting()) return;
                        if (!SecureBootProfile.setEnabled(prefs, !enabled))
                            Toast.makeText(this, "No se pudo guardar la selección de Secure Boot.",
                                    Toast.LENGTH_LONG).show();
                        updateControls();
                    });
        }
        dialog.show();
    }

    private void pickSecureBootPolicy() {
        Intent picker = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        picker.addCategory(Intent.CATEGORY_OPENABLE);
        picker.setType("*/*");
        picker.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        try {
            startActivityForResult(picker, SECURE_BOOT_PICKER);
        } catch (android.content.ActivityNotFoundException error) {
            Toast.makeText(this, "Android no encontró un selector de archivos.", Toast.LENGTH_LONG).show();
        }
    }

    private void importSecureBootPolicy(Uri document) {
        if (worker == null) {
            pendingSecureBootDocument = document;
        } else if (!session && !pending && worker.importSecureBootPolicy(document)) {
            updateControls();
        } else {
            Toast.makeText(this, "Detén la máquina para cambiar el perfil de Secure Boot.",
                    Toast.LENGTH_LONG).show();
        }
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == KD_SNAPSHOT_PICKER) {
            kdPickerReturned = true;
            pendingKdDestination = result == RESULT_OK && data != null ? data.getData() : null;
            finishKernelPicker();
            return;
        }
        if (request == SECURE_BOOT_PICKER) {
            if (result == RESULT_OK && data != null && data.getData() != null)
                importSecureBootPolicy(data.getData());
            return;
        }
        if (request == DIAGNOSTIC_PICKER) {
            if (result == RESULT_OK && data != null && data.getData() != null &&
                    diagnosticToExport) exportDiagnostic(data.getData());
            diagnosticToExport = false;
            return;
        }
        if (request != ISO_PICKER || result != RESULT_OK || data == null || data.getData() == null) return;
        Uri chosen = data.getData();
        if (!VmWorker.isIsoDocument(chosen)) {
            Toast.makeText(this, "Elige un archivo ISO o RISO local.", Toast.LENGTH_LONG).show();
            return;
        }
        boolean persisted = false;
        try {
            getContentResolver().takePersistableUriPermission(chosen, Intent.FLAG_GRANT_READ_URI_PERMISSION);
            persisted = true;
        } catch (SecurityException ignored) {
            // A transient grant is sufficient for this session.
        }
        if (!chosen.equals(iso)) releaseIsoGrant();
        iso = chosen;
        isoName = displayName(chosen);
        SharedPreferences.Editor editor = prefs.edit();
        if (persisted) editor.putString("iso", chosen.toString()).putString("iso_name", isoName);
        else editor.remove("iso").remove("iso_name");
        editor.apply();
        clearHardwareResult();
        updateControls();
    }

    private String displayName(Uri uri) {
        try (Cursor cursor = getContentResolver().query(uri,
                new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (cursor != null && cursor.moveToFirst() && !cursor.isNull(0)) return cursor.getString(0);
        } catch (RuntimeException ignored) {
            // The URI can still be opened when the provider does not expose a name.
        }
        return "ISO seleccionada";
    }

    private void releaseIsoGrant() {
        if (iso == null) return;
        try {
            getContentResolver().releasePersistableUriPermission(iso, Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch (SecurityException ignored) {
            // Transient providers have no persistable grant.
        }
    }

    private void clearIso() {
        releaseIsoGrant();
        iso = null;
        isoName = null;
        prefs.edit().remove("iso").remove("iso_name").apply();
        clearHardwareResult();
        updateControls();
    }

    private void useBootDisk(File image) {
        disk = image;
        prefs.edit().putBoolean("boot_qssd_2tb", !disk.equals(previousDisk))
                .putBoolean("boot_qssd_ntfs", disk.equals(ntfsDisk2Tb)).apply();
        clearHardwareResult();
        updateControls();
    }

    private void chooseBootDisk() {
        if (session || pending) return;
        if (!ntfsDisk2Tb.isFile()) {
            useBootDisk(disk.equals(disk2Tb) && previousDisk.isFile() ? previousDisk : disk2Tb);
            return;
        }
        boolean hasPrevious = previousDisk.isFile();
        File[] images = hasPrevious ? new File[]{disk2Tb, ntfsDisk2Tb, previousDisk}
                : new File[]{disk2Tb, ntfsDisk2Tb};
        String[] labels = hasPrevious ? new String[]{"QSSD de 2 TB", "QSSD de 2 TB · GPT + NTFS", "QSSD anterior"}
                : new String[]{"QSSD de 2 TB", "QSSD de 2 TB · GPT + NTFS"};
        int current = disk.equals(ntfsDisk2Tb) ? 1 : disk.equals(previousDisk) ? 2 : 0;
        panelDialog().setTitle("Disco de arranque")
                .setSingleChoiceItems(labels, current, (dialog, index) -> {
                    useBootDisk(images[index]);
                    dialog.dismiss();
                }).setNegativeButton("Cancelar", null).show();
    }

    private void prepareSystemDisk() {
        boolean emptyAvailable = !disk2Tb.exists();
        boolean ntfsAvailable = !ntfsDisk2Tb.exists();
        if (!emptyAvailable && !ntfsAvailable) return;
        if (emptyAvailable && ntfsAvailable) {
            panelDialog().setTitle("Crear QSSD de 2 TB")
                    .setItems(new String[]{"Vacío", "GPT + NTFS"}, (dialog, index) -> beginDiskCreation(
                            index == 0 ? disk2Tb : ntfsDisk2Tb,
                            index == 0 ? VmWorker.DiskFormat.EMPTY : VmWorker.DiskFormat.GPT_NTFS))
                    .setNegativeButton("Cancelar", null).show();
            return;
        }
        File image = ntfsAvailable ? ntfsDisk2Tb : disk2Tb;
        VmWorker.DiskFormat format = ntfsAvailable ? VmWorker.DiskFormat.GPT_NTFS : VmWorker.DiskFormat.EMPTY;
        panelDialog().setTitle(ntfsAvailable ? "Crear QSSD GPT + NTFS" : "Crear QSSD vacío")
                .setMessage("El QSSD mostrará 2 TB lógicos al invitado.")
                .setNegativeButton("Cancelar", null)
                .setPositiveButton("Crear", (dialog, which) -> beginDiskCreation(image, format)).show();
    }

    private void prepareDataDisk() {
        panelDialog().setTitle("Crear QSSD de datos")
                .setMessage("Añade 8 PiB lógicos. El archivo crece con lo que guardes. En Windows 10 "
                        + "1709 o posterior, inicializa el disco como GPT y usa formato rápido "
                        + "NTFS con unidades de asignación de 2 MiB.")
                .setNegativeButton("Cancelar", null)
                .setPositiveButton("Crear", (dialog, which) -> beginDiskCreation(dataDisk, VmWorker.DiskFormat.DATA))
                .show();
    }

    private void beginDiskCreation(File image, VmWorker.DiskFormat format) {
        if (worker == null || session || pending) return;
        pending = true;
        status.setText(format == VmWorker.DiskFormat.GPT_NTFS ? "Creando QSSD GPT + NTFS…" : "Creando QSSD…");
        status.setTextColor(TEXT);
        updateControls();
        worker.createDisk(image, format);
    }

    private void start(int bootSource, boolean debug) {
        if (vm == null || session || pending || worker.secureBootImporting()) return;
        pending = true;
        fault = false;
        terminal = false;
        blankTextFrame = false;
        clearLiveProgress();
        console.dismissInputs();
        console.keyboard.resetGuest();
        showPage(PAGE_CONSOLE);
        monitor.reset();
        monitor.requestFocus();
        telemetry.clear();
        overlayText = "";
        refreshOverlay();
        source.setText(switch (bootSource) {
            case NativeMachine.BOOT_ISO -> "UEFI · USB 3.0";
            case NativeMachine.BOOT_QSSD -> "UEFI · QSSD " + (bootOptions().sataAhci() ? "SATA AHCI" : "NVMe");
            default -> "UEFI · PRUEBA";
        });
        status.setText(bootSource == NativeMachine.BOOT_ISO
                ? "Abriendo la ISO y preparando el QSSD…" : "Cargando medio de arranque…");
        status.setTextColor(TEXT);
        stats.setText("");
        updateControls();
        if (!vm.startMachine(disk, bootSource, iso, debug, bootOptions())) return;
        if (Build.VERSION.SDK_INT >= 33 && !debug && !notificationRequested &&
                checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS) !=
                        android.content.pm.PackageManager.PERMISSION_GRANTED) {
            notificationRequested = true;
            requestPermissions(new String[]{android.Manifest.permission.POST_NOTIFICATIONS}, 31);
        }
        showBootStatus();
    }

    private void checkHardware() {
        if (session || pending) return;
        pending = true;
        checkingHardware = true;
        setHardwareResult("Comprobando equipo virtual y medios seleccionados…", MUTED);
        updateControls();
        worker.checkHardware(disk, iso, bootOptions());
    }

    private void clearHardwareResult() {
        hardwareResult.setVisibility(View.GONE);
    }

    private void setHardwareResult(String result, int color) {
        hardwareResult.setText(result);
        hardwareResult.setTextColor(color);
        hardwareResult.setVisibility(View.VISIBLE);
        hardwareResult.post(() -> hardwareResult.requestRectangleOnScreen(new Rect(
                0, 0, hardwareResult.getWidth(), Math.min(hardwareResult.getHeight(), dp(72)))));
    }

    @Override
    public void onHardwareChecked(String json) {
        pending = false;
        checkingHardware = false;
        try {
            JSONObject preflight = new JSONObject(json);
            JSONObject checks = preflight.getJSONObject("checks");
            JSONObject errors = preflight.optJSONObject("errors");
            boolean ready = preflight.getBoolean("ready_for_windows10_install");
            StringBuilder result = new StringBuilder(ready
                    ? "Requisitos comprobados para Windows 10"
                    : "Comprobación del equipo virtual");
            JSONObject ether = preflight.optJSONObject("ether_x86_sessions");
            if (ether != null) {
                result.append("\n\nSesiones Éter x86 · prueba");
                if (!ether.optBoolean("passed")) result.append(" incompleta");
                result.append(String.format(Locale.getDefault(), "\n%d/%d trabajos completos · %d vCPU",
                        ether.optInt("completed_jobs"), ether.optInt("requested_jobs"), ether.optInt("owners")));
                long elapsedNs = ether.optLong("elapsed_ns");
                if (elapsedNs > 0) {
                    result.append(String.format(Locale.getDefault(), " · %.3f ms", elapsedNs / 1_000_000.0));
                }
                long projected = ether.optLong("projected_steps");
                if (projected > 0) {
                    result.append(String.format(Locale.getDefault(), "\n%,d pasos x86 proyectados", projected));
                }
                String detail = ether.optString("error");
                if (!detail.isEmpty()) result.append('\n').append(detail);
                result.append('\n');
            }
            VmTelemetry.appendRamSummary(result, preflight.optJSONObject("ram_profile"));
            JSONObject quantumRam = preflight.optJSONObject("quantum_ram_probe");
            if (quantumRam != null && quantumRam.optBoolean("passed")) {
                result.append(String.format(Locale.getDefault(),
                        "\nPrueba RAM Éter: %d → %d · %d instrucciones x86",
                        quantumRam.optInt("loaded_value"), quantumRam.optInt("stored_value"),
                        quantumRam.optLong("guest_steps")));
            }
            for (String[] check : HARDWARE_CHECKS) {
                String key = check[0];
                if (!checks.has(key) && (key.endsWith("_nvme") || key.endsWith("_ahci"))) continue;
                String checkResult;
                if (!checks.has(key)) checkResult = "sin resultado";
                else if (checks.isNull(key)) {
                    checkResult = switch (key) {
                        case "qssd" -> "sin disco creado";
                        case "qssd_nvme", "qssd_ahci" -> "requiere un disco legible";
                        case "iso_boot" -> "sin ISO elegida";
                        default -> "sin resultado";
                    };
                } else if (checks.optBoolean(key)) checkResult = "aprobado";
                else if (key.startsWith("cpu_")) {
                    checkResult = "la CPU no anuncia esta capacidad";
                } else checkResult = "falló la comprobación";
                result.append('\n').append(check[1]).append(" · ").append(checkResult);
                String detail = errors == null ? "" : errors.optString(key);
                if (!detail.isEmpty()) result.append('\n').append(detail);
            }
            setHardwareResult(result.toString(), ready ? ACCENT : MUTED);
        } catch (JSONException error) {
            setHardwareResult("El resultado del equipo virtual no se pudo leer.", ERROR);
        }
        updateControls();
    }

    private void confirmStop() {
        Runnable stopAction = () -> {
            if (worker == null) return;
            pending = true;
            updateControls();
            worker.stop();
        };
        if (fault || terminal) stopAction.run();
        else panelDialog()
                .setTitle("Apagar máquina")
                .setMessage("El QSSD conserva las escrituras ya confirmadas. Si el invitado está instalando, espera a que termine.")
                .setNegativeButton("Cancelar", null)
                .setPositiveButton("Apagar", (dialog, which) -> stopAction.run())
                .show();
    }

    @Override public void onSessionStarting() {
        closeKernelPanel();
        if (liveProgress == null || !"STARTING".equals(liveProgress.state())) clearLiveProgress();
        pending = true;
        status.setText("Abriendo la máquina virtual…");
        updateControls();
    }

    private void clearLiveProgress() {
        liveProgress = null;
        cachedBootPhase = cachedBootDetails = cachedRip = cachedOverlayRam = cachedFaultDetail = "";
        cachedHandedOff = false;
        cachedElapsedMs = cachedSteps = lastDetailSampleUs = -1;
        lastJson = "";
        motorRate.reset();
        telemetry.clear();
        liveMetrics.clear();
        overlayText = overlayDevice = "";
    }

    private String liveStateLabel(VmLiveProgress progress) {
        return switch (progress.state()) {
            case "STARTING" -> "Abriendo la máquina virtual…";
            case "STOPPING" -> "Guardando el QSSD y apagando la máquina…";
            case "WAITING_KEY" -> "El invitado espera una tecla";
            case "WAITING_RAM" -> "La sesión espera memoria disponible";
            case "WAITING_IRQ" -> "La CPU invitada espera una interrupción";
            case "CONSOLE_PAUSE", "NOTIFICATION_PAUSE", "BACKGROUND_PAUSE" -> "Máquina en pausa";
            case "FAULT" -> !progress.detail().isEmpty() ? progress.detail()
                    : !cachedFaultDetail.isEmpty() ? cachedFaultDetail : "Máquina detenida por un fallo";
            case "GUEST_STOP" -> "El invitado se detuvo";
            case "USER_STOP", "SERVICE_STOP" -> "Máquina apagada";
            default -> cachedHandedOff ? "Invitado en ejecución" : "Arranque en ejecución";
        };
    }

    @Override public void onProgress(VmLiveProgress progress) {
        if (progress == null || !progress.isNewerThan(liveProgress)) return;
        boolean wasSession = session, wasRunning = running, wasFault = fault;
        boolean wasTerminal = terminal, wasPending = pending;
        String previousState = liveProgress == null ? "" : liveProgress.state();
        boolean replaced = liveProgress == null || liveProgress.sessionId() != progress.sessionId();
        if (kernelPanel != null && (replaced || !progress.hasSession() || "STOPPING".equals(progress.state()))) closeKernelPanel();
        if (replaced) clearLiveProgress();
        liveProgress = progress;
        pending = "STARTING".equals(progress.state()) || "STOPPING".equals(progress.state());
        session = progress.hasSession();
        running = progress.running();
        terminal = progress.terminal();
        fault = "FAULT".equals(progress.state());
        if (fault && !progress.detail().isEmpty()) cachedFaultDetail = progress.detail();
        status.setTextColor(fault ? ERROR : TEXT);
        String label = liveStateLabel(progress);
        if (!TextUtils.equals(status.getText(), label)) status.setText(label);
        if (!session && !pending) {
            String labelSource = BuildConfig.VERSION_NAME + " · Invitado x86-64";
            if (!TextUtils.equals(source.getText(), labelSource)) source.setText(labelSource);
        }
        liveMetrics.progress(progress, label);
        telemetry.progress(progress);
        renderLiveProgress(SystemClock.elapsedRealtime());
        if (replaced || session != wasSession || running != wasRunning || fault != wasFault ||
                terminal != wasTerminal || pending != wasPending) updateControls();
        else if (!previousState.equals(progress.state())) console.state(session || pending, fault, label);
        if (session && !wasSession) restoreGuestFocus();
        if ((session && !wasSession) || (fault && !wasFault)) showBootStatus();
        refreshRunNotice();
    }

    @Override
    public void onState(String json, boolean active, boolean hasSession, boolean stopped, boolean detailed) {
        if (!hasSession) closeKernelPanel();
        boolean wasFault = fault, wasSession = session, wasRunning = running;
        boolean wasTerminal = terminal, wasPending = pending, wasEvidenceEmpty = lastJson.isEmpty();
        // VmWorker delivers a fresh progress sample before a full report. The
        // report may have been captured earlier; it must not rewind live state.
        if (liveProgress == null) {
            pending = false;
            session = hasSession;
            running = active;
            terminal = stopped;
            if (!session) {
                motorRate.reset();
                status.setTextColor(TEXT);
                status.setText("Máquina apagada");
                source.setText(BuildConfig.VERSION_NAME + " · Invitado x86-64");
                fault = false;
                telemetry.clear();
                liveMetrics.clear();
                overlayText = "";
                refreshOverlay();
            }
        }
        if (!json.isEmpty()) {
            try {
                JSONObject diagnostic = new JSONObject(json);
                long reportSession = diagnostic.optLong("journal_session_started_ms", -1);
                if (liveProgress != null && reportSession >= 0 &&
                        reportSession != liveProgress.sessionStartedWallMs()) return;
                JSONObject timing = diagnostic.optJSONObject("worker_timing");
                long sampleUs = VmTelemetry.number(timing, "sample_elapsed_us");
                if (sampleUs >= 0 && lastDetailSampleUs >= 0 && sampleUs < lastDetailSampleUs) return;
                if (sampleUs >= 0) lastDetailSampleUs = sampleUs;
                if (detailed) lastJson = json;
                String code = diagnostic.optString("status");
                JSONObject boot = diagnostic.optJSONObject("boot_progress");
                cachedHandedOff = boot != null && boot.optBoolean("handed_off");
                if ("fault".equals(code)) cachedFaultDetail = faultDetail(diagnostic);
                if (session) {
                    switch (diagnostic.optString("source")) {
                        case "uefi-usb3" -> source.setText("UEFI · USB 3.0");
                        case "uefi-qssd" -> source.setText("UEFI · QSSD " + VmTelemetry.qssdInterface(diagnostic));
                        case "uefi-check" -> source.setText("UEFI · PRUEBA");
                    }
                    if (liveProgress == null) {
                        fault = "fault".equals(code);
                        status.setTextColor(fault ? ERROR : TEXT);
                        String message = switch (code) {
                            case "waiting_key" -> "El invitado espera una tecla";
                            case "waiting_ram" -> "La sesión espera memoria disponible";
                            case "halted" -> terminal ? "La CPU invitada se detuvo"
                                    : "La CPU invitada espera una interrupción";
                            case "powered_off" -> "El invitado se apagó";
                            case "fault" -> cachedFaultDetail;
                            default -> cachedHandedOff ? "Invitado en ejecución" : "Arranque en ejecución";
                        };
                        status.setText(!active && !fault && !terminal ? "Máquina en pausa" : message);
                    } else {
                        String message = fault && !cachedFaultDetail.isEmpty()
                                ? cachedFaultDetail : liveStateLabel(liveProgress);
                        if (!TextUtils.equals(status.getText(), message)) status.setText(message);
                    }
                }
                updateBootProgress(diagnostic, boot);
            } catch (JSONException error) {
                if (liveProgress == null) stats.setText("Diagnóstico disponible para copiar.");
            }
        } else if (!session && liveProgress == null) {
            stats.setText("");
        }
        if (wasPending != pending || session != wasSession || running != wasRunning || terminal != wasTerminal ||
                fault != wasFault || wasEvidenceEmpty != lastJson.isEmpty()) updateControls();
        if (session && !wasSession) restoreGuestFocus();
        if ((session && !wasSession) || (fault && !wasFault)) showBootStatus();
        refreshRunNotice();
    }

    private static String faultDetail(JSONObject diagnostic) {
        JSONObject cpuFault = diagnostic.optJSONObject("cpu_fault");
        if (cpuFault != null) {
            String message = cpuFault.optString("message");
            if (!message.isEmpty()) return "CPU " + cpuFault.optInt("apic_id") + " · " + message;
        }
        JSONObject machine = diagnostic.optJSONObject("machine");
        String message = (machine == null ? diagnostic : machine).optString("message");
        return message.isEmpty() ? "Arranque detenido por un fallo" : message;
    }

    private void updateBootProgress(JSONObject diagnostic, JSONObject boot) {
        JSONObject machine = diagnostic.optJSONObject("machine");
        if (machine == null) machine = diagnostic;
        JSONObject uefi = diagnostic.optJSONObject("uefi_boot");
        JSONObject timing = diagnostic.optJSONObject("worker_timing");
        long steps = machine.optLong("instructions", -1);
        if (boot != null) steps = boot.optLong("session_steps", steps);
        long sampleUs = VmTelemetry.number(timing, "sample_elapsed_us");
        boolean executing = session && running && "running".equals(diagnostic.optString("status"));
        long rate = liveProgress == null ? -1 : liveProgress.stepsPerSecond();
        long motor = motorRate.sample(executing, steps, VmTelemetry.number(timing, "step_us"));
        cachedElapsedMs = diagnostic.optLong("elapsed_ms", -1);
        cachedSteps = steps;
        cachedBootPhase = VmTelemetry.bootPhase(diagnostic);
        if (session) {
            liveMetrics.signal(diagnostic, status.getText());
            telemetry.update(diagnostic, machine, modeName(machine.optString("cpu_mode")),
                    steps, rate, motor, executing, sampleUs);
            if (liveProgress != null) liveMetrics.progress(liveProgress, status.getText());
        }

        StringBuilder details = new StringBuilder();
        if (uefi != null) {
            details.append("\nISO leída por UEFI · ").append(VmTelemetry.storage(VmTelemetry.firmwareReadBytes(diagnostic)));
            JSONObject usb = diagnostic.optJSONObject("installer_media");
            JSONObject qssd = VmTelemetry.qssdController(diagnostic);
            if (usb != null) details.append("\nxHCI · ").append(usb.optBoolean("usb_configured")
                    ? "Unidad configurada" : "Pendiente del controlador invitado");
            if (qssd != null) details.append("\nQSSD ").append(VmTelemetry.qssdInterface(diagnostic))
                    .append(" · ").append(VmTelemetry.qssdControllerState(diagnostic));
            if (uefi.optBoolean("loader_returned"))
                details.append("\nEstado de salida EFI · ").append(uefi.optLong("loader_return_status"));
        }
        cachedBootDetails = details.toString();
        cachedRip = machine.optString("rip_hex");
        JSONObject ram = diagnostic.optJSONObject("ram_profile");
        cachedOverlayRam = "\nQRAM residente " + VmTelemetry.storage(VmTelemetry.residentWorkingSet(ram, null))
                + " · Virtual " + VmTelemetry.storage(VmTelemetry.number(ram, "populated_virtual_bytes"));
        JSONObject phone = diagnostic.optJSONObject("android_device");
        overlayDevice = "App " + ConsoleMetrics.kib(VmTelemetry.number(phone, "process_pss_kib"))
                + " PSS · Android " + VmTelemetry.storage(VmTelemetry.number(phone, "ram_used_bytes"));
        renderLiveProgress(SystemClock.elapsedRealtime());
    }

    /** Repaints cached text and a monotonic clock; never parses JSON or invents guest steps. */
    private void renderLiveProgress(long now) {
        long elapsed = liveProgress == null ? cachedElapsedMs : liveProgress.elapsedAt(now);
        long steps = liveProgress == null ? cachedSteps : liveProgress.sessionSteps();
        long rate = liveProgress == null || !running ? -1 : liveProgress.stepsPerSecond();
        String phase = cachedBootPhase.isEmpty() ? "Arranque de la máquina" : cachedBootPhase;
        StringBuilder text = new StringBuilder(phase)
                .append("\nTiempo real · ").append(VmTelemetry.duration(elapsed))
                .append("\nPasos del invitado · ").append(VmTelemetry.count(steps));
        if (rate >= 0) text.append(" · ").append(VmTelemetry.formatRate(rate)).append(" pasos/s");
        text.append(cachedBootDetails);
        if (fault && !cachedFaultDetail.isEmpty()) text.append("\nFallo · ").append(cachedFaultDetail);
        else if (session && cachedHandedOff && blankTextFrame) text.append("\nEsperando imagen del invitado");
        if (!cachedRip.isEmpty()) text.append("\nRIP · 0x").append(cachedRip);
        if (!TextUtils.equals(stats.getText(), text)) stats.setText(text);

        StringBuilder overlay = new StringBuilder(VmTelemetry.duration(elapsed)).append("  ·  ").append(phase);
        if (rate >= 0) overlay.append("  ·  ").append(VmTelemetry.formatRate(rate)).append(" pasos/s");
        overlay.append(cachedOverlayRam);
        overlayText = overlay.toString();
        refreshOverlay();
    }

    private void refreshOverlay() {
        if (console == null) return;
        int opacity = Math.max(20, Math.min(85, prefs.getInt("overlay_opacity", 48)));
        int mode = prefs.getInt("overlay_mode", 2);
        boolean show = mode != 0 && !overlayText.isEmpty() && (session || pending);
        String text = show ? overlayText : "";
        if (show && mode == 2) text += "\n" + overlayDevice;
        console.showMetrics(text, opacity);
    }

    private static String modeName(String mode) {
        return switch (mode) {
            case "real16" -> "real de 16 bits";
            case "protected16" -> "protegido de 16 bits";
            case "protected32" -> "protegido de 32 bits";
            case "compat16" -> "de compatibilidad de 16 bits";
            case "compat32" -> "de compatibilidad de 32 bits";
            case "long64" -> "de 64 bits";
            default -> mode.isEmpty() ? "sin datos" : mode;
        };
    }

    private void showBootStatus() {
        if(!status.isShown())return;
        status.post(() -> status.requestRectangleOnScreen(
                new Rect(0, 0, status.getWidth(), status.getHeight())));
    }

    @Override
    public boolean onFrame(VmWorker.Frame frame) {
        boolean blank = frame.text != null;
        if (frame.text != null) {
            for (int cell = 0; cell + 1 < frame.text.length; cell += 2) {
                int character = frame.text[cell] & 0xff;
                int attribute = frame.text[cell + 1] & 0xff;
                if ((attribute & 0x70) != 0 || (character != 0 && character != 32 && (attribute & 0x0f) != 0)) {
                    blank = false;
                    break;
                }
            }
        }
        blankTextFrame = blank;
        monitor.show(frame);
        if(page==PAGE_SETTINGS)updateDisplayValues();
        return true;
    }

    @Override
    public void onError(String message, boolean hasSession) {
        pending = false;
        if (checkingHardware) {
            checkingHardware = false;
            setHardwareResult("No se pudo comprobar el equipo virtual.\n" + message, ERROR);
            updateControls();
            return;
        }
        session = hasSession;
        running = false;
        fault = true;
        status.setTextColor(ERROR);
        status.setText("Máquina detenida");
        cachedFaultDetail = message;
        stats.setText("Último bloqueo: " + message);
        if (!session) {
            telemetry.clear();
            liveMetrics.clear();
            overlayText = "";
            refreshOverlay();
        }
        lastJson = "{\"schema\":\"reverse-windows-android-error-v1\",\"status\":\"fault\",\"message\":"
                + JSONObject.quote(message) + "}";
        updateControls();
        showBootStatus();
    }

    @Override
    public void onDiskCreated(VmWorker.DiskFormat format) {
        pending = false;
        status.setTextColor(TEXT);
        switch (format) {
            case DATA:
                status.setText("QSSD de datos listo");
                stats.setText("Inicializa el disco de datos como GPT en Windows.");
                break;
            case GPT_NTFS:
                status.setText("QSSD GPT + NTFS listo");
                stats.setText("Elige este disco en el instalador de Windows.");
                useBootDisk(ntfsDisk2Tb);
                return;
            case EMPTY:
                status.setText("QSSD listo");
                stats.setText("El disco virtual está vacío.");
                useBootDisk(disk2Tb);
                return;
        }
        clearHardwareResult();
        updateControls();
    }

    private void updateControls() {
        if (session && running && !fault && !terminal && prefs.getBoolean("keep_console_screen_on", true))
            getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else
            getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        liveMetrics.running(session&&running&&!fault&&!terminal);
        console.state(session||pending,fault,status.getText());
        boolean diskReady = disk.isFile();
        boolean dataDiskReady = dataDisk.isFile();
        media.setText(iso == null ? "Selecciona tu ISO o RISO local" : "USB 3.0 · " + isoName);
        boolean using2Tb = disk.equals(disk2Tb);
        boolean usingNtfs = disk.equals(ntfsDisk2Tb);
        VmBootOptions selection = bootOptions();
        String bus = selection.sataAhci() ? "SATA AHCI" : "NVMe";
        String bootStorage = "QSSD · " + (usingNtfs ? "2 TB lógicos · GPT + NTFS"
                : using2Tb ? "2 TB lógicos" : "disco existente");
        if (!diskReady) bootStorage += " · se crea al arrancar la ISO";
        storage.setText(dataDiskReady ? bootStorage + "\nQSSD de datos · 8 PiB lógicos" : bootStorage);
        boolean importing = worker != null && worker.secureBootImporting();
        boolean setup = worker != null && !session && !pending && !importing;
        setupPanel.setVisibility(session ? View.GONE : View.VISIBLE);
        if (ramProfile != null) {
            ramProfile.setText(primeRam ? "RAM virtual · 64 GiB" : "RAM virtual · Automática");
            ramProfile.setEnabled(setup);
        }
        if (ramRuleProfile != null) {
            boolean seeded = selection.ramRuleMode() == VmBootOptions.RAM_RULE_SEEDED;
            boolean ramSetup = canEditRamRuleProfile();
            ramRuleProfile.setText("RAM virtual · 64 GiB · " + (seeded ? "Generada por semilla" : "Compacta"));
            ramRuleProfile.setEnabled(ramSetup);
            ramRuleSeed.setText("Semilla · 0x" + VmBootOptions.formatRamSeed(selection.ramSeed())
                    + (seeded ? "" : " · guardada"));
            ramRuleSeed.setEnabled(ramSetup && seeded);
        }
        storageInterface.setText("Controlador del QSSD · " + bus);
        storageInterface.setEnabled(setup);
        secureBoot.setText(importing ? "Secure Boot · Validando perfil…"
                : selection.secureBootPolicy() ? "Secure Boot · Perfil seleccionado" : "Secure Boot · Arranque estándar");
        secureBoot.setEnabled(setup);
        rtcProfile.setText(selection.extendedRtc() ? "Reloj RTC · Ampliado experimental" : "Reloj RTC · Estándar");
        rtcProfile.setEnabled(setup);
        laplaceProfile.setText("Laplace · " + switch (selection.laplaceMode()) {
            case VmBootOptions.LAPLACE_OFF -> "Apagado";
            case VmBootOptions.LAPLACE_OBSERVE -> "Solo observa";
            default -> "Activo";
        });
        laplaceProfile.setEnabled(setup);
        quantumX86.setEnabled(setup);
        quantumX86.setChecked(selection.quantumX86());
        identityProfile.setText("Identidad · " + IDENTITY_SHORT[selection.processorIdentity()]);
        identityProfile.setEnabled(setup);
        NativeMachine.stateLevel = stateLevel();
        boolean guestRam4 = BuildConfig.QRAM_LAB && prefs.getBoolean(GUEST_RAM_DIAGNOSTIC_PREF, false);
        NativeMachine.guestRamDiagnosticGib = guestRam4 ? GUEST_RAM_DIAGNOSTIC_GIB : 0;
        if (guestRamDiagnostic != null) {
            guestRamDiagnostic.setText(guestRam4 ? "RAM del invitado · 4 GiB · diagnóstico" : "RAM del invitado · 64 GiB");
            guestRamDiagnostic.setEnabled(setup);
        }
        cryptoProbe.setEnabled(!session && !pending && !checkingCrypto);
        stateProfile.setText("Mundo X · " + STATE_SHORT[stateLevel()]);
        stateProfile.setEnabled(setup);
        bootDisk.setText("Arrancar QSSD por " + bus);
        cpuProfile.setText("Procesador · " + selection.cores() + " núcleos × 2 hilos");
        cpuProfile.setEnabled(setup);
        residentLimit.setText("Tope de QRAM residente · " + (selection.residentCeiling() == 0
                ? "Automático" : VmTelemetry.storage(selection.residentCeiling())));
        residentLimit.setEnabled(setup);
        backgroundMode.setText(prefs.getBoolean("continue_in_background", true)
                ? "Al salir · Continuar en segundo plano" : "Al salir · Pausar la máquina");
        displayAwake.setText(prefs.getBoolean("keep_console_screen_on", true)
                ? "Pantalla activa en consola · Sí" : "Pantalla activa en consola · No");
        overlayMode.setText("Medidor en pantalla · " + overlayLabel());
        refreshOverlay();
        selectIso.setEnabled(setup);
        ejectIso.setEnabled(setup && iso != null);
        selectBootDisk.setVisibility(previousDisk.isFile() || ntfsDisk2Tb.isFile() ? View.VISIBLE : View.GONE);
        selectBootDisk.setText(ntfsDisk2Tb.isFile() ? "Elegir disco de arranque"
                : using2Tb ? "Usar QSSD anterior" : "Usar QSSD de 2 TB");
        selectBootDisk.setEnabled(setup);
        createDisk.setVisibility(disk2Tb.exists() && ntfsDisk2Tb.exists() ? View.GONE : View.VISIBLE);
        createDisk.setEnabled(setup);
        createDataDisk.setVisibility(dataDiskReady ? View.GONE : View.VISIBLE);
        createDataDisk.setEnabled(setup);
        bootIso.setEnabled(setup && iso != null);
        bootDisk.setEnabled(setup && diskReady);
        biosTest.setEnabled(setup);
        hardwareCheck.setEnabled(setup);
        controls.setVisibility(session ? View.VISIBLE : View.GONE);
        pause.setText(running ? "Pausar" : "Reanudar");
        pause.setEnabled(session && !pending && !fault && !terminal);
        console.sessionActions(session && !pending && !fault && !terminal, running);
        stop.setEnabled(session && !pending);
        evidence.setVisibility(lastJson.isEmpty() && !session ? View.GONE : View.VISIBLE);
        evidence.setEnabled(!requestingDiagnostic);
    }

    private void showDiagnostic() {
        if (requestingDiagnostic) return;
        DiagnosticUiRequest request = beginDiagnosticRequest();
        if (request != null) prepareDiagnosticShare(request, lastJson, session);
    }

    private record DiagnosticUiRequest(long id, VmWorker owner, long sessionId,
                                       boolean hasSession, boolean pending) {}

    private long diagnosticSessionId() {
        return liveProgress == null ? -1 : liveProgress.sessionId();
    }

    private boolean diagnosticUiActive() {
        return bound && worker != null && !isFinishing() && !isDestroyed();
    }

    private DiagnosticUiRequest beginDiagnosticRequest() {
        if (!diagnosticUiActive()) return null;
        DiagnosticUiRequest request = new DiagnosticUiRequest(diagnosticRequestId + 1, worker,
                diagnosticSessionId(), session, pending);
        diagnosticRequestId = request.id();
        requestingDiagnostic = true;
        evidence.setText("Preparando diagnóstico…");
        evidence.setEnabled(false);
        return request;
    }

    private boolean sameDiagnosticSession(DiagnosticUiRequest request) {
        return request.owner() == worker && request.sessionId() == diagnosticSessionId()
                && request.hasSession() == session && request.pending() == pending;
    }

    private boolean finishDiagnosticRequest(DiagnosticUiRequest request) {
        if (request.id() != diagnosticRequestId || !requestingDiagnostic) return false;
        requestingDiagnostic = false;
        evidence.setText("Diagnóstico");
        if (!diagnosticUiActive()) return false;
        updateControls();
        if (sameDiagnosticSession(request)) return true;
        Toast.makeText(this, "La sesión cambió. Abre Diagnóstico de nuevo.", Toast.LENGTH_LONG).show();
        return false;
    }

    private void diagnosticRequestFailed(DiagnosticUiRequest request, String message) {
        if (finishDiagnosticRequest(request))
            Toast.makeText(this, message, Toast.LENGTH_LONG).show();
    }

    private void cancelDiagnosticUi() {
        ++diagnosticRequestId;
        requestingDiagnostic = false;
        if (evidence != null) evidence.setText("Diagnóstico");
        if (diagnosticDialog != null) {
            diagnosticDialog.dismiss();
            diagnosticDialog = null;
        }
    }

    private boolean reportMatchesCurrentSession(VmDiagnosticSummary.Prepared prepared) {
        return prepared.currentSession() && prepared.reportSessionStartedMs() > 0
                && liveProgress != null
                && prepared.reportSessionStartedMs() == liveProgress.sessionStartedWallMs();
    }

    private void prepareDiagnosticShare(DiagnosticUiRequest request, String fallbackJson, boolean preferCurrent) {
        try {
            request.owner().prepareDiagnosticShare(fallbackJson, preferCurrent, prepared -> {
                if (!finishDiagnosticRequest(request)) return;
                if (prepared == null || prepared.fullJson() == null || prepared.fullJson().isEmpty()) {
                    Toast.makeText(this, "No se pudo preparar el diagnóstico. Vuelve a intentarlo.",
                            Toast.LENGTH_LONG).show();
                    return;
                }
                if (prepared.currentSession() && !reportMatchesCurrentSession(prepared)) {
                    Toast.makeText(this, "La sesión cambió. Abre Diagnóstico de nuevo.", Toast.LENGTH_LONG).show();
                    return;
                }
                try {
                    showDiagnosticDialog(prepared, request);
                } catch (RuntimeException | OutOfMemoryError error) {
                    if (diagnosticDialog != null) {
                        diagnosticDialog.dismiss();
                        diagnosticDialog = null;
                    }
                    Toast.makeText(this, "No se pudo abrir el diagnóstico. Vuelve a intentarlo.",
                            Toast.LENGTH_LONG).show();
                }
            });
        } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
            diagnosticRequestFailed(request, "No se pudo preparar el diagnóstico. Vuelve a intentarlo.");
        }
    }

    private void showDiagnosticDialog(VmDiagnosticSummary.Prepared prepared, DiagnosticUiRequest request) {
        final boolean enableTiming = !prepared.timingEnabled();
        final boolean canChangeTiming = session && !pending && prepared.timingKnown()
                && reportMatchesCurrentSession(prepared);
        final boolean canCopyFull = VmDiagnosticSummary.copyable(prepared.fullJson());
        LinearLayout title = column();
        title.setPadding(dp(24), dp(20), dp(24), dp(8));
        add(title, label("Compartir diagnóstico", 20, TEXT), 0);
        add(title, label(prepared.description(), 13, MUTED), 8);
        add(title, label("Comparte el resumen por chat. El archivo conserva el diagnóstico completo.", 13, MUTED), 8);
        String timingState = prepared.timingKnown() ? (prepared.timingEnabled() ? "activos" : "apagados") : "sin dato";
        add(title, label("Cronómetros de lectura del respaldo: " + timingState
                + " en este diagnóstico. Medir añade coste y puede reducir la velocidad.", 13, MUTED), 8);
        String[] choices = new String[3 + (canCopyFull ? 1 : 0) + (canChangeTiming ? 1 : 0)];
        choices[0] = "Copiar resumen corto";
        choices[1] = "Guardar JSON completo";
        choices[2] = "Guardar TXT completo";
        final int copyFullChoice = canCopyFull ? 3 : -1;
        final int timingChoice = canChangeTiming ? choices.length - 1 : -1;
        if (canCopyFull) choices[copyFullChoice] = "Copiar JSON completo";
        if (canChangeTiming) choices[timingChoice] = enableTiming
                ? "Activar cronómetros de lectura del respaldo" : "Desactivar cronómetros de lectura del respaldo";
        if (diagnosticDialog != null) diagnosticDialog.dismiss();
        AlertDialog dialog = panelDialog()
                .setCustomTitle(title)
                .setItems(choices,
                        (selected, choice) -> {
                    if (!diagnosticUiActive() || request.id() != diagnosticRequestId) return;
                    if (!sameDiagnosticSession(request)
                            || prepared.currentSession() && !reportMatchesCurrentSession(prepared)) {
                        Toast.makeText(this, "La sesión cambió. Abre Diagnóstico de nuevo.", Toast.LENGTH_LONG).show();
                        return;
                    }
                    if (choice == 0) copyEvidence(prepared.shortJson(), true);
                    else if (choice < 3) saveEvidence(prepared.fullJson(), choice == 2);
                    else if (choice == copyFullChoice) copyEvidence(prepared.fullJson(), false);
                    else if (choice == timingChoice && reportMatchesCurrentSession(prepared))
                        changeRamTiming(enableTiming);
                })
                .setNegativeButton("Cerrar", null)
                .create();
        diagnosticDialog = dialog;
        dialog.setOnDismissListener(dismissed -> {
            if (diagnosticDialog == dialog) diagnosticDialog = null;
        });
        dialog.show();
    }

    private void changeRamTiming(boolean enabled) {
        if (worker == null || !session || pending || requestingDiagnostic) return;
        DiagnosticUiRequest request = beginDiagnosticRequest();
        if (request == null) return;
        try {
            request.owner().setBackingReadTiming(enabled, json -> {
                if (request.id() != diagnosticRequestId) return;
                if (!diagnosticUiActive() || !sameDiagnosticSession(request)) {
                    finishDiagnosticRequest(request);
                    return;
                }
                if (json.isEmpty()) {
                    diagnosticRequestFailed(request, "No se pudo cambiar la medición de RAM de esta sesión.");
                    return;
                }
                lastJson = json;
                prepareDiagnosticShare(request, json, true);
            });
        } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
            diagnosticRequestFailed(request, "No se pudo cambiar la medición de RAM de esta sesión.");
        }
    }

    private void copyEvidence(String json, boolean summary) {
        if (!VmDiagnosticSummary.copyable(json)) {
            Toast.makeText(this, "Este texto es demasiado grande para copiar. Guarda el archivo JSON completo.",
                    Toast.LENGTH_LONG).show();
            return;
        }
        try {
            ClipboardManager clipboard = getSystemService(ClipboardManager.class);
            if (clipboard == null) throw new IllegalStateException("Portapapeles no disponible");
            clipboard.setPrimaryClip(ClipData.newPlainText("Windows Reverse", json));
            Toast.makeText(this, summary ? "Resumen copiado" : "Diagnóstico completo copiado", Toast.LENGTH_SHORT).show();
        } catch (RuntimeException | OutOfMemoryError error) {
            Toast.makeText(this, "No se pudo copiar. El portapapeles puede conservar el texto anterior. Guarda el archivo JSON.",
                    Toast.LENGTH_LONG).show();
        }
    }

    private void saveEvidence(String json, boolean plainText) {
        if (requestingDiagnostic) return;
        DiagnosticUiRequest request = beginDiagnosticRequest();
        if (request == null) return;
        try {
            request.owner().prepareDiagnosticExport(json, prepared -> {
                if (!finishDiagnosticRequest(request)) return;
                if (prepared) launchDiagnosticPicker(plainText);
                else onDiagnosticExported(false);
            });
        } catch (RuntimeException | LinkageError | OutOfMemoryError error) {
            diagnosticRequestFailed(request, "No se pudo preparar el archivo de diagnóstico. Vuelve a intentarlo.");
        }
    }

    private void exportDiagnostic(Uri destination) {
        if (worker != null) worker.exportPreparedDiagnostic(destination);
        else pendingDiagnosticDestination = destination;
    }

    private void showKernelDebug() {
        if (worker == null || pending) return;
        if (!session) {
            final boolean armed = worker.kernelDebugArmed();
            panelDialog().setTitle("Depuración del kernel NT · COM1")
                    .setMessage(armed ? "COM1 está preparado para el próximo arranque. Conecta el PC por ADB y pulsa Reanudar."
                            : "El inspector local se abre con la máquina iniciada. Para depurar también con WinDbg en un PC, prepara COM1 antes del arranque. La máquina empezará en pausa para conectar el puente ADB. Windows necesita el transporte de depuración serie habilitado en su BCD.")
                    .setPositiveButton(armed ? "Desactivar" : "Activar próximo arranque", (d,w) -> {
                        if (worker != null && !session && !pending && worker.armKernelDebug(!armed))
                            Toast.makeText(this, armed ? "COM1 KD desactivado" : "COM1 preparado", Toast.LENGTH_SHORT).show();
                    }).setNegativeButton("Cerrar",null).show();
            return;
        }
        closeKernelPanel();
        kernelPanel = new KernelDebugPanel(this, worker);
        kernelPanel.show();
    }

    void kernelPanelClosed(KernelDebugPanel panel) {
        if (kernelPanel == panel) kernelPanel = null;
    }

    private void closeKernelPanel() {
        if (kernelPanel != null) kernelPanel.close();
        kernelPanel = null;
    }

    void pickKernelDestination(String token, boolean dump, int cpuId) {
        kdFileToken = token;
        kdPickerReturned = false;
        pendingKdDestination = null;
        Intent picker = new Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE);
        picker.setType(dump ? "application/octet-stream" : "application/json");
        picker.putExtra(Intent.EXTRA_TITLE, dump ? "reverse-windows-vcpu-" + cpuId + ".dmp"
                : "reverse-windows-kernel-snapshot.json");
        try {
            startActivityForResult(picker, KD_SNAPSHOT_PICKER);
        } catch (RuntimeException e) {
            kdPickerReturned = true;
            finishKernelPicker();
            Toast.makeText(this, "Android no pudo abrir el selector de archivos.", Toast.LENGTH_LONG).show();
        }
    }

    private void finishKernelPicker() {
        if (!kdPickerReturned || worker == null) return;
        if (kdFileToken != null) {
            if (pendingKdDestination != null) worker.exportKernelFile(kdFileToken, pendingKdDestination);
            else worker.discardKernelFile(kdFileToken);
        } else if (pendingKdDestination != null) onDiagnosticExported(false);
        kdPickerReturned = false;
        kdFileToken = null;
        pendingKdDestination = null;
    }

    private void launchDiagnosticPicker(boolean plainText) {
        diagnosticToExport = true;
        Intent picker = new Intent(Intent.ACTION_CREATE_DOCUMENT);
        picker.addCategory(Intent.CATEGORY_OPENABLE);
        picker.setType(plainText ? "text/plain" : "application/json");
        picker.putExtra(Intent.EXTRA_TITLE, plainText ? "reverse-windows-diagnostico.txt"
                : "reverse-windows-diagnostico.json");
        try {
            startActivityForResult(picker, DIAGNOSTIC_PICKER);
        } catch (RuntimeException error) {
            diagnosticToExport = false;
            Toast.makeText(this, "Android no pudo abrir el selector para guardar el archivo.",
                    Toast.LENGTH_LONG).show();
        }
    }

    @Override
    public void onSavedDiagnostic(String json) {
        if (json.isEmpty()) return;
        lastJson = json;
        updateControls();
    }

    @Override public void onPreviousRun(VmProgressJournal.Recovery recovery) {
        previousRunNotice = recovery.text();
        if (!session && !pending) lastJson = recovery.json();
        refreshRunNotice();
        updateControls();
    }

    private void refreshRunNotice() {
        if (console == null) return;
        String liveNotice = worker == null ? "" : worker.sessionNotice();
        String text = liveNotice.isEmpty() && !session && !pending ? previousRunNotice : liveNotice;
        console.showRunNotice(text);
        if (!TextUtils.equals(previousSession.getText(), text)) previousSession.setText(text);
        previousSession.setVisibility(text.isEmpty() ? View.GONE : View.VISIBLE);
    }

    @Override
    public void onDiagnosticExported(boolean saved) {
        Toast.makeText(this, saved ? "Diagnóstico guardado" : "No se pudo guardar el diagnóstico.",
                Toast.LENGTH_LONG).show();
    }

    @Override
    public void onSecureBootImported(String error) {
        Toast.makeText(this, error == null ? "Perfil de Secure Boot listo para el próximo arranque." : error,
                Toast.LENGTH_LONG).show();
        updateControls();
    }

    @Override
    protected void onSaveInstanceState(Bundle state) {
        super.onSaveInstanceState(state);
        state.putString("kdFileToken", kdFileToken);
        state.putBoolean("kdPickerReturned", kdPickerReturned);
        if (pendingKdDestination != null) state.putString("kdDestination", pendingKdDestination.toString());
        state.putBoolean("diagnosticToExport", diagnosticToExport);
        if (pendingSecureBootDocument != null)
            state.putString("pendingSecureBootDocument", pendingSecureBootDocument.toString());
    }

    private boolean canQueueGuestInput() {
        // The worker, which also handles foreground changes, owns the
        // running flag. The status broadcast can arrive after the first key.
        return page == PAGE_CONSOLE && worker != null && session && !pending && !fault && !terminal;
    }

    private void sendGuestKey(int ascii, int scan) {
        if (canQueueGuestInput()) {
            worker.key(ascii, scan, true);
            worker.key(ascii, scan, false);
        }
    }

    @Override
    public boolean onKey(KeyEvent event) {
        if (!canQueueGuestInput()) return false;
        if(event.getAction()==KeyEvent.ACTION_DOWN)liveMetrics.input();
        int ascii = GuestKeys.ascii(event);
        int scan = GuestKeys.scan(event.getKeyCode(), ascii);
        if (ascii == 0 && scan == 0) return false;
        if (event.getAction() == KeyEvent.ACTION_DOWN || event.getAction() == KeyEvent.ACTION_UP) {
            worker.key(ascii, scan, event.getAction() == KeyEvent.ACTION_DOWN);
            return true;
        }
        return false;
    }

    @Override
    public void onText(CharSequence text) {
        if (!canQueueGuestInput()) return;
        liveMetrics.input();
        for (int index = 0; index < Math.min(text.length(), 256); index++) {
            char key = text.charAt(index);
            int scan = GuestKeys.scanAscii(key);
            if (scan == 0) continue;
            boolean shift = GuestKeys.needsShift(key);
            if (shift) worker.key(0, 0x2a, true);
            sendGuestKey(key == '\n' ? 13 : key, scan);
            if (shift) worker.key(0, 0x2a, false);
        }
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        if (canForwardPhysicalInput() && hostInput.gamepadKey(event)) return true;
        if (monitor != null && monitor.hasFocus() && onKey(event)) return true;
        return super.dispatchKeyEvent(event);
    }

    @Override public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if (canForwardPhysicalInput() && (hostInput.joystick(event) ||
                ((overGuest(event) || hostInput.isMouseDragging()) && hostInput.mouse(event, false)))) return true;
        return super.dispatchGenericMotionEvent(event);
    }

    @Override public boolean dispatchTouchEvent(MotionEvent event) {
        if (canForwardPhysicalInput() && (overGuest(event) || hostInput.isMouseDragging()) &&
                hostInput.mouse(event, false)) return true;
        return super.dispatchTouchEvent(event);
    }

    private boolean overGuest(MotionEvent event) {
        if (console.overControl(event)) return false;
        monitor.getLocationOnScreen(videoLocation);
        float x = event.getRawX() - videoLocation[0], y = event.getRawY() - videoLocation[1];
        return x >= 0 && y >= 0 && x < monitor.getWidth() && y < monitor.getHeight();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) restoreGuestFocus();
        else if (console != null) {
            console.release();
            releasePhysicalInput();
        }
    }

    private void restoreGuestFocus() {
        if (monitor != null && monitor.isShown() && canQueueGuestInput()) monitor.requestFocus();
    }

    @Override
    protected void onStart() {
        super.onStart();
        pending = true;
        updateControls();
        bound = bindService(new Intent(this, VmService.class), connection, BIND_AUTO_CREATE);
        if (inputDevices != null) inputDevices.registerInputDeviceListener(hostInput, null);
        liveMetrics.start();
        status.post(runStatus);
    }

    @Override
    protected void onStop() {
        closeKernelPanel();
        cancelDiagnosticUi();
        status.removeCallbacks(runStatus);
        monitor.hideKeyboard();
        console.release();
        releasePhysicalInput();
        liveMetrics.stop();
        if (inputDevices != null) inputDevices.unregisterInputDeviceListener(hostInput);
        if (vm != null) vm.detach(this);
        if (bound) unbindService(connection);
        bound = false;
        vm = null;
        worker = null;
        super.onStop();
    }

    private LinearLayout card(LinearLayout parent, int spacing) {
        LinearLayout card = column();
        card.setPadding(dp(12), dp(12), dp(12), dp(12));
        card.setBackground(panel(PANEL, 15, BORDER));
        add(parent, card, spacing);
        return card;
    }

    void panelLabel(TextView label) {
        label.setPadding(dp(8), dp(4), dp(8), dp(4));
        label.setBackground(panel(PANEL, 6, BORDER));
    }

    AlertDialog.Builder panelDialog() {
        return new AlertDialog.Builder(this, R.style.ConsolePanelDialog);
    }

    LinearLayout column() {
        LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);
        return layout;
    }

    LinearLayout row(LinearLayout parent) {
        LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.HORIZONTAL);
        parent.addView(layout, new LinearLayout.LayoutParams(-1, -2));
        return layout;
    }

    TextView label(String value, int size, int color) {
        TextView view = new TextView(this);
        view.setText(value);
        view.setTextSize(size);
        view.setTextColor(color);
        return view;
    }

    Button action(String value, boolean primary, Runnable onClick) {
        Button button = new Button(this);
        button.setAllCaps(false);
        button.setText(value);
        button.setTextSize(13);
        button.setTypeface(Typeface.DEFAULT_BOLD);
        button.setGravity(Gravity.CENTER);
        button.setMinHeight(dp(47));
        button.setMinimumHeight(dp(47));
        button.setMinWidth(0);
        button.setMinimumWidth(0);
        button.setPadding(dp(8), dp(5), dp(8), dp(5));
        button.setStateListAnimator(null);
        int enabled = primary ? 0xff092019 : TEXT;
        int disabled = primary ? 0xff798986 : 0xff7e8ea2;
        button.setTextColor(new ColorStateList(
                new int[][]{{-android.R.attr.state_enabled}, {}}, new int[]{disabled, enabled}));
        int background = primary ? 0xd9baf6e5 : 0x7043545c;
        android.graphics.drawable.StateListDrawable fills = new android.graphics.drawable.StateListDrawable();
        fills.addState(new int[]{-android.R.attr.state_enabled}, panel(0x531f2c31, 9, BORDER));
        fills.addState(new int[]{android.R.attr.state_selected}, panel(0x468be2c6, 9, 0x88baf6e5));
        fills.addState(new int[]{}, panel(background, 9, primary ? ACCENT : BORDER));
        button.setBackground(new RippleDrawable(ColorStateList.valueOf(0x33baf6e5), fills, null));
        button.setOnClickListener(v -> onClick.run());
        return button;
    }

    GradientDrawable panel(int color, int radius, int border) {
        GradientDrawable background = new GradientDrawable();
        background.setColor(color);
        background.setCornerRadius(dp(radius));
        background.setStroke(dp(1), border);
        return background;
    }

    private void pair(LinearLayout row, Button left, Button right) {
        weighted(row, left, 0);
        weighted(row, right, 7);
    }

    void weighted(LinearLayout row, View view, int spacing) {
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(0, -2, 1);
        params.leftMargin = dp(spacing);
        row.addView(view, params);
    }

    void add(LinearLayout parent, View view, int spacing) {
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(-1, -2);
        params.topMargin = dp(spacing);
        parent.addView(view, params);
    }

    int dp(int amount) {
        return Math.round(getResources().getDisplayMetrics().density * amount);
    }
}
