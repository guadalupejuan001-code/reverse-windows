package com.reversewindows.android;

import android.net.LocalServerSocket;
import android.net.LocalSocket;
import android.util.Log;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.system.StructPollfd;
import java.io.Closeable;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.concurrent.atomic.AtomicBoolean;

/** ADB-only, explicit opt-in. No LAN listener or Internet permission. */
final class KernelDebugBridge implements Closeable {
    static final String SOCKET_NAME = "reverse_windows_kd_v79";
    private final long handle;
    private final LocalServerSocket server;
    private volatile boolean closed;
    private LocalSocket client;
    private volatile String status = "Esperando un cliente ADB";

    KernelDebugBridge(long handle) throws IOException {
        this.handle = handle;
        server = new LocalServerSocket(SOCKET_NAME);
        new Thread(this::serve, "reverse-windows-kd-accept").start();
    }
    String status() { return status; }
    private static void closeQuietly(Closeable c) {
        if (c != null) try { c.close(); } catch (IOException ignored) {}
    }
    private static void disconnect(LocalSocket socket) {
        if (socket == null) return;
        // Unblock both directions, including a peer that stopped draining COM1.
        try { socket.shutdownInput(); } catch (IOException ignored) {}
        try { socket.shutdownOutput(); } catch (IOException ignored) {}
        closeQuietly(socket);
    }
    private void serve() {
        try {
            while (!closed) {
                LocalSocket socket = server.accept();
                synchronized (this) {
                    if (closed) { closeQuietly(socket); return; }
                    client = socket;
                }
                Thread writer = null;
                AtomicBoolean done = new AtomicBoolean();
                boolean attached = false;
                try {
                    int uid = socket.getPeerCredentials().getUid();
                    // adb runs as shell (2000), or root on an authorized debug build.
                    if (uid != 2000 && uid != 0) continue;
                    NativeMachine.kdConnected(handle, true);
                    attached = true;
                    status = "Cliente ADB conectado";
                    writer = new Thread(() -> transmit(socket, done), "reverse-windows-kd-tx");
                    writer.start();
                    receive(socket, done);
                } catch (IOException | RuntimeException | LinkageError e) {
                    if (!closed) Log.w("ReverseWindowsKD", "Canal KD desconectado", e);
                } finally {
                    done.set(true);
                    disconnect(socket);
                    if (writer != null) {
                        try { writer.join(); }
                        catch (InterruptedException e) { Thread.currentThread().interrupt(); return; }
                    }
                    synchronized (this) { if (client == socket) client = null; }
                    if (attached && !closed) try { NativeMachine.kdConnected(handle, false); }
                    catch (RuntimeException | LinkageError ignored) {}
                    if (!closed) status = "Esperando un cliente ADB";
                }
            }
        } catch (IOException | RuntimeException e) {
            if (!closed) {
                status = "Error en canal ADB: " + e.getClass().getSimpleName();
                Log.w("ReverseWindowsKD", "No se pudo aceptar conexión KD", e);
            }
        }
    }
    private void receive(LocalSocket socket, AtomicBoolean done) throws IOException {
        InputStream input = socket.getInputStream();
        StructPollfd peer = new StructPollfd();
        peer.fd = socket.getFileDescriptor();
        StructPollfd[] watch = {peer};
        byte[] data = new byte[4096];
        int n;
        while (!closed && !done.get() && (n = input.read(data)) != -1) {
            for (int offset = 0; offset < n && !closed && !done.get();) {
                int accepted = NativeMachine.kdOffer(handle, data, offset, n - offset);
                if (accepted > 0) offset += accepted;
                else {
                    // Real backpressure, not a lossy stream or fabricated KD ACK.
                    if (done.get()) return;
                    // A paused guest can fill the UART queue. Watch for hangup even if we cannot
                    // consume another socket byte; otherwise a disconnected client owns COM1 forever.
                    try {
                        Os.poll(watch, 10);
                        if ((peer.revents & (OsConstants.POLLHUP | OsConstants.POLLERR | OsConstants.POLLNVAL)) != 0) return;
                    } catch (ErrnoException e) {
                        if (e.errno != OsConstants.EINTR) throw new IOException("No se pudo consultar el canal ADB.", e);
                    }
                }
            }
        }
    }
    private void transmit(LocalSocket socket, AtomicBoolean done) {
        try {
            OutputStream output = socket.getOutputStream();
            byte[] data = new byte[4096];
            while (!closed && !done.get()) {
                int n = NativeMachine.kdDrain(handle, data);
                if (n > 0) output.write(data, 0, n);
                else {
                    if (done.get()) return;
                    Thread.sleep(10);
                }
            }
        } catch (IOException | RuntimeException | LinkageError e) {
            if (!closed) Log.w("ReverseWindowsKD", "Escritura KD interrumpida", e);
        } catch (InterruptedException e) { Thread.currentThread().interrupt(); }
        finally { done.set(true); disconnect(socket); }
    }
    @Override public synchronized void close() {
        if (closed) return;
        closed = true;
        status = "Canal cerrado";
        disconnect(client);
        // Linux can keep an in-flight accept asleep after close() on a different thread.
        try { Os.shutdown(server.getFileDescriptor(), OsConstants.SHUT_RDWR); }
        catch (ErrnoException ignored) {}
        closeQuietly(server);
    }
}
