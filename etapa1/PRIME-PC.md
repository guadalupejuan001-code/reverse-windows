# Prime PC 10

Prime PC emula una placa x86-64 en Android ARM64. La APK está vacía de sistemas invitados. El usuario elige el medio de arranque. El firmware UEFI de Prime y Mundo X ejecutan el código que contiene el medio.

## Uso

1. Abre **Comprobar placa** para ejecutar el diagnóstico sin un sistema instalado. La primera prueba crea un QSSD vacío si hace falta. Un disco existente se abre en lectura durante el diagnóstico. En **Ver resultados** deben aparecer 27 comprobaciones correctas. El arranque de la ISO queda sin evaluar hasta elegir un medio.
2. Usa **Elegir ISO** para seleccionar un archivo local legible con acceso aleatorio. Si el proveedor en la nube devuelve un flujo sin tamaño, guarda el archivo en Descargas. El acceso a la ISO es de solo lectura.
3. Pulsa **Arrancar desde ISO**. El instalador elegido controla la partición y el formato del QSSD. Elige el destino con cuidado si ya tienes datos en el disco.
4. Apaga el invitado con sus propios controles. Cuando termine, en **Panel** pulsa **Expulsar**. Esto quita la selección del archivo. El archivo original queda en su ubicación.
5. Pulsa **Arrancar desde QSSD** para un encendido sin USB. El firmware consulta BootNext y las entradas activas de BootOrder. Si no encuentra un archivo en las rutas registradas, busca EFI/BOOT/BOOTX64.EFI en la partición EFI. Un disco sin cargador devuelve un aviso.
6. **Guardar JSON** exporta el último diagnóstico. En Android 10 y posteriores se guarda en Descargas/Prime-PC. La sección de pruebas permite consultar los resultados sin abrir el JSON.

En la consola hay pantalla de vídeo y un puerto serie COM1. El botón **Teclado** abre el teclado del teléfono. Desplaza la fila inferior para acceder a las teclas de función. Con **Ratón** activado, desliza para mover el puntero, toca para el clic izquierdo o mantén pulsado para el derecho. Con esa opción desactivada se puede ampliar y desplazar el vídeo. En **Apagar**, elige **Pulsar botón ACPI**. El sistema que instalaste decide cómo responder. Si todavía no habilitó el evento, puede seguir en marcha. Espera a que finalice el apagado antes de expulsar el medio. Reserva **Forzar…** para una máquina bloqueada. Requiere confirmación y se pueden perder escrituras pendientes en el invitado.

## Perfil de placa

| Elemento | Configuración |
| --- | --- |
| Procesador | Mundo X x86-64, 8 núcleos y 2 hilos por núcleo |
| QRAM | 64 GiB lógicos, semilla 0, bus de 512 bits, sin desbordamiento a disco |
| Almacenamiento | Un QSSD NVMe de 2 TB decimales con persistencia local |
| Arranque | UEFI x64, USB 3 xHCI de solo lectura y QSSD con GPT y partición EFI FAT |
| Gráficos | Consola de firmware, GOP, C08 PCI y backend de gráficos de Prime |
| Entrada y periféricos | Teclado UEFI y PS/2, ratón relativo, COM1, virtio-net con NAT saliente y virtio-snd |
| Motor | Éter, Laplace en modo activo y servicio de compresión para clientes compatibles |

La topología invitada tiene 16 procesadores lógicos. Al encender, el firmware arranca uno. El código del medio pone en marcha los otros mediante interrupciones de arranque (SIPI). Un instalador que use una sola CPU puede dejar las otras 15 en espera. La memoria residente depende del margen disponible en Android. El espacio lógico del QSSD se materializa según se escribe y depende del almacenamiento disponible.

Las imágenes híbridas con GPT válida y cargador EFI x64 estándar se exponen con sus sectores originales. Con otros medios El Torito se usa una unidad de instalación de solo lectura que incluye la ESP y una vista exFAT del árbol de archivos si está disponible. Una ISO que sólo guarda su cargador en la imagen FAT de El Torito también puede arrancar desde esa ESP. Un invitado que dependa de una vista óptica exacta puede necesitar soporte adicional.

El firmware selecciona rutas de archivo de hasta 123 unidades UTF-16. Admite rutas de disco GPT y archivos EFI locales. Esta variante no ofrece arranque de BIOS heredada, PXE ni firmware para invitados ARM. La compatibilidad de cada sistema depende del cargador, las instrucciones y los servicios que utilice, así como de sus controladores. El dibujo 3D de la C08 requiere un controlador compatible del invitado. Las pruebas de placa no certifican una instalación completa.

