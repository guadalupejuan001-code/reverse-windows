package com.reversewindows.android;

import android.app.Activity;
import android.app.Instrumentation;
import android.content.Intent;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.os.Bundle;
import android.os.SystemClock;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.FrameLayout;

import org.json.JSONObject;

import java.util.Arrays;
import java.util.concurrent.atomic.AtomicInteger;

/** Checks the displayed pixels after a full packet and a one-stripe update on the Android test device. */
public final class VbeRenderTest extends Instrumentation {
    private static final int WIDTH = 48, HEIGHT = 67, STRIPE = 32;
    private final VbePresentationStats stats = new VbePresentationStats();
    private final AtomicInteger presented = new AtomicInteger();
    private GuestMonitor monitor;

    @Override public void onCreate(Bundle args) {
        super.onCreate(args);
        start();
    }

    @Override public void onStart() {
        Bundle result = new Bundle();
        try {
            MainActivity activity = (MainActivity) startActivitySync(new Intent(getTargetContext(), MainActivity.class)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
            verifyConsolePanels(activity);
            runOnMainSync(() -> {
                monitor = new GuestMonitor(activity, new GuestMonitor.Input() {
                    public boolean onKey(KeyEvent key) { return false; }
                    public void onText(CharSequence text) {}
                    public void onPresented() { presented.incrementAndGet(); }
                }, stats);
                activity.setContentView(monitor, new FrameLayout.LayoutParams(WIDTH, HEIGHT, Gravity.CENTER));
                monitor.show(packet(0, 0, WIDTH, HEIGHT, Color.RED));
            });
            awaitPicture(false, 1);
            long first = new JSONObject(stats.json()).getLong("stripe_recordings");
            if (first != 3) throw new AssertionError("Expected three initial stripe recordings: " + stats.json());

            runOnMainSync(() -> monitor.show(packet(4, STRIPE + 1, 8, 5, Color.BLUE)));
            awaitPicture(true, 2);
            JSONObject after = new JSONObject(stats.json());
            if (!"render_nodes".equals(after.getString("last_backend")) ||
                    after.getLong("stripe_recordings") != first + 1)
                throw new AssertionError("Expected one updated hardware stripe: " + after);

            int beforeReattach = presented.get();
            runOnMainSync(() -> {
                FrameLayout parent = (FrameLayout) monitor.getParent();
                var layout = monitor.getLayoutParams();
                monitor.show(packet(4, STRIPE + 1, 8, 5, Color.GREEN));
                parent.removeView(monitor);
                parent.addView(monitor, layout);
                monitor.show(packet(4, STRIPE + 1, 8, 5, Color.BLUE));
            });
            awaitPicture(true, beforeReattach + 1);
            if (presented.get() != beforeReattach + 1)
                throw new AssertionError("Expected one presentation after reattaching the guest display");

            Bitmap software = Bitmap.createBitmap(WIDTH, HEIGHT, Bitmap.Config.ARGB_8888);
            runOnMainSync(() -> monitor.draw(new Canvas(software)));
            if (!matches(software, 0, 0, true)) throw new AssertionError("Software canvas pixels differ");
            long skipped = new JSONObject(stats.json()).getLong("background_pixels_skipped");
            if (skipped < (long)WIDTH * HEIGHT * 2) throw new AssertionError("Missing VBE clear savings");

            // A partial first packet still needs its background. An odd outer width
            // adds fractional letterbox edges to the next complete frame.
            Bitmap letterbox = Bitmap.createBitmap(WIDTH + 13, HEIGHT, Bitmap.Config.ARGB_8888);
            runOnMainSync(() -> {
                monitor.reset();
                monitor.layout(0, 0, WIDTH + 13, HEIGHT);
                monitor.show(packet(4, 4, 8, 5, Color.BLUE));
                monitor.draw(new Canvas(letterbox));
                if (letterbox.getPixel(1, 10) != 0xff080b10 || letterbox.getPixel(25, 20) != 0xff080b10 ||
                        letterbox.getPixel(13, 6) != Color.BLUE) throw new AssertionError("Partial-frame clear");
                monitor.show(packet(0, 0, WIDTH, HEIGHT, Color.RED));
                letterbox.eraseColor(Color.MAGENTA);
                monitor.draw(new Canvas(letterbox));
                for (int y = 0; y < HEIGHT; y++) {
                    for (int x = 0; x < WIDTH + 13; x++) {
                        if (x == 6 || x == WIDTH + 6) continue; // Android rounds half-pixel edges.
                        int expected = x < 6 || x > WIDTH + 6 ? 0xff080b10 : Color.RED;
                        if (letterbox.getPixel(x, y) != expected) throw new AssertionError("Letterbox pixel");
                    }
                }
            });
            letterbox.recycle();
            software.recycle();
            result.putString("stream", "VBE full and partial pixels match on HWUI and software Canvas.\n"
                    + "Console panels preserved the changing guest image, viewport and input focus.\n");
            finish(Activity.RESULT_OK, result);
        } catch (Throwable error) {
            result.putString("stream", android.util.Log.getStackTraceString(error));
            finish(Activity.RESULT_CANCELED, result);
        }
    }

    private void verifyConsolePanels(MainActivity activity) {
        View guest = activity.findViewById(R.id.vm_monitor);
        View console = activity.findViewById(R.id.vm_console);
        View settings = activity.findViewById(R.id.vm_panel_settings);
        View metrics = activity.findViewById(R.id.vm_panel_metrics);
        View more = activity.findViewById(R.id.vm_panel_more);
        View keyboard = activity.findViewById(R.id.vm_keyboard);
        View menu = activity.findViewById(R.id.vm_console_menu);
        View fault = activity.findViewById(R.id.vm_console_fault);

        long deadline = SystemClock.uptimeMillis() + 5000;
        while (SystemClock.uptimeMillis() < deadline) {
            var connected = new java.util.concurrent.atomic.AtomicBoolean();
            runOnMainSync(() -> connected.set(activity.findViewById(R.id.vm_bios_test).isEnabled()));
            if (connected.get()) break;
            SystemClock.sleep(50);
        }
        runOnMainSync(() -> {
            activity.onState("{}", true, true, false, false);
            if (!guest.isShown() || !guest.hasFocus()) throw new AssertionError("Guest display unavailable");
        });
        waitForIdleSync();
        int[] size = new int[2];
        runOnMainSync(() -> {
            size[0] = guest.getWidth();
            size[1] = guest.getHeight();
            if (size[0] <= size[1]) throw new AssertionError("Expected a landscape guest viewport");
        });

        for (int repeat = 0; repeat < 2; repeat++) {
            verifyPanel(activity, guest, size, button(console, "Ajustes"), settings, true);
            verifyPanel(activity, guest, size, button(console, "Métricas"), metrics, true);
            verifyPanel(activity, guest, size, menu, more, true);
            runOnMainSync(menu::performClick);
            verifyPanel(activity, guest, size, button(more, "Diagnóstico"), settings, true);
            verifyPanel(activity, guest, size, activity.findViewById(R.id.vm_toggle_keyboard),
                    keyboard, false);
        }
        runOnMainSync(() -> activity.onError("Fallo sintético para la prueba de consola", true));
        verifyPanel(activity, guest, size, fault, settings, true);
        runOnMainSync(() -> activity.onState("{}", false, false, false, false));
    }

    private void verifyPanel(MainActivity activity, View guest, int[] size, View toggle,
                             View panel, boolean modal) {
        runOnMainSync(() -> {
            if (!toggle.isShown() || !toggle.performClick()) throw new AssertionError("Panel control unavailable");
            if (modal && guest.hasFocus()) throw new AssertionError("Guest retained modal input focus");
        });
        waitForIdleSync();
        runOnMainSync(() -> {
            if (!panel.isShown() || !guest.isShown() || guest.getWidth() != size[0] || guest.getHeight() != size[1]) {
                throw new AssertionError("Panel changed the guest viewport");
            }
        });
        awaitConsoleColor(activity, guest, Color.RED);
        awaitConsoleColor(activity, guest, Color.BLUE);
        sendKeyDownUpSync(KeyEvent.KEYCODE_BACK);
        waitForIdleSync();
        runOnMainSync(() -> {
            if (panel.isShown() || !guest.isShown()) throw new AssertionError("Back did not close the panel");
            if (toggle.getId() != R.id.vm_console_fault && !guest.hasFocus()) {
                throw new AssertionError("Back did not return focus to the guest");
            }
        });
    }

    private void awaitConsoleColor(MainActivity activity, View guest, int color) {
        int width = 120, height = 64;
        int[] words = Arrays.copyOf(new int[]{width, height, STRIPE, 1, 0, 0, width, height}, 8 + width * height);
        Arrays.fill(words, 8, words.length, color);
        int[] bounds = new int[4];
        runOnMainSync(() -> {
            guest.getLocationOnScreen(bounds);
            bounds[2] = guest.getWidth();
            bounds[3] = guest.getHeight();
            activity.onFrame(new VmWorker.Frame(words, null));
        });
        long deadline = SystemClock.uptimeMillis() + 5000;
        do {
            waitForIdleSync();
            Bitmap screen = getUiAutomation().takeScreenshot();
            if (screen != null) {
                if (screen.getConfig() == Bitmap.Config.HARDWARE) {
                    Bitmap readable = screen.copy(Bitmap.Config.ARGB_8888, false);
                    screen.recycle();
                    screen = readable;
                }
                int matching = 0;
                for (int y = 1; y < 10; y++) {
                    for (int x = 1; x < 12; x++) {
                        int pixel = screen.getPixel(bounds[0] + bounds[2] * x / 12,
                                bounds[1] + bounds[3] * y / 10);
                        int difference = Color.red(pixel) - Color.blue(pixel);
                        if ((color == Color.RED ? difference : -difference) > 24) matching++;
                    }
                }
                screen.recycle();
                if (matching >= 25) return;
            }
            SystemClock.sleep(50);
        } while (SystemClock.uptimeMillis() < deadline);
        throw new AssertionError("Guest image did not update behind panel: " + Integer.toHexString(color));
    }

    private static Button button(View view, String label) {
        Button result = findButton(view, label);
        if (result == null) throw new AssertionError("Missing button: " + label);
        return result;
    }

    private static Button findButton(View view, String label) {
        if (view instanceof Button button && label.contentEquals(button.getText())) return button;
        if (view instanceof ViewGroup group) {
            for (int i = 0; i < group.getChildCount(); i++) {
                Button result = findButton(group.getChildAt(i), label);
                if (result != null) return result;
            }
        }
        return null;
    }

    private static VmWorker.Frame packet(int x, int y, int width, int height, int color) {
        int[] words = Arrays.copyOf(new int[]{WIDTH, HEIGHT, STRIPE, 1, x, y, width, height}, 8 + width * height);
        Arrays.fill(words, 8, words.length, color);
        return new VmWorker.Frame(words, null);
    }

    private void awaitPicture(boolean updated, int minimumPresentations) {
        long deadline = SystemClock.uptimeMillis() + 5000;
        int[] origin = new int[2];
        do {
            waitForIdleSync();
            runOnMainSync(() -> monitor.getLocationOnScreen(origin));
            Bitmap screen = getUiAutomation().takeScreenshot();
            if (screen != null) {
                if (screen.getConfig() == Bitmap.Config.HARDWARE) {
                    Bitmap readable = screen.copy(Bitmap.Config.ARGB_8888, false);
                    screen.recycle();
                    screen = readable;
                }
                boolean match = matches(screen, origin[0], origin[1], updated);
                screen.recycle();
                if (match && presented.get() >= minimumPresentations) return;
            }
            SystemClock.sleep(50);
        } while (SystemClock.uptimeMillis() < deadline);
        throw new AssertionError("Displayed VBE pixels differ: " + stats.json());
    }

    private static boolean matches(Bitmap frame, int left, int top, boolean updated) {
        if (left < 0 || top < 0 || left + WIDTH > frame.getWidth() || top + HEIGHT > frame.getHeight()) return false;
        for (int y = 0; y < HEIGHT; ++y) {
            for (int x = 0; x < WIDTH; ++x) {
                boolean patch = updated && x >= 4 && x < 12 && y > STRIPE && y <= STRIPE + 5;
                if (frame.getPixel(left + x, top + y) != (patch ? Color.BLUE : Color.RED)) return false;
            }
        }
        return true;
    }
}
