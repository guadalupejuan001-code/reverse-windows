# REVERSE Windows · Laplace 132.9

**La placa respetó el presupuesto y recuperó el llenado por regiones. La meta del 90 % sigue pendiente.** En la primera pantalla de idioma se acreditaron 7,349,739,684 de 38,716,016,091 pasos, el 18.983719 %. Faltaron 27,494,674,798 pasos directos para alcanzar la meta en esta corrida.

[Windows10-Laplace132-Pruebas.zip](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49546324534/artifacts/16882832130) · [Resultados exactos](evidencia/resultados.json) · [Implementación de la placa](../w132i/) · [Ejecución que comprobó las evidencias](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49546324534)

El ZIP incluye el visor autónomo `Windows10-Laplace132.html`, los once archivos originales de arranque, las pantallas, los estados completos, los parches y un verificador para Python 3.9 o posterior. GitHub conserva el archivo hasta el 14 de enero de 2027 según su metadato de expiración. La huella SHA-256 del ZIP es `bb705f000d1836e3128bb6934dceaed174972b1ccfb267ffc88c3bb3e1a731fb`.

## Resultados al primer instalador

| Versión y prueba | Salida UEFI | Modo usuario | Instalador | Pasos | Directos | Cobertura |
|---|---:|---:|---:|---:|---:|---:|
| [130](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49412785610) | 02:40 | 20:30 | 80:30 | 38,914,413,664 | 5,427,882,249 | 13.948 % |
| [131 · perfil](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49467185131) | 02:54 | 22:15 | 87:30 | 39,676,039,888 | 5,258,219,468 | 13.253 % |
| [132.1](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49469112101) | 02:46 | 20:44 | 80:30 | 39,071,189,646 | 5,420,252,940 | 13.873 % |
| [132.2](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49471074273) | 01:58 | 12:57 | 47:30 | 37,576,609,457 | 5,794,553,364 | 15.421 % |
| [132.3](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49472654002) | 02:48 | 21:19 | 81:30 | 38,527,584,144 | 6,486,728,608 | 16.837 % |
| [132.4](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49474775179) | 02:49 | 20:43 | 76:30 | 37,665,891,697 | 6,685,843,953 | 17.750 % |
| [132.5](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49477215359) | 01:55 | 12:26 | 48:30 | 37,583,264,251 | 6,521,972,450 | 17.353 % |
| [132.6](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49478464387) | 02:51 | 22:17 | 85:30 | 38,672,170,018 | 6,769,050,377 | 17.504 % |
| [132.7](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49491770147) | 03:07 | 38:30 | 109:30 | 37,766,717,030 | 3,181,496,166 | 8.424 % |
| [132.8](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49507673328) | 02:55 | 23:30 | 87:30 | 39,491,171,265 | 7,511,720,051 | 19.021 % |
| [132.9](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49509410666) | 02:50 | 22:24 | 86:30 | 38,716,016,091 | 7,349,739,684 | 18.984 % |

Los tiempos acumulados en minutos y segundos se muestran sin fracciones. La 132.9 salió de UEFI a los 170.446 s. La captura c0024 detectó el modo usuario a los 1,344.725 s. La c0089 mostró las opciones del instalador a los 5,190 s. Los contadores de cierre de la VM incluyen trabajo posterior a esa primera pantalla. Por ejemplo, la última lectura de inducción fue de 28,120 intentos, frente a los 28,118 de la primera pantalla.

La medición termina antes de instalar Windows en el disco. Se usó la misma ISO de Windows 10 22H2 x64 es-MX de 5,827,438,592 bytes en modo de solo lectura, 16 vCPU y un bus de RAM de 512 bits. El SHA-256 del medio es `bf02c401644a4a9249ee206faa9fd1691f4ec18bb37a9ea4ffe5c010dc147492`. Cada ensayo corrió en un anfitrión ARM64 de GitHub, con observaciones periódicas de unos 60 segundos. La 131 lleva instrumentación de perfiles. Una sola corrida por versión no separa el efecto del anfitrión, la planificación de Windows y el cambio de código. El rendimiento en el teléfono queda por medir. La APK 130 publicada y la rama principal permanecen intactas.

## Qué se recuperó

La 132.7 añadió respuestas de Laplace a los enlaces internos de Éter. También introdujo una segunda decisión de reparto en la placa, que podía aplazar el grupo durante 64 rondas, mientras el coordinador carecía de la misma capacidad de extender el llenado que los trabajadores. Se registraron 5,246,336 rondas aplazadas hasta el instalador. La [132.8](../w132h/) dejó la selección al controlador de sesión y permitió ampliar el llenado en el coordinador con las cuotas de las otras CPU reservadas.

El [fuzzing de la placa](../w132i/README.md) reveló otro fallo en los trabajadores. En el caso original de la semilla 1328002 se retiraron 57,562 pasos con un límite de 52,248. La [corrección de la 132.9](../w132i/prime.patch) reserva una cuota por vCPU y comparte un solo saldo para las ampliaciones, protegido por el bloqueo del bus. Se conservan los límites de interrupción, el tope de 64 páginas y la validación de memoria. El fallo se reprodujo en el banco. Las revisiones anteriores carecían de contadores para medirlo dentro de Windows.

| Revisión | Ceros por región | Otros directos | Pasos con varios trabajadores | Rondas aplazadas |
|---|---:|---:|---:|---:|
| 132.6 | 5,135,770,739 | 1,633,279,638 | 18,801,312,830 | 0 |
| 132.7 | 915,666,400 | 2,265,829,766 | 901,199,869 | 5,246,336 |
| 132.8 | 5,191,852,424 | 2,319,867,627 | 15,754,162,982 | 0 |
| 132.9 | 5,228,014,253 | 2,121,725,431 | 19,865,438,203 | 0 |

