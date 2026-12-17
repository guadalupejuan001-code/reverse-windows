package com.reversewindows.android;

public final class VmRamMaintenanceTest {
    private static void require(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }

    private static void crossingBetweenAndroidSamples(long needsPreparationAt, String scenario) {
        final long androidSampleAt = 10_000;
        long now = 0;
        int checks = 0;
        // At t=0 the resident threshold has not been reached, or the reserve is full.
        // Guest execution changes that condition just after an eligibility check.
        do {
            now += VmRamMaintenance.delayMillis(true, false, androidSampleAt - now);
            checks++;
            require(now < androidSampleAt, scenario + " waited for the Android sample");
        } while (now < needsPreparationAt);
        require(now - needsPreparationAt < 250, scenario + " missed the eligibility window");
        require(checks <= (now + 249) / 250, "Idle checks must be bounded to four per second");
        require(VmRamMaintenance.delayMillis(true, true, androidSampleAt - now) == 50,
                "Eligible preparation must retain its existing batch cadence");
    }

    public static void main(String[] args) {
        crossingBetweenAndroidSamples(1, "Initial threshold crossing");
        crossingBetweenAndroidSamples(2_001, "Guest invalidates prepared copies");
        require(VmRamMaintenance.delayMillis(true, false, 24) == 24,
                "Eligibility checks must not delay an earlier Android sample");
        require(VmRamMaintenance.delayMillis(true, true, 24) == 24,
                "Preparation batches must not delay an earlier Android sample");
        require(VmRamMaintenance.delayMillis(false, false, 10_000) == 10_000,
                "Paused guests must not poll preparation");
        require(VmRamMaintenance.delayMillis(false, true, 10_000) == 10_000,
                "A stale preparing flag must not poll while paused");
        require(VmRamMaintenance.delayMillis(true, false, -1) == 0,
                "An overdue Android sample must run immediately");
        long now = 2_000, budget = 8_000_000, sampleDue = now + 1;
        require(VmRamMaintenance.canJoinTurn(4_000_000, budget, now, now, sampleDue),
                "A due callback fits with exactly 4 ms available");
        require(!VmRamMaintenance.canJoinTurn(4_000_001, budget, now, now, sampleDue),
                "RAM work must keep its turn when the current turn lacks headroom");
        require(!VmRamMaintenance.canJoinTurn(0, budget, now, now + 1, sampleDue),
                "A turn must not run RAM work before it is due");
        require(!VmRamMaintenance.canJoinTurn(0, budget, now, now, now),
                "A due Android pressure sample keeps its own callback");
        require(!VmRamMaintenance.canJoinTurn(0, budget, now, Long.MAX_VALUE, sampleDue),
                "An unscheduled callback must not join a turn");
        System.out.println("VM_RAM_MAINTENANCE_PASS threshold=1 invalidation=1 paused=1 sample_deadline=1");
    }
}