Prime PC 10 usa el paquete independiente `com.reversewindows.android.eter.primepc10`. Empieza con su propio disco. Si tienes datos en Prime PC 9 o una versión previa, conserva esa aplicación. Borrar los datos o desinstalar Prime PC elimina su propio QSSD. La firma de las compilaciones de CI es de prueba y puede cambiar en una nueva ejecución. Conserva los datos importantes fuera del dispositivo de prueba.

## Cómo usa la PC los procesadores del teléfono

La ruta de arranque de USB y la de QSSD activan automáticamente el reparto entre hilos si hay capacidad para dos o más. Al encender, la PC consulta la afinidad que permite el anfitrión. Si la consulta falla, usa la concurrencia que comunica la plataforma. El máximo es de 16 hilos, contando al coordinador. El grupo crece según la demanda. La capacidad de Android cambia con la carga y la temperatura.

Los bloques de registros independientes y las lecturas de memoria que el motor puede validar tienen prioridad. Las operaciones atómicas, los accesos a dispositivos y las escrituras visibles para otros procesadores conservan el orden del bus. En un reparto normal, el planificador compara los pasos completados en privado y el trabajo total. Si la parte privada queda por debajo del 25 % en dos repartos consecutivos, el coordinador atiende hasta 64 rondas de trabajo compartido antes de volver a probar. En cada ronda los bloques independientes conservan la opción de usar varios hilos. Cuando Laplace reconoce una espera sobre memoria puede apartar la CPU hasta que el dato cambie, llegue una interrupción o venza el plazo de revisión.

Si una operación compuesta de Laplace utiliza únicamente registros y admite ejecución ordenada, el motor puede soltar el bloqueo del bus y calcular con una copia privada. Antes de publicar el resultado comprueba la dirección de ejecución, el registro CR3, la compuerta A20, la generación de traducción de páginas y la versión de la página de código. Ante cambios se descarta la copia. La última iteración vuelve a la CPU y conserva los indicadores y el salto que debe ver el invitado. Las operaciones con acceso a datos en memoria conservan sus propias reglas de sincronización.

En **Ver resultados**, compara los procesadores iniciados y el pico de hilos que avanzaron durante el mismo reparto. El JSON permite distinguir qué hizo cada parte.

| Campo | Interpretación |
| --- | --- |
| `cpu_topology.started` | Procesadores virtuales iniciados por el firmware y el invitado |
| `host_workers_capacity` | Límite de hilos al arrancar, incluido el coordinador |
| `host_workers_peak_dispatch` | Máximo de hilos que completaron trabajo en un mismo reparto. Puede marcar cero si bastó la CPU de arranque |
| `multi_worker_guest_steps` | Pasos de repartos con más de un hilo activo. Incluye pasos con el bus compartido |
| `parallel_register_steps`, `parallel_ram_steps`, `worker_private_steps` | Actividad de los bloques independientes y de las secciones ejecutadas fuera del bloqueo general |
| `laplace_private_steps`, `laplace_private_conflicts` | Pasos de Laplace calculados fuera del bus y resultados descartados. Los pasos están incluidos en `worker_private_steps` |
| `bus_backoff_rounds`, `sampled_bus_wait_ns` | Rondas de coordinación por uso exclusivo del bus y tiempo de espera muestreado |
| `mundo_x_state.causal_wait` | Esperas que Laplace pudo identificar y motivos de reanudación |

Los campos de hilos y bus están dentro de `cpu_topology`. Un pico de ocho hilos indica participación de ocho hilos en el reparto. Para medir el efecto sobre la velocidad hay que ejecutar el mismo trabajo y comparar tiempos de reloj.

### El circuito de Laplace

El compilador de Mundo X recorre las dependencias de cada bucle desde sus salidas, el salto y las operaciones de memoria. Prepara una vez los valores invariantes. El programa resultante conserva el orden de lecturas y escrituras, los anchos de los valores y las asignaciones simultáneas. Entra cuando la composición admite evaluación ordenada. El límite por intento es de 256 vueltas y respeta el presupuesto restante. La última vuelta queda en la CPU. Los pasos procesados por el circuito cuentan como trabajo agrupado. Una recurrencia calculada en orden sigue necesitando sus resultados intermedios.

