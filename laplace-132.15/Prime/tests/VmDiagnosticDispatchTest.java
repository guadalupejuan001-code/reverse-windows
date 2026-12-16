package com.reversewindows.android;

import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.ScheduledThreadPoolExecutor;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicReference;

public final class VmDiagnosticDispatchTest {
    private static final AtomicInteger checks = new AtomicInteger();
    private static void require(boolean value, String message) {
        checks.incrementAndGet();
        if (!value) throw new AssertionError(message);
    }

    private static void await(CountDownLatch latch, String message) throws InterruptedException {
        require(latch.await(3, TimeUnit.SECONDS), message);
    }

    private static void slowPublicationLeavesWorkerAvailable() throws Exception {
        ExecutorService owner = Executors.newSingleThreadExecutor(task -> new Thread(task, "test-vm-owner"));
        VmDiagnosticDispatch dispatch = new VmDiagnosticDispatch(owner);
        CountDownLatch entered = new CountDownLatch(1), release = new CountDownLatch(1);
        CountDownLatch advanced = new CountDownLatch(1), finished = new CountDownLatch(1);
        AtomicInteger counter = new AtomicInteger(17);
        AtomicReference<Throwable> failure = new AtomicReference<>();
        try {
            owner.execute(() -> {
                final int snapshot = counter.get();
                dispatch.publish(() -> {
                    try {
                        require(Thread.currentThread().getName().equals("reverse-windows-diagnostic"),
                                "JSON/file publication used the VM owner thread");
                        entered.countDown();
                        await(release, "Publication was never released");
                        require(snapshot == 17 && counter.get() == 19,
                                "Captured values must remain stable while the worker advances");
                    } catch (Throwable error) {
                        failure.set(error);
                    } finally {
                        finished.countDown();
                    }
                });
            });
            await(entered, "Diagnostic executor did not start");
            owner.execute(() -> { counter.set(19); advanced.countDown(); });
            await(advanced, "Slow serialization blocked the VM owner queue");
            dispatch.close();
            require(!dispatch.publish(() -> { throw new AssertionError("Publication after close"); }),
                    "Closed diagnostic executor accepted a new snapshot lease");
            release.countDown();
            await(finished, "Close discarded an active publication before cleanup");
            if (failure.get() != null) throw new AssertionError(failure.get());
        } finally {
            release.countDown();
            dispatch.close();
            owner.shutdownNow();
        }
    }

    private static void periodicCaptureIsBoundedAndRunsOnOwner() throws Exception {
        ExecutorService owner = Executors.newSingleThreadExecutor(task -> new Thread(task, "test-vm-owner"));
        ScheduledExecutorService watchdog = Executors.newSingleThreadScheduledExecutor();
        CountDownLatch blocked = new CountDownLatch(1), releaseOwner = new CountDownLatch(1);
        CountDownLatch cadenceElapsed = new CountDownLatch(1), captured = new CountDownLatch(1);
        AtomicInteger queued = new AtomicInteger();
        AtomicReference<Throwable> failure = new AtomicReference<>();
        VmDiagnosticDispatch dispatch = new VmDiagnosticDispatch(action -> {
            queued.incrementAndGet();
            owner.execute(action);
        });
        try {
            owner.execute(() -> {
                blocked.countDown();
                try { releaseOwner.await(); }
                catch (InterruptedException stopped) { Thread.currentThread().interrupt(); }
            });
            await(blocked, "Owner queue did not block for cadence test");
            dispatch.start(5, () -> {
                try {
                    require(Thread.currentThread().getName().equals("test-vm-owner"),
                            "Native capture escaped the guest owner thread");
                } catch (Throwable error) { failure.set(error); }
                captured.countDown();
            });
            watchdog.schedule(cadenceElapsed::countDown, 70, TimeUnit.MILLISECONDS);
            await(cadenceElapsed, "Cadence watchdog did not run");
            require(queued.get() == 1, "Periodic diagnostics accumulated behind a busy VM worker");
            releaseOwner.countDown();
            await(captured, "Pending periodic capture was lost");
            if (failure.get() != null) throw new AssertionError(failure.get());
        } finally {
            dispatch.close();
            releaseOwner.countDown();
            owner.shutdownNow();
            watchdog.shutdownNow();
        }
    }

