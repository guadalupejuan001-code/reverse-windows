package com.reversewindows.android;

/** Value/clock contracts; no Android runtime, worker, native state or wall-clock sleeps. */
public final class VmLiveProgressTest {
    private static int checks;

    private static void require(boolean value, String message) {
        ++checks;
        if (!value) throw new AssertionError(message);
    }

    private static void equals(long expected, long actual, String message) {
        require(expected == actual, message + ": expected " + expected + ", got " + actual);
    }

    private static VmLiveProgress sample(long id, long wall, long start, long captured, long ended,
                                         long resumed, long background, boolean running,
                                         boolean hasSession, boolean terminal, boolean visible, String state) {
        return new VmLiveProgress(id, wall, start, captured, ended, 42, -1, resumed, background,
                running, hasSession, terminal, visible, true, state, "captured detail");
    }

    private static void frozenSampleStillHasLiveMonotonicClocks() {
        VmLiveProgress observed = sample(1, 1_700_000_000_000L, 1000, 2000, -1,
                750, 125, true, true, false, true, "RUNNING");
        for (long now : new long[]{2000, 2700, 3400, 5000, 62_000}) {
            equals(now - 1000, observed.elapsedAt(now), "Real time stopped at the diagnostic sample");
            equals(750 + now - 2000, observed.resumedAt(now), "Resumed clock stopped with its owner sample");
            equals(125, observed.backgroundAt(now), "Foreground time increased the background counter");
            equals(42, observed.sessionSteps(), "A timer manufactured guest instructions");
        }
        equals(2000, observed.sampleElapsedMs(), "Clock reads modified the immutable sample");
        equals(750, observed.resumedMs(), "Clock reads modified the owner counter");
        VmLiveProgress wallClockChanged = sample(1, -500_000, 1000, 2000, -1,
                750, 125, true, true, false, true, "RUNNING");
        equals(observed.elapsedAt(5000), wallClockChanged.elapsedAt(5000), "Wall-clock correction changed elapsed time");
        equals(0, observed.elapsedAt(500), "Elapsed time went negative before the start anchor");
        equals(750, observed.resumedAt(1500), "A clock before capture subtracted resumed time");
    }

    private static void pauseBackgroundAndEndHaveDifferentClockMeaning() {
        VmLiveProgress background = sample(1, 0, 1000, 2000, -1,
                750, 125, true, true, false, false, "RUNNING");
        equals(3750, background.resumedAt(5000), "Background running time was lost");
        equals(3125, background.backgroundAt(5000), "Background running time did not advance");

        VmLiveProgress paused = sample(1, 0, 1000, 2000, -1,
                750, 125, false, true, false, false, "RUNNING");
        equals(4000, paused.elapsedAt(5000), "Real elapsed time must include pause");
        equals(750, paused.resumedAt(5000), "Pause increased resumed time");
        equals(125, paused.backgroundAt(5000), "Paused background time was counted as running");
        require(!paused.executing(), "Paused session reported executing guest instructions");

        VmLiveProgress waiting = sample(1, 0, 1000, 2000, -1,
                750, 125, true, true, false, true, "WAITING_IRQ");
        equals(3750, waiting.resumedAt(5000), "Resumed session time excluded a guest wait");
        require(!waiting.executing(), "Guest wait was treated as a measured execution window");

        VmLiveProgress stopped = sample(1, 0, 1000, 3500, 3500,
                2250, 125, false, false, true, true, "USER_STOP");
        for (long now : new long[]{3500, 9000, 100_000}) {
            equals(2500, stopped.elapsedAt(now), "Ended session continued accumulating real time");
            equals(2250, stopped.resumedAt(now), "Ended session continued accumulating resumed time");
            equals(125, stopped.backgroundAt(now), "Ended session continued accumulating background time");
        }
        require(!stopped.executing(), "Closed session reported executing");
        VmLiveProgress terminal = sample(1, 0, 1000, 3500, 3500,
                2250, 125, true, true, true, false, "RUNNING");
        require(!terminal.executing(), "Terminal flag did not suppress the execution rate");
        equals(2250, terminal.resumedAt(100_000), "Terminal session accumulated resumed time");
    }

    private static void unknownAndReplacementSamplesStayExplicit() {
        VmLiveProgress unknown = sample(0, 0, -1, 0, -1,
                -1, -1, false, false, false, true, "IDLE");
        equals(-1, unknown.elapsedAt(1000), "Missing start anchor became a fabricated duration");
        equals(-1, unknown.resumedAt(1000), "Missing resumed counter became a fabricated duration");
        equals(-1, unknown.backgroundAt(1000), "Missing background counter became a fabricated duration");

        VmLiveProgress old = sample(8, 100, 1000, 5000, -1,
                4000, 0, true, true, false, true, "RUNNING");
        VmLiveProgress earlier = sample(8, 100, 1000, 4999, -1,
                3999, 0, true, true, false, true, "RUNNING");
        VmLiveProgress same = sample(8, 100, 1000, 5000, -1,
                4000, 0, false, true, false, true, "RUNNING");
        VmLiveProgress next = sample(9, 50, 6000, 6000, -1,
                0, 0, true, true, false, true, "RUNNING");
        VmLiveProgress staleLate = sample(8, 100, 1000, 999_999, -1,
                4000, 0, true, true, false, true, "RUNNING");
        require(old.isNewerThan(null), "First sample was rejected");
        require(!earlier.isNewerThan(old), "Older same-session capture replaced newer state");
        require(same.isNewerThan(old), "Equal-time state notification was incorrectly rejected");
        require(next.isNewerThan(old), "Replacement session did not replace prior session");
        require(!staleLate.isNewerThan(next), "Late old-session publication replaced new session");
        equals(700, next.elapsedAt(6700), "Replacement session inherited the old elapsed time");
        equals(700, next.resumedAt(6700), "Replacement session inherited the old resumed time");
        VmLiveProgress generationWins = sample(9, 0, 50, 50, -1,
                0, 0, true, true, false, true, "RUNNING");
        require(generationWins.isNewerThan(old), "Monotonic session identity was overridden by an old sample timestamp");
    }

    private static void rateDecorationPreservesCapturedValues() {
        VmLiveProgress original = sample(3, 100, 1000, 2000, -1,
                750, 125, true, true, false, true, "RUNNING");
        VmLiveProgress rated = original.withRate(1234);
        equals(1234, rated.stepsPerSecond(), "Measured rate missing from display sample");
        equals(-1, original.stepsPerSecond(), "Decorating rate mutated the owner sample");
        require(rated.withRate(-1).equals(original), "Rate decoration changed other captured fields");
        require(original.executing(), "Active running sample did not permit rate measurement");
        for (String state : new String[]{"WAITING_KEY", "WAITING_RAM", "WAITING_IRQ", "FAULT", "USER_STOP"}) {
            VmLiveProgress observed = sample(3, 100, 1000, 2000, -1,
                    750, 125, true, true, false, true, state);
            require(!observed.executing(), "Non-executing state exposed a live instruction rate: " + state);
        }
    }

    public static void main(String[] args) {
        frozenSampleStillHasLiveMonotonicClocks();
        pauseBackgroundAndEndHaveDifferentClockMeaning();
        unknownAndReplacementSamplesStayExplicit();
        rateDecorationPreservesCapturedValues();
        System.out.println("VM_LIVE_PROGRESS_PASS checks=" + checks
                + " frozen_snapshot_clock=1 immutable_steps=1 pause_real_time=1 resumed_pause=1"
                + " background=1 end_freeze=1 monotonic_clock=1 session_generation=1 stale_capture=1");
    }
}
