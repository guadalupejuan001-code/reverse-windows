const vm=require('node:vm'),fs=require('node:fs'),assert=require('node:assert/strict');
const xml=fs.readFileSync(process.argv[2],'utf8');
const src=xml.split('<script>')[1].split('</script>')[0];
const nodes={},buttons=[...xml.matchAll(/<button data-t="([\d.]+)"/g)].map(m=>({dataset:{t:m[1]}}));
for (const [,id] of xml.matchAll(/ id="([^"]+)"/g))nodes[id]={};
let points=0;
Object.assign(nodes.chart,{clientWidth:320,clientHeight:120,getContext:function(){return {fillRect:(...a)=>{assert(a.every(Number.isFinite));points++},scale:()=>{}}}});
const ctx={window:{devicePixelRatio:2,addEventListener(){}},document:{getElementById:id=>nodes[id],querySelectorAll:()=>buttons}};
vm.runInNewContext(src,ctx);
(async()=>{
 assert.equal(buttons.length,4);
 assert(nodes.muestra.textContent.includes('1011,76'));
 for(let i=0;i<271;i++){nodes.cursor.value=i;nodes.cursor.oninput();assert(!nodes.muestra.textContent.includes("sin dato"));}
 for(const b of buttons)b.onclick();
 buttons[0].onclick();assert(nodes.muestra.textContent.includes("Sin cambios"));
 const load=async text=>{nodes.archivo.files=[{text:async()=>text}]; await nodes.archivo.onchange(); return nodes.local.textContent;};
 const raw=fs.readFileSync(process.argv[3],'utf8');
 let r=await load(raw);assert(r.includes('vCPU iniciadas   2'));assert(r.includes("158,014 ms"));assert(r.includes("77,327 ms"));assert(r.includes("no incluye terminal_display"));
 nodes.borrar.onclick();assert.equal(nodes.local.textContent,'Sin diagnóstico local.');
 for(let inv of ['{}','{','[]','nota','null'])assert((await load(inv)).includes("No se pudo leer"));
 const j=JSON.parse(raw);j.terminal_display={peak_capture_ns:2600000,peak_delivery_ns:7200000,applied:3};
 r=await load(JSON.stringify(j));assert(r.includes('7,200 ms')&&r.includes('2,600 ms'));
 console.log('OK, 271 intervalos, 4 accesos, '+points+' rectángulos calculados, JSON del banco, pantalla simulada, limpieza y 5 entradas inválidas');
})().catch(e=>{console.error(e);process.exit(1)});
