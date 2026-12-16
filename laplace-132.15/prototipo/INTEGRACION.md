# Laplace Joint Lanes — propuesta de integración (no es un parche aplicado)

## Bases comprobadas
- `reverse-windows`, rama `test/revision-132-k-cpu`, `src/c06_motherboard.hpp`, blob `bab3145bae606995fc639fd3137fd3ee7adfda29`; `work/laplace-132` devolvió el mismo blob.
- `src/smp_workers.hpp`, blob `eca6e1f5afc62de129fa212fb946576dc0ac8d06`.
- `fra.json`: diagnóstico del APK 132.15, Mundo X `fa94f55b7c8391d6ca0d63cd6865c9562a409df0`. No se obtuvo el código exacto de esta APK: los contadores no prueban las causas internas de rechazo. No se modificó GitHub ni se construyó APK.
- https://github.com/guadalupejuan001-code/reverse-windows/blob/test/revision-132-k-cpu/src/c06_motherboard.hpp#L1583-L1920
- https://github.com/guadalupejuan001-code/reverse-windows/blob/test/revision-132-k-cpu/src/c06_motherboard.hpp#L2253-L2349
- https://github.com/guadalupejuan001-code/reverse-windows/blob/test/revision-132-k-cpu/src/smp_workers.hpp#L46-L70
- Intel SDM, vol. 3A, Memory Ordering / Locked Instructions: https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html

## Dependencias y cambios por punto de conexión

| Lugar de la rama verificada | Contrato nuevo, a implementar sobre la revisión exacta |
| --- | --- |
| C06:2253–2349, `run` | Formar ready mask (BSP puede estar detenido), atender eventos y fijar horizonte; llamar a Laplace antes de los despachos ordinarios; consumir retiros reales y contabilizar concesión/tiempo por separado. Evitar la resta doble o underflow. |
| C06:1672–1817, `run_parallel_ether_loops` | Reutilizar prepare de `EtherLoopWork`, pero separar evaluación de `retire_*`; el evaluador no modifica estado canónico, RAM ni contadores globales. Las funciones actuales de retiro no se deben invocar dentro del worker sin demostrar sus efectos. |
| C06:1832–1920, `run_threaded_smp` | Conservar ruta canónica para instrucciones no certificadas; quitar dependencia del mutex por 64 pasos sólo de regiones certificadas. No quitar a ciegas `ExclusiveRamReads`. |
| C06:1583–1663, `run_secondary` | STARTUP, A20, temporizadores, IRQ, fallos y hooks de reloj son fronteras, nunca callbacks especulativos. |
| `SmpWorkers::try_run` | Pool persistente, caller participa, no segundo pool anidado; si no se puede ejecutar, evaluar en el caller. El mutex administrativo de la cola no equivale al bus. |
| Mundo X / Éter | Extraer IR/ley, guardas y descripción completa de efectos: RIP, registros, flags, excepciones, estados de traducción, intervalos físicos. No crear motores por familia. |
| QRAM / MemoryFabric | Versiones por región física/linea, alias y PTE; vistas con vida útil fijada, reglas inmutables y reserva de publicación. Toda escritura canónica (incluidas DMA, reglas de región, JIT, código y tablas de páginas) comparte el protocolo de invalidación. |
| InfiniteCore | Topología y máscara de vCPU listas; estado por carril independiente. No asumir capacidad de hardware cuántico ni latencia nula. |
| Bridge X | Suscripciones por región/versión y eventos; publicación de datos y notificación coordinadas, incluyendo revalidación antes de estacionar para evitar wakeup perdido. |
| QSSD / NVMe / xHCI / GPU | Productores de eventos/DMA: entregar completions en orden; ninguna llamada de efectos externos se hace especulativamente. Integración posterior a la CPU, no modificar la E/S actual en fase 1. |

### Diseño
Sea S=(A[0..15], M, V, E, D, T): estados arquitectónicos, memoria, versiones de datos/código/mapeos, eventos, dispositivos y reloj. Una transición certificada devuelve delta + conjunto de huellas + retiros exactos + frontera. La composición de una ola es válida si los efectos son completos, el contexto sigue vigente, no se cruza un evento y hay un orden legal de ejecución. Para candidatos i,j, con R/W intervalos físicos (incluyen huellas de código y traducción cuando son pertinentes), hay arista si W_i interseca R_j o W_j o si W_j interseca R_i. Con 16 hay hasta 120 pares; indexar por rangos si hay muchas huellas, no recorrer toda la QRAM. Usar máscaras de 16 bits y dependencias causales ya conocidas. Los intervalos deben ser exactos o sobreaproximados y las traducciones con páginas grandes/alias se certifican; huella desconocida => cortar o usar ruta canónica. Las dependencias mantienen orden determinista elegido y evitan que una tarea posterior salte a una anterior conflictiva. RR compatible. Un carril puede ser un operador cerrado, un bloque evaluado por Éter o una frontera que necesita semántica canónica. Nunca clasificar sólo por opcode.

