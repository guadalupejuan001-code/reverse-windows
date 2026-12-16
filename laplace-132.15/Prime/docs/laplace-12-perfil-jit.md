# Medición del JIT después del primer arranque en espacio de usuario

En el Samsung SM-S906U, la compilación 110 llegó a `windows_userspace` con Windows 19041. La captura de 93 minutos reúne toda la sesión. Sus contadores por familia incluyen firmware, núcleo y espacio de usuario.

| Familia | Minuto | Retiros escalares | Retiros traducidos | De los traducidos, con expresión acreditada | De los traducidos, proyectados sin recorrer |
|---|---:|---:|---:|---:|---:|
| CPU-04 Registros | 30 | 79.764.887 | 1.189.911.104 | 361 | 0 |
| CPU-04 Registros | 93 | 217.345.364 | 3.743.763.459 | 6.876 | 0 |
| CPU-02 Lógica | 30 | 8.538.761 | 429.661.672 | 391 | 0 |
| CPU-02 Lógica | 93 | 48.747.274 | 1.197.353.396 | 5.138 | 0 |

En la 110, el desglose nativo acredita la expresión cuando el compositor construye la ley completa del bloque o cuando existe una proyección demostrada. La proyección acredita únicamente las vueltas de invitado que resolvió. Éter puede traducir y ejecutar un bloque ordinario miles de veces con cero vueltas proyectadas. En esa compilación las leyes de memoria, entre otros operadores, llevaban su propia contabilidad fuera de estas filas.

El campo `family_work.causas_de_cierre_por_familia` separa retiros escalares, traducidos y de lotes. Para los traducidos de Registros y Lógica conserva el motivo estructural observado en el bloque durante su decodificación. Un salto debe volver al propio inicio del bloque para que este compositor de registros pueda proyectarlo. Las cargas o escrituras de memoria se identifican aparte. Si el bloque llegó a la compilación de un plan, se conserva el resultado concreto. Un plan resoluble también puede ejecutar vueltas nativas, por ejemplo la última. La razón dinámica de cada una queda abierta en ese caso. La suma de los motivos estructurales debe coincidir con los retiros traducidos sin proyección de cada fila. Los lotes conservan su total por familia y reportan el cierre por separado cuando se dispone de esa evidencia.

## Prioridad del IR en la Etapa 3

| Orden | Familia | Retiros escalares observados al minuto 93 |
|---:|---|---:|
| 1 | CPU-08 Pila | 291.600.638 |
| 2 | CPU-06 SIMD | 253.099.375 |
| 3 | CPU-13 Atómicas | 62.276.371 |

La decisión sobre el umbral de compilación queda pendiente de medir reutilización, bytes emitidos, tiempo de compilación por tramo y coste relativo de ejecutar las mismas instrucciones en cada ruta.

## Qué se pudo medir en la captura de 93 minutos

La 110 contó 17.335.930 traducciones ordinarias y 2.476.494.555 despachos nativos confirmados en las 16 vCPU. Una misma dirección de invitado puede compilarse varias veces. La 110 guardó ambos totales por separado. Todos los histogramas de reutilización compatibles con esos totales quedarían indistinguibles en el archivo.

El proceso registró 1.846.648 KiB de PSS. Los 438.780.968 bytes de metadatos del JIT equivalen al 23,2 % de ese valor tras convertirlo a bytes. La arena marcaba otros 78.249.840 bytes usados. El contador de 3.104.226.816 bytes sumó la reducción de metadatos en 216 recortes en frío. Los 143.826.627.788 ns son tiempo acumulado en compilación entre vCPU. El contador de 1.092.506.736 aciertos corresponde a la vCPU 0.

| Familia con formas traducibles | Retiros escalares confirmados |
|---|---:|
| CPU-01 Aritmética | 562.948.226 |
| CPU-02 Lógica | 48.747.274 |
| CPU-03 Bits | 55.843.324 |
| CPU-04 Registros | 217.345.364 |
| CPU-07 Control | 310.242.821 |
| **Total** | **1.195.127.009** |

El contador de instrucciones escalares confirmadas fue 1.862.378.647. A las cinco filas anteriores se suman 662.625.733 retiros de las otras nueve familias y 4.625.905 de MEM-05. El campo de cobertura `interpreted_steps`, 2.454.921.130, se calcula por diferencia. Para atribuir un retiro escalar se usa el contador confirmado.

En ese diagnóstico, 308.628.569 retiros identificados de CPU-01 usaron formas aritméticas fuera del decodificador básico de Éter. A ellos se suman 98.212.659 retornos C3 y 93.325.474 llamadas E8 que terminan el bloque. Son al menos 500.166.702 instrucciones con una limitación de forma identificable en el fuente. Para identificar la causa que tomó el despacho en esa ejecución se necesita el intento y el retiro correspondiente.

## Cómo leer la medición en el teléfono

En `ether_jit_totals.generation_histogram.by_executions`, la suma de las seis filas coincide con `translated_blocks`. Cada generación cuenta desde que se publica el código. La fila 0 incluye compilaciones sin un despacho confirmado hasta la captura. Las demás filas clasifican por número de despachos confirmados, incluyendo bloques que siguen en la caché. Cada una muestra generaciones, despachos, pasos del invitado, bytes ARM64 emitidos y ns de compilación. Las publicaciones del recompilador conjunto tienen su propia tabla `joint_by_executions`. Un bloque que resuelve muchas vueltas de una vez registra un despacho y todos sus pasos de invitado.

En `mundo_x_state.family_work.scalar_fallback_by_family.rows`, la suma de las causas de cada fila coincide con los retiros escalares de esa familia. Hay causas distintas para un bloque que supera la concesión disponible y para un prefijo que el decodificador rechaza al examinar la forma siguiente en su ventana de lectura. Si la máquina llegó al intérprete sin intento ordinario correlacionable, o si la evidencia del código cambió, el motivo queda explícito. Una pérdida de caché seguida de compilación y despacho exitoso produce cero retiros escalares por esa pérdida.

Entre dos exportaciones una generación residente puede pasar de una banda a otra a medida que se reutiliza. Cada captura clasifica todas las generaciones según los usos acumulados hasta ese instante.

La distribución de usos permite localizar el gasto en compilaciones de poca reutilización. Estimar desde cuántos usos se recupera ese gasto requiere el coste de ejecutar el mismo trabajo con y sin código compilado. El banco de ARM64 compara ambos sobre los mismos cuerpos y comprueba registros, banderas, memoria tocada, retiros y reloj del invitado. La estimación depende de la forma del bloque y del procesador.
