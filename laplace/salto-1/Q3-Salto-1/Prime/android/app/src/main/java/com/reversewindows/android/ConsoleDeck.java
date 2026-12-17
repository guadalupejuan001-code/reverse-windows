package com.reversewindows.android;

import android.view.Gravity;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.HorizontalScrollView;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

/** The guest keeps the available canvas as touch controls open and close. */
final class ConsoleDeck extends LinearLayout {
    interface Input extends RgbKeyboard.Output { void pointer(int dx, int dy, int buttons); }

    final RgbKeyboard keyboard;
    private final MainActivity activity;
    private final Input input;
    private final GuestMonitor screen;
    private final FrameLayout idle;
    private final TextView caption;
    private final TextView runNotice;
    private final TextView measurements;
    private final Pad pad;
    private final Button keyboardToggle, pointerToggle, shortcutToggle, faultButton;
    private final Button leftClick, rightClick;
    private final Button pauseSession, captureMouse, backgroundSession, revealRail, zoomChip;
    private final HorizontalScrollView shortcuts;
    private boolean wasLive;
    private final ScrollView railScroll;
    private final int[] controlLocation = new int[2];
    private int mask;
    private float sensitivity;

    ConsoleDeck(MainActivity activity, GuestMonitor screen, Input input, RgbKeyboard.Mode mode,
                int light, float sensitivity, Runnable settings, Runnable metrics, Runnable more,
                Runnable log, Runnable guestControls) {
        super(activity);
        this.activity = activity;
        this.screen = screen;
        this.input = input;
        this.sensitivity = sensitivity;
        setId(R.id.vm_console);
        setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_YES);
        setOrientation(HORIZONTAL);
        setMotionEventSplittingEnabled(true);
        setBackgroundColor(0xff080b10);

        LinearLayout stage = new LinearLayout(activity);
        stage.setOrientation(VERTICAL);
        stage.setMotionEventSplittingEnabled(true);
        addView(stage, new LayoutParams(0, -1, 1));

