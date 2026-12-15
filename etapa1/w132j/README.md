# Laplace 132.10 en Prime y Mundo X

El punto de partida es [132.9](../w132i/README.md). Se mantienen el crédito compartido al llenar páginas, la selección del bus por la sesión, las 16 vCPU y los límites de interrupción. Los contadores de resolución directa tienen la misma definición.

## Diagnóstico

Los registros históricos de la [130](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49412785610) y la [132.9](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49509410666) muestran 4 830 004 y 5 190 000 ms hasta la primera detección del instalador. La 132.9 llega con 198 397 573 pasos menos. Acumula 114 725 ms más hasta la entrada en modo usuario y 245 271 ms más desde ahí. En la ruta Éter, las muestras pasan de 567,84 a 639,34 ns por paso y las materializaciones de banderas de 968 153 900 a 1 162 154 342. Son dos ejecuciones históricas en trabajos diferentes. Las muestras orientan la investigación y no permiten atribuir todos los segundos a un solo cambio.

El contador de respuestas registra los pasos de Windows que quedan resueltos. No mide el trabajo del anfitrión para identificar el bloque, comprobar el estado y aplicar su salida. Hubo 843 303 949 consultas de bloque en 132.9 y 353 586 659 capturas de un resultado nuevo. Además, el sistema seguía probando el modo de reparto en ocho ventanas de 15 segundos durante cada comparación. Con once comparaciones completas el huésped ejecutó durante al menos 1 320 segundos con esa alternancia.

## Cambios

- [Mundo X](cpu.patch) conserva la decisión nativa junto con la observación exacta del bloque. La consulta exige el mismo código, las entradas relevantes y una lectura de memoria vigente cuando corresponde. Los saltos con banderas heredadas o dependientes de paridad siguen consultando las banderas x86. Las sustituciones mantienen su ruta original.
- Si una consulta se aplaza, la cadena nativa conserva el enlace. Se aísla el bloque al aprender un resultado nuevo y se restaura el contexto de lectura. Las propiedades fijas del enlace se leen de la decodificación. Los contadores `terminal.native_exits` y `terminal.chain_deferred` miden decisiones y consultas, y no se suman a los pasos.
- [Prime](prime.patch) y [el banco](arranque.cpp) usan la misma secuencia de cuatro ventanas repetida dos veces. Cada ventana dura al menos 250 ms de ejecución. La decisión dura hasta 45 s y vuelve a medirse antes si durante dos segundos la tasa cae por debajo de dos tercios de la referencia. Se conserva el margen del 3 % y la validación de memoria del bus.
- [Aplicar los cambios](aplicar-pc.sh) sobre la base del proyecto restaura Prime con árbol `8b52194079404ceca299811b380d94bf9cf09af9` y Mundo X `08fbbdedf7727606925b32f66524db8d32dd6b20`. La lista [fuentes.sha256](fuentes.sha256) identifica los archivos comprobados.

## Ensayo

El [trabajo de ARM64](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49616536885) y la [receta fijada](https://github.com/guadalupejuan001-code/reverse-windows/blob/8cccc5afa88d167a8f32fd19c02cc48a5e6e6647/.github/workflows/w132-iso.yml) reconstruyen ambas versiones y vuelven a comprobar las huellas de los árboles, las opciones del motor y la ISO de 5 827 438 592 bytes. El arranque se detiene con la primera lectura de los controles del instalador. La captura final de cierre se conserva aparte. Los tiempos se cuentan desde el inicio del motor. La compilación, la descarga y las pruebas diferenciales quedan fuera del cronómetro.

La referencia de instrucciones se comparó con [4 096 programas en ARM64](evidencia/cadenas.txt), incluidos cambios en el código y en la RAM entre turnos. El reparto se contrastó con 128 semillas y 384 comparaciones por plataforma en [ARM64](evidencia/equipo-arm64.txt) y [x86-64](evidencia/smp-x64.txt). Las tres pruebas terminaron sin diferencias observadas.