La primera fase elige un modelo conservador para RAM WB: commit ordenado por coordinador, sin introducir buffering nuevo y sin omitir los buffers que ya existan. El orden secuencial seleccionado es un subconjunto de las trazas permitidas por x86-TSO para operaciones WB ordinarias. NO demuestra equivalencia completa de x86 ni permite reordenar MMIO, atomics, fences, UC/WC, NT stores, page walks con efectos, rep con faltas intermedias o instrucciones de serialización. Validar el estado x86 real con el motor canónico; mantener su modelo de memoria y las reglas de publicación/orden de las instrucciones reales. El futuro paralelismo de commit sólo puede habilitarse con garantías equivalentes y separación de regiones; no debe ser el primer cambio.

### Contrato de adaptador (pseudocódigo, nombres nuevos)
```cpp
struct Transition { // No es la API existente de Mundo X
  unsigned cpu;
  uint64_t retire_bound, event_epoch, context_version;
  ReadSet reads; WriteSet writes; CodeAndMmuGuards guards;
  LawOrEtherIR expression;
  Deadline horizon;
};
struct Delta {
  ArchitecturalDelta arch; QramWritePlan ram;
  uint64_t retired; bool completed, exact;
};
JointResult run_joint(ReadyMask ready, uint64_t budget, Deadline deadline) {
  service_due_events_canonical();
  auto epoch = pin_snapshot_and_next_observable_boundary(deadline);
  auto plans = laplace.prepare(ready, epoch, budget);
  auto wave = laplace.select_legal_wave(plans); // no stale/unknown footprints
  if (wave.empty()) return {}; // canonical fallback; no progress claimed
  auto deltas = laplace.evaluate_staged(wave, choose_backend_by_cost());
  auto token = validate_all_and_reserve_commit(wave, deltas, epoch);
  if (!token) return {}; // abandon: CPU/RAM/device effects not yet visible
  // token also serializes DMA/canonical stores/event processing; publication no-fail
  publish_qram_and_arch_in_legal_order(token, deltas);
  finish_native_work_and_advance_canonical_clocks_once(token, deltas);
  notify_bridge_x_ordered(token, deltas);
  return exact_retirements(deltas);
}
```
No existe todavía `pin_snapshot_and_next_observable_boundary`, `validate_all_and_reserve_commit` o `JointResult` en la fuente verificada. No confundir propuesta de API con implementación. La reserva del commit incluye presupuesto de memoria (sin spill), páginas que puedan requerir promoción/alloc, y journal no-throw de efectos. Al llegar un evento externo durante evaluación, ponerlo en cola con orden y abortar/acortar la evaluación si la frontera se cruza; no permitir eventos invisibles ni retrasarlos indefinidamente. Las IRQ se entregan en frontera arquitectónica legal (IF, STI/MOV SS shadow, NMI, TPR/IRR/ISR, TF). Guardar el deadline de host y las unidades del reloj de invitado separadas; no sumar ciclos por lane a ciegas. No incrementar el retiro hasta publicar. Mantener contabilidad de pasos fallidos y elementos REP separada. `PAUSE` sólo estaciona cuando una condición de espera demostrada y un despertar garantizado lo permiten; `HLT` respeta interrupciones aun si el BSP está detenido.

### Horizonte y elección de coste
Presupuesto agregado de retiros, deadline host, siguiente evento virtual, próxima frontera de excepción/observación y fairness. El horizonte se estima en las unidades correctas del reloj existente, y se trunca si hay una frontera antes del final. Usar histograma de candidatos y rechazados por motivo, y coste observado condicionado por firma de ley, páginas, máscara activa y tipo de efecto. Comparar coste esperado del caller, pool, ley y ruta canónica en la misma ventana. Histeresis y presupuestos de prueba, no sondear en cada bloque frío. No iniciar workers para 2+ vCPU sólo por la máscara. Fallar cerradamente y garantizar avance justo por la ruta canónica si no hay candidatos. El menor coste esperado no puede vencer guardas de corrección.

