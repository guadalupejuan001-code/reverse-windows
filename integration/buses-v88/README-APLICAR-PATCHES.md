# Aplicar los patches v88 sobre las fuentes exactas v87

El integrador construye un checkout nuevo con identidades Git exactas. Conserva
el `HEAD`, el índice y los archivos de los checkouts v87 suministrados. La salida
usa **worktrees enlazados**: comparte los objetos y la administración Git con los
repositorios de entrada. No descarga fuentes ni ejecuta compilaciones.

## Requisitos

- Python 3 y Git disponibles en `PATH`.
- Las fuentes exactas v87 con identidad Git restaurada, incluido Prime y sus
  cuatro dependencias fijadas. Una carpeta de fuentes sin sus repositorios Git
  restaurados no basta.
- `apply_patches.py`, `manifest.json` y la carpeta `patches/` juntos, conservando
  los nombres `0001-mundo-x.patch` y `0002-prime.patch`.
- Un directorio padre existente para la salida. El directorio de salida elegido
  **no debe existir** y debe estar fuera de todos los checkouts de entrada.

`--prime` apunta a la raíz de Prime que contiene `config/dependencies.lock.json`
y `deps/mundo-X`, no a un repositorio transportador ni a la carpeta del ZIP.

## 1. Comprobar sin aplicar

```bash
python3 apply_patches.py --prime /ruta/a/v87/Prime --check-only
```

Puede ejecutarse desde otra carpeta indicando la ruta completa del script; el
manifest y los patches se buscan junto al script, no en el directorio actual.

La comprobación valida ambos commits y árboles base, los otros tres pins,
la limpieza de los checkouts y los SHA256 de los patches. Ejecuta `git apply
--check` y después calcula los árboles y commits resultantes usando un índice
y un directorio de objetos temporales. Así verifica también la metadata exacta
del autor, committer y mensaje antes de crear worktrees de salida.

Una comprobación satisfactoria imprime:

```text
PATCH_PREFLIGHT_PASS exact bases, patches, target trees and commits
```

Esta modalidad no crea una instalación v88. No cambia los `HEAD`, índices ni
archivos de las bases y no necesita `--output`.

## 2. Aplicar en una salida nueva

```bash
python3 apply_patches.py --prime /ruta/a/v87/Prime --output /ruta/a/salida-v88
```

La aplicación vuelve a ejecutar las comprobaciones y crea:

```text
salida-v88/Prime/
salida-v88/Prime/deps/mundo-X/
salida-v88/Prime/deps/GPU-VIRTUAL/
salida-v88/Prime/deps/Virtual-qSSD-/
salida-v88/Prime/deps/REVERSE-PC/
salida-v88/receipt.json
```

Los patches se aplican en los worktrees nuevos. El integrador reconstruye los
dos commits con `git commit-tree`, compara sus hashes completos con el manifest,
comprueba árboles, `HEAD` y limpieza, y ejecuta el verificador real
`Prime/scripts/verify_deps.py`. No sustituye ni omite ese verificador.

Al terminar debe aparecer `PATCH_APPLICATION_PASS`. El recibo contiene los
commits destino, los hashes de los patches y del manifest, la ruta final de Prime
y el resultado del verificador. Para compilar o continuar trabajando, usa
**`salida-v88/Prime`**.

## Conserva las bases y sus repositorios Git

**La salida no es una copia autónoma.** Los worktrees comparten objetos Git con
las fuentes v87 suministradas. Conserva los repositorios base y sus ubicaciones
de administración Git; si la propia base ya era un worktree, conserva también
su repositorio Git común.

No basta con copiar únicamente `salida-v88/Prime` a otra máquina: sus enlaces
Git seguirían apuntando a la ubicación original. Para trasladar fuentes de forma
autónoma se necesita una exportación completa con sus objetos Git/bundles.

Crear worktrees registra esas salidas en los repositorios Git base y añade los
objetos de los commits reconstruidos. Eso no mueve sus `HEAD` ni incorpora los
patches a sus archivos o índices de trabajo.

## Rechazos y conservación del trabajo propio

El integrador rechaza una base cuyo `HEAD` o árbol no coincida con v87, una
dependencia con otro pin, cambios tracked sin guardar, cambios staged o archivos
untracked no ignorados. Usa un checkout limpio de la versión exacta y conserva
cualquier otro trabajo en su ubicación independiente. El integrador no hace
`stash`, merge, reset ni limpieza automática de las bases.

Los archivos ignorados, como builds o cachés locales, no se copian a la salida
ni se utilizan como fuentes. Una colisión relevante con un patch se detecta
durante `git apply --check`. Los hashes y árboles esperados proceden del manifest;
el integrador no acepta un resultado aproximado ni modifica el manifest para
hacer coincidir una aplicación fallida.

Una salida existente se rechaza, aunque proceda de una ejecución anterior. Para
una segunda ejecución elige otra ruta nueva; no hay modo de sobrescritura.

Si falla una aplicación después de crear worktrees, el rollback se limita a
los creados por esa invocación. Si encuentra ediciones de archivos o datos
untracked/ignorados inesperados en ellos, los conserva y muestra
`ROLLBACK_PRESERVED` o `ROLLBACK_REMAINDER` para revisión. No elimina recursivamente
una carpeta ajena ni borra datos preexistentes del usuario.

Los errores terminan con código distinto de cero y `PATCH_APPLICATION_REJECTED`.
La comprobación real de este paquete debe incluir una ejecución positiva y los
rechazos de base equivocada, patch alterado, checkout modificado y salida existente.

## Identidades de esta entrega

El manifest es la autoridad para los hashes y la metadata exactos. La base es
Prime `7406af325eb63084f9d765abe97a3a755664d71e` con Mundo X
`1969c8bf6f216ca862e3224721bc9856e63b4159`.

El destino final de Mundo X es
`35062255e7a72f22fb71968691c7b207dedabd40`, árbol
`c935d119c4e650e402d9ad50ad62f5228f2357ee`. No debe usarse la metadata de un commit
intermedio con el mismo árbol: el integrador exige también el commit destino
exacto. El commit final de Prime se fija en `manifest.json` al cerrar la entrega.
