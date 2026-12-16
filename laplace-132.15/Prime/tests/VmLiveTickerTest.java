package com.reversewindows.android;

import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.RejectedExecutionException;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;
import java.util.concurrent.atomic.AtomicReference;
import java.util.function.LongSupplier;

/** Main-thread ticker contract with deterministic time and blocked real worker/publisher queues. */
public final class VmLiveTickerTest {
    private static int checks;

    private static void require(boolean value, String message) {
        ++checks;
        if (!value) throw new AssertionError(message);
    }

    private static void equals(long expected, long actual, String message) {
        require(expected == actual, message + ": expected " + expected + ", got " + actual);
    }

    private static void await(CountDownLatch latch, String message) throws InterruptedException {
        require(latch.await(3, TimeUnit.SECONDS), message);
    }

    private static final class Clock implements LongSupplier {
        long now = 1000;
        @Override public long getAsLong() { return now; }
    }

    private record Task(Runnable action, long when) {}

    private static final class Scheduler implements VmLiveTicker.Scheduler {
        final Clock clock;
        final List<Task> pending = new ArrayList<>();
        int posts, maxPending;
        Scheduler(Clock clock) { this.clock = clock; }
        @Override public void postDelayed(Runnable action, long delayMs) {
            VmLiveTickerTest.equals(700, delayMs, "Heartbeat cadence changed");
            pending.add(new Task(action, clock.now + delayMs));
            ++posts;
            maxPending = Math.max(maxPending, pending.size());
        }
        @Override public void removeCallbacks(Runnable action) {
            pending.removeIf(task -> task.action() == action);
        }
        Runnable takeNext() {
            require(!pending.isEmpty(), "Expected a scheduled heartbeat");
            Task next = pending.remove(0);
            clock.now = Math.max(clock.now, next.when());
            return next.action();
        }
        void runNext() { takeNext().run(); }
    }

    private static VmLiveProgress observation(long id, long started, long captured, long steps,
                                              boolean running, boolean hasSession, boolean terminal,
                                              long ended, String state) {
        return new VmLiveProgress(id, 1_700_000_000_000L, started, captured, ended, steps, -1,
                Math.max(0, captured - started), 0, running, hasSession, terminal,
                true, true, state, "owner snapshot");
    }

    private static VmLiveProgress fresh(VmLiveProgress anchor, long now, long steps) {
        return new VmLiveProgress(anchor.sessionId(), anchor.sessionStartedWallMs(),
                anchor.sessionStartedElapsedMs(), now, anchor.endedElapsedMs(), steps, -1,
                anchor.resumedAt(now), anchor.backgroundAt(now), anchor.running(), anchor.hasSession(),
                anchor.terminal(), anchor.foreground(), anchor.continuesInBackground(), anchor.state(), anchor.detail());
    }

    private static void frozenSourceClocksAdvanceWithoutDuplicateTimers() {
        Clock clock = new Clock();
        Scheduler scheduler = new Scheduler(clock);
        VmLiveProgress frozen = observation(1, 1000, 1000, 42, true, true, false, -1, "RUNNING");
        List<Long> elapsed = new ArrayList<>();
        List<VmLiveProgress> received = new ArrayList<>();
        VmLiveTicker ticker = new VmLiveTicker(scheduler, clock, now -> frozen, sample -> {
            received.add(sample);
            elapsed.add(sample.elapsedAt(clock.now));
        });
        try {
            ticker.start();
            ticker.start();
            equals(1, received.size(), "Repeated start synchronously duplicated the heartbeat");
            equals(1, scheduler.pending.size(), "Start queued more than one heartbeat");
            for (int i = 1; i <= 12; ++i) {
                scheduler.runNext();
                equals(i * 700L, elapsed.get(elapsed.size() - 1), "Frozen owner prevented visible clock advancement");
                equals(42, received.get(received.size() - 1).sessionSteps(), "Live timer fabricated guest progress");
                equals(-1, received.get(received.size() - 1).stepsPerSecond(), "Frozen sample timestamp produced an invented rate");
                equals(1, scheduler.pending.size(), "Heartbeat stopped or accumulated callbacks");
            }
            int posts = scheduler.posts;
            for (int i = 0; i < 5000; ++i) ticker.refresh();
            equals(posts, scheduler.posts, "State notifications queued extra periodic callbacks");
            equals(1, scheduler.pending.size(), "Forced refreshes accumulated callbacks");
            ticker.stop();
            equals(0, scheduler.pending.size(), "Foreground stop left a timer queued");
            int count = received.size();
            ticker.refresh();
            equals(count + 1, received.size(), "Detached state notification was suppressed");
            equals(0, scheduler.pending.size(), "Detached notification restarted periodic work");
            ticker.start();
            equals(1, scheduler.pending.size(), "Foreground resume failed to arm one timer");
            require(scheduler.maxPending <= 1, "More than one timer was pending");
        } finally {
            ticker.close();
        }
        equals(0, scheduler.pending.size(), "Close left a periodic callback queued");
    }

