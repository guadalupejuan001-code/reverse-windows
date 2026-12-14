# Windows Reverse 129 · Laplace en el arranque de Windows

El paquete Android ARM64 termina en `.m129`. Puede convivir con `.m128` y mantiene su propio QSSD. El perfil predeterminado usa Laplace en modo activo. Para reproducir el ensayo se elige la ISO local de Windows 10 x64 es-MX y el instalador USB 3 con UEFI.

## Qué cambió en Prime y Mundo X

La 128 buscaba llamadas de descodificación en modo usuario x64, a nivel de privilegio 3. Los dos cargadores observados leen y descomprimen partes de `sources/boot.wim` antes de abandonar UEFI, a nivel 0. La 129 conserva la ruta de usuario y añade estos pasos al flujo de arranque.

1. Prime abre la ISO de solo lectura. El índice localiza en el sistema de archivos los recursos LZX independientes del WIM. Aprende los inicios de bloque a partir de las lecturas del medio. Si los primeros 16 bytes se dividen entre lecturas, solo une tramos contiguos.
2. Tanto el intérprete como la traducción ARM64 detectan una llamada Win64 candidata. Solo la placa, con el bus de control, lee memoria para autorizarla. Se verifican huellas de la función y del llamador, el retorno, los argumentos, el tamaño real, los permisos y los posibles solapamientos físicos.
3. Se vuelve a leer la entrada de la ISO, comprobando la identidad del archivo antes y después. La longitud y cada byte comprimido deben coincidir. Esta condición también rige para los resultados almacenados.
4. Al principio Windows ejecuta la rutina y Laplace calcula su propia salida en un búfer privado. El motor contrasta los bytes de salida, el resultado de la llamada, la pila, la longitud devuelta y 512 bytes del descriptor. Se necesitan cuatro coincidencias por espacio de direcciones, función, punto de llamada, objeto y clase de bloque. Los bloques de 32 KiB y los más cortos se validan por separado.
5. Una vez confirmado el contexto, Laplace entrega el resultado LZX o recupera una salida idéntica del almacén acotado de la 128. Se comprueban todas las páginas antes de escribir. Se actualizan los bytes de destino y los cuatro bytes de longitud, RAX, RSP y RIP. Después de 63 respuestas, Windows vuelve a ejecutar la llamada para un nuevo cotejo. Un desacuerdo bloquea ese contexto y descarta los resultados almacenados.
6. Si falla una condición previa, se ejecuta el código del huésped. Las comprobaciones de firmas de Windows conservan su recorrido.

## Cómo interpretar el diagnóstico

| Campo | Qué indica |
| --- | --- |
| `cpu_topology.boot_wim_indexed` | Entradas del índice de bloques. Incluye recursos que el cargador puede dejar sin descomprimir. |
| `cpu_topology.laplace_codec.wim_entries` | Llamadas candidatas detectadas. |
| `wim_observed` | Llamadas que ejecuta Windows para las comprobaciones iniciales o periódicas. |
| `wim_confirmed` y `wim_verified` | Contextos habilitados y verificaciones periódicas superadas, respectivamente. |
| `wim_blocks` y `wim_bytes` | Respuestas de Laplace y bytes descomprimidos entregados al cargador. |
| `wim_partial_blocks` y `wim_partial_bytes` | Subconjunto de respuestas menores de 32 KiB. |
| `wim_reused` y `wim_reused_bytes` | Subconjunto recuperado por coincidencia exacta. Puede incluir bloques cortos. |
| `wim_stores` | Inserciones en el almacén de resultados. |
| `wim_declined` | Candidatas cedidas a Windows antes de contestar. Incluye `wim_misses` y `wim_code_misses`. |
| `wim_invalidated` y `mismatches` | Contextos revocados y discrepancias del motor de códecs. |
| `wim_saved_steps` | Estimación por bytes de las muestras de cada contexto. Se excluye del total de pasos ejecutados. |

Al cerrar las llamadas, las candidatas se reparten entre observadas, resueltas y declinadas. Cada respuesta cuenta un paso de la VM. El total de respuestas de todos los códecs es la suma de `laplace.steps.codec_fresh` y `laplace.steps.reuse`. Los contadores históricos de muestreo de usuario siguen siendo independientes.

## Reproducción y límites

La integración parte de la 128. El flujo de compilación restaura Prime y aplica primero los parches de carriles. Después ejecuta `aplicar-pc.sh` y verifica el árbol de Prime `46eddb93cea036c954841a98bf782dd15b4fe821` y la revisión de Mundo X `d16be47d49162bdb553ec3dca5787e28137716c8`. El identificador de commit de Prime puede variar por los metadatos de la restauración. El árbol y las diez huellas de `fuentes-iso.sha256` fijan el contenido.

- [Arranque con la ISO de Windows 10 en ARM64](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49335985710). QSSD de 2 TB nuevo, sin pulsaciones. El banco busca la pantalla inicial del instalador.
- [Comparación hasta ExitBootServices](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49337825062). Tres pares de arranques del mismo equipo. Un séptimo ensayo usa una CPU de observación fijada por separado para que Windows ejecute todas las llamadas admisibles.
- `bash etapa1/w129/probar.sh "$prime"` con `RUNNER_TEMP` definido ejecuta las pruebas de director, QRAM, control, índice, dos llamadas Win64 sintéticas y la comparación 128/129 en modo usuario. `fixture.py` sustituye las huellas exclusivamente en una copia temporal de pruebas y usa código de ensayo propio. Se provocan dos discrepancias para comprobar la revocación.

El alcance comprobable es el cargador de la ISO es-MX de 5.827.438.592 bytes, SHA-256 `bf02c401644a4a9249ee206faa9fd1691f4ec18bb37a9ea4ffe5c010dc147492`. Otros cargadores, formatos, archivos fragmentados o proveedores Android que no permitan verificar el archivo pueden quedar en la ruta normal. Llegar a la pantalla inicial de Setup deja pendientes la selección del disco, la aplicación de install.wim y el primer arranque desde NVMe.
