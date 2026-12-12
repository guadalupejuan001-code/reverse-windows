# Terminal-X Ubuntu 5 · Prime C08 y Mundo X

Esta variante arranca Ubuntu 24.04 LTS amd64 con su kernel genérico, systemd y Bash. Se instala en Android ARM64 con el identificador `com.reversewindows.android.eter.terminalx.ubuntu.c08`. Tiene su propia ISO y su propio QSSD. Puede convivir con Ubuntu 4, Terminal X con Alpine y las aplicaciones de Windows. Cada aplicación conserva su disco privado.

## Primer arranque

1. Abre Terminal-X Ubuntu C08. El contador muestra el avance del motor. El primer inicio incluye el arranque del kernel, la creación del volumen en un QSSD nuevo y el inicio de los servicios. Bash puede abrirse antes de que termine la configuración de red.
2. Espera a que aparezca `root@mundo-x:`. La consola local tiene privilegios de administrador. Ejecuta `maquina` para ver CPU en línea, memoria, discos, dispositivos PCI, controladores y red. Para consultar el arranque ejecuta `systemctl is-system-running` y `systemctl --failed`.
3. En **⋮ → Máquina y Laplace** puedes leer los valores del motor antes de tener consola. **Guardar JSON** exporta una captura de ese instante a Descargas/Terminal-X en Android 10 o posterior. En versiones anteriores usa la carpeta de la aplicación. Revisa el archivo antes de compartirlo.
4. Usa `apt update` para renovar los índices. `ia` intenta instalar y abrir OpenCode la primera vez que lo pides. Ambos necesitan red. Con **Subir archivos a Linux** y `recibir` puedes traer archivos del teléfono. `al-telefono ARCHIVO` los envía de vuelta.
5. Para apagar desde Ubuntu, guarda tus documentos y ejecuta `sync` y `systemctl poweroff`. El botón **Apagar Linux** corta la ejecución. Si tienes que usarlo, ejecuta `sync` antes.

Ubuntu incluye Python 3 con venv, GCC y cabeceras de C, Make, pkg-config, Git, ripgrep, jq, nano, tmux, curl y wget. La terminal de Android procesa color de 24 bits. El modo Pantalla muestra la consola del sistema mediante el framebuffer. Es una imagen para trabajar en la terminal.

## Gráficos 3D

El módulo `prime_c08.ko` se carga desde el initramfs. Busca el dispositivo PCI `1b36:c083`, comprueba el ABI y BAR1 y configura DMA de 64 bits. Registra `/dev/prime-c08` para el administrador de Ubuntu. El programa `prime3d` usa este nodo para enviar triángulos y recibir los píxeles de la GPU. El servicio `terminalx-gpu.service` hace una prueba al arrancar.

```bash
prime3d --info
cat /run/prime3d.log
prime3d --prueba
prime3d
prime3d --ppm cubo.ppm
al-telefono cubo.ppm
```

La opción `--ppm` exige una ruta nueva. El archivo mide 640 × 400 y sale directamente de los píxeles BGRA recibidos por DMA, convertidos a RGB. La vista en la terminal solicita su propio cuadro de 72 × 42. Conviene disponer de al menos 73 columnas para evitar saltos de línea.

Para usar la interfaz desde C, consulta `/usr/local/include/prime_c08.h`. La muestra está en `/usr/local/share/prime-c08/prime3d.c`. Compílala con `gcc -O2 /usr/local/share/prime-c08/prime3d.c -o ejemplo-c08`. Cada vértice contiene x, y, z, w en coma flotante, con 0 ≤ z ≤ w, y cuatro bytes de color RGBA. El límite es de 12.288 vértices y 1920 × 1080 píxeles. El módulo valida las dimensiones, el número de triángulos y la capacidad de salida. El propio controlador reserva la memoria de DMA y comprueba el número de cada cuadro y los bytes devueltos.

La interfaz 3D de C08 es específica para esta placa. Un programa que use OpenGL o Vulkan de escritorio necesitaría también un controlador para su API. Windows utiliza su propia interfaz de controladores WDDM. La parte compartida es la tarjeta PCI virtual, los registros, el protocolo de los cuadros y la transferencia por DMA. `guest_gpu.renderer` y `hardware_reported` identifican el renderizador que respalda la tarjeta en el anfitrión. La prueba con Mesa por software comprueba el circuito y los píxeles. El rendimiento físico se mide por separado en el teléfono.

En el JSON hay dos rutas de vídeo. `machine.graphics_3d_ready` aparece siempre como `false` en el vídeo base de `PcMachine::json`. Esa constante sigue siendo la misma cuando la placa conecta la C08. Para comprobar el renderizado de la tarjeta, revisa el controlador PCI en `maquina`, la salida de `prime3d --prueba` y los contadores `guest_gpu.frame_dma_completions`, `backend_frames`, `replayed_frames` y `renderer_failures`. Un renderizador preparado al encender todavía puede tener cero cuadros.