    private static void blockedWorkerAndDiagnosticDoNotBlockHeartbeat() throws Exception {
        ExecutorService owner = Executors.newSingleThreadExecutor(action -> new Thread(action, "blocked-vm-owner"));
        VmDiagnosticDispatch diagnostic = new VmDiagnosticDispatch(owner);
        CountDownLatch ownerEntered = new CountDownLatch(1), publisherEntered = new CountDownLatch(1);
        CountDownLatch releaseOwner = new CountDownLatch(1), releasePublisher = new CountDownLatch(1);
        CountDownLatch ownerFinished = new CountDownLatch(1), publisherFinished = new CountDownLatch(1);
        AtomicReference<Throwable> failure = new AtomicReference<>();
        AtomicLong steps = new AtomicLong(42);
        Clock clock = new Clock();
        Scheduler scheduler = new Scheduler(clock);
        VmLiveProgress anchor = observation(1, 1000, 1000, 42, true, true, false, -1, "RUNNING");
        Thread ui = Thread.currentThread();
        AtomicInteger received = new AtomicInteger();
        AtomicReference<VmLiveProgress> last = new AtomicReference<>();
        VmLiveTicker ticker = new VmLiveTicker(scheduler, clock, now -> {
            require(Thread.currentThread() == ui, "Sampling was moved from the UI ticker thread");
            return fresh(anchor, now, steps.get());
        }, sample -> { received.incrementAndGet(); last.set(sample); });
        try {
            owner.execute(() -> {
                ownerEntered.countDown();
                try { releaseOwner.await(); }
                catch (InterruptedException error) { Thread.currentThread().interrupt(); }
                finally { ownerFinished.countDown(); }
            });
            require(diagnostic.publish(() -> {
                publisherEntered.countDown();
                try { releasePublisher.await(); }
                catch (InterruptedException error) { Thread.currentThread().interrupt(); failure.set(error); }
                finally { publisherFinished.countDown(); }
            }), "Blocking diagnostic was rejected");
            await(ownerEntered, "VM owner was not blocked");
            await(publisherEntered, "Diagnostic publisher was not blocked");
            owner.execute(() -> steps.set(7000));
            ticker.start();
            for (int i = 1; i <= 20; ++i) {
                scheduler.runNext();
                equals(i * 700L, last.get().elapsedAt(clock.now), "Blocked background work froze real-time display");
                equals(42, last.get().sessionSteps(), "Ticker waited for or fabricated owner progress");
                equals(0, last.get().stepsPerSecond(), "No guest progress must produce zero after a valid rate window");
                equals(1, ownerFinished.getCount(), "Owner unexpectedly completed before the test heartbeat");
                equals(1, publisherFinished.getCount(), "Diagnostic unexpectedly completed before the test heartbeat");
            }
            equals(21, received.get(), "Some heartbeat deliveries waited on blocked queues");
            equals(1, scheduler.pending.size(), "Blocked queues caused timer duplication");
        } finally {
            ticker.close();
            diagnostic.close();
            releasePublisher.countDown();
            releaseOwner.countDown();
            owner.shutdown();
            await(publisherFinished, "Accepted diagnostic did not drain after close");
            require(owner.awaitTermination(3, TimeUnit.SECONDS), "Owner failed to finish after release");
        }
        if (failure.get() != null) throw new AssertionError(failure.get());
    }

