# Los 108.332 intentos de la 132.15

## Lo que quedó registrado

En la exportación del teléfono, dentro de `last_machine_diagnostic.cpu_topology`, aparecen 16 procesadores iniciados, ocho trabajadores disponibles, 108.332 consultas de ley común, cero grupos retirados y cero pasos proyectados en esa ruta. La sesión llevaba 63.758.177.301 pasos. El archivo analizado tiene SHA-256 `5d98d54e108e923258c32bba9c15166a2929fa6e462b5f89b9df314270de0794`. No se redistribuye el diagnóstico personal.

El nombre de la aplicación era `1.0.0-132.15-laplace.deduccion.1`. Se restauró el ZIP Deducción con su cadena de parches. El SHA de Mundo X declarado por el APK y el de la base Git del ZIP son distintos. Los parches de la entrega se aplican por encima de esa base. No se dispone de una comprobación de identidad binaria con el APK del teléfono.

El contador original subía al agrupar dos o más candidatos por dirección de instrucción, antes de comprobar que los bytes, la longitud y los efectos fueran compatibles con una ley de registros. Una operación inválida para esa ruta devolvía el mismo resultado vacío que una discrepancia entre mapas o una salida demasiado corta. No quedó un histograma de las causas históricas. La ejecución normal de Windows podía seguir en otros operadores incluso con el contador conjunto a cero.

El registro circular conserva 120 capturas completas de las CPU y una parcial. Hay 19 coincidencias de RIP y bytes entre vCPU sin HLT, entre ellas lecturas, MOVAPS y cambios de IF. Una coincidencia instantánea no acredita que hubiera una propuesta. El script `bench/analizar.py` permite repetir la consulta sobre el archivo propio.

## Qué mostró la primera reproducción con la ISO

En 600 segundos el control restaurado hizo 17.637 intentos por RIP y no aceptó ninguno. La revisión de diagnóstico contabilizó 19.899 consultas de la misma familia. De ellas, 19.896 terminaron en la validación de decodificación y tres encontraron un bloque con memoria. En 10.440 el primer byte fue 0F, en 9.456 fue 66 y en tres fue 48, expresados en hexadecimal. Un byte inicial aislado no identifica el bloque entero.

La segunda fase evaluó otras 19.935 propuestas. Aceptó una de tres vCPU con 363 pasos y 4.224 bytes de relleno, descartó 10.439 por el límite de rondas o rango y 9.495 durante la decodificación. La única ruta que registraba ese límite en esta revisión era la de relleno, con al menos dos vueltas exigidas y los bytes restringidos a la página actual.

La corrección final permite la última vuelta de 128 bytes, una vuelta que atraviesa una página tras validar ambos fragmentos y la segunda secuencia SIMD del motor. Se verifican los bytes completos. Solo se admite MOVNTDQ con fuentes que contienen el mismo patrón repetible, aunque sus índices sean distintos. El contador de decodificación de la primera fase puede seguir alto porque continúa midiendo el filtro de registros. La segunda fase da la medida de los casos recuperados.

Estos recuentos corresponden a arranques nuevos. No se extrapolaron porcentajes al archivo anterior ni se sumaron los rechazos de ambas fases como si se tratara de oportunidades independientes. La revisión intermedia y sus parches se guardan en `iso/diagnostico` para diferenciarla de la versión entregada en `parches`.