        FrameLayout display = new FrameLayout(activity);
        display.setId(R.id.vm_display);
        display.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_YES);
        stage.addView(display, new LayoutParams(-1, 0, 1));
        display.addView(screen, new FrameLayout.LayoutParams(-1, -1));

        idle = new FrameLayout(activity);
        display.addView(idle, new FrameLayout.LayoutParams(-1, -1));
        ImageView art = new ImageView(activity);
        art.setScaleType(ImageView.ScaleType.CENTER_CROP);
        art.setImageResource(R.drawable.console_idle);
        art.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
        idle.addView(art, new FrameLayout.LayoutParams(-1, -1));
        caption = activity.label("Máquina apagada", 12, 0xffe2f6f0);
        caption.setBackground(activity.panel(0xbb0c2024, 5, 0x55398d81));
        caption.setPadding(activity.dp(9), activity.dp(4), activity.dp(9), activity.dp(4));
        FrameLayout.LayoutParams captionBounds = new FrameLayout.LayoutParams(-2, -2, Gravity.BOTTOM | Gravity.START);
        captionBounds.setMarginStart(activity.dp(8));
        captionBounds.bottomMargin = activity.dp(7);
        idle.addView(caption, captionBounds);
        Button boot = activity.action("Configurar arranque", true, settings);
        FrameLayout.LayoutParams bootBounds = new FrameLayout.LayoutParams(-2, -2, Gravity.BOTTOM | Gravity.END);
        bootBounds.setMarginEnd(activity.dp(9));
        bootBounds.bottomMargin = activity.dp(7);
        idle.addView(boot, bootBounds);

        pad = new Pad(activity);
        display.addView(pad, new FrameLayout.LayoutParams(-1, -1));
        revealRail = activity.action("Controles", false, () -> leaveFullScreen());
        FrameLayout.LayoutParams reveal = new FrameLayout.LayoutParams(-2, -2, Gravity.TOP | Gravity.END);
        reveal.topMargin = activity.dp(6);
        reveal.setMarginEnd(activity.dp(6));
        display.addView(revealRail, reveal);
        revealRail.setVisibility(GONE);
        runNotice = activity.label("", 12, MainActivity.TEXT);
        runNotice.setMaxLines(3);
        runNotice.setPadding(activity.dp(10), activity.dp(6), activity.dp(10), activity.dp(6));
        runNotice.setBackground(activity.panel(0xe8182830, 6, MainActivity.BORDER));
        runNotice.setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_POLITE);
        FrameLayout.LayoutParams noticeBounds = new FrameLayout.LayoutParams(-2, -2, Gravity.TOP | Gravity.START);
        noticeBounds.setMarginStart(activity.dp(8));
        noticeBounds.topMargin = activity.dp(7);
        display.addView(runNotice, noticeBounds);
        runNotice.setVisibility(GONE);
        zoomChip = activity.action("", false, () -> {
            screen.resetZoom();
            refreshZoom();
        });
        zoomChip.setTextSize(11);
        zoomChip.setMinHeight(activity.dp(34));
        zoomChip.setMinimumHeight(activity.dp(34));
        zoomChip.setContentDescription("Quitar el zoom");
        FrameLayout.LayoutParams zoomBounds = new FrameLayout.LayoutParams(-2, -2, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        zoomBounds.topMargin = activity.dp(6);
        display.addView(zoomChip, zoomBounds);
        zoomChip.setVisibility(GONE);
        shortcuts = buildShortcuts(activity);
        FrameLayout.LayoutParams shortcutBounds = new FrameLayout.LayoutParams(-1, -2, Gravity.TOP);
        shortcutBounds.topMargin = activity.dp(4);
        display.addView(shortcuts, shortcutBounds);
        shortcuts.setVisibility(GONE);
        measurements = activity.label("", 11, MainActivity.TEXT);
        measurements.setMaxLines(3);
        measurements.setPadding(activity.dp(8), activity.dp(5), activity.dp(8), activity.dp(5));
        measurements.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
        FrameLayout.LayoutParams meterBounds = new FrameLayout.LayoutParams(-2, -2, Gravity.BOTTOM | Gravity.START);
        meterBounds.setMarginStart(activity.dp(7));
        meterBounds.bottomMargin = activity.dp(7);
        display.addView(measurements, meterBounds);
        measurements.setVisibility(GONE);
        keyboard = new RgbKeyboard(activity, input, mode, light);
        keyboard.setId(R.id.vm_keyboard);
        keyboard.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_YES);
        display.addView(keyboard, new FrameLayout.LayoutParams(-1, 0, Gravity.BOTTOM));

        railScroll = new ScrollView(activity);
        railScroll.setFillViewport(true);
        railScroll.setVerticalScrollBarEnabled(false);
        railScroll.setBackgroundColor(0xff142129);
        addView(railScroll, new LayoutParams(railWidth(), -1));
        LinearLayout rail = new LinearLayout(activity);
        rail.setOrientation(VERTICAL);
        rail.setGravity(Gravity.CENTER);
        rail.setPadding(activity.dp(3), 0, activity.dp(3), 0);
        rail.setMotionEventSplittingEnabled(true);
        railScroll.addView(rail);

        Button configuration = railButton(rail, "⚙", "Ajustes", View.generateViewId());
        configuration.setOnClickListener(v -> settings.run());
        faultButton = railButton(rail, "⚠", "Ver fallo", R.id.vm_console_fault);
        faultButton.setTextColor(MainActivity.ERROR);
        faultButton.setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_POLITE);
        faultButton.setOnClickListener(v -> log.run());
        faultButton.setVisibility(GONE);
        pointerToggle = railButton(rail, "☝", "Ratón", R.id.vm_toggle_pointer);
        pointerToggle.setOnClickListener(v -> {
            guestControls.run();
            setPointerVisible(pad.getVisibility() != VISIBLE);
        });
        leftClick = mouseButton(rail, "◧", "Izq.", "Clic izquierdo", R.id.vm_left_click, 1);
        rightClick = mouseButton(rail, "◨", "Der.", "Clic derecho", R.id.vm_right_click, 2);
        keyboardToggle = railButton(rail, "⌨", "Teclado", R.id.vm_toggle_keyboard);
        keyboardToggle.setOnClickListener(v -> {
            guestControls.run();
            setKeyboardVisible(keyboard.getVisibility() != VISIBLE);
        });
        shortcutToggle = railButton(rail, "⊞", "Atajos", View.generateViewId());
        shortcutToggle.setContentDescription("Atajos de Windows");
        shortcutToggle.setOnClickListener(v -> {
            guestControls.run();
            setShortcutsVisible(shortcuts.getVisibility() != VISIBLE);
        });
        Button full = railButton(rail, "⛶", "Completa", View.generateViewId());
        full.setContentDescription("Pantalla completa");
        full.setOnClickListener(v -> enterFullScreen());
        pauseSession = railButton(rail, "⏸", "Pausa", View.generateViewId());
        captureMouse = railButton(rail, "◎", "Capturar", View.generateViewId());
        backgroundSession = railButton(rail, "⇩", "Fondo", View.generateViewId());
        Button viewMetrics = railButton(rail, "▤", "Métricas", View.generateViewId());
        viewMetrics.setOnClickListener(v -> metrics.run());
        Button menu = railButton(rail, "⋯", "Más", R.id.vm_console_menu);
        menu.setContentDescription("Menú de la consola");
        menu.setOnClickListener(v -> more.run());
        setKeyboardVisible(false);
        setPointerVisible(false);
    }

    void setSessionActions(Runnable pause, Runnable background, Runnable capture) {
        backgroundSession.setOnClickListener(v -> background.run());
        pauseSession.setOnClickListener(v -> pause.run());
        captureMouse.setOnClickListener(v -> capture.run());
        captureMouse.setContentDescription("Capturar ratón físico; pulsa Atrás para soltarlo");
    }

    int railWidth() { return activity.dp(78); }

    void enterFullScreen() {
        setKeyboardVisible(false);
        setShortcutsVisible(false);
        railScroll.setVisibility(GONE);
        revealRail.setVisibility(VISIBLE);
    }

    boolean leaveFullScreen() {
        if (railScroll.getVisibility() == VISIBLE) return false;
        revealRail.setVisibility(GONE);
        railScroll.setVisibility(VISIBLE);
        return true;
    }

    boolean overControl(MotionEvent event) {
        return overControl(revealRail, event) || overControl(keyboard, event) ||
                overControl(shortcuts, event) || overControl(zoomChip, event);
    }

    private boolean overControl(View control, MotionEvent event) {
        if (control.getVisibility() != VISIBLE) return false;
        control.getLocationOnScreen(controlLocation);
        float x = event.getRawX() - controlLocation[0], y = event.getRawY() - controlLocation[1];
        return x >= 0 && y >= 0 && x < control.getWidth() && y < control.getHeight();
    }

    void sessionActions(boolean ready, boolean running) {
        pauseSession.setEnabled(ready);
        pauseSession.setText(running ? "⏸\nPausa" : "▶\nSeguir");
        pauseSession.setContentDescription(running ? "Pausa" : "Seguir");
        captureMouse.setEnabled(ready && running);
    }

    void showRunNotice(String text) {
        if (!android.text.TextUtils.equals(runNotice.getText(), text)) runNotice.setText(text);
        int visibility = text.isEmpty() ? GONE : VISIBLE;
        if (runNotice.getVisibility() != visibility) runNotice.setVisibility(visibility);
    }

    void showMetrics(String text, int opacity) {
        if (!android.text.TextUtils.equals(measurements.getText(), text)) measurements.setText(text);
        int visibility = text.isEmpty() ? GONE : VISIBLE;
        if (measurements.getVisibility() != visibility) measurements.setVisibility(visibility);
        if (text.isEmpty()) return;
        int color = (opacity * 255 / 100 << 24) | 0x08161e;
        if (!(measurements.getTag() instanceof Integer before) || before != color) {
            measurements.setBackground(activity.panel(color, 6, 0x55588785));
            measurements.setTag(color);
        }
    }

    private Button railButton(LinearLayout rail, String icon, String label, int id) {
        Button button = activity.action(icon + "\n" + label, false, () -> {});
        button.setId(id);
        button.setTextSize(10);
        button.setLineSpacing(0, 0.92f);
        button.setPadding(0, 0, 0, 0);
        button.setContentDescription(label);
        LayoutParams bounds = new LayoutParams(-1, activity.dp(50));
        bounds.topMargin = bounds.bottomMargin = activity.dp(2);
        rail.addView(button, bounds);
        return button;
    }

    // One tap sends a whole Windows chord: every key down in order, then up
    // in reverse, like fingers on a real keyboard.
    private static final Object[][] SHORTCUTS = {
            {"⊞ Inicio", new int[]{0xe05b}},
            {"Ctrl+Alt+Supr", new int[]{0x1d, 0x38, 0xe053}},
            {"Alt+Tab", new int[]{0x38, 0x0f}},
            {"Alt+F4", new int[]{0x38, 0x3e}},
            {"⇧F10 · Consola", new int[]{0x2a, 0x44}},
            {"⊞+R Ejecutar", new int[]{0xe05b, 0x13}},
            {"⊞+E Archivos", new int[]{0xe05b, 0x12}},
            {"⊞+D Escritorio", new int[]{0xe05b, 0x20}},
            {"Esc", new int[]{0x01}},
            {"Tab", new int[]{0x0f}},
            {"⇧Tab", new int[]{0x2a, 0x0f}},
            {"Espacio", new int[]{0x39}},
            {"Enter", new int[]{0x1c}},
            {"↑", new int[]{0xe048}},
            {"↓", new int[]{0xe050}},
            {"←", new int[]{0xe04b}},
            {"→", new int[]{0xe04d}},
            {"⌫", new int[]{0x0e}},
            {"Supr", new int[]{0xe053}},
            {"F2", new int[]{0x3c}},
            {"F5", new int[]{0x3f}},
            {"F8", new int[]{0x42}},
            {"F12", new int[]{0x58}},
    };

    private static int asciiFor(int scan) {
        return switch (scan) {
            case 0x01 -> 27;
            case 0x0e -> 8;
            case 0x0f -> 9;
            case 0x1c -> 13;
            case 0x39 -> ' ';
            default -> 0;
        };
    }

    private HorizontalScrollView buildShortcuts(MainActivity activity) {
        HorizontalScrollView scroll = new HorizontalScrollView(activity);
        scroll.setHorizontalScrollBarEnabled(false);
        scroll.setBackground(activity.panel(0xe0101c22, 10, MainActivity.BORDER));
        scroll.setContentDescription("Atajos de Windows");
        LinearLayout strip = new LinearLayout(activity);
        strip.setOrientation(HORIZONTAL);
        strip.setPadding(activity.dp(4), activity.dp(4), activity.dp(4), activity.dp(4));
        scroll.addView(strip);
        for (Object[] shortcut : SHORTCUTS) {
            String name = (String) shortcut[0];
            int[] chord = (int[]) shortcut[1];
            boolean single = chord.length == 1;
            Button key = activity.action(name, false, () -> {});
            key.setTextSize(12);
            key.setMinHeight(activity.dp(40));
            key.setMinimumHeight(activity.dp(40));
            key.setPadding(activity.dp(12), 0, activity.dp(12), 0);
            if (single) {
                // Single keys repeat while held, like the arrows of a keyboard.
                Runnable[] repeat = new Runnable[1];
                repeat[0] = () -> {
                    input.key(asciiFor(chord[0]), chord[0], true);
                    key.postDelayed(repeat[0], 70);
                };
                key.setOnTouchListener((v, event) -> {
                    switch (event.getActionMasked()) {
                        case MotionEvent.ACTION_DOWN -> {
                            key.setPressed(true);
                            input.key(asciiFor(chord[0]), chord[0], true);
                            key.postDelayed(repeat[0], 420);
                        }
                        case MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                            key.removeCallbacks(repeat[0]);
                            key.setPressed(false);
                            input.key(asciiFor(chord[0]), chord[0], false);
                        }
                    }
                    return true;
                });
            } else {
                key.setOnClickListener(v -> {
                    for (int scan : chord) input.key(asciiFor(scan), scan, true);
                    for (int i = chord.length - 1; i >= 0; --i) input.key(asciiFor(chord[i]), chord[i], false);
                });
            }
            LinearLayout.LayoutParams bounds = new LinearLayout.LayoutParams(-2, -2);
            bounds.setMarginEnd(activity.dp(4));
            strip.addView(key, bounds);
        }
        return scroll;
    }

    private void setShortcutsVisible(boolean visible) {
        shortcuts.setVisibility(visible ? VISIBLE : GONE);
        shortcutToggle.setSelected(visible);
    }

    private void refreshZoom() {
        float zoom = screen.zoom();
        boolean zoomed = zoom > 1.01f && shortcuts.getVisibility() != VISIBLE;
        if (zoomed) zoomChip.setText(String.format(java.util.Locale.getDefault(), "Zoom ×%.1f · tocar para 1:1", zoom));
        zoomChip.setVisibility(zoomed ? VISIBLE : GONE);
    }

    private Button mouseButton(LinearLayout rail, String icon, String label, String description, int id, int bit) {
        Button button = railButton(rail, icon, label, id);
        button.setContentDescription(description);
        button.setOnClickListener(v -> { setButton(bit, true); setButton(bit, false); });
        button.setOnTouchListener((v, event) -> {
            switch (event.getActionMasked()) {
                case MotionEvent.ACTION_DOWN -> { button.setPressed(true); setButton(bit, true); }
                case MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> { button.setPressed(false); setButton(bit, false); }
            }
            return true;
        });
        return button;
    }

    @Override protected void onMeasure(int widthSpec, int heightSpec) {
        int available = MeasureSpec.getSize(heightSpec);
        keyboard.getLayoutParams().height = Math.min(available / 3, activity.dp(192));
        super.onMeasure(widthSpec, heightSpec);
    }

    void sensitivity(float value) { sensitivity = value; }

    void state(boolean live, boolean fault, CharSequence description) {
        // Installing Windows needs the mouse from the first screen: the
        // touchpad opens by itself when the guest comes alive.
        if (live && !wasLive) setPointerVisible(true);
        if (!live && wasLive) { screen.resetZoom(); refreshZoom(); }
        wasLive = live;
        screen.setVisibility(live ? VISIBLE : GONE);
        idle.setVisibility(live ? GONE : VISIBLE);
        if (!live) caption.setText(description);
        faultButton.setVisibility(fault ? VISIBLE : GONE);
    }

    private void setKeyboardVisible(boolean visible) {
        if (visible) screen.hideKeyboard();
        else keyboard.release();
        keyboard.setVisibility(visible ? VISIBLE : GONE);
        keyboardToggle.setSelected(visible);
        keyboardToggle.setContentDescription(visible ? "Ocultar teclado" : "Mostrar teclado");
    }

    private void setPointerVisible(boolean visible) {
        if (!visible) releasePointer();
        int visibility = visible ? VISIBLE : GONE;
        pad.setVisibility(visibility);
        leftClick.setVisibility(visibility);
        rightClick.setVisibility(visibility);
        pointerToggle.setSelected(visible);
        pointerToggle.setContentDescription(visible ? "Desactivar ratón" : "Activar ratón");
    }

    boolean dismissInputs() {
        boolean open = keyboard.getVisibility() == VISIBLE || pad.getVisibility() == VISIBLE ||
                shortcuts.getVisibility() == VISIBLE;
        if (open) {
            setKeyboardVisible(false);
            setPointerVisible(false);
            setShortcutsVisible(false);
        }
        return open;
    }

    private void setButton(int bit, boolean pressed) {
        pad.flush();
        if (pressed) pad.tapCandidate = false;
        int next = pressed ? mask | bit : mask & ~bit;
        if (next != mask) {
            mask = next;
            input.pointer(0, 0, mask);
        }
    }

    private void releasePointer() {
        pad.finishGesture();
        if (mask != 0) {
            mask = 0;
            input.pointer(0, 0, 0);
        }
        leftClick.setPressed(false);
        rightClick.setPressed(false);
    }

    void release() {
        keyboard.release();
        releasePointer();
    }

    /**
     * Touchpad over the guest screen.
     *  one finger      move the pointer; tap = left click
     *  hold, then move drag with the left button held (select, move windows)
     *  two-finger tap  right click
     *  pinch           zoom the guest screen up to 4×
     *  two-finger drag pan the zoomed screen
     */
    private final class Pad extends View {
        private static final int HOLD_MS = 450;
        private static final int TWO_TAP_MS = 280;
        private final int slop;
        private final Runnable sendMotion = this::flush;
        private final Runnable beginDrag = this::beginDrag;
        private int finger = -1;
        private float startX, startY, lastX, lastY, dx, dy;
        private boolean tapCandidate, dragging, twoFinger, twoMoved;
        private float span, midX, midY, twoStartSpan, twoStartX, twoStartY;
        private long twoDownAt;

        Pad(MainActivity activity) {
            super(activity);
            slop = ViewConfiguration.get(activity).getScaledTouchSlop();
            setId(R.id.vm_touchpad);
            setContentDescription("Panel táctil del invitado");
            setClickable(true);
            setHapticFeedbackEnabled(true);
        }

        void flush() {
            removeCallbacks(sendMotion);
            int x = (int)dx, y = (int)dy;
            dx -= x;
            dy -= y;
            if (x != 0 || y != 0) input.pointer(x, -y, mask);
        }

        void finishGesture() {
            removeCallbacks(beginDrag);
            flush();
            if (dragging) {
                dragging = false;
                setButton(1, false);
            }
            finger = -1;
            tapCandidate = twoFinger = twoMoved = false;
            dx = dy = 0;
        }

        private void beginDrag() {
            if (finger < 0 || twoFinger || !tapCandidate || mask != 0) return;
            tapCandidate = false;
            dragging = true;
            performHapticFeedback(HapticFeedbackConstants.LONG_PRESS);
            setButton(1, true);
        }

        private float spanOf(MotionEvent event) {
            float x = event.getX(0) - event.getX(1), y = event.getY(0) - event.getY(1);
            return (float) Math.hypot(x, y);
        }

        @Override public boolean onTouchEvent(MotionEvent event) {
            int action = event.getActionMasked();
            if (action == MotionEvent.ACTION_DOWN) {
                finger = event.getPointerId(0);
                startX = lastX = event.getX();
                startY = lastY = event.getY();
                tapCandidate = mask == 0;
                dragging = twoFinger = twoMoved = false;
                postDelayed(beginDrag, HOLD_MS);
                return true;
            }
            if (action == MotionEvent.ACTION_CANCEL) { finishGesture(); return true; }
            if (action == MotionEvent.ACTION_POINTER_DOWN) {
                removeCallbacks(beginDrag);
                tapCandidate = false;
                if (!dragging && !twoFinger && event.getPointerCount() == 2) {
                    flush();
                    twoFinger = true;
                    twoMoved = false;
                    twoDownAt = event.getEventTime();
                    span = twoStartSpan = spanOf(event);
                    midX = twoStartX = (event.getX(0) + event.getX(1)) / 2;
                    midY = twoStartY = (event.getY(0) + event.getY(1)) / 2;
                }
                return true;
            }
            if (twoFinger) {
                if (action == MotionEvent.ACTION_MOVE && event.getPointerCount() >= 2) {
                    float nextSpan = spanOf(event);
                    float x = (event.getX(0) + event.getX(1)) / 2, y = (event.getY(0) + event.getY(1)) / 2;
                    if (!twoMoved && (Math.abs(nextSpan - twoStartSpan) > slop * 2 ||
                            Math.hypot(x - twoStartX, y - twoStartY) > slop * 2)) twoMoved = true;
                    if (twoMoved) {
                        if (span > 0) screen.zoomBy(nextSpan / span, x, y);
                        screen.panBy(x - midX, y - midY);
                        refreshZoom();
                    }
                    span = nextSpan;
                    midX = x;
                    midY = y;
                } else if (action == MotionEvent.ACTION_POINTER_UP && event.getPointerCount() == 2) {
                    if (!twoMoved && event.getEventTime() - twoDownAt <= TWO_TAP_MS && mask == 0) {
                        setButton(2, true);
                        setButton(2, false);
                    }
                    twoMoved = true; // the finger left behind does not move the pointer
                } else if (action == MotionEvent.ACTION_UP) {
                    finishGesture();
                }
                return true;
            }
            int index = event.findPointerIndex(finger);
            if (index < 0) return true;
            if (action == MotionEvent.ACTION_POINTER_UP && event.getActionIndex() != index) return true;
            if (action == MotionEvent.ACTION_MOVE || action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP) {
                float x = event.getX(index), y = event.getY(index);
                if (Math.abs(x - startX) > slop || Math.abs(y - startY) > slop) {
                    tapCandidate = false;
                    removeCallbacks(beginDrag);
                }
                // Zoomed in, the same finger travel moves the pointer less.
                float gain = sensitivity / getResources().getDisplayMetrics().density / screen.zoom();
                dx += (x - lastX) * gain;
                dy += (y - lastY) * gain;
                lastX = x;
                lastY = y;
                if (action == MotionEvent.ACTION_MOVE) {
                    removeCallbacks(sendMotion);
                    postOnAnimation(sendMotion);
                } else {
                    boolean click = tapCandidate && action == MotionEvent.ACTION_UP;
                    finishGesture();
                    if (click) performClick();
                }
            }
            return true;
        }

        @Override public boolean performClick() {
            super.performClick();
            if (mask == 0) { setButton(1, true); setButton(1, false); }
            return true;
        }
    }
}
