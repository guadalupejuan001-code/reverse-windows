# FRANKY 14 · Puerto Corsario

RDL sigue siendo Reverse D Linux v12. El número 14 de FRANKY identifica la compilación Android ARM64. El ZIP sirve para reconstruir la ISO y revisar las pruebas. Para usar la aplicación en el teléfono basta la APK y, en una instalación inicial, la imagen original de RDL v12.

## Si ya tienes Puerto Corsario 10, 11, 12 o 13

1. Guarda tus documentos. Dentro de RDL abre **Inicio → Apagar o reiniciar → Apagar la máquina**. Espera a que termine. La orden de Android **Apagar Linux** puede guardar una sesión suspendida. Si la tenías, puedes reanudarla y usar la opción de apagado de RDL.
2. Instala la APK 14 encima de **FRANKY QSSD Paralelo**. Conserva los datos de la aplicación. El QSSD está en esos datos.
3. Abre **Desktop** con control. Si ya se confirmó el arranque reducido de Puerto 10, 11, 12 o 13 y se reconoce su huella, FRANKY crea y verifica la nueva imagen de arranque en el primer inicio en frío. Reutiliza el sistema instalado. Para el primer ensayo elige 1280 × 720.
4. Si sigues viendo el escritorio anterior, se interrumpió la instalación o FRANKY pide el medio completo, guarda todo y usa **ISO** con la original de v12 y **RDL v12 · Puerto Corsario**. Reemplazar el medio puede descartar la sesión suspendida y las ventanas sin guardar. Los datos escritos al mismo QSSD permanecen.

La edición de Claude tiene otro identificador de aplicación y un almacenamiento privado distinto. Si usas esa edición, consérvala. No hay una migración automática de su disco privado a esta APK.

## Si empiezas con la ISO original

1. Instala la APK y pulsa **Instalar**. Elige la v12 original de 1.127.487.488 bytes. Selecciona **RDL v12 · Puerto Corsario**. Con **Usar ISO tal cual** se conserva el medio elegido como está.
2. Deja que el instalador cree su copia privada, monte el QSSD y alcance la consola. El sistema base ocupa 3.028.676.608 bytes. Reserva espacio adicional para la imagen, el arranque, el registro, tus documentos y las sesiones suspendidas. La imagen completa se conserva durante la comprobación de arranque reducido.
3. Para generar tu propia ISO actualizada en el teléfono, usa **Desktop → ⋮ → Guardar ISO de Puerto Corsario…**. Si la aplicación ya liberó la imagen grande, pedirá la original. La copia de arranque reducida por sí sola no contiene el sistema de archivos completo.

## Qué cambia en esta versión

- La edición 14 conserva el motor de la 13 y modifica dos scripts de RDL. El arranque comunica la identidad del proceso que dibuja la barra. Antes de abrir Xorg, la sesión comprueba su nombre, padre y momento de creación, y le pide que termine. El registro temporal solo dura durante ese arranque.
- El QSSD reconstruye una página proyectada ausente de la caché con una lectura acotada hasta el extremo de la instantánea. Valida el primer registro y sus datos antes de entregarlos. No cambiaron el formato del QSSD ni las órdenes de sincronización.
- El reloj de C06 conserva los 128 millones de pasos por segundo virtual. Usa aritmética entera equivalente y evita recorrer en varias consultas las vCPU que todavía no han recibido orden de arranque. Ninguna CPU queda desactivada por el cambio.
- Desktop conecta el selector VmBusPolicy de Prime a C06. Las leyes conjuntas de Mundo X y los trabajos independientes tienen prioridad. Cuando las vCPU necesitan el mismo bus, se comparan los dos mecanismos existentes en ventanas de 250 ms de trabajo. Cada ensayo sigue el orden A, B, B, A dos veces. La política decide por pasos retirados por segundo y exige una ventaja del 3 % para cambiar. Solo se contabilizan ventanas con actividad del bus. El diagnóstico incluye `terminal_bus_policy`. Una ventana del motor puede producir varios cambios de imagen o ninguno.
- Con la tarjeta PCI reverseGPU y el único framebuffer auxiliar simple-framebuffer.0, Xorg evita probar el segundo dispositivo como otra GPU. Esa configuración concreta no añade automáticamente otra GPU conectada mientras la sesión está abierta. Las demás topologías conservan el comportamiento anterior.

## El escritorio

- **Mi equipo** abre las unidades y **Mis archivos** abre la carpeta personal. **FRANKY** conserva el panel original. **Calculadora** abre galculator.
- **Puerto Corsario** se abre con doble clic, con el mando de la barra o con **Super + G**. El velero es Inicio. **Super + C** abre la calculadora si esa combinación estaba libre.
- La Papelera de PCManFM usa los recursos de GVfs. Desde el menú también se accede mediante **Papelera**. Los archivos siguen las reglas de borrado y recuperación del sistema.
- Se respeta la carpeta XDG de la cuenta x. El perfil guarda los ajustes que modifica en `~/.config/reverse/antes-puerto-v2/` y no vuelve a colocar los accesos después de que los quites.
- El cursor de Linux cambia según la aplicación y el gesto. Espera y progreso tienen 12 cuadros cada uno. Si quieres una referencia inmediata en el teléfono, en **Desktop** activa **⋮ → Mostrar cursor local**. En ese modo la guía del anfitrión puede adelantarse al cursor real de Linux o quedar algo desplazada por la aceleración PS/2. Desactívala si ves dos flechas. **Capturar ratón** envía desplazamientos relativos.

## Juegos sin conexión

