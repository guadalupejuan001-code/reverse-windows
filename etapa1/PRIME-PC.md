# Prime PC 6

Prime PC emula una placa x86-64 en Android ARM64. La APK está vacía de sistemas invitados. El usuario elige el medio de arranque. El firmware UEFI de Prime y Mundo X ejecutan el código que contiene el medio.

## Uso

1. Abre **Comprobar placa** para ejecutar el diagnóstico sin un sistema instalado. La primera prueba crea un QSSD vacío si hace falta. Un disco existente se abre en lectura durante el diagnóstico.
2. Usa **Elegir ISO** para seleccionar un archivo local legible con acceso aleatorio. Si el proveedor en la nube devuelve un flujo sin tamaño, guarda el archivo en Descargas. El acceso a la ISO es de solo lectura.
3. Pulsa **Arrancar desde ISO**. El instalador elegido controla la partición y el formato del QSSD. Elige el destino con cuidado si ya tienes datos en el disco.
4. Apaga el invitado con sus propios controles. Cuando termine, en **Panel** pulsa **Expulsar**. Esto quita la selección del archivo. El archivo original queda en su ubicación.
5. Pulsa **Arrancar desde QSSD** para un encendido sin USB. El firmware consulta BootNext y las entradas activas de BootOrder. Si no encuentra un archivo en las rutas registradas, busca EFI/BOOT/BOOTX64.EFI en la partición EFI. Un disco sin cargador devuelve un aviso.
6. **Guardar JSON** exporta el último diagnóstico. En Android 10 y posteriores se guarda en Descargas/Prime-PC. La sección de pruebas permite consultar los resultados sin abrir el JSON.

En la consola hay pantalla de vídeo y un puerto serie COM1. El botón **Teclado** abre el teclado del teléfono. Desplaza la fila inferior para acceder a las teclas de función. Con **Ratón** activado, desliza para mover el puntero, toca para el clic izquierdo o mantén pulsado para el derecho. Con esa opción desactivada se puede ampliar y desplazar el vídeo. **Apagar** fuerza la desconexión tras confirmarla. La sincronización del QSSD sólo conserva lo que el invitado ya envió al dispositivo.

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

El perfil normal intercala los procesadores invitados en un hilo de ejecución. Los demás hilos auxiliares hacen trabajo independiente. La topología virtual no equivale a 16 núcleos físicos del teléfono. La memoria residente depende del margen disponible en Android. El espacio lógico del QSSD se materializa según se escribe y depende del almacenamiento disponible.

Las imágenes híbridas con GPT válida y cargador EFI x64 estándar se exponen con sus sectores originales. Con otros medios El Torito se usa una unidad de instalación de solo lectura que incluye la ESP y una vista exFAT del árbol de archivos si está disponible. Una ISO que sólo guarda su cargador en la imagen FAT de El Torito también puede arrancar desde esa ESP. Un invitado que dependa de una vista óptica exacta puede necesitar soporte adicional.

El firmware selecciona rutas de archivo de hasta 123 unidades UTF-16. Admite rutas de disco GPT y archivos EFI locales. Esta variante no ofrece arranque de BIOS heredada, PXE ni firmware para invitados ARM. La compatibilidad de cada sistema depende del cargador, las instrucciones y los servicios que utilice, así como de sus controladores. El dibujo 3D de la C08 requiere un controlador compatible del invitado. Las pruebas de placa no certifican una instalación completa.

La aplicación usa un paquete independiente, com.reversewindows.android.eter.primepc. Conserva los discos de las otras aplicaciones. Borrar los datos o desinstalar Prime PC elimina su propio QSSD. La firma de las compilaciones de CI es de prueba y puede cambiar en una nueva ejecución. Conserva los datos importantes fuera del dispositivo de prueba.

## Construcción y pruebas

El flujo **Prime PC · placa x86-64 y APK ARM64** restaura las dependencias fijadas, aplica los cambios de etapa1/pc y verifica los identificadores del código antes de compilar. La preparación de la base reutiliza los cambios anteriores de procesador, buses y vídeo, y se detiene antes del empaquetado de invitados. Sólo se incluyen las clases de la consola de PC y su interfaz nativa. Las etiquetas históricas de algunos diagnósticos siguen siendo compatibles con el código original.

El programa de prueba EFI x64 se compila por separado. Sólo escribe en un QSSD de laboratorio con el sector de consentimiento exacto. El ejecutable invitado utiliza EFI Block I/O para escribir GPT, FAT y un segundo programa. Las variantes con ruta propia registran Boot0042 y BootOrder mediante los servicios UEFI. Se sincroniza el disco, se destruye la primera sesión y se crea otra sin descriptor de ISO. Antes del segundo arranque se ejecuta un nuevo diagnóstico y se compara el contenido completo de los contenedores de disco, NVRAM y vídeo. La segunda aplicación debe emitir el mensaje de éxito por COM1. El material de prueba y el paquete auxiliar de instrumentación del AVD quedan fuera de la APK de usuario.

El flujo **Prime PC · regresión física ARM64** prueba Laplace, la ordenación de memoria compartida, las interrupciones, el reloj, la topología multiprocesador, NVMe y la C08 en un anfitrión ARM64. Los artefactos de CI son evidencia del entorno concreto de prueba.

### Pruebas directas del bus, el sonido y la red

En Linux, con el árbol de Prime ya restaurado, ejecuta `bash etapa1/pruebas-placa/probar.sh "$RUNNER_TEMP/laplace-v11/Fuentes/Prime"` desde la raíz del repositorio. Se necesitan Bash, g++, patch y zlib de desarrollo. Sólo se usan archivos temporales. La prueba queda fuera de la APK.

El perfil de QRAM por semilla compacta durante las escrituras. El antiguo perfil packed espera al barrido de la placa. Su prueba original aislada pide páginas compactadas antes de solicitar ese barrido y falla. Este script reutiliza la adaptación qrambus.diff del proyecto, solicita el barrido sólo en packed y vuelve a comparar los 8.192 bytes de cada una de las 63 regiones desde las dos CPU. Conserva las comprobaciones del perfil por semilla.

El programa virtio.cpp negocia las funciones de los dispositivos PCI y configura las colas y los vectores MSI-X en una prueba de componentes. Utiliza memoria por semilla a partir de 48 GiB. Comprueba una solicitud y respuesta ARP con la puerta de enlace virtual, y compara 32.768 bytes de audio estéreo con los que recibió el búfer de salida. La tarjeta de sonido se prueba hasta el búfer. Quedan por verificar el altavoz del teléfono, Internet externo y los controladores de cada invitado.

Las pruebas de la C06 verifican, entre otras funciones, teclas por IRQ1, puntero por IRQ12, RTC, HPET y entrega de interrupciones. El propio ensayo de la placa indica que la cobertura de ACPI y APIC es parcial.
