# Órbita 2 · traductor propio de x86-64 a ARM64

Órbita compila regiones del invitado como un solo circuito nativo ARM64. Hay dos clases de región:

- **Bucle**: todos los bytes entre la cabeza y el salto hacia atrás, con sus ramas internas y sus accesos a memoria. Gira sin volver al despachador.
- **Trayectoria**: código cualquiera desde un RIP hasta el primer punto que Órbita no toma. Incluye pila, llamadas, RET y saltos indirectos. No tiene aristas hacia atrás.

Sale por tres motivos: el invitado abandona la región, se agota el presupuesto del turno en una arista hacia atrás, o la memoria se niega. En ese último caso el estado queda exactamente antes de la instrucción y el intérprete la repite.

No usa código del traductor por bloques (`x86_ether_arm64`): el decodificador, el análisis, el emisor y el almacén de código son nuevos y están en [x86_orbita.hpp](x86_orbita.hpp), sin dependencias del procesador virtual.

## Orden de las rutas

En una arista hacia atrás van primero las leyes que calculan el destino sin ejecutar (Laplace, Salto). Si ninguna puede, Órbita ejecuta el bucle entero. En el resto del código Órbita va delante del traductor por bloques: toma la trayectoria que empieza en el RIP actual y encadena la siguiente mientras quede presupuesto. Lo que Órbita no toma sigue hoy en el traductor por bloques.

Una trayectoria se corta a propósito antes de un salto directo hacia atrás y antes de cualquier instrucción SSE: las leyes reconocen esas instrucciones cuando las ejecuta el intérprete, y deben verlas antes que nadie.

## Qué traduce hoy

- Código de 64 bits con operandos de 8, 16, 32 y 64 bits, registros altos, memoria con base, índice, escala, desplazamiento, RIP relativo y prefijos FS y GS.
- MOV, MOVZX, MOVSX, MOVSXD, CDQE, CWDE, CDQ, CQO, LEA, XCHG entre registros, ADD, SUB, AND, OR, XOR, CMP, TEST, INC, DEC, NOT, NEG, SHL, SHR, SAR con cuenta inmediata, IMUL de dos y tres operandos, CMOVcc, SETcc, Jcc, JMP, NOP en todas sus formas y ENDBR64.
- PUSH, POP, LEAVE, RET, RET n, JMP indirecto, CALL directo e indirecto. Las llamadas de usuario con el códec activo y las del núcleo mientras se lee un WIM las hace el intérprete, porque ahí tienen un gancho.
- Condiciones que leen las banderas con las que se entró a la región.

## Qué no traduce todavía

- SSE y AVX (a propósito, ver arriba), ADC y SBB, BT y familia, rotaciones, desplazamientos por CL, MUL y DIV, instrucciones con LOCK o REP, PAUSE, STI, CLI, PUSHF.
- Regiones en modo de carriles de RAM (multihilo): ahí sigue el camino anterior.

## Medición en ARM64 real

Arranque de Linux (1.365 millones de pasos), corrida 4 del flujo. El resultado del invitado es idéntico en las diez corridas.

| Configuración | Un hilo | vCPU en hilos |
|---|---|---|
| Traductor por bloques solo | 75,7 s y 76,7 s | 84,9 s |
| Órbita delante y el de bloques detrás | 76,1 s y 76,1 s | 77,1 s |
| Órbita sola | 137,5 s y 99,4 s | 128,1 s |
| Ninguno de los dos | 184,8 s | no medido |

Órbita sola es entre 1,3 y 1,8 veces más lenta que el traductor por bloques, así que este no se retira todavía. Lo que falta, en orden de peso según el censo de cortes del diagnóstico:

1. El almacén de trayectorias es de mapeo directo: las colisiones recompilan (2,3 millones de compilaciones y 51 vaciados en un arranque).
2. Cada trayectoria retira 6 pasos de media y paga entrada y salida completas.
3. Instrucciones que cortan: BT y familia, rotaciones, LOCK CMPXCHG, PAUSE.

## Censo de cortes

El diagnóstico (`orbita.stops`) lista los bytes del invitado donde se cortan las trayectorias y cuántas veces se llegó a cada corte. `why`: 0 instrucción que Órbita no conoce, 1 salto hacia atrás, 2 condición sin banderas resueltas, 3 límite de tamaño.

## Banderas

Dentro de la órbita los saltos usan NZCV. Hacia afuera, la órbita deja el último registro aritmético, el último lógico o de desplazamiento, cuál fue el más reciente, y CF u OF ya calculados cuando la región tiene instrucciones que los conservan (INC, DEC, desplazamientos de más de un bit, IMUL). El procesador virtual las materializa con las mismas funciones del intérprete.

## Pruebas

- [oraculo.cpp](oraculo.cpp) genera programas al azar desde una representación propia, los codifica a bytes x86 y los interpreta sin usar el decodificador de Órbita. Compara registros, RIP, pasos, memoria, motivo de salida y las seis banderas.
- [cobertura.cpp](cobertura.cpp) mide qué parte de los bucles de un censo acepta Órbita y por qué rechaza el resto.

```bash
# En ARM64, o con compilador cruzado y qemu-user
g++ -std=c++17 -O2 oraculo.cpp -o oraculo && ./oraculo 60000
```

Resultado en ARM64 real: 300.000 programas (bucles y trayectorias), 194.892 compilados, 779.568 corridas, 112.718.076 pasos, 0 diferencias.

El oráculo encontró un error real: `41 90` es XCHG con R8, y Órbita lo leía como NOP. Con ese error el init de Linux fallaba.

## Montaje

[aplicar.sh](aplicar.sh) monta sobre el árbol restaurado de Salto 1.0 el Q3 siempre activo, el censo de bucles y Órbita, y fija la nueva revisión de Mundo X. El flujo [orbita.yml](../../.github/workflows/orbita.yml) corre el oráculo y un arranque de Linux con y sin Órbita en un ARM64 real, y compila la APK de Windows Reverse.

## Límites de la evidencia

- No hay todavía medición en teléfono ni con Windows.
- La memoria se pide por llamada; la lectura en línea de páginas residentes sigue pendiente.
- Las corridas con Órbita sola varían mucho entre sí (99 s y 137 s): hace falta repetirlas más veces.
