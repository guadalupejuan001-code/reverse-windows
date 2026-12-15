# Prime 132.9 · Presupuesto compartido entre vCPU

La [corrección de Prime](prime.patch) parte de la [132.8](../w132h/README.md). El [script de integración](aplicar-pc.sh) reproduce el árbol `9741b874c9e04d89c95b0462295f93c66dd419f3` con Mundo X `c9d6669fe5dc9e3616902599d0a12a4d61f818a3`.

## Hallazgo

Fuzzing de una máquina de 16 vCPU con entre 2 y 7 escritoras. La semilla 1328002 hizo que la 132.8 [retirara 57 562 instrucciones con un presupuesto de 52 248](evidencia/antes.txt). El exceso fue de 5 314 pasos. La semilla reconstruye la entrada. El orden y el instante exacto dependen de la planificación del anfitrión. El primer fallo estaba en el modo con trabajadores. El control anterior solo activaba el coordinador con una CPU que llenaba memoria.

En `run_threaded_smp`, cada vCPU recibía su cuota ordinaria, pero todas podían ampliar un llenado contra el presupuesto total del mismo despacho. Saturar la resta después de unir los hilos ocultaba el exceso al llamador. El fallo se produjo en el banco de prueba. La telemetría antigua de Windows carece del contador que permitiría cuantificarlo durante ese arranque.

## Invariante

Para un presupuesto B, J trabajos y una cuota g por trabajo, el crédito inicial vale B − Jg. La cuota nunca supera el cociente entero B/J. Al tomar el bus, una CPU con saldo ordinario r puede usar a lo sumo r más el crédito libre. Las interrupciones, las comprobaciones de la RAM y el máximo de páginas siguen limitando la operación. Si retira s pasos, consume del crédito solo el exceso positivo de s sobre r. La consulta y el descuento comparten el mismo bloqueo del bus. Se conserva la cuota de cada CPU incluso cuando un hilo anfitrión atiende más de una.

Se observan los retiros reales después de unir los trabajadores, antes de descontarlos. En `ether_next`, tanto `smp_over_budget_dispatches` como `smp_over_budget_steps` deben valer cero. La suma de `zero_fill_worker_bursts` y `zero_fill_coordinator_bursts` debe coincidir con `zero_fill_extended_bursts`. Los pasos adicionales ya pertenecen a los totales de llenado.

## Reproducción

Desde esta carpeta, con Prime reconstruido, Bash, Python 3, g++ y zlib, ejecuta

```bash
bash equipo.sh "$RUTA_PRIME" 1328002 1
bash equipo.sh "$RUTA_PRIME" 1328000 512
```

Cada semilla configura un mismo huésped de prueba en cuatro máquinas independientes. La referencia escalar se compara con el coordinador, los trabajadores y el cambio entre ambos. Varían las direcciones, la longitud de las escrituras, el presupuesto y el máximo de páginas. Se comprueban los 16 registros generales de cada CPU, RIP, EFLAGS, pasos, resultados guardados, cada byte de los intervalos y 256 bytes de guarda a ambos lados. Los intervalos son disjuntos y los resultados se comparan al detenerse todas las CPU. En el prototipo, TEST tras el incremento compartido dejaba AF dependiente del orden de llegada. La preparación usa CMP para fijar todas las banderas aritméticas antes de medir. El cuerpo de llenado procede intacto del huésped de Prime.

El [primer control corregido](evidencia/despues.txt) comprobó 64 semillas con el presupuesto visto por el llamador. El banco actual comprueba además los despachos internos de la 132.9, con los bloques ARM64 desactivados en la referencia. La prueba verifica el reparto de pasos y la memoria afectada. El arranque de Windows mide por separado rendimiento y cobertura.

La [campaña en Linux x86-64](evidencia/smp-x64.txt) completó 512 semillas, 2 048 ejecuciones y 1 536 comparaciones sin diferencias. Se verificaron 2 419 571 712 bytes de llenado y 4 726 784 bytes de guarda sumando los cuatro modos, incluidas las referencias. Se alcanzaron 64 páginas en una sola región.

En el [banco ARM64](evidencia/smp-arm64.txt) se repitieron las primeras 128 semillas en el equipo que luego arrancó la ISO. Se verificaron 581 829 632 bytes de llenado y 1 183 744 de guarda, sin diferencias en 384 comparaciones.

## Caso reducido

La [reducción](reducir.py) conserva las 16 vCPU y solo dos escritoras de una página alineada de 4 KiB cada una. En el anfitrión x86-64 se fijaron 512 pasos por llamada a la placa. En las 20 repeticiones de la 132.8 la segunda llamada consumió 767, un exceso de 255. La 132.9 pasó las 20 repeticiones sin superar el límite y sin diferencias en el estado final. El [resumen local](evidencia/reduccion.json) está separado de las campañas aleatorias.

Para repetirlo desde esta carpeta con los dos árboles de Prime ya reconstruidos, el primer comando debe detectar el exceso y devolver error.

```bash
bash una-pagina.sh "$PRIME_132_8" 20
bash una-pagina.sh "$PRIME_132_9" 20
```

## Windows 10

La [prueba ARM64](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49509410666) llegó al instalador en 86 min 30 s. La [comparación de once arranques](../w132/README.md) incluye las huellas, el procedimiento de cálculo y los límites de los resultados.
