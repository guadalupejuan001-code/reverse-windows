# Instalar y desarrollar Salto 1.0 en REVERSE Windows 132.15

Salto forma parte del motor C++ de Mundo X. Q3 reconoce un bucle de sumas o restas con acarreo y Laplace comprueba si puede calcular su estado tras varias vueltas. El invitado conserva sus registros, banderas, dirección de ejecución y reloj virtual. El [árbol completo](Q3-Salto-1/) contiene el motor integrado, las dependencias fijadas, los parches, el oráculo, el banco x86-64 y las pruebas de arranque. También puedes abrir la [demostración interactiva](Q3-Salto-1/La-fruta-del-salto-Q3.html) en tu navegador tras clonar el repositorio.

## Del clon a la primera prueba

Usa Linux x86-64 para reproducir el banco de instrucciones nativas. En Debian o Ubuntu puedes instalar las herramientas así.

```bash
sudo apt-get install git unzip python3 build-essential zlib1g-dev libssl-dev coreutils util-linux
```

Clona la rama y copia el árbol completo a un directorio nuevo junto al clon. Así puedes restaurar los repositorios internos en la copia de trabajo y guardar tus cambios en la rama exterior de GitHub.

```bash
git clone --depth 1 --single-branch --branch laplace/q3-salto-1 https://github.com/guadalupejuan001-code/reverse-windows.git reverse-windows-salto
cd reverse-windows-salto
raiz_clon="$PWD"
fuentes="$raiz_clon/laplace/salto-1/Q3-Salto-1"
mkdir ../salto-1-trabajo
cp -a -- "$fuentes" ../salto-1-trabajo/
cd ../salto-1-trabajo/Q3-Salto-1
sha256sum --quiet -c SHA256SUMS
python3 -B preparar.py
bash probar.sh oraculo
```

Salvo donde se indique la raíz del clon, los comandos parten de la copia `Q3-Salto-1/`. `preparar.py` restaura cinco repositorios locales a partir de los archivos publicados y comprueba sus árboles Git. Funciona sin red. Entre las líneas de la primera prueba deben aparecer `SALTO_DIFFERENTIAL_PASS`, `SALTO_MATRIX_PASS`, `SALTO_GUARDS_PASS`, `SALTO_CYCLES_PASS` y `QUANTUM_X86_CARRY_PASS`. Los casos diferenciales deben indicar `differences=0`. El rechazo por las guardas debe indicar `published_changes=0`.

### Recuperar el ZIP original

Los dos archivos de [archivo/](archivo/) contienen, en orden, los bytes del paquete original. Esto permite recuperar exactamente el ZIP de la entrega, por ejemplo para llevarlo a otra máquina. Ejecuta estos comandos desde la raíz del clon con Bash.

```bash
mkdir ../salto-desde-zip
paquete="../salto-desde-zip/REVERSE-Windows-132.15-Q3-Salto-1.zip"
cat laplace/salto-1/archivo/parte-01 laplace/salto-1/archivo/parte-02 > "$paquete"
printf '%s  %s\n' c85bc59b6b50201e6caf09f2ad6d67ce9befde65103f20ce670b101e83718c57 "$paquete" | sha256sum -c -
unzip -q "$paquete" -d ../salto-desde-zip
cd ../salto-desde-zip/Q3-Salto-1
sha256sum --quiet -c SHA256SUMS
python3 -B preparar.py
```

## Qué prueba ejecutar

| Pregunta | Comando | Qué observar |
|---|---|---|
| ¿Concuerda el cálculo con el oráculo? | `bash probar.sh oraculo` | Enteros con acarreo, casos de grado seis y rutas de rechazo con ASan y UBSan. |
| ¿Sigue funcionando Q3 con operaciones fuera de la familia de Salto? | `bash probar.sh control` | `QUANTUM_X86_BENCH_PASS`. |
| ¿Cuánto cambia el tiempo de ese bucle en este anfitrión? | `bash probar.sh maquina` | Tres series de 15 parejas por turno, banderas y estados en cortes intermedios. Termina con `MACHINE_PASS` en cada serie. |
| ¿Llega el salto al flujo de arranque? | `bash probar.sh uefi` | `SALTO_UEFI_PASS` para la cadena compatible y `SALTO_PRIME_CONTROL_PASS` para Invitado Prime. |

