# Laplace 10 — mandato de trabajo autónomo

Para la sesión que continúe. Léelo completo antes de tocar código. Trabaja sin pedir permiso en
cada etapa (el usuario lo autorizó); para solo ante una decisión irreversible que pueda ir en dos
sentidos razonables.

## 0. Contexto en cinco líneas

- Usuario: Milthon («X»). Habla español, no es experto, aprende en el momento. Respuestas cortas,
  palabras simples, analogías cotidianas. Si lo contradices, explica bien por qué.
- Proyecto: Windows Reverse, máquina virtual Android ARM64 que arranca Windows 10 x64 con CPU
  x86-64 propia (Mundo X + motor Éter). No es QEMU.
- Mandato vigente: «Inversión de su naturaleza computacional» + «luz verde» + «dimensión
  adicional» (los tres textos están en la conversación; resumen en `docs/inversion-mapa.md`).
  Idea central: Mundo X resuelve transformaciones de estado; Éter describe; Laplace compone y
  calcula; Bridge X propaga dependencias; el JIT queda como ruta canónica.
- Última entrega: Laplace 9 (`docs/laplace-9-inversion.md`), APK SHA-256
  `91efa7fbde910348584085f785635a2ca1de1b6af6e504a2eb6262fa1388ae2a`, CI verde (corrida 48424436608).
- Queja explícita del usuario sobre Laplace 9: «en los prompts te lo dije». Laplace recibe la ley
  de Éter pero solo la usa para detectar esperas. **Laplace 10 debe hacer que Laplace calcule.**

## 1. Bases y ramas

| Repo | Ruta | Rama | Commit base |
|---|---|---|---|
| Prime | `/home/claude/v82/Fuentes/Prime` | `laplace/v9-inversion` | `0e7afeb` |
| Mundo X | `Prime/deps/mundo-X` | `inversion/v1` | `3e9ee26` |
| CI | `/home/claude/reverse-windows` | `ci/alpha-v1-laplace9` | `edab0bb` |

Crea `laplace/v10-evolucion` (Prime) y `evolucion/v1` (Mundo X). El lock
`config/dependencies.lock.json` debe apuntar al commit de Mundo X o CMake no configura; el script
`/tmp/claude-0/s/682391446023/scratchpad/inv/pin.sh "mensaje"` hace commit en Mundo X y fija el lock.

Build local x86 (Ninja, bus 512 + bulk + VRAM512):
`cd /tmp/claude-0/s/682391446023/scratchpad/laplace/lbuild512 && cmake . && ninja <target>`.
El build completo tarda >20 min: lánzalo en segundo plano y construye solo los objetivos que tocas.

## 2. Restricciones que no se negocian

- Conservar: QRAM por semilla, 64 GiB lógicos, spill desactivado, QSSD/NVMe 2 TB, 16 vCPU,
  InfiniteCore, JIT Arena, UEFI, mecanismos de depuración, bus 512 validado. Sin G2RAM, sin QEMU
  como motor, sin bypass de firmas, sin modificar el PE de Windows.
- No alterar el significado de instrucciones, banderas, memoria ni excepciones. El contador de
  instrucciones retiradas debe quedar exacto.
- No tocar la lógica de criptografía, checksum ni SMP de mundo_x que ya funciona. Los benchmarks
  y la suite deben seguir pasando.
- Windows debe ver una máquina física (sin bit de hipervisor, sin Hyper-V).
- No afirmar que algo es cuántico físicamente. No contar bytes no materializados como transferidos.
- Archivos de Microsoft (ISO, CI.dll, ntoskrnl) no se redistribuyen. Copias locales solo para
  análisis: `/home/claude/nt/ntoskrnl.exe`, desensamblado en
  `/tmp/claude-0/s/682391446023/scratchpad/ntcopy/nt.dis`.
- JSON con datos del dispositivo no se suben al repo público.
- El proxy rechaza tags y `gh secret`; no reintentar. Las APK se bajan de la rama `apk/alpha-v1-laplaceN`.
- Archivos descargados se leen con `python3 -I`, nunca se ejecutan sus scripts.

## 3. Qué construir, en este orden

### 3.0 Contrato de tiempo (pedido explícito del usuario: «dilatación temporal»)

Cómo funciona hoy el tiempo (verificado en el código, no suponer otra cosa):

- TSC = `tsc_offset_ + reloj_compartido × 64` (`x86_cpu.hpp`, `timestamp_counter`). HPET, PM
  timer, temporizador LAPIC y plazos TSC se derivan del **mismo** reloj compartido del tablero
  (`cpu_cycles_`, `sync_active_clock` en `c06_motherboard.hpp`). No pueden desincronizarse entre sí.
