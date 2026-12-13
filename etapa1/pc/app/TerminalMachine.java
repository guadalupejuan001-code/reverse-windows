package com.reversewindows.android;

import android.app.ActivityManager;
import android.content.Context;
import android.content.Intent;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.os.SystemClock;

import java.io.File;
import java.io.IOException;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.locks.LockSupport;
import java.util.concurrent.atomic.AtomicBoolean;
import org.json.JSONObject;

/** A single owner runs the board, including POST, boot, I/O and final flush.
 * Activity recreation, power-off and a second tap cannot open two writers. */
final class TerminalMachine {
    interface Listener {
        void status(String text);
        void output();
        void video(int[] frame);
        void stopped();
        void snapshot(String json);
    }
    private static final TerminalMachine INSTANCE = new TerminalMachine();
    static TerminalMachine get() { return INSTANCE; }
    final TerminalEmulator emulator = new TerminalEmulator(80,24);
    private final ConcurrentLinkedQueue<TerminalKeys.Event> keys = new ConcurrentLinkedQueue<>();
    private final ConcurrentLinkedQueue<byte[]> serial = new ConcurrentLinkedQueue<>();
    private final ConcurrentLinkedQueue<int[]> mouse = new ConcurrentLinkedQueue<>();
    private final AtomicBoolean powerPress=new AtomicBoolean();
    private volatile Thread worker;
    private volatile boolean stop, needFrame, checking, serialMode, save;
    private volatile Listener listener;
    private volatile String status="Apagada", report, origin;
    private int[] lastFrame;

