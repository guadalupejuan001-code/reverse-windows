# FRANKY 14 · Qué cambió en la velocidad

El paquete se preparó con la ISO original de Reverse D Linux v12. Las mediciones del sistema corresponden al motor de Prime para Linux x86-64 en el servidor, en arranques desde el QSSD de laboratorio ya instalado. Las ediciones 13 y 14 comparten exactamente la misma biblioteca nativa. La aplicación distribuida está compilada para Android ARM64. En Android, Éter puede ejecutar caminos nativos que el servidor x86-64 no tiene. Estas pruebas no miden los FPS ni la latencia Bluetooth del teléfono.

## Lecturas del QSSD

Una página proyectada de QRAM identifica un registro estable del disco. Cuando faltaba en la caché de decodificación, el QSSD pedía primero la cabecera y después la carga. Desde FRANKY 13 pide una sola ventana acotada por el extremo publicado del diario y por el tamaño de un registro RAW. Comprueba el registro antes de entregar sus bytes. Se conserva el formato, el orden de las escrituras dependientes, los vaciados y la validación de integridad. Los registros Delta aún pueden requerir leer una base.

Cada fila compara 480 muestras por variante sobre 2 MiB en tmpfs con una caché de decodificación de 512 KiB ya desalojada. Se alternó el orden de prueba y se fijó la CPU del servidor. Los números de llamadas son llamadas pread del proceso. El sistema operativo puede servirlas sin leer del dispositivo físico.

| Composición | Llamadas antes → 13 | Mediana de reconstrucción en ms | Percentil 95 en ms | Mediana de descripción y reconstrucción |
| --- | --- | --- | --- | --- |
| RAW | 1.024 → 512 | 1,031 → 0,915 | 1,165 → 1,029 | 5,85 % menos tiempo |
| RAW y semilla | 960 → 480 | 1,146 → 1,094 | 1,594 → 1,193 | 1,08 % menos tiempo |
| Mezcla con Delta, referencias, patrones y ceros | 800 → 416 | 1,025 → 0,979 | 1,230 → 1,053 | 0,61 % más tiempo |

La reducción del 11,24 % corresponde a la mediana RAW de reconstrucción. En la mezcla con 32 Delta se solicitaron 130.912 bytes adicionales, un 8,2 %. La lectura anticipada queda dentro del diario y solo se usa el registro solicitado. Un error físico en el tramo adicional también podría afectar a la lectura. Las pruebas de comparaciones parciales, referencias tras sobreescritura y 12 alteraciones de registros mantuvieron la exactitud o detectaron el daño, según el caso.

## Pruebas de persistencia y NVMe

- La prueba diferencial de QSSD usó 128 semillas, 12.288 escrituras y 32 reaperturas. Se simularon 18 cortes, errores de escritura y sincronización con reintento, escrituras solapadas y concurrencia con vaciados.
- El banco independiente de NVMe generó 262.144 órdenes, 59.280 grupos de envío y 5.042 vaciados. También se probaron dos colas, coincidencia de destinos de finalización, fallos de PRP y fallos en un grupo independiente. El controlador NVMe conserva su código anterior.
- El banco de DMA pasó 2.196 comprobaciones. Otra prueba leyó 540.016.640 bytes con 4.120 órdenes. El banco de energía comparó 107 órdenes con cero discrepancias.
- Una prueba antigua esperaba que un cierre limpio del formato clásico dejara el diario sin índice. El destructor ya guarda un índice. La prueba revisada exige que el cierre produzca el índice y comprueba los bytes. Después crea una copia del diario sin el archivo auxiliar, exige la recuperación completa, genera otro índice y vuelve a comprobar los bytes. Pasaron NVMe y AHCI. El parche de la prueba y el fallo original están incluidos. La validación de compatibilidad con ese formato es independiente del formato MundoXForest del banco de concurrencia.

## Reloj y bus de las vCPU

