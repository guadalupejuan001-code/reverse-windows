# FRANKY 11 Cubo en RDL v12

Se incluye la variante de FRANKY 11, dos parches, el banco de arranque y las mediciones. Todo está en local. La ISO de RDL se usa como entrada externa y no se redistribuye. La APK conserva los recursos originales de FRANKY 11, entre ellos el medio compacto puerto.bin y los recursos de Franky. La prueba del servidor utilizó la ISO completa de RDL v12.

## Por qué salía cero

En el código inicial, el observador de ciclos solo recibía retiros del traductor Éter ARM64. En el servidor Linux x86-64, ese traductor estaba inactivo. En modo Act se podían agrupar pasos por otros mecanismos aunque el detector no tomara una sola instantánea. En el caso compartido, el detector anterior puede ceder el turno a otro procesador. Ceder el turno no retira instrucciones.

La implementación conserva el significado de `cycle_closed_form`. Solo registra pasos de ciclos con igual estado comprobado. El campo `projected_closed_form` registra pasos deducidos de un cambio de estado, incluidos los llenados y la inicialización de descriptores. `closed_form_total` es la suma de los dos anteriores. No se agrega de nuevo al total de la sesión. Tampoco se suman a estos campos las instrucciones que el intérprete recorrió para demostrar la regla. Cuando el invitado está detenido no se inventan retiros.

## Qué calcula el cubo

El estado de entrada, el código vigente y la distancia al próximo evento determinan qué transición admite el procesador. La concesión proviene de la placa. Los pasos que se devuelven ya incluyen el salto, por lo que la placa adelanta su reloj una sola vez. Los límites externos, las páginas y los controles de acceso siguen vigentes.

* Un ciclo puro de registros vuelve al mismo punto con los mismos registros y banderas. Tras demostrar una vuelta, el motor puede dejar ese estado intacto y retirar varios periodos completos dentro de la concesión.
* En DEC o SUB de una unidad con salto JNZ, el contador cambia. Se obtiene su valor final y se calculan las banderas de la última resta. La salida queda en el intérprete.
* Dos patrones de llenado permiten escribir el intervalo final de RAM en bloque. Uno escribe pares de bytes y el otro ocho palabras de 64 bits por vuelta.
* En la ruta común de descriptores del kernel, cada vuelta ocupa 27 instrucciones y produce una estructura de 64 bytes. Se reconoce el camino entero de 135 bytes, con dos desplazamientos de datos relativos reubicables. La cantidad de vueltas queda limitada por la concesión, el fin del arreglo, la página de salida y la siguiente frontera de 512 entradas. Se actualizan RBX, RDI, RAX, CL y las banderas. Cada descriptor incluye sus propios punteros. Escribir esos datos sí cuesta tiempo real.

La ruta de memoria requiere una concesión exclusiva con memoria normal y traducciones comprobadas. Se rechazan carriles paralelos, MMIO, posibles tablas de páginas y superposiciones con el código o los datos de control. Ante una duda se conserva la ejecución normal. El motor solo cubre las formas descritas y no supone que conocer todas las reglas de una máquina haga posible deducir cualquier estado futuro en tiempo constante.

## Cómo se midió

El banco usa la placa de Prime con el intérprete Mundo X compilado para el servidor. Se conservan los mismos parámetros de procesador, disco nuevo, reloj de trabajo de 128.000.000 pasos por segundo y turnos de 512. El modo de arranque pide dos CPU al núcleo. Los dos binarios usan los mismos cinco objetos de soporte. Las compilaciones de la prueba se hicieron con GCC 14.2 y optimización O2. La APK ARM64 y los binarios Linux comparten los cambios de motor, pero no son el mismo ejecutable.

El tiempo principal se mide con el reloj monotónico del anfitrión desde el inicio del bucle del invitado hasta ver `TX_MEDIA /dev/sda2 exfat` en COM1. Se conserva también el tiempo del proceso completo. El reloj activo de la placa y el crédito de tiempo virtual son datos de diagnóstico, no la duración de pared. La detección del medio sucede después de iniciar el kernel y mostrar el logo, antes de desempaquetar el sistema. No se midió llegar al escritorio ni se probó el teléfono.

