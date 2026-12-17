package com.reversewindows.android;

import android.annotation.TargetApi;
import android.content.Context;
import android.os.Build;
import android.os.PerformanceHintManager;
import android.os.PowerManager;
import android.os.Process;
import android.os.SystemClock;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.IOException;
/** Accessed on the VM thread. Android selects the physical CPU operating point. */
final class VmCpuPerformance {
    private final PowerManager power;
    private final VmPerformanceHint hints;
    private final VmBusPolicy bus = new VmBusPolicy();
    private final VmHostCores cores = new VmHostCores();
    private boolean busForced;
    private long nextSampleMs;
    private long nextThreadCheckMs;
    private long nextCoreThreadsMs;
    private int thermal = -1;
    private long lowKhz;
    private long highKhz;
    private int policies;

    VmCpuPerformance(Context context, long targetNs) {
        power = context.getSystemService(PowerManager.class);
        hints = Build.VERSION.SDK_INT >= 31
                ? AndroidHints.create(context, targetNs)
                : new VmPerformanceHint(VmPerformanceHint.State.API_UNAVAILABLE);
    }

    void sample(long now) {
        if (now < nextSampleMs) return;
        nextSampleMs = now + 1000;
        if (power != null && Build.VERSION.SDK_INT >= 29) {
            try {
                thermal = power.getCurrentThermalStatus();
            } catch (RuntimeException unavailable) {
                thermal = -1;
            }
        }
        if (hints.threadCount() > 0 && !thermalAllowsHint()) suspendForThermal();
        cores.sample();
        lowKhz = highKhz = 0;
        policies = 0;
        File root = new File("/sys/devices/system/cpu/cpufreq");
        try {
            File[] entries = root.listFiles((dir, name) -> name.startsWith("policy"));
            if (entries == null) return;
            for (File policy : entries) {
                long khz = readKhz(new File(policy, "cpuinfo_cur_freq"));
                if (khz <= 0) khz = readKhz(new File(policy, "scaling_cur_freq"));
                if (khz <= 0) continue;
                lowKhz = policies == 0 ? khz : Math.min(lowKhz, khz);
                highKhz = Math.max(highKhz, khz);
                ++policies;
            }
        } catch (SecurityException unavailable) {
            // Some Android kernels expose no per-policy frequency to apps.
        }
    }

    private static long readKhz(File file) {
        try (BufferedReader reader = new BufferedReader(new FileReader(file))) {
            return Long.parseLong(reader.readLine());
        } catch (IOException | SecurityException | NumberFormatException unavailable) {
            return 0;
        }
    }

    private boolean thermalAllowsHint() {
        return thermal >= 0 && thermal < PowerManager.THERMAL_STATUS_MODERATE;
    }

    VmHostPacing pacing() {
        if (thermal >= PowerManager.THERMAL_STATUS_CRITICAL) return VmHostPacing.CRITICAL;
        if (thermal >= PowerManager.THERMAL_STATUS_SEVERE) return VmHostPacing.SEVERE;
        if (thermal >= PowerManager.THERMAL_STATUS_MODERATE) return VmHostPacing.MODERATE;
        return VmHostPacing.NORMAL;
    }

    /**
     * Whether the VM thread alone runs the processors that share the bus in
     * the next slice: always under thermal pressure, otherwise by measurement.
     */
    boolean coordinatorForSharedBus() {
        busForced = pacing().useCoordinatorForSharedBus();
        return busForced || bus.coordinator();
    }

    /** A running slice retired guest steps under the last coordinatorForSharedBus(). */
    void retired(long elapsedNs, long steps) {
        if (!busForced) bus.record(elapsedNs, steps);
    }