## Conexiones de la placa

Los registros de los dispositivos ocupan una parte del espacio de direcciones. Una carga de memoria puede ser una lectura de QRAM o una orden a un dispositivo. Cuando C06 controla todo el mapa, certifica el intervalo [0xE0000000, 0x100000000) a las 16 vCPU. Los accesos a QRAM que quedan por completo fuera de ese intervalo evitan consultar los registros de cada dispositivo. Siguen vigentes la máscara A20, los límites físicos, los permisos y las ventanas de memoria. Una extensión externa que reclame direcciones desactiva esa optimización.

La CPU envía el trabajo gráfico por registros MMIO. La C08 lee los vértices y devuelve la imagen por DMA. Con Laplace activo, un solo registro entrega el número de secuencia y ordena el dibujo. El controlador actualiza únicamente los parámetros modificados. Un envío completo tradicional usa 11 escrituras. Con el nuevo puerto el primer cuadro usa 10 y otro con la misma configuración usa una. Un cambio de color de fondo añade una. La GPU comprueba el contenido de la geometría antes de poder reutilizar un cuadro. El ahorro cuenta escrituras de control. Los bytes de imagen, las lecturas de comprobación y la sincronización entre productores y consumidores se mantienen.

## Máquina y memoria

La aplicación y la sonda de Ubuntu llaman a `AndroidBootSession::terminal_ram_profile`. Este perfil comparte la topología predeterminada de Prime, 8 núcleos con dos hilos cada uno. El motor puede intercalar las 16 vCPU en un mismo hilo anfitrión. Los hilos auxiliares y los trabajos paralelos se cuentan por separado. El número de núcleos del teléfono deja de limitar el número de vCPU que se presentan al invitado.

| Dato | Cómo interpretarlo |
| --- | --- |
| `ram_profile.usable_bytes` | 68 719 476 736 bytes de QRAM lógica. La dirección física superior abarca también los huecos de la placa. |
| `memory_backend`, `field_seeded`, `field_writes` | `qram-seeded`, semilla y escrituras activas. Semilla inicial cero. |
| `ram_bus_width_bits`, `spill_mode` | Bus lógico de 512 bits y respaldo de RAM en disco desactivado. |
| `resident_bytes`, `resident_budget_bytes` | Carga residente de QRAM y presupuesto condicionado por Android. Hay además metadatos, código, vídeo y memoria de la app. Pueden agotarse los recursos físicos antes que el espacio lógico. |
| `cpu_topology.started` | Procesadores arrancados hasta el instante de la captura. Se comprueba además `/sys/devices/system/cpu/online` en Ubuntu. |
| `cpu_topology.threaded_guest_steps` | Trabajo atribuido al despacho SMP con múltiples hilos anfitriones. |
| `guest_gpu.logical_vram_bytes` | Capacidad anunciada por la GPU. Para distinguirla de la actividad real hay que consultar las escrituras de la GPU y el controlador asociado por Linux. |

La aplicación consulta la memoria disponible en Android cada cinco segundos y ajusta el presupuesto residente entre ventanas de ejecución. El mapa de RAM del invitado queda fijo. El primer valor que muestra Linux en `Memory:` ya descuenta las reservas del kernel y las estructuras que describen sus páginas.

En Ubuntu 5 la cuota del reloj tras ExitBootServices es de 128 millones de pasos agregados por segundo virtual mientras hay trabajo. Esto da a las 16 vCPU más oportunidades para avanzar entre vencimientos. Es una regla de tiempo del invitado. El rendimiento del teléfono se mide con pasos por segundo real y tiempo transcurrido hasta el mismo hito.

## Ruta de arranque

El firmware UEFI de Prime entra al stub EFI del kernel de Ubuntu en `EFI/BOOT/BOOTX64.EFI`. Se conserva el kernel distribuido por Ubuntu. El antiguo `grub.cfg` pertenece al experimento previo de arranque y queda fuera de la imagen.

El instalador USB expone archivos de la ISO a través de xHCI. El initramfs carga módulos de la misma ABI del kernel y busca el sistema de archivos por su contenido. En la ruta exFAT se utiliza habitualmente `/dev/sda2`. El sistema base se monta en solo lectura desde SquashFS con LZ4. Los cambios quedan en ext4 sobre el QSSD NVMe de 2 TB lógicos mediante OverlayFS.

La aplicación indica `txfresh` para un disco recién creado o que aún conserva sólo la cabecera inicial. El initramfs exige además que el dispositivo carezca de particiones y que la comprobación de firmas con blkid devuelva el código de dispositivo sin identificar. Un error de montaje interrumpe el arranque y conserva el contenido. Este formato usa el disco completo. Mantén separado el disco GPT/NTFS de Windows.