    private static void forcedNotificationsDoNotShortenRateWindows() {
        Clock clock = new Clock();
        Scheduler scheduler = new Scheduler(clock);
        AtomicLong steps = new AtomicLong();
        AtomicReference<VmLiveProgress> anchor = new AtomicReference<>(
                observation(1, 1000, 1000, 0, true, true, false, -1, "RUNNING"));
        AtomicReference<VmLiveProgress> received = new AtomicReference<>();
        VmLiveTicker ticker = new VmLiveTicker(scheduler, clock, now -> fresh(anchor.get(), now, steps.get()), received::set);
        try {
            ticker.start();
            equals(-1, received.get().stepsPerSecond(), "First sample invented a rate");
            for (long offset : new long[]{1, 100, 350, 699}) {
                clock.now = 1000 + offset;
                steps.set(offset);
                ticker.refresh();
                equals(-1, received.get().stepsPerSecond(), "Forced notification consumed a sub-cadence rate window");
                equals(1, scheduler.pending.size(), "Forced rate sample queued a second timer");
            }
            steps.set(700);
            scheduler.runNext();
            equals(1000, received.get().stepsPerSecond(), "First full-window rate lost earlier steps");
            clock.now = 1800;
            steps.set(1700);
            ticker.refresh();
            equals(1000, received.get().stepsPerSecond(), "A tiny forced window replaced the established rate");
            steps.set(2800);
            scheduler.runNext();
            equals(3000, received.get().stepsPerSecond(), "Full-window baseline moved on forced notifications");

            clock.now = 2500;
            anchor.set(observation(1, 1000, 2500, 2800, false, true, false, -1, "RUNNING"));
            ticker.refresh();
            equals(-1, received.get().stepsPerSecond(), "Pause retained an executing rate");
            clock.now = 2600;
            anchor.set(observation(1, 1000, 2600, 2800, true, true, false, -1, "RUNNING"));
            ticker.refresh();
            equals(-1, received.get().stepsPerSecond(), "Resume reused a rate from before pause");
            steps.set(3300);
            scheduler.runNext(); // 3100: only 500 ms after the resumed baseline.
            equals(-1, received.get().stepsPerSecond(), "Resume measured a short notification window");
            clock.now = 3300;
            steps.set(3500);
            ticker.refresh();
            equals(1000, received.get().stepsPerSecond(), "Resumed full window produced the wrong rate");
        } finally {
            ticker.close();
        }
    }

    private static void replacementEndAndCloseDoNotLeakOldProgress() {
        Clock clock = new Clock();
        Scheduler scheduler = new Scheduler(clock);
        AtomicLong steps = new AtomicLong(5000);
        AtomicReference<VmLiveProgress> anchor = new AtomicReference<>(
                observation(1, 1000, 1000, 5000, true, true, false, -1, "RUNNING"));
        List<VmLiveProgress> received = new ArrayList<>();
        VmLiveTicker ticker = new VmLiveTicker(scheduler, clock, now -> fresh(anchor.get(), now, steps.get()), received::add);
        ticker.start();
        steps.set(5700);
        scheduler.runNext();
        equals(1000, received.get(received.size() - 1).stepsPerSecond(), "Old-session rate baseline was not established");
        clock.now = 1800;
        steps.set(0);
        anchor.set(observation(2, 1800, 1800, 0, true, true, false, -1, "RUNNING"));
        ticker.refresh();
        VmLiveProgress replacement = received.get(received.size() - 1);
        equals(2, replacement.sessionId(), "Replacement session identity was lost");
        equals(0, replacement.elapsedAt(clock.now), "Replacement inherited old-session time");
        equals(-1, replacement.stepsPerSecond(), "Replacement inherited old-session rate");
        clock.now = 2500;
        steps.set(700);
        ticker.refresh();
        equals(1000, received.get(received.size() - 1).stepsPerSecond(), "Replacement rate used old-session steps");
        anchor.set(observation(2, 1800, 2500, 700, false, false, true, 2500, "USER_STOP"));
        ticker.refresh();
        equals(-1, received.get(received.size() - 1).stepsPerSecond(), "Closed guest retained a running rate");
        clock.now = 10_000;
        ticker.refresh();
        equals(700, received.get(received.size() - 1).elapsedAt(clock.now), "Ended guest timer kept advancing");

        Runnable cancelled = scheduler.takeNext();
        ticker.close();
        int before = received.size();
        cancelled.run(); // A callback already obtained by a caller must still observe closed.
        ticker.start();
        ticker.refresh();
        ticker.close();
        equals(before, received.size(), "Closed ticker delivered stale UI work");
        equals(0, scheduler.pending.size(), "Closed ticker rearmed itself");
    }

