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