    void beforeWork(long handle) {
        long now = SystemClock.elapsedRealtime();
        sample(now);
        if (now >= nextCoreThreadsMs) {
            nextCoreThreadsMs = now + 5000;
            try {
                cores.threads(NativeMachine.cpuThreadIds(handle));
            } catch (RuntimeException | LinkageError | OutOfMemoryError unavailable) {
                // The account of host cores is optional. Keep executing the guest.
            }
        }
        if (!hints.available()) return;
        if (!thermalAllowsHint()) {
            suspendForThermal();
            return;
        }
        if (now < nextThreadCheckMs) return;
        boolean coolingRecovery = hints.state() == VmPerformanceHint.State.THERMAL
                || hints.state() == VmPerformanceHint.State.THERMAL_UNAVAILABLE;
        try {
            int[] workers;
            try {
                workers = NativeMachine.cpuThreadIds(handle);
            } catch (RuntimeException | LinkageError unavailable) {
                workers = null;
            }
            int vmTid = Process.myTid();
            if (coolingRecovery) hints.recoverAfterCooling(vmTid, workers);
            else hints.attach(vmTid, workers);
            boolean checkSoon = hints.state() == VmPerformanceHint.State.ACTIVE
                    || coolingRecovery && hints.state() == VmPerformanceHint.State.VM_THREAD_ONLY;
            nextThreadCheckMs = now + (checkSoon ? 1000 : 10000);
        } catch (OutOfMemoryError unavailable) {
            // Android performance hints are optional. Keep executing the guest.
            nextThreadCheckMs = now + 10000;
        }
    }

    void report(long elapsedNs) {
        if (hints.threadCount() == 0) return;
        hints.report(elapsedNs);
        if (hints.state() == VmPerformanceHint.State.REPORT_FAILED)
            nextThreadCheckMs = SystemClock.elapsedRealtime() + 10000;
    }

    void pause() {
        hints.suspend(VmPerformanceHint.State.IDLE);
        nextThreadCheckMs = 0;
    }

    void retryOnForeground() {
        if (hints.available() && hints.threadCount() == 0) {
            nextSampleMs = 0;
            nextThreadCheckMs = 0;
        }
    }

    private void suspendForThermal() {
        VmPerformanceHint.State reason = thermal < 0
                ? VmPerformanceHint.State.THERMAL_UNAVAILABLE : VmPerformanceHint.State.THERMAL;
        if (hints.state() != reason) hints.suspend(reason);
        nextThreadCheckMs = 0;
    }

    record Snapshot(int thermal, long lowKhz, long highKhz, int policies, int hintThreads,
                    long hintRequests, long hintReports, String hintState, String hintError,
                    String busPolicy, String cores) {
        String diagnosticFields() {
            return ",\"android_thermal_status\":" + (thermal < 0 ? "null" : Integer.toString(thermal))
                    + ",\"host_cpu\":{\"readable_policies\":" + policies
                    + ",\"min_reported_khz\":" + (policies == 0 ? "null" : Long.toString(lowKhz))
                    + ",\"max_reported_khz\":" + (policies == 0 ? "null" : Long.toString(highKhz))
                    + ",\"hint_threads\":" + hintThreads
                    + ",\"hint_requests\":" + hintRequests
                    + ",\"hint_reports\":" + hintReports
                    + ",\"hint_state\":\"" + hintState + "\""
                    + ",\"hint_error\":\"" + hintError + "\""
                    + ",\"bus_policy\":" + busPolicy
                    + ",\"cores\":" + cores + "}";
        }
    }

    Snapshot snapshot() {
        return new Snapshot(thermal, lowKhz, highKhz, policies, hints.threadCount(),
                hints.requests(), hints.reports(), hints.state().name(), hints.error(),
                bus.json(), cores.json());
    }

    String diagnosticFields() {
        return snapshot().diagnosticFields();
    }

    @TargetApi(31)
    private static final class AndroidHints {
        static VmPerformanceHint create(Context context, long targetNs) {
            final PerformanceHintManager manager;
            try {
                manager = context.getSystemService(PerformanceHintManager.class);
            } catch (RuntimeException unavailable) {
                return new VmPerformanceHint(VmPerformanceHint.State.SERVICE_UNAVAILABLE);
            }
            if (manager == null)
                return new VmPerformanceHint(VmPerformanceHint.State.SERVICE_UNAVAILABLE);
            return new VmPerformanceHint(tids -> {
                PerformanceHintManager.Session session = manager.createHintSession(tids, targetNs);
                if (session == null) return null;
                return new VmPerformanceHint.Session() {
                    @Override @TargetApi(34)
                    public void setThreads(int[] threads) { session.setThreads(threads); }
                    @Override public void report(long elapsedNs) { session.reportActualWorkDuration(elapsedNs); }
                    @Override public void close() { session.close(); }
                };
            }, Build.VERSION.SDK_INT >= 34);
        }
    }
}
