package com.reversewindows.android;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;

/** Host contract test. Android AtomicFile/fsync behavior requires device testing. */
public final class VmDiagnosticCheckpointTest {
    private static int checks;
    private static void check(boolean value, String why) {
        ++checks;
        if (!value) throw new AssertionError(why);
    }

    private static final class Sink implements VmDiagnosticCheckpoint.AtomicSink {
        byte[] durable = "previous durable observation".getBytes(StandardCharsets.UTF_8);
        ByteArrayOutputStream pending;
        String failure = "";
        int commits, rollbacks;
        @Override public OutputStream begin() throws IOException {
            if (failure.equals("begin")) throw new IOException("injected begin failure");
            pending = new ByteArrayOutputStream();
            return new OutputStream() {
                @Override public void write(int b) throws IOException {
                    pending.write(b);
                    if (failure.equals("write") && pending.size() >= 7) throw new IOException("injected partial write");
                    if (failure.equals("oom") && pending.size() >= 7) throw new OutOfMemoryError("injected OOM");
                }
            };
        }
        @Override public void commit(OutputStream ignored) throws IOException {
            if (failure.equals("commit")) throw new IOException("injected commit failure");
            durable = pending.toByteArray();
            ++commits;
        }
        @Override public void rollback(OutputStream ignored) { pending = null; ++rollbacks; }
    }

    public static void main(String[] args) throws Exception {
        Path out = Path.of(args[0]);
        Files.createDirectories(out);
        String original = "{\"regs\":[18446744073709551615,9007199254740993],\"pointer\":\"0xfffff8044702b340\","
                + "\"escaped\":\"a\\n\\\"b\",\"unicode\":\"Éter\"}";
        String capture = VmDiagnosticCheckpoint.captured(original, 1000, 9007199254740993L,
                1002, 9007199256740993L);
        check(capture.startsWith(original.substring(0, original.length() - 1)), "native bytes retained exactly");
        check(capture.contains("\"duration_ns\":\"2000000\""), "duration uses one Android clock");
        Sink sink = new Sink();
        String checkpoint = VmDiagnosticCheckpoint.persisted(capture, 1004, 9007199258740993L,
                5000, -1, -1, sink);
        check(checkpoint.startsWith(capture.substring(0, capture.length() - 1)), "captured text retained exactly");
        check(checkpoint.equals(new String(sink.durable, StandardCharsets.UTF_8)), "published bytes equal committed bytes");
        check(sink.commits == 1 && sink.rollbacks == 0, "only complete write commits");
        Files.writeString(out.resolve("checkpoint.json"), checkpoint);
        for (String failure : new String[]{"begin", "write", "commit", "oom"}) {
            Sink broken = new Sink();
            byte[] prior = broken.durable.clone();
            broken.failure = failure;
            boolean rejected = false;
            try { VmDiagnosticCheckpoint.persisted(capture, 1004, 2000, 5000, -1, -1, broken); }
            catch (IOException | OutOfMemoryError expected) { rejected = true; }
            check(rejected && Arrays.equals(prior, broken.durable), "failure must retain earlier durable evidence: " + failure);
            check(broken.commits == 0, "failure cannot count as successful save");
            check(broken.rollbacks == (failure.equals("begin") ? 0 : 1), "partial write rolled back");
        }
        // No exit timestamp: elapsed time while the app was closed is not
        // claimed to be the interval lost before it closed.
        String unknown = VmDiagnosticCheckpoint.recovery(1002,1004,5000,-1,13000,11000);
        check(unknown.contains("\"possible_unrecorded_before_exit_wall_ms\":null"), "unknown exit gap stays unknown");
        check(unknown.contains("\"observed_capture_to_recovery_wall_ms\":11998"), "capture age distinct from lost interval");
        String known = VmDiagnosticCheckpoint.recovery(1002,1004,5000,12000,13000,11000);
        check(known.contains("\"possible_unrecorded_before_exit_wall_ms\":10998"), "gap may exceed expected five seconds");
        check(known.contains("\"expected_interval_is_loss_bound\":false"), "no durability guarantee from cadence");
        String rollback = VmDiagnosticCheckpoint.recovery(1002,1004,5000,-1,900,11000);
        check(rollback.contains("\"wall_clock_order_anomaly\":true") &&
                rollback.contains("\"observed_capture_to_recovery_wall_ms\":null"), "clock rollback does not invent duration");
        String legacy = VmDiagnosticCheckpoint.recovery(-1,-1,-1,-1,13000,11000);
        check(legacy.contains("\"available\":false"), "old versions without timestamps remain identifiable");
        Files.writeString(out.resolve("recovery-unknown-exit.json"), unknown);
        Files.writeString(out.resolve("recovery-known-exit.json"), known);
        Files.writeString(out.resolve("recovery-clock-rollback.json"), rollback);
        Files.writeString(out.resolve("recovery-legacy.json"), legacy);
        System.out.println("VM_DIAGNOSTIC_CHECKPOINT_PASS checks=" + checks
                + " exact_uint64_text=1 injected_partial_write_rollback=1 host_contract_test=1 android_executed=0");
    }
}
