# Alcance de las trazas de RDL v12

Estos extractos provienen del banco de Prime en Linux x86-64. Conservan los datos que usa el análisis de latencia. Los JSON de diagnóstico contienen únicamente los contadores necesarios. Las series de tiempo conservan los registros completos de reloj relevantes y, en la edición 14, la actividad de almacenamiento y los contadores de captura de pantalla. El análisis compara la sesión del servidor con los ensayos aislados del intérprete. La frecuencia de presentación y el ratón Bluetooth en Android quedan fuera de esas mediciones.

Se excluyeron los registros de la CPU invitada, los volcados de memoria, el contenido de la consola y las rutas del anfitrión. De la salida de estado se conservó únicamente el contador de planes cuando existía. La edición 12 quedó interrumpida y su diagnóstico se obtuvo de una instantánea parcial.

El archivo `bus14-serie.log` mantiene las posiciones en bytes de los marcadores de inicio, consola y X11 y de las muestras del reloj de Linux y de los procesos Xorg, PCManFM, Openbox y tint2. Los puntos sustituyen al contenido omitido. Conviene conservar los finales de línea originales para respetar los desplazamientos. Las otras cuatro series se dejaron en blanco porque el análisis solo usa sus contadores.

La ejecución de `analizar.py` sobre estos extractos produjo una salida idéntica byte por byte a `resultados.json` calculado sobre las trazas completas. La verificación con `cmp` se realizó antes de la entrega.
