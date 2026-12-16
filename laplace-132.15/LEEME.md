# REVERSE Windows 132.15 · Laplace al mando de 16 carriles

## Resultado del 16 de diciembre de 2026

La candidata integró las decisiones conjuntas en la placa C06 y en Mundo X. En el arranque con la ISO de Windows 10, el control registró **cero transiciones conjuntas** y la candidata registró **74.450** en 30 minutos. Participaron las 16 vCPU a lo largo de la sesión. El grupo máximo fue de 13 y ningún grupo de Windows alcanzó las 16. En las pruebas dirigidas sí se comprobó el ancho completo.

En la pareja con coordinación adaptativa, la primera muestra de actividad en modo usuario llegó **68,427 s antes**. En la prueba con coordinador fijo, la candidata tardó **105,567 s más** hasta los 3.600 millones de pasos. La corrección funcional se reprodujo en ambas configuraciones. La mejora de tiempo depende del ensayo y queda pendiente confirmar su estabilidad en Android.

Las dos máquinas identificaron Windows 10, compilación 19041, en `windows_userspace`. Al cierre, las dos pantallas mostraban el logotipo y el indicador de carga. No se midió la llegada a la ventana de instalación ni se completó la instalación.

## Qué se corrigió

La 132.15 contaba un intento cuando varias vCPU compartían dirección de instrucción. Todavía faltaba demostrar que el código admitía una única ley de registros. En el teléfono se registraron 108.332 intentos sin histograma de motivos. En la reproducción de diagnóstico, 19.896 de 19.899 consultas de esa clase fallaron en la decodificación y tres en la comprobación de memoria. Es una muestra nueva y no permite reconstruir individualmente los 108.332 casos históricos.

Laplace conserva la ley común. Los carriles restantes tienen otra oportunidad bajo exclusión del bus. Se admiten bloques de registros y lecturas verificadas incluso con RIP distintos, además de los bucles MOVAPS y MOVNTDQ que el motor ya conocía. El cambio decisivo en esta ISO fue aceptar una vuelta final de 128 bytes y comprobar los dos fragmentos de una vuelta que cruza una página. La placa conserva la ejecución ordinaria para atómicas, E/S, interrupciones y efectos incompatibles. Se mantiene el mutex de la placa.

## Pareja adaptativa con la ISO real

A es 132.15 Deducción restaurada. B incluye la integración final. Cada VM empezó con su propio QSSD vacío. Los tiempos se cuentan desde el primer tramo de ejecución de la sesión. La columna de diferencia es B menos A.

| Hito | A, segundos | B, segundos | Diferencia, segundos |
|---|---:|---:|---:|
| ExitBootServices | 129,153 | 129,765 | +0,612 |
| 16 vCPU iniciadas | 328,376 | 332,175 | +3,799 |
| Primer Identify NVMe aceptado | 935,468 | 921,009 | −14,459 |
| Primer comando xHCI aceptado | 1.005,932 | 991,847 | −14,085 |
| Primera lectura NVMe aceptada | 1.017,016 | 1.003,776 | −13,240 |
| 15.000 millones de pasos | 1.566,815 | 1.530,648 | −36,167 |
| Primera muestra en CPL3 | 1.786,782 | 1.718,355 | −68,427 |

Se consultó la máscara de procesadores en modo usuario al final de cada ventana de unos 5 ms. El tiempo marca la primera muestra positiva. Puede haber ejecuciones breves entre muestras. A esa altura el proceso de control acumulaba 1.764,349 s de CPU y la candidata 1.635,872 s, un 7,28 % menos. Habían retirado 15.556.702.247 y 15.471.272.329 pasos respectivamente. El registro de CPL3 permite comparar el mismo tipo de actividad de Windows, sin exigir la misma trayectoria de instrucciones.

| Medición a los 30 minutos | A | B |
|---|---:|---:|
| Pasos de huésped | 15.587.899.244 | 15.799.009.422 |
| Segundos de CPU del proceso en la última muestra de hitos | 1.776,232 | 1.711,559 |
| Intentos por RIP | 11.477 | 80.916 |
| Intentos de la segunda fase | No disponible | 80.909 |
| Transiciones aceptadas | 0 | 74.450 |
| Pasos en transiciones conjuntas | 0 | 71.108.530 |
| Pasos proyectados por ley de relleno | 0 | 71.108.367 |
| Pasos ejecutados en columnas | 0 | 163 |
| Bytes lógicos de relleno conjunto | 0 | 827.442.816 |
| Máscara acumulada / ancho máximo / grupos completos | 0 / 0 / 0 | 0xffff / 13 / 0 |

En B, el filtro de registros siguió descartando 80.901 casos por decodificación y 15 por memoria. La segunda fase aceptó 74.450 de 80.909 propuestas y descartó 6.333 por decodificación, 47 por memoria y 79 por vencimiento. Sus consultas pueden proceder de una propuesta ya descartada por el primer filtro. Los contadores de ambas fases tienen denominadores distintos.

El trabajo conjunto cubrió **el 0,45 % de los pasos de la candidata**. El total de pasos a tiempo igual aumentó un 1,35 %. El anfitrión pagó la validación y publicación en QRAM, las operaciones por columnas, la coordinación y todo el trabajo restante. Los rellenos también tenían una ruta individual en la base. El contador de pasos proyectados no mide el ahorro incremental.