C06 conserva 128 millones de pasos por segundo virtual y turnos de 512. Para esa frecuencia, 16 pasos equivalen exactamente a 125 ns. Se conserva el resto de la división y se acotan varias consultas al mayor identificador de CPU que haya recibido arranque. La topología sigue siendo de 16 procesadores lógicos. RDL activó dos. El banco aislado verificó cuatro millones de cálculos y un millón de eventos simulados. Para dos vCPU activas, la mediana de la muestra de cálculo fue 15,260 ns antes y 7,128 ns después. Este cociente solo se aplica a ese cálculo.

La sesión Linux indicaba a C06 que la aplicación elegiría la política del bus, pero Terminal-X siempre usaba el argumento predeterminado. Ahora envía la selección y recupera el estado y los pasos retirados en una llamada JNI. En el diagnóstico, terminal_bus_policy registra los dos modos. El cambio afecta al trabajo que queda para el bus compartido tras probar las leyes conjuntas y los trabajos independientes.

El banco usa el método JNI extraído de la aplicación y un doble de la sesión. Comprobó un millón de transiciones con estados, reinicios y desbordamiento, además de 2.400 ventanas simuladas de cambio de carga. El test antiguo de la política esperaba acumulados propios de otra duración de ventana y declaraba una caída sostenida tras solo 250 ms. El test corregido deriva las cantidades de las constantes actuales y comprueba ambos lados del umbral de dos segundos. Pasaron 23 verificaciones. Se guardaron las dos versiones y los fallos para auditoría.

## Segundo ensayo de lectura, fuera de la APK

El directorio rdl14-qssd contiene una variante que reúne lecturas de registros RAW contiguos cuando detecta una secuencia. En 72 muestras de 2 MiB, QRAM siguió pidiendo 512 páginas. Las llamadas del QSSD pasaron de 512 a 112. La mediana pasó de 1,117 a 0,882 ms, pero el percentil 95 subió de 1,439 a 2,127 ms y la mediana mixta empeoró un 1,11 %. El ensayo verificó lecturas con cuatro hilos, corrupción vecina y colisiones. Se excluyó esa variante de la aplicación por el aumento de las pausas largas y porque falta medirla con RDL.

## Arranque del sistema instalado

El ejecutable de prueba usa la placa Prime, su CPU x86-64, el disco virtual QSSD, NVMe y el medio de arranque reducido derivado de la ISO de X. El banco comprobó el mismo archivo de disco antes y después de cada reinicio. La ISO original se mantuvo intacta. Cada edición se ejecutó una vez. Las ediciones 11 y 12 comparten el motor de prueba y usan medios distintos. Las dos pruebas de la edición 13 usaron el mismo medio. La intermedia coincidió con presión de memoria y una compilación que se interrumpió. La prueba con selector de la 13 empezó con el compilador nativo ya terminado. El inicio de la 14 coincidió con las pruebas de preparación de la imagen y el empaquetado Java. No se recompiló el motor. Los entornos comparten recursos de servidor, cachés y un disco que RDL sigue actualizando. Estas cifras describen las ejecuciones observadas. No permiten atribuir una diferencia a un cambio aislado.

El tiempo hasta la consola procede del momento en que Prime recibió el prompt de root por COM1. Los contadores corresponden a la primera captura que lo contiene, con una resolución aproximada de cinco segundos. Cada ventana es una llamada al motor, no un fotograma.

| Edición | Consola en s | Llamadas pread | Sectores leídos | Servicio NVMe en ms | Esperas vencidas del bus | Ventanas de más de 16,67 ms | De ellas con NVMe |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 11 | 398,515 | 26.023 | 113.482 | 1.204,92 | 22.451 | 445 | 10 |
| 12 | 435,716 | 25.910 | 112.882 | 903,98 | 24.335 | 483 | 4 |
| 13 intermedia | 521,693 | 17.765 | 110.274 | 1.028,87 | 25.795 | 917 | 4 |
| 13 con selector | 402,589 | 17.781 | 113.162 | 686,66 | 7.126 | 363 | 0 |
| 14 con traspaso | 410,200 | 18.070 | 111.458 | 1.027,72 | 1.715 | 374 | 4 |

