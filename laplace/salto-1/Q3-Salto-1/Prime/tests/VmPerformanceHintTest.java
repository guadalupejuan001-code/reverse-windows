package com.reversewindows.android;

import java.util.Arrays;

public final class VmPerformanceHintTest {
    private static final int VM = 100;
    private static final int WORKER = 101;

    private static void check(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }

    private static void expect(VmPerformanceHint hint, VmPerformanceHint.State state, int threads) {
        check(hint.state() == state, "Expected " + state + ", got " + hint.state());
        check(hint.threadCount() == threads, state + " should have " + threads + " threads");
    }

    private static final class Platform implements VmPerformanceHint.Factory {
        boolean denyAll;
        boolean denyGroup;
        boolean denyLeader;
        boolean failUpdate;
        boolean failReport;
        FakeSession session;

        @Override
        public VmPerformanceHint.Session open(int[] tids) {
            if (denyAll || denyGroup && tids.length > 1 || denyLeader && tids.length == 1) return null;
            session = new FakeSession(tids);
            return session;
        }

        private final class FakeSession implements VmPerformanceHint.Session {
            int[] tids;
            long lastReport;
            boolean closed;

            FakeSession(int[] tids) { this.tids = tids.clone(); }

            @Override
            public void setThreads(int[] current) {
                check(!closed, "A closed session should not be updated");
                if (failUpdate) throw new IllegalStateException("session retired");
                if (denyGroup && current.length > 1) throw new IllegalArgumentException("workers rejected");
                tids = current.clone();
            }

            @Override
            public void report(long duration) {
                check(!closed, "A closed session should not receive work");
                if (failReport) throw new IllegalStateException("session retired");
                lastReport = duration;
            }

            @Override
            public void close() {
                check(!closed, "A session should be closed once");
                closed = true;
            }
        }
    }

    private static void activeGroup() {
        Platform platform = new Platform();
        VmPerformanceHint hint = new VmPerformanceHint(platform, true);
        hint.attach(VM, new int[]{VM, WORKER});
        expect(hint, VmPerformanceHint.State.ACTIVE, 2);
        Platform.FakeSession original = platform.session;
        check(Arrays.equals(original.tids, new int[]{VM, WORKER}), "Group should contain each TID once");
        hint.attach(VM, new int[]{VM, WORKER});
        check(platform.session == original && !original.closed, "Unchanged TIDs should reuse the session");
        hint.report(5_000_000);
        check(hint.reports() == 1 && original.lastReport == 5_000_000, "Actual duration should reach Android");
    }

    private static void fallbackOnCreation() {
        Platform platform = new Platform();
        platform.denyGroup = true;
        VmPerformanceHint hint = new VmPerformanceHint(platform, false);
        hint.attach(VM, new int[]{VM, WORKER});
        expect(hint, VmPerformanceHint.State.VM_THREAD_ONLY, 1);
        Platform.FakeSession fallback = platform.session;
        check(Arrays.equals(fallback.tids, new int[]{VM}), "Initial fallback should contain the VM TID");
        platform.denyGroup = false;
        hint.attach(VM, new int[]{VM, WORKER});
        expect(hint, VmPerformanceHint.State.ACTIVE, 2);
        check(fallback.closed && platform.session != fallback, "Older API should reopen on a thread change");
    }

    private static void keepLeaderAfterUpdateFailure() {
        Platform platform = new Platform();
        VmPerformanceHint hint = new VmPerformanceHint(platform, true);
        hint.attach(VM, new int[]{VM});
        expect(hint, VmPerformanceHint.State.ACTIVE, 1);
        Platform.FakeSession leader = platform.session;
        platform.denyGroup = true;
        hint.attach(VM, new int[]{VM, WORKER});
        expect(hint, VmPerformanceHint.State.VM_THREAD_ONLY, 1);
        check(platform.session == leader && !leader.closed &&
                Arrays.equals(leader.tids, new int[]{VM}), "Rejected update should preserve the working leader");
        hint.report(6_000_000);
        check(hint.reports() == 1 && leader.lastReport == 6_000_000, "Fallback should keep reporting");
        platform.denyGroup = false;
        hint.attach(VM, new int[]{VM, WORKER});
        expect(hint, VmPerformanceHint.State.ACTIVE, 2);
        check(platform.session == leader && Arrays.equals(leader.tids, new int[]{VM, WORKER}),
                "Accepted update should promote without replacing the working session");
    }

    private static void denialAndReportFailure() {
        Platform platform = new Platform();
        platform.denyAll = true;
        VmPerformanceHint hint = new VmPerformanceHint(platform, true);
        hint.attach(VM, new int[]{VM, WORKER});
        expect(hint, VmPerformanceHint.State.NOT_GRANTED, 0);
        hint.report(1);
        check(platform.session == null && hint.reports() == 0, "Denied request should not report duration");

        platform.denyAll = false;
        hint.attach(VM, new int[]{VM, WORKER});
        expect(hint, VmPerformanceHint.State.ACTIVE, 2);
        Platform.FakeSession failed = platform.session;
        platform.failReport = true;
        hint.report(1);
        expect(hint, VmPerformanceHint.State.REPORT_FAILED, 0);
        check(failed.closed && hint.reports() == 0, "Failed report should close the session without incrementing");
    }

