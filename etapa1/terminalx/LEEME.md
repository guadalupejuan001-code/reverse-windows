# Terminal-X

Linux 6.18.67 x86-64 corriendo dentro de Mundo X, sobre la misma placa Prime que
arranca Windows (UEFI propio, APIC, HPET, PCI, NVMe, xHCI), con la consola serie
COM1 como terminal de Android.

- `prime-terminalx.patch`: Prime (bbfce9a9) + 117 + laboratorio + Terminal-X.
  - 8042: comandos 0xD2/0xD3 (eco de teclado y de ratón) e IRQ 12 del eco.
  - COM1: 16550 con interrupciones (IRQ 4, declarada en el DSDT) solo cuando la
    sesión lo pide; el puerto de KDCOM para Windows sigue igual (sondeo).
  - UEFI: imagen PE independiente de posición, tipos de memoria de cargador,
    InstallConfigurationTable.
  - `TerminalActivity`, `TerminalView`, `TerminalEmulator` (VT100/xterm, 256
    colores, pantalla alterna, respuesta a ESC[6n para `resize`), `terminal_native.cpp`.
  - `tests/linux_boot_probe.cpp`: arranca la ISO, espera el prompt, escribe comandos.
- `mundo-x-terminalx.bundle`: Mundo X 4c993f90 + ENDBR64/NOP de pista, #GP de MSR
  ausente, bus abierto opcional, SSE4.1 completo y conversiones CVT corregidas (SSE4.1 se declara en CPUID solo
  si la sesión lo pide; el perfil de Windows no cambia).
- Red: `src/virtio_net.hpp` (virtio-net 1.x, PCI 00:07, MSI-X) y `src/user_net.hpp` (NAT de
  usuario: DHCP 10.0.2.15, puerta 10.0.2.2, DNS 10.0.2.3 reenviado a los DNS del teléfono,
  TCP y UDP como sockets normales de la app). `red/dns_prueba.py` es el DNS de la prueba de CI.
- Pantalla: botón PANTALLA muestra el framebuffer del invitado (GOP del UEFI, efifb de Linux) y
  manda el teclado al PS/2; Linux tiene una shell en tty1 además de la de COM1.
- `linux/`: ISO y todo lo necesario para reconstruirla (`construir.sh`). El núcleo va
  comprimido con LZ4: con XZ el stub EFI gastaba ~1.200 millones de instrucciones solo en
  descomprimir; con LZ4 Linux llega al prompt en ~205 millones en vez de ~1.408 millones.
- `alpine` (dentro de Linux): instala Alpine x86_64 en el disco que se conserva y entra en él,
  para `apk add nodejs npm` y `npm i -g opencode-ai`.
- Versión 4: Linux sigue corriendo fuera de la app (TerminalMachine + TerminalService en primer
  plano con wake lock; se apaga con APAGAR o desde la notificación), PEGAR y COPIAR, 8
  procesadores x86 en un teléfono de 8 núcleos (4 núcleos de 2 hilos; el kernel admite 16), y
  á é í ó ú ñ ü ¿ ¡ en PANTALLA (AltGr + tecla, que `teclas-es` enseña a la consola tty1).
- `probe_terminalx.py`: prueba en el emulador de Android.
- Versión 5:
  - Programas de 32 bits (`IA32_EMULATION`; `hola32` lo prueba con int 0x80).
  - Módulos del kernel (`modprobe loop`, fuse, overlay, squashfs, tun, veth, bridge, vfat,
    isofs, udf, binfmt_misc) dentro del initramfs; `modulos.py` escribe `modules.dep`.
  - IPv6: el NAT anuncia fd00::/64 (RA desde fe80::2, RDNSS fd00::3), responde NDP y ping;
    TCP/UDP a direcciones IPv6 salen por sockets AF_INET6 del teléfono; fd00::2 es el teléfono
    (por 127.0.0.1, igual que 10.0.2.2).
  - Pantalla: DRM `simpledrm` (/dev/dri/card0, /dev/fb0) y resolución elegible con el botón RES
    (1024x768, 1280x720, 1920x1080, 2340x1080); va a Linux como `video=efifb:WxH` por UEFI LoadOptions.
  - Sonido: `src/virtio_sound.hpp` (virtio-snd, PCI 00:08, MSI-X), un flujo de salida U8/S16,
    8-48 kHz, mono o estéreo; en Android `TerminalAudio` lo saca por AudioTrack, que marca el
    ritmo. `/dev/snd/*` (ALSA) y `/dev/dsp` (OSS); `tono 440 1` toca un pitido.
  - Siguiente paso: aceleración 3D (virtio-gpu con virgl/venus hacia la GPU del teléfono).
- Versión 6:
  - Red: TCP con escalado de ventana (hasta 8 MB en vuelo; 64 MB en ~11 s) y retransmisión
    (3 s, luego el doble, y tres ACK duplicados); ping a cualquier dirección por sockets ICMP
    sin root; DNS por TCP; IPv4 e IPv6 fragmentados en los dos sentidos; puertos del teléfono
    que entran a Linux (127.0.0.1: 2222→22, 4096, 3000, 5000, 8000, 8080).
  - Disco: ext4 con journal en todo el disco (`disco`); `disco actualizar` pasa el ext2 viejo
    (journal, extents, partición y sistema de archivos hasta el final). e2fsprogs 1.47.2.
  - Terminal: el tamaño llega a Linux por UDP 10.0.2.2:5 (`tamano` lo aplica a ttyS0, también
    al girar); caracteres anchos en 2 columnas; color de 24 bits exacto; ratón de xterm
    (1000/1002/1003 y SGR 1006); pegado entre corchetes (2004).
  - Arranque sin avisos: PM1_EN guarda GBL/PWRBTN/SLPBTN/RTC_EN y el 8042 dice "sin candado"
    (`enable_pc_details`, solo en Terminal-X).
  - Motor: el de Windows (Laplace actúa, ramas de Éter preparadas, identidad 4, ISO por
    conectores). Medido en ARM64 real (Neoverse N2, 4 núcleos): prompt en 38 s con Éter
    contra 47 s sin Éter; prueba de CPU 44 s contra 65 s; Éter traduce el 68 % de los pasos.
    Laplace todavía no cierra ningún ciclo de Linux (0 %): el siguiente paso es enseñarle los
    que Linux repite.
  - virtio-snd: el estado de control se escribía antes de que la respuesta creciera (orden de
    evaluación): en ARM64 rompía el montón. Corregido.
- Versión 7 (velocidad):
  - Éter traduce ENDBR64, CALL rel32, RET, PUSH r64 y POP r64 dentro de sus bloques (antes
    cortaban el bloque en cada llamada de función). Linux en ARM64 real (Neoverse N2): pasos
    sin traducir 135 M → 62 M; traducido 67,7 % → 79,2 %; prompt 65,8 s → 51,6 s; prueba de
    CPU 82,4 s → 63,1 s. Sin Éter, en la misma corrida: 73,6 s y 94,9 s.
  - Pruebas en aarch64: contrato del decodificador, función tipo kernel (17 003 de 18 003
    pasos traducidos, estado idéntico), fuzz diferencial con marcos y llamadas al azar (3
    semillas, 3 600 comparaciones, 0 diferencias), JIT_SAFETY (1 034 962 comprobaciones),
    LAPLACE_CYCLE, y las 38 de x86_ether_arm64_test.
- Versión 8 (velocidad, medida con perf en el ARM64 de la CI):
  - El intérprete ya no toma el candado de la RAM cuántica en cada instrucción cuando no hay
    bytes ligados (4 operaciones de mutex por paso), lee la revisión cuántica sin llamada
    virtual, responde "no es MMIO" sin preguntar a cada dispositivo por debajo de la apertura
    PCI (0xe0000000) y lee los bytes 2.º en adelante de cada instrucción de una copia.
    Sin Éter, Neoverse V3: prompt 52,4 s → 36,3 s; prueba 65,2 s → 47,5 s.
  - Éter: la búsqueda del bloque (11 % del tiempo) usa una tabla de pistas directa y los
    relojes de conjunto fuera de cada conjunto; el bloque decodificado se pide por adelantado.
  - El plazo del temporizador TSC ya no hace una división de 128 bits por cada despacho
    cuando el plazo cae fuera del turno.
  - Los procesadores de Linux corren en un solo hilo (bit 0x200 del motor): 12-17 % más
    rápido al prompt que los carriles de trabajo que comparten el bus.
  - Nuevo diagnóstico `untranslated_forms`: qué instrucciones exactas no tradujo Éter (por
    sus primeros bytes) y por qué; medir_motor.py lo imprime como `no_traducidas`.
- Después de la 8 (medido en ARM64, cada idea contra su variante apagada en la misma corrida):
  - Bloques de Éter con memoria encadenados entre sí (Block::memory_chainable): correctos
    (fuzz con 4 semillas, 0 diferencias, ~1 M de enlaces por semilla) pero neutros (±2 %):
    la retirada dentro de la cadena cuesta lo que ahorra. Quedan apagados; PROBE_MEMCHAIN=on.
  - Traducir saltos, CALL y RET sueltos: 22 % menos pasos interpretados, pero el arranque
    fue 20 % más lento por las compilaciones. Revertido.
  - Atajo de "rechazo ya conocido": prueba de CPU −5 %, arranque +6 %. Apagado;
    PROBE_KNOWNDECLINE=on.
  - Arreglado: el reconocedor de bucles contados con CALL volvió a funcionar (Éter ya
    decodifica CALL dentro de sus bloques desde la versión 7).
  - Las cadenas terminan en la dirección que vigila Laplace, para que pueda probar ciclos
    que leen RAM.
- Versión 9 (Linux completo: Alpine 3.25 y OpenCode):
  - Alpine Linux 3.25.0 x86_64 (musl y su gestor de paquetes `apk`, con los repositorios
    main y community) viene dentro de la ISO (minirootfs de 3,7 MB, sha512 comprobado contra
    docker-alpine v3.25). Se instala sin red en el disco NVMe que se conserva, en
    /mnt/disco/alpine; sin disco corre en RAM. Las terminales entran solas en Alpine
    (`exit` vuelve a la consola base de busybox, `alpine` entra otra vez).
  - El disco en blanco se prepara solo la primera vez (ext4 con journal en todo el disco);
    un disco con partición nunca se formatea solo.
  - Las herramientas de la máquina (hola32, tono, tamano, teclas-es, opencode-instalar y los
    comandos de la consola base, como httpd) quedan al final del PATH de Alpine, en
    /opt/terminal-x/bin; los módulos del núcleo se ven en /lib/modules (modprobe funciona).
  - `opencode-instalar`: apk add bash curl libstdc++ ripgrep git y el instalador oficial
    (opencode.ai/v2/install), que elige linux-x64-baseline-musl: esta CPU no tiene AVX2 y
    Alpine usa musl. Descarga y desempaque van al disco, no a /tmp (RAM).
  - Arranque con el disco (sonda x86, un hilo): hasta el prompt de Alpine 1,58 G pasos
    (48 s del invitado) → 0,49 G (13 s). Dos causas: el hilo ext4lazyinit recorría los
    ~15 000 grupos del disco de 1,8 TB en cada arranque (ahora no_prefetch_block_bitmaps y
    noinit_itable), y los ~400 enlaces de las herramientas se creaban con un proceso cada uno
    (18 s; ahora `busybox --install -s`, un proceso). La primera vez (formatear e instalar):
    2,30 G → 1,26 G pasos.
  - Lo escrito llega al disco en unos 7 s: journal cada 5 s (antes 30) y datos sucios a
    los 5 s (antes 30 + 5). Medido: con lo anterior, de un archivo de 273 MB recién bajado
    solo quedaban 64 MB en el disco al cortar la máquina. Android puede cerrar la app de golpe.
  - CPU: 66h en CALL, RET y CALL/JMP indirectos de 64 bits se ignora, como en Intel (JMP y
    Jcc ya lo hacían). OpenCode (Bun, musl) detenía la máquina en su primer acceso a TLS:
    `66 48 FF 15` es la llamada a __tls_get_addr por la GOT. Prueba x86_branch_prefix_test.
  - CPU: PINSRB con registro de origen (`66 0F 3A 20 /r ib`) insertaba el byte de AH-BH en
    vez del byte bajo de ESP-EDI (sin REX, los índices 4-7 se leían como registros de 8 bits).
    Con eso Bun (OpenCode) armaba mal sus tablas y su JavaScript fallaba al arrancar
    ("Invalid character '@'", "superclass prototype is not an object"), unas 2 de cada 3
    veces según dónde caía la memoria. El fuzzer nativo ahora cubre PINSRB/D/Q, PEXTRB/W/D/Q,
    EXTRACTPS e INSERTPS (10 diferencias antes, 0 después).
  - Ubuntu (glibc, apt) a pedido: en la consola base, `ubuntu` lo descarga la primera vez
    (Ubuntu 24.04 base de cdimage.ubuntu.com, por el wget de Alpine que verifica HTTPS, con su
    SHA256SUMS), lo instala en /mnt/disco/ubuntu y desde entonces las terminales abren Ubuntu
    (`ubuntu predeterminado no` vuelve a Alpine). `opencode-instalar` sirve en los dos.
  - Oráculo nativo (diagnóstico, Prime tests/native_oracle.hpp, PROBE_ORACLE=oracle_child):
    cada instrucción de anillo 3 corre también en el procesador del anfitrión, en un proceso
    hijo, en las mismas direcciones y desde el mismo estado; las diferencias van a
    oracle.txt. Con OpenCode: 870 983 instrucciones revisadas, 1 distinta (PINSRB); después
    del arreglo, 1 614 842 revisadas y 0 distintas.
- Versión 10 (la pantalla de OpenCode):
  - La terminal de la app ignora DCS, APC, PM y SOS (ESC P, ESC _, ESC ^, ESC X) hasta ST, y
    contesta DECRQM (CSI ? Ps $ p); las consultas de kitty (CSI ? u) ya no mueven el cursor.
    OpenCode (opentui) manda todo eso al arrancar. Con su salida real capturada en la
    máquina, la terminal dibuja su pantalla de inicio completa (logo, "Ask anything…",
    ~/proyecto, "ctrl+p commands", 2.5.1). La primera vez tarda ~5 min en abrir (crea su
    base de datos de 75 migraciones); TerminalEmulatorTest cubre esas consultas.
  - Botón ⇧TAB (ESC [ Z) y Shift+Tab del teclado físico: OpenCode cambia de agente con eso.
  - opencode-instalar descomprime con pigz (zlib) en vez del gunzip de busybox: medido con
    valgrind sobre el paquete de OpenCode, 20 contra 57 instrucciones por byte de salida (el
    paquete da 273 MB). En la CPU ARM de la CI la instalación costaba 25,7 G pasos (~50 min),
    ~15,6 G de ellos en gunzip. Muestra el tiempo del invitado en cada etapa.
  - Confirmado en ARM con internet real y la CPU arreglada: instalación completa, `opencode
    --version` 3/3 y `--help` bien (antes 1/4).
- Versión 11 (para usarla a diario):
  - La terminal se reacomoda al cambiar de tamaño (girar, teclado, letra): las líneas que se
    cortaron solas al llegar al borde se vuelven a unir y a cortar al ancho nuevo, en la
    pantalla y en el historial; el cursor sigue en el mismo carácter. Antes se recortaban por
    la derecha y el texto se perdía. Con el teclado que aparece y desaparece no se pierde
    nada; tras un `clear` no reaparece lo viejo. Cambiar de tamaño dentro de OpenCode (pantalla
    alterna) ya no borra la pantalla normal. TerminalEmulatorTest cubre todo eso.
  - Pantalla (framebuffer): dos dedos amplían hasta 8x alrededor de los dedos, un dedo mueve,
    doble toque alterna entre ver completa y el ancho del teléfono; de cerca, píxeles nítidos.
  - App rediseñada: pestañas Terminal / Pantalla, estado con la velocidad real (M pasos/s),
    botón OpenCode (escribe `ia`), menú ⋮ (subir archivos, pegar, copiar, letra, resolución,
    ayuda, apagar con confirmación), teclas en 2 filas de 9 que caben sin desplazar, flechas y
    páginas que se repiten al mantenerlas, mantener el dedo en la terminal pega o copia, y la
    letra elegida se recuerda.
  - `ia [carpeta]`: abre OpenCode en ~/proyectos (la primera vez lo instala).
  - Archivos entre el teléfono y Linux: la app abre una puerta en 127.0.0.1:5151 (en Linux,
    10.0.2.2:5151). ⋮ → Subir archivos y luego `recibir` (quedan en ~/subidos);
    `al-telefono ARCHIVO` deja el archivo en Descargas/Terminal-X (por el nc de busybox, binario
    tal cual: el --post-file de wget corta en el primer byte 0). TerminalFilesTest.
  - opencode-instalar baja el paquete del registro de npm con reintentos y reanudación
    (`curl -C -`), comprueba su sha1 y solo entonces lo instala; si algo falla lo dice y no
    imprime "instalado". Antes, con `curl | bash`, un corte de red (curl 55) terminaba igual en
    "OpenCode instalado". Probado: descarga cortada a 40 MB que sigue, y archivo dañado que se
    vuelve a bajar.
  - NAT: una conexión TCP se cierra tras 30 reintentos sin respuesta (unos 13 min) en vez de
    10 (unos 4 min); en el teléfono el invitado puede quedarse quieto varios minutos.
  - Llave de firma fija (firma/terminal-x.p12, cifrada con AES-256; la contraseña es el
    secreto ALPHA_KEYSTORE_PASSWORD): cada APK se instala encima de la anterior y el disco
    virtual (Alpine, OpenCode, tu código) se conserva. Sin ese secreto se usa una llave
    desechable como antes.
- Director de Laplace (Mundo X, encendido por omisión, nivel 2): cuando Éter no puede traducir
  una instrucción suelta, el intérprete la ejecuta dentro del mismo despacho y el código
  traducido sigue, sin volver al planificador (sondeo de dispositivos y preguntas a cada ley)
  por una sola instrucción. Vuelve igual tras tocar un dispositivo (contador nuevo de MMIO y
  puertos), cambiar IF, HLT, PAUSE o un fallo; el nivel 2 rechaza E/S, interrupciones,
  registros del sistema, MSR, saltos lejanos, cadenas REP y VEX (x86_director_form_test, 32
  casos). Medido en ARM64 (Neoverse N2, motor del teléfono, un hilo, 2 rondas intercaladas,
  md5 idéntico en las 6 corridas): apagado 7,38 / 6,49 M pasos/s (arranque / prueba); nivel 1
  +1,8 % / +4,2 %; nivel 2 +6,6 % / +13,9 % (prueba de 57 s a 50 s). PROBE_DIRECTOR=off|on|amplio.
- Para la variante independiente con el kernel de Ubuntu, QRAM por semilla y 16 vCPU, consulta [Terminal-X Ubuntu](ubuntu-real/LEEME.md).
