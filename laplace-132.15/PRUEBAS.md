# Pruebas de la revisión final

Los huéspedes sintéticos ejecutan instrucciones x86-64 en la placa C06 del proyecto. Los procesadores secundarios entran por INIT y SIPI. Se utiliza el intérprete de Mundo X como referencia independiente de la nueva ruta. Las mediciones de la ISO figuran por separado.

| Ensayo | Resultado |
|---|---|
| Rellenos al borde de página | 2.304 estados, 144 transiciones con 16 componentes, 1.008 cruces de página y 1.152 participaciones con MOVNTDQ. Se cotejaron 18.874.368 bytes contra el intérprete y el siguiente SFENCE quedó sin consumir. |
| Lecturas y registros | 3.168 estados en 198 transiciones. Once bloques en 18 configuraciones cada uno, con LEA relativo a RIP, comparación con memoria, direcciones variables y ramas anticipadas. Cero diferencias de registros, RIP o banderas. |
| Deducción | 96 programas de prueba, 1.536 estados y 32 controles de rechazo. Cero discrepancias. |
| Atomicidad con 16 procesadores | LOCK XADD, candado XCHG y LOCK CMPXCHG finalizaron cada uno en 96.000. Cada vCPU completó sus 6.000 operaciones. |
| Orden de memoria | 24 comprobaciones entre 2 y 4 vCPU, con y sin Laplace y con ejecución serial e hilos. |
| Esperas causales | 68 comprobaciones de esperas sobre valor, contador y puntero indirecto. |
| Regiones de ceros | 61 escenarios con 7.072.182 comprobaciones. |
| Placa | 944 comprobaciones, incluidas entregas de interrupciones y prioridades. |
| Rechazo sin publicación | Duplicación de vCPU, vencimiento, presupuesto insuficiente, TF, modo de observación, LOCK, PAUSE, CLI, STI, HLT, MMIO, acceso desalineado, dirección no canónica, escrituras ordinarias, alias entre destinos y con código. |

## Cuánto costó el trabajo sintético

Cada fila resume ocho pares de ejecuciones en orden alternado. Cada pasada contiene 128 grupos de 16 vCPU. Se midió la ejecución de la placa hasta HLT después de preparar la primera vuelta, excluyendo la construcción del estado y su posterior cotejo. Las dos variantes usaron cuatro trabajadores restringidos al mismo procesador lógico del anfitrión, con optimización O3. Esto mide el coste con un presupuesto de CPU limitado. El arranque real usa otra afinidad.

| Caso | Reloj A en ms | Reloj B en ms | CPU A en ms | CPU B en ms | Pares con B más rápida |
|---|---:|---:|---:|---:|---:|
| Lectura de RAM, mismo RIP | 71,562 | 64,479 | 71,419 | 64,360 | 4 de 8 |
| Operaciones con distintos RIP | 68,207 | 63,202 | 68,107 | 63,087 | 5 de 8 |
| Una vCPU a punto de salir | 46,178 | 37,643 | 45,952 | 37,456 | 8 de 8 |
| Relleno MOVAPS | 56,468 | 53,240 | 56,311 | 53,086 | 5 de 8 |

Son medianas. A corresponde a 132.15 Deducción y B a los cambios entregados. La coincidencia se comprobó por vCPU contra la ejecución escalar y entre variantes por pasos y huella del estado. Las tres filas de ancho completo aportaron 3.072 transiciones de 16 carriles en B. En la fila del carril corto se separó una vCPU por grupo. En las dos primeras filas el contador de pasos proyectados fue cero, pues el anfitrión ejecutó la ALU por columnas. Los archivos con cada repetición y los resultados agregados están en la carpeta de pruebas.

El ensayo de contención deja el trabajo atómico en la ruta ordinaria. Una operación rechazada por seguridad no es una pérdida de actualización. Las cifras no predicen una aceleración de Windows ni el rendimiento de ARM64.
