# REVERSE Windows 132.15 con Laplace y 16 carriles

## Qué cambia

La base es la entrega Deducción de la 132.15. El punto de entrada está en `PcMotherboardC06::run_threaded_smp`. La placa ya invocaba `run_joint_law` antes de reservar trabajadores. La primera ruta de esa revisión agrupa por RIP y aplica una misma ley de registros a un conjunto de columnas con `Plan::resolve_lanes` o Deducción. La integración conserva esa ruta y añade una segunda oportunidad para los carriles sin resolver.

Laplace decide bajo el control exclusivo del bus. Toma hasta 16 APIC iniciados y verificados por InfiniteCore que vienen de un salto hacia atrás. Respeta el presupuesto de la placa, los temporizadores, interrupciones pendientes, las vCPU en espera, el estado de depuración y la política Act. La activación normal ya vive en `AndroidBootSession` para el instalador USB, el instalador NVMe y el disco UEFI. El cambio no añade un interruptor en Android.

| Etapa | Mecanismo | Trabajo que hace el anfitrión |
|---|---|---|
| Ley común | Comprueba el código por cada traducción de instrucción, compone la ley y aplica las potencias compartidas. Si un estado falla al calcular su número de rondas, lo aparta y vuelve a enlazar las columnas antes de proyectar. | Valida, calcula matrices y ejecuta la última vuelta canónica para los registros transitorios y las banderas. |
| Relleno | Reconoce los ocho MOVAPS o los ocho MOVNTDQ de las leyes existentes. Verifica el patrón XMM repetible y el contador R9 o RDX. Solo reúne destinos físicos independientes en RAM ordinaria. | Comprueba el estado SSE, traducciones, límites de página, datos de XMM, código y solapamientos. Reserva la escritura y publica los patrones por el backend de la VM. |
| Lecturas y registros | Forma columnas incluso con distintos RIP. Admite un bloque de Éter terminado en salto con operaciones enteras, como máximo una lectura ordinaria alineada y sin stores. | Congela los operandos, ejecuta las columnas con la ALU de Mundo X y evalúa la condición individual. Solo reutiliza la preparación hasta ocho vueltas en un contador SUB 1 y JNZ con dirección invariable. Un sondeo sin ese contador recibe una vuelta. |
| Resto | Devuelve a la placa las vCPU que no pudieron retirarse. | Los mecanismos convencionales realizan el trabajo, incluidos los límites de PAUSE, las atómicas, E/S, MMIO y otras operaciones no demostradas. |

Se conserva el camino anterior para lecturas o escrituras que no pasan los controles. La placa mantiene su mutex y los turnos ordinarios para el resto. El ancho lógico de 16 no equivale a 16 hilos físicos. En cada transición la placa retira solo los ID de la máscara confirmada, conserva el orden de los restantes, suma los pasos de cada vCPU una vez y avanza el reloj del BSP por su propia contribución.

## Condiciones de publicación

- Antes de emitir una transición se vuelven a leer los bytes ejecutables por cada mapeo. La traducción de prueba descarta permisos insuficientes, páginas sin las condiciones necesarias y accesos que requieren al intérprete. Las celdas especiales quedan fuera.
- Las lecturas se toman en una época del bus sin escritores concurrentes. Las escrituras de MOVAPS y MOVNTDQ se comprueban en dirección física contra todos los destinos y contra todo el código participante. Se descartan superposición, tablas de páginas y envolturas de dirección. Cuando quedan menos de 128 bytes en la página, la vuelta se divide en dos fragmentos comprobados antes de tocar el primero. La barrera posterior permanece para el intérprete. Las lecturas de la fase siguiente vuelven a validarse tras las escrituras.
- La ejecución con TF, RF, sombra de interrupción, vigilancia de depuración, condición de códec o vencimiento no recibe permisos adicionales. Los límites normales de dispositivo y el presupuesto siguen vigentes. Los errores del anfitrión durante la publicación no tienen un diario de reversión distribuida.
- El modelo conserva una intercalación serializable para estos subconjuntos. Las pruebas diferenciales cubren los casos incluidos. No constituyen una demostración formal de todo x86-64. Ni el código de verificación de firmas ni los identificadores de procesador han sido sustituidos.

## Cómo interpretar el diagnóstico

En el diagnóstico Android la ruta es `last_machine_diagnostic.cpu_topology`. En la salida del banco del anfitrión basta `cpu_topology`. El objeto vecino `laplace_joint` cuenta transferencias de dispositivos y tiene otro significado.

| Campo con prefijo laplace_joint_ | Significado |
|---|---|
| common_attempts, common | Intentos del primer grupo por RIP y resultado exclusivo por intento. Es la familia de consultas que contaba la versión anterior. |
| frontier_attempts, frontier | Consultas y resultados de la segunda fase. En un grupo de ancho insuficiente se informa el último obstáculo observado. |
| attempts, waves | Suma de intentos de ambas fases y suma de sus aceptaciones. La misma oportunidad puede generar un rechazo de la primera fase y una aceptación de la segunda. |
| common_rejected_first_byte | Histograma del primer byte decimal de los intentos comunes rechazados. 256 indica que no se obtuvo byte. Un prefijo no identifica por sí solo una instrucción. |
| peak, full16, last_mask, mask | Ancho máximo, número de grupos de 16, máscara del último grupo y unión histórica de participantes. Una unión 65535 por sí sola no demuestra un grupo de 16. |
| steps, projected, decoded_steps | Pasos retirados en conjunto, subconjunto resuelto por ley y subconjunto recorrido en columnas. La diferencia restante corresponde a las colas canónicas. |
| fill_steps, fill_bytes | Pasos de relleno ya incluidos en la proyección y volumen lógico escrito. No sumar de nuevo al total. |
| detached | Carriles apartados durante el enlace de una ley finalmente aceptada. |

