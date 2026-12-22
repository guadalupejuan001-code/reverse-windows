<!doctype html>
<html lang="es">
<meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; img-src data:; connect-src 'none'">
<title>FRANKY 14 · Qué retrasa el escritorio de RDL v12</title>
<style>
*{box-sizing:border-box}body{margin:0;color:#16293a;background:#f2f5f5;font:16px/1.55 system-ui,sans-serif;font-variant-numeric:tabular-nums}main,header>div{width:min(1024px,92%);margin:auto}header{background:#102534;color:white;border-bottom:5px solid #13bda7}header>div{padding:36px 0 32px}h1,h2,h3,p{margin:.45em 0}h1{font-size:clamp(32px,5.4vw,58px);letter-spacing:-.045em;line-height:1.05;max-width:840px}h2{font-size:clamp(23px,3vw,30px);letter-spacing:-.025em;line-height:1.2}h3{font-size:18px;margin-top:20px}p{max-width:88ch}header p{color:#d1e0e9;font-size:17px}.k{color:#79e8db;font:600 13px system-ui;letter-spacing:.11em;text-transform:uppercase}.sub{font-size:14px;color:#486171}.row{display:grid;grid-template-columns:repeat(3,1fr);gap:14px;margin:24px 0}.row div{padding:15px 18px;border-radius:10px;background:#dff6f1;color:#144f4b}.row b{display:block;font-size:clamp(21px,3.2vw,34px);letter-spacing:-.03em;line-height:1.2}.row span{font-size:14px}section{border:1px solid #d9e4e8;border-radius:16px;background:white;padding:clamp(16px,3.6vw,34px);margin:20px auto}section>small{color:#056960;font-weight:700;letter-spacing:.1em}.scroll{overflow-x:auto;margin:18px 0}table{border-collapse:collapse;width:100%;font-size:15px;line-height:1.4}td,th{padding:11px 9px;text-align:right;border-bottom:1px solid #dce6eb}td:first-child,th:first-child{text-align:left}th{color:#415f71;font-size:13px}tr.em{background:#e5f9f5;font-weight:650}.notice{padding:15px 18px;border-left:4px solid #e6a442;background:#fff6e5;margin-top:18px}code{overflow-wrap:anywhere;color:#1d5469;font-size:.94em}figure{margin:24px 0 6px}figcaption{font-size:14px;color:#456071;margin-top:7px}#chart{width:100%;height:150px;display:block;background:#f4f8fa;border-bottom:1px solid #bccecf}input[type=range]{width:100%;accent-color:#007c72}input[type=file]{max-width:100%;margin:10px 0}button,input::file-selector-button{background:#143c53;color:white;border-radius:8px;border:0;padding:10px 14px;font:600 14px system-ui;cursor:pointer;margin:4px 6px 4px 0}button:hover{background:#145c6d}button:focus-visible,input:focus-visible{outline:3px solid #cb7900}#muestra,#local{background:#eef5f7;padding:14px;border-radius:8px;white-space:pre-line;margin:10px 0;font-size:15px}.split{display:flex;height:22px;margin:20px 0 8px;border-radius:4px;overflow:hidden;background:#b4c6cc}.split i{display:block;background:#007c72;width:85.4645%}.split i+i{background:#e4a13a;width:13.9608%}.tick{display:flex;justify-content:space-between;font-size:12px;color:#496374}.legend{display:inline-block;width:11px;height:11px;border-radius:2px;margin-right:5px;background:#007c72}.gold{background:#e4a13a}.gray{background:#b4c6cc}details{margin:18px 0}summary{cursor:pointer;font-weight:650}footer{font-size:13px;color:#506779;margin:24px 0 40px}li{margin:.5em 0}ol,ul{padding-left:22px}
@media(max-width:600px){.row{grid-template-columns:1fr;gap:7px}.row div{display:flex;align-items:center;gap:10px;padding:11px 12px}.row b{min-width:99px}.row span{line-height:1.25}body{font-size:15px}td,th{font-size:13px;padding:8px 6px}header>div{padding:22px 0}section{border-radius:12px}h2{margin-top:7px}button{padding:9px}#chart{height:120px}}@media print{section{break-inside:avoid}#lector,button,input{display:none}body{background:white}header{color:#143c53;background:white}header p,.k{color:#23485f}}
</style>
<header><div><div class="k">FRANKY 14 &nbsp; / &nbsp; RDL v12 &nbsp; · &nbsp; 22 dic 2026</div>
<h1>Qué retrasa el escritorio de RDL</h1>
<p>Entre la consola y el fondo, por cada segundo que avanzó Linux pasaron 8,80 segundos reales. La demora persiste incluso en tramos sin actividad registrada de almacenamiento.</p></div></header>
<main>
<div class="row"><div><b>700,33 s</b><span>Tiempo real de consola a fondo</span></div><div><b>79,60 s</b><span>Avance del reloj de la máquina</span></div><div><b>2,92 s</b><span>Servicio NVMe acumulado en ese tramo</span></div></div>
<section><small>01 &nbsp; / &nbsp; ARRANQUE INSTALADO</small>
<h2>El tiempo se pierde antes de entregar la imagen</h2>
<p>El banco de Prime en Linux x86-64 abrió la instalación de laboratorio con dos vCPU, 1280 × 720 y el medio reducido de RDL. La consola confirmó que el sistema de archivos ya estaba descomprimido. Se volvieron a analizar las trazas guardadas. La prueba nueva de CPU se explica más abajo.</p>
<div class="scroll"><table><thead><tr><th>Entre primeras muestras</th><th>Tiempo real (s)</th><th>Reloj virtual (s)</th><th>NVMe (ms)</th><th>Captura (ms)</th></tr></thead><tbody>
<tr><td>Salida UEFI → inicio de RDL</td><td>115,67</td><td>17,69</td><td>0</td><td>52,48</td></tr>
<tr><td>Inicio de RDL → consola</td><td>244,76</td><td>29,70</td><td>1.027,72</td><td>78,97</td></tr>
<tr><td>Consola → X11 detectado</td><td>435,75</td><td>48,21</td><td>1.673,93</td><td>33,06</td></tr>
<tr><td>X11 detectado → panel</td><td>164,29</td><td>20,09</td><td>1.165,16</td><td>13,02</td></tr>
<tr class="em"><td>Panel → fondo</td><td>100,29</td><td>11,31</td><td>78,43</td><td>22,08</td></tr>
</tbody></table></div>
<p class="sub">Tiempos desde la primera muestra con salida UEFI a los 51,29 s. El prompt llegó a los 410,20 s y apareció en la muestra de 411,72 s. La comprobación de X11 fue periódica dentro del invitado. Las imágenes se detectaron por cambios de píxeles. Muestreo aproximado de cinco segundos. Los contadores se pueden solapar.</p>
<h3>Explora 271 intervalos de la 14</h3>
<figure><canvas id="chart" aria-label="Segundos virtuales por segundo real desde la activación del reloj hasta el fin de la traza"></canvas><div class="tick"><span>51 s</span><span>Tiempo real transcurrido</span><span>1.408 s</span></div>
<input id="cursor" type="range" min="0" max="270" value="0" aria-label="Seleccionar intervalo de telemetría">
<figcaption>La altura indica cuánto avanzó el reloj en un segundo real. El borde superior representa 1 s. La franja inferior marca los intervalos con cambios de almacenamiento en ámbar. La línea oscura señala la selección.</figcaption></figure>
<button data-t="682.23">Sin actividad de disco</button><button data-t="1011.76">Panel</button><button data-t="1071.92">Antes del fondo</button><button data-t="1302.5">Calculadora</button>
<div id="muestra" role="status"></div>
<p>En 71 intervalos con ejecución, los contadores de NVMe, QSSD, diario y lectura de ISO quedaron iguales. Suman <b>355,35 s reales</b> y 287 de las 565 llamadas al motor que duraron más de 16,67 ms. La más larga, de 158,01 ms, ocurrió antes de la primera orden NVMe. Estas llamadas no equivalen a fotogramas.</p>
<h3>Por qué se ralentiza el reloj</h3>
<p>Con trabajo pendiente, C06 concede 125 ns virtuales por cada 16 pasos agregados, hasta el tiempo real disponible. Necesita 128 millones de pasos para acreditar un segundo. Durante el tramo de consola a fondo logró 14,55 millones por segundo real. Cuando todas las vCPU descansan, el reloj puede avanzar por tiempo real. Ese reposo sumó solo 20,23 ms en el tramo.</p>
<p>Comprobé las identidades del reloj con precisión entera en 1.067 muestras de cinco ejecuciones. Entre dos lecturas de <code>/proc/uptime</code>, Linux pasó de 59,70 a 123,14 segundos en unos 550 segundos reales. El valor <code>withheld_ns</code> representa tiempo sin acreditar. Contabilizarlo como espera recuperable exageraría el ahorro.</p>
<div class="notice"><b>El watchdog que recordabas sí aparece en el código.</b> Se documentó un bloqueo de Linux con 16 vCPU y dos trabajadores. En esta ejecución, con dos vCPU y dos trabajadores, el reloj HPET registró cero intervenciones y la serie no muestra avisos de bloqueo. Las 20.024 esperas vencidas del bus son otro contador.</div>
</section>
<section><small>02 &nbsp; / &nbsp; MUNDO X</small><h2>Un plan reutilizado todavía puede recorrer el bucle</h2>
<p>La contabilidad de la 14 llama «interpretados» a los pasos que quedan tras restar varias rutas. Crucé ese saldo con los contadores de los planes. En las cuatro ejecuciones con cierre completo, el total de pasos de Mundo X coincide exactamente con el saldo sin origen registrado.</p>
<div class="split"><i></i><i></i></div>
<div class="scroll"><table><thead><tr><th>Reparto observado en la 14</th><th>Pasos</th><th>Proporción</th></tr></thead><tbody>
<tr><td><span class="legend"></span>Intérprete por planes de Mundo X</td><td>17.737.929.527</td><td>85,46 %</td></tr>
<tr><td><span class="legend gold"></span>Agrupados en el diagnóstico</td><td>2.897.529.755</td><td>13,96 %</td></tr>
<tr><td><span class="legend gray"></span>Instrucciones escalares registradas</td><td>119.099.574</td><td>0,57 %</td></tr>
<tr><td>Pasos sin retiro por entrega de fallo</td><td>172.250</td><td>&lt;0,01 %</td></tr>
<tr class="em"><td>Total de la sesión</td><td>20.754.731.106</td><td>100 %</td></tr></tbody></table></div>
<p>El intérprete ejecutó 3.413.400.064 bloques de 5,20 pasos de media. El código de <code>mx_run</code> recorre las operaciones del plan. Ahorra decodificación, encadena bloques y evita calcular algunas banderas sin observador. Registró 484.874.304 retornos de bucle que siguieron por planes tras rechazos de las leyes. Son eventos, pueden corresponder al mismo bucle.</p>
<p>En esta revisión el observador de ciclos recibe retiros de Éter ARM64. El servidor x86-64 carece de esa ruta. Esto explica las cero instantáneas y el cero de <code>cycle_closed_form</code>. El contador independiente de resolución registró 15.238 pasos sin recorrido confirmado, 1.380.299 recorridos y 9.006.691 de recorrido indeterminado. Estas categorías solo cubren el subconjunto que ese contador clasifica.</p>
<p>La vía específica de ley conjunta entre vCPU registró 14 intentos después de los filtros. Admitió 3 con 20 pasos en total y rechazó 11 al decodificar. Existen otras rutas de trabajo paralelo. Falta una medida de coste por bucle que identifique dónde se concentra el tiempo de CPU.</p></section>
<section><small>03 &nbsp; / &nbsp; PRUEBA NUEVA</small>
<h2>Qué logró saltarse la CPU</h2>
<p>Ejecuté la misma sonda sobre dos revisiones intactas de Mundo X en x86-64. La base <code>6291c12</code> aparece en los parámetros de compilación del banco de la 14. La alternativa <code>5577ae5</code> pertenece a FRANKY 11 Cubo, una rama separada. Se ensayó la función del intérprete por planes con concesiones de 512 pasos.</p>
<div class="scroll"><table><thead><tr><th>2.097.152 pasos por muestra</th><th>Base (ms)</th><th>Cubo (ms)</th><th>Pasos omitidos por Cubo</th></tr></thead><tbody>
<tr><td>Estado repetido</td><td>88,757</td><td>0,804</td><td>2.076.672</td></tr>
<tr><td>Cuenta regresiva</td><td>114,951</td><td>0,319</td><td>2.088.960</td></tr>
<tr><td>Acumulador con cambio en cada vuelta</td><td>73,850</td><td>79,032</td><td>0</td></tr></tbody></table></div>
<p>En la cuenta regresiva la base logró 1.048.576 aciertos del plan y recorrió todos los pasos. Cubo calculó el estado final de varias vueltas a partir del contador y recorrió 8.192 pasos. El acumulador actualiza la suma y el sumando en cada vuelta. La especialización ensayada recorrió todo el trabajo en ese caso.</p>
<p class="sub">Medianas de 20 muestras por programa y revisión, orden ABBA en una CPU lógica del servidor. La carga del servidor varió. Antes de medir se compararon 1.024 cortes reproducibles por programa y revisión con la referencia escalar. Coincidieron los registros, el puntero de instrucción, las banderas, el reloj y el contador de pasos. También coincidieron los registros al final de las muestras cronometradas. La prueba cubre tres programas en registros y aísla el intérprete. El resto de la placa, las interrupciones reales y el escritorio quedan fuera.</p>
<details><summary>Cómo se relaciona con el arranque real</summary><p>El banco histórico de FRANKY 11 Cubo llega a <code>TX_MEDIA</code> con el medio original y un disco nuevo. En tres pares de pruebas archivadas, el tiempo medio hasta ese punto pasó de 238,84 a 221,84 s. Cubo tardó más en uno de los pares. Las proyecciones correspondieron principalmente a descriptores del kernel y llenados. Es otro hito y otra configuración. No hay una medición equivalente de Cubo hasta el fondo de la 14.</p></details></section>
<section><small>04 &nbsp; / &nbsp; PRIORIDAD</small><h2>Dónde medir a continuación</h2>
<ol><li><b>CPU y reloj.</b> Medir tiempo real y pasos por dirección de bucle, distinguiendo recorridos, reutilización y proyección. Comparar en la misma instalación desde consola hasta fondo y al abrir una aplicación. Adelantar solo el reloj podría hacer que venzan plazos antes de completar el trabajo.</li>
<li><b>Escritorio de RDL.</b> Entre las muestras de 971,67 y 1.232,32 s, PCManFM pasó de 0 a 20 s de CPU dentro de Linux. Xorg pasó de 9 a 11 s y tint2 de 1 a 4 s. PCManFM dibuja el escritorio. Para aislar el coste hace falta comparar la misma sesión con fondo liso, con la imagen y con los iconos, variando un factor cada vez. No hay prueba de que la imagen sea la causa.</li>
<li><b>QSSD y NVMe.</b> La ruta por reglas atendió 5.849 de 5.890 lecturas. Se agruparon 420 escrituras en 147 grupos. El diario aún valida registros RAW y permite relecturas. El pico de servicio NVMe llegó a 77,33 ms. Medir desde el envío de la orden hasta que el huésped recibe su finalización, incluyendo las colas y reconstrucciones diferidas. Sumar duraciones de NVMe, pread y fsync duplicaría parte del coste.</li>
<li><b>Presentación y ratón.</b> De panel a fondo hubo 4.945 consultas de imagen y dos actualizaciones. En Puerto, Xorg dibuja el cursor por software de forma predeterminada. La entrega en Android y la entrada Bluetooth requieren mediciones del dispositivo. El ensayo de movimiento dentro de X11 no las cubre.</li></ol>
<p class="notice">La 14 alcanzó el fondo a los 1.112,05 s. La 13 con selector lo hizo a los 1.111,47 s y la 11 a los 1.111,78 s. La diferencia es inferior al intervalo de muestreo. No se ha demostrado una mejora de ese hito.</p></section>
<section id="lector"><small>05 &nbsp; / &nbsp; OPCIONAL · SOLO EN ESTE NAVEGADOR</small><h2>Leer un diagnóstico del teléfono</h2>
<p>La APK puede usar Éter ARM64 y configura hasta ocho vCPU según el dispositivo. Si tienes un diagnóstico de la 14, ábrelo aquí para contrastar los contadores de esa sesión. La opción de FRANKY está en <b>⋮ → Máquina y Laplace → Guardar JSON</b>. El archivo se lee en este navegador, sin enviarlo a ningún servidor.</p>
<label for="archivo">Elegir diagnóstico de Prime</label><br><input type="file" accept=".json,application/json" id="archivo"><button id="borrar">Limpiar</button>
<div id="local" role="status">Sin diagnóstico local.</div><p class="sub">Un JSON acumulado permite ver picos, actividad y contadores de sesión. Para medir FPS de movimiento hacen falta marcas de presentación consecutivas. La aplicación puede reutilizar un fotograma cuando la pantalla está quieta.</p>
</section>
<section><small>06 &nbsp; / &nbsp; TRAZABILIDAD</small><h2>Cómo comprobar los datos</h2>
<p>El archivo de pruebas incluye las trazas utilizadas, el análisis en Python, la sonda C++, los tiempos individuales y sus instrucciones. No se modificaron la APK, la ISO, el disco, la GPU ni el código de los motores.</p>
<details><summary>Fuentes de cada cálculo</summary>
<ul><li><b>RDL-v12-Corsario-14.zip</b> · <code>rdl-run/bus14-datos.jsonl</code>, <code>bus14/diagnostic.json</code>, <code>bus14-estado.log</code>, <code>bus14-serie.log</code>, <code>banco/cambios-bus14.json</code>. Las ejecuciones final11, final12, final13 y bus13 sirven como controles de contabilidad. La 12 solo conserva el diagnóstico intermedio.</li>
<li><b>Reloj, vCPU y NVMe</b> · <code>rdl13-cpu/c06_motherboard.hpp</code>, secciones de reloj de trabajo, <code>run_joint_law</code> y <code>service_pending_io</code>. El banco especifica <code>nr_cpus=2</code> en <code>banco/gop11.cpp</code>. Se contrastaron los contadores de la sesión con <code>src/android_boot_session.hpp</code> y el límite de Android con <code>terminal_native.cpp</code>.</li>
<li><b>Ejecución</b> · Mundo X <code>6291c12</code>, funciones <code>try_mundo_x_block</code>, <code>mx_plan_run</code> y <code>mx_run</code> en <code>x86_mundo_x_interpreter.inc</code>. En esa revisión <code>x86_ether_arm64.inc</code> llama a <code>laplace_observe_retire</code>. La revisión de contraste añade <code>mx_project</code>. Ambas se recuperaron de <code>FRANKY-11-Cubo-Codigo-y-Pruebas.zip</code>.</li></ul>
</details></section>
<footer>FRANKY · Informe de investigación de rendimiento · Banco Linux x86-64 · Datos de sesión y ensayos aislados identificados por separado.</footer></main>
<script>
const P=__PERFIL__,el=id=>document.getElementById(id),range=el('cursor'),cv=el('chart');
const fmt=(v,n=2)=>Number.isFinite(v)?v.toLocaleString('es-ES',{minimumFractionDigits:n,maximumFractionDigits:n}):'sin dato';
function draw(){
 const i=Number(range.value),c=cv.getContext('2d'),ratio=window.devicePixelRatio||1,w=cv.clientWidth,h=cv.clientHeight;
 cv.width=w*ratio;cv.height=h*ratio;c.scale(ratio,ratio);const step=w/P.length;
 c.fillStyle='#d2e2e8';for(let f=1;f<4;f++)c.fillRect(0,(h-7)*f/4,w,1);
 P.forEach(([a,b,g,t,d,n,q],j)=>{let height=(h-8)*Math.min(1,g/(b-a));c.fillStyle='#008678';c.fillRect(step*j,h-8-height,step+.2,height);if(!q){c.fillStyle='#df9024';c.fillRect(step*j,h-6,step+.2,6)}});
 c.fillStyle='#102534';c.fillRect(step*i,0,2.5,h);
 const [a,b,g,t,d,n,q]=P[i];
 el('muestra').textContent=fmt(a)+' a '+fmt(b)+' s   ·   '+fmt(b-a)+' s reales   ·   '+fmt(g,3)+' s virtuales\n'+fmt(t/1e6,2)+' millones de pasos   ·   '+fmt(d,3)+' ms de servicio NVMe   ·   '+n+' actualizaciones\n'+(q?'Sin cambios en los contadores de almacenamiento.':'Hubo cambios en los contadores de almacenamiento.');
}
function go(i){range.value=String(i);draw()}
range.max=P.length-1;range.oninput=draw;cv.onclick=e=>go(Math.floor(P.length*e.offsetX/cv.clientWidth));window.addEventListener('resize',draw);
document.querySelectorAll('[data-t]').forEach(b=>b.onclick=()=>go(P.findIndex(r=>r[0]===Number(b.dataset.t))));
go(P.findIndex(r=>r[0]===1011.76));
let version=0;
const file=el('archivo'),output=el('local');
el('borrar').onclick=()=>{++version;file.value='';output.textContent='Sin diagnóstico local.'};
file.onchange=async()=>{
 const f=file.files[0],v=++version;if(!f)return;
 output.textContent='Leyendo…';
 try{
 const j=JSON.parse(await f.text());if(v!==version)return;
 if(!j?.cpu_topology || !j?.terminal_windows || typeof j.cpu_topology!=='object')throw Error();
 const a=j.cpu_topology,w=j.terminal_windows,h=j.hal_observed?.hpet_clock_pacing,t=j.terminal_display,c=j.hal_observed?.work_clock;
 const cells=[],add=(label,x,unit='',digits=0)=>{if(Number.isFinite(x))cells.push(label+'   '+fmt(x,digits)+unit)};
 const ms=(label,x)=>{if(Number.isFinite(x))add(label,x/1e6,' ms',3)};
 add('vCPU iniciadas',a.started);add('Trabajadores',a.host_workers);add('Pasos de Éter ARM64 en todas las vCPU',a.phase_ether_arm64_steps);
 if(Number.isFinite(c?.host_ns)&&c.host_ns>0 &&Number.isFinite(c?.granted_ns)&&Number.isFinite(c?.idle_ns)&&Number.isFinite(c?.stall_ns))add('Reloj acreditado por segundo de anfitrión contabilizado',(c.granted_ns+c.idle_ns+c.stall_ns)/c.host_ns,' s',3);
 add('Intervenciones del watchdog HPET',h?.watchdog_preventions);add('Entregas por expiración HPET',h?.timeout_deliveries);
 add('Ventanas del motor',w.count);add('Ventanas largas',w.over_16_67_ms);add('Largas con NVMe',w.over_16_67_ms_with_nvme);
 ms('Ventana más larga',w.peak_ns);ms('Mayor servicio NVMe',w.peak_nvme_slice_ns);ms('Servicio acumulado NVMe',w.nvme_service_ns);
 if(t){add('Paquetes de imagen aplicados',t.applied);add('Fallos de imagen',t.failures);ms('Mayor captura',t.peak_capture_ns);ms('Mayor demora de entrega',t.peak_delivery_ns)}
 else cells.push('Esta captura no incluye terminal_display.');
 output.textContent=cells.join('\n');
 }catch(e){if(v===version)output.textContent='No se pudo leer un diagnóstico de Prime con cpu_topology y terminal_windows.'}
};
</script></html>