### Instrumentación y aceptación
Contadores disjuntos: `joint_attempt`, `joint_admitted`, `joint_committed`, `joint_retired`, `joint_closed_form_retired`, `joint_walked_retired`, `joint_replay_retired`, `joint_guard_reject_{code,mmu,ram,event,budget,unsupported,ordering,alloc}`, `active_mask_histogram`, `selected_mask_histogram`, `cpu_ns_by_executor`, `wall_ns_per_epoch` con fases no solapadas, `planner_ns`, `proof_ns`, `eval_ns`, `commit_ns`, `worker_wakeup_ns`, `rollback_ns`, `bytes_read/written/materialized`, `pinned_bytes`, `version_metadata_bytes`. No contabilizar intentos como retiro. No sumar contadores de operadores anidados como cobertura exclusiva. Medir coste total y CPU agregado con reloj monotónico y CPU de proceso. Comparar retiros hasta el mismo hito y progreso I/O; la tasa de pasos por sí sola no demuestra un boot más rápido.

Fases de aceptación: (1) en shadow, planificar sin publicar y comparar efectos con referencia; capturar por qué los 108332 intentos reales no generan olas; (2) activar registros privados y lectura WB estable primero, después escritura disjunta versionada y leyes QRAM; (3) fuzz diferencial de ALU/RFLAGS/SIMD, excepciones precisas, alias y límites de página, PTE A/D, CR3/PCID/INVLPG, invalidación de código, self-modifying code, LOCK XADD/CMPXCHG, SB/MP/IRIW con resultados permitidos por x86, fences/NT stores, REP parcial, INIT/SIPI, IRQ/APIC/TSC, HLT y despertar Bridge X, DMA que invalida vistas, presión de QRAM. Verificar carreras de C++ con TSAN en entorno soportado; ASAN/UBSAN no detectan data races. (4) A/B sobre 132.15 exacta, mismo S22, ISO y QSSD iniciales, misma configuración 512-bit real observada, spill off, temperatura/frecuencia, pruebas repetidas y sin cambiar pacing. Comparar EBS, userspace, Setup visible e instalación real, no sólo contadores; cero nuevas discrepancias, sin bypass de firmas. Si no hay mejora hasta hitos, no promover. Probar modos off/shadow/active y rollback a ruta canónica. No exigir artificialmente 16 activas.

## Prototipo independiente
`prototipo.cpp` es un modelo deliberadamente reducido: 16 registros de 64 bits, 64 celdas lógicas (una palabra alineada por línea simulada), versiones de fuente y destino, epoch de código/mapeo/evento, horizonte por carril, dependencias RAW/WAR/WAW, estados preparados sin publicación y fallback por alias local. La ley afín se potencia en el anillo modulo 2^64. Una recurrencia no lineal sigue iterando. El coordinador valida toda la ola antes de escribir. El modelo NO contiene decodificador x86, flags, TSO/store buffers, MMU, DMA, IRQ reales, GPU, QRAM de producción ni ISO. Las guardas son versiones simuladas, no pruebas de las implementaciones reales. Pruebas diferenciales contra referencia secuencial del modelo, no contra Intel. No hay paralelismo de escritura canónica en el prototipo.

Compilación/reproducción (Linux x86-64, g++ 14.2.0, cuota de cuatro CPUs, 4 workers fijos incluido caller; con dos vCPU igualmente se despiertan los 4, por lo cual las medidas pequeñas del pool no representan una implementación adaptativa):
```sh
g++ -std=c++20 -O3 -Wall -Wextra -Wpedantic -pthread prototipo.cpp -o laplace_joint
./laplace_joint 4 > resultados.csv
g++ -std=c++20 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -pthread prototipo.cpp -o laplace_joint_san
./laplace_joint_san 4 tests
```
La primera línea de resultados.csv es el resumen de tests; a partir de la segunda está la tabla CSV. Cinco repeticiones por variante; medianas independientes de wall (`steady_clock`) y CPU de proceso (`std::clock`). Se consume una huella final del estado y se exige coincidencia entre modos y repeticiones. El test diferencial además compara valores completos. `arithmetic_ops_model` cuenta operaciones del evaluador (un XOR-shift como una operación modelada), no instrucciones host retiradas; `host_loop_iterations_model` cuenta iteraciones escalares del cuerpo sintético, no todo el trabajo del host. No incluye la compilación real de leyes/JIT, traducciones, contención de DMA ni todo el coste de publicar un estado real. Se mide el tiempo de planificación + evaluación + publicación y sincronización del modelo. El coste de arranque del pool se excluye (persistente). El caso afín tiene acceso fuente común y destino exclusivo por lane, sin observadores intermedios. Los casos aleatorios de dependencia no se usan para calcular un multiplicador de velocidad; su función es corrección. `mutex64` ejecuta el mismo operador en bloques <=64 bajo un mutex nuevo por época; no reproduce el C06 entero. No extrapolar a Windows, ARM64 o S22. La cuota de CPU y el entorno compartido pueden introducir ruido; una mediana sub-milisegundo se interpreta sólo como orden de magnitud.