    private static void transitionsCoalesceWhilePublicationIsBlocked() throws Exception {
        final int transitions = 5000;
        ExecutorService owner = Executors.newSingleThreadExecutor(task -> new Thread(task, "test-vm-owner"));
        VmDiagnosticDispatch dispatch = new VmDiagnosticDispatch(owner);
        CountDownLatch entered = new CountDownLatch(1), release = new CountDownLatch(1);
        CountDownLatch queued = new CountDownLatch(1), published = new CountDownLatch(2);
        CountDownLatch explicit = new CountDownLatch(3);
        AtomicInteger live = new AtomicInteger(1), discarded = new AtomicInteger(), latestPublished = new AtomicInteger();
        AtomicReference<Throwable> failure = new AtomicReference<>();
        StringBuilder explicitOrder = new StringBuilder();
        try {
            require(dispatch.publishLatest(() -> {
                entered.countDown();
                try { await(release, "Slow active diagnostic was not released"); }
                catch (Throwable error) { failure.set(error); }
                finally { live.decrementAndGet(); published.countDown(); }
            }, () -> { live.decrementAndGet(); discarded.incrementAndGet(); }), "Active snapshot rejected");
            await(entered, "Active diagnostic did not block");
            owner.execute(() -> {
                try {
                    for (String operation : new String[]{"stop", "error", "export"}) {
                        require(dispatch.publish(() -> {
                            explicitOrder.append(operation).append(';'); explicit.countDown();
                        }), "Explicit publication was not preserved");
                    }
                    for (int index = 1; index <= transitions; ++index) {
                        final int value = index;
                        AtomicBoolean lease = new AtomicBoolean(true);
                        live.incrementAndGet();
                        require(dispatch.publishLatest(() -> {
                            try {
                                require(value == transitions, "An obsolete pending transition was published");
                                latestPublished.set(value);
                            } catch (Throwable error) { failure.set(error); }
                            finally {
                                if (!lease.compareAndSet(true, false))
                                    failure.set(new AssertionError("Accepted lease was released twice"));
                                live.decrementAndGet();
                                published.countDown();
                            }
                        }, () -> {
                            require(lease.compareAndSet(true, false), "Discarded lease was released twice");
                            live.decrementAndGet(); discarded.incrementAndGet();
                        }), "Ordinary transition rejected before shutdown");
                        require(live.get() <= 2, "Pending snapshots grew behind a blocked publisher");
                    }
                } catch (Throwable error) { failure.set(error); }
                finally { queued.countDown(); }
            });
            await(queued, "Many state transitions blocked the VM owner");
            if (failure.get() != null) throw new AssertionError(failure.get());
            require(live.get() == 2 && discarded.get() == transitions - 1,
                    "Coalescing did not immediately release all replaced native leases");
            dispatch.close();
            require(!dispatch.publishLatest(() -> {}, () -> {}), "Close accepted a new ordinary lease");
            release.countDown();
            await(published, "Shutdown lost an accepted active or latest observation");
            await(explicit, "Coalescing lost explicit stop/error/export work");
            require(live.get() == 0 && latestPublished.get() == transitions,
                    "Native leases survived publication or the latest transition was lost");
            require(explicitOrder.toString().equals("stop;error;export;"), "Explicit publications lost FIFO order");
            if (failure.get() != null) throw new AssertionError(failure.get());
        } finally {
            release.countDown(); dispatch.close(); owner.shutdownNow();
        }
    }

    private static void failedObsoleteCleanupDoesNotRejectAcceptedReplacement() throws Exception {
        VmDiagnosticDispatch dispatch = new VmDiagnosticDispatch(Runnable::run);
        CountDownLatch entered = new CountDownLatch(1), release = new CountDownLatch(1), published = new CountDownLatch(1);
        AtomicInteger discarded = new AtomicInteger();
        AtomicReference<Throwable> failure = new AtomicReference<>();
        try {
            require(dispatch.publish(() -> {
                entered.countDown();
                try { await(release, "Cleanup-failure blocker was not released"); }
                catch (Throwable error) { failure.set(error); }
            }), "Blocker rejected");
            await(entered, "Cleanup-failure blocker did not start");
            require(dispatch.publishLatest(() -> failure.set(new AssertionError("Discarded work executed")), () -> {
                discarded.incrementAndGet(); throw new IllegalStateException("injected obsolete cleanup failure");
            }), "Obsolete observation rejected");
            require(dispatch.publishLatest(published::countDown, () -> failure.set(new AssertionError("Replacement discarded"))),
                    "Cleanup failure reported an accepted replacement as rejected");
            require(discarded.get() == 1, "Obsolete cleanup not attempted");
            dispatch.close(); release.countDown();
            await(published, "Accepted replacement did not survive failed cleanup");
            if (failure.get() != null) throw new AssertionError(failure.get());
        } finally {
            release.countDown(); dispatch.close();
        }
    }

