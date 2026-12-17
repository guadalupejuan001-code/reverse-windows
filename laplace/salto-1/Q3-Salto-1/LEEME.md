# La fruta del salto · Q3 y Laplace

**REVERSE Windows 132.15 · Salto 1.0 · Prototipo local del 17 de diciembre de 2026**

En un bucle de seis instrucciones x86-64 con 1,048,576 vueltas, Q3 con Salto tardó 0.059838 ms con turnos de 49,152 pasos. El mismo bucle tardó 0.600737 ms ejecutado por el procesador anfitrión. Salto terminó antes en las 45 parejas de ese tamaño. Con turnos de 64 y 8,192 pasos, el bucle nativo ganó las 45.

La ventaja proviene de cambiar el algoritmo. El tiempo físico de leer un dato nuevo o calcular un resultado sigue existiendo. El invitado necesita un estado correcto cada vez que el exterior puede observarlo. Si se demuestra que una parte del camino no tiene efectos observables intermedios, se puede calcular su destino.

[Explorar el ejemplo y los tiempos](La-fruta-del-salto-Q3.html) · [Resultados en CSV](resultados/resumen.csv) · [Núcleo del algoritmo](Prime/deps/mundo-X/pc-android/native/x86_salto.inc)

## Qué aporta esta versión

La base Q3 ya reconoce bucles de acarreo en modo largo. Su ruta CarryLoop::execute procesa los datos vuelta a vuelta y deja una vuelta al intérprete. Salto aprovecha el mismo decodificador y aplica diferencias finitas a enteros compuestos por dos registros. La decisión de saltar depende de los operandos actuales, incluso para un mismo código. La identidad de Newton y la aritmética modular son conocidas. Esta implementación combina esas técnicas con la comprobación del estado concreto y las condiciones de ejecución de Q3.

Con la opción de simulación x86 activa y Laplace conectado, Salto entra por Cpu::try_state_vector_batch. El control local Cpu::enable_salto(false) deja la ruta de Q3 anterior. La configuración general de Q3 sigue apagada de fábrica en esta base. El cambio está en el motor portátil y en los diagnósticos. Se conserva la versión de la aplicación.

## El ejemplo que se midió

Cada pareja de registros contiene un entero de 128 bits. A ocupa RDX y RAX, B ocupa R9 y R8, D ocupa R11 y R10. D permanece fijo. Primero se actualiza A. La siguiente suma actualiza B.

```asm
inicio:
    add rax, r8
    adc rdx, r9
    add r8, r10
    adc r9, r11
    sub rcx, 1
    jnz inicio
```

Los acarreos de la mitad baja pasan a la alta. Para n vueltas completas, con reducción módulo 2^128, se obtiene

```text
B(n) = B(0) + n D
A(n) = A(0) + n B(0) + n(n-1) D / 2
```

El término n(n−1)/2 cuenta cuántas veces aparece D en el total de A. Si se invierte el orden de las dos sumas cambia el resultado. El motor procesa las dependencias en el orden de las instrucciones y deduce los coeficientes. La fórmula específica del ejemplo solo aparece en el banco como control independiente.

## Por qué es exacto

1. El decodificador de Q3 reconoce un bloque de registros con contador independiente. Verifica el decremento, la comparación opcional y el destino del salto. El procesador vuelve a leer código ejecutable de una sola página. Salto pide además que la última rama tomada coincida con los bytes actuales y el cursor.
2. El nuevo código admite hasta seis pares ADD/ADC o SUB/SBB con ancho común de 32 o 64 bits por mitad. Las parejas destino deben ser idénticas o disjuntas. Una fuente mutable tiene que ser una pareja íntegra en su orden original. También admite dos operandos invariantes, incluidos inmediatos. Esto excluye, por ejemplo, leer durante el ADC la mitad baja que acaba de cambiar.
3. La vuelta sobre los datos define una aplicación afín F(x) = Mx + b en enteros módulo 2^64 o 2^128. El vector x contiene todas las parejas escritas. Se calcula d₁ = F(x) − x. Después se calcula dₖ₊₁ = (M − I)dₖ. A partir de la segunda diferencia las constantes desaparecen. La implementación acumula las modificaciones de cada operación sin construir M.
4. Si el vector completo dᵣ₊₁ es cero, todos los posteriores son cero por la misma relación lineal. La identidad binomial aplicada a la transformación afín en coordenadas homogéneas da Fⁿ(x) = x + Σ C(n,k)dₖ para k de 1 a r. La demostración vale para la entrada actual y para cualquier n admisible. Observar unos cuantos valores coincidentes por sí solo sería insuficiente. Si la séptima diferencia todavía es distinta de cero, el grado supera el límite admitido y Q3 sigue por la ruta anterior.
5. El cálculo de C(n,k) separa las potencias de dos. Los divisores impares relevantes son 3 y 5 y se usan sus inversos módulo 2^128. Así se evita dividir un producto previamente truncado. Los resultados para mitades de 32 bits se reducen a 64 bits y cada registro escrito queda extendido con ceros.
6. Se escoge n como el menor entre el contador actual y las vueltas completas que caben en el presupuesto. Hacen falta al menos ocho vueltas. Se comprueba el plazo antes de publicar. El último SUB o CMP determina las seis banderas aritméticas, y JNZ determina el RIP. Una llamada a la ALU de Q3 reconstruye esas banderas. Se contabilizan todas las instrucciones del tramo una sola vez. Las fracciones de vuelta se ejecutan por otras rutas.

