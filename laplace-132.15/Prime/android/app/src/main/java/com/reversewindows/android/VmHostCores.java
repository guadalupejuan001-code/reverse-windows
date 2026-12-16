package com.reversewindows.android;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/**
 * Where and how fast Android ran the VM threads during the session: time each
 * frequency policy spent at each frequency, and CPU time of the VM threads by
 * the core they last ran on. Read-only; every file is optional. Accessed on
 * the VM thread.
 */
final class VmHostCores {
    private static final int MAX_CPUS = 64;
    private static final long TICK_MS = 10;  // USER_HZ is 100 on Android kernels.

    private static final class Policy {
        final File states;
        final String cpus;
        final long maxKhz;
        long[] khz = {}, base = {}, now = {};

        Policy(File directory, String cpus, long maxKhz) {
            states = new File(directory, "stats/time_in_state");
            this.cpus = cpus;
            this.maxKhz = maxKhz;
        }
    }

    private final File cpufreq, tasks;
    private Policy[] policies;
    private int[] tids = {};
    private long[] ticks = {};
    private final long[] ticksByCpu = new long[MAX_CPUS];
    private int highestCpu = -1;
    private long samples;

    VmHostCores() {
        this(new File("/sys/devices/system/cpu/cpufreq"), new File("/proc/self/task"));
    }

    VmHostCores(File cpufreq, File tasks) {
        this.cpufreq = cpufreq;
        this.tasks = tasks;
    }

    /** The VM thread and its lanes. A thread keeps its account while it stays in the list. */
    void threads(int[] current) {
        if (current == null) current = new int[0];
        long[] kept = new long[current.length];
        for (int i = 0; i < current.length; ++i) {
            kept[i] = -1;
            for (int j = 0; j < tids.length; ++j) if (tids[j] == current[i]) kept[i] = ticks[j];
        }
        tids = current.clone();
        ticks = kept;
    }

    void sample() {
        ++samples;
        samplePolicies();
        for (int i = 0; i < tids.length; ++i) sampleThread(i);
    }

    private void samplePolicies() {
        if (policies == null) policies = discover();
        for (Policy policy : policies) {
            List<long[]> rows = new ArrayList<>();
            try (BufferedReader reader = new BufferedReader(new FileReader(policy.states))) {
                for (String line = reader.readLine(); line != null; line = reader.readLine()) {
                    String[] fields = line.trim().split("\\s+");
                    if (fields.length >= 2) rows.add(new long[]{Long.parseLong(fields[0]), Long.parseLong(fields[1])});
                }
            } catch (IOException | SecurityException | NumberFormatException unavailable) {
                continue;
            }
            long[] khz = new long[rows.size()], now = new long[rows.size()];
            for (int i = 0; i < khz.length; ++i) {
                khz[i] = rows.get(i)[0];
                now[i] = rows.get(i)[1];
            }
            // A changed table (hotplug, a new governor) starts a new account.
            if (!Arrays.equals(khz, policy.khz)) {
                policy.khz = khz;
                policy.base = now;
            }
            policy.now = now;
        }
    }

    private Policy[] discover() {
        List<Policy> found = new ArrayList<>();
        try {
            File[] entries = cpufreq.listFiles((dir, name) -> name.startsWith("policy"));
            if (entries != null) {
                Arrays.sort(entries);
                for (File entry : entries) {
                    String cpus = line(new File(entry, "related_cpus"));
                    long max = number(line(new File(entry, "cpuinfo_max_freq")));
                    if (cpus != null)
                        found.add(new Policy(entry, cpus.replaceAll("[^0-9 ,-]", "").trim().replace(' ', ','), max));
                }
            }
        } catch (SecurityException unavailable) {
            // Some Android kernels expose no frequency policy to apps.
        }
        return found.toArray(new Policy[0]);
    }

    private void sampleThread(int index) {
        String stat = line(new File(tasks, tids[index] + "/stat"));
        if (stat == null) return;
        // The command name may hold spaces and parentheses; fields resume after its last ')'.
        int end = stat.lastIndexOf(')');
        if (end < 0 || end + 2 > stat.length()) return;
        String[] fields = stat.substring(end + 2).split(" ");
        // After the command: state is field 3, utime 14, stime 15 and processor 39.
        if (fields.length <= 36) return;
        long now = number(fields[11]) + number(fields[12]);
        int cpu = (int) number(fields[36]);
        if (now < 0 || cpu < 0 || cpu >= MAX_CPUS) return;
        long before = ticks[index];
        ticks[index] = now;
        if (before < 0 || now <= before) return;
        ticksByCpu[cpu] += now - before;
        highestCpu = Math.max(highestCpu, cpu);
    }

    private static String line(File file) {
        try (BufferedReader reader = new BufferedReader(new FileReader(file))) {
            return reader.readLine();
        } catch (IOException | SecurityException unavailable) {
            return null;
        }
    }

    private static long number(String text) {
        try {
            return text == null ? -1 : Long.parseLong(text.trim());
        } catch (NumberFormatException invalid) {
            return -1;
        }
    }

    /** One JSON object: milliseconds by frequency for each policy, and VM-thread CPU time by core. */
    String json() {
        StringBuilder out = new StringBuilder(512);
        out.append("{\"samples\":").append(samples).append(",\"vm_threads\":").append(tids.length)
                .append(",\"vm_cpu_ms_by_core\":[");
        for (int cpu = 0; cpu <= highestCpu; ++cpu) {
            if (cpu > 0) out.append(',');
            out.append(ticksByCpu[cpu] * TICK_MS);
        }
        out.append("],\"policies\":[");
        boolean first = true;
        if (policies != null) {
            for (Policy policy : policies) {
                if (!first) out.append(',');
                first = false;
                out.append("{\"cpus\":\"").append(policy.cpus).append("\",\"max_khz\":").append(policy.maxKhz)
                        .append(",\"ms_by_khz\":{");
                boolean firstState = true;
                for (int i = 0; i < policy.khz.length && i < policy.now.length && i < policy.base.length; ++i) {
                    long ms = (policy.now[i] - policy.base[i]) * TICK_MS;
                    if (ms <= 0) continue;
                    if (!firstState) out.append(',');
                    firstState = false;
                    out.append('"').append(policy.khz[i]).append("\":").append(ms);
                }
                out.append("}}");
            }
        }
        return out.append("]}").toString();
    }
}
