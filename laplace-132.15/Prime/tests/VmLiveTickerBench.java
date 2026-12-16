package com.reversewindows.android;

import java.util.Arrays;
import java.util.concurrent.atomic.AtomicLong;

/** Host-JVM microbenchmark of refresh sampling/dispatch only; does not execute Android drawing. */
public final class VmLiveTickerBench {
    private static volatile long observed;

    public static void main(String[] args) {
        final int warmup = 50_000, samples = 20_000;
        AtomicLong now = new AtomicLong(1000);
        VmLiveTicker.Scheduler idle = new VmLiveTicker.Scheduler() {
            @Override public void postDelayed(Runnable action, long delayMs) {
                throw new AssertionError("Explicit refresh must not schedule timers");
            }
            @Override public void removeCallbacks(Runnable action) {}
        };
        VmLiveTicker ticker = new VmLiveTicker(idle, now::get, time ->
                new VmLiveProgress(1, 1_700_000_000_000L, 1000, time, -1,
                        123_456, -1, time - 1000, 0, true, true, false,
                        true, true, "RUNNING", "benchmark"), sample ->
                observed = sample.elapsedAt(now.get()) + sample.sessionSteps() + sample.stepsPerSecond());
        long[] times = new long[samples];
        try {
            for (int i = 0; i < warmup; ++i) {
                now.addAndGet(700);
                ticker.refresh();
            }
            for (int i = 0; i < samples; ++i) {
                now.addAndGet(700);
                long start = System.nanoTime();
                ticker.refresh();
                times[i] = System.nanoTime() - start;
            }
        } finally {
            ticker.close();
        }
        Arrays.sort(times);
        System.out.println("{\"schema\":\"vm-live-ticker-host-benchmark-v1\",\"status\":\"PASS\","
                + "\"execution\":\"host JVM pure Java sampling and receiver\",\"android_ui_measured\":false,"
                + "\"native_or_guest_executed\":false,\"warmup\":" + warmup + ",\"samples\":" + samples
                + ",\"median_ns\":" + times[samples / 2] + ",\"p95_ns\":" + times[samples * 95 / 100]
                + ",\"p99_ns\":" + times[samples * 99 / 100] + ",\"max_ns\":" + times[samples - 1]
                + ",\"median_below_one_ms\":" + (times[samples / 2] < 1_000_000)
                + ",\"observed_sink\":" + observed + "}");
    }
}
