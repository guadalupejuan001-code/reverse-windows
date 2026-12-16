# ESP12.8 QRAM256: compilación y comprobaciones reproducibles

Esta edición integra el experimento de RAM en la base **ESP12.7** de Prime,
commit `bbe26b9e3bee97afcdbb62266582374b9de45f05`. La dependencia Mundo X queda
fijada en `0a1f905f5913f7138505c4dd3250e0da4cdc54e2`; las cuatro dependencias
se verifican con `scripts/verify_deps.py` y `config/dependencies.lock.json`.

## Perfil y alcance

| Parámetro | Valor de esta entrega |
|---|---|
| Versión / código | `0.8.0-esp.12.8-qram256` / `49` |
| Etiqueta | `REVERSE Windows Prime ESP.12.8 QRAM256` |
| Paquete | `com.reversewindows.android.eter.qramlab.esp124` |
| ABI / API mínima / objetivo | `arm64-v8a` / 26 / 35 |
| Transporte de RAM | **256 bits = 32 bytes** |
| Perfiles disponibles | `seeded` y `packed`, seleccionables antes de arrancar |
| Perfil inicial | `seeded`, semilla de 64 bits `0x0000000000000000` |
| Lecturas experimentales | `REVERSE_WINDOWS_EXPERIMENTAL_RAM_READ_SPANS=ON` |

La lectura optimizada de 32 bytes atiende reglas compactas alineadas. La opción
experimental adicional solo admite **reglas generadas**, en peticiones de hasta
256 **bytes**. El límite de esa opción y el ancho de transporte son parámetros
distintos.

La APK conecta ambos perfiles a la comprobación de hardware y al arranque del
invitado mediante las mismas opciones y los mismos parámetros JNI. Si no hay
una elección específica guardada, esta edición selecciona **reglas por
semilla**; una elección posterior de packed queda guardada. La semilla admite
los 64 bits, también cuando su representación binaria corresponde a un `long`
negativo en Java. El selector se bloquea durante una sesión.

El perfil seeded configura el campo antes de cargar firmware o código x86.
Conserva el primer MiB a cero para BIOS y genera por coordenadas el fondo de RAM
a partir de la semilla en el resto del espacio. Las escrituras y los borrados
posteriores del invitado conservan sus valores exactos. El perfil packed mantiene
su fondo inicial cero. El cambio de perfil afecta a una máquina nueva y nunca
convierte la RAM de una sesión en marcha.

El diagnóstico nativo publica `ram_rule_mode`, `ram_seed_hex` y
`ram_read_spans_session_eligible`, derivados del `MemoryFabric` de esa sesión.
La elegibilidad es verdadera en seeded con el experimento activo y falsa en
packed. El probe aislado comprueba por separado cuatro lecturas packed de
32 bytes y doce de reglas generadas; su resultado se distingue de la ejecución
del invitado. `g2ram` es el nombre que el backend existente utiliza para el
campo seeded; esta selección no añade una autoridad cuántica a la build QRAM.

En los ajustes de la máquina, **RAM virtual · 64 GiB · Generada por semilla**
abre la elección de perfil; **Semilla** permite introducir hasta 16 dígitos
hexadecimales, con `0x` opcional. El panel de RAM y el diagnóstico exportado
permiten comprobar el modo y la semilla que utiliza la sesión.

El perfil conserva **64 GiB útiles**, equivalentes a 68.719.476.736 bytes. El mapa
de direcciones mantiene sus huecos PCI/APIC. La entrada Android conserva vacía
la ruta de respaldo de RAM y no conecta un almacén de páginas: las páginas de
RAM no se envían al QSSD. El QSSD mantiene su función de disco del invitado.
El ancho del bus no añade garantías de atomicidad a las instrucciones x86.

## Firma de actualización

Se conserva el paquete y se reutiliza el estado de firma de ESP12.7. El
certificado público de referencia, comprobado tanto en la APK ESP12.7 como en
el almacén local de esa compilación, tiene este SHA-256:

```text
5efd4ceeda4f79fb9d398426580e2b72829dabd92b2648354d3b6d3200c7ea96
```

