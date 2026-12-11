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
- `linux/`: ISO y todo lo necesario para reconstruirla (`construir.sh`).
- `probe_terminalx.py`: prueba en el emulador de Android.
