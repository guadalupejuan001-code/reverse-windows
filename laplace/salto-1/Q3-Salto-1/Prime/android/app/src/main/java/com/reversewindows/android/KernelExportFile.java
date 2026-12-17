package com.reversewindows.android;

import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.UUID;

/** Single private capture awaiting Android's document picker. Accessed on the serial export executor. */
final class KernelExportFile {
    private final Path file;
    KernelExportFile(File cache) { file = new File(cache, "kernel-export-pendiente").toPath(); }

    String prepare(byte[] bytes) throws IOException {
        String token = UUID.randomUUID().toString();
        Path pending = file.resolveSibling("kernel-export-temporal");
        try {
            try (FileOutputStream out = new FileOutputStream(pending.toFile());
                 DataOutputStream data = new DataOutputStream(out)) {
                data.writeUTF(token);
                data.write(bytes);
                data.flush();
                out.getFD().sync();
            }
            Files.move(pending, file, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        } finally {
            Files.deleteIfExists(pending);
        }
        return token;
    }

    InputStream open(String token) throws IOException {
        DataInputStream in = new DataInputStream(Files.newInputStream(file));
        try {
            if (!in.readUTF().equals(token)) throw new FileNotFoundException("La captura guardada ha cambiado.");
            return in;
        } catch (IOException | RuntimeException e) {
            in.close();
            throw e;
        }
    }

    void discard(String token) {
        try (InputStream ignored = open(token)) { Files.deleteIfExists(file); }
        catch (IOException ignored) { }
    }
}
