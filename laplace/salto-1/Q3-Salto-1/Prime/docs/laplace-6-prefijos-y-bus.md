# Laplace 6: bloques que conservan su prefijo, bus por medición y cuenta de núcleos

## Lo que midió el teléfono

Corrida de Setup del 9 de diciembre de 2026 (Laplace 3, Galaxy S22+, 3 h 41 min, 35.328 millones de
instrucciones, 16 vCPU arrancadas y 13 en HLT al capturar). El motor es el mismo que el de Laplace 5.

| Cómo se ejecutó | Instrucciones | Parte |
|---|---|---|
| Bloques traducidos a ARM64 | 15.035 M | 42,6 % |
| En lote (REP, bucles reconocidos, SHA, sumas) | 13.188 M | 37,3 % |
| Intérprete | 7.104 M | 20,1 % |

| Tiempo muestreado en la vCPU 0 | Parte | Costo |
|---|---|---|
| Ejecutar bloques traducidos | 47 % | 500 ns por instrucción; 2,1 µs por bloque de 4,25 |
| Intérprete | 21 % | 941 ns por instrucción |
| Intentos de lote fallidos antes de cada instrucción interpretada | 13 % | 590 ns |
| Resto del bucle (perfilado 5,6 %) | 15 % | |
| Dispositivos | 3 % | |

Velocidad en los últimos cinco minutos: 1,29 millones de instrucciones por segundo. El reloj de trabajo da un
segundo de invitado por cada 32 millones, así que el reloj de Windows iba al 4 % de la velocidad real.

Otros datos de esa captura: las instrucciones ejecutadas en paralelo suman 68,7 M (0,2 %); los hilos esperaron
el bus 17.200 s sumados en 13.278 s de pared; el proceso usó 1,24 núcleos repartidos entre nueve hilos; las
frecuencias leídas al capturar fueron 0,8–1,2 GHz (los núcleos grandes llegan a 2,5–3,0 GHz) y Android no
concede la sesión de sugerencias de rendimiento.

## Cambios

### 1. Un bloque termina antes de la instrucción que el traductor no conoce (Mundo X `7439180`)

`decode_jit` descartaba un candidato entero cuando la instrucción que seguía a su prefijo decodificado no era
una de las salidas conocidas (RET, CALL, HLT…). Cada instrucción de ese prefijo iba entonces al intérprete, con
un intento de lote fallido antes de cada una. Un bloque no depende de lo que le sigue: sus bytes se validan
hasta su propio tamaño y sus banderas se publican al salir, igual que cuando se corta a las dieciséis
instrucciones, a los 64 bytes o al final de una página. Ahora el bloque termina antes de la primera instrucción
fuera del subconjunto, en modo largo y si la preceden al menos dos instrucciones. En modo protegido de 32 bits
y con una sola instrucción delante, el candidato se rechaza como antes.

| Carga (misma salida, mismas instrucciones retiradas) | Traducido antes | Traducido ahora |
|---|---|---|
| XPRESS 2 MiB, 31.755.063 instrucciones | 74,8 % | 98,8 % |
| LZX 2 MiB, 41.493.425 | 75,5 % | 97,8 % |
| LZMS 2 MiB, 95.886.678 | 56,2 % | 89,7 % |
| ntoskrnl 19041.2965, cobertura estática de 2.182.875 instrucciones | 64,1 % | 76,1 % |
| CI.dll, cobertura estática de 160.370 instrucciones | 45,8 % | 81,2 % |

Los descompresores son los de wimlib 1.14.5 compilados para el invitado (experimento local: no están en el
repositorio); el conteo estático recorre las funciones de los PE que pone X y aplica la regla del despachador.
Ambos corren bajo QEMU o en x86-64: cuentan instrucciones, no tiempo de teléfono.

Contadores nuevos: `ether_arm64.prefix_blocks` y `prefix_steps` (bloques que terminan así y sus
instrucciones), sumados también en `ether_jit_totals` junto con `executed_blocks`.

### 2. El bus compartido lo ejecuta quien resulte más rápido (`VmBusPolicy`)

La placa ejecuta una vCPU a la vez: con dos o más vCPU listas reparte el trabajo en carriles (hilos) que se
pasan un mutex. Eso no da paralelismo (0,2 % de las instrucciones) y deja a cada hilo poco ocupado. La placa ya
tenía la alternativa, usada bajo presión térmica: el hilo de la VM ejecuta a todas por turnos. Las dos rutas
retiran el mismo trabajo; cambia cómo planifica Android los hilos.

La app ahora lo decide midiendo. Una prueba alterna las dos rutas en ocho ventanas de 15 s de ejecución
(carriles, hilo, hilo, carriles, dos veces) y después usa durante diez minutos la que retiró más instrucciones
por segundo, con un margen del 3 % para no cambiar por ruido. Luego repite la prueba. Con presión térmica
severa manda la regla anterior y esos tramos no cuentan.

`host_cpu.bus_policy` informa la ruta en uso, la fase, las pruebas hechas, las instrucciones por segundo de
cada ruta en la última prueba y los totales de tiempo e instrucciones por ruta.

### 3. En qué núcleos y a qué frecuencia corrió (`VmHostCores`)

`host_cpu.cores` informa, desde el inicio de la sesión, los milisegundos que cada política de frecuencia pasó
en cada frecuencia (`time_in_state`) y los milisegundos de CPU de los hilos de la VM por núcleo
(`/proc/self/task/<tid>/stat`, cargados al núcleo donde el hilo corrió por última vez). Si Android no deja leer
un archivo, ese dato falta y nada más cambia.

## Pruebas

- `x86_ether_jit_safety`: el caso de decodificación estricta pasa a fijar el contrato nuevo. El prefijo se
  conserva exacto y no incluye ningún byte de la instrucción siguiente; se retira en nativo y deja el mismo
  estado que el intérprete antes y después de esa instrucción (NEG, PUSH, LOCK XADD, SETE y un UD2 que falla);
  una sola instrucción delante y el modo protegido de 32 bits siguen rechazándose.
- `x86_ether_fuzz` en ARM64 bajo QEMU: cuatro semillas de 400 programas, 4.800 comparaciones contra el
  intérprete, 0 diferencias.
- `VmBusPolicyTest` y `VmHostCoresTest` (Java sin Android): orden de las ventanas, margen, nueva prueba tras el
  periodo estable, vuelta a los carriles, archivos ausentes.

## Lo que falta

- Medir en el teléfono. El diagnóstico debe mostrar menos `interpreted_steps` por instrucción retirada,
  `prefix_steps` creciendo, y menos segundos de pared para llegar a la misma cuenta de instrucciones que la
  corrida del 9 de diciembre (`session_timeline`). `bus_policy` dirá cuál de las dos rutas ganó y por cuánto;
  `cores` dirá si los hilos corren en núcleos pequeños.
- Los tiempos bajo QEMU no predicen el teléfono. Con los costos medidos en el teléfono (500 ns traducido,
  1.531 ns interpretado con su intento fallido), el cambio 1 daría del orden de 1,5 veces en un tramo de
  descompresión y menos en el resto de Windows; es una estimación.
- Más bloques traducidos son más metadatos JIT: el gobernador y el recorte en frío de Laplace 5 siguen
  aplicando.
- La meta de velocidad real (32 millones de instrucciones por segundo) queda a 25 veces. Lo siguiente, en
  orden: traducir PUSH, POP, CALL y RET; no repetir los reconocedores de bucles en cada despacho; conservar la
  caché de lectura residente entre bloques; encadenar bloques con memoria.
