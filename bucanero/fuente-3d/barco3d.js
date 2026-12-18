// El Bucanero en 3D: barco modelado por codigo, mar con olas Gerstner y cielo fisico.
// Todo procedural: sin texturas externas, sin internet.
import * as THREE from 'three';
import { Lensflare, LensflareElement } from 'three/examples/jsm/objects/Lensflare.js';

function lienzoTexBase(w, h, dibujar) {
  const c = document.createElement('canvas'); c.width = w; c.height = h; dibujar(c.getContext('2d'), w, h);
  const t = new THREE.CanvasTexture(c); t.colorSpace = THREE.SRGBColorSpace; return t;
}

// ───────── estilo anime 3D: sombreado por bandas (cel shading) y contorno negro ─────────
let BANDAS = null;
function bandas() {
  if (!BANDAS) {
    const d = new Uint8Array([125, 125, 125, 255, 180, 180, 180, 255, 228, 228, 228, 255, 255, 255, 255, 255]);
    BANDAS = new THREE.DataTexture(d, 4, 1); BANDAS.minFilter = BANDAS.magFilter = THREE.NearestFilter; BANDAS.needsUpdate = true;
  }
  return BANDAS;
}
const CACHE_TOON = new Map();
function aToon(m) {
  if (!m || m.isMeshToonMaterial || m.isShaderMaterial || m.isMeshBasicMaterial || m.isPointsMaterial || m.isLineBasicMaterial || m.isSpriteMaterial) return m;
  if (CACHE_TOON.has(m)) return CACHE_TOON.get(m);
  const t = new THREE.MeshToonMaterial({ color: m.color, map: m.map, gradientMap: bandas(), side: m.side, transparent: m.transparent,
    opacity: m.opacity, emissive: m.emissive, emissiveIntensity: m.emissiveIntensity });
  if (m.metalness > 0.6) { t.emissive = new THREE.Color(m.color).multiplyScalar(0.18); }  // el oro brilla un poco
  if (m.onBeforeCompile && m.onBeforeCompile.toString().indexOf('vLocal') >= 0) t.onBeforeCompile = m.onBeforeCompile;
  CACHE_TOON.set(m, t); return t;
}
const CONTORNO = new THREE.MeshBasicMaterial({ color: 0x160c06, side: THREE.BackSide });
CONTORNO.onBeforeCompile = sh => {
  sh.uniforms.grosor = { value: 0.075 };
  sh.vertexShader = 'uniform float grosor;\n' + sh.vertexShader.replace('#include <begin_vertex>', 'vec3 transformed = position + normalize(normal) * grosor;');
};
function estiloAnime(raiz, conContorno) {
  const nuevos = [];
  raiz.traverse(o => {
    if (!o.isMesh || o.userData.esContorno) return;
    o.material = Array.isArray(o.material) ? o.material.map(aToon) : aToon(o.material);
    const g = o.geometry, plano = g.type === 'PlaneGeometry' || g.type === 'ShapeGeometry' || g.type === 'RingGeometry';
    if (conContorno && !o.userData.sinContorno && !plano && g.attributes.normal && !o.material.transparent) nuevos.push(o);
  });
  for (const o of nuevos) {
    const c = o.isInstancedMesh ? new THREE.InstancedMesh(o.geometry, CONTORNO, o.count) : new THREE.Mesh(o.geometry, CONTORNO);
    if (o.isInstancedMesh) c.instanceMatrix = o.instanceMatrix;
    c.userData.esContorno = true; c.castShadow = false; c.receiveShadow = false; o.add(c);
  }
}

