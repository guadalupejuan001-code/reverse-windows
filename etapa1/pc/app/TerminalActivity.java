package com.reversewindows.android;

import android.app.*;
import android.content.*;
import android.database.Cursor;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.*;
import android.provider.MediaStore;
import android.provider.OpenableColumns;
import android.view.*;
import android.view.inputmethod.InputMethodManager;
import android.widget.*;
import java.io.*;
import java.nio.charset.StandardCharsets;
import org.json.JSONObject;

/** The power panel controls devices only. The installer belongs to the user. */
public final class TerminalActivity extends Activity implements TerminalMachine.Listener {
    private static final int BG=0xff0c131e,PANEL=0xff162233,LINE=0xff28384c,FG=0xfff4f7fb,
        DIM=0xffadbed3,MINT=0xff72e4c3,WARN=0xffffbe86, PICK=60;
    private final TerminalMachine pc=TerminalMachine.get();
    private SharedPreferences prefs;
    private LinearLayout home,live;
    private ScrollView panel;
    private TerminalView term;
    private TerminalScreen screen;
    private TextView info,flow,serialButton,trackButton;
    private boolean serial,track;
    private float lastX,lastY;
    private long touched;
    private boolean moved;
    private final Handler ui=new Handler(Looper.getMainLooper());
    private int dp(int n){ return Math.round(n*getResources().getDisplayMetrics().density); }
    private LinearLayout layout(boolean column) {
        LinearLayout l=new LinearLayout(this);
        l.setOrientation(column?LinearLayout.VERTICAL:LinearLayout.HORIZONTAL);
        l.setGravity(Gravity.CENTER_VERTICAL);
        return l;
    }
    private GradientDrawable bg(int fill,int border) {
        GradientDrawable b=new GradientDrawable();
        b.setColor(fill);b.setCornerRadius(dp(12));b.setStroke(dp(1),border);return b;
    }
    private TextView text(String value,int size,int color,boolean bold){
        TextView t=new TextView(this);
        t.setText(value); t.setTextSize(size);t.setTextColor(color);
        t.setTypeface(Typeface.create("sans-serif",bold?Typeface.BOLD:Typeface.NORMAL));
        t.setGravity(Gravity.CENTER_VERTICAL);t.setLineSpacing(dp(1),1);
        return t;
    }
    private TextView label(String s) {
        TextView t=text(s,11,MINT,true);
        t.setLetterSpacing(.13f);return t;
    }
    private void add(LinearLayout parent,View view,int above) {
        LinearLayout.LayoutParams lp=new LinearLayout.LayoutParams(-1,-2);
        lp.topMargin=dp(above);
        parent.addView(view,lp);
    }
    private void pair(LinearLayout row,View a,View b) {
        row.addView(a,new LinearLayout.LayoutParams(0,-2,1));
        LinearLayout.LayoutParams lp=new LinearLayout.LayoutParams(0,-2,1);
        lp.leftMargin=dp(8);row.addView(b,lp);
    }
    private TextView button(String title,boolean primary,Runnable click) {
        TextView b=text(title,14,primary?BG:FG,true);
        b.setBackground(bg(primary?MINT:LINE,primary?MINT:0xff34465b));
        b.setGravity(Gravity.CENTER); b.setMinHeight(dp(48));b.setPadding(dp(10),dp(7),dp(10),dp(7));
        b.setFocusable(true);b.setOnClickListener(v->click.run());
        b.setOnFocusChangeListener((v,f)->v.setAlpha(f?.8f:1));
        b.setOnTouchListener((v,e)->{ v.setAlpha(e.getActionMasked()==MotionEvent.ACTION_DOWN?.65f:1);return false;});
        return b;
    }
    private LinearLayout card(String title) {
        LinearLayout box=layout(true);
        box.setPadding(dp(16),dp(15),dp(16),dp(16));box.setBackground(bg(PANEL,LINE));
        add(box,label(title),0); add(home,box,14);return box;
    }
    private void row(LinearLayout box,String field,String value) {
        LinearLayout r=layout(false);
        TextView val=text(value,14,FG,true); val.setGravity(Gravity.END);
        r.addView(text(field,14,DIM,false),new LinearLayout.LayoutParams(0,-2,1));
        r.addView(val);add(box,r,9);
    }
    private Uri media() {
        String value=prefs.getString("iso",null);return value==null?null:Uri.parse(value);
    }
    private void powerPanel() {
        home.removeAllViews();
        add(home,label("MUNDO X    /    UEFI  x86-64"),0);
        add(home,text("Prime PC 10",34,FG,true),3);
        info=text(pc.status(),14,pc.status().startsWith("Placa verificada")?MINT:WARN,false);
        add(home,info,4);
        boolean busy=pc.busy();
        if(busy && !pc.checking()) {
            add(home,button("Volver a la pantalla",true,this::monitor),14);
        }
        LinearLayout box=card("01    /    MEDIO EXTRAÍBLE");
        boolean selected=media()!=null;
        TextView file=text(selected?prefs.getString("name","ISO"):"Sin ISO",18,FG,true);
        file.setMaxLines(2);file.setEllipsize(android.text.TextUtils.TruncateAt.MIDDLE);
        add(box,file,7);
        add(box,text(selected?"USB virtual  ·  Solo lectura":"Elige una ISO de instalación UEFI x64.",14,DIM,false),4);
        if(!busy) {
            if(selected) {
                add(box,button("Arrancar desde ISO",true,()->boot(media())),13);
                LinearLayout options=layout(false);
                pair(options,button("Cambiar ISO",false,this::pick),button("Expulsar",false,()->select(null,"")));
                add(box,options,8);
            } else add(box,button("Elegir ISO",true,this::pick),12);
        }
        box=card("02    /    DISCO INTERNO");
        add(box,text("QSSD NVMe   ·   2 TB",18,FG,true),7);
        add(box,text("El arranque desde disco deja el USB desconectado. Los datos se conservan al apagar.",14,DIM,false),5);
        if(!busy) add(box,button("Arrancar desde QSSD",!selected && new File(getFilesDir(),"pc.rqvd").exists(),()->boot(null)),12);
        box=card("03    /    PLACA VIRTUAL");
        row(box,"CPU","8 núcleos  ·  16 hilos");
        row(box,"QRAM por semilla","64 GiB lógicos");
        row(box,"Bus de memoria","512 bits");
        row(box,"Vídeo","GOP  ·  C08");
        row(box,"Ejecución","Laplace  ·  SMP automático");
        if(!busy) add(box,button("Comprobar placa",false,()->{
            pc.start(getApplicationContext(),true,null);powerPanel();
        }),14);
        else if(pc.checking()) add(box,text("Prueba en curso…",14,MINT,false),12);
        if(pc.report()!=null) {
            add(box,button("Ver resultados",false,this::results),10);
            add(box,button("Guardar JSON",false,pc::snapshot),8);
        }
        add(home,text("La compatibilidad depende del cargador y los controladores del sistema que instales. El QSSD ocupa espacio a medida que se escribe. Al desinstalar la app se borra su disco.",13,DIM,false),15);
    }
    private void results(){
        StringBuilder b=new StringBuilder();
        try {
            JSONObject doc=new JSONObject(pc.report());
            if(doc.has("checks")) {
                JSONObject c=doc.getJSONObject("checks");
                String[][] tests={{"CPU x86-64","cpu_x64"},{"QRAM","quantum_ram_guest"},{"Bus de RAM","ram_transport"},
                    {"Acceso a RAM","ram"},{"APIC local","lapic"},
                    {"Tablas ACPI","acpi_tables"},{"Mapa de procesadores","madt_topology"},
                    {"Registro de reinicio","acpi_reset"},{"24 entradas I/O APIC","ioapic_24"},
                    {"Botón ACPI y señal SCI","acpi_power_sci"},{"Confirmación de interrupción","ioapic_eoi"},
                    {"USB 3 en PCI","pci_usb3"},{"NVMe en PCI","pci_nvme"},
                    {"Lectura QSSD","qssd"},{"Identificación NVMe","qssd_nvme"},{"Vídeo UEFI","vga"},{"Bloques Éter","ether_quantum_block"}};
                for(String[] item:tests) b.append(c.optBoolean(item[1])?"✓   ":"×   ").append(item[0]).append('\n');
                b.append("\nLa prueba no arranca un sistema ni valida un controlador 3D.");
            } else {
                b.append("Origen   ").append(doc.optString("source")).append("\nEstado   ").append(doc.optString("status"));
                if(doc.has("uefi_boot")) b.append("\nEscrituras UEFI al QSSD   ").append(doc.getJSONObject("uefi_boot").optLong("qssd_block_writes"));
                JSONObject topology=doc.optJSONObject("cpu_topology");
                if(topology!=null) {
                    b.append("\nCPU virtuales iniciadas   ").append(topology.optInt("started"))
                     .append(" / ").append(topology.optInt("logical_processors"));
                    b.append("\nHilos disponibles para la PC   ").append(topology.optInt("host_workers_capacity"));
                    b.append("\nPico de hilos con trabajo en grupo   ").append(topology.optInt("host_workers_peak_dispatch"));
                    b.append("\nGrupos con varios hilos   ").append(topology.optLong("multi_worker_dispatches"));
                    b.append("\nPasos de Laplace fuera del bus   ").append(topology.optLong("laplace_private_steps"));
                    b.append("\nTurnos de bus agrupados   ").append(topology.optLong("bus_backoff_rounds"));
                    JSONObject state=doc.optJSONObject("mundo_x_state");
                    JSONObject wait=state==null?null:state.optJSONObject("causal_wait");
                    if(wait!=null) b.append("\nEsperas detectadas por Laplace   ").append(wait.optLong("parks"));
                }
                JSONObject circuit=doc.optJSONObject("laplace_circuit");
                if(circuit!=null) {
                    b.append("\nCPU que usaron el circuito   ").append(circuit.optLong("cpus"));
                    b.append("\nPasos del circuito en registros   ").append(circuit.optLong("register_steps"));
                    b.append("\nPasos del circuito en memoria   ").append(circuit.optLong("memory_steps"));
                    b.append("\nEscrituras agrupadas   ").append(circuit.optLong("folded_stores"));
                    if(circuit.optInt("last_width")>0) b.append("\nHilos seleccionados al medir   ").append(circuit.optInt("last_width"));
                    b.append("\nTurnos ajustados al bucle   ").append(circuit.optLong("aligned_turns"));
                }
                JSONObject host=doc.optJSONObject("android_host");
                if(host!=null) {
                    b.append("\nVentanas de ejecución   ").append(host.optLong("windows"));
                    b.append("\nConsultas COM1 vacías evitadas   ").append(host.optLong("serial_empty_windows"));
                    b.append("\nHilos comunicados a Android   ").append(host.optInt("hint_peak_threads"));
                    b.append("\nInformes de rendimiento   ").append(host.optLong("hint_reports"));
                }
                JSONObject p=doc.optJSONObject("pc_power");
                if(p!=null) {
                    b.append("\nPulsaciones ACPI   ").append(p.optLong("power_requests"));
                    b.append("\nReconocidas   ").append(p.optLong("power_acknowledged"));
                    b.append("\nInterrupciones SCI   ").append(p.optLong("sci_deliveries"));
                    b.append("\nApagado S5   ").append(p.optBoolean("s5")?"Sí":"No");
                }
                JSONObject m=doc.optJSONObject("machine");
                if(m!=null) b.append("\n").append(m.optString("message",""));
            }
        } catch(Exception e){ b.append("Consulta el JSON de diagnóstico."); }
        new AlertDialog.Builder(this).setTitle("Última ejecución").setMessage(b.toString())
            .setPositiveButton("Cerrar",null).setNeutralButton("Guardar JSON",(d,w)->pc.snapshot()).show();
    }
    private void pick(){
        Intent i=new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
            .setType("*/*").addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION|Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
        try {startActivityForResult(i,PICK);} catch(ActivityNotFoundException e) {toast("Falta el selector de archivos.");}
    }
    @Override protected void onActivityResult(int code,int result,Intent data) {
        super.onActivityResult(code,result,data);
        if(code!=PICK || result!=RESULT_OK || data==null || data.getData()==null || pc.busy()) return;
        Uri uri=data.getData();
        if(!"content".equals(uri.getScheme())){ toast("Elige un archivo local."); return; }
        String name="ISO seleccionada";
        try(Cursor c=getContentResolver().query(uri,new String[]{OpenableColumns.DISPLAY_NAME},null,null,null)){
            if(c!=null && c.moveToFirst()) name=c.getString(0);
        } catch(RuntimeException ignored) {}
        try {getContentResolver().takePersistableUriPermission(uri,Intent.FLAG_GRANT_READ_URI_PERMISSION);}
        catch(SecurityException e){ toast("Puede ser necesario volver a elegir el archivo al reiniciar la app."); }
        select(uri,name);
    }
    private void select(Uri next,String name){
        if(pc.busy()) return;
        Uri old=media();
        prefs.edit().putString("iso",next==null?null:next.toString()).putString("name",name).apply();
        if(old!=null && !old.equals(next)) try {
            getContentResolver().releasePersistableUriPermission(old,Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch(SecurityException ignored) {}
        powerPanel();
    }
    private void boot(Uri uri) {
        if(pc.busy())return;
        screen.clear();
        if(pc.start(getApplicationContext(),false,uri)){
            monitor();
            powerPanel();
        }
    }
    private void panel(){
        getSystemService(InputMethodManager.class).hideSoftInputFromWindow(term.getWindowToken(),0);
        panel.setVisibility(View.VISIBLE);live.setVisibility(View.GONE);
        powerPanel();panel.scrollTo(0,0);
    }
    private void monitor() {
        panel.setVisibility(View.GONE);live.setVisibility(View.VISIBLE);
        serial=false;track=false; display();
        term.requestFocus();
    }
    private void display() {
        screen.setVisibility(serial?View.GONE:View.VISIBLE); pc.setSerial(serial);
        serialButton.setText(serial?"Vídeo":"COM1");
        trackButton.setText(track?"Ratón ✓":"Ratón");
        trackButton.setTextColor(track?MINT:FG);
        trackButton.setVisibility(serial?View.GONE:View.VISIBLE);
        term.invalidate();
    }
    private void off(){
        if(!pc.busy()){panel();return;}
        new AlertDialog.Builder(this).setTitle("Apagar la PC")
            .setMessage("El botón ACPI envía una pulsación al sistema instalado. El sistema decide cómo responder. Si sigue encendido, puedes volver a este menú.")
            .setPositiveButton("Pulsar botón ACPI",(d,w)->{
                if(pc.powerButton()) toast("Solicitud enviada a la PC");
            })
            .setNegativeButton("Cancelar",null)
            .setNeutralButton("Forzar…",(d,w)->forceOff()).show();
    }
    private void forceOff(){
        if(!pc.busy() || pc.checking())return;
        new AlertDialog.Builder(this).setTitle("Cortar la alimentación")
            .setMessage("Apaga desde el sistema instalado siempre que puedas. Si fuerzas el apagado, puedes perder cambios que el invitado aún tenga en memoria.")
            .setNegativeButton("Cancelar",null).setPositiveButton("Forzar apagado",(d,w)->pc.stop()).show();
    }
    private LinearLayout strip() {
        HorizontalScrollView scroll=new HorizontalScrollView(this);
        LinearLayout l=layout(false); scroll.addView(l);
        live.addView(scroll,new LinearLayout.LayoutParams(-1,dp(46)));
        return l;
    }
    private TextView key(LinearLayout parent,String value,Runnable run) {
        TextView t=button(value,false,run);
        t.setMinHeight(dp(40));t.setMinWidth(dp(43));t.setPadding(dp(10),0,dp(10),0);
        LinearLayout.LayoutParams lp=new LinearLayout.LayoutParams(-2,dp(40));lp.rightMargin=dp(4);
        parent.addView(t,lp);return t;
    }
    private boolean touch(View v, MotionEvent e){
        if(!track) return false;
        float x=e.getX(),y=e.getY();
        switch(e.getActionMasked()){
            case MotionEvent.ACTION_DOWN:
                touched=e.getEventTime();lastX=x;lastY=y;moved=false;break;
            case MotionEvent.ACTION_MOVE:
                int dx=Math.round(x-lastX),dy=Math.round(y-lastY);
                if(dx!=0 || dy!=0){
                    pc.pointer(dx,dy,0);moved=true;
                    lastX=x;lastY=y;
                }
                break;
            case MotionEvent.ACTION_UP:
                if(!moved){pc.pointer(0,0,e.getEventTime()-touched>500?2:1);pc.pointer(0,0,0);}
                break;
        }
        return true;
    }
    private void console(){
        flow=text(pc.status(),12,MINT,true);
        flow.setPadding(dp(6),dp(4),dp(5),dp(5)); flow.setMaxLines(3);add(live,flow,0);
        LinearLayout tools=strip();
        key(tools,"Panel",this::panel);
        serialButton=key(tools,"COM1",()->{serial=!serial;display();});
        key(tools,"Teclado",()->term.showKeyboard());
        trackButton=key(tools,"Ratón",()->{track=!track;display();});
        key(tools,"Apagar",this::off).setTextColor(WARN);
        key(tools,"JSON",pc::snapshot);
        term=new TerminalView(this,pc.emulator,pc::type);
        term.setTextSp(13);
        screen=new TerminalScreen(this);screen.setOnTap(term::showKeyboard);screen.setOnTouchListener(this::touch);
        FrameLayout middle=new FrameLayout(this);
        middle.addView(term,new FrameLayout.LayoutParams(-1,-1));
        middle.addView(screen,new FrameLayout.LayoutParams(-1,-1));
        live.addView(middle,new LinearLayout.LayoutParams(-1,0,1f));
        LinearLayout keys=strip();
        key(keys,"Esc",()->term.sendSpecial("\033"));
        key(keys,"Tab",()->term.sendSpecial("\t"));
        key(keys,"←",()->term.arrow('D')); key(keys,"↑",()->term.arrow('A'));
        key(keys,"↓",()->term.arrow('B')); key(keys,"→",()->term.arrow('C'));
        key(keys,"Enter",()->term.sendSpecial("\r"));
        key(keys,"Ctrl",term::toggleCtrl); key(keys,"Alt",term::toggleAlt);
        key(keys,"Supr",()->{pc.scan(0xe053,true);pc.scan(0xe053,false);});
        for(int i=0;i<12;i++){
            final int sc=i<10?0x3b+i:0x57+i-10;
            key(keys,"F"+(i+1),()->{pc.scan(sc,true);pc.scan(sc,false);});
        }
    }
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        prefs=getSharedPreferences("pc",MODE_PRIVATE);
        FrameLayout root=new FrameLayout(this);root.setBackgroundColor(BG);
        root.setOnApplyWindowInsetsListener((v,in)->{
            if(Build.VERSION.SDK_INT>=30) {
                android.graphics.Insets m=in.getInsets(WindowInsets.Type.systemBars()|WindowInsets.Type.displayCutout()|WindowInsets.Type.ime());
                v.setPadding(m.left,m.top,m.right,m.bottom);
            } else v.setPadding(in.getSystemWindowInsetLeft(),in.getSystemWindowInsetTop(),in.getSystemWindowInsetRight(),in.getSystemWindowInsetBottom());
            return in;
        });
        panel=new ScrollView(this);home=layout(true);home.setGravity(Gravity.TOP);
        home.setPadding(dp(19),dp(22),dp(19),dp(24));panel.addView(home);
        root.addView(panel,new FrameLayout.LayoutParams(-1,-1));
        live=layout(true);live.setPadding(dp(4),0,dp(4),0);
        root.addView(live,new FrameLayout.LayoutParams(-1,-1));
        console();setContentView(root);
        if(pc.busy() && !pc.checking()) monitor();else panel();
    }
    @Override protected void onStart(){super.onStart();pc.attach(this);if(panel.getVisibility()==View.VISIBLE)powerPanel();}
    @Override protected void onStop(){pc.detach(this);super.onStop();}
    @Override public void onBackPressed(){if(live.getVisibility()==View.VISIBLE)panel();else moveTaskToBack(true);}
    @Override public void status(String value){ui.post(()->{flow.setText(value);if(info!=null)info.setText(value);});}
    @Override public void output(){term.postInvalidate();}
    @Override public void video(int[] frame){ui.post(()->screen.apply(frame));}
    @Override public void stopped(){ui.post(()->{
        if(pc.busy())return;
        if(pc.status().startsWith("No se pudo") || pc.status().contains("Error al guardar"))panel();
        else powerPanel();
    });}
    private void toast(String s){ Toast.makeText(this,s,Toast.LENGTH_LONG).show(); }
    @Override public void snapshot(String json) {
        if(json==null) return;
        new Thread(()->{
            String name="Prime-PC-"+System.currentTimeMillis()+".json";
            Uri output=null;
            try{
                byte[] b=json.getBytes(StandardCharsets.UTF_8);
                if(Build.VERSION.SDK_INT>=29) {
                    ContentValues values=new ContentValues();
                    values.put(MediaStore.Downloads.DISPLAY_NAME,name);
                    values.put(MediaStore.Downloads.MIME_TYPE,"application/json");
                    values.put(MediaStore.Downloads.RELATIVE_PATH,Environment.DIRECTORY_DOWNLOADS+"/Prime-PC");
                    values.put(MediaStore.Downloads.IS_PENDING,1);
                    output=getContentResolver().insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI,values);
                    if(output==null) throw new IOException();
                    try(OutputStream out=getContentResolver().openOutputStream(output)){out.write(b);}
                    values.clear(); values.put(MediaStore.Downloads.IS_PENDING,0);
                    getContentResolver().update(output,values,null,null);
                    ui.post(()->toast("Guardado en Descargas/Prime-PC/"+name));
                } else {
                    File f=new File(getExternalFilesDir(Environment.DIRECTORY_DOWNLOADS),name);
                    try(OutputStream out=new FileOutputStream(f)){out.write(b);}
                    ui.post(()->toast(f.getAbsolutePath()));
                }
            }catch(Exception e){
                if(output!=null) try {getContentResolver().delete(output,null,null);}catch(Exception ignored){}
                ui.post(()->toast("No se pudo guardar el JSON."));
            }
        },"Prime-JSON").start();
    }
}