    private static void reopenLeaderAfterRetiredGroup() {
        Platform platform = new Platform();
        VmPerformanceHint hint = new VmPerformanceHint(platform, true);
        hint.attach(VM, new int[]{VM, WORKER});
        Platform.FakeSession retired = platform.session;
        platform.failUpdate = true;
        hint.attach(VM, new int[]{VM, WORKER, 102});
        expect(hint, VmPerformanceHint.State.VM_THREAD_ONLY, 1);
        check(retired.closed && platform.session != retired
                && Arrays.equals(platform.session.tids, new int[]{VM}), "Retired group should reopen with the VM thread");
    }

    private static void suspendAndRecover(VmPerformanceHint.State reason) {
        Platform platform = new Platform();
        VmPerformanceHint hint = new VmPerformanceHint(platform, true);
        hint.attach(VM, new int[]{VM, WORKER});
        expect(hint, VmPerformanceHint.State.ACTIVE, 2);
        Platform.FakeSession previous = platform.session;
        hint.suspend(reason);
        expect(hint, reason, 0);
        hint.report(1);
        check(previous.closed && hint.reports() == 0, "Suspended session should not report");
        hint.attach(VM, new int[]{VM, WORKER});
        expect(hint, VmPerformanceHint.State.ACTIVE, 2);
        check(platform.session != previous, "Work should open a new session after suspension");
    }

    private static void coolingStartsWithLeader() {
        Platform platform = new Platform();
        VmPerformanceHint hint = new VmPerformanceHint(platform, true);
        hint.attach(VM, new int[]{WORKER});
        Platform.FakeSession hot = platform.session;
        hint.suspend(VmPerformanceHint.State.THERMAL);
        check(hot.closed && hint.requests() == 1, "Thermal suspension closes without asking again");
        hint.recoverAfterCooling(VM, new int[]{WORKER});
        expect(hint, VmPerformanceHint.State.VM_THREAD_ONLY, 1);
        Platform.FakeSession cooled = platform.session;
        check(hint.requests() == 2 && Arrays.equals(cooled.tids, new int[]{VM}),
                "The first request after cooling is for the VM thread");
        hint.attach(VM, new int[]{WORKER});
        expect(hint, VmPerformanceHint.State.ACTIVE, 2);
        check(hint.requests() == 2 && platform.session == cooled,
                "Adding workers can reuse the recovered session");
    }

    private static void coolingFallsBackToGroup() {
        Platform platform = new Platform();
        platform.denyLeader = true;
        VmPerformanceHint hint = new VmPerformanceHint(platform, false);
        hint.suspend(VmPerformanceHint.State.THERMAL_UNAVAILABLE);
        hint.recoverAfterCooling(VM, new int[]{WORKER});
        expect(hint, VmPerformanceHint.State.ACTIVE, 2);
        check(hint.requests() == 2 && Arrays.equals(platform.session.tids, new int[]{VM, WORKER}),
                "A refused leader does not prevent Android from accepting the full group");
    }

    private static void deniedCoolingCanRetry() {
        Platform platform = new Platform();
        platform.denyAll = true;
        VmPerformanceHint hint = new VmPerformanceHint(platform, true);
        hint.suspend(VmPerformanceHint.State.THERMAL);
        hint.recoverAfterCooling(VM, new int[]{WORKER});
        expect(hint, VmPerformanceHint.State.NOT_GRANTED, 0);
        check(hint.error().equals("create_session:null") && hint.requests() == 2,
                "Both refused requests are counted and the Android reply is retained");
        platform.denyAll = false;
        hint.attach(VM, new int[]{WORKER});
        expect(hint, VmPerformanceHint.State.ACTIVE, 2);
        check(hint.requests() == 3, "A later request can recover from the Android denial");
    }

    public static void main(String[] args) {
        expect(new VmPerformanceHint(VmPerformanceHint.State.API_UNAVAILABLE),
                VmPerformanceHint.State.API_UNAVAILABLE, 0);
        expect(new VmPerformanceHint(VmPerformanceHint.State.SERVICE_UNAVAILABLE),
                VmPerformanceHint.State.SERVICE_UNAVAILABLE, 0);
        activeGroup();
        fallbackOnCreation();
        keepLeaderAfterUpdateFailure();
        reopenLeaderAfterRetiredGroup();
        denialAndReportFailure();
        suspendAndRecover(VmPerformanceHint.State.IDLE);
        suspendAndRecover(VmPerformanceHint.State.THERMAL);
        coolingStartsWithLeader();
        coolingFallsBackToGroup();
        deniedCoolingCanRetry();
        System.out.println("VM_PERFORMANCE_HINT_PASS scenarios=12");
    }
}