    private static void failuresAndReceiverShutdownLeaveSchedulingConsistent() {
        Clock clock = new Clock();
        Scheduler scheduler = new Scheduler(clock);
        AtomicInteger attempts = new AtomicInteger(), received = new AtomicInteger(), failures = new AtomicInteger();
        VmLiveProgress anchor = observation(1, 1000, 1000, 42, true, true, false, -1, "RUNNING");
        VmLiveTicker ticker = new VmLiveTicker(scheduler, clock, now -> {
            int attempt = attempts.incrementAndGet();
            if (attempt == 1) throw new IllegalStateException("injected sampling failure");
            if (attempt == 2) return null;
            return fresh(anchor, now, 42);
        }, sample -> {
            if (received.incrementAndGet() == 1) throw new LinkageError("injected display failure");
        }, failure -> failures.incrementAndGet());
        try {
            ticker.start();
            equals(1, failures.get(), "Sampling failure was not reported");
            equals(1, scheduler.pending.size(), "Sampling failure lost future refreshes");
            scheduler.runNext();
            equals(0, received.get(), "Absent sample was sent to the display");
            scheduler.runNext();
            equals(2, failures.get(), "Receiver failure was not reported");
            scheduler.runNext();
            equals(2, received.get(), "Ticker did not recover after a receiver failure");
            equals(1, scheduler.pending.size(), "Failure recovery duplicated or lost the timer");
        } finally {
            ticker.close();
        }
        AtomicReference<VmLiveTicker> self = new AtomicReference<>();
        VmLiveTicker closingReceiver = new VmLiveTicker(scheduler, clock, now -> fresh(anchor, now, 42),
                sample -> self.get().close());
        self.set(closingReceiver);
        closingReceiver.start();
        equals(0, scheduler.pending.size(), "Closing from the receiver rearmed a timer in finally");
        require(scheduler.maxPending <= 1, "Exception/close path accumulated heartbeat callbacks");
    }

    private static void errorReportingMustNotStopTheUiHeartbeat() {
        for (int kind = 0; kind < 3; ++kind) {
            final int failureKind = kind;
            Clock clock = new Clock();
            Scheduler scheduler = new Scheduler(clock);
            AtomicInteger attempts = new AtomicInteger(), reports = new AtomicInteger(), received = new AtomicInteger();
            VmLiveProgress anchor = observation(1, 1000, 1000, 42, true, true, false, -1, "RUNNING");
            VmLiveTicker ticker = new VmLiveTicker(scheduler, clock, now -> {
                if (attempts.incrementAndGet() == 1) throw new IllegalStateException("injected sample failure");
                return fresh(anchor, now, 42);
            }, sample -> received.incrementAndGet(), failure -> {
                reports.incrementAndGet();
                if (failureKind == 0) throw new IllegalStateException("injected logger failure");
                if (failureKind == 1) throw new LinkageError("injected logger linkage failure");
                throw new OutOfMemoryError("injected logger allocation failure");
            });
            try {
                ticker.start();
                equals(1, reports.get(), "Failed observation was not reported once");
                equals(1, scheduler.pending.size(), "Error reporter prevented heartbeat scheduling");
                scheduler.runNext();
                equals(1, received.get(), "Error reporter prevented the next valid observation");
                equals(1, scheduler.pending.size(), "Logger recovery duplicated the timer");
            } finally {
                ticker.close();
            }
        }
    }

    private static void rejectedOrPartiallyQueuedTimerCanRestartWithoutDuplicates() {
        for (boolean afterEnqueue : new boolean[]{false, true}) {
            Clock clock = new Clock();
            Scheduler recorded = new Scheduler(clock);
            AtomicInteger posts = new AtomicInteger(), reports = new AtomicInteger(), received = new AtomicInteger();
            VmLiveTicker.Scheduler rejecting = new VmLiveTicker.Scheduler() {
                @Override public void postDelayed(Runnable action, long delay) {
                    if (posts.incrementAndGet() == 1) {
                        if (afterEnqueue) recorded.postDelayed(action, delay);
                        throw new RejectedExecutionException("injected scheduler rejection");
                    }
                    recorded.postDelayed(action, delay);
                }
                @Override public void removeCallbacks(Runnable action) { recorded.removeCallbacks(action); }
            };
            VmLiveProgress anchor = observation(1, 1000, 1000, 42, true, true, false, -1, "RUNNING");
            VmLiveTicker ticker = new VmLiveTicker(rejecting, clock, now -> fresh(anchor, now, 42),
                    sample -> received.incrementAndGet(), failure -> {
                        reports.incrementAndGet();
                        throw new OutOfMemoryError("injected logger failure during scheduler cleanup");
                    });
            try {
                ticker.start();
                equals(1, received.get(), "Schedule failure prevented the already accepted observation");
                equals(1, reports.get(), "Schedule failure was not reported");
                equals(0, recorded.pending.size(), "Failed scheduler left a partially queued heartbeat behind");
                ticker.start();
                equals(2, received.get(), "Rejected heartbeat could not restart");
                equals(1, recorded.pending.size(), "Restart added a duplicate to a partially queued timer");
                recorded.runNext();
                equals(3, received.get(), "Restart did not deliver its next heartbeat");
                equals(1, recorded.pending.size(), "Recovered scheduler duplicated the next timer");
                require(recorded.maxPending <= 1, "Schedule failure/restart accumulated callbacks");
            } finally {
                ticker.close();
            }
        }
    }

