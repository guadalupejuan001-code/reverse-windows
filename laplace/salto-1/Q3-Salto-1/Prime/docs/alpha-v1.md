# Windows Reverse alpha v1

Primera versión con el nombre nuevo. Paquete `com.reversewindows.android.eter.alpha1`,
versión `1.0.0-alpha.1` (código 89). Se instala junto a las APK anteriores y empieza
con su propio disco.

## De dónde sale

| Capa | Commit de partida | Qué aporta |
|---|---|---|
| Hito de Setup | Prime `7550097`, Mundo X `5510a3f` | El runtime que llegó a «Copiando archivos de Windows» |
| Ráfagas de ceros | Prime `bfca152` | Hasta 64 páginas por turno del bus al rellenar memoria |
| GPU v86 y runtime v87 | Prime `7406af3`, Mundo X `1969c8b` | Scanout propio de C08, controlador de pantalla, metadatos del JIT proporcionales a lo decodificado, caché de sitios MULX/ADX, recetas de página de QRAM a QSSD |
| Buses y lecturas v88 | Prime `a560ef2`, Mundo X `3506225` | Lecturas QRAM de una pasada hasta 4 KiB, NVMe hasta 1 MiB por comando, capacidad PCI Express, anchos de 512 bits opcionales |

Los árboles de v87 y v88 se importaron byte a byte (los de Mundo X coinciden con
`c2a0963a` y `c935d119`). El único conflicto con las ráfagas fue una prueba.
La parte «GPU v86» de v87 parte del hito de Setup, no de la línea v86 antigua.

## Qué se corrigió de v88

**Tipo de dispositivo PCI Express.** C08 y NVMe están en el bus 0, directamente
bajo el puente raíz (PNP0A08 con ECAM), sin puerto raíz encima. v88 los
anunciaba como *Endpoint* (tipo 0). El código de QEMU documenta qué hace Windows
con eso: «Windows guests will report Code 10, device cannot start, if a regular
Endpoint type is exposed on a root complex. These should instead be Root Complex
Integrated Endpoints». NVMe es el disco donde se instala Windows. Ahora ambos se
anuncian como tipo 9 y su espacio de configuración extendido lee cero en `0x100`.

**Pruebas que necesitan bloques traducidos.** `x86_ether_jit_safety` y
`x86_ether_seeded_reads` devuelven 77 en un anfitrión sin JIT y no estaban
registradas con ese código: en x86-64 contaban como fallos.

**Gradle** rechazaba `ramBusBits=512`, que CMake y `construir-apk.sh` sí aceptan.

## Qué hacen de verdad los «buses»

- **RAM de 512 bits.** Es el tamaño de la copia en memoria del anfitrión, no un
  bus más ancho hacia nada. La propia medición de v88 en ARM64, sobre 88 casos,
  da una mediana de −0,03 % frente a 256, con extremos de −2,4 % y +5,2 %.
  Se queda en 256.
- **VRAM de 512 bits.** Medida por v88 en ocho tamaños de lectura: 1,8 % más
  rápida en el de 64 bytes y entre 1,3 % y 12,9 % más lenta en los otros siete.
  Queda compilada fuera.
- **PCI Express Gen5 ×16 / ×4.** Es una declaración en el espacio de
  configuración y una contabilidad de paquetes. No limita ni acelera nada
  (`rate_limited:false`).
- **NVMe hasta 1 MiB por comando.** Sí cambia el trabajo: la sesión de Setup
  escribió 306.019 sectores en 690 comandos, 227 KiB de media con el tope en
  256 KiB.
- **Copia única con referencias.** Solo se usa cuando la ISO está en NVMe. Con la
  ISO en USB 3.0, que es el perfil del teléfono, no interviene.
- **Lecturas QRAM de 4 KiB.** Medido por v88: entre 30 % y 58 % menos tiempo en
  páginas con regla y correcciones. Las páginas densas no cambian.

## Qué se añadió para diagnosticar

Todo va en el informe que exporta la app.

- `windows_user_exceptions`: cada excepción que Windows entrega a un manejador
  de usuario, con código, dirección, parámetros, registros, bytes de la
  instrucción, módulo+desplazamiento y proceso. Se guardan las 24 primeras y las
  40 últimas. `dispatcher_resolved` indica si ya se identificó el núcleo.
- `session_timeline`: un punto cada cinco minutos con pasos, tiempo del
  invitado, tráfico de disco y USB, excepciones y recortes del JIT.
- `interpreted_opcodes`: qué instrucciones retira el intérprete, por opcode.
- `rejected_commands` en NVMe: los últimos comandos que terminaron con error.

El panel de CPU muestra el número de excepciones y el último error.

## Qué no está validado

Ninguna de estas fuentes ha arrancado Windows en el teléfono. La APK v87 de
ChatGPT tampoco. Las pruebas son las de x86-64 de este árbol y las de ARM64 de
la CI. La GPU sigue sin controlador en el invitado hasta que Windows esté
instalado: los tres paquetes de `guest/windows` se instalan desde dentro, con
firma de prueba activada.
