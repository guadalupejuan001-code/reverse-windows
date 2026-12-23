# Reverse D Linux v13 · el sistema por regla

El mismo sistema que la v12 (más `reverse-cita` en `/usr/local/bin`). Lo que cambia es cómo llega al
disco: **ya no se instala**.

- La ISO trae el sistema sin comprimir (`ubuntu/rootfs.raw.squashfs`, 2,9 GB; la ISO pesa 2,9 GB).
- El arranque (`init`) lo monta directo desde la ISO con lectura directa (`reverse-cita --lazo`). Cada
  página que Linux lee del sistema es, en la RAM de la máquina, una cita de la ISO: no se copia ni se
  descomprime nada, ni la primera vez ni nunca. El QSSD guarda solo lo que el usuario escribe.
- Laplace verifica la ISO una vez por versión (`reverse-cita --suma`): el archivo se lee directo a un
  búfer cuyas páginas son citas, y Laplace suma leyendo de la ISO. El procesador del invitado no toca
  un byte.
- **La ISO tiene que seguir en el teléfono.** Sin ella el arranque se detiene con "no aparece el medio
  de Ubuntu"; los datos del usuario quedan intactos en el QSSD.
- Si el disco tenía la copia del sistema de una ISO anterior (v8–v12), el primer arranque con la v13 la
  retira y devuelve ~2,9 GB al QSSD. Lo del usuario (`/rw/upper`) no se toca.

## Medido (servidor x86 de 2 núcleos, misma hora)

| | v12 | v13 |
|---|---|---|
| Verificar la ISO (una vez) | 213 s (1,1 GB) | 58 s (2,9 GB) |
| Instalar el sistema (una vez) | 846 s | 0 s |
| Disco usado tras el primer arranque | ~3,0 GB | 4,2 MB |
| Arranque normal hasta el escritorio | 7,33–7,51 mil millones de pasos (247 s) | 7,44 mil millones de pasos (248 s) |
| Carga de prueba (39 archivos, md5) | `d9989a46aa76cafe44ed061f08e02c7c` | la misma |

Actualización probada: un disco con la v12 instalada arrancó con la ISO v13, retiró la copia vieja y dio
los mismos resultados.

## QSSD por regla (en la máquina, vale para cualquier archivo)

El QSSD tiene un tipo de registro nuevo, la **cita** (`Media`, 72 bytes): "este bloque del disco es tal
byte de la ISO". Cuando el invitado escribe en el disco páginas que leyó de la ISO y no cambió
(`reverse-cita ORIGEN DESTINO` lo hace con el mapa del archivo y O_DIRECT), el disco guarda la cita y no
los 4096 bytes. Antes de creer una cita la compara con la ISO; al leer verifica la huella del bloque:
otra ISO, o la ISO cambiada, da error de lectura, nunca datos equivocados. El disco abre y compacta sin
la ISO. Prueba: `tests/qssd_media_citation_test.cpp` (213 comprobaciones, con corte de energía a mitad
de escritura). Medido en la máquina: 256 MB copiados = 65 536 citas, md5 idéntico; el sistema entero
(2,9 GB) instalado por citas en 437 s con la suma SHA-256 correcta. Para el sistema se eligió el montaje
directo (0 s), que es el mismo principio llevado al límite.

## Armar

`armar-v13.sh` (necesita la raíz y la base de la ISO, que no van en git). `init` es el arranque del
initrd; `reverse-cita.c` la herramienta (estática).