Para comparar un volumen de trabajo parecido, se tomó la primera muestra que superó diez mil millones de pasos. Los totales de pasos, sectores y lecturas varían entre arranques. La prueba intermedia terminó antes de este hito.

| Edición | Segundos | Pasos | Llamadas pread | Bytes solicitados | Esperas vencidas | Ventanas largas | Con NVMe |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 11 | 621,61 | 10.036.816.473 | 36.676 | 133.716.879 | 41.393 | 673 | 13 |
| 12 | 696,04 | 10.014.329.511 | 35.965 | 132.986.961 | 44.990 | 882 | 6 |
| 13 con selector | 626,56 | 10.058.842.695 | 24.131 | 133.799.197 | 16.709 | 406 | 0 |
| 14 con traspaso | 632,11 | 10.041.072.418 | 24.918 | 136.106.626 | 5.946 | 406 | 5 |

El selector completó 28 comparaciones y cambió de preferencia 11 veces durante la prueba final. Los siguientes datos agrupan solo las ventanas de comparación con actividad en el bus y pasos retirados. Cada preferencia afecta al trabajo compartido que queda después de las leyes conjuntas.

| Gestión del bus | Millones de pasos por segundo en el ensayo | Ventanas | Largas |
| --- | ---: | ---: | ---: |
| Trabajadores | 13,810 | 5.406 | 10 |
| Coordinador | 14,983 | 5.494 | 8 |

Al terminar la observación de 1.407,73 segundos, se contabilizaron 420 órdenes resueltas en 147 grupos, con un máximo de 4 órdenes por grupo y 0 fallos de grupo. Las órdenes restantes siguieron los caminos existentes. Los dos rechazos de la cola administrativa corresponden a las consultas 0x82 y 0x06 con CNS 6. Se conservan en el diagnóstico. No se ha demostrado que se pueda resolver cualquier familia de órdenes sin examinar sus dependencias.

El controlador registró 4.263,07 ms acumulados de servicio NVMe. De 565 ventanas largas, 15 coincidieron con actividad de NVMe. Las llamadas pread del diario acumularon 2.722,53 ms y los vaciados fsync 397,87 ms. Las métricas se pueden solapar y no deben sumarse. El tiempo de servicio no captura toda espera indirecta del invitado.

El registro HPET indicó 0 intervenciones preventivas y 0 entregas por expiración. En la fase con reloj de trabajo, el invitado recibió 154,45 s de tiempo virtual durante 1.342,09 s contabilizados en el anfitrión. Las esperas del bus y el watchdog son contadores distintos.

## Qué ocurrió al tomar el control del escritorio

El log de RDL confirmó TX_MEDIA, TX_RAIZ ya desempacado, TX_DISK en /dev/nvme0n1 y TX_QSSD_READY. La prueba reutilizó el disco de la instalación de laboratorio. La consola, la apertura de X11 y un escritorio usable son hitos distintos. La comprobación del socket gráfico se hace mediante un sondeo periódico dentro del invitado. Puede detectarse después de que el servidor haya empezado a aceptar clientes. En la edición 12 el servidor de pruebas interrumpió el proceso antes de disponer de una captura completa del escritorio.

| Edición | Primera muestra con X11 en s | Llamadas pread al hito | Esperas del bus vencidas | Ventanas largas | Con actividad NVMe |
| --- | ---: | ---: | ---: | ---: | ---: |
| 11 | 801,00 | 59.814 | 53.156 | 727 | 17 |
| 12 | 940,95 | 59.740 | 59.900 | 1.091 | 8 |
| 13 | 845,93 | 41.964 | 17.101 | 444 | 6 |
| 14 | 847,47 | 41.734 | 6.162 | 438 | 9 |

En la prueba de la 14 hasta ese hito el servicio NVMe acumuló 2.701,64 ms, frente a 2.425,46 ms en la 12. Hubo menos llamadas de lectura y más tiempo de servicio acumulado. La 11 sigue teniendo el mejor tiempo hasta la consola y la detección de X11 entre estas ejecuciones.

