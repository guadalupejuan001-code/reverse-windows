package com.reversewindows.android;

import android.hardware.input.InputManager;
import android.os.Handler;
import android.os.Looper;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;

/** Translates Android devices to the guest's existing PS/2 interfaces. */
final class HostGuestInput implements InputManager.InputDeviceListener {
    interface Output {
        void key(int ascii, int scan, boolean down);
        void pointer(int dx, int dy, int buttons);
        void reset();
    }

    private static final int[] ARROWS = {0xe04b, 0xe04d, 0xe048, 0xe050};
    private final Output output;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final Runnable tick = this::moveFromStick;
    private int mouse = -1, pad = -1;
    private int mouseButtons, padButtons, directions, digitalDirections, axisDirections;
    private float x, y, fractionX, fractionY, stickX, stickY;
    private boolean havePosition, ticking;

    HostGuestInput(Output output) { this.output = output; }

    boolean isMouseDragging() { return mouseButtons != 0; }

    boolean mouse(MotionEvent event, boolean relative) {
        if (!relative && !event.isFromSource(InputDevice.SOURCE_MOUSE)) return false;
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_CANCEL || action == MotionEvent.ACTION_HOVER_EXIT) {
            havePosition = false;
            fractionX = fractionY = 0;
            if (action == MotionEvent.ACTION_CANCEL && mouseButtons != 0) {
                mouseButtons = 0;
                output.pointer(0, 0, padButtons);
            }
            return true;
        }
        if (action != MotionEvent.ACTION_MOVE && action != MotionEvent.ACTION_HOVER_MOVE &&
                action != MotionEvent.ACTION_DOWN && action != MotionEvent.ACTION_UP &&
                action != MotionEvent.ACTION_BUTTON_PRESS && action != MotionEvent.ACTION_BUTTON_RELEASE &&
                action != MotionEvent.ACTION_HOVER_ENTER) return false;
        if (mouse != event.getDeviceId()) {
            if (mouseButtons != 0) output.pointer(0, 0, padButtons);
            mouseButtons = 0;
            havePosition = false;
            fractionX = fractionY = 0;
            mouse = event.getDeviceId();
        }
        float nextX = event.getX(), nextY = event.getY();
        float dx = relative ? nextX : havePosition ? nextX - x : 0;
        float dy = relative ? nextY : havePosition ? nextY - y : 0;
        if (!relative) {
            x = nextX;
            y = nextY;
            havePosition = true;
        }
        int buttons = event.getButtonState() & 7;
        if (action == MotionEvent.ACTION_DOWN && buttons == 0) buttons = 1;
        int old = mouseButtons;
        mouseButtons = buttons;
        if (action == MotionEvent.ACTION_HOVER_ENTER || action == MotionEvent.ACTION_BUTTON_PRESS ||
                action == MotionEvent.ACTION_BUTTON_RELEASE) dx = dy = 0;
        fractionX += dx;
        fractionY += dy;
        int ix = (int) fractionX, iy = (int) fractionY;
        fractionX -= ix;
        fractionY -= iy;
        if (ix != 0 || iy != 0 || old != buttons)
            output.pointer(Math.max(-255, Math.min(255, ix)), Math.max(-255, Math.min(255, -iy)),
                    mouseButtons | padButtons);
        return true;
    }

    boolean gamepadKey(KeyEvent event) {
        int key = event.getKeyCode();
        InputDevice device = event.getDevice();
        boolean controller = event.isFromSource(InputDevice.SOURCE_GAMEPAD) ||
                (device != null && (device.supportsSource(InputDevice.SOURCE_GAMEPAD) ||
                        device.supportsSource(InputDevice.SOURCE_JOYSTICK)));
        if (!controller && !KeyEvent.isGamepadButton(key)) return false;
        boolean down = event.getAction() == KeyEvent.ACTION_DOWN;
        if (!down && event.getAction() != KeyEvent.ACTION_UP) return true;
        if (event.getRepeatCount() != 0) return true;
        usePad(event.getDeviceId());
        int direction = switch (key) {
            case KeyEvent.KEYCODE_DPAD_LEFT -> 1;
            case KeyEvent.KEYCODE_DPAD_RIGHT -> 2;
            case KeyEvent.KEYCODE_DPAD_UP -> 4;
            case KeyEvent.KEYCODE_DPAD_DOWN -> 8;
            default -> 0;
        };
        if (direction != 0) {
            digitalDirections = down ? digitalDirections | direction : digitalDirections & ~direction;
            syncDirections();
            return true;
        }
        int button = switch (key) {
            case KeyEvent.KEYCODE_BUTTON_L1 -> 1;
            case KeyEvent.KEYCODE_BUTTON_R1 -> 2;
            default -> 0;
        };
        if (button != 0) {
            padButtons = down ? padButtons | button : padButtons & ~button;
            output.pointer(0, 0, mouseButtons | padButtons);
            return true;
        }
        switch (key) {
            case KeyEvent.KEYCODE_BUTTON_A, KeyEvent.KEYCODE_BUTTON_START -> output.key(13, 0x1c, down);
            case KeyEvent.KEYCODE_BUTTON_B, KeyEvent.KEYCODE_BUTTON_SELECT, KeyEvent.KEYCODE_BACK ->
                    output.key(27, 0x01, down);
            case KeyEvent.KEYCODE_BUTTON_X -> output.key(9, 0x0f, down);
            case KeyEvent.KEYCODE_BUTTON_Y -> output.key(' ', 0x39, down);
            default -> { /* Unmapped controller keys have no Android focus action. */ }
        }
        return true;
    }

    boolean joystick(MotionEvent event) {
        if (!event.isFromSource(InputDevice.SOURCE_JOYSTICK) ||
                event.getActionMasked() != MotionEvent.ACTION_MOVE) return false;
        usePad(event.getDeviceId());
        float horizontal = axis(event, MotionEvent.AXIS_HAT_X);
        float vertical = axis(event, MotionEvent.AXIS_HAT_Y);
        if (horizontal == 0) horizontal = axis(event, MotionEvent.AXIS_X);
        if (vertical == 0) vertical = axis(event, MotionEvent.AXIS_Y);
        axisDirections = (horizontal < -.50f ? 1 : horizontal > .50f ? 2 : 0) |
                (vertical < -.50f ? 4 : vertical > .50f ? 8 : 0);
        syncDirections();
        InputDevice device = event.getDevice();
        stickX = axis(event, device != null && device.getMotionRange(MotionEvent.AXIS_RX, event.getSource()) != null
                ? MotionEvent.AXIS_RX : MotionEvent.AXIS_Z);
        stickY = axis(event, device != null && device.getMotionRange(MotionEvent.AXIS_RY, event.getSource()) != null
                ? MotionEvent.AXIS_RY : MotionEvent.AXIS_RZ);
        if (!ticking && (stickX != 0 || stickY != 0)) moveFromStick();
        return true;
    }

    private static float axis(MotionEvent event, int axis) {
        InputDevice device = event.getDevice();
        InputDevice.MotionRange range = device == null ? null : device.getMotionRange(axis, event.getSource());
        float value = event.getAxisValue(axis);
        return Math.abs(value) > Math.max(.16f, range == null ? 0 : range.getFlat()) ? value : 0;
    }

    private void usePad(int device) {
        if (pad != -1 && pad != device) reset();
        pad = device;
    }

    private void syncDirections() {
        int next = axisDirections | digitalDirections;
        int changed = next ^ directions;
        for (int i = 0; i < ARROWS.length; i++) {
            int bit = 1 << i;
            if ((changed & bit) != 0) output.key(0, ARROWS[i], (next & bit) != 0);
        }
        directions = next;
    }

    private void moveFromStick() {
        ticking = stickX != 0 || stickY != 0;
        if (!ticking) return;
        output.pointer(Math.round(stickX * 17), -Math.round(stickY * 17), mouseButtons | padButtons);
        ui.postDelayed(tick, 16);
    }

    void reset() {
        ui.removeCallbacks(tick);
        ticking = havePosition = false;
        stickX = stickY = fractionX = fractionY = 0;
        mouseButtons = padButtons = directions = axisDirections = digitalDirections = 0;
        mouse = pad = -1;
        output.reset();
    }

    @Override public void onInputDeviceAdded(int deviceId) {}
    @Override public void onInputDeviceChanged(int deviceId) {
        if (mouse == deviceId || pad == deviceId) reset();
    }
    @Override public void onInputDeviceRemoved(int deviceId) {
        // A removed keyboard can leave modifiers down even without a mouse.
        reset();
    }
}
