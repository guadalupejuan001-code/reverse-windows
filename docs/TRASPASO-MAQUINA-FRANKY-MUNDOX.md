# Traspaso para otra IA: la máquina Prime, Reverse D Linux, la APK franky y Mundo X

Escrito por Claude el 21 de diciembre de 2026 para que ChatGPT (u otra IA) siga el trabajo sin romper nada.
Cubre la máquina entera, la ISO, la APK y, sobre todo, **cómo entender lo que X pide** cuando dice
"Mundo X", "nativo", "traductor propio", "carriles", "flow"…

Las cifras de aquí son medidas reales en el banco (x86-64 con lavapipe) o en la máquina emulada dentro de
este entorno. Nada está medido todavía en el teléfono (Galaxy S22, Adreno 730).

---

## 1. Qué es cada cosa

| Nombre | Qué es | Dónde vive |
|---|---|---|
| **Prime** | La máquina x86 completa: CPU Q3, placa C06, memoria QRAM, disco QSSD, UEFI propio, dispositivos PCI. | `laplace-v11/Fuentes/Prime` + `etapa1/terminalx/reverse-linux/q3-prime.patch` |
| **mundo-X** | La biblioteca base de la máquina (CPU x86, Éter, campo de estados, memoria). | `Prime/deps/mundo-X` + `q3-mundox.patch` |
| **Q3** | El núcleo x86 de la máquina. | mundo-X `pc-android/native/x86_cpu.hpp` |
| **Salto** | La "fruta" de X: calcula de golpe bucles de acarreo con diferencias finitas, exacto. | mundo-X `x86_salto.inc` |
| **Laplace** | El "demonio de Mundo X": mira el invitado y colapsa trabajo que puede calcular. Hoy hace en nativo los hashes y la cripto del invitado (SHA, AES-CTR, ChaCha20, GHASH, Poly1305, RSA), la verificación de la ISO y el desempaque del sistema. | `Prime/src/laplace_*.hpp` |
| **Éter** | La regla de fondo: describir el estado con reglas, no guardarlo entero. También el JIT clásico a ARM64, que queda de puente. | mundo-X `ether_*`, `x86_ether_arm64.*` |
| **QRAM** | Memoria por reglas: una página cero o con patrón es una regla, sin bytes. Lo que tiene datos vive en RAM del teléfono, y lo que no cabe se derrama al QSSD. | mundo-X `ether_state_ram.hpp`, `memory_fabric.hpp` |
| **QSSD** | El disco de la máquina (`qssd.rqvd` + índice `.rqix`). | `Prime/src/qssd_*.hpp` |
| **reverseGPU / GPU Mundo X** | La tarjeta gráfica de la máquina: puerta virtio-gpu, ranura PCI 4. | `Prime/src/puente/reverse_gpu.hpp`, `motor_mundox.hpp` |
| **Traductor Vulkan Mundo X** | Lo que hay detrás de la tarjeta: lee el Vulkan del invitado (Mesa Venus) y lo ejecuta en el Vulkan del teléfono. Sin virglrenderer. | `Prime/src/puente/mundox/` |
| **Cartero / traductor DirectX Mundo X** | DirectX 9, 11 y 12 desde Linux/Wine hasta la tarjeta, sin traducir dentro del invitado. | `Prime/src/puente/mundox_dx/` (ver su `LEEME.md`) |
| **Reverse D Linux** | El sistema operativo de X (base Ubuntu 24.04), con su escritorio, sus programas y FRANKY dentro. | ISO `reverse-d-linux-v12.iso` (no va en git: pesa 1,1 GB) |
| **franky (APK)** | La app: por fuera la IA FRANKY y por dentro la máquina corriendo Reverse D Linux. | `Prime/android/` + `.github/workflows/reverse-linux-maquina.yml` |
| **Borrador 54** (`desarrollo/milthon-54`) | Ruta de emergencia de FRANKY. **No tocar ni agregar**: X dice que no está listo. | — |

## 2. Cómo leer a X: lo que significan sus palabras

X habla en metáforas a propósito. No hay que tomarlo literal, ni descartarlo. Hay que encontrar la idea
técnica real y hacerla exacta. Esto es lo que entendí, y él lo confirmó con el trabajo:

- **"Mundo X" = las reglas de la casa, no una librería.** Toda pieza nueva sigue los mismos principios:
  1. **Reglas, no estado completo.** Se guarda y se envía la regla que produce el dato, o solo lo que
     cambió, nunca todo de nuevo (QRAM por reglas, deltas, estado repetido que no viaja).
  2. **Se materializa solo lo observado.** Nada se calcula ni se transfiere hasta que alguien lo mira
     (una grabación de Vulkan no se ejecuta hasta que se envía; una bandera de CPU no se escribe si otra
     instrucción la pisa antes de que nadie la lea).
  3. **Exacto siempre.** Cuadros exactos, nada inventado ni aproximado. Cualquier atajo tiene que dar
     bit a bit lo mismo que el camino largo, y se demuestra con oráculos, huellas de cuadro y fuzz.
  4. **Todo activo siempre.** Sin interruptores, sin "experimental", sin "por omisión apagado". Si una
     mejora es buena va encendida en todas las rutas. El único apagado permitido es para medir A/B en las
     pruebas (por ejemplo `PROBE_MUNDO_X=off`), nunca en la app.
  5. **Sin retroceso de velocidad.** Una mejora que hace algo más lento no es mejora.
  6. **No lineal / flow.** Trabajo repartido y en sinergia (carriles en paralelo, cada pieza hace lo que
     le toca), no fuerza bruta en un solo hilo ni copias de ida y vuelta.
- **"Nativo"** = corre en el código del teléfono (ARM64) o en el Vulkan del Adreno, no interpretado
  dentro del invitado x86.
- **"Traductor nativo propio de Mundo X"** = un solo traductor, propio y generado desde las cabeceras
  oficiales, sin cadenas de traductores ("no quiero mucho trámite"). Ejemplos:
  - Gráficos: juego → **un** traductor Mundo X → Vulkan → Adreno.
  - DirectX: el invitado no traduce nada. El "cartero" lleva las llamadas DirectX tal cual a la tarjeta,
    y la tarjeta las ejecuta en nativo con los motores DXVK y VKD3D-Proton compilados para el teléfono,
    que llaman directo al Vulkan del Adreno.
- **"Cartero"** = el lado del invitado (DLL de Wine o biblioteca de Linux): solo empaqueta y envía.
  **"Tarjeta"** = el lado de la máquina, que ejecuta.
- **"Carriles"** = líneas paralelas: carriles de RAM para las vCPU (cada vCPU corre fuera del bus de
  control mientras puede) y anillos de la GPU (hasta 64 por contexto, cada uno con sus fences).
- **"vCPU Mundo X"** = vCPU propias de X: corren en carriles, hacen LOCK/XCHG como atómicos del
  anfitrión sin tomar el bus, y solo van al bus para dispositivos, HLT y lo que no tiene ruta atómica.
- **"Intérprete Mundo X"** = el intérprete que lee cada tramo de código una sola vez, lo guarda como plan
  y lo vuelve a ejecutar sin decodificar.
- **"La fruta" / "fruta del diablo algorítmica"** = un algoritmo propio que calcula de golpe algo que
  normalmente se hace paso a paso (Salto, Laplace). Siempre exacto y con su demostración.
- **"Ponerlo a prueba / fuzzing mental"** = X quiere que uno busque los límites de sus ideas, no que las
  acepte por ser suyas. Si algo no se puede, hay que explicarle bien por qué ("soy muy necio"). Si él
  propone otra solución, hay que trabajarla en serio.
- **"Revisa mi contexto"** = antes de proponer algo hay que mirar lo que ya existe (sus repos, la ISO, los
  chats anteriores). No proponer lo que ya tiene.
- **"¿Te pedí esto?"** = no agregar piezas ni decisiones de diseño que no pidió sin preguntarle antes.

Forma de responderle: siempre en español, corto y con números concretos. Si no entiende algo, una sola
idea por mensaje y con analogías cotidianas. Cuando escribe "(working)" está esperando, y solo hay que
decirle qué se espera exactamente. Cuando escribe "(thinking)", hay que soltarle ideas y conexiones.

## 3. La máquina: cómo está armada hoy

- **CPU:** Q3 con el intérprete Mundo X (planes por página física de código, invalidados por la versión
  de página; banderas que solo se calculan si alguien las observa; micro-TLB de datos). El traductor
  Éter a ARM64 queda de puente. Las vCPU Mundo X corren en carriles de RAM con atómicos del anfitrión.
  En el arranque de Reverse D Linux medí unos 29 millones de pasos por segundo en este servidor x86 de 2
  núcleos (8 a 16 vCPU emuladas).
- **Memoria:** QRAM por reglas. El invitado ve 64 GiB lógicos. virtio-balloon (`src/virtio_balloon.hpp`)
  solo usa el informe de páginas libres: lo que Linux libera vuelve a ser regla, sin bytes en el
  teléfono. Así se logra memoria usable ficticia, más de la que hay físicamente.
- **Disco:** QSSD por NVMe, con extents y digest de 8 bytes. El UEFI propio arranca el kernel de la ISO
  (`initrd=\initrd quiet console=ttyS0`).
- **GPU:** reverseGPU (virtio-gpu 1AF4:1050, ranura 4). Su ventana de memoria es QRAM de la máquina
  (memoria unificada CPU/GPU, sin copias). RESOURCE_FLUSH entrega solo el rectángulo que cambió.
- **Laplace en el arranque:** verifica la ISO entera en nativo (sha256 en unos 213 s en este servidor) y
  desempaca la raíz del sistema una sola vez por versión de la ISO.
- **Apagar = dormir (S3):** "Apagar" guarda el estado y la próxima vez despierta ahí mismo. Una vez
  instalado, el sistema no necesita la ISO completa: solo para instalar o actualizar.

## 3b. El procesador: Núcleo Mundo X (23 de diciembre)

X pidió cambiar el procesador entero: que siga siendo x86 por fuera, pero sin ir instrucción por
instrucción. Esto es lo que hay hoy y lo que todavía no.

**Qué hace el núcleo** (`deps/mundo-X/pc-android/native/x86_mundo_x_interpreter.inc`, `x86_cpu.hpp`):

- **Traduce cada tramo una sola vez** a un plan de operaciones propias (hasta 16 por tramo). No vuelve
  a leer ni a decodificar x86 mientras la página de código no cambie.
- **Memoria directa:** cada página que toca queda como un puntero a sus bytes (`MxDirect`, 256 de
  lectura y 256 de escritura por procesador). Las cargas y guardados van ahí sin traducir la dirección
  otra vez. Valen mientras no cambien las tablas de páginas, CR3, el privilegio ni el mapa de páginas.
- **Tramos encadenados:** cada plan recuerda sus dos sucesores (`MxPlan::next`). 9 de cada 10 pasos de
  un tramo al siguiente no buscan nada.
- **Nivel directo:** MOV, ALU, TEST, LEA, PUSH/POP, CALL/RET, saltos, CMOV, SETcc, desplazamientos y
  rotaciones, IMUL, BSWAP, bits, y el SSE2 entero que más corre (MOVDQA/MOVDQU/MOVUPS, PXOR, POR, PAND,
  PCMPEQ, PMOVMSKB, PADD/PSUB, PSHUFD, PUNPCKL, MOVD/MOVQ). Todo lo que puede fallar se pide antes de
  cambiar nada; si no se da, la operación pasa intacta al nivel general (las funciones del escalar).
- **Reglas de Mundo X dentro:** banderas que nadie observa no se calculan; los bucles que una ley
  resuelve siguen yendo a Laplace.

**Lo que todavía no es:** no emite código ARM64 por tramo. Es un motor de tramos ya traducidos, no un
generador de código máquina. Éter sigue en el teléfono mientras tanto. El emisor ARM64 del núcleo es el
paso que sigue.

**Cuatro frenos del sistema que encontré midiendo** (valen para cualquier motor, también para Éter):

1. **La sonda de Windows corría en Linux.** `WindowsBootReadiness` busca la identidad de Windows 10 en
   cada vuelta a modo usuario. En Linux nunca la encuentra, así que cada llamada al sistema sacaba al
   procesador de su carril, tomaba el bus y daba un paso escalar. Ahora, si no la encuentra, pregunta
   cada vez más espaciado (4096 instrucciones, doblando hasta 16 millones). En Windows no cambia nada:
   la primera lectura nunca se retrasa.
2. **La vigilancia de tablas de páginas era una cubeta de 4096 bits.** Una página normal que compartía
   cubeta con una tabla tiraba todas las traducciones de todos los procesadores: 997 mil de 1,01
   millones de veces por arranque eran falsas. Ahora hay un conjunto exacto detrás de las cubetas
   (`MemoryFabric::page_table_member`): 1,12 millones de descartes bajaron a 124 mil.
3. **Linux tiraba el reloj.** Compara el TSC con el HPET, ve que el tiempo avanza entre dos lecturas
   suyas (el trabajo de los otros procesadores) y marca el TSC como inestable. Pasó en 4 de 11 arranques
   con 2 procesadores; con 8 debería pasar más (no lo medí). Desde ahí cada lectura de reloj es un acceso al HPET por
   el bus, que para a todos los carriles, y los programas pierden el reloj sin llamada al sistema. La
   máquina ahora arranca Linux con `tsc=reliable` (`terminal_native.cpp`) y un procesador en su carril
   lee el contador sin pedir el bus (`Cpu::set_lane_timestamps`): 860 mil turnos de bus menos.
   Un Linux dormido por la APK anterior despierta igual (probado), pero es el kernel de antes, sin
   `tsc=reliable`: conserva el contador que sincroniza en cada lectura y sus imágenes siguen siendo
   versión 2. Para que este arreglo valga hay que reiniciar Linux una vez (`sudo reboot`).