El script recompila los binarios de cada banco. Guarda las mediciones nuevas en `nueva-corrida/`. Las muestras entregadas están en `resultados/`. Para comparar dos versiones sin mezclar sus salidas, usa un directorio distinto en cada ejecución.

```bash
SALTO_OUT="$PWD/corrida-base" bash probar.sh maquina
python3 -B pruebas/resumir.py resultados/muestras-*.csv
```

El banco ejecuta los mismos 18 bytes del bucle x86-64 en el anfitrión y en la VM. Con turnos de 49,152 instrucciones, la entrega original registró medianas de 0.059838 ms para Q3 + Salto y 0.600737 ms para el bucle nativo. Con turnos de 64, el anfitrión ganó las 45 comparaciones. La aplicación EFI sintética registró 391,674 pasos de Salto y la ISO Invitado Prime registró cero. Aún falta medir el arranque y la instalación de Windows 10 con Salto en ARM64.

## Dónde trabajar

Consulta el [diseño y los resultados](Q3-Salto-1/LEEME.md), los [parches aplicados a Q3](Q3-Salto-1/parches/) y las [revisiones del paquete](Q3-Salto-1/origen/versiones.json). Las rutas siguientes parten de `Q3-Salto-1/`.

| Archivo | Uso |
|---|---|
| [`Prime/deps/mundo-X/pc-android/native/x86_salto.inc`](Q3-Salto-1/Prime/deps/mundo-X/pc-android/native/x86_salto.inc) | Implementación de `CarryLoop::project`. Comprueba la forma del bucle y las diferencias finitas antes de publicar el estado. |
| [`Prime/deps/mundo-X/pc-android/native/x86_quantum_carry.hpp`](Q3-Salto-1/Prime/deps/mundo-X/pc-android/native/x86_quantum_carry.hpp) | Decodificador y ruta previa de Q3. |
| [`Prime/deps/mundo-X/pc-android/native/x86_cpu.hpp`](Q3-Salto-1/Prime/deps/mundo-X/pc-android/native/x86_cpu.hpp) | Entrada `Cpu::try_state_vector_batch`, presupuesto, rama, contador, banderas y contabilidad del salto. |
| [`Prime/src/android_boot_session.hpp`](Q3-Salto-1/Prime/src/android_boot_session.hpp) | Activación en el arranque y exportación del diagnóstico `quantum_x86`. |
| [`pruebas/maquina.cpp`](Q3-Salto-1/pruebas/maquina.cpp) | Ejemplo ejecutable de configuración, comparación Q3/Salto y comprobación paso a paso. |
| [`pruebas/oraculo.cpp`](Q3-Salto-1/pruebas/oraculo.cpp), [`pruebas/uefi.cpp`](Q3-Salto-1/pruebas/uefi.cpp) | Referencias numéricas y prueba con el flujo UEFI. |
| `LEEME.md`, `parches/`, `origen/versiones.json` | Demostración matemática, cambios respecto a Q3 y revisiones completas. |

Para comparar Salto con Q3 en código, mantén `enable_quantum_x86(true)` en ambos ensayos y alterna únicamente `Cpu::enable_salto(false/true)`. Sigue la configuración de `pruebas/maquina.cpp`. Activa el compositor, el circuito y el modo `LaplaceCycleMode::Act`, y comprueba `laplace_connected()`. En el diagnóstico, `quantum_x86.salto_steps` cuenta instrucciones resueltas, `salto_batches` cuenta lotes y `salto_max_degree` recoge el grado máximo. Los pasos de Salto ya están incluidos en el total de instrucciones proyectadas del intérprete.

Las revisiones restauradas quedan en HEAD separado. Antes de editar el proyector crea una rama local con `git -C Prime/deps/mundo-X switch -c trabajo-salto`. Para cambios de integración usa también `git -C Prime switch -c trabajo-salto`. Si una modificación de Mundo X va a compilarse con CMake o Gradle, confirma el cambio en su propio repositorio, actualiza el campo `commit` del componente `mundo_x` en `Prime/config/dependencies.lock.json` y vuelve a configurar la compilación. El proyecto comprueba la revisión y los archivos nativos. Los parches del ZIP ya están incorporados en las fuentes.

