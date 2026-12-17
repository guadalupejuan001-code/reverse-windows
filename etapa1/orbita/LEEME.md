# Órbita · traductor propio de bucles x86-64 a ARM64

Órbita toma un bucle entero del invitado (todos los bytes entre la cabeza y el salto hacia atrás, con sus ramas internas y sus accesos a memoria) y lo compila como un solo circuito nativo ARM64. El bucle gira sin volver al despachador. Sale de órbita por tres motivos: el invitado abandona la región, se agota el presupuesto del turno en una arista hacia atrás, o la memoria se niega. En ese último caso el estado queda exactamente antes de la instrucción y el intérprete la repite.

No usa código del traductor por bloques (`x86_ether_arm64`): el decodificador, el análisis y el emisor son nuevos y están en [x86_orbita.hpp](x86_orbita.hpp), sin dependencias del procesador virtual.

## Orden de las rutas

En una arista hacia atrás van primero las leyes que calculan el destino sin ejecutar (Laplace, Salto). Si ninguna puede demostrar la fórmula, Órbita ejecuta el bucle entero en nativo. El traductor por bloques queda para el código que no es un bucle corto.

## Qué traduce hoy

- Código de 64 bits con operandos de 8, 16, 32 y 64 bits, registros altos (AH, CH, DH, BH) y memoria con base, índice, escala, desplazamiento y RIP relativo.
- MOV, MOVZX, MOVSX, MOVSXD, CDQE, CWDE, LEA, ADD, SUB, AND, OR, XOR, CMP, TEST, INC, DEC, NOT, NEG, SHL, SHR, SAR con cuenta inmediata, IMUL de dos y tres operandos, Jcc y JMP.
- Regiones de hasta 256 bytes y 80 instrucciones, con ramas internas y varias salidas.

## Qué no traduce todavía

- Código que no es un bucle, CALL, RET, PUSH y POP.
- SSE y AVX, ADC y SBB, BT y familia, CMOVcc y SETcc, prefijos REP, LOCK y de segmento.
- Regiones en modo de carriles de RAM (multihilo): ahí sigue el camino anterior.

## Banderas

Dentro de la órbita los saltos usan NZCV. Hacia afuera, la órbita deja el último registro aritmético, el último lógico o de desplazamiento, cuál fue el más reciente, y CF u OF ya calculados cuando la región tiene instrucciones que los conservan (INC, DEC, desplazamientos de más de un bit, IMUL). El procesador virtual las materializa con las mismas funciones del intérprete.

## Pruebas

- [oraculo.cpp](oraculo.cpp) genera programas al azar desde una representación propia, los codifica a bytes x86 y los interpreta sin usar el decodificador de Órbita. Compara registros, RIP, pasos, memoria, motivo de salida y las seis banderas.
- [cobertura.cpp](cobertura.cpp) mide qué parte de los bucles de un censo acepta Órbita y por qué rechaza el resto.

```bash
# En ARM64, o con compilador cruzado y qemu-user
g++ -std=c++17 -O2 oraculo.cpp -o oraculo && ./oraculo 60000
```

Resultado local (ARM64 emulado): 60.000 programas, 28.968 compilados, 115.872 corridas, 62.763.921 pasos, 0 diferencias. Tres errores plantados a propósito en el emisor fueron detectados.

Cobertura sobre el censo de un arranque de Linux (cuerpos rectos): 94,3 % del peso aceptado.

## Montaje

[aplicar.sh](aplicar.sh) monta sobre el árbol restaurado de Salto 1.0 el Q3 siempre activo, el censo de bucles y Órbita, y fija la nueva revisión de Mundo X. El flujo [orbita.yml](../../.github/workflows/orbita.yml) corre el oráculo y un arranque de Linux con y sin Órbita en un ARM64 real, y compila la APK de Windows Reverse.

## Límites de la evidencia

- No hay todavía medición en teléfono ni con Windows.
- En el modo de órbita la memoria se pide por llamada; la lectura en línea de páginas residentes es el siguiente paso de velocidad.