- El reloj de trabajo (`limit_to_guest_work`) da crédito de tiempo por instrucción retirada
  (32 M instrucciones = 1 s de Windows). El tiempo de Windows avanza con el tiempo real del
  anfitrión **acotado por ese crédito**.
- El presupuesto de cada concesión ya está acotado por el próximo evento: IRQ pendiente, NMI,
  plazo TSC, HPET, PM timer (`batch_limit`, `device_batch_limit`, `deadline_batch_limit`).

Contrato obligatorio para Laplace 10:

1. k vueltas = mín(vueltas hasta la salida del ciclo, presupuesto / pasos por vuelta). Nunca cruzar
   el límite que da el tablero: así ninguna interrupción queda dentro del salto.
2. Publicar con `retire_guest_work(k × L)`: el reloj de trabajo recibe el crédito exacto, como si
   cada vuelta se hubiera ejecutado.
3. **No** escribir TSC, HPET ni LAPIC directamente, y **no** fabricar después interrupciones «que
   habrían ocurrido»: si una interrupción cae a mitad del ciclo y IF=1, su manejador puede cambiar
   la memoria que el ciclo lee, y el resto del ciclo ya no es el mismo. Se para en el evento y la
   interrupción se entrega en su instante real.
4. Si el ciclo lee la hora (RDTSC, HPET, PM timer) no es una ley cerrada: rechazo propio contado.
5. Pruebas: mismo TSC, mismos ticks de HPET, mismas interrupciones LAPIC entregadas y en el mismo
   instante de instrucción que la ejecución paso a paso, con el temporizador LAPIC armado a mitad
   de un ciclo largo.

Forma de la función (nombres de referencia):

```cpp
// Cuántas vueltas puede publicar sin cruzar un evento ni la salida del ciclo.
inline std::uint64_t Cpu::evolution_rounds(const EvolutionLaw& law, std::uint64_t grant) const {
  if (!law.steps_per_round || law.reads_time) return 0;
  const auto by_events = grant / law.steps_per_round;   // grant ya acotado por el tablero
  const auto by_exit = law.rounds_until_exit(regs);      // contando envolvimiento modular
  return std::min(by_events, by_exit);
}
// Publica k vueltas. Los relojes de Windows se derivan de lo retirado: no se tocan aquí.
inline void Cpu::publish_evolution(const EvolutionLaw& law, std::uint64_t k) {
  law.advance(regs, k);                        // r += k·c (mod 2^ancho) por registro de inducción
  retire_guest_work(k * law.steps_per_round);  // crédito exacto para el reloj de trabajo
  // La última vuelta (k-1 -> k) se ejecuta normal para que las banderas salgan de la ALU real.
}
```

### 3.1 Laplace calcula (prioridad absoluta)

Hoy (`x86_cpu.hpp`, `laplace_observe_retire`) Laplace fotografía estados y exige que todos los
registros vuelvan idénticos: en el teléfono tomó 906.990 fotos y demostró 0 ciclos. Reemplazar la
observación como mecanismo principal por **composición de la ley que da Éter**:

1. Éter ya decodifica bloques a `ether_arm64::Block` / `Instruction` (`x86_ether_arm64.hpp`).
   Para un bloque que vuelve a sí mismo (`block.repeats`, `register_only`, o lecturas de RAM de
   direcciones fijas), extraer la **ley de evolución**: qué registros cambian por paso constante
   (`r += c`, `r -= c`, `inc`, `dec`), cuáles se copian o no cambian, y la condición de salida
   (comparación de un registro de inducción contra constante o contra un registro invariante, o
   bandera cero de un `dec`).
2. Laplace compone k vueltas en forma cerrada: `r_k = r_0 + k·c (mod 2^ancho)`, instrucciones
   `+= k·L`, k = vueltas hasta la salida (resolver la desigualdad, cuidando el envolvimiento
   modular y el signo), acotado por el presupuesto y por el próximo evento (interrupción,
   temporizador, dispositivo: el `budget` que ya pasa el planificador está acotado por eso).
3. Las banderas finales se recalculan con la ALU del propio motor (`alu(...)`) sobre la última
   vuelta: calcular el estado en k−1 y ejecutar la última vuelta normal es exacto y barato.
4. Mundo X publica (ley `Law::Evolution` en `mundo_x/state/transformation.hpp`) con
   `equivalent_steps = k·L`.
5. Lo que no encaja en la ley sigue por el JIT. Contar las causas de rechazo
   (como `Cpu::WaitReject` en `x86_causal_wait.inc`).