Los campos stream_steps, split_lanes y single_lanes cuentan los pasos MOVNTDQ con su control de bucle, las participaciones que requieren dos fragmentos y las participaciones con una sola vuelta, respectivamente. Pueden solaparse. El controlador cuenta una propuesta por conjunto, no por procesador. Las estadísticas de distintos niveles como Deducción, QRAM o los acumulados por familia se superponen. Los pasos reducidos a una ley tampoco son una estimación del tiempo ahorrado.

## Reconstrucción local

Se necesita Linux x86-64, Git, Python 3.11 o posterior, Bash, g++ con C++17, encabezados OpenSSL y zlib, las bibliotecas de ejecución EGL y GLES, dpkg-deb, curl y taskset. El banco se ejecutó con GCC 14.2.0. La prueba ISO se compiló con optimización O3 y la misma configuración en A y B. El script del SDK obtiene paquetes de desarrollo de Debian y comprueba los hashes antes de extraerlos localmente. El paquete no incorpora la ISO, los discos resultantes ni credenciales.

Desde `laplace-132.15/` y en una copia limpia se pueden ejecutar los siguientes comandos. Las afinidades corresponden al anfitrión de prueba y se pueden adaptar a los procesadores disponibles. La versión completa necesita acceso de lectura a GitHub.

```bash
sha256sum -c SHA256SUMS
python3 -B preparar.py
bash bench/regresion.sh
CPU_MICRO=8 RUNS=128 bash bench/medir.sh
python3 bench/coste.py builds/repeticiones.jsonl
bash bench/sdk.sh
bash bench/compilar.sh base builds/A
bash bench/compilar.sh lab/Prime builds/B
CPU_A=4-7 CPU_B=0-3 bash bench/pareja.sh /ruta/Win10_22H2_Spanish_Mexico_x64v1.iso ISO2 1800 24000000000
python3 bench/comparar.py corridas/ISO2
python3 bench/resumir.py corridas/ISO2
python3 bench/evidencia.py corridas/ISO2
CPU_FIJA=8 bash bench/fijo.sh /ruta/Win10_22H2_Spanish_Mexico_x64v1.iso FIJO
```

El script comprueba las huellas de las fuentes. En modo completo obtiene las cuatro revisiones públicas de `origenes.json` y superpone las fuentes incluidas de cada componente. Contrasta el árbol Git íntegro, recupera el objeto de commit de las instantáneas locales a partir de sus metadatos originales y comprueba el SHA antes de ejecutar `scripts/verify_deps.py`. La revisión de Prime en `lab/Prime` y las referencias de Mundo X y REVERSE-PC son locales a la reconstrucción. El número de versión de Android se conserva en 132.

Para obtener A se copia B a `base/` y se revierten los parches de Mundo X, de Prime y de configuración. Se comprueban los seis archivos de la base previa y la ausencia de la nueva segunda fase. El control primario es 132.15 Deducción. Los parches en `iso/diagnostico/` corresponden al paso experimental anterior.

El modo `python3 -B preparar.py --solo-banco` utiliza solo el código incluido. Es suficiente para las pruebas dirigidas sin red. Omite los repositorios Git de componentes completos y conserva la verificación SHA-256 de las fuentes. El banco nativo usa el SHA de la configuración cuando no hay un checkout propio de Mundo X. Para compilar el proyecto Android se usa el modo completo. Con `--destino trabajo-completo` se crean los directorios de trabajo y una copia de los scripts del banco en ese destino. Las dos variantes evitan sobrescribir una base o candidata existente.

El banco de arranque se adaptó de `etapa1/ensayo-w130/arranque.cpp` del repositorio reverse-windows, revisión `0970eeee16acd092fbfdf48d11ab9e7a13354132`. La compilación genera una copia temporal del encabezado de sesión con un acceso de lectura a la placa para tomar medidas. Las mediciones se hicieron sobre los árboles restaurados antes de fijar sus identificadores Git locales. El campo de procedencia de Mundo X incrustado en ese banco corresponde a la revisión base. Para comparar código se incluyen las huellas de las siete fuentes modificadas y de los ejecutables.

El reloj empieza después de construir la sesión, antes del primer paso. Los archivos `hitos.csv` incluyen tiempo de reloj, CPU acumulada del proceso, pasos de huésped, vCPU iniciadas y métricas de la placa. Los hitos de CPU se detectan al final de ventanas de ejecución de unos 5 ms. La salida de UEFI se mide en la llamada del servicio. Los presupuestos predeterminados de la pareja se pueden cambiar por argumentos y la afinidad con CPU_A y CPU_B. Para finalizar con diagnóstico en un punto de interés se puede crear el archivo vacío `detener` en cada directorio discoA y discoB. El banco comprueba esa señal al tomar una muestra. El primer código de usuario tampoco prueba que la ventana de Setup sea visible.
