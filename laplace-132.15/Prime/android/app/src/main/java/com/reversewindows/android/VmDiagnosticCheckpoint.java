package com.reversewindows.android;

import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;

/** Exact-text diagnostic checkpoints; this is evidence, not a resumable VM image. */
final class VmDiagnosticCheckpoint {
    private VmDiagnosticCheckpoint() {}

    interface AtomicSink {
        OutputStream begin() throws IOException;
        void commit(OutputStream output) throws IOException;
        void rollback(OutputStream output);
    }

    private static String append(String json, String field, String value) {
        if (json == null || json.length() < 2 || json.charAt(0) != '{' ||
                json.charAt(json.length() - 1) != '}')
            throw new IllegalArgumentException("Diagnostic must be a JSON object");
        // Do not parse/serialize native values: some registers exceed 2^53.
        return json.substring(0, json.length() - 1) + (json.length() == 2 ? "" : ",")
                + "\"" + field + "\":" + value + "}";
    }

    static String captured(String json, long startedWallMs, long startedElapsedNs,
                           long completedWallMs, long completedElapsedNs) {
        long duration = completedElapsedNs >= startedElapsedNs ? completedElapsedNs - startedElapsedNs : -1;
        return append(json, "diagnostic_capture", "{\"started_at_wall_ms\":" + startedWallMs
                + ",\"captured_at_wall_ms\":" + completedWallMs
                + ",\"started_elapsed_realtime_ns\":\"" + startedElapsedNs + "\""
                + ",\"captured_elapsed_realtime_ns\":\"" + completedElapsedNs + "\""
                + ",\"duration_ns\":" + (duration >= 0 ? "\"" + duration + "\"" : "null")
                + ",\"monotonic_clock\":\"android_elapsed_realtime\"}");
    }

    static String persisted(String json, long writeWallMs, long writeElapsedNs,
                            long expectedIntervalMs, long previousCommitWallMs,
                            long previousCommitElapsedNs, AtomicSink sink) throws IOException {
        if (expectedIntervalMs <= 0) throw new IllegalArgumentException("Checkpoint interval must be positive");
        String result = append(json, "diagnostic_checkpoint", "{\"schema\":\"reverse-windows-diagnostic-checkpoint-v1\""
                + ",\"kind\":\"diagnostic_evidence\",\"resumable_vm_image\":false"
                + ",\"write_started_at_wall_ms\":" + writeWallMs
                + ",\"write_started_elapsed_realtime_ns\":\"" + writeElapsedNs + "\""
                + ",\"expected_interval_ms\":" + expectedIntervalMs
                + ",\"previous_commit_completed_at_wall_ms\":" + nullable(previousCommitWallMs)
                + ",\"previous_commit_completed_elapsed_realtime_ns\":"
                + (previousCommitElapsedNs < 0 ? "null" : "\"" + previousCommitElapsedNs + "\"")
                + ",\"this_write_completed_at_wall_ms\":null"
                + ",\"timestamp_semantics\":\"write_start_not_commit_completion\""
                + ",\"expected_interval_is_loss_bound\":false}");
        OutputStream output = null;
        try {
            output = sink.begin();
            output.write(result.getBytes(StandardCharsets.UTF_8));
            sink.commit(output);
            return result;
        } catch (IOException | RuntimeException | OutOfMemoryError error) {
            if (output != null) {
                try { sink.rollback(output); }
                catch (RuntimeException rollback) { error.addSuppressed(rollback); }
            }
            throw error;
        }
    }

    static String recovery(long capturedWallMs, long writeWallMs, long expectedIntervalMs,
                           long exitWallMs, long recoveryWallMs, long progressWallMs) {
        boolean available = capturedWallMs > 0 && writeWallMs > 0;
        boolean ordered = available && writeWallMs >= capturedWallMs && recoveryWallMs >= writeWallMs;
        boolean exitOrdered = ordered && exitWallMs >= writeWallMs && exitWallMs <= recoveryWallMs;
        long age = ordered ? recoveryWallMs - capturedWallMs : -1;
        long gap = exitOrdered ? exitWallMs - capturedWallMs : -1;
        long progressGap = ordered && progressWallMs >= capturedWallMs ? progressWallMs - capturedWallMs : -1;
        return "{\"available\":" + available
                + ",\"captured_at_wall_ms\":" + nullable(capturedWallMs)
                + ",\"write_started_at_wall_ms\":" + nullable(writeWallMs)
                + ",\"recovered_at_wall_ms\":" + recoveryWallMs
                + ",\"expected_interval_ms\":" + nullable(expectedIntervalMs)
                + ",\"observed_capture_to_recovery_wall_ms\":" + nullable(age)
                + ",\"possible_unrecorded_before_exit_wall_ms\":" + nullable(gap)
                + ",\"later_progress_observation_wall_ms\":" + nullable(progressGap)
                + ",\"exit_wall_timestamp_available\":" + exitOrdered
                + ",\"possible_loss_window_estimated\":" + exitOrdered
                + ",\"actual_lost_state_extent_known\":false"
                + ",\"wall_clock_order_anomaly\":" + (available && (!ordered || (exitWallMs > 0 && !exitOrdered)))
                + ",\"wall_clock_estimate_only\":true,\"clock_changes_cannot_be_excluded\":true"
                + ",\"expected_interval_is_loss_bound\":false"
                + ",\"host_monotonic_and_android_boottime_compared\":false"
                + ",\"resumable_vm_image\":false}";
    }

    private static String nullable(long value) { return value < 0 ? "null" : Long.toString(value); }
}