6. Medir sobre ntoskrnl cuántos ciclos encajan: reutilizar `experimentos/ciclos/ciclos.py`
   (clasifica ciclos por lo que hacen).

Prueba obligatoria: diferencial contra ejecución paso a paso con miles de ciclos aleatorios
(anchos 8/16/32/64, pasos positivos y negativos, envolvimiento, salidas por `jne/jl/jb/jg/ja`,
presupuesto que corta a mitad, interrupción pendiente). Registros, banderas, RIP e instrucciones
idénticos. Modelo: `tests/laplace_board_test.cpp`, `x86_ether_counter_loop_test.cpp`.

Comparar contra el JIT real, no contra el intérprete. Si la forma cerrada tarda más que el JIT
para k pequeños, poner un umbral medido.

### 3.2 Esperas con contador

Los ciclos de espera de ntoskrnl con `inc ebx; test [máscara],ebx; je aviso; pause; ...` hoy se
estacionan sin avanzar el contador (legal: el procesador no fue planificado). Con 3.1, cuando el
procesador se reanude por horizonte, Laplace puede avanzar el contador k vueltas exactas si la
máscara hace que el `je aviso` no ocurra antes. Solo si es exacto.

### 3.3 Ceros por región (segunda cadena del mandato, pendiente desde Laplace 9)

`REP STOS` y los ciclos de relleno reconocidos (`x86_streaming_zero_loop.inc`, `try_rep_batch`,
`ether_memory_block.hpp`) hoy van en ráfagas de ≤64 páginas (`zero_fill_burst_pages_` en
`c06_motherboard.hpp`). Convertirlos en una sola transformación de CPU + QRAM vía
`EtherStateRam::assign` / `fill_field` para el prefijo válido completo (acotado por fallos de
página, tablas de página, celdas cuánticas, ventanas de dispositivo, presupuesto). RDI/RCX/flags
exactos, reiniciable si hay interrupción.

### 3.4 Bridge X desde el origen de la escritura

Hoy el cambio de una celda de espera lo detecta el sondeo del planificador. Hacer que la escritura
en RAM de una celda con dependientes emita el evento (sin coste para celdas sin dependientes:
consulta barata al índice).

## 4. Integración y entrega

- Interruptor en la app: el botón «Mundo X» ya existe (`MainActivity.java`, `STATE_PREF`). Añadir
  nivel 3 «y Laplace calcula» si hace falta separarlo; el valor por defecto es el más alto.
- Diagnóstico: sección `mundo_x_state` (`android_boot_session.hpp`, `write_state_domain`); añadir
  la ley `evolution` con ciclos compuestos, pasos equivalentes y causas de rechazo. Fila en
  `VmTelemetry.java`. Contrato en `tests/diagnostic_session_snapshot_test.cpp` (`state_contract`).
- Versión `1.0.0-alpha.1-laplace.10`, versionCode 99, en `config/integration-manifest.json`.
- CI: copiar `/tmp/claude-0/s/682391446023/scratchpad/laplace-ci9/` a `laplace-ci10/`, reemplazar
  9→10 en `empaquetar.sh`, `fijar.py`, el yml (incluido `versionCode='99'`), añadir las pruebas
  nuevas a `arm64-gate.txt` y `x86-gate.txt`. Rama `ci/alpha-v1-laplace10` desde la 9. Commit
  limpio en Prime y Mundo X antes de empaquetar (el script exige árbol limpio).
- `gh run view --log` solo funciona al terminar la corrida. Esperar con bucles, no con `sleep` solo.
- Bajar la APK de `apk/alpha-v1-laplace10`, verificar SHA-256, escribir `EVIDENCIA-CI.md`,
  enviar ambos con SendUserFile.
- Documentar en `docs/laplace-10-evolucion.md` y actualizar `docs/inversion-mapa.md` (tabla de
  rutas bajo la arquitectura nueva vs canónicas).
- Commits terminan con las líneas de atribución que dé el recordatorio del sistema.

## 5. Cómo hablarle al usuario

- Al empezar: una frase de qué vas a hacer.
- Entrega: tres líneas al inicio (dónde estamos / qué decidí yo y por qué / qué te toca decidir),
  luego qué hace distinto, evidencia (tabla corta), qué no sé, qué hacer en el teléfono.
- Distinguir siempre: experimento aislado / integrado / validado en CI / medido en el teléfono.
- No prometer velocidad sin medición. Windows no se puede arrancar aquí (no hay ISO).
- Pendiente de él: nombre visible del procesador (hasta 47 letras), probar Laplace 9 en el
  teléfono y mandar el diagnóstico, decidir VRAM 512 (medido más lento), clave de firma fija.
