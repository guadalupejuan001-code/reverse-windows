# Laplace 131 · aprendizaje y composición en Mundo X

Esta candidata de la Etapa 1 parte de la [130](https://github.com/guadalupejuan001-code/reverse-windows/tree/8f111b8e86126b020c7250acc353afa888fc8893/etapa1/w130). Está en una rama de trabajo. La publicación de la APK 130 permanece intacta.

## Qué aprende

Cada procesador virtual mantiene una red de diez entradas binarias con signo, ocho neuronas ocultas con tangente hiperbólica aproximada por saturación y una salida de margen. Los pesos enteros se ajustan en línea con la primera respuesta de una candidata nueva. La etiqueta indica si la CPU consiguió retirar al menos dos instrucciones de la secuencia validada. La red recibe el segundo byte de la instrucción y dos propiedades del campo ModRM. Sus entradas excluyen valores de registros, contenido de RAM y direcciones.

La salida permite aplazar una prueba fría de una forma SIMD nueva. Después de tres aplazamientos la siguiente visita apta vuelve a intentar la prueba mientras la pista siga presente. Una de cada ocho predicciones negativas repetidas para la misma entrada memorizada deja pasar la prueba para explorar. El intérprete sigue disponible en cada visita. Los planes que ya funcionan quedan fuera de esta decisión. Un reinicio o un cambio de modo desecha las pistas y el modelo. El entrenamiento es local a la sesión.

## Qué puede calcular

La CPU conserva la semántica exacta de las operaciones. Las series usan las mismas rutinas que el intérprete para aritmética de punto flotante, comparación, operaciones lógicas y transferencias de palabras. Las nuevas formas incluyen XORPS, ADDPS, MULPS, COMISS, MOVD y variantes de precisión, anchura y prefijo admitidas por el decodificador. Las lecturas se comprueban con su tamaño real. Una posible excepción de punto flotante sin máscara devuelve el control a la ruta ordinaria antes de modificar el estado.

Para cadenas lineales de copias y XOR se obtiene una expresión por registro sobre GF(2). Cada bit de la máscara representa un registro original que participa en el resultado. Los términos que aparecen dos veces se cancelan. El motor conserva el plan, vuelve a validar el código y calcula todas las salidas a partir del estado de entrada. Puede incluir una escritura final de 16 bytes en una página RAM habilitada después de validar los permisos, la alineación y la separación del código y de las tablas de páginas. Si el presupuesto permite solo un prefijo, se ejecuta únicamente ese prefijo.

Así, 32 XOR iguales con destino y fuente distintos, sin cambios intermedios de la fuente, pueden reducirse a una identidad. Con 31 XOR permanece un cambio. Ambos casos conservan el número de pasos del huésped. La simplificación se deriva algebraicamente y solo cubre las transformaciones representables. Los resultados aproximados de una red nunca se instalan en registros, banderas o memoria.

## Cómo comprobarlo

El [flujo ARM64](../../.github/workflows/laplace-131.yml) recupera los componentes fijados, aplica las versiones hasta la 130, incorpora esta candidata y comprueba sus huellas. Con la carpeta Prime de la 131 preparada, la prueba local se ejecuta con el comando siguiente.

```bash
bash etapa1/w131/probar.sh "$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
```

- [comprobar.cpp](comprobar.cpp) compara estados y huellas con la compilación escalar de la 130, cambia el código en la misma dirección, prueba prefijos recortados, revisa memoria y provoca una excepción real de punto flotante.
- [medir.cpp](medir.cpp) separa el efecto de la red del efecto de las operaciones exactas. Usa dos patrones controlados en 4.096 posiciones y dos bucles sintéticos. El segundo patrón invierte a mitad de prueba la asociación entre operación inicial y posibilidad de agrupar.
- [series_advisor.hpp](series_advisor.hpp) contiene el modelo. [cpu.patch](cpu.patch) lo conecta al procesador y [prime.patch](prime.patch) exporta las métricas.
- La serie de 8.192 casos adicionales recrea combinaciones observadas en el [perfil de Windows](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49410561424) y variaciones de control con operandos nuevos. El perfil conserva categorías y separaciones de instrucciones. La evaluación del tiempo hasta el instalador requiere un arranque completo de la candidata con la ISO de Windows.

## Diagnóstico

Los contadores se exportan en `cpu_topology.laplace_dispatch.series`. Se acumulan por procesador virtual.

| Campos | Qué miden |
|---|---|
| eligible_sites, predictions, deferred_once | Pistas SIMD adicionales, consultas al selector y aplazamientos iniciales |
| feedbacks, trained, recovered_delays | Observaciones con etiqueta, actualizaciones de la red y aciertos recuperados al reintentar |
| extended_steps, fp_declines | Pasos por las nuevas operaciones y devoluciones por excepciones de punto flotante potenciales |
| folds, fold_steps | Planes compuestos aplicados y sus pasos equivalentes del huésped |
| fold_outputs, fold_xors | Destinos XMM calculados y XOR necesarios para construir esos valores |

Los contadores de operaciones se solapan con los pasos agrupados. Sumar ambos duplicaría trabajo. Los contadores de rechazo miden oportunidades y no segundos.

## Pruebas de la candidata

La [ejecución en ARM64](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49465163310) corresponde al [código ensayado](https://github.com/guadalupejuan001-code/reverse-windows/tree/f91f84651a2b07cc69015513985666cf86520a10/etapa1/w131). La comparación diferencial cubrió 28.192 secuencias con dos niveles de privilegio. Pasaron también los seis pares de instrucciones del diagnóstico inicial y los casos de cancelación, código cambiado, escrituras rechazadas y división sin máscara.

### Decisiones de la red

Se alternan dos tipos de secuencias sintéticas con una y dos instrucciones admitidas. El patrón estable mantiene esa relación. El patrón invertido cambia qué forma admite la segunda instrucción. La comparación mide tiempos medianos de nueve repeticiones por opción después del calentamiento. Un valor negativo de ahorro representa más tiempo.

| Anfitrión | Patrón | Intentos fallidos sin red → con red | Aciertos sin red → con red | Ahorro de tiempo con la red |
|---|---|---:|---:|---:|
| arm64 | Estable | 2560 → 771 | 3072 → 3072 | 5.70 % |
| arm64 | Invertido | 2560 → 772 | 3072 → 3069 | 5.44 % |
| x86-64 | Estable | 2560 → 771 | 3072 → 3072 | 2.48 % |
| x86-64 | Invertido | 2560 → 772 | 3072 → 3069 | 2.80 % |

Tres oportunidades de agrupación se perdieron durante el cambio de patrón. El intérprete realizó el trabajo correspondiente. Las tasas de error de este experimento dependen de la distribución de candidatas.

### Bucles calientes

Se ejecutan las seis permutaciones de orden de las tres opciones tras el calentamiento. Las columnas miden la mediana en milisegundos. El selector solo interviene al evaluar un inicio nuevo. No se le atribuye la aceleración posterior de un plan ya admitido.

| Anfitrión | Caso | Sin series | Series exactas | Series y red |
|---|---|---:|---:|---:|
| arm64 | Mixto, 85.000 pasos | 23.953 | 6.208 | 6.197 |
| arm64 | XOR, 90.000 pasos | 5.613 | 2.278 | 2.285 |
| x86-64 | Mixto, 85.000 pasos | 32.270 | 23.518 | 23.787 |
| x86-64 | XOR, 90.000 pasos | 4.853 | 2.524 | 2.492 |

### Control Win64 de descompresión en x86-64

El control recorre 216 llamadas por ejecución con XPRESS Huffman, LZX y LZMS. Se hicieron tres rondas de 21 ejecuciones alternadas. Se descartó la primera medición de cada opción en cada ronda y se usaron las 18 mediciones restantes por opción. Las salidas coincidieron en todas las ejecuciones.

| Ronda | 130 (ms) | 131 sin red (ms) | 131 con red (ms) |
|---|---:|---:|---:|
| 1 | 2290.5 | 2327.0 | 2404.0 |
| 2 | 2237.0 | 2306.5 | 2349.5 |
| 3 | 2232.5 | 2312.5 | 2315.5 |
| Mediana conjunta | 2248.5 | 2310.5 | 2360.5 |

La candidata tardó un 4,98 % más en la mediana conjunta. El contador de consultas a la red marcó cero en todas las ejecuciones de este control, igual que los contadores de pasos extendidos y de cadenas simplificadas. Queda pendiente aislar el origen de esa regresión. El ensayo evalúa el códec y no determina el tiempo de un arranque con la ISO real ni el rendimiento en un teléfono.

Los [registros de ARM64](evidencia/arm64.txt), [x86-64](evidencia/x86-64.txt) y [descompresión](evidencia/codec.txt) permiten [recalcular las métricas](evidencia/verificar.py). El [control adicional](evidencia/codec.sh) acepta como argumento la carpeta Prime reconstruida.
