package com.reversewindows.android;

import java.util.Arrays;

/** Tracks a performance hint session owned by the VM worker thread. */
final class VmPerformanceHint {
    enum State {
        IDLE, API_UNAVAILABLE, SERVICE_UNAVAILABLE, THERMAL, THERMAL_UNAVAILABLE, ACTIVE,
        VM_THREAD_ONLY, NOT_GRANTED, REPORT_FAILED
    }

    interface Factory {
        Session open(int[] tids);
    }

    interface Session {
        void setThreads(int[] tids);
        void report(long elapsedNs);
        void close();
    }

    private static final int[] EMPTY = {};
    private final Factory factory;
    private final boolean canUpdate;
    private Session session;
    private int[] tids = EMPTY;
    private State state;
    private String error = "";
    private long requests;
    private long reports;

    VmPerformanceHint(State unavailable) {
        factory = null;
        canUpdate = false;
        state = unavailable;
    }

    VmPerformanceHint(Factory factory, boolean canUpdate) {
        this.factory = factory;
        this.canUpdate = canUpdate;
        state = State.IDLE;
    }

    void attach(int vmTid, int[] workerTids) {
        attach(vmTid, workerTids, false);
    }

    void recoverAfterCooling(int vmTid, int[] workerTids) {
        attach(vmTid, workerTids, true);
    }

    private void attach(int vmTid, int[] workerTids, boolean startWithVmThread) {
        if (factory == null) return;
        final int[] workers = withVmThread(vmTid, workerTids);
        error = "";
        if (startWithVmThread && workers.length > 1 && attachVmThread(vmTid)) {
            state = State.VM_THREAD_ONLY;
            return;
        }
        if (attachThreads(workers)) {
            state = State.ACTIVE;
            return;
        }

        final String workerError = error;
        if (!startWithVmThread && workers.length > 1 && attachVmThread(vmTid)) {
            state = State.VM_THREAD_ONLY;
            error = workerError;
            return;
        }

        closeSession();
        state = State.NOT_GRANTED;
    }

    private boolean attachThreads(int[] requested) {
        if (requested.length == 0) return false;
        if (session != null && Arrays.equals(tids, requested)) return true;
        if (session != null && canUpdate) {
            try {
                session.setThreads(requested);
                tids = requested;
                return true;
            } catch (RuntimeException failure) {
                error = "set_threads:" + failure.getClass().getSimpleName();
                return false;
            }
        }
        return openSession(requested);
    }

    private boolean attachVmThread(int vmTid) {
        final int[] lead = {vmTid};
        if (attachThreads(lead)) return true;
        if (!canUpdate || session == null) return false;
        closeSession();
        return openSession(lead);
    }

    private boolean openSession(int[] requested) {
        try {
            ++requests;
            final Session opened = factory.open(requested);
            if (opened == null) {
                error = "create_session:null";
                return false;
            }
            closeSession();
            session = opened;
            tids = requested;
            return true;
        } catch (RuntimeException failure) {
            error = "create_session:" + failure.getClass().getSimpleName();
            return false;
        }
    }

    private static int[] withVmThread(int vmTid, int[] workers) {
        if (vmTid <= 0) return EMPTY;
        if (workers == null || workers.length == 0) return new int[]{vmTid};
        final int[] unique = new int[workers.length + 1];
        unique[0] = vmTid;
        int count = 1;
        for (int worker : workers) {
            if (worker <= 0) continue;
            int index = 0;
            while (index < count && unique[index] != worker) ++index;
            if (index == count) unique[count++] = worker;
        }
        return Arrays.copyOf(unique, count);
    }

    void report(long elapsedNs) {
        if (session == null) return;
        try {
            session.report(elapsedNs);
            ++reports;
        } catch (RuntimeException failure) {
            error = "report:" + failure.getClass().getSimpleName();
            closeSession();
            state = State.REPORT_FAILED;
        }
    }

    void suspend(State reason) {
        if (factory == null) return;
        closeSession();
        state = reason;
        error = "";
    }

    private void closeSession() {
        if (session != null) {
            try {
                session.close();
            } catch (RuntimeException | OutOfMemoryError unavailable) {
                // Releasing an optional hint must not interrupt VM fault handling.
            }
        }
        session = null;
        tids = EMPTY;
    }

    boolean available() { return factory != null; }
    State state() { return state; }
    int threadCount() { return tids.length; }
    long requests() { return requests; }
    long reports() { return reports; }
    String error() { return error; }
}