Para un bloque de p pares, v destinos distintos y grado r, detectar las parejas mediante búsquedas lineales cuesta O(p·v). Las diferencias cuestan O((p+v)·(r+1)) operaciones de ancho fijo, con almacenamiento O(p+v). Esos límites son independientes de las vueltas representadas dentro de un turno. Cada nuevo turno vuelve a pagar la validación y el cálculo.

El motor exige las condiciones de ejecución de Q3. No proyecta un acceso a memoria, una instrucción de E/S ni una operación atómica. El límite de dispositivos y la entrega de interrupciones siguen en la placa. Salto respeta el presupuesto que la placa concede. El temporizador del anfitrión es un plazo cooperativo. No se alteraron los turnos del planificador, el acceso a dispositivos ni el reloj del invitado.

## Mediciones del bucle

Linux x86-64 en AMD EPYC 9V74, afinidad en la CPU lógica 2, GCC 14.2, C++17 y O3. PcMachine, bus de 256 bits, una vCPU en modo largo. Cada muestra usa una máquina nueva y las rutas invitadas comparten binario y entradas. Se alternó el orden entre Q3, Q3 con Salto y el bucle nativo. Se tomaron tres series de 15 muestras por tamaño con una adicional de calentamiento por serie y tamaño. No se restó el coste del cronómetro.

| Pasos por turno | Q3 (ms) | Q3 + Salto (ms) | Bucle nativo (ms) | Q3 / Salto | Nativo / Salto | Salto gana al nativo |
|---:|---:|---:|---:|---:|---:|---:|
| 64 | 283.412420 | 134.684290 | 0.590913 | 1.88× | 0.00447× | 0/45 |
| 8,190 | 26.435885 | 0.302246 | 0.593626 | 84.64× | 2.02× | 42/45 |
| 8,192 | 27.665693 | 1.127254 | 0.602440 | 24.12× | 0.54× | 0/45 |
| 49,152 | 25.683095 | 0.059838 | 0.600737 | 403.56× | 9.97× | 45/45 |

Los tiempos son medianas. Cada factor es la mediana de los cocientes emparejados. Los cuatro grupos favorecieron a Salto frente a Q3 en 45/45 parejas cada uno. La variación de carga del equipo puede cambiar estos tiempos. En los CSV, la columna first usa 0 para Q3, 1 para Salto y 2 para nativo.

- La función ensamblada contiene un bucle de 18 bytes. Se copian esos bytes del ejecutable anfitrión al invitado. Se cronometra desde la entrada a la ejecución invitada hasta HLT, incluidos los turnos. Quedan fuera la creación, la carga y la comparación. La función nativa carga y devuelve los registros y las banderas dentro de su intervalo.
- El invitado retira 6,291,457 instrucciones incluido HLT. Con 49,152 pasos por turno, Salto resuelve 6,291,450 en 128 lotes. Quedan seis instrucciones de reconocimiento y HLT. La cobertura es de este programa.
- 8,190 admite 1,365 vueltas completas. 8,192 deja dos instrucciones tras esas vueltas. El coste de llegar al próximo salto y recuperar la alineación puede superar el ahorro de pedir más pasos. El banco varía las concesiones de forma explícita y mantiene el número total de instrucciones.
- El control adicional con la fórmula nativa especializada en n = 2^20 tardó alrededor de 3.27 ns por cálculo para la serie de turnos grandes. Es la mediana del tiempo medio en bloques de 32,768 llamadas. Solo calcula los valores. Quedan fuera las banderas, la planificación y la contabilidad de la VM. El compilador pudo especializar el número de vueltas. La superioridad observada se refiere al bucle literal x86-64.

## Comprobaciones y cobertura

