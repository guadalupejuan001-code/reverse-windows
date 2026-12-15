# Laplace 132.11 en Prime y Mundo X

Esta revisión parte de la [132.10](../w132j/README.md) y mantiene su reparto del bus, el presupuesto por despacho y la validación de las entradas, las banderas y la memoria. El [script de integración](aplicar-pc.sh) y el [manifiesto](fuentes.sha256) reconstruyen el árbol de Prime `f59dcb93a90dcdc79ac753406fe139417d65391a` y Mundo X `e0569557dcf7497201ed57e2697fd909b2b268b6`.

## Coste por consulta

La 132.10 llegó a la primera captura del instalador en 82 min 30 s. La referencia histórica de la 130 tardó 80 min 30 s. Con la 132.10 hubo 863 938 300 consultas de bloques y otras 466 732 236 consultas aplazadas dentro de cadenas. Incluso cuando había que esperar, la disposición anterior separaba los campos de identificación del contador de espera.

En [Mundo X](cpu.patch) la dirección, las longitudes, la espera y el comienzo de los bytes quedan juntos y alineados a 64 bytes. Para una longitud n entre 4 y 8, se comparan los primeros y los últimos cuatro bytes. Para n entre 9 y 16 se comparan los primeros y últimos ocho. Los dos segmentos cubren todos los bytes y ambos terminan dentro del intervalo. Las demás longitudes conservan la comparación completa. Se valida el código antes de reutilizar cualquier valor.

[La prueba de límites](verificar-bloques.py) extrae las funciones de la fuente integrada y compara la igualdad inicial y los cambios en cada posición, con distintas alineaciones. La [ejecución de x86-64](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49637104725) completó [265 216 comprobaciones](evidencia/comparacion-x64.txt) con AddressSanitizer y UndefinedBehaviorSanitizer, y [384 comparaciones SMP](evidencia/smp-x64.txt) con 16 vCPU.

## Optimización guiada por perfil

El [ensayo ARM64](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49637480211) compila el motor con GCC y contadores atómicos. En una sesión independiente lo ejecuta con el mismo medio hasta alcanzar 2 700 millones de pasos o 20 minutos. Se conservan las huellas de los contadores y las dos compilaciones. [El script de compilación](perfil.sh) vuelve a construir el motor con las frecuencias observadas y mantiene la optimización normal para funciones sin muestras.

El proceso de medición arranca después de cerrar el anterior. Usa una sesión recién creada con su propia memoria y su propio disco. La 130 de control conserva la configuración de compilación ordinaria del banco. El resultado compara las dos compilaciones completas, incluido el perfil en la candidata. El perfil de GCC es específico de este banco y no se distribuye como un perfil de Android.