4. **Las páginas que el firmware cargó de la ISO se leían siempre por el bus.** Ahora, la primera vez
   que un carril no puede leer una, el bus la vuelve página normal (`promote_read_page`): 1 millón de
   turnos de bus bajaron a 30 mil.

También: turnos de bus cortos (16 pasos, doblando hasta 512, en vez de 512 fijos).

**Números.** Servidor x86 de 2 hilos, 2 procesadores del invitado, arranque de Reverse D Linux v12 hasta
el prompt más una copia de archivos. Es el `linux_boot_probe` de la sección 8 con
`PROBE_CMDLINE='initrd=\initrd quiet console=ttyS0 tsc=reliable nr_cpus=2'` y esta entrada:
`cp -a /usr/share/doc/[a-c]* $B/; sync; find $B -type f -printf . > /tmp/n; stat -c ARCHIVOS-%s /tmp/n;
cat $B/*/copyright > /tmp/c; md5sum /tmp/c`. La entrada no puede llevar `|`: el probe lo toma como Enter.
Antes y después medidos uno detrás del otro, porque la velocidad de este servidor cambia hasta 40 %
de una hora a otra:

| | Hasta el prompt | Total | CPU usada |
| --- | --- | --- | --- |
| Motor anterior | 317 s | 361 s | 489 s |
| Núcleo Mundo X | 131 s | 160 s | 198 s |

Son 2,2 a 2,5 veces. El resultado es idéntico (39 archivos, md5 `d9989a46…`); la prueba larga también
(974 archivos, md5 `bc5fb332…`). Turnos de bus por arranque: 2,1 millones → 0,76 millones.
**En el teléfono no está medido.** El medidor de la APK (segunda línea verde) ahora separa `núcleo` de
`paso`.

**Pruebas.** El fuzz diferencial (`x86_ether_fuzz_test`) cubre las formas nuevas: 33 mil comparaciones
contra el paso a paso, 0 diferencias. Pasan 40 pruebas de CPU, carriles, memoria y reloj. Cinco fallaban
ya antes de este trabajo, con el mismo mensaje en el código anterior: `smp_guest_test`,
`pc_memory_fabric_test`, `ci_mulsub32_smp_test`, `x86_memory_law_test` y `x86_laplace_cycle_test` (este
no compila). `x86_laplace_user_page_test` la cambié: describía la cubeta compartida, que ya no existe.

**Cómo medir.** `linux_boot_probe` imprime al final contadores por causa: `[causa]` (por qué un
procesador deja su carril), `[bus]`, `[espera]`, `[escalar]` (por qué un paso fue escalar), `[pt]`
(qué tira las traducciones), `[mx]` (formas que siguen en el nivel general o en el escalar). Cada
arreglo de arriba salió de uno de esos contadores, no de una suposición.

**Lo que falta en el procesador:**

1. El emisor ARM64 por tramo.
2. Las formas que todavía corren paso a paso (unos 32 millones de pasos por arranque): `LOCK CMPXCHG`,
   `CLI`/`STI`, `PUSHF`, `LOCK INC/DEC`, `XADD`, `SHRD`, `STOS`/`MOVS` sueltos, `SWAPGS`, `STAC`/`CLAC`.
3. Las páginas directas se sueltan cuando cambia el mapa de páginas de cualquier página (3,8 millones
   de veces por arranque). Hace falta validez por página.
4. Medir en el S22.

## 3c. El disco: QSSD por regla y sistema sin instalar (23 de diciembre)

X pidió: "reworkea el qssd, dale características mundo X, no quiero nada lineal". Lo lineal del disco era
la instalación: la v12 leía 1,1 GB, los descomprimía y escribía 2,9 GB byte por byte (213 s + 846 s).

- **Cita** (`Media=7` en `src/qssd_disk.hpp`): un bloque que es un pedazo de la ISO se guarda como
  "ISO, byte N" (72 bytes) y no como 4096 bytes. La RAM ya sabía qué páginas son citas de la ISO
  (`EtherStateRam::media_citation`); el NVMe (`qssd_nvme_installer.hpp`) las pasa al disco al escribir.
  El disco compara con la ISO antes de creer la cita y verifica la huella al leer. Abre y compacta sin
  la ISO. Prueba `tests/qssd_media_citation_test.cpp`.
- **ISO v13** (`etapa1/terminalx/reverse-linux/iso-v13/`): el sistema va sin comprimir en la ISO y se
  monta directo desde ella con lectura directa. No hay instalación: 0 s, y el disco queda en 4,2 MB tras
  el primer arranque. La ISO se verifica en 58 s (antes 213 s) sin que el invitado toque un byte. La ISO
  tiene que seguir en el teléfono. Números y pruebas en el `LEEME.md` de esa carpeta.
- Ojo al tocar esto: en cuanto el procesador del invitado **lee** una página citada, la máquina la
  convierte en página corriente (trae sus bytes). Por eso `reverse-cita` escribe primero y suma después,
  y la suma no toca las páginas.

## 3d. Lo que todavía es lineal (medido el 23 de diciembre)

Perfil de un arranque completo (tiempo del anfitrión) y contadores de una corrida de 29 700 millones de
pasos. En orden de peso:

1. **El núcleo ejecuta los planes operación por operación**: `mx_run` + `mx_plan_run` = 46 % del tiempo.
   Los tramos se traducen una vez, pero cada operación traducida la sigue despachando un bucle. Es lo
   más grande que queda. El arreglo es emitir código ARM64 por tramo (no está hecho).
2. **Instrucciones que aún van una por una (escalar)**: 161,6 millones de pasos (0,54 %), pero 50 s de
   bus. Las que más: LOCK CMPXCHG 32,5 M · CLI 23,1 M · STI 18,5 M · PUSHF 16,4 M · grupo FF 13,8 M ·
   grupo 80 12,6 M · SHRD 11,3 M · STOS 8,9 M · XADD 7,3 M · XCHG 6,7 M · RDTSC 4,8 M.
3. **Operaciones dentro de planes que caen al tramo general**: 100 millones (SSE: PCMPEQB-variantes 66:64
   6,1 M, desplazamientos 66:72 4,8 M; desplazamientos por CL 8,8 M).
4. **Carriles esperando al bus**: 32,4 s en 2,4 M de veces; cesiones 2,0 M.
5. **Buscar la página en cada acceso** (`EtherStateRam::find_page`): 3,7 %.
6. **Páginas directas que se sueltan**: 14,9 M (por el carril 6,8 M, por el mapa 4,8 M, por privilegio
   1,8 M, por vigilancias 1,9 M): cada una vuelve a resolverse.
7. **Disco**: el QSSD saca una huella bloque por bloque (4096 bytes) en cada escritura y lectura. La
   instalación lineal ya no existe (3c).
8. **Sin medir en esta ronda** (hace falta una corrida con un juego): GPU Mundo X, cartero DirectX, sonido
   y red.

Pruebas del disco que fallan igual en lo publicado antes de este cambio (causa probable, sin confirmar: esperan el formato de antes del
índice al cerrar limpio): `qssd_disk_test` ("tampered complete QSSD record was accepted"),
`qram_qssd_seed_dma_test`, `c08_maintenance_test`. La lectura sigue verificando la huella de cada bloque.

## 3e. Núcleo Mundo X nativo: los tramos como código ARM64 (23 de diciembre)

X pidió: "traducir todo x86 a instrucción nativa del cpu de android", nada operación por operación.
Hasta aquí el núcleo traducía cada tramo una vez pero un bucle seguía despachando sus operaciones
(`mx_run`, 46 % del tiempo del servidor). Ahora un tramo que vuelve 16 veces se emite como código ARM64
y desde entonces lo ejecuta el procesador del teléfono.

- `deps/mundo-X/pc-android/native/x86_mundo_x_arm64.inc`: ensamblador A64 propio y `Cpu::mxj_compile`.
  Usa el almacén de código de Éter (`ether_arm64::CodeArena`, dos vistas: escribir y ejecutar).
- El código emitido es el tramo directo de `mx_run` y nada más: registros, y RAM por los bytes de una
  página ya concedida (`mx_dread_`/`mx_dwrite_`, con su máscara y el orden de memoria del carril). No
  llama a nada ni guarda estado del invitado en registros del anfitrión entre operaciones: puede salir
  antes de cualquier operación con todo lo anterior confirmado, y `mx_run` sigue desde ahí como siempre.
  Devuelve: operaciones retiradas, `kMxjBranch`/`kMxjTaken` (el salto lo confirma `mx_run`), `kMxjRip`
  (RET, CALL o salto indirecto: el código escribió RIP).
- `mxj_gate_`: lo que `mx_run` decide en el momento (CALL vigilado por el códec Laplace o el lector WIM;
  SSE utilizable). El código lo consulta y devuelve la operación si no toca.
- El código no depende de dónde vive el tramo (lee RIP al correr): `mxj_codes_` lo guarda por los bytes
  del tramo, y un tramo releído (su casilla fue ocupada y devuelta) lo encuentra sin emitir de nuevo.
- Si el teléfono no da memoria ejecutable, `mxj_dead_` y todo sigue como antes.
- Medidor de la APK: `núcleo N % (nativo M %)`; M es la parte del núcleo que corrió como ARM64.

### Qué emite

MOV, ADD/OR/AND/SUB/XOR/CMP/TEST (8, 16, 32 y 64 bits, con AH/CH/DH/BH), INC/DEC, NOT/NEG, LEA,
PUSH/POP/LEAVE, MOVZX/MOVSX/MOVSXD, CBW/CWD, CMOVcc, SETcc, Jcc/JMP, CALL/RET, CALL y JMP indirectos,
SHL/SHR/SAR/ROL/ROR de 32 y 64 bits (inmediato y CL), IMUL de 32 y 64, BT/BTS/BTR/BTC, BSF/BSR, BSWAP y
SSE2 entero (MOVDQA/MOVDQU/MOVAPS/MOVUPS, MOVD/MOVQ, PMOVMSKB, PXOR/POR/PAND/PANDN, PCMPEQB/W/D,
PADD/PSUB B/W/D/Q, PMINUB/PMAXUB).

En un arranque de Reverse D Linux hasta el escritorio (medido en el servidor con
`-DMUNDO_X_MEASURE_EMITS` y `PROBE_EMITS=1`): **7 123 357 031 de 7 152 947 990 operaciones de tramo
(99,59 %)** son de las que se emiten. Lo que queda para el intérprete del tramo: SSE restante 13,3 M,
ADC/SBB 8,0 M, MUL/DIV 5,2 M, desplazamientos RCL/RCR y de 8/16 bits 1,7 M, BT sobre RAM con índice en
registro 1,4 M.

### Pruebas

- Diferencial ARM64 (bajo qemu-aarch64), candidato nuevo "nucleus" (sin bloques de Éter, cada tramo
  como código ARM64 desde su primera corrida) contra el paso escalar: registros, banderas, RIP, XMM,
  memoria y cuenta de pasos. El generador ganó las formas que no hacía (acumulador corto, PUSH imm y
  PUSH r/m, CBW, BSWAP, JMP indirecto, AH/CH/DH, rotaciones y CL). Resultado en el resumen de la entrega.
- Banco de un bucle largo (`--bench 250000`, 2,37 M de pasos, mismo resultado que la referencia), bajo
  qemu-aarch64: 64 ns por paso como ARM64 contra 198 ns con el intérprete del tramo (3,1×). qemu emula el
  ARM64, así que la razón aproxima cuántas instrucciones menos se ejecutan; **el número real es el del
  teléfono y no está medido**.
- Servidor x86: no emite (no es ARM64); arranque exacto (39 archivos, md5 `d9989a46…`).

### Lo que NO está hecho

- Éter sigue corriendo primero en el teléfono (leyes → Éter → series → tramos → escalar): el nativo
  actúa sobre la parte que llega a los tramos. Para decidir si los tramos pasan delante de Éter hace
  falta el medidor del teléfono (Éter %, núcleo %, nativo %).
- El código emitido carga y guarda cada registro del invitado en cada operación (sin registros del
  anfitrión entre operaciones) y calcula las banderas completas cuando son observadas. Siguiente paso
  de velocidad: registros en caché por tramo y fusionar CMP/TEST con su Jcc.
- Las formas de la lista de arriba que quedan en el intérprete, y las ~161 M de instrucciones que nunca
  entran en un tramo (LOCK CMPXCHG, CLI/STI, PUSHF…: sección 3d).

## 3f. Éter apagado, salida del paso escalar y origen del código (23 de diciembre, tarde)

X: "el viejo no nos sirve, es lento, no tiene Mundo X"; "crea a mundoX86": un traductor nativo propio,
x86 natural en ARM64, nada "lento la primera vez". Su idea central: **la identidad del código es su
origen** (de qué byte de la ISO viene), no su contenido; entonces "ejecutar en esta dirección" puede
ser "ve a lo nativo del byte N de la ISO", hecho de antemano. InfiniteCore se queda como está.

Hecho en esta entrega:

- **Éter ARM64 apagado** en la máquina (`android_boot_session.hpp`, `c06_motherboard.hpp`): en el
  teléfono el orden queda leyes → núcleo Mundo X (tramos nativos) → escalar, el mismo del servidor.
- **Formas que salieron del paso escalar** (ahora van en los tramos, `x86_mundo_x_interpreter.inc`):
  LOCK sobre ADD/OR/AND/SUB/XOR, INC/DEC, NOT/NEG y BTS/BTR/BTC inmediato (`MxOp::lock`; en un carril,
  un compare-and-swap del anfitrión como `lane_atomic_rmw`), XCHG, XADD, CMPXCHG, SHLD/SHRD, CLI, STI
  (con su sombra: la operación siguiente corre y el tramo sale), PUSHF, CLD/STD, RDTSC, SWAPGS, PAUSE.
  Medido en un arranque: los pasos escalares por "forma fuera de los tramos" bajaron de 31,7 M a 10,6 M.
  Velocidad en el servidor: igual (182 s contra 184 s). Aún no se emiten como ARM64 (los ejecuta el
  intérprete del tramo). Quedan fuera: REP de cadenas, 0F 38, CMPXCHG8B/16B, IRET, MOV de segmentos,
  XCHG corto con RAX, ADC/SBB, y las instrucciones que cruzan el borde de una página.
