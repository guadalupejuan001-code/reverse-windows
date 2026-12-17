package com.reversewindows.android;

public final class VmBusPolicyTest {
    private static int scenarios;

    private static void check(boolean value, String message) {
        ++scenarios;
        if (!value) throw new AssertionError(message);
    }

    /** Runs whole windows; lanes and the VM thread retire the given steps per second. */
    private static void run(VmBusPolicy policy, int windows, long lanesRate, long aloneRate) {
        final long slice = 5_000_000L;
        for (int w = 0; w < windows; ++w) {
            for (long done = 0; done < VmBusPolicy.WINDOW_NS; done += slice) {
                long rate = policy.coordinator() ? aloneRate : lanesRate;
                policy.record(slice, rate * slice / 1_000_000_000L);
            }
        }
    }

    public static void main(String[] args) {
        VmBusPolicy policy = new VmBusPolicy();
        check(policy.inTrial() && !policy.coordinator(), "A session must start a trial on the lanes");
        // Lanes, alone, alone, lanes, twice: both modes get the same windows and the same drift.
        boolean[] expected = {false, true, true, false, false, true, true, false};
        for (boolean alone : expected) {
            check(policy.coordinator() == alone, "Trial windows must alternate as lanes, alone, alone, lanes");
            run(policy, 1, 1_000_000L, 2_000_000L);
        }
        check(!policy.inTrial() && policy.coordinator() && policy.trials() == 1 && policy.changes() == 1,
                "The faster VM thread must run after the trial");
        check(policy.lastLanesRate() == 1_000_000L && policy.lastAloneRate() == 2_000_000L,
                "A trial must report steps per second for each mode");
        check(policy.json().contains("\"mode\":\"vm_thread\"") && policy.json().contains("\"phase\":\"settled\"")
                && policy.json().contains("\"lanes_steps\":60000000")
                && policy.json().contains("\"vm_thread_steps\":120000000"),
                "The report must carry the mode, the phase and the totals: " + policy.json());

        // Stopped or idle slices are not evidence.
        String before = policy.json();
        policy.record(0, 100);
        policy.record(5_000_000L, 0);
        policy.record(-1, -1);
        check(policy.json().equals(before), "A slice without time or steps changed the account");

        // The choice holds for the settled period, then a new trial starts.
        long settledWindows = VmBusPolicy.SETTLED_NS / VmBusPolicy.WINDOW_NS;
        run(policy, (int) settledWindows - 1, 1_000_000L, 2_000_000L);
        check(!policy.inTrial() && policy.coordinator(), "The choice changed before the settled period ended");
        run(policy, 1, 1_000_000L, 2_000_000L);
        check(policy.inTrial() && !policy.coordinator(), "A new trial must start after the settled period");

        // Within the margin the mode in use stays; a clear win for the lanes switches back.
        run(policy, VmBusPolicy.TRIAL_WINDOWS, 1_020_000L, 1_000_000L);
        check(!policy.inTrial() && policy.coordinator() && policy.trials() == 2 && policy.changes() == 1,
                "A difference inside the margin replaced the mode in use");
        run(policy, (int) settledWindows, 1_020_000L, 1_000_000L);
        run(policy, VmBusPolicy.TRIAL_WINDOWS, 1_500_000L, 1_000_000L);
        check(!policy.inTrial() && !policy.coordinator() && policy.trials() == 3 && policy.changes() == 2,
                "Clearly faster lanes must take the bus back");

        // Equal modes never leave the lanes.
        VmBusPolicy equal = new VmBusPolicy();
        run(equal, VmBusPolicy.TRIAL_WINDOWS, 1_000_000L, 1_000_000L);
        check(!equal.inTrial() && !equal.coordinator() && equal.changes() == 0, "Equal rates left the lanes");
        check(equal.json().contains("\"mode\":\"lanes\""), "The report must name the lanes: " + equal.json());

        // Match the two measured phases: a fast firmware workload then
        // a slower one that benefits from using the VM thread.
        VmBusPolicy changing = new VmBusPolicy();
        run(changing, VmBusPolicy.TRIAL_WINDOWS, 14_000_000L, 12_000_000L);
        check(!changing.coordinator() && !changing.inTrial(), "Firmware should settle on lanes");
        run(changing, 1, 900_000L, 3_400_000L);
        check(changing.inTrial(), "A sustained drop should prompt a new trial");
        run(changing, VmBusPolicy.TRIAL_WINDOWS, 900_000L, 3_400_000L);
        check(changing.coordinator() && !changing.inTrial(), "A fresh measurement should pick the VM thread");

        System.out.println("VM_BUS_POLICY_PASS scenarios=" + scenarios);
    }
}
