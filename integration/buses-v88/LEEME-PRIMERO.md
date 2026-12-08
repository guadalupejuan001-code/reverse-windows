# Mundo X / REVERSE Windows — parches de buses y lecturas v88

Esta entrega contiene **dos parches de código, su aplicador y las pruebas de la
entrega**. Se integra sobre las fuentes exactas v87. `v88` identifica esta revisión
de parches; el proyecto mantiene la identidad y versión de APK de su base para
que la integración use el proceso y la firma existentes.

## Qué se implementó

| Parte | Resultado |
|---|---|
| Mundo X / RAM | Transporte de 64/128/256/512 bits, incluida implementación NEON ARM64 para 512. Por defecto: 256. |
| Lecturas QRAM | Reconstrucción en una pasada de reglas y correcciones hasta 4 KiB; antes el límite de la ruta por tramos era 256 bytes. |
| GPU C08 | Capacidad PCIe virtual Gen5 ×16, MPS/MRRS configurables, contabilidad vinculada a DMA RAM↔VRAM completado y pruebas de persistencia/fences/IRQ. |
| VRAM512 | Operador real de 64 bytes conectado a GpuVram, con activación explícita de compilación y de ejecución. El build normal conserva su copia previa sin rama experimental. |
| NVMe | Capacidad PCIe virtual Gen5 ×4; máximo por solicitud de 256 KiB a 1 MiB; presupuesto de 1 MiB y hasta cuatro comandos por turno. |
| DMA y arbitraje | Agrupación de rangos contiguos validados con referencias por página; las solicitudes grandes conservan su turno para evitar inanición. |
| Diagnóstico y APK | Nuevos contadores, capacidades y límites verificables; flags de build y pruebas adaptados al ancho elegido. |

Las capacidades PCIe representan enlaces virtuales y un plan de transacciones;
no convierten el ancho de banda físico del teléfono en PCIe Gen5. Los dos
endpoints usan la infraestructura PCI/ECAM de la placa existente. Las mejoras de
tiempo se evalúan mediante las lecturas y transferencias que efectivamente se
ejecutan. Consulta `RESULTADOS.md` y sus datos crudos.

## Archivos principales

- `patches/0001-mundo-x.patch`: cambios en la dependencia canónica Mundo X.
- `patches/0002-prime.patch`: integración de placa, GPU, NVMe, diagnóstico,
  compilación, tests y benchmarks.
- `apply_patches.py` y `manifest.json`: crean una salida nueva, verifican las
  bases y reconstruyen los dos commits exactos.
- `README-APLICAR-PATCHES.md`: instrucciones completas y tratamiento de errores.
- `PROMPT-PARA-CLAUDE.md`: encargo de integración y comprobaciones concretas.
- `RESULTADOS.md`, `evidence/` y `REPRODUCIR-CI.yml`: resultados y reproducción.
- `SHA256SUMS`: integridad de todos los archivos del paquete.

## Si partes del ZIP único v87 que ya recibiste

Ese ZIP conserva Git mediante bundles. Después de extraerlo, entra a:

```sh
cd /ruta/MundoX-ReverseWindows-v87/FUENTES-v87
python3 RESTAURAR-GIT-OFFLINE.py
python3 Prime/scripts/verify_deps.py
```

El restaurador ya está dentro de aquella entrega. Ese paso prepara las
identidades Git que necesita este aplicador. La ruta que se entrega a `--prime`
es entonces `/ruta/MundoX-ReverseWindows-v87/FUENTES-v87/Prime`.

## Aplicar los dos parches

Desde la carpeta extraída de esta entrega:

```sh
python3 apply_patches.py --prime /ruta/a/v87/Prime --check-only
python3 apply_patches.py --prime /ruta/a/v87/Prime --output /ruta/a/salida-v88
```

El padre de la salida debe existir y `salida-v88` debe ser nuevo. Trabaja después
en **`salida-v88/Prime`**. La aplicación correcta imprime
`PATCH_APPLICATION_PASS` y crea un recibo.

La salida usa worktrees y comparte objetos Git con las bases: conserva ambas
ubicaciones. El aplicador mantiene los archivos y los HEAD de la v87. Si tu rama
ya contiene otros cambios, Claude debe revisar la diferencia respecto a las
bases fijadas y hacer la integración en su rama de trabajo; los controles no
se deben quitar para forzar una coincidencia.

## Compilar la APK integrada

Dentro de la salida Prime, utiliza el entorno Android y la firma del proyecto:

```sh
QRAM_RAM_BUS_BITS=256 QRAM_EXPERIMENTAL_RAM_READ_SPANS=ON \
QRAM_EXPERIMENTAL_VRAM_BUS512=OFF \
  bash scripts/construir-apk.sh "$PWD"
```

RAM512 está disponible cambiando `QRAM_RAM_BUS_BITS=512`. El transporte VRAM512
es un experimento independiente: requiere `QRAM_EXPERIMENTAL_VRAM_BUS512=ON` y
activar después su selector; no se activa por aumentar el ancho RAM. El perfil
recomendado conserva RAM256 y la copia VRAM normal hasta medir el dispositivo
de destino.

Esta entrega es el conjunto de **parches** solicitado. La compilación e
instalación final en la APK y el ensayo de Windows en el teléfono corresponden
al paso de integración descrito para Claude.

## Identidades exactas

| Repositorio | Base v87 | Destino |
|---|---|---|
| Prime | `7406af325eb63084f9d765abe97a3a755664d71e` | `a560ef2e44ed442635d7995bbf2aa620e19b2a56` |
| Mundo X | `1969c8bf6f216ca862e3224721bc9856e63b4159` | `35062255e7a72f22fb71968691c7b207dedabd40` |

Las otras tres dependencias conservan los pins de v87. Los parches no alteran
los paquetes Windows validados de la base ni convierten el miniport existente
en un controlador Direct3D completo. Los cambios GPU de esta entrega están en
el dispositivo virtual, su transporte y sus diagnósticos.
