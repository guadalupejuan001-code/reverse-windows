# Windows Reverse 127 y Prime PC 10

La 127 continúa el [director de Laplace](../w125/README.md) y las [leyes con dos salidas](../w126/README.md). El perfil normal las activa. Windows Reverse usa el paquete independiente m127 con su propio disco.

## Transferencias en QRAM

En un carril de RAM, una escritura debe ser menor que una página. Con escritura por campo también debe ser menor que un fragmento de 1.024 bytes. Antes se intentaba un lote demasiado grande, se rechazaba y el intérprete ejecutaba un elemento. Esta secuencia se repetía hasta que quedaba una cola lo bastante corta.

Laplace pide el límite de escritura al mismo componente que aplica esa regla. Lo combina con la concesión vigente, el límite de página y el tamaño de cada elemento. Para REP MOVS y STOS elige un número entero de elementos que se puedan retirar juntos. Si quedan exactamente dos lotes y el último tendría un solo elemento, reserva dos para la cola. Las leyes de relleno de una página usan el mismo cálculo para el prefijo, conservando la última vuelta escalar.

El cambio se aplica a los carriles en modo activo. Las escrituras siguen verificando propiedad, permisos, páginas de código y tablas de páginas. Se conservan las restricciones de acceso a dispositivos, los límites de interrupción, la dirección de copia y el orden x86 de copias solapadas.

## Comprobación

El flujo de Windows ejecuta `bash etapa1/w127/probar.sh "$prime"` con el árbol restaurado de Prime en la variable `prime` y el directorio temporal en `RUNNER_TEMP`. La prueba de QRAM compara 288 combinaciones contra el intérprete, con elementos de uno, dos, cuatro y ocho bytes, ambas direcciones, destinos solapados y concesiones cortas. Comprueba además que un rechazo sobre una página vigilada mantiene intactos el estado y los datos.

La comparación de tiempo mide el resto de una transferencia de 8.192 bytes después del primer elemento, que prepara la traducción de páginas. Usa las mismas páginas y el mismo núcleo del huésped. Alterna los modos observación y acción en el mismo binario. Tras un calentamiento por modo se toman ocho tiempos por modo. Es una prueba aislada. La validación completa de Ubuntu y la prueba de descompresión del huésped se informan por separado.

El diagnóstico expone `cpu_topology.laplace_dispatch.sized_rep_batches` y `sized_rep_elements`. Cuentan únicamente lotes efectivos que se acortaron por el límite del carril y sus elementos. Estos últimos ya forman parte de `cpu_topology.ram_lanes.rep_elements`. Un elemento puede ocupar entre uno y ocho bytes. Los rechazos de carril tienen varias causas y se informan en `cpu_topology.rep_refusals.carril`.
