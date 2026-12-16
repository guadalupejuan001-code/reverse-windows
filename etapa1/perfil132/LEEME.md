# Qué frena al invitado en la 132.15 carriles16.2 (ARM64 real, JIT activo)

Medido en CI (`.github/workflows/perfil-132.yml`, corrida 49880296544) con las fuentes de la APK
(Prime `d31d876`, Mundo X `e04afd0`) en Neoverse-N2 de 4 núcleos. El invitado es Ubuntu 24.04
(la ISO de Terminal-X Ubuntu, `2a048779…`): arranca hasta el prompt y pasa su validación entera
(Python, compilador de C, gzip, disco, red). `perf` muestrea el proceso con pilas en ventanas
seguidas de 60 s. No hay ISO de Windows en CI: el motor es el mismo, la carga no.

Evidencia: rama `evidencia/perfil-132`. Se lee con `python3 analizar.py CARPETA`.

## El mismo trabajo, un cambio cada vez

| Variante | Hasta el prompt | Validación | Total | Procesador gastado | Pasos del invitado |
|---|---:|---:|---:|---:|---:|
| La app tal cual (16 procesadores virtuales, hilos, Laplace, Éter) | 1.085 s | 1.039 s | 2.131 s | 3.845 s | 12,06 mil millones |
| 2 procesadores virtuales (`PROBE_CORES=1`) | 854 s | 693 s | 1.556 s | 2.181 s | 10,94 |
| Un solo hilo del anfitrión (`PROBE_THREADS=off`) | 1.192 s | 957 s | 2.156 s | 2.142 s | 14,09 |
| Sin bloques traducidos (`PROBE_ETHER=off`) | 1.548 s | 995 s | 2.577 s | 5.284 s | 12,11 |
| Laplace apagado (`PROBE_LAPLACE=off`) | 1.360 s | 1.197 s | 2.564 s | 4.112 s | 11,27 |

Las cinco máquinas son comparables: compilaron la sonda en 108 a 124 s y llevaban entre 2.097 y
2.195 millones de pasos a los 150 s (la variante de 2 procesadores cayó en la más lenta compilando).

- **Los 16 procesadores virtuales cuestan**: con 2 el mismo trabajo sale un 27 % antes y gasta un 43 % menos de procesador.
- **Los hilos del anfitrión no dan nada**: un solo hilo tarda lo mismo (2.156 s contra 2.131 s) con un 44 % menos de procesador. En la validación es un 8 % más rápido.
- **El traductor gana un 17 %** en el total y nada en la validación (995 s sin él contra 1.039 s con él). En los primeros 150 s sí triplica (14,6 contra 4,9 millones de pasos por segundo).
- **Laplace gana un 17 %** (2.131 s contra 2.564 s). `PROBE_LAPLACE=off` apaga al director, no solo los ciclos.

## A dónde va el tiempo de procesador

| | La app tal cual | Un solo hilo |
|---|---:|---:|
| Código traducido (el invitado ya en ARM64) | 1,3 % | 2,3 % |
| Entrar y salir de cada bloque traducido | 20,8 % | 40,3 % |
| Memoria del invitado (traducir direcciones, buscar páginas, copiar) | 13,8 % | 26,5 % |
| Intérprete | 6,6 % | 14,8 % |
| Espera de turno y reparto entre hilos | 29,2 % | 0,0 % |
| Núcleo del anfitrión (planificador, `sched_yield`) | 8,4 % | 0,6 % |
| Placa y dispositivos | 7,2 % | 5,0 % |
| Laplace (leyes, series, operadores) | 2,9 % | 3,3 % |
| Compilar bloques | 0,4 % | 0,6 % |
| Filas de menos del 0,05 % y bibliotecas | 9,4 % | 6,5 % |

La primera fila sale de la tabla por biblioteca (`memfd:mundo-x-jit`); las demás, de la tabla por función.

Con un solo hilo, donde no hay espera que lo tape:

- 2.746 millones de entradas a bloques para 11.303 millones de pasos: **4,12 pasos por bloque**.
- La ruta de bloques entera cuesta 393 ns por bloque: **96 ns por paso traducido**. El código
  traducido en sí son unos 4 ns de esos 96.
- Solo `retire_ether_arm64_block` (lo que se hace antes y después de cada bloque) son 203 ns por bloque: el 26,1 % de todo el tiempo.
- El intérprete se lleva el 21,2 % del tiempo (con lo que llama) para el 8,4 % de los pasos.
- Los pasos encadenados son el 2,6 %. `ether_memory_chains` está apagado porque su guarda costaba lo que ahorraba.

Con hilos (la app):

- `run_threaded_smp` tiene un 24,2 % de tiempo propio: es `lane_wait`, el giro mientras otro procesador tiene el bus.
- Espera del bus muestreada: 17,7 s en 1 de cada 64 concesiones, unos 1.135 s de hilo en total.
- En carril de RAM va el 23,2 % de los pasos. El resto pasa por el bus, de uno en uno.
- Procesadores del anfitrión ocupados: 2,2 de 4 con el invitado en marcha, para 3 a 5 millones de pasos por segundo.

## Lo que no aportó en esta carga

- **Los 16 carriles de Laplace (132.15)**: 5.242 intentos, 61 olas, **376 pasos** de 12.060 millones.
- **Ciclos de Laplace**: 0 pruebas, 0 turnos cedidos y 0 saltos en forma cerrada, en las cinco variantes
  (también sin carriles). Linux espera con HLT y PAUSE; Windows puede esperar de otra manera.

## Reloj del invitado

128 millones de pasos son un segundo del invitado. En 2.043 s del anfitrión el invitado recibió
86,4 s de los suyos: vive 23,6 veces más despacio que el reloj de pared.

## Windows

La única medida de Windows con esta versión es la de la entrega (`laplace-132.15/iso/final`, un PC
x86 sin traductor): 1.718 s hasta el modo usuario, 15.471 millones de pasos (9,0 millones por
segundo), 0,95 procesadores ocupados, el 0,69 % de los pasos con más de un trabajador y el 0,45 %
(71,1 millones) por la ley conjunta de 16 carriles.
