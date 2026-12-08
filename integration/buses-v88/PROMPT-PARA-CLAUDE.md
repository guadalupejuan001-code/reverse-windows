# Encargo de integración para Claude

Integra los dos parches v88 en nuestra APK de Mundo X / REVERSE Windows,
partiendo de la v87 exacta. El usuario pide implementación de buses y lecturas;
el código y las pruebas ya están en este paquete.

## Primero, establecer una base utilizable

Lee `LEEME-PRIMERO.md`, `README-APLICAR-PATCHES.md`, `RESULTADOS.md` y
`manifest.json`. Si partes del ZIP único anterior, ejecuta su
`FUENTES-v87/RESTAURAR-GIT-OFFLINE.py` para restaurar los cinco repositorios
desde los bundles incluidos. `--prime` debe apuntar a la carpeta Prime real.

Ejecuta `apply_patches.py --check-only` y después aplícalo con `--output` nuevo.
Verifica `receipt.json` y `Prime/scripts/verify_deps.py`. Las identidades esperadas
son Prime `a560ef2e44ed442635d7995bbf2aa620e19b2a56` y Mundo X
`35062255e7a72f22fb71968691c7b207dedabd40`.

Si tu rama tiene trabajo posterior a v87, conserva ese trabajo, revisa ambos
diffs y traslada la integración a una rama aislada. Una adaptación posterior
debe tener su propio commit canónico y pin coherente. No falsifiques los hashes
del manifiesto ni relajes VerifyMundoX para que compile una fuente distinta.

## Qué debe quedar conectado

1. La APK y QuantumRam deben usar el mismo ancho de transporte RAM. Los tamaños
   admitidos son 64/128/256/512 bits. El perfil de producción usa 256.
2. La lectura de reglas con correcciones debe usar el código canónico de Mundo X
   con límite de 4096 bytes. SPANS debe estar activado en el perfil APK.
3. La GPU C08 y NVMe deben exponer sus capacidades PCIe mediante ambos accesos,
   CF8/CFC y ECAM. Se mantienen MSI y MSI-X, respectivamente, en sus cadenas.
4. Los planes PCIe deben conservar MPS/MRRS válidos y el límite de 4 KiB. Los
   contadores se actualizan tras movimientos DMA exitosos. Mantén la atomicidad
   de los commits QSSD y el orden de datos, CQ/fence e interrupción.
5. NVMe anuncia MDTS=8 y máximo 1 MiB. El presupuesto cooperativo permanece en
   1 MiB y cuatro comandos como máximo, reanudando primero una solicitud
   postergada por tamaño. Conserva la prueba de 512 KiB / 1 MiB / 512 KiB.
6. C06 debe entregar su validador de rangos a NVMe. La fusión de copias conserva
   referencias por página; sin validación completa se usa la ruta por páginas.
7. La experimentación VRAM512 requiere el guard de compilación y el selector
   runtime. El build normal deja ambos desactivados y mantiene el código de
   copia previo. Su JSON distingue `compiled`, `enabled` y bytes observados.

## Compilación, evidencia y verificación en dispositivo

Usa el sistema de build y la firma existentes. Perfil inicial:
`QRAM_RAM_BUS_BITS=256`, `QRAM_EXPERIMENTAL_RAM_READ_SPANS=ON`,
`QRAM_EXPERIMENTAL_VRAM_BUS512=OFF`. Conserva el perfil de QRAM Seeded, 16 vCPU,
spill desactivado, reloj de trabajo y límites de caché ya configurados.

Reproduce los targets de `cmake/BusReadTests.cmake` y las regresiones indicadas
en `REPRODUCIR-CI.yml`. La CI incluida es nativa Linux ARM64/x64; la prueba de la
APK en Android y de Windows en el teléfono es la siguiente validación.

Durante esa prueba recopila el JSON de diagnóstico con identidad de fuentes,
ancho RAM, SPANS, `pcie_link`, máximo/presupuesto NVMe, llamadas y bytes DMA,
fences/IRQ y estado del experimento VRAM. Compara un mismo tramo de arranque o
una misma carga con la v87, usando la misma ISO, estado inicial, vCPU, reloj y
configuración del teléfono. Registra tiempo transcurrido, memoria real, consumo
cuando sea medible, errores y resultados del trabajo realizado.

El script `scripts/bench_buses_v88.py` conserva comparaciones base/candidato y
controles 512. Usa sus resultados por carga; no extrapoles un microbenchmark a
todos los FPS o al tiempo total de Windows. Tampoco conviertas la etiqueta del
enlace virtual en una afirmación sobre el bus físico del Adreno.

## Entrega al usuario

Informa qué quedó integrado, el commit y pin final, las pruebas que pasaron y
la configuración efectiva de la APK. Si produces APK, usa su proceso de firma
y conserva los datos existentes. Identifica cualquier adaptación realizada
respecto de estos parches y adjunta el diagnóstico de la prueba real.
