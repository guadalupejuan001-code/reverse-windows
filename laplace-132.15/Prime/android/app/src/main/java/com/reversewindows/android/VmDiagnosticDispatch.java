package com.reversewindows.android;

import java.util.concurrent.Executor;
import java.util.concurrent.Executors;
import java.util.concurrent.RejectedExecutionException;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.ScheduledFuture;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;

/** Captures on the VM owner thread; publishes immutable snapshots on a separate thread. */
final class VmDiagnosticDispatch implements AutoCloseable {
    private final Executor owner;
    private final ScheduledExecutorService publisher;
    private final AtomicBoolean captureQueued = new AtomicBoolean();
    private final AtomicBoolean closed = new AtomicBoolean();
    private final Object latestLock = new Object();
    private PendingSlot latest;
    private ScheduledFuture<?> periodic;

    private record PendingPublication(Runnable work, Runnable discarded) {}
    private static final class PendingSlot {
        PendingPublication publication;
        PendingSlot(PendingPublication publication) { this.publication = publication; }
    }

    VmDiagnosticDispatch(Executor owner) {
        this(owner, Executors.newSingleThreadScheduledExecutor(
                task -> new Thread(task, "reverse-windows-diagnostic")));
    }

    VmDiagnosticDispatch(Executor owner, ScheduledExecutorService publisher) {
        this.owner = owner;
        this.publisher = publisher;
    }

    void start(long intervalMs, Runnable capture) {
        if (intervalMs <= 0 || periodic != null) throw new IllegalArgumentException("Diagnostic cadence");
        periodic = publisher.scheduleWithFixedDelay(() -> {
            if (closed.get() || !captureQueued.compareAndSet(false, true)) return;
            try {
                owner.execute(() -> {
                    try {
                        if (!closed.get()) capture.run();
                    } finally {
                        captureQueued.set(false);
                    }
                });
            } catch (RejectedExecutionException stopped) {
                captureQueued.set(false);
            }
        }, intervalMs, intervalMs, TimeUnit.MILLISECONDS);
    }

    boolean publish(Runnable work) {
        PendingSlot submitted = new PendingSlot(new PendingPublication(work, () -> {}));
        PendingPublication obsolete = null;
        synchronized (latestLock) {
            if (closed.get()) return false;
            try {
                publisher.execute(() -> publishPending(submitted));
            } catch (RejectedExecutionException stopped) {
                submitted.publication = null;
                return false;
            } catch (RuntimeException | Error failed) {
                // A scheduler may enqueue before thread startup/allocation fails.
                // Such a drain must never consume the caller's rejected lease.
                submitted.publication = null;
                throw failed;
            }
            // An explicit publication is an ordering fence. An ordinary sample
            // captured after it must not reuse a drain queued before it, which
            // would publish the later sample first and roll checkpoints back.
            if (latest != null) {
                obsolete = latest.publication;
                latest.publication = null;
                latest = null;
            }
        }
        discard(obsolete);
        return true;
    }

    /**
     * Keeps at most one pending ordinary observation in addition to the active
     * publication. Explicit stop/error/export work uses publish() and keeps FIFO.
     * A true return transfers ownership to this dispatcher, including after an
     * obsolete observation's cleanup fails; false leaves ownership with the caller.
     */
    boolean publishLatest(Runnable work, Runnable discarded) {
        PendingPublication replacement = new PendingPublication(work, discarded);
        PendingPublication obsolete;
        synchronized (latestLock) {
            if (closed.get()) return false;
            obsolete = latest == null ? null : latest.publication;
            if (latest == null) {
                PendingSlot slot = new PendingSlot(replacement);
                latest = slot;
                try {
                    publisher.execute(() -> publishPending(slot));
                } catch (RejectedExecutionException stopped) {
                    slot.publication = null;
                    latest = null;
                    return false;
                } catch (RuntimeException | Error failed) {
                    slot.publication = null;
                    latest = null;
                    throw failed;
                }
            } else latest.publication = replacement;
        }
        discard(obsolete);
        return true;
    }

    private static void discard(PendingPublication obsolete) {
        if (obsolete != null) {
            try {
                obsolete.discarded().run();
            } catch (RuntimeException | LinkageError | OutOfMemoryError ignored) {
                // This failure belongs to the obsolete observation. Propagating
                // it would tell the caller to release the accepted replacement.
            }
        }
    }

    private void publishPending(PendingSlot slot) {
        PendingPublication publication;
        synchronized (latestLock) {
            publication = slot.publication;
            slot.publication = null;
            if (latest == slot) latest = null;
        }
        if (publication != null) publication.work().run();
    }

    @Override public void close() {
        if (!closed.compareAndSet(false, true)) return;
        if (periodic != null) periodic.cancel(false);
        // Queued publications own independent native snapshot leases. Let their finally
        // blocks release those leases; never interrupt a write or wait on the VM thread.
        publisher.shutdown();
    }
}