La [receta completa](https://github.com/guadalupejuan001-code/reverse-windows/blob/944f59fee3338d221487a98c10b6ad40cf5de351/.github/workflows/w132-iso.yml) fija el orden de los dos arranques, el medio, los indicadores y el criterio de finalización.

### Verificación previa

En ARM64 se repitieron las [4 096 secuencias](evidencia/cadenas.txt) y las [384 comparaciones de reparto](evidencia/equipo-arm64.txt). La prueba independiente del comparador y la validación de las cadenas se compilaron sin los perfiles del banco. El ejecutable medido en la ISO se compiló con el perfil.

El arranque que reunió los contadores duró 1 134 s de reloj entre el inicio y el fin del proceso. El último registro del motor fue de 1 132 662 ms y 2 700 046 974 pasos. El proceso de medición se inició a las 20:45:23 UTC del 15 de diciembre de 2026 con un ejecutable de SHA-256 `52a90b1034a5a77c8907c55f2ea876708ef0aacd67a426157451789398229f16`. La referencia usa el mismo GCC 13.3.0 y el mismo anfitrión Neoverse N2 de cuatro núcleos, sin la fase de perfil.

## Resultado con Windows 10

El [arranque con la ISO de Windows 10 x64 22H2 es-MX](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49637480211) llegó a los controles de idioma a los **63 min 30 s**. La 130 en ese mismo equipo tardó **82:30**. La diferencia entre las primeras detecciones fue de **19:00** (23,03 % menos). Son 17 minutos menos que la 130 histórica y 23 menos que la 132.9.

Los tiempos se expresan en minutos y segundos. La columna «Sin ceros» elimina el llenado de ceros de los pasos directos y del total.

| Versión | Salida UEFI | Modo usuario | Instalador | Resolución directa | Sin ceros |
| --- | ---: | ---: | ---: | ---: | ---: |
| 130 histórica | 2:41 | 20:30 | 80:30 | 13,95 % | menos de 0,01 % |
| 132.9 | 2:50 | 22:25 | 86:30 | 18,98 % | 6,34 % |
| 132.10 | 2:53 | 20:09 | 82:30 | 21,38 % | 7,80 % |
| 130 · control de 132.10 | 2:45 | 21:30 | 79:30 | 13,36 % | menos de 0,01 % |
| 132.11 | 2:16 | 15:30 | 63:30 | 20,79 % | 6,65 % |
| 130 · control de 132.11 | 2:50 | 21:30 | 82:30 | 13,15 % | menos de 0,01 % |

Las primeras dos filas son históricas. Las otras cuatro corresponden a dos comparaciones independientes, una con [132.10](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49616536885) y otra con 132.11. Cada candidata arrancó antes que su control, en el mismo equipo y con discos nuevos. La 132.10 siguió tres minutos por detrás de su control. Se midió una vez cada compilación, sin estimar la variabilidad ni el beneficio aislado de cada cambio.

La 132.11 ahorró seis minutos hasta el modo usuario y otros trece entre ese hito y el instalador. El último fotograma sin los controles y el primero con ellos acotan la llegada a la pantalla de instalación entre 62:30 y 63:30 para la 132.11, y entre 81:30 y 82:30 para su control. La diferencia queda entre 18:00 y 20:00 con esa cadencia. El PNG de la 132.11 coincide byte por byte con el de su control y el de la 130 histórica. Se detuvo la máquina sin hacer clic. No se ha medido una instalación completa ni una APK en el teléfono.

El perfil se obtuvo por separado en 18 min 54 s. Si se carga su generación a un solo arranque, el total es de 82 min 24 s antes de incluir la compilación. La mejora cronometrada corresponde al ejecutable ya compilado. El perfil de GCC solo se usó en la candidata 132.11 del banco de Windows.

## Qué cambió en el trabajo del anfitrión

La 132.9 necesitó 198 397 573 pasos menos que la 130 histórica. El [tiempo medio por paso](evidencia/tiempo_por_paso.csv), incluidas las esperas, aumentó de 124,12 a 134,05 ns. Al ritmo de la 130, la diferencia en pasos habría ahorrado 24,6 s. El cambio de ritmo añadió 384,6 s. La media de la 132.11 fue 101,52 ns. La métrica incluye todas las rutas de la máquina. En las muestras específicas de Éter, el tiempo pasó de 639,34 ns por paso en la 132.9 a 459,87 ns en la 132.11.

La 132.11 reutilizó 426 246 164 decisiones nativas y aplazó 454 903 788 consultas en cadenas. Las materializaciones de banderas bajaron de 1 162 154 342 a 910 158 859. La 132.11 resolvió directamente 7 803 846 140 de 37 530 409 497 pasos, todavía por debajo del objetivo del 90 %.

[La actividad por mecanismo](evidencia/actividad.csv) conserva las reducciones además de los aumentos. Los pasos resueltos en cadenas bajaron de 486 507 513 a 407 620 791. Fuera del llenado de ceros hubo 3 842 123 pasos directos menos, en un arranque con 1 185 606 594 pasos totales menos. [Alrededor de 37 530 millones](evidencia/trabajo_comparable.csv) la 132.11 ya llevaba más pasos directos sin ceros que ambas capturas vecinas de la 132.9. La inducción sigue en cero. Los recuentos de cada arranque dependen de la secuencia de trabajo.

## Comprobaciones y límites

- En los 4 096 programas idénticos de cadenas hubo 2 824 260 pasos resueltos en ambas revisiones. Las consultas bajaron de 1 453 825 a 1 156 932.
- En la [comparación con el intérprete](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49656606723), 20 000 programas dieron 60 000 comparaciones sin diferencias. Hay resultados [con cadenas de memoria](evidencia/maquina-on.txt) y [sin ellas](evidencia/maquina-off.txt). Se usaron otras semillas para generar un perfil de CPU independiente.
- En la 132.11 las 16 vCPU dieron respuestas y hubo cero pasos por encima del límite de reparto. Se procesaron 3 048 bloques WIM con 46 verificaciones, sin discrepancias observadas ni parada de Windows.
- Se conservan los [cuatro rechazos de dispositivo](evidencia/dispositivos.csv) que ya aparecían en la 130. El registro [por solicitud](evidencia/rechazos.csv) contiene tres rechazos NVMe y dos entradas para la misma solicitud de descriptor USB 0x03EE. El efecto sobre el tiempo no se aisló.

[Los datos de arranque](evidencia/arranques.csv), [las dos parejas](evidencia/resultados.json) y [las huellas de procedencia](informe/origen.json) identifican las ejecuciones. En el paquete consolidado, [el verificador](informe/verificar.py) lee los quince archivos originales, valida sus SHA-256 y reconstruye las tablas y el visor. [La guía](informe/LEEME.txt) describe el procedimiento sin conexión.