En ambos lados, PnP leyó 48 nodos. NVMe y xHCI indicaron problema 0, la GPU indicó problema 1. Los registros conservan dos solicitudes administrativas NVMe rechazadas y una transferencia de control USB con STALL. No hubo reinicios ni bugcheck confirmado. Las capturas finales están en `iso/final/A-pantalla.png` y `iso/final/B-pantalla.png`.

## Control de coste con coordinador fijo

Esta pareja usó una sola CPU lógica del anfitrión, de forma secuencial, mientras seguía el ensayo largo sobre otras CPU. Ambas variantes usaron el coordinador de bus compartido. El corte fue por pasos.

| Tramo | A, segundos | B, segundos | Diferencia, segundos |
|---|---:|---:|---:|
| Inicio a 16 vCPU | 315,216 | 406,546 | +91,330 |
| 16 vCPU a 3.600 millones de pasos | 62,817 | 77,054 | +14,237 |
| Inicio a 3.600 millones de pasos | 378,033 | 483,600 | +105,567 |
| CPU del proceso, tramo posterior a 16 vCPU | 62,810 | 70,194 | +7,384 |

La candidata tardó un 27,93 % más en total. La mayor diferencia ya existía antes de que se registrara una transición conjunta. El tramo posterior a 16 vCPU también fue más lento, un 22,66 % de reloj y un 11,76 % de CPU. En este ensayo B aceptó 72.302 grupos y proyectó 68.807.783 pasos. Queda una regresión observada con esta configuración. No se aisló cuánto proviene del cambio de código y cuánto de la variación del anfitrión.

En el ensayo adaptativo el controlador eligió sus modos por separado. El control registró 552.674.886 pasos con varios trabajadores y B registró 109.214.281. Se midió una pareja por configuración, en condiciones de carga compartida, sin repetir con afinidades invertidas. Una atribución causal de los 68,427 segundos a los carriles requeriría más repeticiones y aislar la política de coordinación. La comparación principal conserva el comportamiento adaptativo de la aplicación sin las señales térmicas de Android.

## Procedencia y reproducción

Se utilizó el motor nativo de REVERSE Windows con `AndroidBootSession`, en Linux x86-64, AMD EPYC 9V74 y GCC 14.2.0 con O3. El JIT para ARM64 estaba inactivo. En la prueba larga se ejecutaron ambas variantes simultáneamente. A usó las CPU 4 a 7 y B las CPU 0 a 3. El ensayo fijo usó la CPU 8. Se conservaron la QRAM por semilla 0 de 64 GiB lógicos con bus de 512 bits de esta revisión, sin desbordamiento a disco, USB 3, TPM y NVMe de 2 TB. Se mantuvo Laplace en modo Act.

- Medio de arranque verificado, `Win10_22H2_Spanish_Mexico_x64v1.iso`, de 5.827.438.592 bytes. Se obtuvo de las réplicas identificadas en las referencias del proyecto y se comprobó contra la huella de su prueba anterior. SHA-256 `bf02c401644a4a9249ee206faa9fd1691f4ec18bb37a9ea4ffe5c010dc147492`.
- Paquete de origen del control, `REVERSE-Windows-132.15-Laplace-Deduccion.zip`. SHA-256 `f081748788e960c92868d67f21944fda59d442ece00ba917662e15933dc68b55`. La referencia de Mundo X del APK del teléfono difiere de la base Git de la que parte el ZIP. El control se reconstruyó aplicando los parches del ZIP. No se certifica identidad con el binario del teléfono.
- Revisiones locales de la candidata reconstruida, Prime `5f25ce657db876251ac65afea1eb1a4e10ba4194` y Mundo X `e78b9f0ccef9d598379ad2adb47533cb10d73985`. Son identificadores de los árboles de trabajo reconstruidos. El commit de la rama de entrega se asigna aparte. No se incluye una APK nueva.

Dentro de `laplace-132.15/`, ejecutar `sha256sum -c SHA256SUMS` y `python3 -B preparar.py`. Quedan disponibles el control en `base` y la candidata en `lab/Prime`. La compilación y las pruebas se explican en [INTEGRACION.md](INTEGRACION.md). La rama publica las fuentes extraídas y los parches. Excluye los ZIP históricos anidados, la ISO, el diagnóstico privado del teléfono, los discos del huésped y los volcados de memoria.

| Ubicación | Contenido |
|---|---|
| [DIAGNOSTICO.md](DIAGNOSTICO.md) | Investigación del contador original y reproducción intermedia. |
| [PRUEBAS.md](PRUEBAS.md) y `pruebas/` | Resultados de coherencia, micropruebas por par, tiempo de CPU y validación. |
| `Prime/`, `componentes/` y `parches/` | Fuentes integradas y diferencias aplicables al control restaurado. |
| `bench/` | Banco de arranque, pruebas y scripts de extracción de métricas. |
| [Comparación adaptativa](iso/final/comparacion.csv) y [comparación fija](iso/fijo/comparacion.csv) | Hitos de reloj y CPU, con el detalle en los archivos de cada carpeta. |
| `iso/diagnostico/` | Ensayo de 600 s de la revisión intermedia y sus parches. No aplicar estos parches a la candidata final. |

En la pareja adaptativa y en la intermedia se usó el marcador `detener` para cortar al tiempo elegido y guardar el diagnóstico final. El banco heredado escribe `screen_observed` al ver ese marcador. El resumen lo identifica como `manual_time_cut` para evitar confundirlo con detección visual. En las huellas de ejecutables, `builds/C/run` es la candidata final presentada como lado B. La revisión intermedia se compiló antes en `builds/B/run`.
