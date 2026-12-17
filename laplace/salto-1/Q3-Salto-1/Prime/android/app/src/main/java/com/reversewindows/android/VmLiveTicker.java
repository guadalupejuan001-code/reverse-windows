package com.reversewindows.android;

import java.util.function.Consumer;
import java.util.function.LongSupplier;

/** Main-thread console heartbeat. Never queues work on the VM owner or diagnostic executor. */
final class VmLiveTicker implements AutoCloseable {
    static final long INTERVAL_MS = 700;

    interface Scheduler {
        void postDelayed(Runnable action, long delayMs);
        void removeCallbacks(Runnable action);
    }

    interface Source { VmLiveProgress sample(long now); }

    private final Scheduler scheduler;
    private final LongSupplier clock;
    private final Source source;
    private final Consumer<VmLiveProgress> receiver;
    private final Consumer<Throwable> failures;
    private final VmStepRate rate = new VmStepRate();
    private long rateSession = -1, rateAt = -1, currentRate = -1;
    private boolean rateExecuting, active, closed;
    private Tick tick;

    VmLiveTicker(Scheduler scheduler, LongSupplier clock, Source source, Consumer<VmLiveProgress> receiver) {
        this(scheduler, clock, source, receiver, failure -> {});
    }

    VmLiveTicker(Scheduler scheduler, LongSupplier clock, Source source,
                 Consumer<VmLiveProgress> receiver, Consumer<Throwable> failures) {
        this.scheduler = scheduler;
        this.clock = clock;
        this.source = source;
        this.receiver = receiver;
        this.failures = failures;
    }

    void start() {
        if (closed || active) return;
        try {
            tick = new Tick();
        } catch (RuntimeException | LinkageError | OutOfMemoryError failure) {
            reportFailure(failure);
            return;
        }
        active = true;
        tick.run();
    }

    void stop() {
        active = false;
        Tick cancelled = tick;
        tick = null;
        if (cancelled != null) cancel(cancelled);
        resetRate();
    }

    /** State changes can notify a detached service too, without starting a periodic timer. */
    void refresh() {
        if (closed) return;
        try {
            VmLiveProgress sample = source.sample(clock.getAsLong());
            if (sample == null) return;
            boolean executing = sample.executing();
            if (sample.sessionId() != rateSession || executing != rateExecuting) {
                resetRate();
                rateSession = sample.sessionId();
                rateExecuting = executing;
            }
            // A full report or a state notification must not add a second tiny rate window.
            if (rateAt < 0 || sample.sampleElapsedMs() - rateAt >= INTERVAL_MS) {
                currentRate = rate.sample(executing, sample.sessionSteps(), sample.sampleElapsedMs() * 1000);
                rateAt = sample.sampleElapsedMs();
            }
            receiver.accept(sample.withRate(currentRate));
        } catch (RuntimeException | LinkageError | OutOfMemoryError failure) {
            reportFailure(failure);
        }
    }

    private void reportFailure(Throwable failure) {
        try {
            failures.accept(failure);
        } catch (RuntimeException | LinkageError | OutOfMemoryError ignored) {
            // A logger or a console callback is optional under memory pressure.
        }
    }

    private void cancel(Runnable action) {
        try {
            scheduler.removeCallbacks(action);
        } catch (RuntimeException | LinkageError | OutOfMemoryError failure) {
            reportFailure(failure);
        }
    }

    private final class Tick implements Runnable {
        @Override public void run() {
            if (!active || closed || tick != this) return;
            try {
                refresh();
            } finally {
                if (active && !closed && tick == this) {
                    try {
                        scheduler.postDelayed(this, INTERVAL_MS);
                    } catch (RuntimeException | LinkageError | OutOfMemoryError failure) {
                        active = false;
                        tick = null;
                        cancel(this);
                        reportFailure(failure);
                    }
                }
            }
        }
    }

    private void resetRate() {
        rate.reset();
        rateSession = rateAt = currentRate = -1;
        rateExecuting = false;
    }

    @Override public void close() {
        closed = true;
        stop();
    }
}