    private static void staleCallbacksCannotRearmAfterRestartOrFailedCancellation() {
        for (boolean failCancellation : new boolean[]{false, true}) {
            Clock clock = new Clock();
            Scheduler recorded = new Scheduler(clock);
            AtomicInteger cancellations = new AtomicInteger(), reports = new AtomicInteger(), received = new AtomicInteger();
            VmLiveTicker.Scheduler scheduler = new VmLiveTicker.Scheduler() {
                @Override public void postDelayed(Runnable action, long delay) { recorded.postDelayed(action, delay); }
                @Override public void removeCallbacks(Runnable action) {
                    if (failCancellation && cancellations.incrementAndGet() == 1)
                        throw new IllegalStateException("injected cancellation failure");
                    recorded.removeCallbacks(action);
                }
            };
            VmLiveProgress anchor = observation(1, 1000, 1000, 42, true, true, false, -1, "RUNNING");
            VmLiveTicker ticker = new VmLiveTicker(scheduler, clock, now -> fresh(anchor, now, 42),
                    sample -> received.incrementAndGet(), failure -> reports.incrementAndGet());
            try {
                ticker.start();
                Runnable previouslyQueued = recorded.pending.get(0).action();
                ticker.stop();
                ticker.start();
                equals(2, received.get(), "Restart did not deliver one current observation");
                if (failCancellation) {
                    equals(1, reports.get(), "Failed cancellation was not reported");
                    recorded.runNext(); // The scheduler retained an old callback; it must be inert.
                } else previouslyQueued.run();
                equals(2, received.get(), "Stale callback became live again after restart");
                equals(1, recorded.pending.size(), "Stale callback rearmed an extra timer");
                recorded.runNext();
                equals(3, received.get(), "Valid replacement heartbeat was lost");
                equals(1, recorded.pending.size(), "Replacement heartbeat did not remain singular");
            } finally {
                ticker.close();
            }
            equals(0, recorded.pending.size(), "Final close retained a current callback");
        }
    }

    private static void receiverMayRestartWithoutTheOldTickSchedulingAgain() {
        Clock clock = new Clock();
        Scheduler scheduler = new Scheduler(clock);
        AtomicInteger received = new AtomicInteger();
        AtomicReference<VmLiveTicker> self = new AtomicReference<>();
        VmLiveProgress anchor = observation(1, 1000, 1000, 42, true, true, false, -1, "RUNNING");
        VmLiveTicker ticker = new VmLiveTicker(scheduler, clock, now -> fresh(anchor, now, 42), sample -> {
            if (received.incrementAndGet() == 1) {
                self.get().stop();
                self.get().start();
            }
        });
        self.set(ticker);
        try {
            ticker.start();
            equals(2, received.get(), "Receiver-driven restart did not publish new state");
            equals(1, scheduler.pending.size(), "Old callback finally rearmed after receiver-driven restart");
            scheduler.runNext();
            equals(3, received.get(), "Restarted callback did not continue");
            equals(1, scheduler.pending.size(), "Receiver-driven restart duplicated future callbacks");
            require(scheduler.maxPending <= 1, "Reentrant start/stop accumulated timers");
        } finally {
            ticker.close();
        }
    }

    public static void main(String[] args) throws Exception {
        equals(700, VmLiveTicker.INTERVAL_MS, "Unexpected live heartbeat interval");
        frozenSourceClocksAdvanceWithoutDuplicateTimers();
        blockedWorkerAndDiagnosticDoNotBlockHeartbeat();
        forcedNotificationsDoNotShortenRateWindows();
        replacementEndAndCloseDoNotLeakOldProgress();
        failuresAndReceiverShutdownLeaveSchedulingConsistent();
        errorReportingMustNotStopTheUiHeartbeat();
        rejectedOrPartiallyQueuedTimerCanRestartWithoutDuplicates();
        staleCallbacksCannotRearmAfterRestartOrFailedCancellation();
        receiverMayRestartWithoutTheOldTickSchedulingAgain();
        System.out.println("VM_LIVE_TICKER_PASS checks=" + checks
                + " interval_ms=700 frozen_source=1 blocked_owner=1 blocked_publisher=1"
                + " forced_notifications=5000 pending_timer_bound=1 rate_window=1 pause_resume=1"
                + " replacement=1 end_freeze=1 close=1 failure_recovery=1 logger_failure=1"
                + " scheduler_rejection=1 partial_schedule_cleanup=1 stale_callback=1"
                + " cancellation_failure=1 reentrant_restart=1");
    }
}