Durante una transacción exclusiva de RAM normal, si la única lectura precede a la única escritura sobre la misma palabra, Laplace puede alimentar la siguiente vuelta con el resultado previo. Comprueba por separado el permiso de la primera lectura y la primera escritura. Si cambia el ancho o la dirección, retoma la vista por dirección física, que conserva los valores parciales. Sólo el prefijo validado se confirma. Las escrituras consecutivas sobre exactamente los mismos bytes se publican una vez al final de la transacción. Este camino excluye MMIO, páginas de traducción como destino y el código del propio bucle.

El primer sondeo del bus concede hasta 512 pasos por CPU. El límite habitual puede ser menor por reloj o por presupuesto. Si al menos tres participantes pueden repartirse una carga con al menos 256 pasos retirados por trabajo y un 75 % de cálculo privado de Laplace, se compara el coste mediano por paso con tres muestras por tamaño. El grupo pasa de la capacidad disponible a la mitad sucesivamente hasta dos. Conserva el mejor tamaño durante un máximo de 48 repartos elegibles. Descarta muestras interrumpidas o demasiado largas. Los 16 procesadores siguen visibles al invitado.

| Dato exportado | Cómo leerlo |
| --- | --- |
| `laplace_circuit.register_steps` y `memory_steps` | Pasos proyectados por circuitos de registros o de memoria. La última vuelta se cuenta por separado |
| `feedback_loads` y `folded_stores` | Lecturas que recibieron el valor de la escritura anterior en el tramo confirmado y publicaciones repetidas evitadas |
| `probe_dispatches`, `early_retries` y `aligned_turns` | Sondeos acotados, retornos anticipados al grupo y turnos acortados para respetar el final de un bucle |
| `decisions`, `last_width` y `reduced` | Elecciones del grupo, última elección y muestras con menos participantes activos que la capacidad. Cero elecciones puede indicar carga insuficiente |
| `ether_coverage.ordered_laplace_steps` | Parte ordenada ya incluida en `batched_steps` y `laplace.steps.law` |
| `android_host` | API, ventanas ocupadas y en espera, señales de entrada, COM1, estado térmico y sugerencias de rendimiento |

Los contadores de actividad se solapan. Para las pruebas de arranque se verifica la igualdad de `phase` con la suma de `law`, `translated`, `interpreted` y `cycle_closed_form`. El registro anterior dejaba pasos ordenados en el resto interpretado. El desglose actualizado también se contrasta con las familias de operaciones.

### Unión con Android

El hilo propietario de la placa envía por JNI hasta seis acciones de teclado, ocho de puntero y una solicitud de energía junto al siguiente turno. El motor devuelve en la misma operación el estado, el plazo de espera, la disponibilidad de COM1, los pasos y los hilos activos. La espera puede terminar al llegar una entrada. El vídeo evita un vector temporal y el consumidor de audio espera datos en el búfer.

