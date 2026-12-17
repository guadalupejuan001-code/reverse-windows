package com.reversewindows.android;

import android.app.AlertDialog;
import android.graphics.Typeface;
import android.view.View;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.Spinner;
import android.widget.TextView;
import org.json.JSONObject;

/** One local, read-only inspector. The VM owner captures only on open and on explicit refresh. */
final class KernelDebugPanel {
    private final MainActivity activity;
    private final VmWorker owner;
    private final long session;
    private final AlertDialog dialog;
    private final Spinner cpus, sections;
    private final TextView heading, detail;
    private final ScrollView scroll;
    private AlertDialog formatDialog;
    private KernelInspection sample;
    private boolean busy;

    KernelDebugPanel(MainActivity activity, VmWorker owner) {
        this.activity = activity;
        this.owner = owner;
        session = owner.kernelDebugSessionToken();
        LinearLayout body = activity.column();
        int pad = activity.dp(14);
        body.setPadding(pad, pad / 2, pad, 0);
        heading = activity.label("", 14, MainActivity.ACCENT);
        activity.add(body, heading, 0);
        // A single scroll container lets compact landscape screens reach every control.
        scroll = new ScrollView(activity);
        scroll.addView(body);
        LinearLayout row = activity.row(body);
        cpus = new Spinner(activity);
        cpus.setContentDescription("Procesador virtual de la captura");
        activity.weighted(row, cpus, 0);
        sections = new Spinner(activity);
        sections.setContentDescription("Información del kernel");
        sections.setAdapter(adapter(KernelInspection.Section.values()));
        activity.weighted(row, sections, 2);
        detail = activity.label("", 14, MainActivity.TEXT);
        detail.setTypeface(Typeface.MONOSPACE);
        detail.setTextIsSelectable(true);
        activity.add(body, detail, 6);
        dialog = activity.panelDialog().setTitle("Inspector del kernel NT").setView(scroll)
                .setPositiveButton("Actualizar", null).setNeutralButton("Guardar…", null)
                .setNegativeButton("Cerrar", null).create();
        AdapterView.OnItemSelectedListener selection = new AdapterView.OnItemSelectedListener() {
            public void onItemSelected(AdapterView<?> p, View v, int i, long id) { render(); }
            public void onNothingSelected(AdapterView<?> p) { render(); }
        };
        cpus.setOnItemSelectedListener(selection);
        sections.setOnItemSelectedListener(selection);
    }
    private <T> ArrayAdapter<T> adapter(T[] items) {
        ArrayAdapter<T> adapter = new ArrayAdapter<>(activity, android.R.layout.simple_spinner_item, items);
        adapter.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
        return adapter;
    }
    void show() {
        dialog.setOnDismissListener(d -> {
            if (formatDialog != null) formatDialog.dismiss();
            sample = null;
            activity.kernelPanelClosed(this);
        });
        dialog.show();
        dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(v -> refresh());
        dialog.getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener(v -> chooseFormat());
        refresh();
    }
    void close() {
        if (formatDialog != null) formatDialog.dismiss();
        dialog.dismiss();
    }
    private boolean active() {
        return dialog.isShowing() && owner.kernelDebugSessionToken() == session;
    }
    private void controls(boolean waiting) {
        busy = waiting;
        dialog.getButton(AlertDialog.BUTTON_POSITIVE).setEnabled(!waiting);
        dialog.getButton(AlertDialog.BUTTON_NEUTRAL).setEnabled(sample != null && !waiting);
    }
    private int cpuIndex() { return Math.max(0, cpus.getSelectedItemPosition()); }
    private int cpuId() {
        JSONObject c = sample == null ? null : sample.cpu(cpuIndex());
        return c == null ? -1 : c.optInt("id", -1);
    }
    private void refresh() {
        if (busy || !active()) return;
        final int selected = cpuId();
        controls(true);
        heading.setText("Tomando captura…");
        owner.requestKernelInspection(session, (value, error) -> {
            if (!active()) return;
            if (value == null) {
                heading.setText(error);
                controls(false);
                return;
            }
            sample = value;
            String[] labels = new String[value.cpuCount()];
            for (int i = 0; i < labels.length; i++) labels[i] = "vCPU " + value.cpu(i).optInt("id");
            cpus.setAdapter(adapter(labels));
            if (labels.length != 0) cpus.setSelection(value.findCpu(selected));
            controls(false);
            heading.setText(value.heading());
            render();
        });
    }
    private void render() {
        if (sample == null || !dialog.isShowing()) return;
        KernelInspection.Section section = (KernelInspection.Section) sections.getSelectedItem();
        if (section != null) detail.setText(sample.detail(section, cpuIndex(), owner.kernelDebugStatus()));
    }
    private void chooseFormat() {
        if (sample == null || busy || !active()) return;
        final int id = cpuId();
        JSONObject c = sample.cpu(cpuIndex());
        boolean x64 = c != null && "long64".equals(c.optString("mode")) && id >= 0;
        String json = "JSON · Captura mostrada, todas las vCPU";
        String[] options = x64 ? new String[]{json, "Minidump x64 · Nueva captura de vCPU " + id} : new String[]{json};
        formatDialog = activity.panelDialog().setTitle("Guardar captura de depuración")
                .setItems(options, (d, index) -> prepare(index == 1, id)).setNegativeButton("Cancelar", null).show();
    }
    private void prepare(boolean dump, int cpuId) {
        if (busy || !active()) return;
        controls(true);
        heading.setText("Preparando el archivo…");
        owner.prepareKernelFile(session, sample, cpuId, dump, (token, error) -> {
            if (!active()) {
                if (token != null) owner.discardKernelFile(token);
                return;
            }
            controls(false);
            if (token == null) { heading.setText(error); return; }
            heading.setText(sample.heading());
            activity.pickKernelDestination(token, dump, cpuId);
        });
    }
}