La 132.9 llegó 23 minutos antes que la 132.7 y un minuto después de la 132.6. Recuperó 4,312,347,853 pasos directos de llenado respecto a la 132.7, mientras el resto de los directos cayó 144,104,335. Frente a la 132.6 ganó 488,445,793 pasos directos fuera del llenado. La cobertura de la 132.8 superó por 0.038 puntos la de la 132.9, aunque la 132.8 conservaba el fallo de presupuesto.

Desde el inicio hasta la primera captura del instalador de la 132.9 hubo 351,965 ampliaciones de trabajadores y 16,101 del coordinador, que suman 368,066. Las 91 capturas de la corrida, incluido el cierre, mantuvieron los contadores de exceso en cero. El trabajo repartido y las ampliaciones ya pertenecen a la ejecución contabilizada.

## Comparación con las capturas anteriores

Se tomó el corte más cercano a 24,570,000,000 pasos, sin interpolar. El ZIP contiene las filas completas en `progreso.csv`.

| Versión | Tiempo | Pasos observados | Directos | Sustituciones |
|---|---:|---:|---:|---:|
| 132.6 | 46:30 | 24,581,804,587 | 6,450,491,098 | 4,165,602 |
| 132.7 | 64:30 | 24,564,414,403 | 2,498,096,604 | 16,642,649 |
| 132.8 | 46:30 | 24,485,101,723 | 6,837,403,216 | 15,632,400 |
| 132.9 | 46:30 | 24,742,221,036 | 6,741,703,607 | 15,965,844 |

## Qué cuenta para el 90 %

El denominador incluye todos los pasos de las 16 vCPU desde el firmware. Se verificó su igualdad con el reloj de la prueba y la suma de rutas. El numerador conserva cuatro vías disjuntas. Quedan fuera la traducción por sí sola, los recorridos internos y los pasos hipotéticos de una descompresión convencional.

| Vía acreditada en la 132.9 | Pasos |
|---|---:|
| Leyes confirmadas sin recorrido, incluidos los ceros | 5,609,979,504 |
| Sustituciones de registros | 32,991,066 |
| Exclusiones de búsqueda | 578,500,888 |
| Reutilización de resultados de bloques validados | 1,128,268,226 |
| Total | 7,349,739,684 |

Las 16 vCPU registraron respuestas. Dentro de los directos hay 486,507,513 pasos de cadenas de Éter, de los cuales 284,990,959 proceden de enlaces interiores. La ley de desplazamientos aportó 1,279,445 pasos. El códec informó 3,048 bloques WIM y 93,322,057 bytes, sin discrepancias ni invalidaciones registradas.

## El límite actual de Laplace

El [compositor](cpu.patch) usa cuatro transiciones para proponer recurrencias polinómicas y exige una prueba de equivalencia del grafo antes de aplicarlas. La última vuelta materializa el estado de las banderas y del salto. Los 28,118 intentos de inducción polinómica hasta el instalador aportaron cero pasos en Windows. Las sustituciones, los desplazamientos y la reutilización son mecanismos distintos.

Los ceros por región representan el 71.13 % del numerador. Al excluirlos de ambos lados, la cobertura fue del 6.34 %. El tramo desde la entrada en modo usuario al instalador alcanzó el 4.83 %. Quedaron 31,366,276,407 pasos sin acreditar.

| Ruta pendiente | Pasos |
|---|---:|
| Traducción, mínimo | 19,220,475,448 |
| Operaciones agrupadas, mínimo | 9,499,666,294 |
| Intérprete | 2,642,970,196 |
| Sin separar entre traducción y lotes | 3,161,421 |
| Otros | 3,048 |

En lógica y registros hay 9,943,021,913 pasos traducidos en bloques sin cierre que no saltan a su propio inicio. Esa clasificación se solapa con la tabla anterior. Si esos bloques quedaran intactos y se resolviera todo lo demás, el máximo de esta traza sería 74.32 %. Para llegar al 90 % haría falta resolver al menos 6,071,420,304 de esos pasos aun en ese escenario ideal. El siguiente problema concreto es demostrar el efecto combinado de rutas que cruzan varios bloques, conservando el orden de accesos, las excepciones y los puntos de interrupción.

## Comprobaciones y reproducción

- La [prueba de Mundo X](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49492193996) cubrió 60,000 comparaciones y 1,063,042 turnos de cadenas sin diferencias. Las revisiones 132.7 a 132.9 usan Mundo X `c9d6669fe5dc9e3616902599d0a12a4d61f818a3`.
- En la placa, 512 semillas x86-64 y la repetición de las primeras 128 en ARM64 dieron 1,920 comparaciones y cero diferencias. El [caso reducido](../w132i/una-pagina.sh) usó dos vCPU escritoras y una página por escritora.
- El [flujo de Windows](https://github.com/guadalupejuan001-code/reverse-windows/blob/1b6131f354748944206944bfb7c87debb05c96c6/.github/workflows/w132-iso.yml) reconstruye el árbol de Prime `9741b874c9e04d89c95b0462295f93c66dd419f3` y verifica la ISO antes de arrancar.
- El [constructor del informe](https://github.com/guadalupejuan001-code/reverse-windows/blob/cf8756f774ac08c20bd8b81a09719676af5fa3df/.github/workflows/informe-132.yml) contrastó 921 capturas, 128 imágenes distintas, las 14 familias y diez series del control de descompresión. Abrió el visor a 360 y 1,280 píxeles. Las huellas de los ensayos se incluyen en [origen.json](../w132i/informe/origen.json).

Con el ZIP descomprimido se puede volver a calcular el informe sin conexión desde su directorio raíz.

```bash
python3 verificar.py
```
