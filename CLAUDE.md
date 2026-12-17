# REVERSE Windows 132.15 · Entrega para Claude

## Fruta del Salto 1.0 · Q3 y Laplace

Para instalar, probar o modificar Salto en esta rama, empieza por la [guía de instalación y desarrollo](laplace/salto-1/README.md). El [árbol editable de Salto 1.0](laplace/salto-1/Q3-Salto-1/) incluye Prime, Mundo X, las demás dependencias, los bancos y sus resultados. Sigue la guía para restaurar las cinco revisiones en una copia de trabajo. El [proyector de Salto](laplace/salto-1/Q3-Salto-1/Prime/deps/mundo-X/pc-android/native/x86_salto.inc) y el [oráculo independiente](laplace/salto-1/Q3-Salto-1/pruebas/oraculo.cpp) son los dos puntos de entrada para ampliar el algoritmo.

## Entrega anterior de los 16 carriles

La versión que se probó el 16 de diciembre de 2026 está en [laplace-132.15](laplace-132.15/). La raíz conserva la base histórica de la rama `test/revision-132-k-cpu` en `334c0b56c1be4f609803132588d8eb818bb2c095`. En particular, el archivo de la placa que corresponde a la prueba es [laplace-132.15/Prime/src/c06_motherboard.hpp](laplace-132.15/Prime/src/c06_motherboard.hpp).

## Primera comprobación sin descargar componentes

Desde la raíz del repositorio, en Linux con Python 3.11+, Git, Bash, g++ y zlib, ejecutar lo siguiente.

```bash
cd laplace-132.15
python3 -B preparar.py --solo-banco
bash bench/unit.sh borde "$PWD/bench/borde.cpp"
```

La prueba de borde debe indicar `PAGE_BOUNDARY_PASS`, 2.304 estados, 144 transiciones, máscara 65535 y barreras conservadas. Para ejecutar el resto del banco se puede usar `bash bench/regresion.sh`. Para una reconstrucción completa con las dependencias Git verificadas, ejecutar `python3 -B preparar.py --destino trabajo-completo` desde la misma carpeta. Los dos modos usan directorios nuevos. El procedimiento de la ISO y la afinidad de las CPU están en [INTEGRACION.md](laplace-132.15/INTEGRACION.md).

## Dónde continuar

| Área | Punto de entrada |
|---|---|
| Coordinación y contadores | [run_threaded_smp y run_joint_law](laplace-132.15/Prime/src/c06_motherboard.hpp) y [AndroidBootSession](laplace-132.15/Prime/src/android_boot_session.hpp) |
| Ley común de las columnas | [x86_laplace_lanes.inc](laplace-132.15/componentes/mundo-X/pc-android/native/x86_laplace_lanes.inc) y [plan.hpp](laplace-132.15/componentes/mundo-X/native/include/mundo_x/laplace/plan.hpp) |
| Segunda fase y memoria | [x86_laplace_frontier.inc](laplace-132.15/componentes/mundo-X/pc-android/native/x86_laplace_frontier.inc), [x86_cpu.hpp](laplace-132.15/componentes/mundo-X/pc-android/native/x86_cpu.hpp) y [x86_streaming_zero_loop.inc](laplace-132.15/componentes/mundo-X/pc-android/native/x86_streaming_zero_loop.inc) |
| Causa de los 108.332 intentos sin retiro | [Diagnóstico y límites de la evidencia](laplace-132.15/DIAGNOSTICO.md) |
| Pruebas y métricas | [Pruebas diferenciales](laplace-132.15/PRUEBAS.md), [resultados de la ISO](laplace-132.15/LEEME.md) y [banco](laplace-132.15/bench/) |

Las carpetas permanentes son `Prime/`, `componentes/`, `bench/` y las de evidencia dentro de `laplace-132.15/`. Una vez preparado el banco, A queda en `base/` y B en `lab/Prime/`. Son copias de trabajo locales. Se pueden ensayar cambios sobre B y conservar A para la comparación. Para registrar mejoras en Git, trasladar las fuentes modificadas a las carpetas permanentes y revisar las huellas y los parches que cambien. Los identificadores de la versión medida y los resultados originales se conservan como referencia.

## Qué quedó demostrado y qué falta

- En la ISO de Windows 10 22H2 es-MX se observaron 74.450 transiciones conjuntas y 71.108.530 pasos agrupados, el 0,45 % del total. Las 16 vCPU participaron en distintos momentos. El mayor grupo real reunió 13. Se comprobó el ancho 16 en el banco dirigido.
- El filtro común por RIP siguió sin aceptar grupos en el arranque final. La segunda fase recuperó principalmente rellenos SIMD. Las dos fases pueden consultar una misma oportunidad. El diagnóstico original del teléfono carecía de motivos individuales de rechazo.
- La primera muestra de CPL3 llegó 68,427 s antes con coordinación adaptativa. Con el coordinador fijo y una sola CPU del anfitrión, B tardó 105,567 s más en llegar a 3.600 millones de pasos. De esa diferencia, 91,330 s ya se habían acumulado al iniciar las 16 vCPU. Conviene repetir en orden alternado e intercambiar las afinidades, midiendo aparte el tramo tras SMP16 y el tiempo de CPU. [Serie adaptativa](laplace-132.15/iso/final/comparacion.csv) · [Serie fija](laplace-132.15/iso/fijo/comparacion.csv).
- Se alcanzó `windows_userspace` en la compilación 19041. Las dos capturas finales aún muestran el logotipo de Windows. Quedan por verificar la pantalla de Setup y el rendimiento ARM64 en un teléfono.
- Laplace decide antes del reparto ordinario. El mutex sigue protegiendo el bus compartido. Al ampliar la cobertura, comprobar con el intérprete el estado por vCPU, RIP, banderas, memoria, interrupciones, excepciones y orden de los accesos. Las atómicas, las barreras y la E/S conservan sus límites. Los pasos proyectados y los bytes lógicos miden trabajo del huésped. El coste del anfitrión se mide por separado.