### Guardar cambios para el siguiente colaborador

Mantén la edición y las pruebas en tu copia de trabajo. Para una modificación del proyector y una prueba nueva en el oráculo, estos comandos copian solo esos dos archivos al árbol publicado. Ejecuta desde la copia donde hiciste la modificación. Las variables `fuentes` y `raiz_clon` son las que definiste al clonar.

```bash
bash probar.sh oraculo
motor=Prime/deps/mundo-X/pc-android/native/x86_salto.inc
prueba=pruebas/oraculo.cpp
cp -- "$motor" "$fuentes/$motor"
cp -- "$prueba" "$fuentes/$prueba"
git -C "$raiz_clon" switch -c desarrollo/salto-proyector
git -C "$raiz_clon" add -- "laplace/salto-1/Q3-Salto-1/$motor" "laplace/salto-1/Q3-Salto-1/$prueba"
git -C "$raiz_clon" diff --cached --stat
git -C "$raiz_clon" diff --cached --check
git -C "$raiz_clon" commit -m "Amplía Salto y verifica el caso en el oráculo"
```

Incluye por su ruta cualquier otro archivo que realmente hayas cambiado. Los directorios `.git` de las cinco revisiones restauradas y las compilaciones temporales pertenecen a la copia de trabajo. El manifiesto `SHA256SUMS` y `preparar.py` describen la instantánea 1.0. Para ensayar una edición del árbol exterior se puede ejecutar directamente `bash probar.sh oraculo` desde `laplace/salto-1/Q3-Salto-1/`. Si publicas una instantánea nueva que deba restaurarse, tendrás que actualizar las revisiones, los metadatos Git, el bloqueo de dependencias y su manifiesto de integridad para esa versión.

## Compilar y activar en Android ARM64

La receta de desarrollo requiere JDK 17, Android SDK 35, Build Tools 35.0.0, NDK 27.2.12479018 y CMake 3.22.1. El wrapper usa Gradle 8.9. La primera compilación puede necesitar red para descargar sus dependencias. Si ya tienes las herramientas de línea de comandos del SDK en `PATH` y el SDK configurado, ejecuta desde `Q3-Salto-1/`.

```bash
sdkmanager "platform-tools" "platforms;android-35" "build-tools;35.0.0" "ndk;27.2.12479018" "cmake;3.22.1"
(cd Prime/android && ./gradlew --no-daemon -PandroidAbi=arm64-v8a -PqramLab=true -PqramSideBySide=true :app:assembleDebug)
adb install -r Prime/android/app/build/outputs/apk/debug/app-debug.apk
```

La receta anterior genera una compilación de desarrollo. Si necesitas las funciones opcionales respaldadas por OpenSSL y libtpms, configura también los prefijos ARM64 instalados mediante las propiedades Gradle `-PprimeOpenSslRoot` y `-PprimeLibTpmsRoot`. Los requisitos de esos prefijos están en [PlatformSecurity.cmake](Q3-Salto-1/Prime/cmake/PlatformSecurity.cmake).

Esta variante de prueba usa el sufijo de aplicación `.qramlab.candidate`. Con la VM detenida, selecciona **Mundo X · Compositor de leyes** (nivel 4), **Laplace · Activo** y **Simulación cuántica x86**. Arranca por la ruta UEFI de USB, NVMe o disco. Exporta el diagnóstico de la misma sesión y busca `quantum_x86.salto_steps`. Un valor positivo acredita que ese invitado ejecutó al menos un tramo compatible. El ZIP contiene el código para construir la APK. La evidencia de ejecución incluida proviene del anfitrión Linux x86-64.

Para ampliar la familia reconocida, añade un caso al oráculo que cubra tanto el resultado como el rechazo cuando falte una condición. En la prueba de máquina compara el estado en un corte intermedio además del estado al terminar. Para una comparación con Windows 10, usa la misma ISO, estado inicial de QSSD, topología y punto de llegada. Informa juntos el tiempo real y los pasos que atendió Salto.
