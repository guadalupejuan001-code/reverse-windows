package com.reversewindows.android;

import android.content.Context;
import android.content.SharedPreferences;
import android.net.Uri;
import android.util.AtomicFile;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.Arrays;

final class SecureBootProfile {
    private static final String ENABLED = "secure_boot_profile_enabled";
    private static final String FILE_NAME = "secure-boot.rwsb";
    // RWSEC001 header and four EFI signature databases of at most 256 KiB each.
    private static final int MAX_BYTES = 24 + 4 * 256 * 1024;

    private SecureBootProfile() {}

    static boolean enabled(SharedPreferences preferences) {
        return preferences.getBoolean(ENABLED, false);
    }

    static boolean setEnabled(SharedPreferences preferences, boolean enabled) {
        boolean previous = enabled(preferences);
        if (previous == enabled) return true;
        if (preferences.edit().putBoolean(ENABLED, enabled).commit()) return true;
        preferences.edit().putBoolean(ENABLED, previous).apply();
        return false;
    }

    static boolean hasSaved(Context context) {
        File file = file(context);
        return file.isFile() || new File(file.getPath() + ".bak").isFile();
    }

    static synchronized byte[] read(Context context) throws IOException {
        try (InputStream input = new AtomicFile(file(context)).openRead()) {
            return readBounded(input);
        }
    }

    static synchronized void importFrom(Context context, Uri document) throws IOException {
        byte[] contents;
        try (InputStream input = context.getContentResolver().openInputStream(document)) {
            if (input == null) throw new IOException("Android no pudo abrir el perfil de Secure Boot.");
            contents = readBounded(input);
        } catch (SecurityException error) {
            throw new IOException("Android no pudo abrir el perfil de Secure Boot.", error);
        }
        if (!NativeMachine.validateSecureBootPolicy(contents))
            throw new IOException("El perfil de Secure Boot es inválido o no es compatible con esta compilación.");

        AtomicFile target = new AtomicFile(file(context));
        FileOutputStream output = target.startWrite();
        try {
            output.write(contents);
            output.getFD().sync();
        } catch (IOException | RuntimeException error) {
            target.failWrite(output);
            throw error;
        }
        target.finishWrite(output);
        if (!Arrays.equals(contents, read(context)))
            throw new IOException("Android no pudo guardar el perfil de Secure Boot.");
    }

    private static File file(Context context) {
        return new File(context.getFilesDir(), FILE_NAME);
    }

    private static byte[] readBounded(InputStream input) throws IOException {
        ByteArrayOutputStream contents = new ByteArrayOutputStream();
        byte[] buffer = new byte[8192];
        for (int count; (count = input.read(buffer)) >= 0;) {
            if (count == 0) throw new IOException("Android no pudo leer el perfil de Secure Boot.");
            if (count > MAX_BYTES - contents.size())
                throw new IOException("El perfil de Secure Boot supera el tamaño admitido.");
            contents.write(buffer, 0, count);
        }
        return contents.toByteArray();
    }
}