    private TerminalMachine() { emulator.setReply(this::serial); }
    synchronized void attach(Listener l) {
        listener=l;
        needFrame=true;
        l.status(status);
        if (lastFrame!=null) l.video(lastFrame);
        l.output();
    }
    synchronized void detach(Listener l) { if(listener==l) listener=null; }
    boolean busy() { return worker!=null; }
    boolean checking() { return checking; }
    String report() { return report; }
    String status() { return status; }
    void setSerial(boolean on) { serialMode=on; needFrame=true; }
    void snapshot() {
        if (busy() && !checking) { save=true; wake(); }
        else if (listener!=null && report!=null) listener.snapshot(report);
    }
    private void say(String value) {
        status=value;
        Listener l=listener;
        if (l!=null) l.status(value);
    }
    private void wake() { Thread t=worker; if(t!=null) LockSupport.unpark(t); }
    synchronized boolean powerButton() {
        if (!busy() || checking || stop) return false;
        powerPress.set(true);
        wake();
        return true;
    }
    void stop() { stop=true; wake(); }
    void type(byte[] data) {
        if(serialMode) serial(data);
        else if(busy()) { keys.addAll(TerminalKeys.translate(data)); wake(); }
    }
    void scan(int code, boolean down) {
        if(!busy()) return;
        keys.add(new TerminalKeys.Event(0,code,down)); wake();
    }
    void pointer(int x,int y,int buttons) {
        if(!busy()) return;
        mouse.add(new int[]{x,y,buttons});wake();
    }
    private void serial(byte[] data) { if (busy()) { serial.add(data);wake(); } }
    synchronized boolean start(Context app,boolean post,Uri uri) {
        if (busy()) return false;
        stop=save=serialMode=false;
        powerPress.set(false);
        needFrame=true;
        report=null;
        lastFrame=null;
        checking=post;
        origin=post?"Prueba de placa":uri==null?"QSSD":"USB";
        serial.clear();keys.clear();mouse.clear();
        byte[] reset={27,'c'};
        emulator.write(reset,0,reset.length);
        worker=new Thread(()->run(app,post,uri),"Prime-PC");
        say(post?"Comprobando la placa…":"Iniciando UEFI · "+origin);
        if(!post) {
            try { app.startForegroundService(new Intent(app,TerminalService.class)); }
            catch(RuntimeException e) { android.util.Log.w("PrimePC","Solo primer plano",e); }
        }
        worker.start();
        return true;
    }
    private static int[] phoneDns(Context app) {
        try {
            android.net.ConnectivityManager cm =
                    (android.net.ConnectivityManager) app.getSystemService(Context.CONNECTIVITY_SERVICE);
            android.net.Network network = cm == null ? null : cm.getActiveNetwork();
            android.net.LinkProperties link = network == null ? null : cm.getLinkProperties(network);
            if (link == null) return new int[0];
            java.util.ArrayList<Integer> out = new java.util.ArrayList<>();
            for (java.net.InetAddress a : link.getDnsServers()) {
                byte[] b = a.getAddress();
                if (b.length == 4)
                    out.add((b[0] & 0xff) << 24 | (b[1] & 0xff) << 16 | (b[2] & 0xff) << 8 | (b[3] & 0xff));
            }
            int[] result = new int[out.size()];
            for (int i = 0; i < result.length; i++) result[i] = out.get(i);
            return result;
        } catch (RuntimeException e) {
            return new int[0];
        }
    }
    private void run(Context app,boolean post,Uri uri) {
        long handle=0;
        TerminalAudio sound=null;
        TerminalHost host=null;
        ParcelFileDescriptor iso=null;
        try {
            String dir=app.getFilesDir().getAbsolutePath();
            ActivityManager am=app.getSystemService(ActivityManager.class);
            ActivityManager.MemoryInfo ram=new ActivityManager.MemoryInfo();
            am.getMemoryInfo(ram);
            if(post) {
                report=TerminalNative.post(dir,ram.availMem,ram.threshold,ram.lowMemory);
                JSONObject doc=new JSONObject(report), checks=doc.getJSONObject("checks");
                StringBuilder failed=new StringBuilder();
                java.util.Iterator<String> it=checks.keys();
                int count=0;
                while(it.hasNext()){
                    String k=it.next();
                    if ("iso_boot".equals(k)) continue;
                    if(!checks.optBoolean(k)) failed.append(" ").append(k);
                    count++;
                }
                if(doc.getJSONObject("cpu_topology").getInt("logical_processors")!=16) failed.append(" topología");
                JSONObject r=doc.getJSONObject("ram_profile");
                if(r.getLong("usable_bytes")!=(64L<<30) || r.getInt("ram_bus_width_bits")!=512 ||
                   !"qram-seeded".equals(r.getString("memory_backend")) ||
                   !"disabled".equals(r.getString("spill_mode"))) failed.append(" QRAM");
                if(doc.has("ether_x86_sessions") && !doc.getJSONObject("ether_x86_sessions").optBoolean("passed"))
                    failed.append(" Éter");
                say(failed.length()==0 && count>0?"Placa verificada · "+count+" pruebas":"Revisar placa ·"+failed);
                return;
            }
            if(uri!=null) {
                iso=app.getContentResolver().openFileDescriptor(uri,"r");
                if(iso==null || iso.getStatSize()<=0)
                    throw new IOException("La ISO necesita acceso directo. Guárdala en Descargas y vuelve a elegirla.");
            }
            if(stop) { say("Cancelado");return; }
            handle=TerminalNative.open(dir,iso==null?-1:iso.getFd(),iso==null?0:iso.getStatSize(),
                        ram.availMem,ram.threshold,ram.lowMemory,phoneDns(app));
            if(handle==0) throw new IOException("No se inició la placa.");
            sound=new TerminalAudio(handle);
            sound.start();
            host=new TerminalHost(app);
            loop(handle,am,ram,host);
        } catch(Throwable e) {
            say("No se pudo iniciar o continuar · "+(e.getMessage()==null?e.toString():e.getMessage()));
        } finally {
            try { if(sound!=null) sound.stop(); } catch(RuntimeException ignored) {}
            if(handle!=0) {
                try {
                    report=host==null?TerminalNative.diagnostic(handle):host.diagnostic(handle);
                    int[] frame=TerminalNative.video(handle,true);
                    if(frame!=null) { lastFrame=frame; Listener l=listener; if(l!=null) l.video(frame); }
                } catch(Throwable e) { android.util.Log.w("PrimePC","Diagnóstico final",e); }
                if(host!=null) host.close();
                try { TerminalNative.close(handle); }
                catch(Throwable e) { say("Error al guardar el QSSD · "+e.getMessage()); }
            }
            if(iso!=null) try { iso.close(); } catch(IOException ignored) {}
            if(!post) try { app.stopService(new Intent(app,TerminalService.class)); } catch(RuntimeException ignored) {}
            synchronized(this) {
                worker=null;
                checking=false;
                Listener l=listener;
                if(l!=null) {
                    if(save && report!=null) l.snapshot(report);
                    l.stopped();
                }
            }
        }
    }
    private void loop(long handle,ActivityManager am,ActivityManager.MemoryInfo ram,TerminalHost host) {
        long last=0,frameTime=0,sample=SystemClock.elapsedRealtime(),previous=0;
        byte[] buffer=new byte[4096];
        int offset=0;
        long[] state=new long[5];
        int[] input=new int[15*4];
        while(!stop) {
            for (int i=0;i<8;i++){
                byte[] bytes=serial.peek();
                if(bytes==null) break;
                int n=TerminalNative.offer(handle,bytes,offset,Math.min(4096,bytes.length-offset));
                offset+=n;
                if(offset==bytes.length){ serial.poll();offset=0; }
                else if(n==0) break;
            }
            // One handoff for keys, pointer, ACPI, CPU execution, clock,
            // worker count and serial readiness. Preserve FIFO per device.
            int nInputs=0;
            for(int i=0;i<6;i++) {
                TerminalKeys.Event k=keys.poll(); if(k==null) break;
                int ix=4*nInputs++;
                input[ix]=1;input[ix+1]=k.ascii;input[ix+2]=k.scan;input[ix+3]=k.down?1:0;
            }
            for(int i=0;i<8;i++) {
                int[] p=mouse.poll(); if(p==null) break;
                int ix=4*nInputs++;
                input[ix]=2;input[ix+1]=p[0];input[ix+2]=p[1];input[ix+3]=p[2];
            }
            if(powerPress.getAndSet(false)) input[4*nInputs++]=3;
            boolean hot=host.before(handle,listener!=null);
            long start=System.nanoTime();
            int result=TerminalNative.step(handle,TerminalHost.TARGET,hot,state,input,nInputs);
            long finished=System.nanoTime();
            host.after(state,result,finished-start,nInputs);
            long now=SystemClock.elapsedRealtime();
            if(now-sample>=(result==TerminalNative.WAITING_RAM?250:5000)) {
                am.getMemoryInfo(ram);
                TerminalNative.sampleRamPressure(handle,ram.availMem,ram.threshold,ram.lowMemory);
                sample=now;
            }
            Listener l=listener;
            if(l!=null && save) {
                save=false;
                l.snapshot(host.diagnostic(handle));
            }
            if(l!=null && !serialMode && (needFrame || now-frameTime>=50)) {
                boolean full=needFrame;
                needFrame=false;
                int[] frame=TerminalNative.video(handle,full);
                if(frame!=null) l.video(frame);
                frameTime=now;
            }
            boolean wrote=false;
            for(long left=state[2];left>0;) {
                int n=TerminalNative.drain(handle,buffer);
                if(n<=0) break;
                emulator.write(buffer,0,n);host.received(n);wrote=true;
                left-=n;
            }
            if(l!=null && wrote) l.output();
            if(now-last>=1000 || last==0) {
                long steps=state[0];
                String rate=last==0?"":String.format(java.util.Locale.ROOT," · %.1f M/s",
                     (steps-previous)/1000.0/Math.max(1,now-last));
                say(origin+" · "+steps+" pasos"+rate+
                    (result==TerminalNative.WAITING_RAM?" · Esperando memoria":result==TerminalNative.WAITING_KEY?" · Teclado":""));
                last=now;previous=steps;
            }
            if(result==TerminalNative.FAULT || result==TerminalNative.HALTED || result==TerminalNative.POWERED_OFF) {
                say((result==TerminalNative.FAULT?"Fallo":result==TerminalNative.HALTED?"Detenida":"Apagada")+
                    " · "+origin+" · "+state[0]+" pasos");
                return;
            }
            long wait=state[1]>0?state[1]-(System.nanoTime()-finished):0;
            if(result==TerminalNative.WAITING_KEY || result==TerminalNative.WAITING_RAM)
                wait=Math.max(wait,20_000_000L);
            if(wait>0 && !stop && !save && !powerPress.get() && serial.isEmpty() && keys.isEmpty() && mouse.isEmpty())
                LockSupport.parkNanos(Math.min(wait,20_000_000L));
        }
        say("Apagada por el usuario");
    }
}
