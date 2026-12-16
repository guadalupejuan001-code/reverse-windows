package com.reversewindows.android;

/** Measures the resumed intervals, including time spent outside the console. */
final class VmSessionClock {
    private long since, active, background;
    private boolean running, visible;

    void reset(long now, boolean running, boolean visible) {
        since = now;
        active = background = 0;
        this.running = running;
        this.visible = visible;
    }

    void change(long now, boolean running, boolean visible) {
        active = activeAt(now);
        background = backgroundAt(now);
        since = now;
        this.running = running;
        this.visible = visible;
    }

    long activeAt(long now) {
        return active + (running ? Math.max(0, now - since) : 0);
    }

    long backgroundAt(long now) {
        return background + (running && !visible ? Math.max(0, now - since) : 0);
    }
}
