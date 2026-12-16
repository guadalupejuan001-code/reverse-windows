package com.reversewindows.android;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/** Immutable view of one sample. Changing sections or CPUs never reads the guest. */
final class KernelInspection {
    enum Section {
        REGISTERS("Registros y memoria"), MODULES("Módulos cargados"),
        PROCESSES("Procesos"), THREADS("Hilos y esperas"), TRANSPORT("Conexión con el PC");
        final String title;
        Section(String title) { this.title = title; }
        @Override public String toString() { return title; }
    }

    final String json;
    final JSONObject root;
    private final JSONArray processors;

    KernelInspection(String json) throws JSONException {
        this.json = json;
        root = new JSONObject(json);
        if (!"reverse-windows-kd-snapshot-v1".equals(root.getString("schema")))
            throw new JSONException("Formato de captura desconocido");
        processors = root.getJSONArray("processors");
    }

    int cpuCount() { return processors.length(); }
    JSONObject cpu(int index) { return processors.optJSONObject(index); }
    int findCpu(int id) {
        for (int i = 0; i < cpuCount(); ++i)
            if (cpu(i).optInt("id", -1) == id) return i;
        return 0;
    }
    String heading() {
        return "Etapa  " + field(root.optJSONObject("windows_boot"), "stage") +
                "\nPasos de la sesión  " + field(root, "session_steps");
    }
    private static String field(JSONObject o, String key) {
        return o == null || o.isNull(key) ? "sin dato" : o.optString(key);
    }
    private static String preview(JSONObject pages, String name, String address) {
        JSONObject p = pages == null ? null : pages.optJSONObject(name);
        if (p == null) return "sin página capturada";
        if (!"ok".equals(p.optString("status"))) return field(p, "status") + " · " + field(p, "physical_status");
        // Each page starts at a 4 KiB boundary; stop at the end of this captured page.
        String hex = p.optString("bytes_hex");
        if (!address.matches("0x[0-9a-fA-F]{16}")) return "dirección desconocida";
        int byteOffset = Integer.parseInt(address.substring(address.length() - 3), 16);
        StringBuilder s = new StringBuilder();
        for (int i = byteOffset * 2; i + 1 < hex.length() && i < (byteOffset + 16) * 2; i += 2) {
            if (s.length() > 0) s.append(' ');
            s.append(hex, i, i + 2);
        }
        return s.length() == 0 ? "sin bytes capturados" : s.toString();
    }
    private static String moduleAt(JSONObject nt, String address) {
        JSONObject list = nt == null ? null : nt.optJSONObject("modules");
        JSONArray entries = list == null ? null : list.optJSONArray("entries");
        if (entries == null || !address.startsWith("0x")) return "";
        long rip;
        try { rip = Long.parseUnsignedLong(address.substring(2), 16); }
        catch (NumberFormatException e) { return ""; }
        for (int i = 0; i < entries.length(); i++) {
            JSONObject entry = entries.optJSONObject(i);
            if (entry == null || entry.isNull("name")) continue;
            String base = entry.optString("base");
            long size = entry.optLong("size", 0);
            if (!base.startsWith("0x") || size <= 0) continue;
            try {
                long start = Long.parseUnsignedLong(base.substring(2), 16);
                long offset = rip - start;
                if (Long.compareUnsigned(rip, start) >= 0 && Long.compareUnsigned(offset, size) < 0)
                    return "  " + entry.optString("name") + "+0x" + Long.toHexString(offset);
            } catch (NumberFormatException ignored) { }
        }
        return "";
    }
    private String registers(JSONObject c, JSONObject nt) {
        if (c == null) return "Sin vCPU iniciadas en esta captura.";
        JSONObject gpr = c.optJSONObject("gpr"), pages = c.optJSONObject("pages");
        String rip = field(c, "rip"), rsp = field(gpr, "rsp");
        JSONObject codePage = pages == null ? null : pages.optJSONObject("rip");
        String location = codePage != null && "ok".equals(codePage.optString("status")) ? moduleAt(nt, rip) : "";
        JSONObject symbol = c.optJSONObject("nt_symbol");
        if (symbol != null && !symbol.isNull("name") && !symbol.isNull("displacement")) {
            long displacement = symbol.optLong("displacement", -1);
            if (displacement >= 0) location = "  nt!" + symbol.optString("name") + "+0x" + Long.toHexString(displacement);
        }
        StringBuilder b = new StringBuilder()
                .append("Modo  ").append(field(c, "mode")).append("   CPL  ").append(field(c, "cpl"))
                .append("\nPasos de esta vCPU  ").append(field(c, "steps"))
                .append("\nRIP · Instrucción\n").append(rip).append(location)
                .append("\nRSP · Pila\n").append(rsp)
                .append("\nCR3 · Tablas de páginas\n").append(field(c, "cr3"))
                .append("\nRFLAGS  ").append(field(c, "rflags"))
                .append("\nGS      ").append(field(c, "gs_base"))
                .append("\n\nBytes en RIP\n").append(preview(pages, "rip", rip))
                .append("\nBytes en RSP\n").append(preview(pages, "rsp", rsp));
        JSONArray threads = nt == null ? null : nt.optJSONArray("current_threads");
        JSONObject thread = null;
        if (threads != null) for (int i = 0; i < threads.length(); i++) {
            JSONObject t = threads.optJSONObject(i);
            if (t != null && t.optInt("cpu", -1) == c.optInt("id", -2)) { thread = t; break; }
        }
        b.append("\n\nHilo actual de NT\n");
        if (thread == null || thread.isNull("state") && thread.isNull("pid") && thread.isNull("tid")) b.append(field(nt, "status")).append(" · sin hilo identificado");
        else {
            b.append("ETHREAD  ").append(field(thread, "thread")).append("\nPID  ").append(field(thread, "pid"))
                    .append("   TID  ").append(field(thread, "tid")).append("\nEstado  ").append(field(thread, "state"));
            if (!thread.isNull("wait_reason")) b.append("   Motivo de espera  ").append(field(thread, "wait_reason"));
        }
        return b.toString();
    }
    private static String threads(JSONObject nt) {
        JSONArray lists = nt.optJSONArray("thread_lists");
        if (lists == null) return "La captura carece de las listas de hilos.";
        StringBuilder b = new StringBuilder("Procesos inspeccionados  ").append(lists.length())
                .append("\nCada hilo incluye como máximo su primer bloque de espera. El objeto puede quedar sin verificar.");
        JSONObject processes = nt.optJSONObject("processes");
        JSONArray entries = processes == null ? null : processes.optJSONArray("entries");
        for (int i = 0; i < lists.length(); i++) {
            JSONObject list = lists.optJSONObject(i);
            if (list == null) continue;
            String pid = field(list, "pid");
            b.append("\n\nPID  ").append(pid);
            if (entries != null && !list.isNull("pid")) for (int k = 0; k < entries.length(); k++) {
                JSONObject proc = entries.optJSONObject(k);
                if (proc != null && pid.equals(proc.optString("pid")) && !proc.isNull("name")) {
                    b.append(" · ").append(proc.optString("name"));
                    break;
                }
            }
            JSONObject threads = list.optJSONObject("threads");
            JSONArray items = threads == null ? null : threads.optJSONArray("entries");
            b.append("\nEstado de la lista  ").append(field(threads, "status"));
            if (items == null) continue;
            for (int k = 0; k < items.length(); k++) {
                JSONObject t = items.optJSONObject(k);
                if (t == null) continue;
                b.append("\nTID  ").append(field(t, "tid")).append(" · Estado  ").append(field(t, "state"))
                        .append("\nETHREAD  ").append(field(t, "thread"));
                if (t.has("owner_matches") && !t.optBoolean("owner_matches"))
                    b.append("\nVínculo con el proceso sin verificar");
                if (!t.isNull("wait_reason")) b.append("\nMotivo de espera  ").append(field(t, "wait_reason"));
                if (!t.isNull("wait_object")) {
                    b.append("\nPrimer objeto  ").append(field(t, "wait_object"))
                            .append(" · Tipo  ").append(field(t, "wait_object_type"));
                } else if (t.optInt("state", -1) == 5) {
                    b.append("\nPrimer objeto de espera sin verificar");
                }
                b.append('\n');
            }
        }
        return b.toString();
    }