`QRAM_SIGNING_STATE_DIR` debe señalar el estado existente, propio y con permisos
0700. El script lee la identidad internamente y no incorpora claves ni
contraseñas a la APK o a la evidencia. Un estado nuevo genera otro certificado
y no sirve para actualizar una instalación firmada con el anterior. El código
fuente distribuido no contiene claves privadas.

## Compilar la APK ARM64

Requisitos: Linux, checkout limpio con sus permisos versionados, Python 3, Git,
Bash, Make, `pkg-config`, `zip`, `flock`, JDK 17 o posterior, Android SDK 35,
Build Tools 35.0.0, NDK r27c y CMake 3.22 o posterior. OpenSSL 3.5.9 y libtpms
0.10.2 deben estar compilados para ARM64/API 26, con archivos estáticos,
cabeceras y licencias. EGL, GLESv2 y zlib proceden del sysroot del NDK.

Desde la raíz de Prime, sustituir las rutas genéricas por las instalaciones
locales. El directorio de salida debe estar fuera del checkout y la APK de
destino no debe existir:

```bash
export ANDROID_SDK_ROOT=/ruta/android-sdk
export ANDROID_NDK_ROOT=/ruta/android-ndk-r27c
export JAVA_HOME=/ruta/jdk
export QRAM_CMAKE=/ruta/cmake
export PRIME_OPENSSL_ROOT=/ruta/openssl-arm-sdk
export PRIME_LIBTPMS_ROOT=/ruta/libtpms-arm-sdk
export QRAM_SIGNING_STATE_DIR=/ruta/estado-firma-esp127
export QRAM_BUILD_DIR=/ruta/salidas/esp128
export QRAM_BUILD_JOBS=4
export QRAM_RAM_BUS_BITS=256
export QRAM_EXPERIMENTAL_RAM_READ_SPANS=ON

python3 scripts/verify_deps.py
bash scripts/construir-apk.sh
```

El script pasa los valores a CMake, comprueba el caché y los macros de cada
unidad en `compile_commands.json`, y genera los metadatos de la APK desde esa
configuración comprobada. Mantiene `Release`, STL estática, alineación de
16 KiB y firma v2/v3. La salida se llama
`REVERSE-Windows-QRAM-0.8.0-esp.12.8-qram256-arm64-v8a-local.apk`.

Cada ejecución conserva bajo `$QRAM_BUILD_DIR/evidence/` los comandos y logs
nativos, `CMakeCache.txt`, `compile_commands.json`, `build-flags.json`, manifiestos,
versiones de herramientas, hashes, ELF empaquetado y ELF `unstripped` con su
tabla de símbolos. `unstripped` no implica que Release contenga información
DWARF. También conserva la verificación pública de la firma y el manifiesto
Android; su certificado debe coincidir con el SHA-256 anterior.

La compilación genera además las declaraciones JNI mediante `javac -h` y
compila las definiciones C++ contra esa cabecera. Esto comprueba los tipos y el
orden de los parámetros de modo y semilla en ambos métodos nativos; verificar
únicamente los nombres de los símbolos JNI no detectaría esa divergencia.

La alternativa Gradle expone `-PramBusBits=256` y
`-PexperimentalRamReadSpans=true`; esta última opción se activa por defecto con
`-PqramLab=true` y permanece apagada por defecto en otros backends. La firma
debug de Gradle no sustituye la identidad de actualización anterior. Para
reproducir esta entrega y su firma se utiliza el script manual.

## Pruebas reproducibles en el host

Estos comandos compilan y ejecutan pruebas C++ en el **host Linux**. Usan el
perfil de la APK, pero no ejecutan Android ni instrucciones ARM64. Requieren
g++ con C++17 y las cabeceras/biblioteca zlib del host. Desde la raíz de Prime:

