package com.reversewindows.android;

import android.app.ActivityManager;
import android.content.Context;
import android.content.res.AssetFileDescriptor;

import java.io.File;
import java.io.IOException;

final class NativeMachine {
    static final int BOOT_ISO = 1;
    static final int BOOT_QSSD = 2;
    static final int BOOT_SELF_TEST = 3;
    static final int RUNNING = 0;
    static final int WAITING_KEY = 1;
    static final int HALTED = 2;
    static final int FAULT = 3;
    static final int STOPPED = 4;
    static final int WAITING_RAM = 5;
    static final int STEP_VIDEO_DIRTY = 0x100;

    static {
        System.loadLibrary("reverse_windows_android");
    }

    private NativeMachine() {}

    static native String cryptoProbe();

    static ActivityManager.MemoryInfo memoryInfo(Context context) {
        ActivityManager manager = context.getSystemService(ActivityManager.class);
        if (manager == null) return null;
        ActivityManager.MemoryInfo info = new ActivityManager.MemoryInfo();
        manager.getMemoryInfo(info);
        return info;
    }

    static String checkHardware(Context context, String qssdPath, int isoFd, long isoBytes,
                                String isoError, VmBootOptions options) {
        ActivityManager.MemoryInfo memory = memoryInfo(context);
        setGuestRamDiagnosticGib(guestRamDiagnosticGib);
        return checkHardwareWithRam(qssdPath, isoFd, isoBytes, isoError,
                memory == null ? -1 : memory.availMem, memory == null ? 0 : memory.threshold,
                memory != null && memory.lowMemory, options.primeRam(), options.cores(),
                options.residentCeiling(), "", options.sataAhci(), options.ramRuleMode(), options.ramSeed());
    }

    static long open(Context context, String qssdPath, long capacityBytes, int isoFd, long isoBytes,
                     int bootSource, VmBootOptions options, String dataDiskPath,
                     String pciWriteJournal, long sessionStartedMs) throws IOException {
        ActivityManager.MemoryInfo memory = memoryInfo(context);
        File graphicsVram = new File(context.getFilesDir(), "gpu-vram.rqvd");
        if (!graphicsVram.exists() && qssdPath != null && !qssdPath.isEmpty()) {
            File primeVgcVram = new File(qssdPath + ".vram.rqvd");
            if (primeVgcVram.isFile()) graphicsVram = primeVgcVram;
        }
        byte[] secureBootPolicy = null;
        if (options.secureBootPolicy() && bootSource != BOOT_SELF_TEST) {
            try {
                secureBootPolicy = SecureBootProfile.read(context);
            } catch (IOException error) {
                throw new IOException("No se pudo leer el perfil seleccionado de Secure Boot.", error);
            }
        }
        // An empty RAM backing path selects the resident field.
        setStateLevel(stateLevel);
        setGuestRamDiagnosticGib(guestRamDiagnosticGib);
        return openWithRam(qssdPath, capacityBytes, isoFd, isoBytes, bootSource,
                memory == null ? -1 : memory.availMem, memory == null ? 0 : memory.threshold,
                memory != null && memory.lowMemory, options.primeRam(), options.cores(),
                options.residentCeiling(), "", graphicsVram.getAbsolutePath(),
                dataDiskPath, options.sataAhci(), secureBootPolicy, options.extendedRtc(),
                options.ramRuleMode(), options.ramSeed(), options.etherBranchMode(),
                pciWriteJournal, sessionStartedMs, options.laplaceMode(), options.processorIdentity(),
                options.quantumX86());
    }

    static boolean refreshRamPressure(Context context, long handle, boolean reclaimMemory) {
        if (reclaimMemory) return sampleRamPressure(handle, 0, 0, true);
        ActivityManager.MemoryInfo memory = memoryInfo(context);
        return memory != null && sampleRamPressure(handle, memory.availMem,
                memory.threshold, memory.lowMemory);
    }

