package com.reversewindows.android;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;

public final class VmHostCoresTest {
    private static int scenarios;

    private static void check(boolean value, String message) {
        ++scenarios;
        if (!value) throw new AssertionError(message);
    }

    private static void write(File file, String text) throws IOException {
        Files.createDirectories(file.getParentFile().toPath());
        Files.write(file.toPath(), text.getBytes(StandardCharsets.UTF_8));
    }

    /** A /proc/<pid>/task/<tid>/stat line with the given CPU ticks and last processor. */
    private static String stat(int tid, String name, long utime, long stime, int cpu) {
        StringBuilder line = new StringBuilder(tid + " (" + name + ") R");
        for (int field = 4; field <= 52; ++field) {
            line.append(' ');
            if (field == 14) line.append(utime);
            else if (field == 15) line.append(stime);
            else if (field == 39) line.append(cpu);
            else line.append(0);
        }
        return line.append('\n').toString();
    }

    public static void main(String[] args) throws IOException {
        File root = Files.createTempDirectory("vm-host-cores").toFile();
        File cpufreq = new File(root, "cpufreq"), tasks = new File(root, "task");
        write(new File(cpufreq, "policy0/related_cpus"), "0 1 2 3\n");
        write(new File(cpufreq, "policy0/cpuinfo_max_freq"), "1785600\n");
        write(new File(cpufreq, "policy0/stats/time_in_state"), "300000 100\n1785600 50\n");
        write(new File(cpufreq, "policy4/related_cpus"), "4 5 6\n");
        write(new File(cpufreq, "policy4/cpuinfo_max_freq"), "2496000\n");
        write(new File(cpufreq, "policy4/stats/time_in_state"), "633600 10\n2496000 0\n");
        write(new File(cpufreq, "policy7/related_cpus"), "7\n");
        write(new File(cpufreq, "policy7/cpuinfo_max_freq"), "2995200\n");
        // policy7 has no readable statistics.
        write(new File(tasks, "100/stat"), stat(100, "vm) (thread", 5, 5, 2));
        write(new File(tasks, "101/stat"), stat(101, "lane", 1, 0, 6));

        VmHostCores cores = new VmHostCores(cpufreq, tasks);
        check(cores.json().equals("{\"samples\":0,\"vm_threads\":0,\"vm_cpu_ms_by_core\":[],\"policies\":[]}"),
                "An unsampled session must report nothing: " + cores.json());
        cores.threads(new int[]{100, 101, 102});
        cores.sample();
        // The first sample is the baseline of the session.
        check(cores.json().equals("{\"samples\":1,\"vm_threads\":3,\"vm_cpu_ms_by_core\":[],\"policies\":["
                + "{\"cpus\":\"0,1,2,3\",\"max_khz\":1785600,\"ms_by_khz\":{}},"
                + "{\"cpus\":\"4,5,6\",\"max_khz\":2496000,\"ms_by_khz\":{}},"
                + "{\"cpus\":\"7\",\"max_khz\":2995200,\"ms_by_khz\":{}}]}"), "Unexpected baseline: " + cores.json());

        write(new File(cpufreq, "policy0/stats/time_in_state"), "300000 130\n1785600 250\n");
        write(new File(cpufreq, "policy4/stats/time_in_state"), "633600 10\n2496000 7\n");
        write(new File(tasks, "100/stat"), stat(100, "vm) (thread", 45, 15, 3));
        write(new File(tasks, "101/stat"), stat(101, "lane", 1, 0, 6));
        cores.sample();
        check(cores.json().equals("{\"samples\":2,\"vm_threads\":3,\"vm_cpu_ms_by_core\":[0,0,0,500],\"policies\":["
                + "{\"cpus\":\"0,1,2,3\",\"max_khz\":1785600,\"ms_by_khz\":{\"300000\":300,\"1785600\":2000}},"
                + "{\"cpus\":\"4,5,6\",\"max_khz\":2496000,\"ms_by_khz\":{\"2496000\":70}},"
                + "{\"cpus\":\"7\",\"max_khz\":2995200,\"ms_by_khz\":{}}]}"), "Unexpected account: " + cores.json());

        // A lane that runs is charged to the core it last ran on; a replaced list keeps known threads.
        cores.threads(new int[]{101, 100});
        write(new File(tasks, "101/stat"), stat(101, "lane", 3, 1, 7));
        cores.sample();
        check(cores.json().contains("\"vm_threads\":2,\"vm_cpu_ms_by_core\":[0,0,0,500,0,0,0,30]"),
                "A lane was not charged to its core: " + cores.json());

        // Unreadable roots are not an error.
        VmHostCores missing = new VmHostCores(new File(root, "absent"), new File(root, "absent"));
        missing.threads(new int[]{1});
        missing.sample();
        check(missing.json().equals("{\"samples\":1,\"vm_threads\":1,\"vm_cpu_ms_by_core\":[],\"policies\":[]}"),
                "Missing files must leave an empty report: " + missing.json());
        missing.threads(null);
        check(missing.json().contains("\"vm_threads\":0"), "A null thread list must clear the list");
        System.out.println("VM_HOST_CORES_PASS scenarios=" + scenarios);
    }
}
