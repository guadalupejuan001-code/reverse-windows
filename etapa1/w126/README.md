# Windows Reverse 126 y Prime PC 10

La 126 conserva el director adaptativo de la 125. Al arrancar, Laplace decide qué alternativa puede procesar cada lote de instrucciones, dentro de la concesión del planificador. El paquete Android `m126` usa su propio disco. Se puede conservar la instalación anterior.

## Dos salidas en un bucle

En la construcción de tablas de descompresión apareció un bucle con dos salidas. Una comparación comprueba el índice y la otra comprueba una dirección calculada. Antes, la primera rama interrumpía la composición de la ley. Ahora Éter decodifica las dos ramas. Si se demuestra que hay una única actualización monótona de un contador de 64 bits y un límite invariable, Laplace acota las vueltas completas con la desigualdad sin signo de la primera rama. El compositor habitual resuelve la segunda condición y los efectos en memoria con ese máximo.

Por ejemplo, si la primera salida ocurre al alcanzar `límite` después de incrementar `i` en `paso`, el máximo de vueltas que pueden continuar es `(límite - i - 1) / paso` con división entera cuando `i < límite`. La última vuelta admitida se ejecuta con las instrucciones originales para conservar los registros temporales, las banderas y la decisión de salto. Una vuelta que podría tomar la salida interior queda en manos del huésped. La prueba se calcula con los registros actuales en cada visita. Un cambio en los bytes invalida el plan. No hay direcciones fijas del instalador.

## Rellenos en los carriles de RAM

Un plan de escritura contigua, alineada y ascendente, sin lecturas y con una sola región de patrón repetido, puede completar el prefijo de una página privada desde el carril. Usa las comprobaciones de escritura de REP. Quedan fuera los dispositivos, las tablas de páginas, los destinos observados y los cambios de representación de la página. El carril se detiene en el límite de página. El resto mantiene las rutas habituales.

## Medición

El JSON de `cpu_topology.laplace_dispatch` conserva los datos de la [125](../w125/README.md) y añade tres contadores.

| Contador | Unidad y alcance |
| --- | --- |
| `projected_law_steps` | Instrucciones retiradas por leyes compuestas fuera de los bloques nativos. Excluye las vueltas finales ejecutadas y ya incluye las proyecciones ordenadas. |
| `dual_limit_steps` | Subconjunto anterior retirado por bucles con una salida interior demostrada. |
| `lane_fill_bytes` | Bytes de rellenos confirmados en carriles de RAM por el nuevo mecanismo. |

Las rutas y los lugares de ejecución describen los mismos pasos dirigidos. No se suman entre sí. Una ruta puede incluir una vuelta escalar final. El informe de cobertura cuenta la proyección efectiva una sola vez y separa las instrucciones interpretadas.

## Pruebas reproducibles

Ejecuta `bash etapa1/w126/probar.sh "$prime"` con Prime restaurado por el flujo de la 126 y `RUNNER_TEMP` definido. La comprobación cubre cambios de orden, SSE2, contadores, 128 ejecuciones de doble salida, desbordamientos, cambios en el código, registros, banderas, límites de concesión y memoria completa del destino. Cada comparación usa el intérprete como referencia.

El ensayo `AB_WIM` usa el ejecutable x86-64 en anillo 3 y los 24 fragmentos de wimlib del proyecto. El planificador recibe concesiones de 4096 pasos. Compara la 125 con la 126 en el mismo equipo, excluyendo la primera muestra de cada versión y alternando las siguientes. Cada corrida comprueba 216 respuestas, 201 sustituciones, tres verificaciones periódicas y cero diferencias. Aquí se observa cada llamada para repetir el ensayo. La prueba aparte `LAPLACE_CODEC_LANE_PASS` utiliza el muestreo predeterminado. La prueba SSE2 alterna la ruta agrupada y la individual.

Los resultados miden estos trabajos. El tiempo para instalar Windows 10 requiere la misma ISO, el mismo estado inicial del QSSD y el teléfono de destino. Se conservan las comprobaciones de firma y las rutas del huésped para los casos que Laplace todavía no resuelve.
