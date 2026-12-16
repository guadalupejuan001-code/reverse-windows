# Diagnóstico del arranque: diseño y límites

Este trabajo parte de la fuente exacta **0.8.0-esp.12.8-qram256 / código 49**:
Prime `0e2df41ed45dd329453fc147cfe3b44886b0f5ea` y Mundo X
`0a1f905f5913f7138505c4dd3250e0da4cdc54e2`. Los cinco repositorios se
restauraron desde los bundles verificados de esa entrega. No se reemplazó
ningún checkout anterior. El manifiesto de la entrega nueva fija las revisiones
efectivamente compiladas; estas referencias describen la base, no la APK nueva.

## Qué faltaba en esp.12.8

`windows_halt_diagnostic.hpp` ya leía KiBugCheckData y HalpShutdownContext,
pero solo cuando el RIP estaba en los 156 bytes de HaliHaltSystem de una imagen
concreta. Verificaba tres firmas de instrucciones y devolvía cuatro campos
resumidos. Por tanto, un `windows_halt.read_success=false` no demostraba la
ausencia de un bugcheck: también significaba que no se encontró ese RIP,
fallaron las firmas o no pudieron leerse los globales. No había dirección
efectiva, identidad PE/RSDS, CR3 ni causa diferenciada del fallo en ese objeto.

La revisión histórica solicitada, Mundo X
`7f82c90460c46674d7c0b26952637d88cad0ce76`, contiene `translate<true>` y
`capture_interrupt_origin()`. Se inspeccionó ese archivo y la revisión actual.
La variante `true` evita las escrituras de Accessed/Dirty, el llenado del TLB
y la publicación de fallos arquitectónicos, pero sus lectores ordinarios
pueden tocar métricas, cachés o reconstrucción de RAM. La ruta nueva de
diagnóstico usa un lector físico específico; no ejecuta accesos MMIO ni usa
las excepciones del invitado para comunicar errores de inspección.

## Identidad del kernel y KASLR

Las direcciones de esp.12.5 son una referencia para pruebas:

| Elemento | Valor de esa sesión |
|---|---|
| Base cargada | `FFFFF80446400000` |
| CR3 | `00000000001AD000` |
| KiBugCheckData | `FFFFF8044702B340`, 40 bytes |
| HalpShutdownContext | `FFFFF8044704AE3C`, 4 bytes |

Restar esa base produce RVA `0xC2B340` y `0xC4AE3C`. El código de producción
contiene esos desplazamientos asociados a una identidad, sin fijar la base
histórica ni el CR3 histórico.

Se contrastaron el PE y el PDB disponibles localmente. Identidad admitida:

| Campo | Valor |
|---|---|
| Arquitectura PE | AMD64, `0x8664`, PE32+ |
| PE TimeDateStamp | `0xF71F414A` |
| SizeOfImage | `0x01046000` |
| PE checksum | `0x00A6A325` |
| RSDS GUID | `89284d0c-a6ac-c827-4b9a-44bd5af9290b` |
| RSDS age en PE | 1 |
| PDB de referencia | `ntkrnlmp.pdb`, imagen 19041.2965 |
| SHA-256 PE de referencia | `eace65a06bab6b67461ed29783cde9367c3ddd2a31b2594c59d22d77460d4f4b` |
| SHA-256 PDB de referencia | `f55fb264ac31f92a86d159e72ea8053a5df3f646b1287c10f37f4638f8ec2170` |

El PDB guardado presenta age 5 en su stream de información y 1 en DBI. El
verificador conserva ambos datos y la captura comprueba el RSDS de la imagen
cargada, cuyo age es 1. No sustituye una identidad de PE por una etiqueta de
versión Android. Los binarios de Microsoft no forman parte del paquete.

La búsqueda prueba LSTAR, los manejadores IDT 0/14, el candidato derivado de
HaliHaltSystem y un recorrido limitado de cabeceras detrás del RIP. Para cada
candidato lee PE/CodeView a través de las tablas del propio invitado. Nunca
usa `OptionalHeader.ImageBase` como prueba de la base cargada. Una imagen
desconocida, cabecera paginada fuera o identidad distinta produce un motivo de
resolución fallida. Añadir otro kernel exige un perfil contrastado con sus
símbolos. No hay una heurística que aplique silenciosamente los mismos RVA a
cualquier Windows.

## Lectura y coherencia

`DiagnosticGuestMemory` toma CR0, CR3, CR4, EFER, A20 y ancho físico del CPU
seleccionado. Recorre las cuatro tablas IA-32e y contempla hojas de 4 KiB,
2 MiB y 1 GiB cuando el perfil CPU las admite. Comprueba canonicalidad,
presencia, bits reservados, NXE, PS/PAT, CR3/PCID y desbordamientos. LA57 se
rechaza explícitamente: no es una funcionalidad introducida por este cambio.

El objetivo de la inspección es leer RAM mapeada del kernel; no simula una
instrucción CPL3 y, por tanto, no aplica los permisos de usuario a una lectura
del depurador. Sí exige entradas arquitectónicamente válidas y memoria física
admisible. Divide los rangos por páginas de 4 KiB incluso cuando la hoja es
grande. Las salidas se publican solo si se completa todo el rango. Un fallo en
un byte del bloque de 40 invalida sus cinco valores; el DWORD independiente
puede conservarse si su lectura sí fue completa.