- **Origen de una página** (`MemoryFabric::page_origin`): una página que era cita de la ISO y recibe sus
  bytes para ser leída conserva su origen mientras no se escriba (queda vigilada; una escritura cambia
  su versión). Antes lo perdía.
- **ISO v14** (`etapa1/terminalx/reverse-linux/iso-v14/`): el sistema como imagen ext4 de bloques de
  4096 en la ISO. Con squashfs (v13) Linux copiaba cada página y ninguna de programas conservaba origen.
  Medido (tramos de programas leídos con origen conocido): v13 0 de 2,7 M; v14 1,80 de 3,15 M (57 %).
  Núcleo de Linux 4 % (viene comprimido y se parcha: para él, cargar la máquina ya encendida).

Pruebas: diferencial x86 6 000 comparaciones y ARM64 (qemu) 5 280, 0 diferencias, con las formas nuevas
en el generador; arranque exacto en el servidor (39 archivos, md5 `d9989a46…`) con v12 y v14. La máquina
entera compilada para ARM64 y corrida bajo qemu-aarch64 (Éter apagado, núcleo nativo, 2 procesadores)
pasó el núcleo de Linux, el initrd, el disco y llegó a "Welcome to Reverse D Linux"; no se esperó al
escritorio (la emulación va a menos de 1 M de pasos por segundo). **Nada medido en el teléfono.**

Falta de mundoX86: rastrear el 43 % de programas sin origen; la ISO traducida (tabla byte N → nativo,
hecha al armar la ISO) y el salto por origen; tramos encadenados entre sí; registros del invitado en
registros del anfitrión. Dirección de X para el código que nace al correr y los eventos (no construir
todavía): tres capas, Mundo X arriba guardando reglas, Laplace fuera de la máquina, la máquina abajo;
Laplace se engancharía en el bus de control de la placa (eventos) y en lo que escribe `save_sleep_image`
(estado completo).

## 3g. Bus Mundo X: fila solo donde el orden cambia el resultado (23 de diciembre, noche)

El teléfono (Galaxy S22) corre la máquina con 8 procesadores; las pruebas del servidor eran con 2.
Su JSON mostró el ahogo: 1 de cada 4 pedidos del bus lo encontraba ocupado, 643 µs de espera media,
y la velocidad caía de 19,5 a 3,3 M pasos/s cuando despertaban los 8. Tomar el bus
(`BusMutex::lock`, `lane_bus.hpp`) saca a todos los demás de su carril.

Medido en el servidor con `nr_cpus=8` y la ISO v14 (`/tmp/qt/r8.sh`): 2.958.334 turnos del bus y
108 s de espera en un arranque de 11,9 mil millones de pasos.

Dos reglas, las dos en `src/c06_motherboard.hpp` y `x86_cpu.hpp`:

1. **Lo que es de un solo procesador no entra a la fila** (`Cpu::lane_apic_write_hook`,
   `lane_apic_read_hook`, `lane_deadline_write_hook`): el fin de su interrupción (EOI de una línea
   que no es de nivel), el plazo de su temporizador (MSR 0x6E0, si no está vencido), el destino del
   próximo aviso (ICR alto), la lectura de sus registros APIC sin reloj y las bases FS/GS. Lo que sí
   concierne a otros (línea de nivel, plazo vencido, mandar el aviso) sigue por el bus.
   Tras un EOI en el carril se vuelve a tomar el límite (`take_lane_board_event`).
2. **A cada procesador solo lo corta su propio temporizador** (`lane_batch_limit`): antes el plazo
   más cercano de cualquiera de los 8 cortaba los 8 carriles y cada uno tomaba un turno (68 de cada
   100 turnos). El primer procesador listo de cada reparto (`lane_watch_id_`) sigue mirando la placa
   entera: aparatos y plazos de los que duermen. Solo con el reloj activo.

Resultado con 8 procesadores (por mil millones de pasos): turnos 248 mil → 109 mil; espera 9,1 s →
4,2 s. Archivos del sistema exactos (md5 de python3.12, bash y libc iguales a los del árbol).
Con 2 procesadores y la v12: ARCHIVOS-39 y md5 `d9989a46…` exactos, 290,7 s contra 285,7 s (igual).

Segunda ronda (misma noche), las tres juntas:

3. **El vigilante solo mira a los dormidos** (`lane_running_mask_`): los plazos de los procesadores
   que corren a su lado ya no lo cortan.
4. **Dormirse en el carril** (`Cpu::lane_halt_hook`): HLT con interrupciones abiertas y nada que
   recibir no toma el bus; la parte del reparto de ese procesador termina ahí. El procesador de
   arranque y el vigilante siguen por el bus (llevan los aparatos).
5. **Viaje corto para recibir la propia interrupción**: 16 pasos en vez del turno entero.

Con 8 procesadores: 83 mil turnos por mil millones de pasos (eran 248 mil), HLT por el bus 180 mil →
56 mil. El tiempo de pared en el servidor (2 núcleos para 8 hilos) varía ±10 % entre corridas
iguales: ahí solo valen las cuentas de veces. Con 2 procesadores y la v12: exacto, 37,8 contra
37,4 s por mil millones de pasos (igual).

Tercera ronda (madrugada del 24):

6. **El fallo de página propio se entrega en el carril** (`Cpu::step`, rama `lane_delivery`): el
   marco del manejador se escribe con las reglas del carril; si un byte no es del carril, o el
   recorrido de tablas marcó una violación, se deshace todo y el bus repite la instrucción.
7. **La interrupción propia se recibe en el carril** (`lane_deliver_irq`,
   `Cpu::raise_external_irq_on_lane`): solo el caso simple; línea de nivel, líneas de aparato
   (ATA, SCI, RTC) y el vigilante del reloj siguen por el bus. Solo procesadores secundarios.

Con 8 procesadores: 72 mil turnos por mil millones de pasos (eran 248 mil) y 2,4 s de espera (eran
9,1 s); archivos exactos. Con 2 procesadores y la v12: exacto; 190 a 199 s de pared en tres corridas
contra 191,6 s de la versión anterior al bus (igual). Ojo al medir con `b4.sh`: la primera corrida
tras una pausa paga la copia en frío del disco p16 (5,6 GB), unos 60 s que no son de la máquina.

Cuarta ronda (madrugada del 24):

8. **Los plazos de reloj no cortan ningún carril** (`lane_batch_limit_`). Medido: de 405 mil carriles
   que llegaban a su límite, 218 mil era por su propio plazo y 115 mil por el de un dormido (el resto,
   sin atribuir). Con el reloj activo un plazo vence por el reloj, y el reloj se pone al día (y vence
   todo plazo, dormido o despierto) en cada reparto, a lo sumo a un tramo de 4096 pasos, y en cada
   turno del bus. El reloj sigue siendo uno solo (`sync_active_clock`): el tiempo del invitado se
   paga con los pasos de todos los procesadores, y eso no se tocó.