En la placa actual, Ubuntu 6.8 consulta dos funciones ausentes del QSSD por la cola administrativa. Son Security Receive con protocolo 1, página 1, y la identificación CNS 6. Las respuestas negativas quedan en `qssd_nvme.rejected_commands` y cuentan en `errors`. El validador distingue esas dos consultas por todos los campos registrados y exige que los accesos a datos se completen, haya escrituras confirmadas y el historial esté íntegro. Rechaza otras órdenes fallidas, duplicados y errores de la cola de datos.

La contraseña de root está bloqueada. Dos servicios abren directamente Bash como root en la consola serie y en la pantalla local. Quien accede a la aplicación tiene privilegios de root dentro de la VM. La imagen usa NAT de salida, sin reenvío de SSH o puertos de desarrollo. El intercambio de archivos con Android es el canal de Terminal X. La instalación de Ubuntu usa el llavero del archivo de Ubuntu y APT.

La compilación de prueba utiliza una identidad de firma Android del entorno de compilación. No requiere la contraseña ni el archivo de firma de la variante original. En ejecuciones independientes de CI la firma puede cambiar. Conserva una copia de tus archivos antes de sustituir una versión de prueba. Desinstalar la app elimina su disco privado.

## Qué hace Laplace

Laplace arranca en `act`. Éter prepara ramas y la placa utiliza los conectores de lectura de la ISO. Las leyes se aplican al trabajo admisible y conservan la ejecución ordinaria cuando no pueden demostrar la transformación.

- En una copia REP MOVS solapada donde una escritura pasa a ser una lectura futura, la separación inicial determina el período. Si es un múltiplo del ancho de elemento, Laplace extiende el patrón dentro de la página y del presupuesto de instrucciones. Respeta el sentido de copia, los registros, los permisos y los límites de la memoria ordinaria. Los bytes y bloques aparecen en `laplace_periodic`.
- En la terminal, `gzip -c`, `gzip -dc`, `gzip -cd` y esos filtros de `pigz` pueden pedir a Laplace una operación por bloques de hasta 64 KiB. El controlador de la VM usa zlib nativo. El invitado mantiene el acceso a archivos y tuberías. El protocolo comprueba las páginas, la dirección de la operación, la identidad del espacio de direcciones y la integridad de la trama gzip. Las otras opciones se entregan al ejecutable del sistema. Las cifras de `laplace_stream` cuentan operaciones y bytes. El kernel descomprime el sistema SquashFS con LZ4. Los módulos del initramfs se descomprimen una sola vez al construir la ISO.
- `mundo_x_state.resolution.resolved_by_law_steps` mide pasos resueltos por las leyes registradas. El subconjunto `desglose_resolucion.sin_recorrer_confirmados` es una medida más estricta. Los pasos traducidos, los lotes, los ciclos cerrados, los bytes de flujo y los turnos cedidos tienen unidades o alcances diferentes. Sumarlos daría un porcentaje engañoso.

Para comparar dos JSON de Prime utiliza `python3 comparar.py windows.json ubuntu.json`. La herramienta acepta el diagnóstico directo y la envoltura `last_machine_diagnostic` de Android. Los campos ausentes figuran como «sin dato». Añade `--serie-ubuntu serie.log` para extraer el inventario PCI de `maquina`. Los contadores del motor, el servicio PnP de Windows y el controlador PCI de Linux se informan por separado. Una pantalla visible en simpledrm y el tamaño de la VRAM anunciada no demuestran aceleración 3D. Al comparar dos errores NVMe, revisa la cola, el código de la orden y CDW10 antes de atribuirlos a la misma causa. Para comparar rendimiento hay que repetir la misma carga y los mismos hitos en el mismo anfitrión.

## Reproducción

El flujo de trabajo se encuentra en `.github/workflows/terminal-x-ubuntu.yml`. Prepara una imagen Noble desde Ubuntu amd64, verifica dependencias, reconstruye Prime y Mundo X, ejecuta la sonda en ARM64 y crea la APK. La validación Android instala el paquete, comprueba el progreso y solicita su diagnóstico por la interfaz. La sonda independiente espera el prompt y comprueba el kernel, PID 1, las vCPU, el almacenamiento, la red, el controlador PCI, los cuadros de la GPU, los filtros gzip y la ejecución de Python y C.

