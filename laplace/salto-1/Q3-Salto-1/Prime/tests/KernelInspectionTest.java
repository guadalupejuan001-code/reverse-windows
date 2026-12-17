package com.reversewindows.android;

import org.json.JSONArray;
import org.json.JSONObject;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.Comparator;

/** Host JVM using the Android org.json implementation. Optional argument: native kd_snapshot::cpu JSON. */
public final class KernelInspectionTest {
    private static int checks;
    private static void require(boolean pass, String message) {
        checks++;
        if (!pass) throw new AssertionError(message);
    }
    private static void contains(String value, String part) { require(value.contains(part), part + " in " + value); }
    private static void missing(KernelExportFile f, String token) throws Exception {
        try (InputStream unexpected = f.open(token)) { throw new AssertionError("Exportó otro archivo"); }
        catch (IOException expected) { ++checks; }
    }
    private static void savedExactly(KernelExportFile f, String token, byte[] bytes) throws Exception {
        try (InputStream in = f.open(token)) { require(Arrays.equals(in.readAllBytes(), bytes), "Archivo alterado"); }
    }
    public static void main(String[] args) throws Exception {
        JSONObject page = new JSONObject().put("status", "ok").put("bytes_hex", "00".repeat(4094) + "abff");
        JSONObject pages = new JSONObject().put("rip", page).put("rsp",
                new JSONObject().put("status", "page_not_present").put("physical_status", "unreadable"));
        JSONObject cpu = new JSONObject().put("id", 4).put("mode", "long64").put("rip", "0xfffff800471acffe")
                .put("gpr", new JSONObject().put("rsp","0x0000000000123010")).put("cr3", "0x11000").put("pages", pages);
        JSONObject mod = new JSONObject().put("name", "ntoskrnl.exe").put("size", 4096).put("base","0xfffff800471ac000");
        JSONObject proc = new JSONObject().put("name","System").put("pid","0x4").put("threads", 17);
        JSONObject thread = new JSONObject().put("cpu",4).put("thread", "0xfffff10010000000").put("pid","0x4")
                .put("tid","0x28").put("state", 2).put("wait_reason", JSONObject.NULL);
        JSONObject nt = new JSONObject().put("status","identity_verified").put("current_threads", new JSONArray().put(thread))
                .put("modules", new JSONObject().put("status","entry_limit").put("entries", new JSONArray().put(mod)))
                .put("processes", new JSONObject().put("status","ok").put("entries", new JSONArray().put(proc)));
        JSONObject root = new JSONObject().put("schema","reverse-windows-kd-snapshot-v1")
                .put("windows_boot", new JSONObject().put("stage","post_uefi")).put("session_steps",6317739422L)
                .put("processors", new JSONArray().put(new JSONObject().put("id", 0)).put(cpu)).put("nt", nt);
        String raw = root.toString();
        KernelInspection sample = new KernelInspection(raw);
        require(sample.json.equals(raw), "JSON original");
        contains(sample.heading(),"post_uefi"); contains(sample.heading(),"6317739422");
        require(sample.cpuCount()==2 && sample.findCpu(4)==1, "Identidad de vCPU no contigua");
        String detail=sample.detail(KernelInspection.Section.REGISTERS, 1, "");
        for (String s : new String[]{"0xfffff800471acffe", "0x0000000000123010", "0x11000", "ab ff",
                "page_not_present", "0x28", "0x4", "ntoskrnl.exe+0xffe"}) contains(detail, s);
        require(!detail.contains("Motivo de espera"), "Motivo de espera fabricado");
        contains(sample.detail(KernelInspection.Section.MODULES, 0,""), "ntoskrnl.exe");
        contains(sample.detail(KernelInspection.Section.MODULES, 0,""), "entry_limit");
        contains(sample.detail(KernelInspection.Section.PROCESSES, 0,""), "System");
        contains(sample.detail(KernelInspection.Section.REGISTERS, 0,""), "sin hilo identificado");
        contains(sample.detail(KernelInspection.Section.TRANSPORT, 0,"Desactivado"), "Desactivado");
        JSONObject waiting = new JSONObject().put("tid","0xff").put("state",5).put("wait_reason",7)
                .put("wait_object", "0xfffff800471ac700").put("wait_object_type", 1);
        JSONObject partial = new JSONObject().put("tid","0xaa").put("state",5).put("owner_matches",false).put("wait_object", JSONObject.NULL);
        nt.put("thread_lists", new JSONArray().put(new JSONObject().put("pid","0x4").put("threads",
                new JSONObject().put("entries", new JSONArray().put(waiting).put(partial)).put("status","time_limit"))));
        String waitingInfo = new KernelInspection(root.toString()).detail(KernelInspection.Section.THREADS, 1, "");
        for (String s : new String[]{"System","0xff","0xaa","time_limit","0xfffff800471ac700","Primer objeto de espera sin verificar","Vínculo con el proceso sin verificar"})
            contains(waitingInfo, s);
        page.put("status","not_present");
        require(!new KernelInspection(root.toString()).detail(KernelInspection.Section.REGISTERS,1,"")
                .contains("ntoskrnl.exe+0xffe"), "Se adjudicó un módulo en un CR3 sin página RIP legible");
        page.put("status","ok");
        cpu.put("nt_symbol", new JSONObject().put("name", "KiIdleLoop").put("displacement", 23));
        contains(new KernelInspection(root.toString()).detail(KernelInspection.Section.REGISTERS, 1, ""), "nt!KiIdleLoop+0x17");
        root.put("nt", new JSONObject().put("status", "profile_unavailable").put("reason","unverified-pdb"));
        root.put("kd", new JSONObject().put("connected",true).put("guest_tx",5).put("guest_rx",0));
        sample = new KernelInspection(root.toString());
        contains(sample.detail(KernelInspection.Section.MODULES,0,""), "unverified-pdb");
        String transport = sample.detail(KernelInspection.Section.TRANSPORT,0,"Conectado");
        contains(transport,"ADB conectado"); contains(transport,"Bytes recibidos  0");
        if (args.length == 1) {
            JSONObject captured = new JSONObject(Files.readString(Path.of(args[0])));
            root.put("processors",new JSONArray().put(captured));
            sample = new KernelInspection(root.toString());
            detail = sample.detail(KernelInspection.Section.REGISTERS,0,"");
            contains(detail,captured.getString("rip")); contains(detail,captured.getString("cr3"));
            contains(detail,captured.getJSONObject("gpr").getString("rsp"));
        }

        Path dir = Files.createTempDirectory("reverse-kd-export");
        try {
            KernelExportFile store = new KernelExportFile(dir.toFile());
            byte[] json = raw.getBytes(StandardCharsets.UTF_8);
            String token = store.prepare(json);
            // A picker can outlive both Activity and worker; open via a newly constructed store.
            KernelExportFile reopened = new KernelExportFile(dir.toFile());
            savedExactly(reopened, token, json);
            missing(reopened, "otro-token");
            byte[] dump = {0x4d,0x44,0x4d,0x50,0,-1,0};
            String binaryToken = reopened.prepare(dump);
            missing(store, token); store.discard(token);
            savedExactly(store, binaryToken, dump);
            try (var files = Files.list(dir)) { require(files.count()==1, "Más de una captura privada pendiente"); }
            store.discard(binaryToken); missing(reopened,binaryToken);
        } finally {
            try (var paths = Files.walk(dir)) {
                for (Path p : paths.sorted(Comparator.reverseOrder()).toList()) Files.deleteIfExists(p);
            }
        }
        System.out.println("kernel_inspection JVM Linux: " + checks + " comprobaciones correctas");
    }
}
