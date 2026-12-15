Windows Reverse 130 para Android ARM64, con Laplace activo desde el inicio.

Esta versión reconoce secuencias repetidas que antes llegaban al intérprete de Mundo X. Verifica el código, los operandos y el margen hasta la siguiente interrupción. Si los requisitos no se cumplen, la ejecución normal conserva el control. Se mantienen las comprobaciones de integridad de Windows.

En la prueba con la ISO de Windows 10 x64 es-MX, Prime llegó al selector de idioma en **1 h 20 min 30 s**. La [129](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49335985710) tardó 1 h 33 min 30 s. Las dos corridas usaron máquinas ARM64 distintas de GitHub y capturas cada minuto. El tiempo en un teléfono puede variar. La prueba llegó a la pantalla anterior a «Siguiente» y terminó ahí.

Desde el primer registro de modo usuario hasta el selector, la ruta nueva agrupó 1,940,200,844 instrucciones. Quedaron 1,961,729,235 pasos en el intérprete. La cobertura sigue siendo parcial.

En una [prueba alterna de 4.096 ventanas](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49414359888) del mismo arranque, el tiempo medio por paso bajó un 3,73 % al activar las series. La variación entre grupos admite que el efecto sea nulo. No se puede atribuir a esta ruta toda la diferencia entre las dos máquinas.

En la prueba sintética de 216 llamadas Win64, la mediana de la 130 fue un 0,93 % menor en ARM64 y un 6,16 % mayor en x86-64 frente a la 129. Windows sigue informando el código de problema 28 para la GPU virtual.

La APK de prueba m130 se instala junto a la 129 y usa su propio disco virtual. Conserva la instalación anterior. Se necesita un medio de instalación propio. La imagen de Windows no se distribuye con la APK.

[Prueba del motor con la ISO en ARM64](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49412785610) · [Compilación de la APK y pruebas de Android](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49413093626)

SHA-256 de la APK

`e573ae7a8b770853a6e62e228d239c0fbedf61d98b86df3c9f87e6a8831972a6`
