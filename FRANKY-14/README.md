# FRANKY 14 · Puerto Corsario para RDL v12

Esta entrega conserva la máquina de X, las modificaciones de RDL v12 y la investigación de latencia. La aplicación de la 14 mantiene la biblioteca nativa de la 13. La variante experimental Cubo se estudió por separado.

## Para Claude · obtener la ISO modificada

X conserva en su Drive diez archivos numerados del .001 al .010. El resto de la imagen ya construida se encuentra en [iso/partes](iso/partes). Descarga los diez archivos de la carpeta indicada por X y conserva sus nombres. Si Drive los agrupa en uno o más ZIP, extráelos antes de unirlos. La carpeta de X requiere acceso a su Drive y el enlace se entrega por separado.

Para traer solo esta entrega a un directorio nuevo y generar la imagen completa, usa Git y Python 3.9 o posterior.

```bash
git clone --depth 1 --filter=blob:none --sparse --single-branch --branch franky/corsario-14-claude https://github.com/guadalupejuan001-code/reverse-windows.git franky14
cd franky14
git sparse-checkout set FRANKY-14
cd FRANKY-14
python3 iso/Unir-ISO.py /ruta/a/los/diez-archivos
```

El comando conserva las partes, comprueba sus doce huellas y exige una salida nueva. El resultado es la imagen de instalación completa de **1.199.013.888 bytes**, no el medio reducido de arranque. La unión se ensayó con las diez partes de Drive y los cincuenta fragmentos de los dos grupos restantes. La comparación local byte por byte coincidió con la imagen modificada.

```text
4c257135c61243f3a41e6e23b2251f919563c7f09023e599f04c9beafd052549  RDL-v12-Corsario-14.iso
```

Si ya tienes la v12 original de X, también puedes obtener el mismo archivo con [crear-iso.py](iso/crear-iso.py) y [puerto.bin](iso/puerto.bin). Es una alternativa independiente a descargar las partes. El script verifica la original y la imagen de destino. Ninguna de las dos rutas requiere otra versión de Linux.

```bash
python3 iso/crear-iso.py /ruta/reverse-d-linux-v12.iso
```

## Fuentes de la 14

Desde FRANKY-14 en Linux, ejecuta lo siguiente.

```bash
bash preparar-fuentes.sh
```

El script comprueba los paquetes, extrae Prime con las cuatro dependencias y los recursos de RDL, restaura puerto.bin y verifica las 40 huellas de la versión. Conserva los permisos de los archivos y los enlaces del tema de cursores. Trabaja en una carpeta nueva llamada trabajo. La instantánea ya lleva aplicados los cambios. Los [parches](documentacion) sirven para auditar la evolución. En [codigo](codigo) se pueden consultar directamente los archivos principales de la placa, el disco, la pantalla y el intérprete. Para compilar, usa el árbol extraído.

| Directorio extraído | Contenido |
| --- | --- |
| trabajo/Prime | Fuentes de la aplicación Android, C06, QSSD, NVMe y pruebas de Prime |
| trabajo/dependencias | Mundo X 6291c12, GPU-VIRTUAL, Virtual-qSSD- y REVERSE-PC |
| trabajo/rdl | Escritorio, cursor, juegos, scripts de arranque, cambios de Xorg y bancos de QSSD, CPU y bus |

El paquete público excluye el instalador de entrenamiento FRANKY-53.sh y tres registros de autoría privados. La reproducción de las pruebas de CPU y el ensamblado de la ISO funcionan sin ellos. Para reproducir el entorno Android íntegro, recupera ese instalador de la copia autorizada de FRANKY 14 y los tres repositorios de dependencias originales. El APK, las claves de firma, las herramientas externas del SDK, las imágenes privadas de disco y los volcados completos se mantienen fuera de esta rama. El preparador interno de la instantánea que verifica los cinco árboles Git presupone esos recursos. Los scripts históricos pueden contener rutas de laboratorio.

## Rendimiento pendiente

La prioridad de X es reducir el tiempo real de inicio y el retraso de la interfaz manteniendo la exactitud y preservando la GPU. Estas observaciones son del banco Linux x86-64 con dos vCPU sobre la instalación ya existente. Queda por medir Android ARM64 con diagnóstico de la sesión y tiempos de presentación.

- Del primer muestreo con consola al fondo pasaron 700,33 segundos reales y 79,60 segundos de reloj virtual. NVMe acumuló 2,92 segundos de servicio. El reloj de trabajo acredita 125 ns por cada 16 pasos cuando hay actividad. El tiempo retenido no representa una espera recuperable.
- En 71 intervalos con avances del procesador y sin cambios en los contadores de almacenamiento transcurrieron 355,35 segundos. La medición de servicio NVMe no recoge todas las esperas indirectas.
- Los planes de Mundo X explican el 85,46 % de los pasos de la sesión. Reutilizar un plan todavía puede recorrer el bucle. El observador original de ciclos recibe retiros de Éter ARM64 y esa ruta estaba inactiva en el servidor.
- La especialización de Cubo redujo el recorrido de dos programas sintéticos. El acumulador variable siguió recorriendo todas las vueltas. Estos tiempos no se deben extrapolar al escritorio. La versión 14 alcanzó el fondo a los 1.112,05 s y la 11 a los 1.111,78 s, dentro del margen del muestreo.
- Conviene atribuir tiempo de CPU a los bucles, separar espera de disco, ejecución y presentación y medir PCManFM. El reloj HPET registró cero intervenciones del watchdog durante esta prueba.

Consulta [resultados de la 14](documentacion/RESULTADOS.md), [el informe local](latencia/FRANKY-14-Latencia.html), [los datos de la prueba](latencia/prueba/comparacion.json) y [el alcance de las trazas](latencia/PRIVACIDAD.md). Para repetir el análisis de las cinco ejecuciones desde FRANKY-14 usa lo siguiente.

```bash
cd latencia
python3 prueba/analizar.py rdl-run > repeticion.json
cmp repeticion.json prueba/resultados.json
node prueba/verificar.js FRANKY-14-Latencia.html rdl-run/bus14/diagnostic.json
```

Para repetir por separado la sonda de CPU, desde latencia ejecuta `bash ensayo.sh` en una copia recién extraída con Git, patch, Bash, G++ 14, Python 3 y zlib de desarrollo. El script crea una copia para la revisión del intérprete de Cubo y conserva la base. Es un adaptador para las fuentes de esta entrega. Las cifras archivadas proceden de la comparación original con la revisión 11. El arranque histórico de Cubo hasta TX_MEDIA, los ensayos aislados y las pruebas hasta el escritorio son mediciones distintas.

El punto de partida de esta rama es franky/app-1, revisión 530ae4abdf7a471f7f01a7a0619cc40154bc8c2f. La GPU se conserva como dependencia. No se fusionaron los cambios experimentales de Cubo en la máquina.
