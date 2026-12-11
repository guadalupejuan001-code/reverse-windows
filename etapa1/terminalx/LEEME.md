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
    (::1, o 127.0.0.1 si el teléfono no tiene IPv6).
  - Pantalla: DRM `simpledrm` (/dev/dri/card0, /dev/fb0) y resolución elegible con el botón RES
    (1024x768, 1280x720, 1920x1080, 2340x1080); va a Linux como `video=efifb:WxH` por UEFI LoadOptions.
  - Sonido: `src/virtio_sound.hpp` (virtio-snd, PCI 00:08, MSI-X), un flujo de salida U8/S16,
    8-48 kHz, mono o estéreo; en Android `TerminalAudio` lo saca por AudioTrack, que marca el
    ritmo. `/dev/snd/*` (ALSA) y `/dev/dsp` (OSS); `tono 440 1` toca un pitido.
  - Siguiente paso: aceleración 3D (virtio-gpu con virgl/venus hacia la GPU del teléfono).