El hub lleva sus imágenes, fuentes y juegos en la propia edición. También hay un HTML autónomo. Los favoritos, las notas, los récords y las partidas usan el almacenamiento local del navegador. Si cambias de navegador o de perfil no se transfieren automáticamente. Las sesiones que bloquean ese almacenamiento pueden perder el progreso al cerrarse.

| Juego | Cómo se juega |
| --- | --- |
| Estela roja | Pulsa Zarpar, esquiva las rocas y recoge doblones. Usa las flechas, A y D o los controles táctiles. Espacio o P pausa. |
| Isla oculta | Descubre casillas seguras. Usa clic derecho o el botón de bandera para marcar arrecifes. |
| Doble botín | Encuentra las ocho parejas. |
| Rumbo 2048 | Desliza o usa las flechas para unir las cargas. El puerto dorado duplica los puntos de una unión allí. |

En la biblioteca, las flechas eligen, Intro abre, F marca favorito y Esc vuelve. El mando estándar usa A, B y X cuando el navegador expone la API de mandos. El soporte físico del teléfono y el rendimiento de Epiphany en la máquina dependen del dispositivo y del sistema invitado.

## Generar la ISO en una computadora

Extrae el ZIP y conserva juntos `crear-iso.py` y `puerto.bin`. Con Python 3.9 o posterior ejecuta lo siguiente desde esa carpeta y ajusta la ruta del primer archivo.

```sh
python3 crear-iso.py /ruta/reverse-d-linux-v12.iso RDL-v12-Corsario-14.iso
```

Se comprueba la ISO de entrada y la de salida. Debes elegir un nombre de salida que todavía no exista. La actualización ocupa 4.608.138 bytes. Necesita los datos de tu v12 original. El resultado es una ISO completa de 1.199.013.888 bytes.

## Fuentes y reproducción

El parche acumulado se aplica a Prime en la base local `b1fb5167890f96f958506e0bf7dc4ac375a2f1f4`. El repositorio contenedor de referencia es guadalupejuan001-code/reverse-windows, rama franky/app-1, revisión `530ae4abdf7a471f7f01a7a0619cc40154bc8c2f`. Ambos identificadores corresponden a árboles distintos. Para una copia limpia de Prime y la ruta absoluta del kit en KIT, usa lo siguiente.

```sh
git apply --check "$KIT/FRANKY-14.patch"
git apply "$KIT/FRANKY-14.patch"
mkdir -p android/app/src/main/assets/linux
cp "$KIT/puerto.bin" android/app/src/main/assets/linux/
sha256sum -c "$KIT/fuentes.sha256"
```

En `fuentes-y-pruebas.tar.gz` se conservan los enlaces Xcursor. La capa completa está en `rdl12-desktop`. Para generar la imagen desde esa capa en un directorio de trabajo limpio, usa las rutas absolutas ORIGINAL y SALIDA y una carpeta SALIDA vacía.

```sh
python3 -B rdl14-xorg/armar_initrd.py "$ORIGINAL" "$SALIDA/initrd"
python3 -B rdl-live/armador/armar.py --original "$ORIGINAL" --initrd "$SALIDA/initrd" --arranque "$SALIDA/ARRANQUE.ISO" --completa "$SALIDA/puerto.iso"
python3 -B rdl-live/armador/validar.py --original "$ORIGINAL" --initrd "$SALIDA/initrd" --arranque "$SALIDA/ARRANQUE.ISO" --completa "$SALIDA/puerto.iso"
python3 -B rdl-importar/generar.py "$ORIGINAL" "$SALIDA/puerto.iso" "$SALIDA/puerto.bin"
```

El banco de pruebas conserva rutas del entorno de laboratorio. Adáptalas para repetir ensayos. Compilar la APK requiere además Prime, Mundo X, las dependencias de Android y una firma propia. No se incluyen claves privadas, el disco virtual ni la ISO original.

## Repetir las pruebas de almacenamiento

Extrae `fuentes-y-pruebas.tar.gz` y usa como directorio de trabajo la raíz extraída. Los siguientes programas requieren Linux con un compilador C++17, Java, Python, utilidades de sistema y un árbol de Prime con sus dependencias. PRIME señala la ruta absoluta de Prime con el parche 14 aplicado. El último argumento de medida-fija.sh elige un núcleo permitido por el anfitrión. En esta corrida se utilizó el 12.

```sh
export PRIME=/ruta/Prime
bash rdl13-qssd/regresion.sh
bash rdl13-qssd/run.sh "$PRIME"
bash rdl13-qssd/medida-fija.sh 12
JAVA_HOME=/ruta/jdk bash rdl13-bus/probar.sh "$PRIME"
```

La carpeta `rdl14-qssd` contiene un **experimento excluido de la APK**. No hace falta aplicarlo para instalar ni reproducir FRANKY 14. Trae su propio banco, código y resultados.

El archivo `rdl-run/banco/medir13.py` permite recalcular los hitos en segundos y milisegundos de las trazas. En la carpeta `rdl-run` ejecuta lo siguiente.

```sh
python3 -B banco/medir13.py final11 final12 final13 bus13 bus14
```

`final13` identifica la prueba intermedia de almacenamiento y reloj. `bus13` corresponde a la 13 con el selector de bus y `bus14` a la 14 con el traspaso de la pantalla corregido. El programa de banco usa la clase Java del proyecto desde una JVM de Linux. Para repetir el arranque hacen falta también los objetos del banco de Prime, un JDK, una instalación de laboratorio y el disco de prueba. No abras un QSSD que esté en uso.