export function iniciar({ noche, quieto, alFallar, alEscribir, hora }) {
  const lienzo = document.getElementById('lienzo');
  let renderer;
  try {
    renderer = new THREE.WebGLRenderer({ canvas: lienzo, antialias: true, powerPreference: 'high-performance' });
  } catch (e) { alFallar(); return; }
  if (!renderer.getContext()) { alFallar(); return; }

  // equipos sin GPU (render por software): version ligera automatica
  const gl = renderer.getContext(), dbg = gl.getExtension('WEBGL_debug_renderer_info');
  const gpu = dbg ? String(gl.getParameter(dbg.UNMASKED_RENDERER_WEBGL)) : '';
  const ligero = /swiftshader|llvmpipe|softpipe|software/i.test(gpu);
  let calidad = ligero ? 1 : Math.min(window.devicePixelRatio || 1, 1.6);
  renderer.setPixelRatio(calidad);
  renderer.toneMapping = THREE.ACESFilmicToneMapping;
  renderer.shadowMap.enabled = !ligero;
  renderer.shadowMap.type = THREE.PCFSoftShadowMap;

  const escena = new THREE.Scene();
  const camara = new THREE.PerspectiveCamera(38, 1, 0.5, 6000);

  // ───────── cielo con hora real: amanecer, día, atardecer y noche ─────────
  const ahora = new Date(), horaReal = hora != null ? hora : ahora.getHours() + ahora.getMinutes() / 60;
  function elevacionSol(h) { return (h > 5.6 && h < 18.4) ? 72 * Math.sin(Math.PI * (h - 5.6) / 12.8) : -12; }
  let elevSol = noche ? -14 : elevacionSol(horaReal);
  const mezcla = (a, b, k) => a.map((v, i) => v + (b[i] - v) * k);
  function paleta(e) {
    const N = { zen: [0.012, 0.016, 0.06], hor: [0.08, 0.07, 0.2], sol: [0.55, 0.62, 1.0], luz: 0.9, nube: [0.25, 0.24, 0.42], mar: [0.01, 0.03, 0.1] };
    const A = { zen: [0.14, 0.2, 0.52], hor: [1.0, 0.46, 0.18], sol: [1.0, 0.55, 0.25], luz: 2.6, nube: [1.0, 0.68, 0.5], mar: [0.03, 0.1, 0.22] };
    const D = { zen: [0.02, 0.26, 0.85], hor: [0.42, 0.74, 0.99], sol: [1.0, 0.95, 0.86], luz: 3.4, nube: [1.0, 1.0, 1.0], mar: [0.0, 0.2, 0.36] };
    const m = (p, q, k) => ({ zen: mezcla(p.zen, q.zen, k), hor: mezcla(p.hor, q.hor, k), sol: mezcla(p.sol, q.sol, k),
      luz: p.luz + (q.luz - p.luz) * k, nube: mezcla(p.nube, q.nube, k), mar: mezcla(p.mar, q.mar, k) });
    if (e < -6) return N;
    if (e < 3) return m(N, A, (e + 6) / 9);
    if (e < 22) return m(A, D, (e - 3) / 19);
    return D;
  }
  const AZIM = THREE.MathUtils.degToRad(228);  // el sol al fondo a la izquierda: atardeceres a la vista
  const dirSol = new THREE.Vector3();
  const uCielo = { cZen: { value: new THREE.Color() }, cHor: { value: new THREE.Color() }, cSol: { value: new THREE.Color() },
    dirSol: { value: dirSol }, noche: { value: 0 } };
  const matCielo = new THREE.ShaderMaterial({
    uniforms: uCielo, side: THREE.BackSide, depthWrite: false, fog: false,
    vertexShader: 'varying vec3 vD; void main(){ vD = normalize(position); gl_Position = projectionMatrix*modelViewMatrix*vec4(position,1.0); gl_Position.z = gl_Position.w; }',
    fragmentShader: `uniform vec3 cZen, cHor, cSol, dirSol; uniform float noche; varying vec3 vD;
      void main(){ float y = max(vD.y, -0.02);
        vec3 c = mix(cHor, cZen, pow(clamp(y,0.0,1.0), 0.3));
        float s = max(dot(normalize(vD), normalize(dirSol)), 0.0);
        c += cSol * (pow(s, 6.0)*0.35 + pow(s, 64.0)*0.6) * (1.0 - noche*0.85);
        c = mix(c, cSol, smoothstep(0.9993, 0.9996, s) * (1.0 - noche));
        c = mix(c, cHor*0.9, smoothstep(0.02, -0.02, vD.y));
        gl_FragColor = vec4(c, 1.0);
        #include <tonemapping_fragment>
        #include <colorspace_fragment>
      }` });
  const domo = new THREE.Mesh(new THREE.SphereGeometry(4200, 48, 24), matCielo);
  domo.renderOrder = -10; escena.add(domo);

  const luzSol = new THREE.DirectionalLight(0xffffff, 3);
  luzSol.castShadow = true;
  luzSol.shadow.mapSize.set(2048, 2048);
  Object.assign(luzSol.shadow.camera, { left: -42, right: 42, top: 46, bottom: -12, near: 1, far: 320 });
  luzSol.shadow.bias = -0.0004;
  escena.add(luzSol, luzSol.target);
  const relleno = new THREE.DirectionalLight(0xfff0dd, 1.0);  // luz suave del lado de la cámara
  relleno.position.set(30, 25, 60); escena.add(relleno);
  const hemi = new THREE.HemisphereLight(0xbfe3ff, 0x1e4a5c, 1.0); escena.add(hemi);
  escena.fog = new THREE.Fog(0xbcd7e6, 300, 2200);

  // estrellas y luna (aparecen al oscurecer)
  const estrellas = (() => {
    const n = 1800, pos = new Float32Array(n * 3);
    for (let i = 0; i < n; i++) {
      const v = new THREE.Vector3().randomDirection(); v.y = Math.abs(v.y) * 0.9 + 0.05;
      v.normalize().multiplyScalar(3800); pos.set([v.x, v.y, v.z], i * 3);
    }
    const g = new THREE.BufferGeometry(); g.setAttribute('position', new THREE.BufferAttribute(pos, 3));
    const p = new THREE.Points(g, new THREE.PointsMaterial({ color: 0xffffff, size: 2.2, sizeAttenuation: false, fog: false, transparent: true, depthWrite: false }));
    escena.add(p); return p;
  })();
  const luna = new THREE.Mesh(new THREE.SphereGeometry(70, 32, 16), new THREE.MeshBasicMaterial({ color: 0xfff4d6, fog: false, transparent: true }));
  luna.position.set(1400, 900, -3100); escena.add(luna);
  const halo = new THREE.Sprite(new THREE.SpriteMaterial({ map: lienzoTexBase(128, 128, (c, w) => {
    const g = c.createRadialGradient(w / 2, w / 2, 0, w / 2, w / 2, w / 2); g.addColorStop(0, 'rgba(255,245,220,.55)'); g.addColorStop(1, 'rgba(255,245,220,0)');
    c.fillStyle = g; c.fillRect(0, 0, w, w); }), fog: false, transparent: true, depthWrite: false, blending: THREE.AdditiveBlending }));
  halo.scale.set(700, 700, 1); halo.position.copy(luna.position); escena.add(halo);

  // destello del sol (lens flare) con texturas propias
  const flare = (() => {
    const tx = (dur) => lienzoTexBase(256, 256, (c, w) => {
      const g = c.createRadialGradient(w / 2, w / 2, 0, w / 2, w / 2, w / 2);
      if (dur) { g.addColorStop(0, 'rgba(255,255,240,1)'); g.addColorStop(0.12, 'rgba(255,240,200,.9)'); g.addColorStop(0.4, 'rgba(255,200,120,.25)'); g.addColorStop(1, 'rgba(255,180,90,0)'); }
      else { g.addColorStop(0, 'rgba(255,255,255,0)'); g.addColorStop(0.7, 'rgba(180,220,255,.18)'); g.addColorStop(0.8, 'rgba(255,220,180,.25)'); g.addColorStop(1, 'rgba(255,255,255,0)'); }
      c.fillStyle = g; c.fillRect(0, 0, w, w); });
    const lf = new Lensflare(), t1 = tx(true), t2 = tx(false);
    lf.addElement(new LensflareElement(t1, 520, 0, new THREE.Color(1, 0.95, 0.85)));
    lf.addElement(new LensflareElement(t2, 90, 0.35)); lf.addElement(new LensflareElement(t2, 150, 0.55));
    lf.addElement(new LensflareElement(t2, 70, 0.75)); lf.addElement(new LensflareElement(t2, 220, 1.0));
    const portador = new THREE.PointLight(0xffffff, 0, 1); portador.add(lf); escena.add(portador);
    return portador;
  })();

  const pmrem = new THREE.PMREMGenerator(renderer);
  const escenaAmb = new THREE.Scene(); escenaAmb.add(new THREE.Mesh(domo.geometry, matCielo));
  let ambiente = null;
  const COL = new THREE.Color();
  let pal = null;
  function aplicarHora(e) {
    elevSol = e; pal = paleta(e);
    const nocheF = THREE.MathUtils.smoothstep(-e, 2, 9);  // 0 de día, 1 de noche
    dirSol.setFromSphericalCoords(1, THREE.MathUtils.degToRad(90 - Math.max(e, -8)), AZIM);
    uCielo.cZen.value.setRGB(...pal.zen); uCielo.cHor.value.setRGB(...pal.hor); uCielo.cSol.value.setRGB(...pal.sol);
    uCielo.noche.value = nocheF;
    estrellas.material.opacity = nocheF; luna.material.opacity = nocheF; halo.material.opacity = nocheF;
    // de noche la luz principal es la luna
    const dirLuz = nocheF > 0.5 ? luna.position.clone().normalize() : dirSol.clone();
    luzSol.position.copy(dirLuz).multiplyScalar(140);
    luzSol.color.setRGB(...(nocheF > 0.5 ? [0.66, 0.72, 1.0] : pal.sol)); luzSol.intensity = nocheF > 0.5 ? 2.2 : pal.luz;
    relleno.intensity = nocheF > 0.5 ? 0.6 : 2.0 * (1 - nocheF) + 0.5;
    relleno.color.setRGB(...(nocheF > 0.5 ? [0.6, 0.65, 1.0] : [1.0, 0.94, 0.86]));
    hemi.color.setRGB(...mezcla(pal.zen, [1, 1, 1], 0.45)); hemi.groundColor.setRGB(...pal.mar);
    hemi.intensity = 0.7 + 0.5 * (1 - nocheF);
    escena.fog.color.setRGB(...pal.hor);
    renderer.toneMappingExposure = 0.55 + 0.1 * (1 - nocheF);
    flare.position.copy(dirSol).multiplyScalar(3600); flare.visible = e > 0.5;
    if (ambiente) ambiente.dispose();
    ambiente = pmrem.fromScene(escenaAmb).texture; escena.environment = ambiente;
    escena.environmentIntensity = 0.55 + 0.4 * (1 - nocheF);
    return nocheF;
  }
  let nocheF = aplicarHora(elevSol);
  const esNoche = nocheF > 0.5;

  // ───────── texturas procedurales ─────────
  function lienzoTex(w, h, dibujar, repetir) {
    const c = document.createElement('canvas'); c.width = w; c.height = h;
    dibujar(c.getContext('2d'), w, h);
    const t = new THREE.CanvasTexture(c);
    t.colorSpace = THREE.SRGBColorSpace; t.anisotropy = 8;
    if (repetir) { t.wrapS = t.wrapT = THREE.RepeatWrapping; }
    return t;
  }
  const ruido = (ctx, w, h, a) => {
    const img = ctx.getImageData(0, 0, w, h), d = img.data;
    for (let i = 0; i < d.length; i += 4) { const n = (Math.random() - 0.5) * a; d[i] += n; d[i + 1] += n; d[i + 2] += n; }
    ctx.putImageData(img, 0, 0);
  };
  function tablas(ctx, w, h, base, filas, oscuro) {
    ctx.fillStyle = base; ctx.fillRect(0, 0, w, h);
    const alto = h / filas;
    for (let f = 0; f < filas; f++) {
      const tono = (Math.random() - 0.5) * 26;
      ctx.fillStyle = `rgba(${tono > 0 ? 255 : 0},${tono > 0 ? 220 : 0},${tono > 0 ? 170 : 0},${Math.abs(tono) / 255})`;
      ctx.fillRect(0, f * alto, w, alto);
      for (let k = 0; k < 14; k++) {  // vetas
        ctx.strokeStyle = `rgba(40,20,8,${0.05 + Math.random() * 0.1})`; ctx.lineWidth = 1 + Math.random() * 1.5;
        const y = f * alto + Math.random() * alto; ctx.beginPath(); ctx.moveTo(0, y);
        for (let x = 0; x <= w; x += 40) ctx.lineTo(x, y + Math.sin(x * 0.01 + k) * 2);
        ctx.stroke();
      }
      ctx.fillStyle = oscuro; ctx.fillRect(0, f * alto, w, 2.5);
      let x = Math.random() * 300;
      while (x < w) { ctx.fillRect(x, f * alto, 2.5, alto); x += 260 + Math.random() * 300; }
    }
    ruido(ctx, w, h, 18);
  }
  const texCasco = lienzoTex(2048, 512, (c, w, h) => tablas(c, w, h, '#7a4527', 22, 'rgba(25,12,5,.75)'));
  const texCubierta = lienzoTex(1024, 1024, (c, w, h) => tablas(c, w, h, '#b07a4c', 26, 'rgba(50,28,12,.6)'), true);
  texCubierta.repeat.set(1, 2);
  const texMadera = lienzoTex(256, 512, (c, w, h) => {
    c.fillStyle = '#6e3f22'; c.fillRect(0, 0, w, h);
    for (let i = 0; i < 40; i++) { c.strokeStyle = `rgba(30,14,5,${Math.random() * 0.25})`; c.lineWidth = Math.random() * 3;
      const x = Math.random() * w; c.beginPath(); c.moveTo(x, 0); c.bezierCurveTo(x + 6, h * .3, x - 6, h * .6, x + 3, h); c.stroke(); }
    ruido(c, w, h, 16);
  }, true);

  function texVela(emblema) {
    return lienzoTex(512, 512, (c, w, h) => {
      const g = c.createLinearGradient(0, 0, 0, h); g.addColorStop(0, '#f4ead2'); g.addColorStop(1, '#e6d6b0');
      c.fillStyle = g; c.fillRect(0, 0, w, h);
      c.strokeStyle = 'rgba(120,95,60,.35)'; c.lineWidth = 3;
      for (let x = w / 7; x < w; x += w / 7) { c.beginPath(); c.moveTo(x, 0); c.lineTo(x, h); c.stroke(); }
      c.strokeStyle = 'rgba(110,85,50,.5)'; c.lineWidth = 10; c.strokeRect(4, 4, w - 8, h - 8);
      for (let i = 0; i < 30; i++) { c.fillStyle = `rgba(120,100,70,${Math.random() * 0.06})`;
        c.beginPath(); c.arc(Math.random() * w, Math.random() * h, 20 + Math.random() * 60, 0, 7); c.fill(); }
      if (emblema) {  // rosa de los vientos roja, el emblema del Bucanero
        c.save(); c.translate(w / 2, h * 0.52); c.fillStyle = '#b3261e'; c.strokeStyle = '#b3261e'; c.lineWidth = 9;
        c.beginPath(); c.arc(0, 0, 120, 0, 7); c.stroke();
        for (let r = 0; r < 4; r++) { c.rotate(Math.PI / 2); c.beginPath(); c.moveTo(0, -150); c.lineTo(22, 0); c.lineTo(0, 150); c.lineTo(-22, 0); c.fill(); }
        c.globalAlpha = 0.6; c.rotate(Math.PI / 4);
        for (let r = 0; r < 4; r++) { c.rotate(Math.PI / 2); c.beginPath(); c.moveTo(0, -95); c.lineTo(14, 0); c.lineTo(0, 95); c.lineTo(-14, 0); c.fill(); }
        c.globalAlpha = 1; c.fillStyle = '#3a1a10'; c.beginPath(); c.arc(0, 0, 16, 0, 7); c.fill(); c.restore();
      }
      ruido(c, w, h, 10);
    });
  }
  const texBandera = lienzoTex(256, 170, (c, w, h) => {
    c.fillStyle = '#121212'; c.fillRect(0, 0, w, h);
    c.save(); c.translate(w / 2, h / 2); c.fillStyle = '#f0b93a';
    for (let r = 0; r < 4; r++) { c.rotate(Math.PI / 2); c.beginPath(); c.moveTo(0, -62); c.lineTo(11, 0); c.lineTo(0, 62); c.lineTo(-11, 0); c.fill(); }
    c.restore(); ruido(c, w, h, 20);
  });

  // ───────── materiales ─────────
  const M = {
    madera: new THREE.MeshStandardMaterial({ map: texMadera, roughness: 0.75, color: 0xffffff }),
    maderaClara: new THREE.MeshStandardMaterial({ map: texMadera, roughness: 0.7, color: 0xd9a77a }),
    cubierta: new THREE.MeshStandardMaterial({ map: texCubierta, color: 0xa88a70, roughness: 0.8 }),
    oro: new THREE.MeshStandardMaterial({ color: 0xe0a531, metalness: 0.9, roughness: 0.28 }),
    hierro: new THREE.MeshStandardMaterial({ color: 0x24282c, metalness: 0.75, roughness: 0.45 }),
    cabo: new THREE.LineBasicMaterial({ color: 0x2a1d12, transparent: true, opacity: 0.85 }),
    cuerda: new THREE.MeshStandardMaterial({ color: 0x3a2a1a, roughness: 0.9 }),
    rojo: new THREE.MeshStandardMaterial({ color: 0xa3241c, roughness: 0.55 }),
    blanco: new THREE.MeshStandardMaterial({ color: 0xf2f2ee, roughness: 0.5 }),
    luz: new THREE.MeshStandardMaterial({ color: 0xffd27a, emissive: 0xffb43a, emissiveIntensity: esNoche ? 3 : 1.6 }),
  };

  // ───────── casco ─────────
  const barco = new THREE.Group();
  const LX0 = -17, LX1 = 19, MANGA = 10.6;
  const sF = x => (x - LX0) / (LX1 - LX0);
  const semimanga = s => {
    if (s < 0.4) return MANGA / 2 * (0.84 + 0.16 * Math.sin(s / 0.4 * Math.PI / 2));
    return MANGA / 2 * Math.pow(Math.max(0, Math.cos((s - 0.4) / 0.6 * Math.PI / 2)), 0.6);
  };
  const fondo = s => -3.7 + (s > 0.68 ? Math.pow((s - 0.68) / 0.32, 1.7) * 4.3 : 0) + (s < 0.13 ? (0.13 - s) / 0.13 * 1.9 : 0);
  const borda = s => 3.3 + (s < 0.3 ? 3.3 * Math.pow(1 - s / 0.3, 1.5) : 0) + (s > 0.66 ? 2.9 * Math.pow((s - 0.66) / 0.34, 1.8) : 0);
  const forma = v => Math.pow(Math.sin(v * Math.PI / 2), 0.34) * (1 - 0.1 * Math.max(0, (v - 0.74) / 0.26));
  const cubiertaY = s => borda(s) - 1.0;

  function casco() {
    const NS = 64, NV = 36, pos = [], uv = [], idx = [];
    for (const lado of [1, -1]) {
      const base = pos.length / 3;
      for (let i = 0; i <= NS; i++) {
        const s = i / NS, x = LX0 + s * (LX1 - LX0), hb = semimanga(s), yb = fondo(s), yt = borda(s);
        for (let j = 0; j <= NV; j++) {
          const v = j / NV; pos.push(x, yb + (yt - yb) * v, lado * hb * forma(v)); uv.push(s, v);
        }
      }
      for (let i = 0; i < NS; i++) for (let j = 0; j < NV; j++) {
        const a = base + i * (NV + 1) + j, b = a + NV + 1;
        if (lado > 0) idx.push(a, b, a + 1, b, b + 1, a + 1); else idx.push(a, a + 1, b, b, a + 1, b + 1);
      }
    }
    const g = new THREE.BufferGeometry();
    g.setAttribute('position', new THREE.Float32BufferAttribute(pos, 3));
    g.setAttribute('uv', new THREE.Float32BufferAttribute(uv, 2));
    g.setIndex(idx); g.computeVertexNormals();
    return g;
  }
  const matCasco = new THREE.MeshStandardMaterial({ map: texCasco, color: 0xc49a76, roughness: 0.72, side: THREE.DoubleSide });
  matCasco.onBeforeCompile = sh => {  // pintura bajo la linea de flotacion, franjas doradas y portas
    sh.vertexShader = sh.vertexShader.replace('#include <common>', '#include <common>\nvarying vec3 vLocal;')
      .replace('#include <begin_vertex>', '#include <begin_vertex>\nvLocal = position;');
    sh.fragmentShader = sh.fragmentShader.replace('#include <common>', '#include <common>\nvarying vec3 vLocal;')
      .replace('#include <map_fragment>', `#include <map_fragment>
        float y = vLocal.y, x = vLocal.x;
        float oroF = 0.0;
        if (y < 0.05) diffuseColor.rgb = mix(vec3(0.42,0.11,0.07), diffuseColor.rgb*0.3, 0.25);
        else if (y < 0.28) diffuseColor.rgb = vec3(0.86,0.84,0.78);
        float w1 = smoothstep(0.02,0.0,abs(y-0.62)-0.12);
        float sheer = 3.3 + (x < -6.2 ? 3.3*pow(clamp(1.0-(x+17.0)/10.8,0.0,1.0),1.5) : 0.0) + (x > 6.76 ? 2.9*pow(clamp((x-6.76)/12.24,0.0,1.0),1.8) : 0.0);
        float w2 = smoothstep(0.02,0.0,abs(y-(sheer-0.55))-0.11);
        float w3 = smoothstep(0.02,0.0,abs(y-2.05)-0.08);
        oroF = max(max(w1,w2),w3);
        diffuseColor.rgb = mix(diffuseColor.rgb, vec3(0.86,0.6,0.16), oroF);
        float port = step(abs(fract((x+0.4)/3.1)-0.5),0.11) * step(0.95,y) * step(y,1.62)
                     * step(6.6,abs(x)) * step(x,13.0) * step(-13.5,x);
        diffuseColor.rgb = mix(diffuseColor.rgb, vec3(0.04,0.03,0.02), port);`)
      .replace('#include <roughnessmap_fragment>', '#include <roughnessmap_fragment>\nroughnessFactor = mix(roughnessFactor, 0.3, oroF);')
      .replace('#include <metalnessmap_fragment>', '#include <metalnessmap_fragment>\nmetalnessFactor = mix(metalnessFactor, 0.85, oroF);');
  };
  const mCasco = new THREE.Mesh(casco(), matCasco);
  mCasco.castShadow = true; mCasco.receiveShadow = true; barco.add(mCasco);

  // espejo de popa
  {
    const sh = new THREE.Shape(), hb = semimanga(0), yb = fondo(0), yt = borda(0), N = 16;
    for (let j = 0; j <= N; j++) { const v = j / N; sh[j ? 'lineTo' : 'moveTo'](hb * forma(v), yb + (yt - yb) * v); }
    for (let j = N; j >= 0; j--) { const v = j / N; sh.lineTo(-hb * forma(v), yb + (yt - yb) * v); }
    const m = new THREE.Mesh(new THREE.ShapeGeometry(sh), new THREE.MeshStandardMaterial({ map: texMadera, roughness: .7, color: 0xb88a62, side: THREE.DoubleSide }));
    m.rotation.y = Math.PI / 2; m.position.x = LX0; barco.add(m);
    for (const [z, y] of [[-2.4, 3.6], [-0.8, 3.6], [0.8, 3.6], [2.4, 3.6], [-1.6, 2.2], [1.6, 2.2]]) {  // ventanas de popa
      const v = new THREE.Mesh(new THREE.PlaneGeometry(1.1, 1.3), M.luz);
      v.position.set(LX0 - 0.05, y, z); v.rotation.y = -Math.PI / 2; barco.add(v);
      const marco = new THREE.Mesh(new THREE.BoxGeometry(0.12, 1.5, 1.3), M.oro); marco.position.set(LX0 - 0.02, y, z); barco.add(marco);
    }
    const cornisa = new THREE.Mesh(new THREE.BoxGeometry(0.4, 0.3, hb * 2.05), M.oro);
    cornisa.position.set(LX0 - 0.05, yt - 0.1, 0); barco.add(cornisa);
  }

  // cubierta
  {
    const NS = 48, NZ = 8, pos = [], uv = [], idx = [];
    for (let i = 0; i <= NS; i++) {
      const s = i / NS, x = LX0 + s * (LX1 - LX0), y = cubiertaY(s), hb = semimanga(s) * forma((y - fondo(s)) / (borda(s) - fondo(s))) * 0.99;
      for (let j = 0; j <= NZ; j++) { const z = -hb + 2 * hb * j / NZ; pos.push(x, y, z); uv.push(j / NZ, s * 3); }
    }
    for (let i = 0; i < NS; i++) for (let j = 0; j < NZ; j++) { const a = i * (NZ + 1) + j, b = a + NZ + 1; idx.push(a, a + 1, b, b, a + 1, b + 1); }
    const g = new THREE.BufferGeometry();
    g.setAttribute('position', new THREE.Float32BufferAttribute(pos, 3)); g.setAttribute('uv', new THREE.Float32BufferAttribute(uv, 2));
    g.setIndex(idx); g.computeVertexNormals();
    const m = new THREE.Mesh(g, M.cubierta); m.receiveShadow = true; barco.add(m);
  }

  // barandilla: pasamanos + balaustres
  {
    const pts = [[], []];
    for (let i = 0; i <= 60; i++) {
      const s = 0.02 + i / 60 * 0.95, x = LX0 + s * (LX1 - LX0), hb = semimanga(s) * forma(1) * 0.97, y = borda(s) + 0.85;
      pts[0].push(new THREE.Vector3(x, y, hb)); pts[1].push(new THREE.Vector3(x, y, -hb));
    }
    const bal = new THREE.InstancedMesh(new THREE.CylinderGeometry(0.07, 0.07, 0.85, 6), M.maderaClara, 2 * 61);
    let k = 0; const mt = new THREE.Matrix4();
    for (const lado of pts) {
      const tubo = new THREE.Mesh(new THREE.TubeGeometry(new THREE.CatmullRomCurve3(lado), 120, 0.12, 6), M.madera);
      tubo.castShadow = true; barco.add(tubo);
      for (const p of lado) { mt.makeTranslation(p.x, p.y - 0.42, p.z); bal.setMatrixAt(k++, mt); }
    }
    bal.castShadow = true; barco.add(bal);
  }

  // cañones asomando por las portas (los dos lados)
  {
    const xs = []; for (let n = -6; n <= 6; n++) { const x = 3.1 * (n + 0.5) - 0.4; if (Math.abs(x) >= 6.6 && x <= 13 && x >= -13.5) xs.push(x); }
    const geo = new THREE.CylinderGeometry(0.17, 0.24, 1.6, 12); geo.rotateX(Math.PI / 2);
    const can = new THREE.InstancedMesh(geo, M.hierro, xs.length * 2), mt = new THREE.Matrix4(); let k = 0;
    for (const x of xs) for (const lado of [1, -1]) {
      const s = sF(x), y = 1.28, v = (y - fondo(s)) / (borda(s) - fondo(s)), z = lado * (semimanga(s) * forma(v) + 0.35);
      mt.makeTranslation(x, y, z); can.setMatrixAt(k++, mt);
    }
    can.castShadow = true; barco.add(can);
  }

  // ───────── mastiles, vergas, velas, jarcia ─────────
  const lineas = [];
  const linea = (a, b) => lineas.push(a.x, a.y, a.z, b.x, b.y, b.z);
  const V3 = (x, y, z) => new THREE.Vector3(x, y, z);
  function mastil(x, alto, r) {
    const yb = cubiertaY(sF(x));
    const m = new THREE.Mesh(new THREE.CylinderGeometry(r * 0.55, r, alto, 14), M.madera);
    m.position.set(x, yb + alto / 2, 0); m.castShadow = true; barco.add(m);
    for (const f of [0.35, 0.62, 0.86]) {  // zunchos dorados
      const z = new THREE.Mesh(new THREE.CylinderGeometry(r * 1.05 * (1 - f * 0.45), r * 1.05 * (1 - f * 0.45), 0.25, 14), M.oro);
      z.position.set(x, yb + alto * f, 0); barco.add(z);
    }
    const bola = new THREE.Mesh(new THREE.SphereGeometry(r * 0.8, 16, 12), M.oro);
    bola.position.set(x, yb + alto + 0.2, 0); barco.add(bola);
    return yb;
  }
  const velas = [];
  function vela(x, yVerga, ancho, alto, braceo, emblema) {
    const piv = new THREE.Group(); piv.position.set(x, yVerga, 0); piv.rotation.y = braceo; barco.add(piv);
    const verga = new THREE.Mesh(new THREE.CylinderGeometry(0.16, 0.22, ancho * 1.12, 10), M.madera);
    verga.rotation.x = Math.PI / 2; verga.castShadow = true; piv.add(verga);
    const NU = 14, NV = 12, g = new THREE.PlaneGeometry(1, 1, NU, NV);
    const mat = new THREE.MeshStandardMaterial({ map: texVela(emblema), side: THREE.DoubleSide, roughness: 0.92,
      color: esNoche ? 0xc8c2e0 : 0xffffff });
    const m = new THREE.Mesh(g, mat); m.castShadow = true; m.receiveShadow = true; piv.add(m);
    velas.push({ m, g, ancho, alto, NU, NV, base: x * 0.3 });
  }
  function moverVelas(t, viento) {
    for (const v of velas) {
      const p = v.g.attributes.position;
      for (let j = 0; j <= v.NV; j++) for (let i = 0; i <= v.NU; i++) {
        const k = j * (v.NU + 1) + i, uu = i / v.NU, vv = j / v.NV;
        const ancho = v.ancho * (1 + vv * 0.12);
        const z = (uu - 0.5) * ancho, y = -vv * v.alto - 0.15;
        const bolsa = Math.sin(Math.PI * uu) * Math.sin(Math.PI * (0.15 + vv * 0.8)) * (1.6 + 2.2 * viento) * (v.alto / 8);
        const ondula = Math.sin(t * 3.1 + uu * 6 + v.base) * 0.05 * (1 - Math.sin(Math.PI * uu) * .5);
        p.setXYZ(k, bolsa + ondula, y, z);
      }
      p.needsUpdate = true; v.g.computeVertexNormals();
    }
  }
  const POS = { mesana: -12.4, mayor: 0.4, trinquete: 10.2 };
  const yM = mastil(POS.mayor, 27, 0.8), yT = mastil(POS.trinquete, 23, 0.7), yZ = mastil(POS.mesana, 17, 0.58);
  vela(POS.mayor, yM + 23.2, 10.4, 6.4, -0.72, false);
  vela(POS.mayor, yM + 16.6, 15.2, 10.6, -0.72, true);
  vela(POS.trinquete, yT + 19.6, 9.2, 5.6, -0.72, false);
  vela(POS.trinquete, yT + 13.8, 13.0, 9.0, -0.72, false);
  vela(POS.mesana, yZ + 14.4, 8.6, 7.2, -0.72, false);
  // cofa
  {
    const c = new THREE.Mesh(new THREE.CylinderGeometry(1.4, 1.1, 1.1, 18, 1, true), M.madera);
    c.material = c.material.clone(); c.material.side = THREE.DoubleSide;
    c.position.set(POS.mayor, yM + 19.4, 0); c.castShadow = true; barco.add(c);
    const piso = new THREE.Mesh(new THREE.CylinderGeometry(1.1, 1.1, 0.15, 18), M.madera);
    piso.position.set(POS.mayor, yM + 18.9, 0); barco.add(piso);
    const aro = new THREE.Mesh(new THREE.TorusGeometry(1.4, 0.08, 6, 24), M.oro);
    aro.rotation.x = Math.PI / 2; aro.position.set(POS.mayor, yM + 19.95, 0); barco.add(aro);
  }
  // bauprés y foque
  const proa = V3(LX1, borda(1) - 0.2, 0), puntaB = V3(LX1 + 9, borda(1) + 3.2, 0);
  {
    const d = puntaB.clone().sub(proa), m = new THREE.Mesh(new THREE.CylinderGeometry(0.18, 0.32, d.length(), 10), M.madera);
    m.position.copy(proa).add(puntaB).multiplyScalar(0.5);
    m.quaternion.setFromUnitVectors(V3(0, 1, 0), d.normalize()); m.castShadow = true; barco.add(m);
  }
  const foque = (() => {
    const a = V3(POS.trinquete + 0.4, yT + 21.5, 0), b = puntaB.clone().add(V3(-0.6, -0.2, 0)), c = V3(LX1 - 1, borda(1) + 1.3, 0);
    const N = 10, pos = [], idx = [], uv = [];
    for (let i = 0; i <= N; i++) for (let j = 0; j <= N - i; j++) {
      const u1 = i / N, v1 = j / N, w1 = 1 - u1 - v1;
      pos.push(a.x * w1 + b.x * u1 + c.x * v1, a.y * w1 + b.y * u1 + c.y * v1, 0); uv.push(u1, v1);
    }
    let k = 0; const fila = [];
    for (let i = 0; i <= N; i++) { fila.push(k); k += N - i + 1; }
    for (let i = 0; i < N; i++) for (let j = 0; j < N - i; j++) {
      const p = fila[i] + j, q = fila[i + 1] + j;
      idx.push(p, q, p + 1); if (j < N - i - 1) idx.push(q, q + 1, p + 1);
    }
    const g = new THREE.BufferGeometry(); g.setAttribute('position', new THREE.Float32BufferAttribute(pos, 3));
    g.setAttribute('uv', new THREE.Float32BufferAttribute(uv, 2)); g.setIndex(idx); g.computeVertexNormals();
    const m = new THREE.Mesh(g, new THREE.MeshStandardMaterial({ map: texVela(false), side: THREE.DoubleSide, roughness: .9, color: esNoche ? 0xc8c2e0 : 0xffffff }));
    m.castShadow = true; barco.add(m);
    linea(a, b); linea(b, c);
    return { g, base: pos.slice(), N };
  })();
  function moverFoque(t, viento) {
    const p = foque.g.attributes.position; let k = 0;
    for (let i = 0; i <= foque.N; i++) for (let j = 0; j <= foque.N - i; j++) {
      const u1 = i / foque.N, v1 = j / foque.N, w1 = 1 - u1 - v1;
      p.setZ(k, Math.sin(Math.PI * Math.min(1, (u1 + v1) * 1.2)) * w1 * 3 * (0.6 + viento) * Math.sin(Math.PI * (1 - v1)) + Math.sin(t * 3 + u1 * 5) * 0.04);
      k++;
    }
    p.needsUpdate = true; foque.g.computeVertexNormals();
  }
  // bandera y gallardete
  const bandera = (() => {
    const g = new THREE.PlaneGeometry(4.2, 2.8, 16, 8);
    const m = new THREE.Mesh(g, new THREE.MeshStandardMaterial({ map: texBandera, side: THREE.DoubleSide, roughness: .85 }));
    m.position.set(POS.mayor + 2.3, yM + 26.2, 0); m.castShadow = true; barco.add(m);
    return { g, base: g.attributes.position.array.slice() };
  })();
  function moverBandera(t) {
    const p = bandera.g.attributes.position, b = bandera.base;
    for (let k = 0; k < p.count; k++) {
      const x = b[k * 3], f = (x + 2.1) / 4.2;  // 0 en el mastil
      p.setX(k, x); p.setZ(k, Math.sin(t * 6 - f * 7) * 0.45 * f + Math.sin(t * 9 - f * 11) * 0.12 * f);
    }
    p.needsUpdate = true; bandera.g.computeVertexNormals();
  }
  // jarcia: estays, obenques con flechastes
  const tope = (x, y) => V3(x, y, 0);
  linea(tope(POS.mayor, yM + 26), tope(POS.trinquete, yT + 18));
  linea(tope(POS.mayor, yM + 26), tope(POS.mesana, yZ + 16));
  linea(tope(POS.mesana, yZ + 16), V3(LX0 + 0.5, borda(0) + 0.9, 0));
  linea(tope(POS.trinquete, yT + 22.5), puntaB);
  function obenques(x, yTop, yb) {
    for (const lado of [1, -1]) {
      const pies = [];
      for (let k = 0; k < 4; k++) {
        const xx = x - 1.6 - k * 0.9, s = sF(xx), y = borda(s) + 0.85, z = lado * semimanga(s) * forma(1);
        pies.push(V3(xx, y, z)); linea(V3(x, yTop, 0), pies[k]);
      }
      for (let f = 0.08; f < 0.92; f += 0.055) {
        const p1 = V3(x, yTop, 0).lerp(pies[0], f), p2 = V3(x, yTop, 0).lerp(pies[3], f); linea(p1, p2);
      }
    }
  }
  obenques(POS.mayor, yM + 18.9, yM); obenques(POS.trinquete, yT + 15, yT); obenques(POS.mesana, yZ + 12, yZ);
  {
    const g = new THREE.BufferGeometry(); g.setAttribute('position', new THREE.Float32BufferAttribute(lineas, 3));
    barco.add(new THREE.LineSegments(g, M.cabo));
  }

  // castillo de popa: faroles, barriles, timón
  const faroles = [];
  function farol(x, y, z, fuerza) {
    const caja = new THREE.Mesh(new THREE.CylinderGeometry(0.32, 0.4, 0.8, 6), M.luz); caja.position.set(x, y, z); barco.add(caja);
    const tapa = new THREE.Mesh(new THREE.ConeGeometry(0.5, 0.45, 6), M.oro); tapa.position.set(x, y + 0.6, z); barco.add(tapa);
    const base = new THREE.Mesh(new THREE.CylinderGeometry(0.45, 0.35, 0.18, 6), M.oro); base.position.set(x, y - 0.48, z); barco.add(base);
    const l = new THREE.PointLight(0xffb44a, fuerza, 14, 2); l.position.set(x, y, z); l.userData.base = fuerza; barco.add(l); faroles.push(l);
  }
  farol(LX0 + 0.3, borda(0) + 1.9, 0, esNoche ? 30 : 8);
  farol(LX1 - 1.2, borda(1) + 1.7, 0, esNoche ? 18 : 5);
  {
    const pal = new THREE.Mesh(new THREE.CylinderGeometry(0.08, 0.1, 1.2, 6), M.oro); pal.position.set(LX0 + 0.3, borda(0) + 1.2, 0); barco.add(pal);
    const geoB = new THREE.CylinderGeometry(0.42, 0.42, 1.0, 14); const bm = new THREE.InstancedMesh(geoB, M.maderaClara, 5), mt = new THREE.Matrix4();
    [[-15.6, 2.4], [-15.6, -2.4], [-9.4, -3.0], [5.5, 2.6], [6.4, 2.5]].forEach(([x, z], i) => {
      mt.makeTranslation(x, cubiertaY(sF(x)) + 0.5, z); bm.setMatrixAt(i, mt);
    });
    bm.castShadow = true; barco.add(bm);
    const timon = new THREE.Group(), rueda = new THREE.Mesh(new THREE.TorusGeometry(0.85, 0.08, 8, 28), M.madera); timon.add(rueda);
    for (let i = 0; i < 8; i++) { const r = new THREE.Mesh(new THREE.CylinderGeometry(0.05, 0.05, 2.2, 6), M.madera); r.rotation.z = i * Math.PI / 8; timon.add(r); }
    timon.position.set(-7.6, cubiertaY(sF(-7.6)) + 1.6, 0); timon.rotation.y = Math.PI / 2; barco.add(timon);
  }
  // salvavidas en la borda (lado de la cámara)
  for (const x of [-9.6, 13.2]) {
    const s = sF(x), y = borda(s) - 0.4, z = semimanga(s) * forma((y - fondo(s)) / (borda(s) - fondo(s))) + 0.1;
    const aro = new THREE.Mesh(new THREE.TorusGeometry(0.62, 0.2, 10, 24), new THREE.MeshStandardMaterial({ color: 0xe8e8e2, roughness: .5 }));
    aro.position.set(x, y, z); barco.add(aro);
    for (let i = 0; i < 4; i++) {
      const tr = new THREE.Mesh(new THREE.TorusGeometry(0.62, 0.205, 10, 6, Math.PI / 4), M.rojo);
      tr.rotation.z = i * Math.PI / 2; tr.position.copy(aro.position); barco.add(tr);
    }
  }
  // ancla colgando en la amura
  {
    const s = sF(15.2), y = 2.2, z = semimanga(s) * forma((y - fondo(s)) / (borda(s) - fondo(s))) + 0.35;
    const a = new THREE.Group();
    const caña = new THREE.Mesh(new THREE.CylinderGeometry(0.12, 0.12, 2.6, 8), M.hierro); a.add(caña);
    const cepo = new THREE.Mesh(new THREE.CylinderGeometry(0.09, 0.09, 1.8, 8), M.hierro); cepo.rotation.z = Math.PI / 2; cepo.position.y = 1.0; a.add(cepo);
    const brazos = new THREE.Mesh(new THREE.TorusGeometry(0.85, 0.12, 8, 16, Math.PI), M.hierro); brazos.rotation.z = Math.PI; brazos.position.y = -0.55; a.add(brazos);
    const aro = new THREE.Mesh(new THREE.TorusGeometry(0.22, 0.06, 6, 12), M.hierro); aro.position.y = 1.45; a.add(aro);
    a.position.set(15.2, y, z); a.rotation.y = 0.15; barco.add(a);
  }
  // mascarón: un delfín tallado que salta desde la proa (diseño propio del Bucanero)
  {
    const oroT = M.oro, g = new THREE.Group();
    const perfil = []; for (let i = 0; i <= 18; i++) { const t = i / 18; perfil.push(new THREE.Vector2(Math.pow(Math.sin(Math.PI * Math.pow(t, 0.8)), 0.9) * 0.9 * (1 - t * 0.5), (t - 0.5) * 5.2)); }
    const cuerpo = new THREE.Mesh(new THREE.LatheGeometry(perfil, 20), oroT); cuerpo.rotation.z = -Math.PI / 2; g.add(cuerpo);
    const hocico = new THREE.Mesh(new THREE.CylinderGeometry(0.2, 0.32, 0.9, 12), oroT); hocico.rotation.z = -Math.PI / 2; hocico.position.x = 2.85; g.add(hocico);
    const aleta = new THREE.Mesh(new THREE.ConeGeometry(0.45, 1.3, 4), oroT); aleta.position.set(0.2, 0.95, 0); aleta.rotation.z = -0.5; g.add(aleta);
    for (const z of [0.55, -0.55]) {
      const ojo = new THREE.Mesh(new THREE.SphereGeometry(0.22, 12, 8), M.blanco); ojo.position.set(2.0, 0.28, z * 0.95); g.add(ojo);
      const pupila = new THREE.Mesh(new THREE.SphereGeometry(0.12, 10, 8), M.hierro); pupila.position.set(2.12, 0.3, z * 1.12); g.add(pupila);
      const pecho = new THREE.Mesh(new THREE.ConeGeometry(0.3, 1.0, 4), oroT); pecho.position.set(0.9, -0.5, z * 1.1); pecho.rotation.set(z > 0 ? 0.9 : -0.9, 0, 2.2); g.add(pecho);
    }
    g.position.set(LX1 + 0.4, borda(1) - 1.0, 0); g.rotation.z = 0.45; barco.add(g);
  }
  // camarote sobre el alcázar: techo rojo, ventanas redondas y puerta
  {
    const cx = -11.4, cy = cubiertaY(sF(-11.4)), cam = new THREE.Group();
    const paredes = new THREE.Mesh(new THREE.BoxGeometry(5.2, 3.0, 6.4), new THREE.MeshStandardMaterial({ color: 0xf1e2c4, roughness: .8 }));
    paredes.position.y = 1.5; cam.add(paredes);
    const geoT = new THREE.CylinderGeometry(3.5, 3.5, 5.8, 28); geoT.rotateZ(Math.PI / 2); geoT.scale(1, 0.42, 1);
    const techo = new THREE.Mesh(geoT, M.rojo); techo.position.y = 3.0; cam.add(techo);
    const puerta = new THREE.Mesh(new THREE.BoxGeometry(0.15, 2.0, 1.2), M.madera); puerta.position.set(2.62, 1.0, 0); cam.add(puerta);
    for (const [x, z] of [[2.62, 2.0], [2.62, -2.0], [0.8, 3.22], [-1.0, 3.22]]) {
      const v = new THREE.Mesh(new THREE.CylinderGeometry(0.5, 0.5, 0.12, 18), M.luz);
      v.rotation.set(z > 3 ? Math.PI / 2 : 0, 0, z > 3 ? 0 : Math.PI / 2); v.position.set(x, 1.8, z); cam.add(v);
      const aro = new THREE.Mesh(new THREE.TorusGeometry(0.55, 0.1, 8, 20), M.oro); aro.position.copy(v.position);
      aro.rotation.set(z > 3 ? 0 : 0, z > 3 ? 0 : Math.PI / 2, 0); cam.add(aro);
    }
    const chimenea = new THREE.Mesh(new THREE.CylinderGeometry(0.35, 0.45, 1.6, 12), M.hierro); chimenea.position.set(-1.4, 4.2, -1.6); cam.add(chimenea);
    cam.position.set(cx, cy, 0); cam.traverse(o => { if (o.isMesh) { o.castShadow = true; o.receiveShadow = true; } }); barco.add(cam);
  }
  estiloAnime(barco, true);
  escena.add(barco);

  // ───────── mar: olas Gerstner (la misma formula mueve el barco) ─────────
  const OLAS = [  // direccion, longitud de onda, amplitud, empinamiento
    [1.0, 0.35, 70, 0.95, 0.55], [0.75, 0.66, 38, 0.55, 0.5], [0.25, 1.0, 21, 0.3, 0.45],
    [-0.45, 1.0, 11, 0.14, 0.4], [1.0, -0.55, 6.5, 0.07, 0.35], [0.1, -1.0, 3.8, 0.035, 0.3]];
  const ondas = OLAS.map(([dx, dz, L, A, Q]) => {
    const d = new THREE.Vector2(dx, dz).normalize(), k = 2 * Math.PI / L;
    return { d, k, A, Q: Q / (k * A * OLAS.length), w: Math.sqrt(9.8 * k) };
  });
  const uAmp = { value: 1 }, uTiempo = { value: 0 }, uAvance = { value: 0 };
  const VEL = 3.2;  // nudos de mentira: el barco navega hacia adelante
  function alturaAgua(x, z, t) {
    let y = 0; x += VEL * t;
    for (const o of ondas) y += o.A * Math.sin(o.k * (o.d.x * x + o.d.y * z) - o.w * t);
    return y * uAmp.value;
  }
  const geoMar = new THREE.PlaneGeometry(1800, 1800, ligero ? 150 : 360, ligero ? 150 : 360); geoMar.rotateX(-Math.PI / 2);
  const matMar = new THREE.MeshToonMaterial({ color: new THREE.Color().setRGB(...pal.mar).multiplyScalar(1.25), gradientMap: bandas() });
  matMar.onBeforeCompile = sh => {
    sh.uniforms.uTiempo = uTiempo; sh.uniforms.uAmp = uAmp; sh.uniforms.uAvance = uAvance;
    let decl = 'uniform float uTiempo; uniform float uAmp; varying float vCresta; varying float vDist;\n';
    decl = 'uniform float uTiempo; uniform float uAmp; uniform float uAvance; varying float vCresta; varying vec2 vXZ;\n';
    decl += 'vec3 gerstner(vec2 p, inout vec3 nrm){ vec3 r = vec3(0.0);\n';
    for (const o of ondas) {
      decl += `{ vec2 d=vec2(${o.d.x.toFixed(5)},${o.d.y.toFixed(5)}); float k=${o.k.toFixed(6)}; float a=${o.A.toFixed(5)}*uAmp; float q=${o.Q.toFixed(5)};
        float f=k*dot(d,p)-${o.w.toFixed(6)}*uTiempo; float s=sin(f), c=cos(f);
        r += vec3(q*a*d.x*c, a*s, q*a*d.y*c);
        nrm.x -= d.x*k*a*c; nrm.z -= d.y*k*a*c; nrm.y -= q*k*a*s; }\n`;
    }
    decl += 'return r; }\n';
    sh.vertexShader = sh.vertexShader.replace('#include <common>', '#include <common>\n' + decl)
      .replace('#include <beginnormal_vertex>', `
        vec3 nrmG = vec3(0.0,1.0,0.0);
        vec3 desp = gerstner(position.xz + vec2(uAvance, 0.0), nrmG);
        vec3 objectNormal = normalize(nrmG);
        #ifdef USE_TANGENT
          vec4 objectTangent = vec4( tangent.xyz, tangent.w );
        #endif`)
      .replace('#include <begin_vertex>', `vec3 transformed = position + desp; vCresta = desp.y; vXZ = position.xz + vec2(uAvance, 0.0);`);
    sh.fragmentShader = sh.fragmentShader.replace('#include <common>', '#include <common>\nvarying float vCresta; varying vec2 vXZ;')
      .replace('#include <color_fragment>', `#include <color_fragment>
        float ruidoE = sin(vXZ.x*0.83 + 2.0*sin(vXZ.y*0.61)) * sin(vXZ.y*1.13 + 1.7*sin(vXZ.x*0.47));
        float claro = step(0.35, vCresta + ruidoE*0.25);
        diffuseColor.rgb = mix(diffuseColor.rgb, diffuseColor.rgb*1.35 + vec3(0.0,0.06,0.07), claro*0.55);
        float espuma = step(1.05, vCresta + ruidoE*0.22) * step(0.2, abs(ruidoE));
        float linea = step(abs(fract(vXZ.x*0.045 + vXZ.y*0.02 + ruidoE*0.15) - 0.5), 0.018) * step(0.1, vCresta);
        diffuseColor.rgb = mix(diffuseColor.rgb, vec3(0.97,0.99,1.0), max(espuma, linea*0.8));`);
  };
  const mar = new THREE.Mesh(geoMar, matMar); mar.receiveShadow = true; escena.add(mar);

  // ───────── nubes de verano (cúmulos grandes, como en las aventuras de antes) ─────────
  const CONTORNO_NUBE = CONTORNO.clone(); CONTORNO_NUBE.onBeforeCompile = sh => {
    sh.vertexShader = sh.vertexShader.replace('#include <begin_vertex>', 'vec3 transformed = position * 1.025;'); };
  CONTORNO_NUBE.fog = false; CONTORNO_NUBE.color.set(0x4a5a78);
  function texCumulo(alto) {
    return lienzoTex(512, alto ? 512 : 256, (c, w, h) => {
      const bolas = alto ? 46 : 28;
      for (let i = 0; i < bolas; i++) {
        const t = i / bolas, x = w * (0.2 + Math.random() * 0.6), y = alto ? h * (0.88 - t * 0.62 + Math.random() * 0.08) : h * (0.42 + Math.random() * 0.3);
        const r = (alto ? 40 + (1 - t) * 60 : 30 + Math.random() * 70) * (0.7 + Math.random() * 0.5);
        const g = c.createRadialGradient(x - r * .25, y - r * .35, r * .1, x, y, r);
        g.addColorStop(0, 'rgba(255,255,255,1)'); g.addColorStop(.55, 'rgba(248,250,255,.92)'); g.addColorStop(1, 'rgba(235,240,250,0)');
        c.fillStyle = g; c.beginPath(); c.arc(x, y, r, 0, 7); c.fill();
      }
      const s = c.createLinearGradient(0, h * .35, 0, h); s.addColorStop(0, 'rgba(0,0,0,0)'); s.addColorStop(1, 'rgba(130,150,185,.2)');
      c.globalCompositeOperation = 'source-atop'; c.fillStyle = s; c.fillRect(0, 0, w, h);
    });
  }
  const bandasNube = new THREE.DataTexture(new Uint8Array([200, 200, 200, 255, 245, 245, 245, 255, 255, 255, 255, 255]), 3, 1);
  bandasNube.minFilter = bandasNube.magFilter = THREE.NearestFilter; bandasNube.needsUpdate = true;
  const matNube = new THREE.MeshToonMaterial({ color: 0xffffff, gradientMap: bandasNube, fog: false, emissive: 0x2a3a5a, emissiveIntensity: 0.5 });
  const geoBola = new THREE.IcosahedronGeometry(1, 3);
  const nubes = [];
  for (let i = 0; i < 11; i++) {
    const g = new THREE.Group(), torre = i < 6, n = torre ? 18 : 10;
    for (let k = 0; k < n; k++) {
      const t2 = k / n, r = torre ? (1 - t2 * 0.55) * (55 + Math.random() * 35) : 35 + Math.random() * 40;
      const b2 = new THREE.Mesh(geoBola, matNube); b2.scale.setScalar(r);
      b2.position.set((Math.random() - 0.5) * (torre ? 160 : 230), torre ? t2 * 190 + Math.random() * 20 : Math.random() * 40, (Math.random() - 0.5) * 60);
      g.add(b2);
    }
    const base = new THREE.Mesh(geoBola, matNube); base.scale.set(torre ? 130 : 150, 26, 50); g.add(base);
    estiloAnime(g, true);
    g.traverse(o => { if (o.userData.esContorno) o.material = CONTORNO_NUBE; });
    const ang = -1.25 + (i / 11) * 2.5 + Math.random() * 0.2, dist = torre ? 2700 + Math.random() * 600 : 1700 + Math.random() * 900;
    g.position.set(Math.sin(ang) * dist, torre ? -30 : 420 + Math.random() * 260, -Math.cos(ang) * dist);
    g.scale.setScalar(torre ? 1.4 + Math.random() * 0.6 : 0.9 + Math.random() * 0.5);
    escena.add(g); nubes.push(g);
  }
  function teñirNubes() {
    matNube.color.setRGB(...pal.nube);
  }
  teñirNubes();

  // ───────── islas en el horizonte, con palmeras y un faro ─────────
  const faro = { luz: null, haz: null };
  {
    const arena = new THREE.MeshStandardMaterial({ color: 0xe8d39a, roughness: 1 });
    const verde = new THREE.MeshStandardMaterial({ color: 0x3f8f4a, roughness: 0.95, flatShading: true });
    const roca = new THREE.MeshStandardMaterial({ color: 0x6e6a62, roughness: 1, flatShading: true });
    const tronco = new THREE.MeshStandardMaterial({ color: 0x7a5a3a, roughness: 1 });
    function palmera(g, x, z, alto) {
      const pts = []; for (let i = 0; i <= 8; i++) pts.push(V3(x + Math.sin(i / 8 * 1.2) * alto * 0.18, i / 8 * alto, z));
      g.add(new THREE.Mesh(new THREE.TubeGeometry(new THREE.CatmullRomCurve3(pts), 10, alto * 0.035, 5), tronco));
      const cima = pts[8];
      for (let k = 0; k < 7; k++) {
        const hoja = new THREE.Mesh(new THREE.ConeGeometry(alto * 0.09, alto * 0.55, 4), verde);
        hoja.position.copy(cima); hoja.rotation.set(0, k / 7 * Math.PI * 2, 1.9);
        hoja.translateY(alto * 0.26); g.add(hoja);
      }
    }
    function isla(x, z, r, alto, conFaro) {
      const g = new THREE.Group();
      const playa = new THREE.Mesh(new THREE.CylinderGeometry(r, r * 1.15, 4, 28), arena); playa.position.y = -1; g.add(playa);
      const monte = new THREE.Mesh(new THREE.IcosahedronGeometry(1, 2), verde);
      monte.scale.set(r * 0.75, alto, r * 0.6); monte.position.y = 0; g.add(monte);
      const pena = new THREE.Mesh(new THREE.DodecahedronGeometry(r * 0.22, 0), roca); pena.position.set(r * 0.6, 1, r * 0.4); g.add(pena);
      for (let k = 0; k < 5; k++) { const a = k / 5 * Math.PI * 2 + Math.random(); palmera(g, Math.cos(a) * r * 0.72, Math.sin(a) * r * 0.62, 9 + Math.random() * 5); }
      if (conFaro) {
        const fx = -r * 0.45, fz = r * 0.1, base = alto * 0.55;
        for (let k = 0; k < 6; k++) {
          const anillo = new THREE.Mesh(new THREE.CylinderGeometry(2.4 - k * 0.22, 2.6 - k * 0.22, 4, 16),
            new THREE.MeshStandardMaterial({ color: k % 2 ? 0xc8302a : 0xf4f1ea, roughness: 0.6 }));
          anillo.position.set(fx, base + 2 + k * 4, fz); g.add(anillo);
        }
        const lampara = new THREE.Mesh(new THREE.CylinderGeometry(1.3, 1.3, 2.4, 12),
          new THREE.MeshStandardMaterial({ color: 0xfff3c0, emissive: 0xffd36a, emissiveIntensity: 2.5 }));
        lampara.position.set(fx, base + 26, fz); g.add(lampara);
        const techo = new THREE.Mesh(new THREE.ConeGeometry(1.8, 2.2, 12), new THREE.MeshStandardMaterial({ color: 0x2a2a2a })); techo.position.set(fx, base + 28.3, fz); g.add(techo);
        const haz = new THREE.Mesh(new THREE.ConeGeometry(14, 160, 24, 1, true),
          new THREE.MeshBasicMaterial({ color: 0xfff1b0, transparent: true, opacity: 0.0, depthWrite: false, blending: THREE.AdditiveBlending, side: THREE.DoubleSide, fog: false }));
        haz.geometry.translate(0, -80, 0); haz.rotation.z = Math.PI / 2;
        const pivote = new THREE.Group(); pivote.position.set(fx, base + 26, fz); pivote.add(haz); g.add(pivote);
        faro.haz = pivote; faro.mat = haz.material;
      }
      estiloAnime(g, false); g.position.set(x, 0, z); escena.add(g);
    }
    isla(-520, -900, 70, 34, true);
    isla(620, -1300, 110, 48, false);
    isla(-1500, -1500, 160, 70, false);
  }

  // ───────── gaviotas: bandada que acompaña al barco ─────────
  const gaviotas = [];
  {
    const blanco = new THREE.MeshStandardMaterial({ color: 0xf6f6f2, roughness: .7 });
    const gris = new THREE.MeshStandardMaterial({ color: 0x8b939c, roughness: .8, side: THREE.DoubleSide });
    const negro = new THREE.MeshStandardMaterial({ color: 0x1d1d1d, roughness: .8, side: THREE.DoubleSide });
    const ala = new THREE.Shape(); ala.moveTo(0, 0); ala.lineTo(0.5, 0.15); ala.lineTo(1.9, 0.05); ala.lineTo(2.2, -0.2); ala.lineTo(0.6, -0.35); ala.lineTo(0, -0.3);
    const geoAla = new THREE.ShapeGeometry(ala); geoAla.rotateX(-Math.PI / 2);
    const punta = new THREE.Shape(); punta.moveTo(1.6, 0.06); punta.lineTo(2.2, -0.2); punta.lineTo(1.7, -0.25);
    const geoPunta = new THREE.ShapeGeometry(punta); geoPunta.rotateX(-Math.PI / 2); geoPunta.translate(0, 0.01, 0);
    for (let i = 0; i < 9; i++) {
      const g = new THREE.Group();
      const cuerpo = new THREE.Mesh(new THREE.SphereGeometry(0.28, 10, 8), blanco); cuerpo.scale.set(2.4, 0.9, 0.9); g.add(cuerpo);
      const pico = new THREE.Mesh(new THREE.ConeGeometry(0.06, 0.35, 6), new THREE.MeshStandardMaterial({ color: 0xf2b21b })); pico.rotation.z = -Math.PI / 2; pico.position.x = 0.82; g.add(pico);
      const izq = new THREE.Group(), der = new THREE.Group();
      for (const [lado, sg] of [[izq, 1], [der, -1]]) {
        const a1 = new THREE.Mesh(geoAla, gris), a2 = new THREE.Mesh(geoPunta, negro);
        a1.rotation.y = sg > 0 ? -Math.PI / 2 : Math.PI / 2; a2.rotation.copy(a1.rotation);
        if (sg < 0) { a1.scale.x = -1; a2.scale.x = -1; }
        lado.add(a1, a2); g.add(lado);
      }
      estiloAnime(g, true); g.scale.setScalar(1.2 + Math.random() * 0.5); escena.add(g);
      gaviotas.push({ g, izq, der, r: 22 + Math.random() * 26, h: 26 + Math.random() * 16, v: (0.18 + Math.random() * 0.14) * (Math.random() < .5 ? 1 : -1),
        f: Math.random() * 7, cx: Math.random() * 10 - 2, planea: Math.random() * 10 });
    }
  }
  function moverGaviota(o, t) {
    const a = t * o.v + o.f, x = o.cx + Math.cos(a) * o.r, z = Math.sin(a) * o.r * 0.7, y = o.h + Math.sin(t * 0.6 + o.f) * 3;
    o.g.position.set(x, y, z);
    o.g.rotation.set(Math.sin(a) * 0.25 * Math.sign(o.v), -a - Math.sign(o.v) * Math.PI / 2, 0);
    const ciclo = (t + o.planea) % 9, aleteo = ciclo < 4 ? Math.sin(t * 9 + o.f) * 0.65 : 0.12 + Math.sin(t * 2) * 0.05;
    o.izq.rotation.x = aleteo; o.der.rotation.x = -aleteo;
  }

  // ───────── peces, salpicaduras y espuma ─────────
  const texGota = lienzoTex(64, 64, (c, w) => {
    const g = c.createRadialGradient(w / 2, w / 2, 0, w / 2, w / 2, w / 2);
    g.addColorStop(0, 'rgba(255,255,255,1)'); g.addColorStop(.5, 'rgba(235,248,255,.8)'); g.addColorStop(1, 'rgba(255,255,255,0)');
    c.fillStyle = g; c.fillRect(0, 0, w, w);
  });
  const MAXG = 1400, gPos = new Float32Array(MAXG * 3), gVel = new Float32Array(MAXG * 3), gVida = new Float32Array(MAXG);
  const geoG = new THREE.BufferGeometry(); geoG.setAttribute('position', new THREE.BufferAttribute(gPos, 3));
  const gotas = new THREE.Points(geoG, new THREE.PointsMaterial({ map: texGota, size: 0.35, transparent: true, depthWrite: false, color: esNoche ? 0xaab4dd : 0xffffff }));
  gotas.frustumCulled = false; escena.add(gotas);
  let gSig = 0;
  function salpicar(p, n, fuerza) {
    for (let i = 0; i < n; i++) {
      const k = gSig = (gSig + 1) % MAXG, a = Math.random() * Math.PI * 2, r = Math.random() * fuerza;
      gPos.set([p.x + Math.cos(a) * 0.3, p.y, p.z + Math.sin(a) * 0.3], k * 3);
      gVel.set([Math.cos(a) * r * 1.4, (2 + Math.random() * 4) * fuerza, Math.sin(a) * r * 1.4], k * 3); gVida[k] = 1;
    }
  }
  function moverGotas(dt, t) {
    for (let k = 0; k < MAXG; k++) {
      if (gVida[k] <= 0) { gPos[k * 3 + 1] = -999; continue; }
      gVel[k * 3 + 1] -= 9.8 * dt;
      gPos[k * 3] += gVel[k * 3] * dt; gPos[k * 3 + 1] += gVel[k * 3 + 1] * dt; gPos[k * 3 + 2] += gVel[k * 3 + 2] * dt;
      if (gPos[k * 3 + 1] < alturaAgua(gPos[k * 3], gPos[k * 3 + 2], t) - 0.2) gVida[k] = 0;
      gVida[k] -= dt * 0.6;
    }
    geoG.attributes.position.needsUpdate = true;
  }
  const anillos = [];
  const matAnillo = new THREE.MeshBasicMaterial({ color: 0xffffff, transparent: true, opacity: 0.7, depthWrite: false, side: THREE.DoubleSide });
  function anillo(p) {
    const m = new THREE.Mesh(new THREE.RingGeometry(0.6, 0.85, 32), matAnillo.clone());
    m.rotation.x = -Math.PI / 2; m.position.copy(p); escena.add(m); anillos.push({ m, t: 0 });
  }
  // pez: cuerpo torneado + cola + aletas
  function crearPez(color, vientre) {
    const g = new THREE.Group();
    const perfil = []; for (let i = 0; i <= 16; i++) { const t = i / 16; perfil.push(new THREE.Vector2(Math.sin(Math.PI * t) * 0.38 * (1 - t * 0.35), (t - 0.5) * 2.2)); }
    const cuerpo = new THREE.Mesh(new THREE.LatheGeometry(perfil, 20), new THREE.MeshStandardMaterial({ color, metalness: 0.55, roughness: 0.3 }));
    cuerpo.rotation.z = Math.PI / 2; cuerpo.scale.set(1, 1, 0.62); g.add(cuerpo);
    const panza = new THREE.Mesh(new THREE.SphereGeometry(0.3, 14, 10), new THREE.MeshStandardMaterial({ color: vientre, metalness: .4, roughness: .35 }));
    panza.scale.set(2.4, 0.7, 0.75); panza.position.set(0.1, -0.12, 0); g.add(panza);
    const fin = new THREE.Shape(); fin.moveTo(0, 0); fin.lineTo(-0.7, 0.55); fin.lineTo(-0.55, 0); fin.lineTo(-0.7, -0.55); fin.lineTo(0, 0);
    const cola = new THREE.Mesh(new THREE.ShapeGeometry(fin), new THREE.MeshStandardMaterial({ color, side: THREE.DoubleSide, metalness: .4, roughness: .4 }));
    cola.position.x = -1.05; g.add(cola);
    const dorsal = new THREE.Mesh(new THREE.ShapeGeometry(new THREE.Shape([V3(0, 0, 0), V3(-0.5, 0.4, 0), V3(-0.6, 0, 0)].map(v => new THREE.Vector2(v.x, v.y)))),
      cola.material); dorsal.position.set(0.25, 0.3, 0); g.add(dorsal);
    for (const z of [0.22, -0.22]) { const ojo = new THREE.Mesh(new THREE.SphereGeometry(0.07, 8, 6), M.hierro); ojo.position.set(0.82, 0.07, z); g.add(ojo); }
    g.traverse(o => { if (o.isMesh) o.castShadow = true; });
    estiloAnime(g, true);
    return { g, cola };
  }
  const COLORES = [[0xff8a2a, 0xfff1df], [0x3b8fe0, 0xe8f4ff], [0xc0c8d0, 0xffffff], [0xffc23a, 0xfff6d8], [0x2bb58f, 0xe6fff6]];
  const peces = [];
  function saltarPez() {
    const n = Math.random() < 0.3 ? 3 : Math.random() < 0.5 ? 2 : 1;
    const lado = Math.random() < 0.5 ? -1 : 1;
    const x0 = lado < 0 ? -10 + Math.random() * 6 : 30 + Math.random() * 6, z0 = lado < 0 ? 18 + Math.random() * 10 : 8 + Math.random() * 10;
    const dir = Math.random() < 0.5 ? 1 : -1;
    for (let i = 0; i < n; i++) {
      const [c, v] = COLORES[Math.floor(Math.random() * COLORES.length)], p = crearPez(c, v);
      const s = 0.8 + Math.random() * 0.5; p.g.scale.setScalar(s); escena.add(p.g);
      peces.push({ ...p, x0: x0 - i * dir * 1.6, z0: z0 + i * 0.8, d: (6 + Math.random() * 5) * dir, h: 2.4 + Math.random() * 2.6,
        T: 1.0 + Math.random() * 0.4, t: -i * 0.18, dir, entro: false });
    }
  }

  // ───────── delfines que acompañan al barco ─────────
  function crearDelfin() {
    const g = new THREE.Group();
    const piel = new THREE.MeshStandardMaterial({ color: 0x5f7888, metalness: 0.15, roughness: 0.35 });
    const panza = new THREE.MeshStandardMaterial({ color: 0xd9e2e8, roughness: 0.4 });
    const perfil = []; for (let i = 0; i <= 20; i++) { const t = i / 20; perfil.push(new THREE.Vector2(Math.pow(Math.sin(Math.PI * Math.pow(t, 0.8)), 0.9) * 0.55 * (1 - t * 0.55), (t - 0.5) * 4.2)); }
    const cuerpo = new THREE.Mesh(new THREE.LatheGeometry(perfil, 22), piel); cuerpo.rotation.z = -Math.PI / 2; cuerpo.scale.set(1, 1, 0.85); g.add(cuerpo);
    const vientre = new THREE.Mesh(new THREE.SphereGeometry(0.45, 16, 10), panza); vientre.scale.set(3.2, 0.55, 0.8); vientre.position.set(0.1, -0.22, 0); g.add(vientre);
    const hocico = new THREE.Mesh(new THREE.CylinderGeometry(0.1, 0.16, 0.6, 10), piel); hocico.rotation.z = -Math.PI / 2; hocico.position.x = 2.2; g.add(hocico);
    const aleta = new THREE.Shape(); aleta.moveTo(0, 0); aleta.quadraticCurveTo(-0.2, 0.7, -0.75, 0.85); aleta.quadraticCurveTo(-0.55, 0.3, -0.9, 0); aleta.lineTo(0, 0);
    const dors = new THREE.Mesh(new THREE.ExtrudeGeometry(aleta, { depth: 0.06, bevelEnabled: false }), piel); dors.position.set(0.3, 0.42, -0.03); g.add(dors);
    const cola = new THREE.Group(); cola.position.x = -2.1; g.add(cola);
    const forma = new THREE.Shape(); forma.moveTo(0, 0); forma.quadraticCurveTo(-0.3, 0.6, -0.75, 0.8); forma.quadraticCurveTo(-0.45, 0.1, -0.55, 0); forma.quadraticCurveTo(-0.45, -0.1, -0.75, -0.8); forma.quadraticCurveTo(-0.3, -0.6, 0, 0);
    const fl = new THREE.Mesh(new THREE.ShapeGeometry(forma), new THREE.MeshStandardMaterial({ color: 0x5f7888, side: THREE.DoubleSide, roughness: .4 }));
    fl.rotation.x = Math.PI / 2; cola.add(fl);
    for (const z of [0.3, -0.3]) { const o = new THREE.Mesh(new THREE.SphereGeometry(0.06, 8, 6), M.hierro); o.position.set(1.75, 0.12, z); g.add(o); }
    g.traverse(o => { if (o.isMesh) o.castShadow = true; });
    estiloAnime(g, true);
    escena.add(g); g.visible = false;
    return { g, cola };
  }
  const delfines = [0, 1, 2].map(crearDelfin);
  let proxDelfin = 6, saltosDelfin = [];
  function manadaDelfines() {
    const z = 13 + Math.random() * 6, x0 = -6 + Math.random() * 10;
    delfines.forEach((d, i) => {
      const veces = 2 + Math.floor(Math.random() * 2);
      for (let v = 0; v < veces; v++) saltosDelfin.push({ d, t: -(i * 0.45 + v * 1.9), T: 1.35, x0: x0 + i * 3.2 + v * 9, z: z + i * 2.2, h: 2.6 + Math.random() * 1.2, dx: 7.5 });
    });
  }

  // ───────── estela: espuma que queda atrás y destellos del sol en el agua ─────────
  const MAXE = 900, ePos = new Float32Array(MAXE * 3), eVida = new Float32Array(MAXE);
  const geoE = new THREE.BufferGeometry(); geoE.setAttribute('position', new THREE.BufferAttribute(ePos, 3));
  const estela = new THREE.Points(geoE, new THREE.PointsMaterial({ map: texGota, size: 0.9, transparent: true, depthWrite: false, opacity: 0.75, color: 0xffffff }));
  estela.frustumCulled = false; escena.add(estela);
  let eSig = 0;
  function sembrarEstela(x, z) { const k = eSig = (eSig + 1) % MAXE; ePos.set([x, 0, z], k * 3); eVida[k] = 1; }
  function moverEstela(dt, t) {
    for (let k = 0; k < MAXE; k++) {
      if (eVida[k] <= 0) { ePos[k * 3 + 1] = -999; continue; }
      eVida[k] -= dt * 0.16; ePos[k * 3] -= VEL * dt; ePos[k * 3 + 2] += (ePos[k * 3 + 2] > 0 ? 1 : -1) * dt * 0.5;
      ePos[k * 3 + 1] = alturaAgua(ePos[k * 3], ePos[k * 3 + 2], t) + 0.08;
    }
    geoE.attributes.position.needsUpdate = true;
  }
  const NB = 260, bPos = new Float32Array(NB * 3), bFase = new Float32Array(NB);
  const geoB = new THREE.BufferGeometry(); geoB.setAttribute('position', new THREE.BufferAttribute(bPos, 3));
  const matBrillo = new THREE.PointsMaterial({ map: texGota, size: 2.2, transparent: true, depthWrite: false, blending: THREE.AdditiveBlending, color: 0xfff3d0 });
  const brillos = new THREE.Points(geoB, matBrillo); brillos.frustumCulled = false; escena.add(brillos);
  for (let i = 0; i < NB; i++) bFase[i] = Math.random() * 10;
  function moverBrillos(t) {
    // destellos sobre el camino de luz que deja el sol en el mar
    const sx = dirSol.x, sz = dirSol.z, n = Math.hypot(sx, sz) || 1;
    for (let i = 0; i < NB; i++) {
      const d = 60 + ((bFase[i] * 97.3) % 900), lat = Math.sin(bFase[i] * 13.1) * (8 + d * 0.06);
      const x = sx / n * d - sz / n * lat, z = sz / n * d + sx / n * lat;
      const brilla = Math.max(0, Math.sin(t * (3 + bFase[i] % 3) + bFase[i] * 7));
      bPos.set([x, brilla > 0.75 ? alturaAgua(x, z, t) + 0.2 : -999, z], i * 3);
    }
    geoB.attributes.position.needsUpdate = true;
    matBrillo.opacity = (1 - nocheF) * THREE.MathUtils.smoothstep(elevSol, 0, 6);
  }

  // ───────── cámara y tamaño ─────────
  const objetivo = V3(3.5, 8.5, 0);
  function ajustar() {
    const w = innerWidth, h = innerHeight;
    renderer.setSize(w, h, false); camara.aspect = w / h;
    const lejos = Math.max(60, 58 / Math.min(1, camara.aspect / 1.55));
    camara.position.set(lejos * 0.5, 6.5, lejos * 0.86);
    camara.lookAt(objetivo); camara.updateProjectionMatrix();
  }
  addEventListener('resize', ajustar); ajustar();

  // ───────── placa (buscador) pegada al casco ─────────
  const placa = document.getElementById('placa');
  const yPlaca = 1.55, sP = sF(0), zP = semimanga(sP) * forma((yPlaca - fondo(sP)) / (borda(sP) - fondo(sP))) + 0.06;
  const pA = V3(-6.2, yPlaca, zP), pB = V3(6.2, yPlaca, zP), tmp = V3(0, 0, 0), tmp2 = V3(0, 0, 0);
  function aPantalla(v, out) { out.copy(v); barco.localToWorld(out); out.project(camara); return [(out.x + 1) / 2 * innerWidth, (1 - out.y) / 2 * innerHeight]; }
  function moverPlaca() {
    const [x1, y1] = aPantalla(pA, tmp), [x2, y2] = aPantalla(pB, tmp2);
    const ancho = Math.hypot(x2 - x1, y2 - y1), ang = Math.atan2(y2 - y1, x2 - x1);
    placa.style.width = Math.max(300, ancho) + 'px'; placa.style.fontSize = Math.max(12, Math.max(300, ancho) / 30) + 'px';
    placa.style.transform = `translate(${((x1 + x2) / 2).toFixed(1)}px,${((y1 + y2) / 2).toFixed(1)}px) translate(-50%,-50%) rotate(${ang.toFixed(4)}rad)`;
  }

  // ───────── ahorro: una pestaña de inicio escondida suelta su escena 3D ─────────
  // (el motor solo permite unas 16 escenas 3D a la vez; así nunca se llenan)
  let liberado = false;
  function liberar() {
    if (liberado) return; liberado = true;
    try { renderer.forceContextLoss(); renderer.dispose(); } catch (e) {}
  }
  document.addEventListener('visibilitychange', () => {
    if (document.hidden) setTimeout(() => { if (document.hidden) liberar(); }, 20000);
    else if (liberado) location.reload();
  });
  if (document.hidden) setTimeout(() => { if (document.hidden) liberar(); }, 20000);  // abierta ya escondida
  lienzo.addEventListener('webglcontextlost', e => {
    e.preventDefault();
    if (liberado) return;
    liberado = true;
    let n = 0; try { n = +sessionStorage.getItem('perdidas3d') || 0; sessionStorage.setItem('perdidas3d', n + 1); } catch (x) {}
    if (document.hidden) return;              // al volver a la pestaña se recarga
    if (n >= 2) alFallar(); else location.reload();  // si se pierde seguido, usa la versión 2D
  });

  // ───────── bucle ─────────
  const reloj = new THREE.Timer();
  let relojHora = 0;
  let t = 0, prox = 2.5, roll = 0, pitch = 0, alto = 0, espuma = 0, lentos = 0, medido = 0, cuadros = 0;
  const bP = V3(), bS = V3();
  function cuadro() {
    if (liberado) return;
    reloj.update(); const dt = Math.min(0.05, reloj.getDelta()); t += dt;
    // mientras escribes, el mar se calma
    const meta = quieto ? 0.15 : (alEscribir() ? 0.3 : 1);
    uAmp.value += (meta - uAmp.value) * Math.min(1, dt * 2);
    uTiempo.value = t; uAvance.value = VEL * t;
    // flotacion: el barco sigue a las olas
    const L = 15, B = 3.6;
    const hp = alturaAgua(L, 0, t), hs = alturaAgua(-L, 0, t), hb = alturaAgua(0, B, t), he = alturaAgua(0, -B, t), hc = alturaAgua(0, 0, t);
    const altoM = (hp + hs + hb + he + hc * 2) / 6, pitchM = Math.atan2(hp - hs, 2 * L), rollM = Math.atan2(hb - he, 2 * B) * 0.6;
    const k = Math.min(1, dt * 2.4);
    alto += (altoM - alto) * k; pitch += (pitchM - pitch) * k; roll += (rollM - roll) * k;
    barco.position.y = alto - 0.15; barco.rotation.set(roll, 0, pitch);
    const viento = 0.5 + 0.35 * Math.sin(t * 0.6) + 0.15 * Math.sin(t * 1.7);
    moverVelas(t, viento); moverFoque(t, viento); moverBandera(t);
    for (const f of faroles) f.intensity = f.userData.base * (0.88 + 0.08 * Math.sin(t * 9 + f.userData.base) + 0.06 * Math.random());
    for (const n of nubes) { n.position.x -= dt * 2.5; if (n.position.x < -3200) n.position.x = 3200; }
    for (const g of gaviotas) moverGaviota(g, t);
    // espuma en la proa
    espuma -= dt;
    if (espuma < 0 && !quieto) {
      espuma = 0.12;
      bP.set(LX1 - 1.5, 0.2, semimanga(0.95) + 0.4); barco.localToWorld(bP);
      bS.set(LX1 - 1.5, 0.2, -semimanga(0.95) - 0.4); barco.localToWorld(bS);
      const f = 0.35 + Math.max(0, -(hp - alturaAgua(L, 0, t - 0.15))) * 0.9 * uAmp.value;
      salpicar(bP, 4, f); salpicar(bS, 2, f);
    }
    // peces
    if (!quieto && t > prox) { prox = t + 3.5 + Math.random() * 5; saltarPez(); }
    for (let i = peces.length - 1; i >= 0; i--) {
      const p = peces[i]; p.t += dt; const uu = p.t / p.T;
      if (uu < 0) { p.g.visible = false; continue; } p.g.visible = true;
      const x = p.x0 + p.d * uu, z = p.z0, base = alturaAgua(x, z, t), y = base + 4 * p.h * uu * (1 - uu) - 0.2;
      p.g.position.set(x, y, z);
      p.g.rotation.set(0, p.dir > 0 ? 0 : Math.PI, Math.atan2(4 * p.h * (1 - 2 * uu) / p.T, Math.abs(p.d) / p.T));
      p.cola.rotation.y = Math.sin(t * 22) * 0.5;
      if (!p.salio) { p.salio = true; salpicar(V3(x, base, z), 40, 1.1); anillo(V3(x, base + 0.05, z)); }
      if (uu >= 1) { salpicar(V3(x, base, z), 55, 1.0); anillo(V3(x, base + 0.05, z)); escena.remove(p.g); peces.splice(i, 1); }
    }
    for (let i = anillos.length - 1; i >= 0; i--) {
      const a = anillos[i]; a.t += dt; a.m.scale.setScalar(1 + a.t * 5); a.m.material.opacity = Math.max(0, 0.7 - a.t * 0.6);
      a.m.position.y = alturaAgua(a.m.position.x, a.m.position.z, t) + 0.05;
      if (a.t > 1.2) { escena.remove(a.m); a.m.geometry.dispose(); anillos.splice(i, 1); }
    }
    moverGotas(dt, t);
    // delfines
    if (!quieto && t > proxDelfin) { proxDelfin = t + 14 + Math.random() * 12; manadaDelfines(); }
    for (const d of delfines) d.g.visible = false;
    for (let i = saltosDelfin.length - 1; i >= 0; i--) {
      const s2 = saltosDelfin[i]; s2.t += dt; const uu = s2.t / s2.T;
      if (uu < 0) continue;
      if (uu >= 1) { const x = s2.x0 + s2.dx; salpicar(V3(x, alturaAgua(x, s2.z, t), s2.z), 45, 1.0); anillo(V3(x, alturaAgua(x, s2.z, t) + 0.05, s2.z)); saltosDelfin.splice(i, 1); continue; }
      const x = s2.x0 + s2.dx * uu, base = alturaAgua(x, s2.z, t), y = base + 4 * s2.h * uu * (1 - uu) - 0.6;
      s2.d.g.visible = true; s2.d.g.position.set(x, y, s2.z);
      s2.d.g.rotation.set(0, 0, Math.atan2(4 * s2.h * (1 - 2 * uu), s2.dx) * 0.9);
      s2.d.cola.rotation.z = Math.sin(t * 14) * 0.35;
      if (!s2.salio) { s2.salio = true; salpicar(V3(x, base, s2.z), 30, 0.9); }
    }
    // estela y destellos
    if (!quieto) for (let k = 0; k < 3; k++) {
      sembrarEstela(LX0 + barco.position.x - Math.random() * 2, (Math.random() - 0.5) * 6);
      const s3 = 0.55 + Math.random() * 0.4, xx = LX0 + (LX1 - LX0) * s3; sembrarEstela(xx, (semimanga(s3) + 0.6) * (Math.random() < .5 ? 1 : -1));
    }
    moverEstela(dt, t); moverBrillos(t);
    for (const a of anillos) a.m.position.x -= VEL * dt;
    // faro: haz giratorio de noche
    if (faro.haz) { faro.haz.rotation.y = t * 0.8; faro.mat.opacity = 0.16 * nocheF; }
    // la hora avanza: el cielo cambia solo (cada minuto)
    if (!noche && hora == null && (relojHora += dt) > 60) {
      relojHora = 0; const d = new Date(), e = elevacionSol(d.getHours() + d.getMinutes() / 60);
      if (Math.abs(e - elevSol) > 0.3) { nocheF = aplicarHora(e); teñirNubes(); matMar.color.setRGB(...pal.mar).multiplyScalar(1.25); }
    }
    // camara: leve respiracion
    camara.position.y = 6.5 + Math.sin(t * 0.35) * 0.4; camara.lookAt(objetivo);
    if (!quieto) camara.position.x += Math.sin(t * 0.21) * 0.004;
    renderer.render(escena, camara);
    moverPlaca();
    // calidad automatica: si va lento, baja resolucion y sombras
    cuadros++; medido += dt;
    if (medido > 2) {
      const fps = cuadros / medido; cuadros = 0; medido = 0;
      if (fps < 32 && calidad > 0.7) { lentos++; if (lentos >= 2) { calidad = Math.max(0.7, calidad - 0.3); renderer.setPixelRatio(calidad); ajustar(); lentos = 0;
        if (calidad <= 1) { renderer.shadowMap.enabled = false; } } }
    }
    requestAnimationFrame(cuadro);
  }
  requestAnimationFrame(cuadro);
}