| Prueba | Resultado |
|---|---|
| Oráculo escalar independiente | 8,192 programas, 12,451,289 pasos proyectados, 0 diferencias |
| Matriz por cuadrados | 24 casos de grado seis, 103,079,112,528 pasos representados, 0 diferencias |
| Rechazos de Salto | 1,060 por plazo o tamaño y 13 por forma o plan inválido, sin publicar cambios |
| Dependencias cíclicas | 4 proyecciones y 4 retornos a Q3 según la entrada |
| Rama y banderas | 112 combinaciones de ancho, signo, SUB, CMP y JNZ |
| Cortes contra el intérprete | 9,927 estados comparados con 15 tamaños de turno, incluida una modificación externa de registro, 0 diferencias |
| Protecciones | Paso a paso, plazo vencido y edición del código comprobados |
| Regresión de Q3 | 8,192 programas de acarreo, banco de mezcla XOR y rotaciones, sin diferencias |

Los casos grandes se validaron elevando una matriz independiente. No se cronometraron cien mil millones de instrucciones individuales. El oráculo de Salto pasó con ASan y UBSan sin detección de fugas. La prueba de los cortes usa una modificación manual entre llamadas, sin inyectar una IRQ de hardware.

### Arranque y control

Se probaron tres configuraciones por medio con la simulación x86 desactivada, Q3 y Q3 con Salto. La prueba usa la sesión de Prime, 16 vCPU configuradas y solo el procesador de arranque activo.

- Una aplicación EFI sintética arrancó desde USB virtual, obtuvo el mapa, completó ExitBootServices y ejecutó la cadena. Salto resolvió 391,674 de los 393,126 pasos de esa cadena en 144 lotes, dentro de una ejecución de 466,932 pasos. Coincidieron los resultados con el cálculo de referencia, los registros comprobados, las banderas, el reloj, RIP y la pantalla.
- En la ISO incluida Invitado Prime 0.1, Salto resolvió 0 de 110,516 pasos. El bucle compatible no estaba presente en la ruta medida. Las ventanas de memoria de Q3 resolvieron 96,923 pasos. Coincidieron también 128 KiB de RAM revisados.
- El compilador repitió una advertencia previa de posible sobrelectura en qssd_usb_storage.hpp al copiar una respuesta USB de un byte. El código limita la longitud al tamaño del origen. Estas pruebas no reprodujeron el problema. No se cambió el controlador.

**Alcance.** No se midió una instalación de Windows 10, un procesador ARM64 ni 16 vCPU ejecutando el bucle en paralelo. No se compiló APK ni se publicó en GitHub. Para valorar su efecto en Windows haría falta medir los contadores de Salto dentro de ese arranque, con el mismo estado de entrada y los mismos hitos de salida.

## Reproducir en Linux x86-64

Usa Bash, GCC con C++17 y soporte de enteros de 128 bits, Python 3, cabeceras de OpenSSL y zlib, GNU coreutils, ASan y UBSan. Se requiere Git para reconstruir las revisiones locales. El script de pruebas trabaja sobre los archivos extraídos y genera los resultados en una carpeta separada. La variable CPU_BENCH es opcional.

```bash
sha256sum --quiet -c SHA256SUMS
python3 -B preparar.py
bash probar.sh oraculo
CPU_BENCH=2 bash probar.sh maquina
bash probar.sh control uefi
python3 -B pruebas/resumir.py resultados/muestras-*.csv
```

Elige una CPU disponible si la afinidad no permite la 2. Cada ejecución de probar.sh escribe en nueva-corrida. El directorio resultados conserva las muestras entregadas. El código de producción tiene una salida conservadora a Q3 si el compilador carece de enteros de 128 bits. El banco nativo usa el ABI System V de Linux x86-64.

## Archivos y procedencia

- Las fuentes completas están en Prime y sus dependencias. El núcleo es Prime/deps/mundo-X/pc-android/native/x86_salto.inc. El despacho está en x86_cpu.hpp. La telemetría de la sesión añade quantum_x86.salto_steps, salto_batches y salto_max_degree. El primero está incluido en projected_steps de StateVectorInterpreterStats. No debe sumarse otra vez.
- La base local Q3 de Invitado Prime 132.15 corresponde a Prime 760ea471 y Mundo X 8ba5eec8. Las revisiones locales de esta entrega son Prime 412f49b0 y Mundo X 02692f62. Los identificadores completos se guardan en origen/versiones.json. El directorio parches contiene los dos cambios sobre la base. Ya están aplicados a las fuentes.
- preparar.py restaura sin red los cinco árboles y comprueba las dependencias fijadas. Las revisiones son instantáneas locales, sin historial completo ni requisito de subirlas a un servidor.