    String detail(Section section, int selected, String bridge) {
        JSONObject nt = root.optJSONObject("nt");
        if (section == Section.REGISTERS) return registers(cpu(selected), nt);
        if (section == Section.TRANSPORT) {
            JSONObject kd = root.optJSONObject("kd");
            if (kd == null) return bridge + "\n\nPuedes preparar COM1 antes de iniciar la próxima sesión.";
            return "Puente ADB  " + bridge + "\nAl tomar la captura  " +
                    (kd.optBoolean("connected") ? "ADB conectado" : "ADB sin cliente") +
                    "\nCOM1 del invitado\nBytes enviados  " + field(kd, "guest_tx") +
                    "\nBytes recibidos  " + field(kd, "guest_rx") +
                    "\nBytes descartados  " + field(kd, "discarded") +
                    "\nDesbordamientos de transmisión  " + field(kd, "tx_overruns") +
                    "\n\nWinDbg en el PC confirma cuándo el kernel acepta la sesión KD.";
        }
        if (nt == null || !"identity_verified".equals(nt.optString("status")))
            return "Perfil NT sin verificar en esta captura.\n" + field(nt, "reason");
        if (section == Section.THREADS) return threads(nt);
        boolean modules = section == Section.MODULES;
        JSONObject list = nt.optJSONObject(modules ? "modules" : "processes");
        JSONArray entries = list == null ? null : list.optJSONArray("entries");
        StringBuilder b = new StringBuilder("Estado de lectura  ").append(field(list, "status"))
                .append("\nEntradas capturadas  ").append(entries == null ? "sin dato" : entries.length());
        if (entries != null) for (int i = 0; i < entries.length(); i++) {
            JSONObject e = entries.optJSONObject(i);
            b.append("\n\n").append(field(e, "name")).append('\n');
            if (modules) b.append(field(e, "base")).append(" · ").append(field(e, "size")).append(" bytes");
            else b.append("PID  ").append(field(e, "pid")).append(" · Hilos  ").append(field(e, "threads"));
        }
        return b.toString();
    }
}