### La barra se seguía dibujando en el escritorio

En la edición 13 la barra de reverse-logo se movía sobre el fondo y los iconos tras el arranque. La captura por regiones y la lectura final completa diferían en 8.960 píxeles, exactamente las filas 544 a 550. No eran capturas atómicas y la barra seguía en movimiento. Fue posible reproducir una causa en Linux con una prueba del recorrido de /proc. Al duplicar el descriptor de un directorio ya leído se comparte su posición. En tres rondas, ningún duplicado vio al proceso de prueba Xorg que se creó después. Abrir el directorio de nuevo sí lo detectó en las tres. El binario original admite que su bucle se prolongue hasta 180 s virtuales después de identificar systemd.

La edición 14 conserva el logotipo original. El init de RDL entrega la identidad del proceso en un archivo de devtmpfs y pantalla-x.sh (antes de Xorg) lo comprueba y pide el cierre con SIGTERM. Se comprueban el PID, el nombre, el padre y la marca de creación. Si no coinciden, se omite la señal. Una simulación comprobó 19 rechazos y que la entrega válida solo se procesa una vez. La única diferencia de contenido entre los dos initrd está en esos dos scripts. El medio actualizado conserva el sistema de archivos de la v12.

Al desaparecer la barra se vio la consola de texto antes de abrirse la sesión gráfica. La etiqueta automática “puntero” de la captura de 496,84 s en esta prueba corresponde a esa consola. No se utilizó como medición de la aparición del cursor. La consola puede permanecer a la vista varios minutos. Al iniciarse Xorg el proceso del logo ya no figuraba en la lista y el marcador temporal ya había desaparecido. El mensaje de ls sobre su ausencia es el resultado de esa comprobación. El servicio declaró cero reinicios.

### Diagnóstico gráfico

Xorg recibió la configuración para la tarjeta PCI 0:4:0, /dev/dri/card1, con puntero de software. Se confirmó AutoAddGPU desactivado al coexistir el framebuffer de arranque. No se midió por separado el tiempo ahorrado por esta opción. En las dos últimas ejecuciones se registró una respuesta 0x1205 al crear un contexto y cuatro 0x1204 al asociar o retirar recursos. En la prueba de la 12 se habían registrado tres respuestas de error. No se cambió el motor de GPU. El banco aislado reprodujo rechazos para dos tipos de contexto, aceptó el tercero y pasó 1.024 rectángulos 2D. Falta confirmar el tipo de contexto de cada solicitud del invitado y la aceleración 3D en el teléfono.

### Resultado visible de la edición 14

La barra del escritorio se vio en la muestra de 1.011,76 s y el fondo completo en la de 1.112,05 s. En la 11 el fondo se observó a 1.111,78 s y en la 13 a 1.111,47 s. Esta diferencia está dentro del intervalo de muestreo. No se demostró una mejora de tiempo hasta el fondo completo. El escritorio con los iconos y el cursor trasladado estaba visible al capturarlo a los 1.242 s. Las capturas proceden del banco de Prime de 1280 × 720.

El invitado mostró diez accesos .desktop, además de los elementos del administrador de archivos, incluida la Papelera. Se mantuvo el acceso a FRANKY. X11 situó el cursor en x=868, y=425 después de una orden de xdotool. La aplicación galculator abrió su ventana en el invitado. Durante ese primer inicio informó de la ausencia de su archivo de preferencias y usó la configuración predeterminada. También avisó de que el bus de accesibilidad AT-SPI no estaba disponible.

La comparación final de las capturas de la 14 arrojó 0 píxeles distintos de 921.600 al cerrar la sonda. Los resultados y las huellas de las imágenes PPM se incluyen en rdl-run/banco/pixeles14.json. La coincidencia es del último cuadro observado. No certifica todos los cuadros, la latencia del ratón físico, los FPS ni la aceleración gráfica en el teléfono. La prueba del hub usó Chromium y no cubrió el navegador de RDL.