Desde API 31, si el servicio está disponible, se usa [Performance Hint de Android](https://developer.android.com/games/optimize/adpf/performance-hint-api). Se comunican los hilos de la VM en primer plano y la duración real de cada ventana ocupada, con objetivo de 5 ms. Android decide la asignación. Se suspenden las sugerencias en reposo y a partir de presión térmica moderada. Con presión severa el coordinador asume el bus compartido. El [estado térmico](https://developer.android.com/games/optimize/adpf/thermal) describe el nivel de presión sobre el dispositivo. Un dispositivo sin el servicio utiliza el planificador de la placa.

### Comparación sobre el mismo anfitrión

En [la ejecución ARM64 de esta revisión](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49063722810) el anfitrión permitió cuatro hilos. Cada casilla corresponde a la mediana de nueve arranques, en milisegundos.

| Carga | Coordinador | Hilos sin adaptar | Política PC 9 | Circuito fijo | PC 10 automática |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cálculo | 79,514 | 114,875 | 68,439 | 50,046 | 50,483 |
| Memoria | 38,786 | 52,862 | 52,737 | 28,839 | 25,097 |

Frente a la política de PC 9 repetida en esta serie, la mediana bajó un 26,2 % en cálculo y un 52,4 % en memoria. El control de ancho fijo ganó por 0,437 ms en cálculo. Las nueve muestras de memoria de PC 10 van de 24,170 a 47,820 ms. La mediana no predice el tiempo de una instalación ni el efecto térmico en el teléfono.

El control por coordinador mantiene las rutas independientes antiguas. La política de PC 9 se activa en el mismo binario con el circuito y la elección de ancho desactivados. Para comprobar interferencias, `publicacion.cpp` introduce un segundo participante en el bus y verifica tanto la aceptación de cambios en datos independientes como el rechazo de código o traducciones invalidados.

## Cómo funciona el botón de la placa

ACPI describe el hardware y publica los controles de energía. La tabla FADT indica el botón fijo, el número de interrupción SCI y el registro de reinicio de 8 bits. La DSDT describe el apagado S5, los procesadores y recursos como el reloj de tiempo real, el temporizador y el controlador de interrupciones clásico. La MADT relaciona las CPU con sus identificadores APIC y especifica la entrada 9 para la SCI.

1. Android solicita una pulsación al hilo que ejecuta la máquina. La placa activa el bit del botón en PM1_STS. El temporizador tiene un bit independiente.
2. Con el evento habilitado en PM1_EN, la placa activa la señal SCI. El controlador de entrada y salida, IOAPIC, puede dirigirla a un APIC local según la ruta programada por el invitado.
3. El manejador del invitado escribe un uno en el bit atendido para borrarlo. Luego comunica el fin de interrupción al APIC local. Si suprimió la difusión de esa confirmación, también la envía al IOAPIC. Una señal que siga activa puede volver a entregarse.
4. El invitado decide si solicita S5. También puede solicitar un reinicio mediante el registro descrito por la FADT. El reinicio vuelve al firmware.

La corrección del IOAPIC libera la marca de interrupción en servicio (Remote IRR) al reprogramar una entrada de nivel a flanco. Antes podía quedar atascada. El informe `pc_power` registra pulsaciones, confirmaciones, entregas SCI, finales de interrupción dirigidos, liberaciones de la línea y entrada en S5. Una pulsación sola no acredita que se haya completado el apagado.

La placa expone 24 entradas IOAPIC y APIC locales en modo xAPIC. Esta versión cubre encendido, reinicio y apagado. No anuncia suspensión o hibernación S1–S4. Las cifras de pruebas describen casos concretos y no certifican todas las opciones de ACPI o APIC.

## Construcción y pruebas

El flujo **Prime PC · placa x86-64 y APK ARM64** restaura las dependencias fijadas, aplica los cambios de etapa1/pc y verifica los identificadores del código antes de compilar. La preparación de la base reutiliza los cambios anteriores de procesador, buses y vídeo, y se detiene antes del empaquetado de invitados. Sólo se incluyen las clases de la consola de PC y su interfaz nativa. Las etiquetas históricas de algunos diagnósticos siguen siendo compatibles con el código original.

El programa de prueba EFI x64 se compila por separado. Sólo escribe en un QSSD de laboratorio con el sector de consentimiento exacto. El ejecutable invitado utiliza EFI Block I/O para escribir GPT, FAT y un segundo programa. Las variantes con ruta propia registran Boot0042 y BootOrder mediante los servicios UEFI. Se sincroniza el disco, se destruye la primera sesión y se crea otra sin descriptor de ISO. Antes del segundo arranque se ejecuta un nuevo diagnóstico y se compara el contenido completo de los contenedores de disco, NVRAM y vídeo. La segunda aplicación debe emitir el mensaje de éxito por COM1. El material de prueba y el paquete auxiliar de instrumentación del AVD quedan fuera de la APK de usuario.

Dos programas EFI x64 adicionales leen las tablas publicadas y abandonan los servicios de arranque UEFI mediante `ExitBootServices`. El primero instala su propia tabla de interrupciones, espera la SCI, comprueba su confirmación y ordena S5. El segundo usa el registro de reinicio de la FADT y comprueba el retorno al cargador instalado en el QSSD. El caso de arranque en frío sin ISO se comprueba por separado. Los programas de laboratorio se compilan fuera de la APK.

Un tercer programa EFI de laboratorio arranca 15 procesadores secundarios, espera a que los 16 lleguen a una barrera y ejecuta 32.768 iteraciones por CPU. Cada procesador publica un resultado distinto. El invitado compara los resultados con una referencia de Python y sólo solicita S5 después de comprobar los 16. La variante de memoria realiza 4.096 vueltas por CPU y comprueba cada palabra de destino y su resultado esperado. La prueba de tiempos alterna el orden de cinco configuraciones en el mismo binario y registra microsegundos desde el primer turno de ejecución hasta la parada. La aplicación normal selecciona el reparto adaptativo. Las cuatro configuraciones de control quedan en el ensayo de laboratorio.

El flujo **Prime PC · regresión física ARM64** prueba Laplace, la ordenación de memoria compartida, las interrupciones, el reloj, la topología multiprocesador, NVMe y la C08 en un anfitrión ARM64. Los artefactos de CI son evidencia del entorno concreto de prueba.

### Pruebas directas del bus, el sonido y la red

En Linux, con el árbol de Prime ya restaurado, ejecuta `bash etapa1/pruebas-placa/probar.sh "$RUNNER_TEMP/laplace-v11/Fuentes/Prime"` desde la raíz del repositorio. Se necesitan Bash, g++, patch y zlib de desarrollo. Sólo se usan archivos temporales. La prueba queda fuera de la APK.

El perfil de QRAM por semilla compacta durante las escrituras. El antiguo perfil packed espera al barrido de la placa. Su prueba original aislada pide páginas compactadas antes de solicitar ese barrido y falla. Este script reutiliza la adaptación qrambus.diff del proyecto, solicita el barrido sólo en packed y vuelve a comparar los 8.192 bytes de cada una de las 63 regiones desde las dos CPU. Conserva las comprobaciones del perfil por semilla.

El programa virtio.cpp negocia las funciones de los dispositivos PCI y configura las colas y los vectores MSI-X en una prueba de componentes. Utiliza memoria por semilla a partir de 48 GiB. Comprueba una solicitud y respuesta ARP con la puerta de enlace virtual, y compara 32.768 bytes de audio estéreo con los que recibió el búfer de salida. La tarjeta de sonido se prueba hasta el búfer. Quedan por verificar el altavoz del teléfono, Internet externo y los controladores de cada invitado.

Las pruebas de la C06 verifican, entre otras funciones, teclas por IRQ1, puntero por IRQ12, RTC, HPET y entrega de interrupciones. El ensayo del temporizador incluye dos vencimientos, ejecución paso a paso, aceleración aislada y una ejecución con los bloques ARM64 permitidos. Compara el punto de interrupción, el valor capturado, las instrucciones, los indicadores y el reloj. El recuento de instrucciones del acelerador específico se exige en la ejecución aislada. En la combinada se cuentan las partes que ejecutó cada motor.

La salida histórica `full_acpi=false full_apic=false` es texto fijo del ensayo C06. Para identificar fallos consulta los resultados de cada prueba.

La batería de energía ejecuta las topologías de 1, 2, 4, 8 y 16 CPU. Exporta la DSDT de la placa y la desensambla y recompila con iASL de ACPICA. El ensayo `etapa1/pruebas-placa/sci16.cpp` arranca los 16 procesadores, dirige cuatro pulsaciones a cada uno, comprueba los contadores de todos los procesadores tras cada entrega y repite el ejercicio en cuatro combinaciones de ejecución y confirmación de interrupciones. La prueba de placa compara el perfil con y sin hilos. La APK normal utiliza el perfil automático.


El [flujo de pruebas cruzadas](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49063722805) compara el programa compilado con el evaluador ordenado anterior en 12.000 casos bajo ASan y UBSan. Incluye 8.000 casos con memoria. También prueba el audio, COM1, QRAM y virtio. El perfil de CPU se ensaya sobre una copia del caso histórico. La adaptación exige una falta de protección para un MSR ausente y comprueba los contadores de lectura y escritura, la dirección de la instrucción y los registros. El [flujo de regresión de placa](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49063722811) comprueba además los buses y los operadores de Laplace.

### Carga mixta reproducible

Para comprobar cambios de actividad dentro de un mismo arranque usa `python3 etapa1/pruebas-placa/mixta.py /ruta/a/prime_pc_hosts /ruta/nueva/de/resultados` en un anfitrión x86-64 con GCC y enlazador PE x64. El programa anfitrión se construye como en `etapa1/pc/prueba.sh`. El directorio de salida debe ser nuevo. Se compila otro medio EFI de laboratorio a partir de los dos bucles anteriores.

Cada una de las 16 CPU realiza seis fases. En cada fase se encadenan 4.096 más el índice de fase vueltas de registros y 2.048 más el índice de fase vueltas de memoria. Se cambia de dirección entre fases. El invitado comprueba cada valor de memoria y compara los 16 resultados finales con los que calculó Python antes de compilar el medio. La prueba requiere actividad de ambos tipos de circuito y reutilización de escrituras en todas las ejecuciones que activan el circuito.

En el ensayo local x86-64 con afinidad a cuatro hilos pasaron las 15 ejecuciones, tres por configuración. Estas mediciones están separadas de las dos series ARM64. El ensayo se ejecuta fuera de la APK.
