package com.reversewindows.android;

/**
 * One display subscription. Only the guest worker reads the framebuffer,
 * only the UI writes the bitmap. Uncaptured writes accumulate in the guest
 * dirty map. A captured delta must be consumed before the next capture.
 * Reattaching creates an independent subscription starting with a full image.
 */
final class TerminalFrames {
    interface Source { int[] capture(long handle, boolean full, int[] reuse); }
    interface Sink { boolean apply(int[] packet); }

    private boolean requested = true, full = true, busy;
    private int[] pending, spare;
    private long nextCapture, capturedAt;
    private long checks, packets, reused, applied, failures, captureNanos, maxCapture, maxDelivery;

    // No JNI call or bitmap operation runs under this monitor.
    void pump(long handle, Source source) {
        final boolean refresh;
        final int[] buffer;
        final long start = System.nanoTime();
        synchronized (this) {
            if (!requested || busy || pending != null || (nextCapture != 0 && start - nextCapture < 0)) return;
            busy = true;
            requested = false;
            refresh = full;
            buffer = spare;
            spare = null;
        }
        int[] packet = null;
        boolean success = false;
        try {
            packet = source.capture(handle, refresh, buffer);
            success = true;
        } finally {
            long end = System.nanoTime(), cost = end - start;
            synchronized (this) {
                busy = false;
                ++checks;
                captureNanos += cost;
                maxCapture = Math.max(maxCapture, cost);
                full = !success;
                if (!success) {
                    ++failures;
                    nextCapture = end + 250_000_000L;
                } else {
                    // Reserve guest time after expensive captures. A cheap delta
                    // can be delivered at each refresh, even on faster panels.
                    nextCapture = end + Math.min(50_000_000L, cost * 3);
                    if (packet == null) spare = buffer;
                    else {
                        pending = packet;
                        capturedAt = end;
                        ++packets;
                        if (packet == buffer) ++reused;
                    }
                }
            }
        }
    }

    // Called before Android traverses the view tree, once per display refresh.
    void vsync(Sink sink) {
        final int[] packet;
        synchronized (this) {
            if (busy) return;
            if (pending == null) { requested = true; return; }
            packet = pending;
            pending = null;
            busy = true;
        }
        boolean ok = false;
        try {
            ok = sink.apply(packet);
        } finally {
            synchronized (this) {
                if (ok) {
                    spare = packet;
                    ++applied;
                    maxDelivery = Math.max(maxDelivery, System.nanoTime() - capturedAt);
                } else {
                    ++failures;
                    full = true;
                    nextCapture = System.nanoTime() + 250_000_000L;
                }
                busy = false;
                requested = true;
            }
        }
    }

    synchronized String metrics() {
        return "{\"checks\":" + checks + ",\"packets\":" + packets + ",\"buffer_reuses\":" + reused
                + ",\"applied\":" + applied + ",\"failures\":" + failures + ",\"capture_ns\":" + captureNanos
                + ",\"peak_capture_ns\":" + maxCapture + ",\"peak_delivery_ns\":" + maxDelivery + "}";
    }
}