Con 8 procesadores: 41 mil turnos por mil millones de pasos (eran 248 mil) y 2,2 s de espera (eran
9,1 s); archivos exactos; Linux no se queja del reloj (sin "clocksource", "rcu stall" ni "soft
lockup" en la consola). Con 2 procesadores y la v12: exacto, 198 s en dos corridas.

Medición aparte (`[mx] repeticion`, sonda con `PROBE_EMITS=1`): de 11.330 millones de operaciones de
plan de un arranque con 8, el 79,5 % no repite un ciclo corto de planes (hasta 8), el 15,2 % va en
repeticiones de 16 vueltas o más y el 5,4 % en 128 o más.

Antes de la cuarta ronda quedaba en la fila (un arranque con 8, 845 mil turnos): el carril que llega a su límite 383 mil (el
vigilante y el plazo propio de cada uno); pedidos al bus 433 mil, de ellos: primera escritura en una
página que hay que preparar 91 mil, atómicas sobre esas páginas 100 mil, mandar un aviso a otro
procesador 51 mil, escritura en la zona con vigilancia de escritura 39 mil, HLT del procesador de
arranque y del vigilante 40 mil. Y la regla de fondo sigue: quien toma el bus saca a los demás de
su carril (`BusMutex::lock`). `[escribe]` y `[turno]` en la salida de la sonda dan el desglose.

## 4. Gráficos: el traductor Vulkan Mundo X (`src/puente/mundox`)

- Mesa Venus en el invitado → reverseGPU → `motor_mundox.hpp` → decodificador **generado**
  (`gen/generar.py`, desde los codificadores Venus de Mesa 25.2.8: 312 comandos, 296 ejecutados en el
  anfitrión) → Vulkan del teléfono (abierto con `dlopen`). No usa virglrenderer.
- Reglas Mundo X que aplica: una grabación es una regla (se guarda como bytes y se ejecuta solo cuando
  algo la observa), se reutiliza si ya existe con los mismos descriptor sets, y se omite el estado que
  se repite. Los anillos giran con el pulso de la máquina y los fences se contestan cuando la GPU real
  terminó.
- Pruebas: fuzz de ida y vuelta bit a bit contra Mesa, y escenas en el banco.

## 5. DirectX: el cartero y la tarjeta (`src/puente/mundox_dx`)

El detalle completo está en `src/puente/mundox_dx/LEEME.md`. Lo esencial:

- **Ruta:** juego DirectX → cartero (en Linux nativo, o `dxgi.dll`/`d3d9.dll`/`d3d11.dll`/`d3d12.dll` en
  Wine) → canal virtio-gpu capset 24 → tarjeta (`libmundox_dx.so` en la APK) → DXVK (D3D9 y D3D11) y
  VKD3D-Proton (D3D12) compilados para el teléfono → Vulkan del Adreno. Opción A: los cuadros van directo
  a la pantalla del teléfono.
- **Generado, no escrito a mano:** `gen/generar_dx.py` lee las cabeceras (mingw-w64 de DXVK native y las
  D3D12 de VKD3D con `widl`) y escribe las tres familias: D3D11/DXGI 525 métodos, D3D12 268 y D3D9 223.
  Lo especial (trazado de rayos, grafos de trabajo, Map, Lock…) está a mano en `mxdx/*_rt.hpp`,
  `*_extra.hpp`, `*_impl.hpp`.
- **Formato:** cada comando es `[u32 cmd][u32 largo][u64 objeto][args]`. Lo asíncrono va en lotes y lo
  síncrono vacía el lote. GUID con presencia (u8 + 16 bytes), textos anchos (u8 + u64 + u16) y salidas
  de ida y vuelta (el juego manda lo que tiene y la tarjeta parte de eso).
- **Objetos:** una cuenta de referencias por objeto para todas sus caras, como en el motor. La tarjeta
  da un solo número por objeto (identidad COM por IUnknown).
- **Reglas Mundo X en el cartero** (todas encendidas siempre):
  - El estado repetido no viaja.
  - Las respuestas que no cambian se recuerdan: descripciones, capacidades, huellas de copia, tamaño
    previo de estructuras de rayos, identificadores de sombreadores y programas, nodos de grafos y
    baldosas.
  - Unmap y Lock mandan solo los tramos que cambiaron.
  - **Lecturas por diferencias** (nuevo en v3): lo que se lee una y otra vez tiene copia en los dos
    lados, y la tarjeta manda solo los bloques de 256 bytes que la GPU cambió. Se compara byte a byte.
    Tope de 128 MiB por lado.
- **Lo que cubre:** DirectX 12 completo (trazado de rayos con estado de objetos y estructuras de
  aceleración, ray query, baldosas, posiciones de muestra, bibliotecas de pipelines y su caché,
  metacomandos, grafos de trabajo, configuración del dispositivo y SDK Agility, deserializadores y avisos
  de destrucción). D3D11 con baldosas, enlace de clases, 11.1–11.3 y superficie DXGI (Map y GDI).
  D3D9 completo.
- **La tarjeta se defiende** de un invitado roto o malicioso. Antes de llamar al motor revisa: tipos con
  QueryInterface, longitudes, descriptores dentro de montones vivos, direcciones de GPU de recursos
  vivos, vistas que caben en el recurso (mips, capas, planos y formatos que existen), firmas raíz RTS0,
  suma MD5 del contenedor DXBC/DXIL (como Windows), listas abiertas, un montón visible de cada tipo, y
  recursos compartidos solo en GPU.

### Números (banco, lavapipe)

- **Huellas de cuadro idénticas antes y después de cada cambio** (si cambian, algo se rompió):
  - DX12: `2b8f93aba2857b83`, y `c3ff39864a7a7b83` en modo flujo.
  - DX11: `1c00fecb5b4b2b83`.
  - DX9: `d6be3ea3f5c32183`.
  - Extras D3D11: `346ea4f066f87363`.
- **Batería de VKD3D-Proton, 599 pruebas** directo contra el cartero: 591 iguales. Las 8 restantes:
  - 4 preguntan por la interfaz Vulkan de VKD3D-Proton, que no cruza al invitado.
  - 1 abre un montón desde memoria del proceso, que no cruza.
  - 1 lee más allá de su búfer.
  - 2 son de lavapipe.
- **Fuzz con ASan** sobre grabaciones reales (`banco/fuzz12.sh`): DX9, DX11, DX12 y trazado de rayos sin
  caídas. Quedan dos caídas del motor con datos mutados en la grabación de baldosas
  (`SetDescriptorHeaps` y `Close` sobre listas en estados imposibles). No pasan con un juego normal,
  pero son lo siguiente que hay que cerrar.

## 6. Reverse D Linux v12 (la ISO; la v13 está en 3c)

- Base Ubuntu 24.04 (kernel 6.8), escritorio propio (`reverse-escritorio`), apagar = dormir
  (`reverse-dormir`), llaves SSH, consola en COM1, pantalla y prueba de GPU.
- Empaquetado como la v8: squashfs sin comprimir dentro de un gzip, que Laplace desempaca en nativo una
  vez. Receta en `etapa1/terminalx/reverse-linux/iso-v12/armar-v12.sh` (necesita la raíz armada y la
  base de la ISO, que no van en git).
- **Lo nuevo en v12:**
  - Las DLL del cartero DirectX Mundo X v3 en `/usr/share/reverse/mundox-dx/` (`reverse-directx
    instalar` las pone en Wine y reinstala solo si cambió `ORIGEN.txt`).
  - Las pruebas `dx9`, `dx11` y `dx12` en `pruebas-directx/` de la ISO.
  - systemd-logind con 10 min para arrancar: con la CPU ocupada no alcanzaba los 90 s y fallaba.
- Se entrega en partes `rdl12.7z.001`…`012` (95 MB cada una), con `reverse-d-linux-v12.iso.sha256`
  dentro.

## 7. La APK franky

- **Por fuera, FRANKY** (Java, `android/app/src/main/java/com/reversewindows/android/`):
  - `FrankyActivity`: carga con la calavera de píxeles, bienvenida con los estados de FRANKY y chats con
    pin. Tiene los modos Franky y Franky ingeniero, darle de comer documentos y su memoria.
  - `FrankySkull`: el logo de X, que parpadea y se abre.
  - `FrankyStore`: memoria local en `files/franky/memoria.json`. Nada sale del teléfono.
  - `FrankyWorkspace`: REVERSE WORK SPACE, con trabajos, mesa de trabajo y las pestañas Archivos,
    Terminal, Pruebas, Git y Web. Todo sale de lo que FRANKY dijo de verdad.
  - `FrankyUi`: un solo lenguaje de botones.
  - `FrankyGate`: la puerta, en `127.0.0.1:5152` (dentro de Linux es `10.0.2.2:5152`).
- **Por dentro, la máquina:** `TerminalActivity`, `TerminalMachine`, `TerminalService` (sigue corriendo
  con la pantalla apagada), `TerminalScreen` y `TerminalIso`. El botón secreto «open workspace» (mantener
  apretada la calavera) abre el escritorio: X lo ve mientras FRANKY lo usa y lo usa él cuando FRANKY no.
- **FRANKY vive dentro de Reverse D Linux:** `assets/franky/instalar.sh` deja FRANKY 53 en
  `/home/franky/REVERSE` y su puente (`franky-puente.py`) como servicio. Repetirlo no borra su memoria.
- **Nativo:** la máquina (`lab_native.cpp`, `terminal_native.cpp`) y los motores DirectX para arm64
  (`src/puente/mundox_dx/construir-android.sh`: seis bibliotecas).
- **CI:** `.github/workflows/reverse-linux-maquina.yml` en la rama `franky/app-1`. Aplica
  `q3-mundox.patch` y `q3-prime.patch` sobre `laplace-v11/Fuentes/Prime`, y `apk.sh` compila y firma.
  El artefacto se llama `franky-arm64`.
- **Regla de X:** "NO ARRUINES NADA" de FRANKY. Se usa lo que FRANKY ya sabe hacer. Código nuevo solo si
  hace falta.

## 8. El proceso que seguí (para repetirlo igual)

1. **Leer antes de construir:** el contexto de X, sus repos, lo que ya existe.
2. **Generar desde la fuente oficial** (cabeceras, codificadores de Mesa) en vez de escribir a mano,
   para cubrir todo.
3. **Banco en un proceso** (`banco/`), con huellas de cuadro fijas. Cada cambio se compara contra ellas.
4. **Batería del motor directo contra el cartero:** misma prueba y mismo resultado.
5. **Fuzz con ASan** sobre grabaciones reales. Cada caída se arregla en la tarjeta (validar antes de
   llamar al motor), nunca apagando la función.
6. **Probar en la máquina con la ISO:**
   ```
   reverse_windows_linux_boot_probe_ubuntu ISO CARPETA SEGUNDOS ESPERADO ENTRADA RESPUESTA
   ```
   Con `PROBE_LAPLACE=act PROBE_BRANCHES=prepare PROBE_IDENTITY=4 PROBE_OPTICAL=ether` y
   `MUNDOX_DX_LIB` apuntando a la tarjeta. La entrada termina en `|`, que es Enter. Hay que usar el
   binario de `Prime/build/`: el de `/tmp/prime-build` es viejo y no trae el intérprete Mundo X.
7. **Entregar con números y límites honestos.**

## 9. Lo que falta (en orden)

1. Las dos caídas de fuzz que quedan (sección 5).
2. **Lecturas por huellas de 128 bits por bloque:** quitarían el tope de 128 MiB de copias. Hoy un
   búfer sin copia viaja entero cada vez que avanza una valla.
3. **Traer de vuelta solo lo que el juego toca:** hoy cada vez que avanza una valla se traen todos los
   búferes de lectura mapeados.
4. `OpenExistingHeapFromAddress`, recursos compartidos entre procesos, DRED y vídeo de D3D11. No cruzan
   del invitado a la tarjeta tal como están.
5. Medir en el S22 con un juego DX11 o DX12 real (meta de X: Hogwarts Legacy).

### 3h. node con 2 o más procesadores (24 dic)

Fallo: node abortaba o se colgaba con 2+ procesadores en carriles (con 1 funcionaba). Causa: en el
núcleo Mundo X los registros vectoriales (XMM) se guardaban para el deshacer del carril **después**
de resolver el operando; si el primer toque de una página pedía el bus antes, el deshacer reponía
una copia vieja de XMM0 y un memset con MOVUPS escribía basura (io_uring leía un pedido corrupto:
EINVAL / ECANCELED). Arreglo: guardar XMM y MXCSR al entrar en la operación (`mx_run`,
`x86_mundo_x_interpreter.inc`). Segundo arreglo: `MemoryFabric::lane_write` no escribe si la
instrucción ya está marcada para repetirse bajo el bus.

Comprobado en servidor: reproductor io_uring 0 malas (8 CPUs), `node -e` sale 0, 4 worker_threads
correcto; md5 de python3.12/bash/libc exactos con 8; ARCHIVOS-39 y md5 d9989a46 con 2.
`PROBE_PRUEBA` (bits 1,2,4,8,16,32) queda sólo como diagnóstico de la sonda; apagado en la app.
Sin probar en el teléfono.

### 3i. Bus Mundo X, quinta ronda: ordenar sólo cuando hay choque real (24 dic)

Regla: no se pide permiso antes; sólo se ordena quien toca la misma cosa en el mismo instante.

- `LOCK CMPXCHG16B` en el carril (`lane_atomic_cas16`, `lane_cas128` en `x86_cpu.hpp`): un
  compare-and-swap del anfitrión sobre las dos palabras. Era el motivo más frecuente (causa 17,
  107 mil turnos de 386 mil con 8 CPUs): ahora 0. En ARM64 lo emite el compilador
  (`__atomic_compare_exchange_n` de 128 bits); en el servidor x86 es `lock cmpxchg16b`.
  **La ruta ARM64 no se ha ejecutado nunca: sólo compila.**
- Escrituras a la zona vigilada (la pantalla) en el carril (`lane_watched_write`,
  `lane_watched_writable` en `memory_fabric.hpp`): los bytes van a su página; sólo la nota de
  "qué cambió" se ordena entre quienes anotan a la vez (`watch_note_busy_`).
- Las "tandas" de páginas (preparar varias en un turno) se quitaron: Milthon las rechazó por lineales.

Medido con 8 CPUs en el servidor, por arranque: pedir el bus 444 mil -> 290 mil; esperas
368 mil -> 241 mil. Exacto con 8 (md5 de python3.12/bash/libc) y con 2 (ARCHIVOS-39, d9989a46);
node y 4 worker_threads bien; pantalla correcta. Sin probar en el teléfono.

Queda (8 CPUs): forma de la página ~90 mil, HLT del vigía ~40 mil, envíos IPI ~54 mil,
causa 13 ~27 mil, bits A/D de tablas ~17 mil, lecturas de páginas en otra forma ~10 mil.
Medición nueva en la sonda: `[choque]` (si otro procesador pidió la misma página) y `[qram]`
(búsquedas por la lista ordenada: 5.7 M por arranque, ~1 s; no es el cuello).

### 3j. Estado al 24 dic por la tarde: mediciones nuevas y obra decidida

Mediciones (servidor, 8 CPUs, ISO v14, sonda `probe_y1` = commit de la quinta ronda):
- Escritorio: aparece (openbox, tint2, pcmanfm) a los ~430 s de máquina; systemd: núcleo 1:46 + servicios 4:20.
  En reposo Xorg 13 % y tint2 11 % de CPU. Abrir lxterminal 94.7 s; mover la ventana ~1 s; redimensionar ~2 s;
  Xorg gastó 72 s de CPU en 120 s de prueba (`/tmp/qt/m.sh`, `/tmp/qt/m1.py`).
- OpenGL: `glxinfo` -> "DRI3 not available", sin visual GLX. Xorg cae a swrast. La tarjeta
  (`src/puente/motor_mundox.hpp`, `create_context`) sólo acepta los capsets Venus y Mundo X DX y rechaza
  virgl (errores 0x1205/0x1204 de virtio_gpu en el invitado). La ISO trae `virtio_gpu_dri.so` (virgl) y Zink.
- Estado guardado (S3): dormir con 8 CPUs guarda 1.39 GB en 1.4 s; despertar en carpeta nueva carga en 7.8 s,
  8 CPUs vivos, md5 exactos; primera orden tras despertar 47.7 s (25.4 s en arranque normal). Arranque normal
  ~205 s hasta el prompt (`/tmp/qt/s3a.sh`, `/tmp/qt/s3b.sh`). La app ya despierta de `estado.s3` si existe
  (`terminal_native.cpp` 181-185).
- Repeticiones: 1,723 M ops en vueltas largas, 1,533 M (89 %) en vueltas "regulares" (los 16 registros
  avanzan lo mismo que en la vuelta anterior). Sólo registros; falta comprobar la memoria. `[vuelta]` con PROBE_EMITS=1.
- ISO v14: 3,296 ejecutables x86-64, 1,185 MB de código.
- `lane_cas128` en ARM64 (clang emite LDXP/STXP en línea): prueba de 5 hilos bajo qemu-aarch64 correcta (`/tmp/qt/cas`).

Obra decidida por Milthon (construir todo, luego fuzzing, luego arreglar; sin frenar por pruebas pequeñas):
1. mundoX86: traducir TODO Linux (todo el código de la ISO, toda instrucción que use) por reglas; no se guarda
   la traducción sino la regla + origen en la ISO; salto por origen; el código que nace al correr (node) se
   traduce con las mismas reglas al nacer.
2. Campo (no lista) para mundoX86 y para las páginas de la QRAM (quita la lista única `std::map`, ~90 mil turnos
   del bus); lo "neuronal" sólo como predictor de qué armar antes, nunca como verdad.
3. Campo de estados completos exactos: llegar a la terminal/escritorio desde un estado que va con la ISO.
4. Repeticiones regulares resueltas de un golpe.
5. Conexión OpenGL -> Mundo X -> Vulkan, propia y sin cadenas (no Zink). Diseño: la tarjeta acepta el capset
   virgl y traduce su flujo de órdenes (estado Gallium, sombreadores TGSI, dibujos) a Vulkan dentro del motor
   Mundo X; el lado Linux ya existe y se reconoce solo (`virtio_gpu_dri.so`). Primer paso: grabar en la sonda
   qué órdenes virgl emiten Xorg/glamor y los programas del escritorio (esa es la familia a cubrir).
Sin subir desde la quinta ronda: sólo medición (`[choque]`, `[qram]`, `[vuelta]`, `tls_bus_thing`).

Conexión OpenGL, plano (24 dic): el idioma que Linux ya habla es virgl (Mesa 25.2.8, `virtio_gpu_dri.so`).
Definición oficial bajada con `apt-get source virglrenderer` a `/home/claude/work/virgl/virglrenderer-1.0.0/src`
(`virgl_protocol.h`, `virgl_hw.h`; licencia MIT): 62 órdenes (9 de vídeo, 53 a cubrir), 237 operaciones de
sombreador TGSI, capacidades en `struct virgl_caps_v2`. Referencia de comportamiento (no para copiar):
`vrend_decode.c` 2,027 líneas, `vrend_renderer.c` 13,193, `vrend_shader.c` 8,528. La tarjeta hoy no anuncia
virgl (`MotorMundoX::capsets`). Siguiente: anunciar virgl2 en la sonda y grabar qué órdenes y qué operaciones
TGSI emiten Xorg/glamor, tint2, pcmanfm, lxterminal y Bucanero.

Conexión OpenGL, paso 1 hecho (24 dic, sin subir; sólo sonda): `src/puente/virgl_graba.hpp` (grabadora; se
compila sólo si existe la definición en `/home/claude/work/virgl/...`), ganchos en `reverse_gpu.hpp`
(`RESOURCE_CREATE_3D`, `TRANSFER_*_3D`, `Motor3D::graba_virgl`) y `motor_mundox.hpp`; `PROBE_VIRGL=CARPETA`.
Grabado del escritorio v14 (Xorg/glamor, abrir/mover/redimensionar lxterminal; copia en
`/home/claude/work/virgl/grabado`): 1,793 envíos, 3,364 dibujos, 0 errores de virtio_gpu.
Familia real: 18 órdenes de 53 (1 CREATE_OBJECT, 2 BIND_OBJECT, 3 DESTROY_OBJECT, 4 SET_VIEWPORT,
5 SET_FRAMEBUFFER, 6 SET_VERTEX_BUFFERS, 8 DRAW_VBO, 10 SET_SAMPLER_VIEWS, 11 SET_INDEX_BUFFER,
12 SET_CONSTANT_BUFFER, 14 SET_BLEND_COLOR, 15 SET_SCISSOR, 18 BIND_SAMPLER_STATES, 22 SET_POLYGON_STIPPLE,
28 SET_SUB_CTX, 29 CREATE_SUB_CTX, 31 BIND_SHADER, 52 LINK_SHADER); objetos: blend, rasterizer, dsa, shader,
vertex elements, sampler view, sampler state, surface; 16 sombreadores (10 FRAG, 6 VERT) con 23 operaciones
TGSI: MUL ADD MOV END UIF ENDIF ELSE UCMP NOT FSLT I2F USEQ DIV MAX ISGE FRC AND LRP ISHR TEX OR USNE FSNE.
Superficies: casi todas 2D formato 1 (B8G8R8A8) y 64. Los programas (GLX) siguen sin DRI3: sólo habla Xorg.

Despertar con el escritorio abierto (24 dic, `probe_y1`, `/tmp/qt/s3d.py` y `/tmp/qt/s3w.py`): dormir con
openbox arriba guarda 1.80 GB en 2.0 s (carpeta `/home/claude/work/v8/h1`, se conserva). Despertar en carpeta
nueva: carga en 9.3 s, openbox y Xorg vivos, `glxinfo` contesta, se ve el fondo; PERO sin iconos y una
ventana nueva (lxterminal) no llega a hacerse visible en más de 8 minutos (`xdotool search --sync` no vuelve).
FALLO ABIERTO: el escritorio no queda usable tras despertar. Sin investigar (sospechas: la pantalla KMS de
virtio-gpu tras S3, o pcmanfm/openbox esperando un evento que no llega). El despertar a la terminal sí funciona.
Aviso de Milthon sobre gráficos: el escritorio no debe pintar por software (`GSK_RENDERER=cairo` en `.xinitrc`
de la ISO lo fuerza); quiere que pinte la gráfica física, mencionó que lo nativo es DirectX 11/12 (por aclarar).

### 3k. Lo traducido se aprende; el código de la ISO no espera (24 dic, noche)

Dato del teléfono (JSON f60cb685, APK previa al bus): planes 56.8 G ops, nativo ARM64 47.5 G (72 % de los
65.5 G pasos), `native_plans` 7.4 M, `native_words` 799 M (3.2 GB emitidos por arenas de 48 MiB por procesador),
`native_returns` 1,251 M (una vuelta al intérprete cada 38 ops). El emisor cubre el 99.15 % de las ops de plan.
Causas de lentitud vistas: (1) `mx_native_after_ = 16` pasadas interpretadas antes de emitir; (2) la arena se
vacía entera al llenarse y todo se reemite; (3) ~14 palabras ARM por instrucción x86.
Hecho: `Cpu::mxj_recall` (lo ya traducido por este procesador vuelve en la primera pasada, por sus bytes);
`MxPlan::origin` (bytes con origen conocido en la ISO): esos tramos se emiten en su primera pasada; el resto
sigue esperando 16. `lane_cas128` en ARM64 pasa a un bloque propio LDAXP/STLXP (igual con GCC y clang).
Comprobado: fuzz diferencial ARM64 bajo qemu 400 programas / 6,400 comparaciones / 0 diferencias
(nativo 17.1 M pasos); `lane_cas128` 5 hilos con GCC y clang bien; x86: md5 exactos con 8, ARCHIVOS-39 y d9989a46 con 2.
SIN MEDIR: el efecto en velocidad (sólo se ve en el teléfono: comparar `native` / `plans` y el tiempo de arranque).
Riesgo: más tramos emitidos = la arena de 48 MiB se llena antes. Pendiente del diseño de Milthon ("que aprenda"):
olvidar sólo lo poco usado en vez de vaciar todo; una red compartida por los 8 procesadores; conservar lo
aprendido entre encendidos; aprender formas (plantillas) y no sólo tramos idénticos.
También va en este commit, inactivo en la app: la grabadora virgl (sólo sonda) y sus ganchos.

### 3l. Por qué el código pierde su origen (24 dic, noche) — sin subir todavía

Medido con `PROBE_SIN_ORIGEN=archivo` (lista de páginas de código de usuario sin origen, por hash FNV de sus
4096 bytes) y `/tmp/qt/isoidx` (busca cada hash en la ISO v14 a pasos de 2048):
- Arranque a terminal, 649 páginas sin origen: **587 están tal cual en la ISO, pero en un desplazamiento
  +2048 (no múltiplo de 4096)**; 62 no están en la ISO (nacen o cambian al correr). Ninguna estaba alineada a 4096.
  => la causa principal es de la ISO/lectura: archivos cuyo contenido cae en sector impar de 2048; Linux arma
  la página con dos lecturas de 2048 y la cita por página no aplica. Arreglos posibles: alinear TODO a 4096 al
  armar la ISO (v15), y/o que la máquina acepte como origen una página hecha de dos medias citas contiguas.
- Escritorio (sesión larga): usuario con origen 8.6 M tramos; sin origen: escrita 2.59 M, casilla ocupada
  1.65 M, nunca anotada 0.16 M. "Casilla ocupada" era la tabla `kPageOrigins` de 65,536: subida a 1<<20
  (`memory_fabric.hpp`) -> 0 en el arranque de prueba, md5 exactos con 8. "Escrita" queda por investigar.
- Programa de 32 bits (lo que usa Steam): un ELF i386 estático con `int 0x80` corre dentro de la máquina con
  8 CPUs y da el mismo resultado que en el servidor (`/tmp/qt/x32/h.s`, "TREINTAYDOS 29ae3d00"). La ISO no
  trae bibliotecas i386: Steam necesitará multiarch i386 en la ISO, el camino Proton -> Mundo X DX y red.
- Pedido de Milthon: el código que nace al correr no es sólo node: todos los programas (JIT de cualquiera,
  Steam); preparar el camino para Steam.

Corrección a 3l (25 dic): la imagen `rootfs.ext4` empieza en el byte 61,134,848 de la ISO v14 (≡ 2048 mod 4096),
así que TODAS las páginas del sistema caen a +2048, también las que sí conservan origen: la alineación NO es la
causa. No hace falta rehacer la ISO por esto. Dónde se apunta el origen: sólo en `MemoryFabric::promote_lane_page`
(cuando una página citada recibe sus bytes por ESE camino) y mientras la cita sigue viva (`media_citation`).
Medido (`[cita]` en la sonda, `media_cite_why` en `reference_media_transfer`): 229,874 páginas citadas,
27,956 no por "sin página" (probablemente páginas de ceros), 0 por otras causas. Sospecha principal, SIN
confirmar: una página citada pasa a tener bytes por otros caminos (los 4 sitios de `ether_state_ram.hpp` que
ponen `media_offset = kNoMediaOffset`: ~1236, ~2127, ~2251, ~2956) sin apuntar el origen -> "nunca anotada" /
"escrita" aunque sus bytes sigan iguales a la ISO. Arreglo pensado: apuntar el origen en esos sitios cuando el
paso a bytes es por lectura (no por escritura). Hoy `MxPlan::origin` sólo decide cuándo emitir (no afecta la
exactitud); el salto por origen futuro sí dependerá de que esto sea exacto.
Sin subir: `kPageOrigins` 1<<20, medición `[cita]`, `PROBE_SIN_ORIGEN`, grabadora virgl.

### 3m. Lo aprendido se olvida por partes; el código sin origen no espera 16 (25 dic)

- El código nativo de cada procesador vive en 8 partes de 6 MiB (`mxj_parts_`, `mxj_valid`, generación =
  generación de la parte << 3 | parte). Al llenarse la parte en curso sólo se olvida la más vieja
  (`native_forgotten` en el JSON), las otras 7 siguen. Antes: una arena de 48 MiB vaciada entera.
- `mx_native_after_` 16 -> 1: el código sin origen conocido (el que nace al correr, de cualquier programa)
  se traduce cuando vuelve una vez. El de la ISO y el ya aprendido (`mxj_recall`), en la primera pasada.
- `kPageOrigins` 1<<16 -> 1<<20.
Comprobado: fuzz ARM64 bajo qemu con partes de 64 KiB para forzar el olvido (`PARTE=65536 /tmp/qt/a64fuzz.sh`):
400 programas, 6,400 comparaciones, 0 diferencias; x86 md5 exactos con 8, ARCHIVOS-39/d9989a46 con 2.
El servidor estaba ~2x más lento esa noche (la versión anterior `probe_y1` midió 499 s; la nueva 563 s): sin
conclusión de velocidad. SIN MEDIR en el teléfono.
Sigue pendiente de la lista de Milthon: por qué se pierde el origen de páginas idénticas a la ISO; una red de
código compartida por los 8 procesadores; conservar lo aprendido entre encendidos; aprender formas; traducción
más corta (~14 palabras ARM por instrucción); gráficos (la tarjeta sólo graba virgl, no pinta).

Gráficos, prioridad fijada por Milthon (25 dic 01:34): primero el escritorio/gráficos.
Entendido lo que decía de DirectX: en su camino DX "en Linux no se traduce nada": el invitado sólo lleva un
cartero y el motor (DXVK / VKD3D-Proton) corre NATIVO dentro de la tarjeta (`src/puente/mundox_dx/LEEME.md`).
Para OpenGL la misma forma ya casi existe: el cartero es `virtio_gpu_dri.so` (virgl) de la ISO; falta el motor
nativo en la tarjeta. Dos caminos, por decidir con él: (A) motor propio virgl -> Vulkan dentro de Mundo X
(18 órdenes + 23 ops TGSI para el escritorio; semanas; control total); (B) virglrenderer compilado nativo en la
tarjeta sobre GLES/EGL de Android (como DXVK en el camino DX: motor ajeno nativo; días; cubre las 53 órdenes y
237 ops; sale por GLES, no por Vulkan). El servidor tiene lavapipe (llvmpipe, Vulkan 1.4), glslangValidator y
spirv-tools: el dibujo Vulkan SÍ se puede probar aquí comparando contra el X por software.

### 3n. Por qué se perdía el origen: el vigía de páginas de código se quedaba sin lugar (25 dic)

`MemoryFabric::CodePageVersions` es una tabla de casillas directas; vigilar una página cuya casilla tiene otra
la expulsa (pierde su versión: sus tramos se releen y retraducen, su origen se pierde, `code_revision` sube).
Medido en el escritorio v14 con 8 CPUs (`[vigia]` en la sonda, `code_watch_evictions`/`code_watch_new`):

| casillas | vigiladas | expulsadas | revisión de código | tramos de usuario "escrita" | con origen |
|---|---|---|---|---|---|
| 32,768 | 41,934 | 16,460 | 19,354 | 2,329,834 | 8.7 M |
| 1,048,576 (16 MiB) | 35,742 | 661 | 3,687 | 20,718 | 11.87 M (98.3 %) |

Queda como valor por omisión `MUNDO_X_CODE_WATCH_SLOTS 1048576`. Exacto: md5 con 8, ARCHIVOS-39/d9989a46 con 2.
NO explica la lentitud del escritorio: abrir lxterminal 137.7 s, mover 1.58 s, redimensionar 4.49 s con la
tabla grande (servidor ~2x más lento ese día; la corrida con 32,768 no llegó a terminar la prueba: sin
comparación válida de tiempo). Sigue "nunca anotada" ~184 mil tramos.

Gráficos (25 dic, madrugada): decidido con Milthon el camino A = motor propio virgl -> Vulkan dentro de la
tarjeta, no lineal (la B, virglrenderer nativo, queda descartada por ser lineal y ajena). Grabación completa
para reproducir sin arrancar: `PROBE_VIRGL=CARPETA` escribe `flujo.bin` (registros [tipo u8][n cabecera u32]
[n datos u32][cabecera][datos]: 'R' RESOURCE_CREATE_3D, 'T' TRANSFER_TO_HOST_3D con sus bytes leídos del
respaldo, 'F' TRANSFER_FROM_HOST_3D, 'S' SUBMIT_3D (cabecera = contexto), 'O' SET_SCANOUT). Copia de la sesión
del escritorio (abrir, mover y redimensionar lxterminal) en `/home/claude/work/virgl/grabado/`: 13.5 MB,
1,537 envíos, 2,681 dibujos, 2,351 subidas, 16 sombreadores. Sin subir (sólo sonda).
Siguiente: `tests/virgl_reproduce` que lea `flujo.bin` -> decodificador de las 18 órdenes + tablas de objetos ->
Vulkan (lavapipe en el servidor) -> imagen; oráculo para comparar: virglrenderer del servidor sobre GL por
software reproduciendo el mismo `flujo.bin`. Después integrarlo en `MotorMundoX` y quitar `GSK_RENDERER=cairo`.

Motor OpenGL (camino A), paso 1 hecho (25 dic): `etapa1/terminalx/graficos-opengl/lector.cpp` (trabajo en
`/home/claude/work/virgl/motor/`; compila con `g++ -O2 -std=c++20`, necesita los `.h` de virglrenderer en
`../virglrenderer-1.0.0/src`). Lee `flujo.bin` entero con una máquina de estado por contexto:
34,236 órdenes en 1,744 envíos, 3,199 dibujos, 0 órdenes fuera de las 18. Medido sobre la sesión del escritorio:
- órdenes de estado que repiten el valor ya puesto: 1,957 (5.7 %; casi todo BIND_SAMPLER_STATES 1,445 de 2,127);
- superficies de dibujo creadas 1,969, distintas 378 (se recrean igual el 81 %);
- **pipelines distintos de verdad: 8** (sombreadores, mezcla, rasterizado, profundidad, elementos de vértice,
  modo, formato del marco) para los 3,199 dibujos; una sola combinación de formato de marco; 303 destinos.
=> en Vulkan bastan 8 pipelines aprendidos una vez; lo que cambia de dibujo a dibujo es destino, texturas,
constantes y vértices. Siguiente: paso 2, las reglas a Vulkan sobre lavapipe (TGSI -> SPIR-V para los 16
sombreadores, 8 pipelines, subidas, dibujo, lectura del resultado a imagen).

Motor OpenGL (camino A), paso 2a hecho (25 dic): `etapa1/terminalx/graficos-opengl/tgsi2glsl.py` traduce el
texto TGSI a GLSL 450 de Vulkan (registros como uvec4 de bits exactos; constantes en un bloque `cb.c[]` set 0
binding 0 VERT / 1 FRAG; muestreadores set 1; GENERIC[k] -> location k; POSITION -> gl_Position). Cubre las 36
operaciones de la grabación nueva (incluye BGNLOOP/ENDLOOP/BRK, UARL y CONST[ADDR[0].x+N]). Los 16 sombreadores
del escritorio (`grabado/sombreadores.txt`) compilan con `glslangValidator -V` y pasan `spirv-val`
(221,632 bytes de SPIR-V). SIN comprobar todavía que pinten igual (falta el dibujo). Pendiente aquí: el flip de
Y / rango Z de Vulkan frente a GL, y un emisor TGSI -> SPIR-V dentro de la tarjeta (el teléfono no tiene
glslang); mientras tanto los SPIR-V de sombreadores conocidos pueden ir aprendidos por el hash de su texto.
Siguiente: paso 2b, el motor en Vulkan sobre lavapipe reproduciendo `flujo.bin` (recursos, subidas, los 8
pipelines, dibujo, lectura a imagen).

Motor OpenGL (camino A), ficha exacta de lo que pide el escritorio (25 dic; sacado de `flujo.bin`):
- Pantalla: 2336x1080. Recursos: texturas 2D B8G8R8A8_UNORM (1) x522, R8_UNORM (64) x27, R8G8B8A8_UNORM (67) x1,
  R8_UINT (177) x1; búferes (destino 0): vértices (bind 0x10), índices (0x20) y uno más (0xa).
- Subidas: 2,324 al búfer de vértices; 310 a texturas BGRA; 27 a R8; sin paso de fila explícito, nivel 0.
- Dibujos: modo 4 (TRIANGLES) indexado con índices de 16 bits x1,836; modo 5 (TRIANGLE_STRIP) sin índices, con
  1..11 instancias x1,363. Sin profundidad ni plantilla (DSA 0). Un rasterizado (0x20014002: recorte por
  tijera, half_pixel_center). 3 mezclas (S2: 0x78000000 = sin mezcla, máscara 0xf; 0x7cc22611; 0x7e423211).
- Elementos de vértice (desplazamiento, divisor, búfer, formato): R32G32_FLOAT (29), R16G16_SSCALED (61),
  R16G16B16A16_SSCALED (63), R16G16_USCALED (53); pasos 4, 8, 12, 16.
- Superficies de destino: siempre textura 2D formato 1, nivel 0. Vistas de muestreo: formato 1 (swizzle 0x688)
  y 64 (0x124). Muestreadores: S0 0x31000 y 0x3101b. Constantes: etapa VERT 0/4/12 palabras, FRAG 0/4/8/12
  (el sombreador grande declara CONST[0..25]). Visores: 81 distintos (escala/traslación = medio tamaño).
- Sombreadores: 12 VERT + 12 FRAG creados (16 textos distintos).
El motor en Vulkan (reproduciendo `flujo.bin` sobre lavapipe) aún NO está escrito: es lo siguiente.

Motor OpenGL (camino A), paso 2b: PRIMERA IMAGEN (25 dic). `etapa1/terminalx/graficos-opengl/motor.cpp`
(`g++ -O2 -std=c++20 motor.cpp -lvulkan`; `VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json ./motor
flujo.bin sombreadores.txt sombra salida.ppm [hasta_envio]`, `MOTOR_DEPURA=1` lista destinos y bytes no cero).
Reproduce la grabación entera sobre Vulkan (lavapipe): 3,199 dibujos, 0 saltados, 8 recetas (pipelines)
creadas una vez, 2,663 subidas; lee la pantalla (recurso 4, 2336x1080) a PPM. El fondo del escritorio sale
bien y derecho (no hizo falta voltear Y: el visor de virgl y el de Vulkan dan la misma fila).
FALLOS ABIERTOS de dibujo: el contenido de la ventana de lxterminal sale negro (los destinos ~WxH de ventana
quedan con 0 bytes no cero), la barra de tareas negra y faltan los iconos. Sospechas sin comprobar: el
sombreador grande / texto (texturas R8 con swizzle), atributos R16 *SCALED con instancias, o subidas con
desplazamiento. Prototipo: todo en layout GENERAL, un envío = un búfer de órdenes con espera, SPIR-V hechos
con glslang en el servidor. Error ya corregido: S2 de la mezcla está en la palabra 3 del cuerpo, no en la 4.

Motor OpenGL (camino A), segunda imagen (25 dic): ya salen la ventana de lxterminal (marco, botones, cursor)
y la barra de tareas con sus iconos. Causa del negro: en DRAW_VBO indexado el `start` NO se suma; el inicio
va sólo en el desplazamiento del búfer de índices (así lo hace virglrenderer: `glDrawElements*(..., ib.offset)`).
Fallos que quedan: (1) el texto sale ilegible: las subidas parciales de textura sin paso explícito llevan las
filas con el paso del recurso entero (ancho del recurso x bytes por punto) y la grabadora las leía seguidas ->
arreglado en `reverse_gpu.hpp` (grabadora) y en `motor.cpp`; la grabación vieja no sirve para el texto, se
vuelve a grabar (`/tmp/qt/vg3`, sonda `probe_v3`); (2) franja negra a la derecha y abajo de la ventana;
(3) no se ven iconos del escritorio (por confirmar si la sesión grabada los tenía). Además falta en el motor:
`RESOURCE_UNREF` no se graba (los ids de recurso se reutilizan y las vistas viejas quedan colgando).

Motor OpenGL (camino A), traductor propio de sombreadores COMPLETO (25 dic):
`etapa1/terminalx/graficos-opengl/tgsi_spirv.hpp` (`mundox_gl::TgsiSpirv::translate(texto)` -> SPIR-V binario,
sin glslang ni nada externo; ~230 líneas; registros uvec4 de bits, UBO `c[]` set 0 binding 0/1, muestreadores
set 1 binding 16+n, control de flujo estructurado UIF/ELSE/ENDIF/BGNLOOP/BRK/ENDLOOP). Cubre las 36 operaciones
grabadas más MIN/ABS/SQRT/XOR/UMUL/F2I/F2U/U2F/USLT/USGE/ISLT/ARL/CONT/IF. Comprobado: los 16 sombreadores
pasan `spirv-val`, y la sesión pintada con él sale IDÉNTICA a la pintada con glslang: 0 puntos distintos de
2,522,880. `motor ... - salida.ppm` (carpeta "-") usa el traductor propio dentro del motor: traduce 16,
reconoce 8 sin traducir, y reproduce la sesión entera (3,199 dibujos) en 0.95 s sobre Vulkan por software.
`tgsi2spv.cpp` es la herramienta suelta para compararlo. Falta: las ~200 operaciones TGSI que el escritorio no
usa, etapas de geometría/teselación, texturas no 2D, y probar en Adreno (formatos *SCALED de vértice).

Motor OpenGL Mundo X DENTRO de la tarjeta (25 dic, 05:40):
- `src/puente/mundox_gl/{motor_gl.hpp,tgsi_spirv.hpp,idioma.hpp}` (Prime). `idioma.hpp` = tabla propia (33 números + hoja
  de capacidades por tramos), generada con `graficos-opengl/genidioma.cpp`; ya no hay cabeceras de virglrenderer en la app.
- Vulkan se abre con dlopen (55 funciones), no se enlaza. Fallos de la gráfica -> `broken` (el motor se detiene, la máquina no cae).
  Al arrancar comprueba formatos de puntos (*SCALED) y BGRA pintable; si faltan, el idioma virgl NO se anuncia (escritorio como antes).
- `MotorMundoX`: capsets() arranca el motor; gl_crea/gl_sube/gl_lee; submit -> motor; UNREF -> motor ('U' en la grabación).
  `reverse_gpu.hpp`: RESOURCE_CREATE_3D, TRANSFER_TO/FROM_HOST_3D (write_backing), flush lee de la gráfica sólo el rectángulo.
- JSON de la app: `"gl_motor":{on,broken,why,draws,skipped,recipes,shaders_translated,waits_read,shape_hits,content_hits...}`.
- Sonda: el motor sólo con PROBE_GL_VIVO=1 (en la app va siempre). `VirglGraba::graba()` = grabar; `activa()` = idioma anunciado.
- No lineal: corriente sin esperas (2,562 esperas -> 11 en la sesión grabada), versiones de búfer, caché por forma
  (386 de 562 superficies reconocidas), por contenido (2,265 de 3,234 dibujos), tramo único de subidas. Imagen idéntica.
- Prueba en vivo g5 (motor lineal, lavapipe): escritorio completo pintado por el motor, texto legible; 0 dibujos saltados.
  Tiempos en servidor (la "gráfica" es el mismo procesador): abrir 162 s, mover 23 s, tamaño 44 s. NO medido en teléfono.
  Los iconos del escritorio no salían: el fondo llegó en el envío 816 de 1,758 (pcmanfm aún no los había pintado).

Pendiente para la ISO v15 (pedido por el usuario el 25 dic, 05:58; NO antes, primero gráficos):
- Mejorar los iconos del escritorio (los ve "simples"): Papelera, Editor de código, Instalar programas (marcó esos tres).
- Nombres menos genéricos y que diga qué programa es cada uno (hoy: Editor de código = geany; Instalar programas =
  `reverse-panel programas`; franky = `reverse-panel franky`; Bucanero = `reverse-navegador`; Terminal = lxterminal).
- "Un buen hábitat de programas": que la ISO sea un sistema operativo completo (junto con la lista ya apuntada:
  Wine, ffmpeg/códecs, Rust, Go, clang, git, fuentes Noto, gamemode, mangohud, i386/Steam).

Motor OpenGL, pruebas a fondo (25 dic, ~06:05):
- g6: escritorio en vivo con el motor INTEGRADO (probe_app, PROBE_GL_VIVO=1, espera 520 s): iconos con sus nombres, ventana,
  texto; 4,205 dibujos, 0 saltados; lo visto en vivo = la repetición (0 diferencias). Tiempos servidor: abrir 112 s, mover 17 s,
  tamaño 29 s (con dibujo por procesador eran ~95-138 / 1 / 2 s; en el servidor la "gráfica" es el mismo procesador).
- Fuzzing del motor (`MOTOR_FUZZ=semilla MOTOR_FUZZ_CADA=n ./motor ...`: corrompe órdenes, cajas y superficies): 38 sesiones, 0 caídas.
- Validación oficial de Vulkan (`VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation`): sesión real 0 avisos. Con fuzzing salieron 4
  (07904, 04007, 02721, 09000) y se cerraron: receta nula si faltan entradas del sombreador, datos de punto dentro del búfer,
  índices dentro del búfer, no leer la superficie en la que se pinta, robustBufferAccess. Repetido: 0 avisos.
- Riesgo conocido: despertar (S3) con escritorio: las superficies de la gráfica no se guardan en el estado.
- g7 (uso real, motor integrado): terminal con comando, pcmanfm /usr/share con carpetas y menús, barra; 6,437 dibujos, 0 saltados,
  vivo = repetición. La escritura con xdotool repitió letras (autorrepetición por lentitud del servidor, no del dibujo).
  El guion movió la ventana de ESCRITORIO de pcmanfm (por eso los iconos salen corridos 900,300): error del guion.
- Comparación de tiempos en servidor (abrir/mover x10/tamaño x5, s): sin motor o1 129/15/18, o2 107/15/17, w2 138/16/22;
  con motor en vivo g5 162/23/44 (lineal), g6 112/17/29, g7 116/18/26. Es decir: igual que sin motor (aquí la gráfica es el procesador).
  Corrección: el "mover ~1 s, tamaño ~2 s" apuntado antes era por operación, no el total.
- Datos que mueve Linux en una sesión (vg5): 471 subidas de textura (24.9 MB), 3,150 de búfer (0.2 MB), 2,197 envíos (1.0 MB).
- Reloj del motor en el JSON/sonda: ms_submit, ms_upload, ms_read, ms_create, reads, read_mb (`[gl] {...}` al salir de la sonda).

Gráficos y ISO v15 (25 dic, 06:35-07:35) — el usuario dio 3 h para "terminar todo":
- BANCO DE PRUEBAS `graficos-opengl/puente_prueba.cpp`: servidor del protocolo vtest; programas OpenGL reales del servidor le hablan al
  motor: `Xvfb :7 &; ./puente_prueba &; DISPLAY=:7 LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=virpipe vblank_mode=0 glxgears|glmark2 -b ...`.
  Env: PUENTE_UNA=1 (un programa y sale), PUENTE_TRAZA=1 (superficies y contenido), PUENTE_SOMBREADORES=archivo, MOTOR_CARAS=0|i, MOTOR_VTEX=1.
  Referencia para comparar: el mismo programa sin GALLIUM_DRIVER (llvmpipe).
- Familias nuevas del motor: profundidad (Z16/Z24S8/Z24X8/Z32F, DSA), CLEAR, RESOURCE_INLINE_WRITE, BLIT, RESOURCE_COPY_REGION, caras
  (cull + sentido), sombreado plano (variante de sombreador), marcos sólo de profundidad (sombras), niveles de detalle (mip),
  constantes del tamaño exacto, 12 texturas por dibujo (4 vértices + 8 color), 37 formatos más, pasadas por pareja color/profundidad.
  Traductor: z de GL a Vulkan ((z+w)/2), Flat, sufijo _SAT, inmediatos FLT32 escritos en bits (0x...) — ese era el fallo del terreno.
- Hoja de capacidades honesta (`genidioma.cpp`): sólo los formatos que el motor hace; Linux ve "virgl (Mundo X)", OpenGL 2.1 / GLES 2-3.
- Resultados banco: glxgears 790 FPS (llvmpipe directo 1,670); glmark2 16 escenas (build texture shading bump effect2d pulsar desktop
  buffer ideas jellyfish terrain shadow refract conditionals function loop) todas pintan como la referencia; validación Vulkan 0 avisos;
  FPS motor: 173 197 135 233 136 183 21 85 94 48 4 82 11 131 151 139. Lectura de pantalla unida a la corriente: gears 633 -> 714.
- Fuzzing con validación tras ampliar: 8 sesiones, 0 caídas, 0 avisos. Escritorio grabado: idéntico.
- DENTRO DE LA MÁQUINA (g10, ISO v14, quitando MESA_LOADER_DRIVER_OVERRIDE): "Using DRI3 for screen 0", direct rendering Yes,
  renderer "virgl (Mundo X)"; glxgears 34-48 FPS en el servidor. La causa de "DRI3 not available": la ISO forzaba Zink (gpu-entorno.sh),
  y Zink exige DRI3 con modificadores que el escritorio no da.
- CUELLO DE BOTELLA medido (g10, `[gl]`): ms_submit 844, ms_upload 111, ms_read 22,292 en 2,502 lecturas de ~9 MB (pantalla casi entera
  cada vez). Hecho: lectura directa a la memoria de pantalla (`read_into`, una copia menos). Pendiente real: presentar sin leer de vuelta.
- ISO v15: `iso-v15/programas-v15.sh` (1,021 -> 1,687 paquetes: steam-installer + i386, wine64/wine32, clang/clangd/lldb, rustc/cargo,
  golang, nodejs/npm, ffmpeg, mpv, gstreamer, evince, ristretto, meld, gitk, micro, sqlitebrowser, glmark2, gamemode, mangohud, Noto...),
  `ajustes-v15.sh` (iconos nuevos papelera/editor/programas, nombres "Geany (código)", "Centro de programas", "Franky (IA)", Steam en el
  escritorio, grupo render, sin pam_lastlog, OpenGL por el motor si la tarjeta anuncia virgl si no Zink), `armar-v15.sh` (-iso-level 3:
  rootfs.ext4 = 6.7 GB). ISO: /home/claude/work/v8/reverse-d-linux-v15.iso, 7,138,283,520 bytes. Se borraron v12, v14, entrega14, p16
  y carpetas de pruebas viejas (qssd-a, prueba-v6c, prueba-maquina) para tener disco. OJO: ISO > 4 GB por primera vez.

Prueba de la ISO v15 en la máquina con el motor (g11, 25 dic 07:32-08:12, probe_app4, PROBE_GL_VIVO=1):
- Arranca (ISO > 4 GB funciona): terminal a los 552 s de pared. `REVERSE_GPU_OPENGL=motor`, usuario en el grupo render.
- Programas: clang 18.1.3, rustc 1.75, go 1.22.2, node v24.24.0, ffmpeg 6.1.1, mpv 0.37, git 2.43, python 3.12.3 responden.
- glxinfo: direct rendering Yes, "virgl (Mundo X)", OpenGL 2.1. glxgears 42-51 FPS; glmark2 build 49, texture 67, shading 54 (puntuación 55).
- `[gl]`: draws 19,184, skipped 0, ms_submit 714, ms_read 19,623 (2,060 lecturas, 18.1 GB): la lectura de pantalla sigue siendo el cuello.
- Steam: el lanzador (steam-installer) abre su ventana de confirmación (zenity) y espera un clic; no se pasó de ahí
  (y el cliente real se descarga de Valve al abrirse: red del servidor limitada).
- WINE: `wine --version` -> "Illegal instruction" (W=132). dmesg: `trap invalid opcode ip:f2d70575` (sin archivo: es el vDSO de 32 bits,
  __kernel_vsyscall). Causa: el procesador de la máquina NO tenía SYSENTER (0F 34) ni SYSEXIT (0F 35); los registros IA32_SYSENTER_*
  ya existían. Cualquier programa i386 enlazado con glibc cae ahí (mi prueba de 32 bits anterior usaba int 0x80 a mano y por eso pasó).
  ARREGLO: `x86_cpu.hpp` case 0x34 / 0x35 junto a SYSCALL (mundo-X). Nota: `wine64` no está en el PATH (está en /usr/lib/wine/wine64).
- ISO v15 comprimida: /home/claude/work/v8/entrega15/reverse-d-linux-v15-iso.7z.001..006 (1.5 GB), sha256 de la ISO 63ac0794...9b18.

Wine tras el arreglo del procesador (g13, probe_app5, ISO v15, 08:27-08:49):
- `wine --version` -> wine-9.0, salida 0 (antes: Illegal instruction). `/usr/lib/wine/wine64 --version` -> wine-9.0, salida 0.
- `wine cmd /c ver` -> crea /home/x/.wine y luego "wine: could not load kernel32.dll, status c0000135", salida 53. ABIERTO.
  Los DLL están (libwine amd64 e i386: 576 y 613 dll). Sospechas sin comprobar: `descriptor()` del procesador dice
  "LDT selectors are not implemented" (Wine de 32 bits usa selectores propios para %fs), o el tiempo límite cortó wineboot.
  Siguiente prueba: `WINEDEBUG=+module,+file wine cmd /c ver` y mirar el motivo de los rechazos del procesador (Trap.reason).
- APK con todo (motor OpenGL + SYSENTER): run 51792335640. El usuario pidió NO recibir APK todavía; no probado en teléfono.
- Pendientes de gráficos: presentar sin leer la pantalla de vuelta (cuello medido), DRI3 con modificadores, texturas cúbicas/3D/arreglos,
  varias salidas de color, plantilla (stencil), GLSL >= 1.30 (UBO, instancias fuera del escritorio), dormir/despertar con escritorio.
- Pendiente de la ISO: barra de carga, quitar GSK_RENDERER=cairo cuando el motor cubra lo que pide GTK4, probar Bucanero con el motor.

Wine, diagnóstico con traza (g15, probe_app6, 09:11-09:28): `WINEDEBUG=+loaddll,+module timeout 280 wine cmd /c ver` -> CMD=124 (se acabó el
tiempo), 5,421 líneas: wineboot.exe y ntdll cargan, y kernel32.dll se encuentra y se mapea desde x86_64-windows. Es decir: en esta pasada
NO hubo "could not load kernel32"; la creación de la carpeta de Wine es lenta en el servidor (>280 s) y no llegó a terminar. El error de
g13 queda sin reproducir (posible carpeta a medio crear). Falta dejarlo correr hasta el final (sin límite) y luego probar un .exe.
OJO guiones de sonda: `|` es Enter; nunca tuberías ni `\|` en la línea (g14 se perdió por eso): usar el método base64 -> /tmp/m.sh.
La sonda imprime ahora `[rechazo] N x motivo` (instrucciones/estados que el procesador rechaza; `Cpu::mx_refusals()`), con MUNDO_X_MEASURE_EMITS.

## Gráficos: estado al 25-dic (tarde) — motor propio OpenGL → Vulkan

Medido, no estimado:

- **Lectura de pantalla solo de lo que cambió, dentro de la máquina (ISO v15, misma prueba que g11):** 839 MB traídos en vez de 18,100 MB; tiempo en lecturas 5,934 ms en vez de 19,623 ms; 13,833 dibujos, 0 saltados. (Los cuadros por segundo de esa corrida NO valen: el servidor estaba ocupado compilando a la vez.)
- **Batería oficial (piglit, parte OpenGL 1.1):** 101 de 205 que pasa la referencia. De las 104 restantes, 60 piden texturas de enteros y 18 pantalla con muestras múltiples (por encima del nivel 2.1 que hoy anuncia el motor); 21 fallan de verdad; 0 caídas.
- **Hoja de capacidades honesta:** el motor anuncia OpenGL 2.1 (antes decía 3.3 con todos los interruptores encendidos sin tenerlos).
- **Consultas de visibilidad:** antes un programa que las usaba se quedaba esperando para siempre (2.4 millones de lecturas en 60 s); ahora responden (3 pruebas oficiales pasan).
- Nuevo en el motor: prueba de transparencia, luz de dos caras, profundidad escrita por el sombreador, tamaño de punto, subir y leer profundidad/plantilla, reparto de ubicaciones dentro de 31 casillas (límite real de la gráfica), modo de polígono por cara, límite exacto del último vértice.
- Regresión: escritorio grabado idéntico; sesiones de uso real 0 avisos de validación; glmark2 16 escenas 0 avisos, 0 saltados; fuzz 8 sesiones 0 caídas.

Falta (no construido): texturas cubo y 3D, planos de recorte del usuario, líneas punteadas, modo alambre exacto para cuadriláteros, GL_CLAMP con filtro lineal, texturas de enteros, varios destinos de color, y presentar la pantalla sin traerla de vuelta. Sin probar en teléfono.

## Gráficos: añadido el 25-dic por la tarde (segunda tanda)

- Motor: texturas cubo y 3D (5 de 5 pruebas oficiales), planos de recorte del usuario (constantes de empuje), punteado de polígonos, líneas punteadas (si la gráfica trae VK_EXT_line_rasterization), tabla completa de formatos de vértices (un formato sin regla ya no detiene el motor: el dibujo se salta y se cuenta).
- Batería oficial: grupo 1.1 = 101 de 205; grupo 1.2–2.1 = 90 de 117. 0 caídas.
- Dentro de la máquina (ISO v15): 11,648 dibujos, 0 saltados; mover ventana 3 veces: 10.3/10.2/12.1 s (igual que el motor de la mañana: 10.3/10.3/11.8 s).
- **Hallazgo:** en la ISO v15 el escritorio (servidor de ventanas) NO pinta por el motor: en una sesión de solo escritorio el motor hizo 1 dibujo y tradujo 7 sombreadores (el servidor de ventanas probó su modo acelerado y lo dejó). Falta leer su registro para saber por qué.
- La ISO v15 no trae tema de puntero propio (solo el de Adwaita).
- Sin construir: OpenGL 3, presentar sin traer la pantalla de vuelta, modo alambre exacto de cuadriláteros, líneas punteadas cerradas/con factor, GL_CLAMP lineal. Sin probar en teléfono.

## Escritorio y puntero: hallazgos del 25-dic (tarde)

- **Puntero en la tarjeta (hecho):** `reverse_gpu.hpp` atiende UPDATE_CURSOR / MOVE_CURSOR: guarda lo de debajo, mezcla la imagen y entrega solo ese rectángulo; se retira antes de cada cambio de pantalla. Comprobado dentro de la máquina: puntero en (500,360) tras `xdotool mousemove`.
- **El servidor de ventanas SÍ va por el motor:** su registro dice "glamor X acceleration enabled on virgl (Mundo X)". La segunda pantalla "G0" (/dev/dri/card0) intenta llvmpipe y la rechaza: ~10 s perdidos; hay que quitarla.
- **El escritorio de la v15 tarda mucho en aparecer en el servidor de pruebas** (no está colgado): en tiempo del invitado, startx→Xorg 73 s, Xorg→openbox 64 s, openbox aún cargando 22 s después. Las pruebas que miraron la pantalla a los 5 min la vieron negra.
- Gasto de procesador en reposo/arranque (tiempo de CPU acumulado a los 623 s del invitado): init 3:30, udevd 1:49, journald 1:05, Xorg 0:54, wireplumber 0:42, pipewire x3 1:10. xrdb llama al compilador (cc1) al entrar.
- La ISO v15 no trae tema de puntero propio. Pendiente v16: tema Reverse (arpón al clic, ancla al doble clic, reloj de arena al cargar) + programa de clics; quitar la pantalla G0; xrdb -nocpp; revisar pipewire/wireplumber; quitar GSK_RENDERER=cairo.

## Medición en GitHub, ARM64 con traductor nativo vs x86 sin él (25-dic, run 51852559088)

Flujo `.github/workflows/maquina-medir-arm64.yml`, ISO pública terminal-x (Alpine), misma prueba (bucle de 300 000 vueltas + dd 64 MB + md5):

| | x86 (sin traductor nativo) | ARM64 (traductor nativo) |
|---|---|---|
| Arranque hasta el prompt | 51.0 / 50.5 s | 52.2 / 52.5 s |
| Prueba | 179.8 / 170.7 s | 213.4 / 238.3 s |
| Pasos por segundo | ~36 M | ~29–32 M |
| Planes nativos emitidos | 0 | 526,563 |
| Pasos corridos en nativo | 0 | 6,957 M de 7,670 M (90 %) |
| Corridas nativas | 0 | 1,834 M → **3.8 pasos por corrida** |

Conclusión: el traductor nativo cubre el 90 % de los pasos pero no da velocidad: cada corrida nativa ejecuta ~3.8 instrucciones y vuelve al repartidor (una corrida por bloque: 1,834 M corridas ≈ 1,904 M bloques). El coste está en entrar y salir, no en traducir. La máquina va a ~30–36 M instrucciones x86 por segundo en ambos. Lo que hay que atacar: que las corridas nativas se encadenen entre sí sin volver al repartidor.

Motor gráfico: pantalla directa construida (`present_direct`, superficie Android o "sin monitor"); probada sin monitor: 1,741 / 3,794 / 6,001 cuadros presentados, 0 fallidos, 0 avisos, imagen idéntica. Sin conectar a la app (falta el puntero por encima y la lectura bajo demanda para el visor de Franky).

## Revisión del procesador: por qué el traductor nativo no acelera (perfil del 25-dic)

Perfil (perf, servidor x86, arranque de la ISO pública terminal-x, 2,607 M pasos en 104 s = 25 M pasos/s):

- `Cpu::mx_run` 35.3 % — ejecutar las operaciones del trozo (esto es lo ÚNICO que el traductor nativo reemplaza).
- `Cpu::mx_plan_run` 17.3 % — el repartidor: validar el enlace al siguiente trozo (7 comparaciones: rip, sello, cr3, política, página física, versión, tamaño) y llamar.
- `try_mundo_x_block` 4.2 %; el resto (~43 %) repartido: placa (plazos, relojes, APIC, carriles), memoria (find_page, translate, bulk_memory_range), Laplace (apply_series, series_candidate).

Con bloques de ~4 instrucciones, cada bloque paga: validar enlace + prólogo de `mx_run` (materializar banderas, poner a cero 8 campos, calcular la puerta) + llamada nativa + descifrar la respuesta + vuelta al bucle de la placa. Aunque el código nativo costara cero, el techo es 1/(1−0.35) = 1.5x. Por eso ARM con nativo ≈ x86 sin nativo.

Qué construir (sin empezar): que el código nativo de un trozo salte directo al código nativo del siguiente (ranura de enlace parcheable por salida, con una guarda barata: un contador de presupuesto y un sello de validez global), dejando contabilidad (instrucciones, registros de CALL, banderas) dentro del propio código o diferida. Probar con a64fuzz (diferencial) y con el flujo maquina-medir-arm64.

## Auditoría: qué piezas trabajaron de verdad (corrida g23, ISO v15, 23,188 M pasos, diagnostic.json)

| Pieza | Contador | Valor |
|---|---|---|
| Intérprete de planes | laplace.steps.interpreted | 21,455 M (92.5 %) |
| Leyes de Laplace (casi todo REP) | laplace.steps.law / governor.rep.steps | 1,734 M (7.5 %) / 1,693 M |
| Series de Laplace | governor.series.steps | 28 M (0.12 %) |
| Ciclos / forma cerrada / deducción / salto | laplace.cycles.*, laplace_deduction.cpu_steps, laplace_jumped_steps | 0 |
| ALU cuántica (circuitos) | quantum_x86.enabled, peak_qubits, alu_calls, salto_steps | False, 0, 0, 0 |
| Códecs de Laplace | laplace_codec.matched | 0 |
| Carriles | ram_lanes.steps | 15,726 M (68 %); esperas de bus 14.8 s |
| QRAM de campo | field_write_compacted_pages / saved_bytes | 149,383 páginas / 441 MB ahorrados |
| QSSD por regla (origen en la ISO) | páginas citadas, bloques cita, seed_dma.acquired_pages | 0, 0, 0 de 9,492 |
| Traductor nativo | native (servidor x86) | 0; en ARM 90 % de pasos sin ganancia |

Incoherencia de código: en `mx_run` el camino nativo exige `plain = !quantum_x86_enabled_`: el traductor nativo y la ALU cuántica no pueden estar activos a la vez.
Sin probar hoy: Venus/Vulkan del invitado, DirectX, sonido, red, y todo en el teléfono.

## Procesador: páginas nativas y perfil real en ARM (25-dic noche, runs 51867341440 y 51868883777)

Pedido del usuario (releer antes de tocar la CPU): no lineal; procesamiento multidimensional; traductor x86→ARM64 con "redes neuronales" (que aprenda y la traducción sea instantánea); ahorrar ejecutar; reglas de Mundo X; Laplace dentro si ayuda a calcular. Toda la CPU, no solo el traductor. Nada de gráfica mezclado.

Construido: `mxj_emit` (cuerpo del emisor, con "pegamento" opcional), `mxj_region_of` (página nativa: todos los tramos de una página alcanzables por saltos hacia delante, en un solo código; contadores mxj_r_left_/done_/at_), enganche `native_next` en `mx_run`. Fallo encontrado y corregido: un MxPlan reutilizado heredaba la página nativa de otro código (triple fallo en 0x100002).

Medido en ARM (mismo flujo): correcto (md5 igual); entradas nativas 929–1,318 M (antes 1,900 M), enganchadas 417–576 M; prueba 236–249 s (antes 213–259 s): sin ganancia. Coste nuevo: 246–798 M palabras emitidas (antes 55 M) por rearmar la página con cada entrada nueva → limitado a un rearme.

**Perfil en ARM con el traductor corriendo:** código nativo (memfd:mundo-x-jit) 12.4 % del tiempo; `mx_run` 25.7 %; `mx_plan_run` 12.3 %; `try_mundo_x_block` 3.2 %; `mxj_region_of` 1.6 %; el resto repartido (placa, memoria, Laplace). El nativo hace ~55 % de los pasos en ~12 % del tiempo: ~137 M pasos/s contra ~30 M/s del conjunto. Lo que frena es lo que NO corre en nativo (formas que el emisor no cubre, páginas de datos "no dadas") y el reparto, no el código nativo.

## Procesador: primera ganancia real en ARM (25-dic noche, run 51873236414)

Cambio: el nativo se retoma por la puerta de la operación siguiente tras cada operación que deja (`native_at` por operación; antes el resto del tramo lo ejecutaba el bucle a mano). Junto con páginas nativas y enganche.

| | Antes (ARM) | Ahora (ARM) | x86 sin nativo (misma corrida) |
|---|---|---|---|
| Arranque hasta la terminal | 52–63 s | 31–33 s | 51–52 s |
| Prueba de trabajo | 213–259 s | 98–101 s | 170–175 s |
| Pasos por segundo | ~30 M | ~62 M | ~37 M |

md5 idéntico en ambos. Entradas nativas 1,716–1,780 M, de ellas enganchadas 1,035–1,064 M y retomadas 23–36 M. Perfil ARM ahora: mx_run 19.2 %, mx_plan_run 9.1 %, código nativo 11.1 %.

Nueva prioridad del usuario (25-dic 20:00): conectar QRAM, CPU/CPU virtual y GPU/tarjeta, las tres no lineales con traductores no lineales (no lineal, procesamiento multidimensional, cuántico, estados mínimos completos), y probar la PC con uso real hasta que se pueda usar. Uniones medidas en g23: páginas directas negadas 19.1 M (16.4 M "posible dispositivo", 2.3 M "lectura no densa"), soltadas 10.0 M (mapa 4.5 M, vigilancias 2.8 M, carril 2.0 M, privilegio 1.4 M); bus 14.8 s de espera; cuadro: tarjeta → memoria → RAM del invitado → mapa de bits.

## Unión QRAM ↔ CPU (25-dic noche)

Hecho: páginas a mano por contexto (`MxContext` en `mxn_enter`: CR3 + privilegio + carril, cada uno con su turno; un cambio de la memoria — mapa, vigilancias, tablas, código, ventana — los vence a todos con `mx_world_`). x86, ISO pública: correcto (md5 igual); conservadas 84,603 cambios de contexto, soltadas 693,190.

Lo que queda y por qué: el 89 % de las pérdidas son cambios de la MEMORIA (su revisión de mapa y de vigilancias es UN contador para todas las páginas: cualquier página que cambia de forma vence las páginas a mano de todas). Siguiente pieza: validez por página (que la memoria diga QUÉ página cambió — registro corto de páginas cambiadas desde la última revisión vista, y la CPU vence sólo esas entradas; si el registro se desborda, todas). Sitios: `EtherStateRam::map_revision()` y `watch_revision` (memory_fabric.hpp líneas 110, 193, 581–628, 1269, 1287); las entradas `MxDirect` necesitan guardar su página de bus.

Otras uniones pendientes: bus entre procesadores (14.8 s de espera en g23); cuadro tarjeta→memoria→RAM del invitado→mapa de bits (pantalla directa ya construida en el motor, sin conectar a la app); uso real con la ISO v15 mirando la pantalla.

## Uso real con la ISO v15 (g25, servidor x86 en modo intérprete, sonda probe_app18)

Escritorio visible (barra) a los 745 s de vida del invitado; abrir lxterminal 139.7 s; abrir pcmanfm en /usr/share 208.4 s; pantalla correcta (fondo, iconos Papelera/Documentos/Mi código, terminal, gestor de archivos con el tema). En ARM con nativo la CPU va ~2.3x más rápido que antes (medido solo con la ISO pública); con la ISO v15 en ARM no está medido (la ISO es privada y el repositorio público).
Páginas por contexto en ARM (run 51875486851): correcto, 100 s (igual que antes), conservadas 122k / soltadas 890k.


## 25 dic, noche — QRAM ↔ CPU: validez por página (hecho) y lo que se aprendió

**Hecho y comprobado** (ISO pública md5 `5eea0b4e…` igual en x86 y ARM; ISO v15 en uso real termina bien):
- Una vigilancia nueva (página que pasa a ser tabla o código) ya no vence todas las páginas a mano: se repasan solo las de escritura.
- Un cambio de forma de la memoria ya no obliga a recorrer tablas: cada página guarda su página de memoria y su contexto, y se recupera preguntando solo por ella (`mx_dbus_`, `mx_dctx_`, `mx_mapgen_`).
- v15, sesión entera: soltadas 9,99 M → 2,23 M; recuperadas sin recorrer tablas 46,9 M.
- **No se nota en uso real** (prompt 524 s vs 519 s; sesión 1246 s vs 1162 s tras el prompt, dentro del ruido del servidor).

**CORRECCIÓN IMPORTANTE sobre ARM.** Las máquinas ARM de GitHub no son todas iguales: el MISMO commit `70fd92f4` dio 31 s / 100 s a las 01:09 UTC y 55 s / 250 s a las 02:50 UTC. Por tanto el "2,3× más rápido" atribuido a "retomar en nativo" NO está demostrado: pudo ser la máquina. Para medir el nativo hay que comparar dos binarios dentro del mismo trabajo (misma máquina). Pendiente.

**Bus entre procesadores (v15, sesión de 1770 s):** bus ocupado 103 s en 1,14 M turnos; carriles esperando al bus 83,5 s. Motivos de pedir el bus: escribir una página en otra forma 223.790, escritura a aparato 285.187 (IPI y aparato en 0xE12xxxxx), HLT 147.359, violación de carril 115.249.
- De las 223.790 páginas, **198.501 son páginas que aún no existen (cero, nunca escritas)**: el primer toque de cada página de RAM para a todos los procesadores. Reglas 487, medio 57, vigiladas 24.679.
- Arreglo pensado, NO construido: que el carril cree esa página él mismo. Exige que el árbol de páginas de `EtherStateRam` admita un escritor con lectores a la vez (candado de lectura en las búsquedas por árbol, exclusivo al insertar, contabilidad y reserva bajo el mismo candado) y revisar TODO acceso al árbol desde carril. Un error ahí corrompe memoria sin avisar: necesita un banco de estrés antes.


## 25 dic, 23 h — QRAM por coordenadas (hecho) y motor gráfico listo para Mali (Galaxy A16)

**QRAM por coordenadas** (`ether_state_ram.hpp`): cada página tiene su lugar fijo dado por su número (bloques de 4096 lugares que sólo existen donde hay páginas: memoria vacía no gasta nada). Encontrar una página = ir a su lugar; ya no hay tabla de pistas ni recorrido del árbol (búsquedas por la lista ordenada: 10,2 M → 0). Un carril da a luz la página que va a escribir (`lane_create_page`) sin pedir el bus: sólo un candado corto entre los que nacen a la vez.
- v15, sesión entera: 191.859 páginas nacidas en carril; pedidos de bus 972.350 → 778.014; el motivo "página que no existe" 198.501 → 0.
- Banco de estrés propio (`etapa1/terminalx/qram-estres/qram_nacimiento.cpp`): 16 hilos, 405.154 nacimientos, 0 fallos; con detector de carreras sólo queda la carrera de datos del invitado (dos procesadores sobre la misma página, legítima). Las 8.055 comprobaciones de `ether_state_ram_test` pasan (se ajustó la que medía la tabla de pistas vieja).
- Velocidad: en mi servidor (2 núcleos, ruido ±25 % medido con el MISMO binario: 88/94 s y 112/111 s) no se puede afirmar ganancia ni pérdida. El perfil es idéntico en proporciones. Falta medir en máquina de más núcleos / el teléfono.
- Quedan pidiendo el bus: escritura a aparato (IPI y aparato en 0xE12xxxxx), HLT, violación de carril, páginas vigiladas (24.943).

**Ancho del bus de la RAM**: se compila a 256 bits (`REVERSE_WINDOWS_RAM_BUS_BITS`); 512 existe como opción. Medido por la sonda de caudal en el servidor: a 4096 bytes 256 bits mueve 42.726 MiB/s y 512 bits 22.606 MiB/s (512 es MÁS LENTO aquí). No se cambió. La app escribe esa misma tabla en `diagnostic.json` (`ram_bus_caudal`): mirar la del teléfono antes de decidir.

**Motor gráfico en Mali** (A16: Mali-G57/G68). Dos cosas que lo habrían dejado sin gráficos, corregidas y probadas fingiendo esos límites (imagen idéntica `a0ea586c3377`, 0 errores de validación, 3.537 entregas por el camino nuevo):
- Constantes de empuje: usaba 256 bytes; Vulkan sólo garantiza 128 (Mali da 128). Ahora mira el límite: con 128 la rejilla de punteado va al principio y no se ofrecen planos de recorte.
- Formatos de vértice "escalados" (los usa el escritorio): si la gráfica no los tiene, el motor ya no se niega; entrega el gemelo entero y el sombreador traducido lo pasa a decimal.
- NO probado en una Mali real. En el teléfono mirar `diagnostic.json` → `gl_motor` (dibujos, saltados, motivo si se negó).
