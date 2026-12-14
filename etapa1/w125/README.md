# Windows Reverse 125 y Prime PC 10

Laplace dirige las alternativas que pueden resolver el mismo trabajo en la CPU de arranque, las secundarias y los carriles de RAM. El perfil de arranque habitual ya usa el modo activo. En Windows Reverse el paquete m125 tiene su propio disco y se puede conservar m124.

## Qué cambia

El muestreo del intérprete abarca las 14 familias de CPU. Cada procesador toma una muestra aproximadamente cada 512 instrucciones, variando el intervalo para repartir las muestras dentro de los bucles. Si una instrucción tarda más del doble de su media móvil, el siguiente salto de retorno que la incluya puede adelantar el examen de una ley de memoria. Se mantienen la espera de los sitios ya rechazados y el límite de un examen nuevo cada 256 pasos en ese caso. El ritmo general sigue siendo uno cada 4096.

Cada CPU conserva 128 entradas de rendimiento. La clave distingue dirección, CR3, segmento, operación anterior, distancia, lugar de ejecución y tamaño de concesión. Las rutas habilitadas compiten por tiempo por paso x86 retirado. El director mide las dos primeras ejecuciones válidas, las exploraciones y una de cada 64 visitas posteriores. Ante errores repetidos deja pasar hasta 63 visitas antes de probar de nuevo. Para cambiar una preferencia estable exige dos muestras y una ventaja superior a un octavo. El aprendizaje se descarta al reiniciar. Cada alternativa comprueba las instrucciones y las condiciones actuales antes de aplicar su resultado.

| Ruta | Trabajo admisible |
| --- | --- |
| counter | Contadores cortos que solo modifican registros, también en carriles |
| packed | De dos a ocho instrucciones SSE2 consecutivas entre registros, con dependencias en orden |
| memory | Ley compuesta, con los límites de acceso de RAM y de transacción del procesador |
| ether | Traducción ARM64 y sus salidas normales hacia el intérprete |
| registers | Proyección y ejecución de bloques de registros en CPU de arranque y secundarias |

Los accesos obligatorios al bus se conservan. Un traspaso especulativo que falla varias veces puede esperar hasta 15 visitas. Una llamada o retorno bajo observación de los decodificadores de WIM y ESD se atiende antes de estos lotes. Las rutas especializadas de REP, relleno de ceros, comprobación de PE, criptografía y dispositivos mantienen sus propias condiciones. Las firmas de Windows se siguen comprobando dentro del huésped.

## Cómo leer la evidencia

El diagnóstico incluye `cpu_topology.laplace_dispatch`. Los pasos de `paths` y `routes` son dos vistas de las mismas decisiones. No se deben sumar entre sí ni al total de la máquina. `sample_ns` incluye los intentos rechazados que se cronometraron. `scalar_samples` muestra la cantidad de muestras, tiempo y detecciones lentas por familia. `early_laws` cuenta exámenes adelantados, `reranked` cambios de orden entre candidatas disponibles y `avoided_handoffs` entregas especulativas aplazadas. Ninguno de esos conteos equivale a segundos ahorrados.

El flujo de compilación ejecuta `probar.sh` sobre Prime restaurado. La prueba alterna lotes SSE2 desactivados y activados con 200000 pasos por ejecución. Las medianas se toman después del calentamiento. También compara el estado con el intérprete y prueba cambios de costo, concesiones cortas, código modificado, trazado, cambio de tarea, fin de página y vencimiento del plazo. La comparación mide este bucle concreto. El tiempo de una instalación de Windows requiere una prueba con la misma ISO, el mismo teléfono y el mismo estado inicial del disco.
