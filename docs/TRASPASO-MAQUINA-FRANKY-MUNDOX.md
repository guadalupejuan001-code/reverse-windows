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

## 6. Reverse D Linux v12 (la ISO)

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