```bash
test_out=$(mktemp -d "${TMPDIR:-/tmp}/esp128-host.XXXXXX")
flags=(-std=c++17 -O2 -pthread -frounding-math -ffp-contract=off
  -DMUNDO_X_PC_STATE_RAM=1 -DMUNDO_X_PC_ETHER_NEXT=1
  -DREVERSE_WINDOWS_QRAM_PACKED=1 -DREVERSE_WINDOWS_QRAM_ISO_REFERENCES=1
  -DMUNDO_X_RAM_BUS_BITS=256 -DMUNDO_X_EXPERIMENTAL_RAM_READ_SPANS=1
  -Isrc -Ideps/mundo-X/pc-android/native -Ideps/mundo-X/native/include
  -Ideps/Virtual-qSSD-/include -Ideps/GPU-VIRTUAL/include -Iqram-lab/src)
sources=(qram-lab/src/qram_prime_window.cpp qram-lab/src/qram_prime_probe.cpp
  deps/mundo-X/native/src/ether_transform.cpp deps/mundo-X/native/src/ether_neon.cpp)

g++ "${flags[@]}" qram-lab/tests/qram_prime_test.cpp "${sources[@]}" \
  -lz -o "$test_out/qram_prime_test"
"$test_out/qram_prime_test"

g++ "${flags[@]}" tests/ram_bus_android_integration_test.cpp "${sources[@]}" \
  -lz -o "$test_out/ram_bus_android_integration_test"
"$test_out/ram_bus_android_integration_test" --transport-only \
  --reports "$test_out/reports-transport"
"$test_out/ram_bus_android_integration_test" --windows-halt-only \
  --reports "$test_out/reports-windows-halt"
"$test_out/ram_bus_android_integration_test" --seeded-profile-only \
  --reports "$test_out/reports-seeded-profile"
"$test_out/ram_bus_android_integration_test" --real-session-only \
  --ram-mode seeded --seed f123456789abcdef \
  --reports "$test_out/reports-real-seeded"
"$test_out/ram_bus_android_integration_test" --real-session-only \
  --ram-mode packed --seed 0 \
  --reports "$test_out/reports-real-packed"
```

La segunda prueba comprueba el probe aislado, los perfiles completo/compacto,
la ausencia de respaldo y la continuidad del diagnóstico `windows_halt` de
ESP12.7 con un invitado sintético. El grupo `--seeded-profile-only` comprueba
también las semillas y la conservación de una sesión packed independiente.
El grupo `--real-session-only` construye su propia ISO/PE reproducible y arranca
una sesión UEFI USB3: su código AMD64 reserva páginas altas, escribe sobre el
fondo de memoria, ejecuta `LOCK INC` y doce llamadas `CopyMem`, y compara bytes
y guardas con un oráculo independiente dentro del invitado. Ese grupo no
ejecuta el probe aislado y permite medir la cobertura de las rutas de lectura
con `gcov` sin atribuirle llamadas realizadas por el probe.

## Resultados confirmados y límites

En Linux x86-64 con g++ 14.2.0, `qram_prime_test` terminó correctamente con
**582 comprobaciones**, 64 GiB útiles declarados por E820 y 20.722 bytes de
contenido residente en su fixture. Esos bytes describen esa prueba; no son el
consumo de una sesión Windows.

Los informes de cada ejecución, comandos, hashes y cobertura se conservan en
el paquete de código y pruebas. Los grupos del diagnóstico Windows comprueban
memoria sintética, incluidos datos ausentes y conservación del estado de CPU
y de los bits A/D. Las pruebas de sesiones con semilla se distinguen tanto de
esas comprobaciones como del probe aislado y de las pruebas de perfil packed.

El harness Java puro de las opciones superó **3.227 comprobaciones**, incluidos
1.031 recorridos de formato y lectura de semillas. Comprueba los valores con
el bit alto activo y `0xffffffffffffffff`, el rechazo de entradas fuera de
rango y la conservación del perfil de 64 GiB. Se ejecutó en el host con JDK 21
y `--release 17`; no equivale a una prueba de interacción con la interfaz
Android. Su fuente y comando se incluyen en la evidencia.

La verificación del script de compilación confirmó sintaxis Bash/Python,
seis combinaciones de metadatos `64/128/256 × ON/OFF` y el rechazo de dos
divergencias entre configuración y macros, incluida una unidad de
`QuantumRamAuthority`. La rama packed no compila esa unidad; la evidencia
enumera únicamente las unidades realmente presentes.

La ejecución de esta edición en un dispositivo o emulador Android no está
disponible en este entorno. Compilar ARM64, verificar una APK o superar las
pruebas del host no acredita un arranque o una instalación de Windows. No se
atribuye a esta APK una mejora de rendimiento ARM64 a partir de las mediciones
anteriores en x86-64. El detalle histórico del experimento está en
[ram-variable-reads-experiment.md](ram-variable-reads-experiment.md).
