package com.reversewindows.android;

/**
 * Chooses by measurement who runs the processors that share the bus: the
 * worker lanes or the VM thread alone. The board serializes them either way
 * and both retire the same guest work, so the choice only changes how Android
 * schedules the host threads. A trial alternates the two in equal windows of
 * running time (lanes, alone, alone, lanes, twice); the faster one then runs
 * until the next trial. Accessed on the VM thread.
 */
final class VmBusPolicy {
    static final long WINDOW_NS = 250_000_000L;
    static final int TRIAL_WINDOWS = 8;
    static final long SETTLED_NS = 45_000_000_000L;
    /** A mode replaces the one in use only if it retires this much more per second. */
    static final double MARGIN = 1.03;
    private static final int LANES = 0, ALONE = 1;

    // One ABBA pair is one second. Two pairs reduce a phase change bias.
    // Measure sustained slowdowns over full seconds rather than one slot.
    static final long WATCH_NS = 2_000_000_000L;
    private int window;      // Next trial window; TRIAL_WINDOWS while settled.
    private long windowNs;   // Running time in the current window or settled period.
    private boolean preferAlone;
    private long observationNs, observationSteps;
    private final long[] trialNs = new long[2], trialSteps = new long[2];
    private final long[] totalNs = new long[2], totalSteps = new long[2];
    private long trials, changes;
    private long lastLanesRate = -1, lastAloneRate = -1;

    /** Whether the VM thread alone runs the shared bus in the next slice. */
    boolean coordinator() {
        return window < TRIAL_WINDOWS ? trialMode(window) == ALONE : preferAlone;
    }

    private static int trialMode(int window) {
        int position = window & 3;
        return position == 1 || position == 2 ? ALONE : LANES;
    }

    /** Accounts a running slice that retired guest steps under coordinator(). */
    void record(long elapsedNs, long steps) {
        if (elapsedNs <= 0 || steps <= 0) return;
        int mode = coordinator() ? ALONE : LANES;
        totalNs[mode] += elapsedNs;
        totalSteps[mode] += steps;
        windowNs += elapsedNs;
        if (window < TRIAL_WINDOWS) {
            trialNs[mode] += elapsedNs;
            trialSteps[mode] += steps;
            if (windowNs < WINDOW_NS) return;
            windowNs = 0;
            if (++window == TRIAL_WINDOWS) settle();
        } else {
            observationNs += elapsedNs;
            observationSteps += steps;
            if (observationNs >= WATCH_NS) {
                final long baseline = preferAlone ? lastAloneRate : lastLanesRate;
                final boolean slowed = rate(observationSteps, observationNs) < baseline * 2 / 3;
                observationNs = observationSteps = 0;
                // A firmware measurement stops representing the workload when
                // Windows starts its peers. Compare both modes again.
                if (slowed) windowNs = SETTLED_NS;
            }
            if (windowNs >= SETTLED_NS) {
                observationNs = observationSteps = windowNs = 0;
                window = 0;
            }
        }
    }

    private void settle() {
        ++trials;
        lastLanesRate = rate(trialSteps[LANES], trialNs[LANES]);
        lastAloneRate = rate(trialSteps[ALONE], trialNs[ALONE]);
        boolean alone = preferAlone
                ? lastLanesRate <= lastAloneRate * MARGIN
                : lastAloneRate > lastLanesRate * MARGIN;
        if (alone != preferAlone) ++changes;
        preferAlone = alone;
        trialNs[LANES] = trialNs[ALONE] = 0;
        trialSteps[LANES] = trialSteps[ALONE] = 0;
    }

    private static long rate(long steps, long ns) {
        return ns > 0 ? Math.round(steps * 1_000_000_000.0 / ns) : -1;
    }

    boolean inTrial() { return window < TRIAL_WINDOWS; }
    long trials() { return trials; }
    long changes() { return changes; }
    long lastLanesRate() { return lastLanesRate; }
    long lastAloneRate() { return lastAloneRate; }

    /** One JSON object. Rates are guest steps per second of running time; -1 before the first trial. */
    String json() {
        return "{\"mode\":\"" + (coordinator() ? "vm_thread" : "lanes") + "\""
                + ",\"phase\":\"" + (inTrial() ? "trial" : "settled") + "\""
                + ",\"trial_window\":" + (inTrial() ? window : -1)
                + ",\"trials\":" + trials
                + ",\"changes\":" + changes
                + ",\"last_trial_lanes_steps_per_s\":" + lastLanesRate
                + ",\"last_trial_vm_thread_steps_per_s\":" + lastAloneRate
                + ",\"lanes_ns\":" + totalNs[LANES]
                + ",\"lanes_steps\":" + totalSteps[LANES]
                + ",\"vm_thread_ns\":" + totalNs[ALONE]
                + ",\"vm_thread_steps\":" + totalSteps[ALONE] + "}";
    }
}