Cada carpeta válida de pruebas contiene salida serie, medición, captura y un subconjunto de diagnostic.json sin volcado de registros ni discos. Las diferencias en el número de pasos entre arranques son posibles con dos procesadores e interrupciones. Se compara el mismo hito y se usa la prueba diferencial para exigir igualdad exacta en segmentos acotados. En las parejas 1 y 3 hubo compilaciones solapadas. La pareja de control 4 se arrancó simultáneamente, una vez generada la APK, sin compilar durante el arranque. El resumen JSON incluye también la media sin filtrar de todas las parejas completas. Se conserva la repetición incompleta por separado. No se usa para calcular tiempos medios ni se trata como error del huésped.

## Archivos y reproducción

Prime y sus cuatro dependencias se guardaron como repositorios locales mínimos sin remotos. Los dos repositorios modificados incluyen el estado de partida y la revisión nueva. La carpeta cambios contiene los parches equivalentes. En sistemas que no conservan permisos de ejecución, se pueden invocar los scripts con Bash. Se requiere Linux x86-64, Python 3, Git, GCC con C++17 y zlib de desarrollo. Conservar las carpetas .git al extraer.

Desde la raíz de la entrega se pueden ejecutar los siguientes comandos.

```bash
cd banco
export ISO=/ruta/reverse-d-linux-v12.iso
sha256sum "$ISO"
bash compilar.sh
bash test.sh laplace_mx_cube_test laplace_mx_pages_test
bash arrancar.sh original base1
bash arrancar.sh cubo cubo1
python3 resumir.py .
python3 resumir.py ../pruebas
```

La ISO original mide 1.127.487.488 bytes y su SHA-256 es `548315011f7a4c2b77756a012ebeb3e9f514b703b54a9ae5dcc41dcff103f3f4`. El banco la abre en modo de solo lectura. Cada corrida necesita un directorio de destino nuevo. Para repetir con ambas versiones simultáneas en un equipo que tenga memoria suficiente, ejecutar `bash pares.sh 2` después de compilar. Los tiempos dependen del anfitrión y de la carga.

Las dos pruebas nuevas comparan los estados con la CPU escalar. Comprueban presupuestos parciales, contadores, banderas, RAM, opciones Act/Observe/Off, mutación de código, alias y un evento en el paso 257. La prueba anterior portable_interpreter_block_test exige que el despacho ordinario seleccione el intérprete vectorial. Falla en ese requisito tanto en la base como en Cubo porque Mundo X puede ejecutar antes el bucle. El control adicional `bash vector.sh` reproduce la selección normal y ejecuta después el mismo test con Mundo X deshabilitado únicamente dentro de esa prueba. En este control aislado pasaron las comprobaciones del intérprete vectorial. Esa configuración no se usa en la APK ni en el arranque medido.

## Android

La variante se instala como `com.reversewindows.android.eter.franky.cubo11`, con firma de prueba efímera, versión 11 y nombre FRANKY 11 Cubo. No sustituye a la versión original ni hereda su disco virtual. No se incluye ninguna clave de firma. Una compilación futura firmada con otra clave no se instalará como actualización directa de esta variante.

La carpeta android incluye el guion de reconstrucción y su verificación. La entrega reutilizó los objetos de laboratorio y terminal compilados localmente con la misma revisión, opciones de aplicación, NDK y O3 durante un intento anterior. El guion limpio los recompila sin símbolos de depuración, como la unidad principal. Las bibliotecas finales se empaquetan sin símbolos de depuración. Requiere los recursos de compilación externos de FRANKY. El subdirectorio kit debe exponer jdk, sdk con plataforma 35, build-tools 35.0.0, NDK 27.2.12479018 y CMake 3.22.1, además de gpu, openssl-arm-sdk y libtpms-arm-sdk. Estos recursos externos no forman parte del ZIP. Desde android, `bash build.sh --check` comprueba la instalación y `JOBS=1 JAVA_MIB=512 bash build.sh --build` genera una compilación independiente.
