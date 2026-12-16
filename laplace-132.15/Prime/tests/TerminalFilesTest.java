package com.reversewindows.android;

/** Puerta de archivos de Terminal-X: lista, entrega una vez, nombres limpios y archivos hacia el teléfono. */
import java.io.*;
import java.net.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.util.Arrays;
public final class TerminalFilesTest {
  static void check(boolean ok, String what){ if(!ok) throw new AssertionError(what); }
  static byte[] get(String url, int[] code) throws IOException {
    HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
    code[0] = c.getResponseCode();
    try (InputStream in = code[0] < 400 ? c.getInputStream() : c.getErrorStream()) { return in.readAllBytes(); }
  }
  public static void main(String[] a) throws Exception {
    int port = a.length > 0 ? Integer.parseInt(a[0]) : 15151;
    Path dir = Files.createTempDirectory("tx-archivos");
    TerminalFiles f = new TerminalFiles((name, in, len) -> {
      Path p = dir.resolve(name); Files.copy(in, p, StandardCopyOption.REPLACE_EXISTING); return p.toString(); });
    f.start(port);
    byte[] data = new byte[3_000_001]; new java.util.Random(7).nextBytes(data);
    check(f.offer("Mi Proyecto (final).zip", data.length, () -> new ByteArrayInputStream(data)).equals("Mi_Proyecto__final_.zip"), "nombre limpio");
    check(f.offer("Mi Proyecto (final).zip", 3, () -> new ByteArrayInputStream("abc".getBytes())).equals("Mi_Proyecto__final_-2.zip"), "nombre único");
    check(TerminalFiles.cleanName("../../etc/passwd").equals("passwd") && TerminalFiles.cleanName(".bashrc").equals("bashrc")
          && TerminalFiles.cleanName("año ñ.txt").equals("año_ñ.txt"), "rutas y puntos");
    int[] code = new int[1];
    String list = new String(get("http://127.0.0.1:" + port + "/lista", code), StandardCharsets.UTF_8);
    check(code[0] == 200 && list.equals("1\tMi_Proyecto__final_.zip\t3000001\n2\tMi_Proyecto__final_-2.zip\t3\n"), "lista: " + list);
    byte[] got = get("http://127.0.0.1:" + port + "/f/1", code);
    check(code[0] == 200 && Arrays.equals(got, data), "contenido");
    check(f.pending() == 1, "se entrega una vez");
    get("http://127.0.0.1:" + port + "/f/1", code);
    check(code[0] == 404, "segunda vez: 404");
    if (System.getenv("SOLO_SERVIR") != null) {  // para probar recibir y al-telefono con busybox
      f.offer("prueba.bin", data.length, () -> new ByteArrayInputStream(data));
      Files.write(dir.resolve("..").resolve("tx-esperado.bin"), data);
      System.out.println("SIRVIENDO " + dir); System.out.flush();
      Thread.sleep(Long.parseLong(System.getenv("SOLO_SERVIR")));
      return;
    }
    HttpURLConnection c = (HttpURLConnection) new URL("http://127.0.0.1:" + port + "/bajar?n=informe%20final.md").openConnection();
    c.setDoOutput(true); c.setRequestMethod("POST"); c.setFixedLengthStreamingMode(data.length);
    try (OutputStream o = c.getOutputStream()) { o.write(data); }
    String r = new String(c.getInputStream().readAllBytes(), StandardCharsets.UTF_8);
    check(c.getResponseCode() == 200 && r.contains("informe_final.md"), "subida: " + r);
    check(Arrays.equals(Files.readAllBytes(dir.resolve("informe_final.md")), data), "subida completa");
    f.stop();
    System.out.println("TERMINAL_FILES_PASS");
  }
}
