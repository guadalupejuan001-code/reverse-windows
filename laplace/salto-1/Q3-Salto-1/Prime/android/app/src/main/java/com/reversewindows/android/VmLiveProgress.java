package com.reversewindows.android;

/** A small immutable console sample. All clock values except startedWall use elapsedRealtime. */
record VmLiveProgress(long sessionId, long sessionStartedWallMs, long sessionStartedElapsedMs,
                      long sampleElapsedMs, long endedElapsedMs,
                      long sessionSteps, long stepsPerSecond, long resumedMs, long backgroundMs,
                      boolean running, boolean hasSession, boolean terminal,
                      boolean foreground, boolean continuesInBackground, String state, String detail) {
    long elapsedAt(long now) {
        if (sessionStartedElapsedMs < 0) return -1;
        return Math.max(0, (endedElapsedMs >= 0 ? endedElapsedMs : now) - sessionStartedElapsedMs);
    }

    long resumedAt(long now) {
        return resumedMs < 0 ? -1 : resumedMs + activeDelta(now);
    }

    long backgroundAt(long now) {
        return backgroundMs < 0 ? -1 : backgroundMs + (foreground ? 0 : activeDelta(now));
    }

    private long activeDelta(long now) {
        return running && hasSession && !terminal
                ? Math.max(0, (endedElapsedMs >= 0 ? endedElapsedMs : now) - sampleElapsedMs) : 0;
    }

    boolean executing() {
        return running && hasSession && !terminal && "RUNNING".equals(state);
    }

    boolean isNewerThan(VmLiveProgress previous) {
        return previous == null || sessionId > previous.sessionId
                || sessionId == previous.sessionId && sampleElapsedMs >= previous.sampleElapsedMs;
    }

    VmLiveProgress withRate(long rate) {
        return new VmLiveProgress(sessionId, sessionStartedWallMs, sessionStartedElapsedMs,
                sampleElapsedMs, endedElapsedMs, sessionSteps, rate, resumedMs, backgroundMs,
                running, hasSession, terminal, foreground, continuesInBackground, state, detail);
    }
}
