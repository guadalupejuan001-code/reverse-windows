package com.reversewindows.android;

/** Pantalla de Terminal-X: texto, borrado de línea, color, UTF-8, respuesta a ESC[6n,
 * historial, autoajuste, pantalla alterna, cambio de tamaño, caracteres anchos,
 * color de 24 bits, ratón y pegado entre corchetes. */
import java.nio.charset.StandardCharsets;
public final class TerminalEmulatorTest {
  static void check(boolean ok, String what){ if(!ok) throw new AssertionError(what); }
  public static void main(String[] a){
    TerminalEmulator t = new TerminalEmulator(20, 5);
    StringBuilder replies = new StringBuilder();
    t.setReply(b -> replies.append(new String(b, StandardCharsets.US_ASCII)));
    byte[] in = "hola\r\n~ # ls\b\b\u001b[K\u001b[1;31mR\u001b[0m\r\nña\u001b[6n".getBytes(StandardCharsets.UTF_8);
    t.write(in, 0, in.length);
    String s = t.screenText();

    check(s.startsWith("hola\n~ # R\nña\n"), "pantalla");
    check(replies.toString().equals("\u001b[3;3R"), "respuesta 6n: "+replies);
    for (int i=0;i<10;i++){ byte[] l=("linea "+i+"\r\n").getBytes(); t.write(l,0,l.length);} 
    check(t.historySize()>0, "historial");
    byte[] w="\u001b[2J\u001b[H01234567890123456789X".getBytes(); t.write(w,0,w.length);
    check(t.screenText().startsWith("01234567890123456789\nX"), "autowrap");
    byte[] alt="\u001b[?1049h\u001b[2JVI\u001b[?1049l".getBytes(); t.write(alt,0,alt.length);
    check(t.screenText().startsWith("01234567890123456789\nX"), "pantalla alterna");
    t.resize(10,4);
    check(t.cols()==10 && t.rows()==4, "cambio de tamano");
    byte[] r="\u001b7\u001b[r\u001b[999;999H\u001b[6n\u001b8".getBytes(); replies.setLength(0); t.write(r,0,r.length);
    check(replies.toString().equals("\u001b[4;10R"), "resize de busybox: "+replies);

    // Teclado PS/2 de la pantalla: "aA" y Enter, CTRL+C y una flecha.
    java.util.List<TerminalKeys.Event> k = TerminalKeys.translate("aA\r\u0003\u001b[A".getBytes(StandardCharsets.US_ASCII));
    int[][] expected = {{0x1e,1},{0x1e,0},{0x2a,1},{0x1e,1},{0x1e,0},{0x2a,0},{0x1c,1},{0x1c,0},
                        {0x1d,1},{0x2e,1},{0x2e,0},{0x1d,0},{0xe048,1},{0xe048,0}};
    check(k.size() == expected.length, "teclas PS/2: " + k.size());
    for (int i = 0; i < expected.length; i++)
      check(k.get(i).scan == expected[i][0] && k.get(i).down == (expected[i][1] == 1), "tecla PS/2 " + i);
    // ñ y Á: AltGr (y Shift para la mayúscula) más la tecla.
    java.util.List<TerminalKeys.Event> e = TerminalKeys.translate("\u00f1\u00c1".getBytes(StandardCharsets.UTF_8));
    int[][] accents = {{0xe038,1},{0x31,1},{0x31,0},{0xe038,0},{0xe038,1},{0x2a,1},{0x1e,1},{0x1e,0},{0x2a,0},{0xe038,0}};
    check(e.size() == accents.length, "acentos PS/2: " + e.size());
    for (int i = 0; i < accents.length; i++)
      check(e.get(i).scan == accents[i][0] && e.get(i).down == (accents[i][1] == 1), "acento PS/2 " + i);
    // Anchos: un ideograma y un emoji ocupan dos columnas cada uno; un acento combinante, cero.
    TerminalEmulator u = new TerminalEmulator(10, 3);
    byte[] wide = "a\u4e2d\ud83d\ude00b\r\ne\u0301x".getBytes(StandardCharsets.UTF_8);
    u.write(wide, 0, wide.length);
    check(u.screenText().startsWith("a\u4e2d\ud83d\ude00b\nex\n"), "anchos: " + u.screenText());
    int[] cells = new int[10], st = new int[10];
    u.copyRow(0, cells, st);
    check(cells[1] == 0x4e2d && cells[2] == 0 && TerminalEmulator.wideTail(st[2]) && cells[3] == 0x1f600
          && cells[5] == 'b', "celdas anchas");
    // Un ancho que no cabe al final pasa entero a la fila siguiente.
    byte[] edge = "\u001b[3;1H123456789\u4e2d".getBytes(StandardCharsets.UTF_8);
    TerminalEmulator v = new TerminalEmulator(10, 4);
    v.write(edge, 0, edge.length);
    check(v.screenText().split("\n")[3].equals("\u4e2d"), "ancho al borde: " + v.screenText());
    // Color de 24 bits exacto.
    byte[] rgb = "\u001b[38;2;18;52;86mZ".getBytes(StandardCharsets.US_ASCII);
    u.write(rgb, 0, rgb.length);
    u.copyRow(1, cells, st);
    check(TerminalEmulator.argb(TerminalEmulator.fgOf(st[2])) == 0xff123456, "color 24 bits");
    // Ratón SGR (htop, mc) y pegado entre corchetes.
    byte[] m = "\u001b[?1000h\u001b[?1006h\u001b[?2004h".getBytes(StandardCharsets.US_ASCII);
    u.write(m, 0, m.length);
    check(new String(u.mouse(0, 4, 1, true, false), StandardCharsets.ISO_8859_1).equals("\u001b[<0;5;2M"), "raton SGR");
    check(new String(u.mouse(0, 4, 1, false, false), StandardCharsets.ISO_8859_1).equals("\u001b[<0;5;2m"), "raton suelta");
    check(u.mouse(0, 4, 1, true, true) == null, "1000 no manda arrastre");
    check(u.bracketedPaste(), "pegado 2004");
    byte[] off = "\u001b[?1006l".getBytes(StandardCharsets.US_ASCII);
    u.write(off, 0, off.length);
    check(new String(u.mouse(64, 0, 0, true, false), StandardCharsets.ISO_8859_1).equals("\u001b[M`!!"), "rueda X10");
    // Lo que OpenCode (opentui) pregunta al arrancar: DECRQM, kitty, DCS XTGETTCAP y
    // gráficos kitty por APC. Nada de eso se dibuja ni mueve el cursor; DECRQM contesta.
    TerminalEmulator q = new TerminalEmulator(40, 4);
    StringBuilder qr = new StringBuilder();
    q.setReply(b -> qr.append(new String(b, StandardCharsets.ISO_8859_1)));
    byte[] probe = ("ab\u001b[?2004$p\u001b[?2026$p\u001b[?u\u001bP+q524742\u001b\\"
        + "\u001b_Gi=31337,s=1,v=1,a=q,t=d,f=24;AAAA\u001b\\\u001b]66;w=1; \u0007cd").getBytes(StandardCharsets.ISO_8859_1);
    q.write(probe, 0, probe.length);
    check(q.screenText().startsWith("abcd\n"), "consultas de opentui: " + q.screenText());
    check(qr.toString().equals("\u001b[?2004;2$y\u001b[?2026;0$y"), "DECRQM: " + qr);
    // Cambio de tamaño con reacomodo (reflow): nada se corta por la derecha.
    TerminalEmulator f = new TerminalEmulator(20, 6);
    byte[] longLine = "root@mundo-x:~# echo abcdefghijklmnopqrstuvwxyz\r\nabcdefghijklmnopqrstuvwxyz\r\n# ".getBytes(StandardCharsets.US_ASCII);
    f.write(longLine, 0, longLine.length);
    f.resize(10, 6);  // más angosta: las líneas se vuelven a cortar, la de arriba pasa al historial
    String all = joined(f);
    check(all.contains("root@mundo-x:~# echo abcdefghijklmnopqrstuvwxyz") && all.contains("\nabcdefghijklmnopqrstuvwxyz\n"),
          "reflow angosto: " + all);
    check(f.cursorX() == 2 && f.screenText().split("\n")[f.cursorY()].equals("#"), "cursor tras reflow: " + f.cursorX() + "," + f.cursorY());
    f.resize(60, 6);  // más ancha: vuelve a ser una línea por renglón y regresan las del historial
    check(f.screenText().startsWith("root@mundo-x:~# echo abcdefghijklmnopqrstuvwxyz\nabcdefghijklmnopqrstuvwxyz\n#\n"),
          "reflow ancho: " + f.screenText());
    check(f.cursorX() == 2 && f.cursorY() == 2, "cursor ancho: " + f.cursorX() + "," + f.cursorY());
    byte[] more = "z".getBytes(StandardCharsets.US_ASCII); f.write(more, 0, 1);
    check(f.screenText().split("\n")[2].equals("# z"), "sigue escribiendo donde estaba: " + f.screenText());
    // Pantalla alterna (OpenCode): cambiar de tamaño adentro no pierde la pantalla normal.
    byte[] tui = "\u001b[?1049h\u001b[2J\u001b[HTUI".getBytes(StandardCharsets.US_ASCII);
    f.write(tui, 0, tui.length);
    f.resize(12, 5);
    byte[] exit = "\u001b[?1049l".getBytes(StandardCharsets.US_ASCII);
    f.write(exit, 0, exit.length);
    check(joined(f).contains("root@mundo-x:~# echo abcdefghijklmnopqrstuvwxyz") && f.screenText().contains("# z"),
          "salir de la alterna tras resize: " + joined(f));
    // Teclado que aparece y desaparece: menos filas y otra vez más, sin perder nada.
    TerminalEmulator kb = new TerminalEmulator(30, 8);
    for (int i = 0; i < 8; i++) { byte[] l = ("l" + i + "\r\n").getBytes(); kb.write(l, 0, l.length); }
    byte[] pr = "$ ".getBytes(); kb.write(pr, 0, pr.length);
    kb.resize(30, 4); kb.resize(30, 8);
    check(kb.screenText().equals("l1\nl2\nl3\nl4\nl5\nl6\nl7\n$\n") && kb.cursorY() == 7 && kb.cursorX() == 2,
          "teclado arriba/abajo: " + kb.screenText());
    // Tras un clear, agrandar no devuelve lo viejo encima del prompt.
    byte[] clr = "\u001b[H\u001b[2J$ ".getBytes(); kb.write(clr, 0, clr.length);
    kb.resize(30, 4); kb.resize(30, 10);
    check(kb.screenText().startsWith("$\n") && kb.cursorY() == 0, "clear respetado: " + kb.screenText());
    // Ancho al borde: al ensanchar, el relleno desaparece y el ideograma sigue a su línea.
    TerminalEmulator wd = new TerminalEmulator(10, 4);
    byte[] wt = "123456789\u4e2d!".getBytes(StandardCharsets.UTF_8); wd.write(wt, 0, wt.length);
    wd.resize(20, 4);
    check(wd.screenText().startsWith("123456789\u4e2d!\n"), "ancho reacomodado: " + wd.screenText());
    System.out.println("TERMINAL_EMULATOR_PASS");
  }

  /** Historial + pantalla, una fila por línea. */
  static String joined(TerminalEmulator t) {
    StringBuilder sb = new StringBuilder();
    int cols = t.cols();
    int[] c = new int[cols], s = new int[cols];
    for (int r = -t.historySize(); r < t.rows(); r++) {
      t.copyRow(r, c, s);
      int end = cols; while (end > 0 && c[end - 1] == ' ') end--;
      for (int i = 0; i < end; i++) if (c[i] != 0) sb.appendCodePoint(c[i]);
      if (end < cols || r == t.rows() - 1) sb.append('\n');
    }
    return sb.toString();
  }
}