- `crear-iso.sh` y `armar-rootfs.sh` construyen el medio desde un árbol nuevo. Los índices de Ubuntu cambian. Cada entrega conserva las huellas y versiones de la imagen utilizada.
- `restaurar.sh` aplica los parches a las revisiones de Terminal X fijadas en el flujo. La rama original y su archivo bundle se conservan intactos.
- `tests/stream.cpp` prueba los límites del servicio con buffers simulados, tramas concatenadas, CRC inválido y truncamiento. El ensayo diferencial de REP está en `mundo-x.patch`, dentro de `x86_ether_rep_batch_test.cpp`.
- `tests/control.sh SONDA ISO SALIDA` usa una carpeta nueva y un servidor de pruebas en la interfaz local. El invitado ejecuta `tests/vcpu.c` compilado para Linux x86-64 y coteja los resultados gzip con GNU gzip. El anfitrión de esta prueba debe producir ejecutables x86-64 estáticos. `tests/ensayo-alpine.sh` conserva el control inicial en Alpine.

### Pruebas de memoria alta y persistencia

En un anfitrión Linux x86-64, `bash tests/placa.sh /ruta/Fuentes/Prime` usa el árbol que preparó `restaurar.sh`. Verifica siete presupuestos físicos del anfitrión y escribe patrones independientes en 1.027 páginas de la QRAM por semilla, incluida la última. Los huecos de los dispositivos elevan la dirección final por encima de la cantidad de RAM instalada. La prueba comprueba el direccionamiento y la independencia de las páginas. La cantidad de datos escrita es 4.206.592 bytes.

Dentro de la VM de prueba, `tests/vcpu.c` escribe y relee 64 páginas separadas por 1 GiB de espacio virtual de proceso. Consulta las entradas presentes en `/proc/self/pagemap` como root de Ubuntu para contar los marcos físicos distintos del invitado situados a partir de 4 GiB. Exige al menos uno y rechaza los contadores ocultos o las páginas duplicadas. Luego fija el hilo por turnos a cada una de las 16 vCPU, comprueba la CPU efectiva y ejecuta la misma copia periódica con distintos patrones. La máscara `ffff` acredita que el programa se ejecutó en todas ellas por turnos.

En el disco nuevo de la prueba, `terminalx-validar` escribe una marca en `/root/tx-prueba` sin sustituir un archivo existente y ejecuta `sync`. Después de cerrar la sonda se puede ejecutar `bash tests/placa.sh /ruta/Fuentes/Prime SALIDA/vm/qssd.rqvd prueba-64-16`. El lector reabre ese QSSD en modo de solo lectura, localiza la marca en la capa ext4, compara el contenido y comprueba el SHA-256 antes y después. Se limita al formato de la prueba con bloques de 4 KiB y el marcador en el primer bloque del directorio.


### Pruebas reproducibles del bus y la GPU

En un anfitrión Linux con g++, zlib, las cabeceras EGL y GLES y Mesa, ejecuta `bash tests/circuitos.sh /ruta/Fuentes/Prime`. La prueba instrumenta las consultas de las vCPU al mapa de dispositivos. También verifica los cruces de límites y la conservación de dispositivos externos. La prueba de gráficos usa datos a 16 y 48 GiB de espacio físico, compara el envío completo y el puerto de Laplace byte por byte y comprueba la respuesta a órdenes inválidas.

El ensayo original `qrambus_two_cpu_test.cpp` espera encontrar reglas tras escrituras de dos páginas en el perfil Packed. En el motor de referencia esas escrituras se compactan cuando la placa solicita un recorrido. `tests/qrambus.diff` adapta únicamente una copia temporal del ensayo. Pide una ronda de compactación para Packed y vuelve a comprobar las 63 regiones desde ambas CPU. Las comprobaciones de QRAM por semilla mantienen la exigencia de compactar durante la escritura. La APK usa el perfil por semilla.

Después de un arranque de prueba, `python3 tests/cuadro.py serie.log cubo.ppm` recupera el cuadro de la consola, valida la integridad del flujo comprimido y comprueba el fondo y las tres caras visibles. Crea un archivo nuevo. La sonda se ejecuta sobre un QSSD vacío y utiliza una marca de persistencia en `/root/tx-prueba`. Para la comprobación habitual en el teléfono basta con `maquina` y `prime3d --prueba`.


### Regresión de las leyes de Laplace sobre ARM64

El flujo `terminal-x-circuitos.yml` usa la misma revisión de Mundo X que la APK. `tests/escenarios-arm64.sh` copia dos generadores de bucles a la carpeta de pruebas de Prime. `tests/fin-de-bucle.diff` añade a cada programa generado un final explícito con HLT, que devuelve el control al planificador cuando la rama que repite el bucle deja de tomarse. Los bytes que siguen a un bucle sin delimitador pueden interpretarse como instrucciones x86. Una máquina independiente conserva el caso sin delimitador para registrar la posición del primer fallo. Las comparaciones contra la ejecución paso a paso conservan los umbrales originales y verifican además la ausencia de fallos y la cantidad de casos que entraron al traductor. El módulo Linux, el motor, el intérprete y la ISO quedan fuera de este cambio.
