# Qué frena al invitado en la 132.15 carriles16.2 (ARM64 real, JIT activo)

Medido en CI (`.github/workflows/perfil-132.yml`) con las fuentes de la APK (Prime `d31d876`,
Mundo X `e04afd0`) en máquinas de 4 núcleos. El invitado es Ubuntu 24.04 (la ISO de Terminal-X
Ubuntu, `2a048779…`): arranca hasta el prompt y pasa su validación entera (Python, compilador de C,
gzip, disco, red). `perf` muestrea el proceso con pilas en ventanas seguidas de 60 s. No hay ISO de
Windows en CI: el motor es el mismo, la carga no.

Evidencia: rama `evidencia/perfil-132` (la raíz es la corrida 49880296544; las demás, `corrida-N`).
Se lee con `python3 analizar.py CARPETA`.

## El mismo trabajo, un cambio cada vez

Segundos hasta terminar (prompt más validación). Entre paréntesis, segundos de procesador gastados.

| Variante | Corrida 49880296544 | Corrida 49892907797 |
|---|---:|---:|
| La app tal cual: 16 procesadores virtuales, hilos, Laplace, Éter | 2.131 (3.845) | 2.213 (4.152) |
| 16 procesadores, un solo hilo del anfitrión (`PROBE_THREADS=off`) | 2.156 (2.142) | 1.823 (1.782) |
| 4 procesadores, «2 núcleos · 4 hilos» de la app (`PROBE_CORES=2`) | | 1.837 (3.208) |
| 4 procesadores, un solo hilo | | 1.330 (1.285) |
| 2 procesadores (`PROBE_CORES=1`; la app no lo ofrece) | 1.556 (2.181) | 1.521 (2.106) |
| Sin bloques traducidos (`PROBE_ETHER=off`) | 2.577 (5.284) | 2.452 (4.977) |
| Laplace apagado (`PROBE_LAPLACE=off`) | 2.564 (4.112) | 2.412 (3.833) |

Todas esas máquinas son Neoverse-N2 y comparables: llevaban entre 2.097 y 2.206 millones de pasos
a los 150 s, y en la segunda corrida la calibración (`calibracion_s`) dio 2,17 o 2,18 s en todas.
«4 núcleos · 8 hilos» (`PROBE_CORES=4`) cayó en una Neoverse-V3 (calibración 1,59 s, 3.266 millones
de pasos a los 150 s) y tardó 1.126 s: no se compara con las demás; se repite.

Los pasos hasta el prompt se repiten (7,0 a 7,6 mil millones en doce de trece arranques). El
arranque de un solo hilo de la primera corrida necesitó 9,27 mil millones y 300 s más.

- **Menos procesadores virtuales, más rápido.** Con 4 termina un 17 % antes que con 16; con 2, un 27 % y un 31 % antes.
- **Los hilos del anfitrión restan.** Un solo hilo tardó lo mismo en la primera corrida (con aquel
  arranque largo) y un 18 % menos en la segunda, con la mitad de procesador. Con 4 procesadores
  virtuales, un hilo tarda un 28 % menos (1.330 s contra 1.837 s) con el 40 % del procesador.
- **Lo mejor medido**: 4 procesadores virtuales y un hilo, 1.330 s. Un 40 % menos que la app tal cual.
- **El traductor gana un 17 % y un 10 %** en el total. En la validación resta: sin él sale un 4 % y un 10 % antes.
  En los primeros 150 s sí triplica (14,6 contra 4,9 millones de pasos por segundo).
- **Laplace gana un 17 % y un 8 %.** `PROBE_LAPLACE=off` apaga al director, no solo los ciclos.

En el teléfono la app ya elige sola entre hilos y un solo hilo: `VmBusPolicy` mide los pasos por
segundo de cada modo en ventanas de 250 ms y se queda con el más rápido durante 45 s. La sonda no
tiene esa política: `PROBE_THREADS` fija uno de los dos. Qué modo usa el teléfono lo dice el
diagnóstico exportado (`bus_policy`).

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

## El mismo Ubuntu en un emulador de referencia (corrida 49906364070)

QEMU 8.2.2 con TCG (sin virtualización), mismo kernel, initrd y medio, 64 GB, en Neoverse-N2
(calibración 2,17 s, como las máquinas del motor). El trabajo es `trabajo-portable.txt`.

| | Hasta el prompt | Trabajo | Total |
|---|---:|---:|---:|
| QEMU, 16 procesadores, un hilo por procesador | 36,3 s | 15,9 s | 52,2 s |
| QEMU, 16 procesadores, un solo hilo | 49,8 s | 31,7 s | 81,5 s |
| QEMU, 4 procesadores, un hilo por procesador | 23,5 s | 16,4 s | 39,9 s |
| QEMU, 4 procesadores, un solo hilo | 47,7 s | 34,5 s | 82,2 s |
| Motor 132.15, 16 procesadores, hilos (la app) | 1.045 s | 1.279 s | 2.331 s |
| Motor 132.15, 16 procesadores, un solo hilo | 918 s | 1.160 s | 2.086 s |
| Motor 132.15, 4 procesadores, hilos | 927 s | 1.071 s | 2.003 s |

El motor tarda 45 veces más que QEMU con hilos y 26 veces más con un solo hilo. QEMU arranca por
`-kernel`; el motor pasa además por su firmware UEFI.

Opciones de núcleos de la app en N2 (validación entera): 16 procesadores 2.131 y 2.213 s;
8 procesadores 1.937 s (un hilo: 1.634 y 1.720 s); 4 procesadores 1.837 y 1.683 s (un hilo: 1.330
y 1.357 s). Las réplicas que cayeron en Neoverse-V3 (calibración 1,59 s) no se cuentan.

## El teléfono (informes de sesión del Samsung S22+, SM8450, versiones del 6 y 7 de diciembre)

`hito-windows-setup/evidencia` y el diagnóstico 11: 1,63 a 3,52 millones de pasos por segundo con
Windows; 1,15 a 1,25 núcleos ocupados de 8; frecuencias leídas entre 633.600 y 1.785.600 kHz;
sesión de rendimiento de Android `NOT_GRANTED` tras 288, 915 y 5.569 solicitudes; traducidos del
33,6 % al 55,1 % de los pasos; intérprete 894 a 1.203 ns por paso en el muestreo del bucle.