El lector físico reconstruye a almacenamiento temporal las representaciones
exactas admitidas y consulta el mapa MMIO exclusivamente para excluirlo.
No modifica CR2, flags, registros, excepciones pendientes, A/D, TLB,
contadores de ejecución, watchpoints, datos, reglas ni cachés de QRAM.
Una autoridad externa no inspeccionable o un respaldo no disponible se
rechaza con un estado explícito. La configuración de la APK conserva
**64 GiB útiles**, perfiles `seeded`/`packed`, semilla de 64 bits y ausencia de
respaldo de páginas RAM al QSSD.

La llamada integrada se realiza entre despachos: el mutex propietario de la
sesión excluye otras entradas JNI y los trabajadores de CPU ya han terminado
sus trabajos; los callbacks DMA del dispositivo son síncronos. Copiar CR3 sin
esa exclusión no sería una captura coherente. El API de captura exige indicar
el punto seguro y rechaza una llamada declarada no coherente.

El presupuesto del resolvedor es cooperativo entre candidatos; la selección
entre procesadores también tiene un límite. Son límites de trabajo y
coordinación, no una promesa de tiempo real duro: el sistema anfitrión puede
desplanificar el proceso o demorar una lectura del medio. Se conserva la
duración medida y si se truncó la búsqueda. No se instala un bucle que espere
indefinidamente a todos los núcleos para capturar.

## Interpretación del JSON

`windows_bugcheck` detalla la captura; `windows_halt` conserva la proyección
antigua desde el mismo resultado, sin ejecutar de nuevo el lector histórico.
Cada global contiene VA, segmentos GPA, tamaño de página, bytes leídos,
bytes originales little-endian, estado y motivo de error. El bloque de 44
bytes concatena KiBugCheckData[40] seguido de HalpShutdownContext[4]: no
representa un rango virtual contiguo de 44 bytes.

Los cinco QWORDs se publican como cadenas hexadecimales de 16 dígitos y el
DWORD como 8 dígitos. CR3, direcciones, pasos y tiempos de 64 bits se exportan
sin pasar por un número flotante JSON. `null` significa lectura no disponible;
`0x0000000000000000` significa una lectura válida con valor cero.

Una estructura no nula no demuestra que acaba de producirse un bugcheck.
`new_bugcheck_confirmed` permanece falso en esta captura de memoria. El RIP
en la rutina de halt, la cronología de excepciones y los cambios respecto de
capturas anteriores son evidencia adicional, no una licencia para inventar
una transición. La caja negra debe etiquetar sus clasificaciones como
hipótesis mientras no exista confirmación suficiente.

## Trabajo útil y tiempos

Los contadores anteriores del motor se mantienen y se documentan con su
alcance. `guest_steps` describe trabajo arquitectónico retirado; las rutas
Éter, bloques y reglas son desgloses/subconjuntos, no sumandos que deban
agregarse al total. Los elementos REP y sus bytes son otra unidad y no deben
sumarse como si fueran instrucciones.

Los tiempos `boot_time_samples` se toman en ventanas: decode, RAM y E/S son
partes de ejecución escalar; ejecución ARM64 es parte de batch; el tiempo de
run y el tiempo muestreado no son categorías disjuntas. El JSON y las
instrucciones de reproducción conservan los nombres originales para que no
parezcan tiempos completos o porcentajes exactos de toda la sesión.
Los tiempos de compilación nativa, espera del bus, despachos y la caja negra
se informan por separado. Un hito debe provenir de evidencia del invitado
(por ejemplo ExitBootServices o detección validada de usuario Windows), no
de un contador de pasos alto.

Las mediciones de memoria ejercitan `MemoryFabric` y `EtherStateRam`, con
un oráculo byte a byte. Las peticiones de 64/128/256/512 bits son 8/16/32/64
bytes. En el perfil de APK, una petición de 64 bytes requiere varios bloques
del transporte de 256 bits. Los accesos de 1/2/4 bytes y las colas siguen
teniendo sus tamaños arquitectónicos; el bus no los amplía ni añade atomicidad.
La concurrencia mutante respeta el mutex propietario de la operación lógica.

## Validación y recursos

El manifiesto final y los logs distinguen compilación host, fixtures
sintéticos, arranque con la ISO original en el motor de Prime, compilación
ARM64 y ejecución Android. Que una APK compile o que pase una prueba host no
significa que haya sido ejecutada en el Galaxy A16 o S22. Un fixture PE/RSDS
sintético que use la identidad esperada es una prueba del resolvedor, no una
captura de Windows real. Los ejemplos de ese tipo llevan procedencia explícita.

La ISO original disponible mide 5.827.438.592 bytes; el SHA-256 calculado es
`bf02c401644a4a9249ee206faa9fd1691f4ec18bb37a9ea4ffe5c010dc147492`.
Los discos de pruebas se crean en directorios nuevos. No se altera la ISO ni
un QSSD anterior del usuario. El alcance alcanzado por el arranque y el
intervalo de evidencia perdido tras un cierre se consignan con los resultados.
