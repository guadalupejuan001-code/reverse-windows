# Caché JIT: conservar los bloques calientes (Laplace 5)

## Lo que midió el teléfono

Diagnóstico `qz2` (Galaxy S22+, 21,4 h de sesión, 16 vCPU, presupuesto de metadatos JIT de 512 MiB):

| Dato | Valor |
|---|---|
| Comprobaciones del gobernador / por encima del presupuesto | 3.295 / 2.979 |
| Cachés completas vaciadas | 37.801 |
| Metadatos descartados en total | 1,89 TB |
| Bloques compilados expulsados | 9.747.193 |
| Tiempo de compilación nativa (suma de vCPU) | 3.214 s |
| Metadatos por vCPU en la captura | 21–127 MB; cinco vCPU con la caché casi llena (123–127 MB de 128 posibles) |

Una caché llena son 8.192 conjuntos de 4 entradas y 4 sondas; cada entrada o sonda usada guarda un bloque
decodificado de 1.752 bytes (128 MB en total, medido en ARM64). Las cinco vCPU más ocupadas tenían la caché
llena: 628 MB juntas, más que todo el presupuesto. Cada comprobación (cada 32 millones de pasos) vaciaba
enteras las cachés de las vCPU menos activas hasta bajar al 75 % del presupuesto (384 MiB). Con las once
pequeñas no alcanzaba, así que caían también dos de las ocupadas: 12,7 vaciados y 636 MB descartados por
comprobación en promedio, que se volvían a decodificar y compilar antes de la siguiente. Repetir la regla
sobre la captura da lo mismo: 13 vaciados, las once pequeñas y dos llenas.

## El cambio

- Mundo X `e717cc0`: cada entrada de la caché guarda el intervalo del gobernador en que se usó por última vez
  (búsqueda, encadenamiento o admisión). `Cache::trim_cold()` descarta las entradas y sondas que no se usaron
  desde la comprobación anterior y cierra el intervalo; `age()` solo lo cierra. Un bloque descartado se decodifica
  y compila de nuevo en su siguiente ejecución, igual que tras una expulsión.
- Placa (`govern_jit_caches`): por encima del presupuesto, primero se descartan los bloques fríos, empezando por
  las cachés más grandes, hasta el 75 % del presupuesto. Solo si no basta se vacían cachés completas, como antes.
  Cada comprobación cierra un intervalo en todas las vCPU.
- Informe: `cache_cold_trims`, `cache_cold_trimmed_bytes` y `cache_cold_trims_by_processors` junto a los vaciados
  completos.

## Pruebas

- `jit_cache_governor` (ARM64 en qemu): un bucle caliente de 64 bloques con 6.000 bloques de un solo uso y un
  presupuesto que obliga a recortar: 6.095 traducciones con y sin presupuesto (el bucle no se traduce de nuevo),
  2 recortes en frío, ningún vaciado completo, mismo resultado y 49.927 instrucciones. El caso anterior de 4.000
  bloques recorridos 60 veces sigue dando el mismo estado y las mismas 960.121 instrucciones.
- Descompresión LZMS real en 4 vCPU con hilos y presupuesto JIT de 256 KiB (792 recortes en frío y 530 vaciados):
  salida idéntica.
- Fuzzer de ruta traducida en ARM64: 300 programas, 900 comparaciones, 0 diferencias.

## Lo que falta

Medirlo en el teléfono: el diagnóstico debe mostrar menos `cache_trims`, menos `compiled_evictions` y menos
`native_compile_ns` por hora que `qz2`. No se sabe aún cuánto tiempo total ahorra. La compilación nativa sumó
3.214 s entre todas las vCPU, el 4 % de las 21,4 h, así que el ahorro directo no puede pasar de eso (el
código que vuelve a ejecutarse sin traducir mientras se recompila no está medido).

Puede no bastar. «Caliente» aquí es «usado al menos una vez en el último intervalo». Si una vCPU ocupada toca
en cada intervalo casi todas sus entradas y sondas, el recorte en frío libera poco y el gobernador vacía cachés
completas como antes. En cada comprobación los vaciados completos solo ocurren si el recorte en frío no bastó,
y nunca son más que los que habría hecho la regla anterior con las mismas cachés. Las sondas guardan el bloque
decodificado aunque se haya visto una sola vez: son la mitad de una caché llena. Si el teléfono muestra que no
basta, lo siguiente es reducir lo que ocupa cada bloque (1.752 bytes reservan 16 instrucciones aunque el bloque
tenga menos), no subir el presupuesto: `qz2` tenía 1,6 GB libres.
