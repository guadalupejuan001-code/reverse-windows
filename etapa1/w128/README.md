# Windows Reverse 128 · Laplace en Prime PC 10 y Terminal X

El perfil normal activa Laplace al arrancar. El paquete m128 tiene disco propio y puede convivir con m127. La rama conserva las instrucciones de reconstrucción de la 127 con sus fuentes fijadas.

## Quién decide

Las 14 familias de CPU agrupan instrucciones para medirlas. Los cinco caminos del selector de la 127 siguen compitiendo por rendimiento en cada punto de ejecución. La 128 añade un control común en las entradas a los operadores, incluso cuando los invoca otra parte de la placa. El estado de aprendizaje pertenece a cada vCPU. El coordinador interviene entre turnos de los trabajadores.

| Señal | Decisión | Límite |
| --- | --- | --- |
| Rechazos repetidos en barrido, desplazamiento, copia, escritura en serie, rotación afín, suma PE, SHA-256, MULX/ADX o proyección | Espaciar los intentos opcionales por sitio desde el tercer rechazo | Hasta 15 visitas, con reintento ante una concesión mayor. Una concesión inferior a 32 pasos sigue el camino habitual |
| REP, ceros, filas de CI, contadores y Éter ARM64 | Mantener sus comprobaciones específicas, registrar intentos y retiros | El controlador común nunca difiere directamente estas cinco entradas. El selector previo conserva sus reglas cuando compiten varios caminos |
| 64 rechazos seguidos de contador simple o vector de registros en un camino | Probar una de cada ocho oportunidades sin evidencia positiva | Un acierto reabre la ruta. Se mantienen los sitios con evidencia y los reintentos del selector |
| Presión en carriles que sí avanzan | Acortar a la mitad el turno exclusivo ordinario, con mínimo de 32 pasos, y dejar que disminuya la presión | Nunca se amplía el turno. Si el bus cambia de dueño durante la entrada al carril se reintenta una vez |
| Trabajo pendiente en NVMe tras una transferencia | Acortar el turno de CPU a 512, 256 o 128 pasos por CPU para volver al disco | Cuatro comandos y 1 MiB como máximo por servicio. Si la cola deja de avanzar se restaura el turno |
| Ventanas de ejecución que exceden su tiempo en más de un octavo | Al acumular dos excesos, estimar el trabajo por ventana y abrir un punto de servicio anticipado para red y audio | Como máximo uno por ventana. Conserva el plazo original y el total de pasos. El indicador baja en ventanas normales |
| Hipótesis de descompresión que ya produjo los bytes correctos | Probar primero ese formato con la misma función, espacio de direcciones y posiciones de argumentos | Siguen siendo obligatorias cuatro coincidencias y la prueba periódica del huésped. Los datos se vuelven a descodificar |

Los operadores producen el estado y los bytes reales. El aprendizaje no predice valores de memoria ni respuestas de dispositivos. Una operación que ya bloqueó al anfitrión debe volver antes de que Laplace pueda actuar. Las IRQ, el orden de memoria, los permisos, la autenticación, los límites de página y los cambios de código conservan sus comprobaciones.

## Reutilización exacta de bloques

La entrada de resultados ya está conectada a XPRESS, LZX y LZMS para bloques independientes. Un primer indicio conserva una huella de ocho bytes mezclada con el tamaño y el formato. Si vuelve a aparecer, Laplace puede guardar los dos búferes de una descodificación válida. Una huella coincidente nunca basta para devolver datos. Se comparan todos los bytes comprimidos con la entrada guardada, la longitud de salida, el formato, CR3 y la dirección de la función. El código, los permisos y los destinos se verifican como en una descodificación nueva. Se mantienen las verificaciones periódicas por el huésped.

El límite por vCPU es de 32 resultados y 640 KiB de capacidad combinada en búferes de entrada y salida. Las entradas antiguas se expulsan en orden. Al cambiar de modo de Laplace, reiniciar, desactivar los códecs o detectar una discrepancia se vacían los búferes. El consumo máximo conjunto de dichos búferes con 16 procesadores es de 10 MiB. Conseguir un acierto depende de que haya repeticiones reales.

Una llamada que Laplace responde cuenta como un solo paso. El diagnóstico distingue `laplace.steps.codec_fresh` de `laplace.steps.reuse`. Ambos forman `ether_coverage.codec_steps`. Las estimaciones de ahorro se conservan aparte.

## Trabajo adicional en CPU

Los lotes de registros admiten 47 códigos de operación adicionales, con 55 formas al distinguir los prefijos de movimientos y operaciones lógicas PS y PD. Incluyen empaquetado, desempaquetado, aritmética con saturación, productos, promedios, mínimos y máximos, suma de diferencias y desplazamientos por registro. Comparten las operaciones enteras del intérprete. Las formas con memoria, MMX o punto flotante escalar quedan fuera de esta extensión. Las dos formas precisas F3 0F 1E FA y FB se contabilizan como las NOP de CPU-04 en este modelo de CPU. Esta corrección solo afecta la clasificación.

## Verificación y diagnóstico

Ejecutar `bash etapa1/w128/probar.sh "$prime"` sobre el árbol de Windows reconstruido por el flujo, con `RUNNER_TEMP` definido. Se compara el mismo huésped Win64 y 24 bloques de wimlib en 127 y 128, con una ejecución inicial de calentamiento por versión y tres mediciones por versión. Se valida todo el contenido de salida. El flujo también ejecuta el huésped de MSI-X con 13 lecturas adicionales y verifica los datos y las respuestas de la cola.

El diagnóstico incluye `cpu_topology.laplace_dispatch.governor`. Los contadores de `operators` describen llamadas, algunas anidadas. No se suman entre sí ni a los pasos de la VM. `simd_extra` es una parte de los pasos SIMD. `cold_skips` cuenta intentos aplazados. `lane_reentries`, `bus_limits`, `io_limits`, `split_windows` y `early_polls` indican acciones concretas. Una mejora de tiempo requiere comparar el mismo trabajo. Estas pruebas no reproducen una instalación completa desde una ISO de Windows 10.