## APK y compatibilidad

La APK ARM64 pesa 55.614.450 bytes. La firma Android coincide con la de FRANKY 11 y la edición Paralelo usada como referencia. Se verificaron las firmas v2 y v3 y la alineación de 16 KiB. Las seis bibliotecas gráficas de la APK de referencia de Claude y los cuatro recursos de FRANKY se compararon byte por byte. La revisión local de Prime es fafb596b717a6a98185af90a3a03c96a467240c1. Se verificó la inclusión de stepMeasured, del diagnóstico y de la capa Puerto de 4.608.138 bytes. Los ajustes de Xorg afectan a la detección del framebuffer auxiliar de arranque. El filtro se comprobó con 27 configuraciones.

## Capa de escritorio y actualización

| Prueba | Resultado |
| --- | --- |
| Perfiles de escritorio | 11 casos. Incluyen actualización, repetición, fondo de usuario, carpeta personalizada, enlaces y conflictos de nombre |
| Animación de Linux | 23 diseños, 116 nombres alternativos y 8 tamaños. 1.112 cargas y 2.080 cuadros decodificados en libXcursor. Espera y progreso animados con 12 cuadros de 80 ms por tamaño |
| Puntero de Android | 100.000 movimientos absolutos, 300.000 muestras relativas y 500 sesiones en JVM. Dos ejecuciones de 41 comprobaciones en un emulador Android 9 x86-64 con eventos sintéticos |
| Arranque previo | Los cuatro medios compactos de las APK 10, 11, 12 y 13 produjeron los mismos 55.949.312 bytes de la edición nueva. Se mantuvieron intactas las copias previas ante 14 alteraciones por versión |
| Transiciones de instalación | 14 grupos y 4.096 fragmentaciones del recibo de arranque. Se ensayó la pérdida de una línea obligatoria, suspensión, reanudación fallida y copia incompleta |
| Imagen completa | ISO 9660, Rock Ridge, Joliet, El Torito, preparación exFAT de Prime y extracción de la imagen reducida verificadas. El kit en Python y la ruta Java dieron la misma SHA-256. El sistema de archivos comprimido de origen permaneció idéntico |
| Fuentes | Se aplicó el parche acumulado sobre los archivos base y se comprobaron 40 archivos. La capa de arranque se volvió a generar a partir de las fuentes extraídas |

## Biblioteca de juegos

Chromium ejecutó la biblioteca y la versión autónoma sin conexión en seis tamaños, de 320 × 568 a 1280 × 720. Se comprobó guardado y recuperación en los cuatro juegos, favoritos y récords, navegación y mando estándar simulado. En 800 × 390, el diálogo del arcade puede desplazarse internamente 7 píxeles. No se observó desbordamiento horizontal. La pausa, la pérdida de foco y el fin de partida de Estela roja detuvieron la animación. Se comprobó el cierre en 100 partidas de Rumbo 2048 con 13.604 órdenes y se compararon 24.576 jugadas adicionales con un modelo independiente.

## Huellas SHA-256

```text
cf379b2970d072674736541743f7d332d8d258d542cef78ac42166390d376c82  FRANKY-14-Puerto-Corsario-arm64.apk
548315011f7a4c2b77756a012ebeb3e9f514b703b54a9ae5dcc41dcff103f3f4  reverse-d-linux-v12.iso
4c257135c61243f3a41e6e23b2251f919563c7f09023e599f04c9beafd052549  RDL-v12-Corsario-14.iso
0180704550de79f3e104031fd3ddd97e5b72abe8d2ac837adcb43e3c75f4fc4c  ARRANQUE.ISO
accfabc0b564a986d4d14d7a1275c2798013bd691056148e7a8c3f43bde9fc26  puerto.bin
562ff8bf1fc6a8df8997dcc3268282ef2a4f299f14c07f98a125c18b2883fe48  Puerto-Corsario-v12.html
```
