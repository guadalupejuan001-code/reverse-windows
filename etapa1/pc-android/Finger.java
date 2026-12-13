package test.primepc.touch;

import android.app.Activity;
import android.app.Instrumentation;
import android.app.UiAutomation;
import android.os.Bundle;
import android.os.SystemClock;
import android.view.InputDevice;
import android.view.MotionEvent;

/** In the disposable AVD only, tap the file in DocumentsUI as a touchscreen finger.
 * Some old Android shell input implementations do not set the pointer tool type.
 * This test package targets itself and does not have access to Prime PC's files. */
public final class Finger extends Instrumentation {
    private float x, y;
    @Override public void onCreate(Bundle args) {
        super.onCreate(args);
        x = Float.parseFloat(args.getString("x"));
        y = Float.parseFloat(args.getString("y"));
        start();
    }
    private boolean send(UiAutomation ui, long down, int action) {
        MotionEvent.PointerProperties p = new MotionEvent.PointerProperties();
        p.id = 0;
        p.toolType = MotionEvent.TOOL_TYPE_FINGER;
        MotionEvent.PointerCoords c = new MotionEvent.PointerCoords();
        c.x = x; c.y = y; c.size = 0.1f;
        c.pressure = action == MotionEvent.ACTION_UP ? 0 : 1;
        MotionEvent e = MotionEvent.obtain(down, SystemClock.uptimeMillis(), action, 1,
                new MotionEvent.PointerProperties[]{p}, new MotionEvent.PointerCoords[]{c},
                0, 0, 1, 1, 0, 0, InputDevice.SOURCE_TOUCHSCREEN, 0);
        try { return ui.injectInputEvent(e, true); } finally { e.recycle(); }
    }
    @Override public void onStart() {
        UiAutomation ui = getUiAutomation();
        long down = SystemClock.uptimeMillis();
        boolean sent = send(ui, down, MotionEvent.ACTION_DOWN);
        SystemClock.sleep(80);
        sent &= send(ui, down, MotionEvent.ACTION_UP);
        Bundle result = new Bundle();
        result.putString("finger", sent ? "delivered" : "failed");
        finish(sent ? Activity.RESULT_OK : Activity.RESULT_CANCELED, result);
    }
}