    static native void createDisk(String qssdPath, long capacityBytes);
    static void createNtfsDisk(Context context, String qssdPath) throws IOException {
        try (AssetFileDescriptor ntfs = context.getAssets().openFd("prime-ntfs-2tb.rwntfs");
             AssetFileDescriptor esp = context.getAssets().openFd("prime-esp-2tb.rwfat")) {
            long ntfsLength = ntfs.getDeclaredLength();
            long espLength = esp.getDeclaredLength();
            if (ntfsLength <= 0 || espLength <= 0)
                throw new IOException("Las plantillas GPT y NTFS están incompletas.");
            createQssdNtfs(qssdPath,
                    ntfs.getParcelFileDescriptor().getFd(), ntfs.getStartOffset(), ntfsLength,
                    esp.getParcelFileDescriptor().getFd(), esp.getStartOffset(), espLength);
        }
    }
    private static native void createQssdNtfs(String qssdPath, int ntfsFd, long ntfsOffset, long ntfsBytes,
                                               int espFd, long espOffset, long espBytes);
    static native long defaultSystemDiskBytes();
    static native boolean validateSecureBootPolicy(byte[] profile);
    private static native String checkHardwareWithRam(String qssdPath, int isoFd, long isoBytes,
                                                      String isoError, long available, long threshold,
                                                      boolean lowMemory, boolean primeRam, int cores, long residentCeiling,
                                                      String ramCacheDirectory, boolean sataAhci,
                                                      int ramRuleMode, long ramSeed);
    private static native long openWithRam(String qssdPath, long capacityBytes, int isoFd, long isoBytes,
                                           int bootSource, long available, long threshold,
                                           boolean lowMemory, boolean primeRam, int cores, long residentCeiling,
                                           String ramCacheDirectory, String graphicsVram, String dataDiskPath,
                                           boolean sataAhci, byte[] secureBootPolicy, boolean extendedRtc,
                                           int ramRuleMode, long ramSeed, int etherBranchMode,
                                           String pciWriteJournal, long sessionStartedMs, int laplaceMode,
                                           int processorIdentity, boolean quantumX86);
    // How much of the machine runs under the state domain of Mundo X:
    // 0 canonical, 1 disk to memory by rules, 2 and causal waits.
    static volatile int stateLevel = 4;
    private static native void setStateLevel(int level);
    // Diagnostic only: installed guest RAM in GiB for the next session.
    // 0 keeps the profile of the build (64 GiB in QRAM).
    static volatile int guestRamDiagnosticGib = 0;
    private static native void setGuestRamDiagnosticGib(int gib);
    static native void close(long handle);
    static native void enableKernelDebug(long handle);
    static native void kdConnected(long handle, boolean connected);
    static native int kdOffer(long handle, byte[] input, int offset, int count);
    static native int kdDrain(long handle, byte[] output);
    static native String kernelSnapshot(long handle);
    static native byte[] kernelMinidump(long handle, int cpuId);
    static native long engineTargetHz();
    static native long engineWindowNs();
    static native long engineDelayNs(long handle);
    // Low nine bits contain the result flags. The rest count retired guest steps.
    static native long step(long handle, long hostBudgetNs, boolean coordinatorSharedBus);
    static native void setBackingReadTiming(long handle, boolean enabled);
    static native int[] cpuThreadIds(long handle);
    private static native boolean sampleRamPressure(long handle, long available, long threshold,
                                                    boolean lowMemory);
    static native boolean maintainRamBudget(long handle);
    static native boolean hasRamReclaimBacking(long handle);
    static native boolean prepareRamReclaim(long handle);
    static native void pointer(long handle, int dx, int dy, int buttons);
    static native boolean key(long handle, int ascii, int scanCode, boolean pressed);
    static native void flush(long handle);
    static native String diagnostic(long handle, boolean detailed);
    // Capture on the VM worker; serialize/release on the diagnostic executor.
    // A snapshot owns its values independently of the live machine handle.
    static native long captureDiagnostic(long handle, boolean detailed);
    static native String serializeDiagnostic(long snapshot);
    static native void releaseDiagnostic(long snapshot);
    static native String guestDiagnostic(long handle, boolean detailed);
    static native int[] captureVideo(long handle, byte[] text);
    static native void retryVideo(long handle);
}
