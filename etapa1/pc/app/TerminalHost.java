package com.reversewindows.android;

import android.annotation.TargetApi;
import android.content.Context;
import android.os.Build;
import android.os.PerformanceHintManager;
import android.os.PowerManager;
import android.os.Process;
import android.os.SystemClock;

/** Owner-thread bridge. The Android scheduler keeps the final choice of cores.
 * A hint describes the measured CPU window, never time parked on I/O or UI. */
final class TerminalHost {
    static final long TARGET=5_000_000L;
    private final PowerManager power;
    private final VmPerformanceHint hints;
    private long nextThermal, nextAttach, windows, busy, waits, hotWindows, events, emptySerial, serialBytes;
    private int thermal=-1, lanes=1, attachedLanes, peakHintThreads;
    private long retryAfter;
    private boolean wasBusy=true;
    TerminalHost(Context app) {
        power=app.getSystemService(PowerManager.class);
        hints=Build.VERSION.SDK_INT>=31 ? Api31.create(app)
            :new VmPerformanceHint(VmPerformanceHint.State.API_UNAVAILABLE);
    }
    @TargetApi(31)
    private static class Api31 {
        static VmPerformanceHint create(Context app) {
            try {
                PerformanceHintManager m=app.getSystemService(PerformanceHintManager.class);
                if(m!=null) return new VmPerformanceHint(ids->{
                    PerformanceHintManager.Session s=m.createHintSession(ids,TARGET);
                    if(s==null) return null;
                    return new VmPerformanceHint.Session() {
                        @Override @TargetApi(34) public void setThreads(int[] tids){s.setThreads(tids);}
                        @Override public void report(long ns){s.reportActualWorkDuration(ns);}
                        @Override public void close(){s.close();}
                    };
                },Build.VERSION.SDK_INT>=34);
            } catch(RuntimeException | LinkageError ignored) {}
            return new VmPerformanceHint(VmPerformanceHint.State.SERVICE_UNAVAILABLE);
        }
    }
    private void suspend(VmPerformanceHint.State state) {
        if(hints.available() && hints.state()!=state) hints.suspend(state);
        nextAttach=0;
    }
    boolean before(long handle,boolean foreground) {
        long now=SystemClock.elapsedRealtime();
        if(now>=nextThermal && Build.VERSION.SDK_INT>=29) {
            nextThermal=now+1000;
            try { thermal=power==null?-1:power.getCurrentThermalStatus(); }
            catch(RuntimeException ignored) { thermal=-1; }
        }
        boolean hot=thermal>=PowerManager.THERMAL_STATUS_SEVERE;
        if(hot) ++hotWindows;
        if(!hints.available()) return hot;
        if(!foreground || !wasBusy) suspend(VmPerformanceHint.State.IDLE);
        else if(thermal<0) suspend(VmPerformanceHint.State.THERMAL_UNAVAILABLE);
        else if(thermal>=PowerManager.THERMAL_STATUS_MODERATE) suspend(VmPerformanceHint.State.THERMAL);
        else if(now>=retryAfter && (now>=nextAttach || attachedLanes!=lanes)) {
            try {
                hints.attach(Process.myTid(),TerminalNative.threadIds(handle));
                peakHintThreads=Math.max(peakHintThreads,hints.threadCount());
                attachedLanes=lanes;
                nextAttach=now+1000;
                if(hints.state()!=VmPerformanceHint.State.ACTIVE) retryAfter=now+5000;
            } catch(RuntimeException | LinkageError | OutOfMemoryError ignored) {
                suspend(VmPerformanceHint.State.IDLE);
                retryAfter=now+5000;
            }
        }
        return hot;
    }
    void after(long[] state,int status,long ns,int n) {
        ++windows;
        events+=n;
        if(state[2]==0) ++emptySerial;
        lanes=(int)state[4];
        wasBusy=state[3]>0 && status==TerminalNative.RUNNING;
        if(wasBusy) {
            ++busy;
            if(hints.threadCount()>0 && ns>0) {
                hints.report(ns);
                if(hints.state()==VmPerformanceHint.State.REPORT_FAILED)
                    retryAfter=SystemClock.elapsedRealtime()+5000;
            }
        } else if(status==TerminalNative.WAITING_KEY || status==TerminalNative.WAITING_RAM) {
            ++waits;
            suspend(VmPerformanceHint.State.IDLE);
        }
    }
    void received(int n){ serialBytes+=n; }
    void close(){ suspend(VmPerformanceHint.State.IDLE); }
    String diagnostic(long handle) {
        String s=TerminalNative.diagnostic(handle);
        int end=s.lastIndexOf('}');
        if(end<0) return s;
        return s.substring(0,end)+",\"android_host\":{\"api\":"+Build.VERSION.SDK_INT
            +",\"thermal\":"+thermal+",\"windows\":"+windows+",\"busy_windows\":"+busy
            +",\"waiting_windows\":"+waits+",\"hot_windows\":"+hotWindows
            +",\"target_ns\":"+TARGET+",\"input_events\":"+events
            +",\"serial_empty_windows\":"+emptySerial+",\"serial_bytes\":"+serialBytes
            +",\"worker_threads\":"+lanes+",\"hint_peak_threads\":"+peakHintThreads
            +",\"hint_state\":\""+hints.state().name()+"\",\"hint_requests\":"+hints.requests()
            +",\"hint_error\":\""+hints.error()+"\",\"hint_reports\":"+hints.reports()+"}}";
    }
}
