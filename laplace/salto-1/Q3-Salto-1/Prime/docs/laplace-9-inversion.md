# Laplace 9: la máquina empieza a vivir bajo el dominio de estados de Mundo X

Versión `1.0.0-alpha.1-laplace.9` (98). Base: Laplace 8 (`1fcb583`). Mundo X `3e9ee26`.
Mandato: «Inversión de su naturaleza computacional», la luz verde y la dimensión adicional.
Mapa completo y orden de construcción: `docs/inversion-mapa.md`.

## Qué hay de nuevo

1. **Dominio común de estados dentro de Mundo X** (`mundo_x/state/`). Una regla dice qué es un
   tramo de bytes (constante, patrón, semilla, referencia a una fuente inmutable, secuencia,
   excepciones, transformación, bytes) y es un valor inmutable: entregarla comparte identidad y
   versión. `Authority` publica transformaciones bajo un contrato; Bridge X lleva cada cambio a
   quien depende de él por un índice inverso con prioridad.
2. **Primera cadena, QSSD → QRAM → CPU.** Una lectura NVMe del QSSD le pregunta al disco qué son
   los bloques y la memoria adopta la regla: cero y patrones de ocho bytes entran a los rangos del
   campo, semilla y semilla con correcciones son páginas generadas, y el contenido denso es una
   página que cita el registro del diario. Los bytes solo se fabrican en bordes de página y en
   formas que una página no puede tener.
3. **Tercera cadena, espera causal.** Tras un PAUSE, la descripción que Éter ya tiene del código
   que sigue dice si es una espera pura (vuelve al mismo PAUSE, no escribe, lee celdas que no
   mueve). Si lo es, el procesador queda estacionado con sus celdas como dependencias en Bridge X
   y no recibe turnos hasta que una cambia, tiene una interrupción o se cumple su horizonte. No se
   transforma ningún registro: equivale a no haber sido planificado entre dos instrucciones.
4. **Interruptor «Mundo X»** en la app: apagado, disco por reglas, o reglas y espera causal
   (por defecto). Todo cabe en el diagnóstico, sección `mundo_x_state`.

## Evidencia

Experimento integrado en la ruta real, en pruebas (x86-64 local; ARM64 y x86-64 en CI):

- `reverse_windows_state_rule`: cada operación del dominio contra un arreglo de bytes, 380.798
  comprobaciones; versiones antiguas exactas tras cada cambio.
- `reverse_windows_state_bridge_x`: cada evento llega exactamente a quien toca; nada se publica
  sobre una versión vencida.
- `reverse_windows_rule_transfer_chain`: NVMe real, diario QSSD real y QRAM de producción. De nueve
  clases de contenido, siete se adoptan sin fabricar un byte; lo observable es idéntico a la ruta
  canónica; el disco puede cambiar después sin que cambie la memoria, y al revés; un registro
  dañado no se adopta.
- `reverse_windows_causal_wait_board`: placa C06 con dos vCPU en modo largo e hilos.

  | | Canónica | Espera causal |
  |---|---:|---:|
  | Instrucciones del que espera (ciclo simple) | 77.262 | 154 |
  | Turnos cedidos por PAUSE | 19.283 | 6 |
  | Tiempo de anfitrión de la prueba | 15,1 ms | 0,7 ms |
  | Instrucciones del que espera (ciclo con contador) | 125.729 | 170 |

  Mismo estado final en las dos máquinas. Un ciclo que escribe nunca se estaciona. Una liberación
  anterior a la prueba de la espera no deja a nadie estacionado sobre un candado libre.

## Qué no sé

- **Windows no ha arrancado con esto en ningún sitio.** Aquí no hay ISO. La prueba real es el teléfono.
- Cuánto mueve la velocidad. La tabla de arriba es una prueba aislada, no una medición de Windows.
  En la corrida de Laplace 3 hubo 16,6 millones de turnos cedidos por PAUSE; cuántos eran esperas
  puras lo dirá `mundo_x_state.causal_wait` (las causas de rechazo se cuentan).
- La primera cadena casi no actúa hasta «Copiando archivos» y después del primer reinicio: en la
  fase medida Windows leyó 17 KB del NVMe.
- Una página que cita el diario se fabrica al leerla, por la caché acotada del medio. Si Windows
  recorre mucho esas páginas puede costar más que tenerlas densas; `ram_adoption` y las lecturas
  del medio lo dirán. No hay todavía promoción a densa por uso.
- La espera causal con una interrupción sobre el procesador estacionado está implementada
  (reanuda y la toma en su turno) pero no tiene prueba propia con IDT real.
- Bridge X no está en el camino de cada escritura: el cambio de una celda lo publica el sondeo del
  planificador donde lo ve, no la instrucción que escribe.

## Qué sigue canónico

Ceros por región (segunda cadena del mandato: no entró en esta entrega; es el 0,5 % del tiempo
medido y la ruta más delicada), copias, ejecución de instrucciones, lectura del medio de
instalación, los 16 vCPU por turnos, y la contabilidad de iteraciones omitidas con la ley de
evolución (contador += k·δ) para los ciclos donde el contador decide una salida.