    private static void explicitPublicationFencesLaterCaptures() throws Exception {
        VmDiagnosticDispatch dispatch = new VmDiagnosticDispatch(Runnable::run);
        CountDownLatch entered = new CountDownLatch(1), release = new CountDownLatch(1), finished = new CountDownLatch(2);
        AtomicInteger discarded = new AtomicInteger();
        AtomicReference<Throwable> failure = new AtomicReference<>();
        StringBuilder order = new StringBuilder();
        try {
            require(dispatch.publish(() -> {
                entered.countDown();
                try { await(release, "Fence blocker was not released"); }
                catch (Throwable error) { failure.set(error); }
            }), "Fence blocker rejected");
            await(entered, "Fence blocker did not start");
            require(dispatch.publishLatest(() -> failure.set(new AssertionError("Obsolete sample B published")),
                    discarded::incrementAndGet), "Pending B rejected");
            require(dispatch.publish(() -> { order.append('C'); finished.countDown(); }), "Explicit C rejected");
            require(dispatch.publishLatest(() -> { order.append('D'); finished.countDown(); },
                    () -> failure.set(new AssertionError("Latest D discarded"))), "Latest D rejected");
            require(discarded.get() == 1, "Explicit fence retained obsolete B's lease");
            dispatch.close(); release.countDown();
            await(finished, "Fence lost accepted C or D");
            require(order.toString().equals("CD"), "Later capture D overtook explicit C and regressed checkpoint order");
            if (failure.get() != null) throw new AssertionError(failure.get());
        } finally {
            release.countDown(); dispatch.close();
        }
    }

    private static void partialEnqueueFailureDoesNotRetainRejectedLease() throws Exception {
        for (boolean ordinary : new boolean[]{true, false}) {
            AtomicBoolean failNext = new AtomicBoolean(true);
            ScheduledExecutorService publisher = new ScheduledThreadPoolExecutor(1) {
                @Override public void execute(Runnable action) {
                    super.execute(action);
                    if (failNext.compareAndSet(true, false))
                        throw new OutOfMemoryError("injected failure after enqueue");
                }
            };
            VmDiagnosticDispatch dispatch = new VmDiagnosticDispatch(Runnable::run, publisher);
            AtomicBoolean lease = new AtomicBoolean(true);
            AtomicInteger executed = new AtomicInteger();
            CountDownLatch drained = new CountDownLatch(1);
            try {
                boolean rejected = false;
                Runnable publication = () -> {
                    if (!lease.get()) executed.addAndGet(100);
                    executed.incrementAndGet();
                };
                try {
                    if (ordinary) dispatch.publishLatest(publication, () -> lease.set(false));
                    else dispatch.publish(publication);
                } catch (OutOfMemoryError expected) {
                    rejected = true;
                    lease.set(false); // Same caller ownership path as VmWorker's finally.
                }
                require(rejected, "Partial enqueue failure was hidden from the lease owner");
                require(dispatch.publish(drained::countDown), "Dispatcher failed to recover after enqueue failure");
                await(drained, "Partially enqueued drain blocked the publisher");
                require(executed.get() == 0, "Partially enqueued work consumed a rejected/released native lease");
            } finally {
                dispatch.close();
            }
        }
    }

    public static void main(String[] args) throws Exception {
        slowPublicationLeavesWorkerAvailable();
        periodicCaptureIsBoundedAndRunsOnOwner();
        transitionsCoalesceWhilePublicationIsBlocked();
        failedObsoleteCleanupDoesNotRejectAcceptedReplacement();
        explicitPublicationFencesLaterCaptures();
        partialEnqueueFailureDoesNotRetainRejectedLease();
        System.out.println("VM_DIAGNOSTIC_DISPATCH_PASS checks=" + checks.get()
                + " owner_available=1 immutable_values=1 cadence=1 bounded_queue=1 close=1"
                + " transitions=5000 pending_ordinary_bound=1 explicit_fifo=1 explicit_fence=1"
                + " obsolete_cleanup_failure=1 partial_enqueue_failure=1");
    }
}
