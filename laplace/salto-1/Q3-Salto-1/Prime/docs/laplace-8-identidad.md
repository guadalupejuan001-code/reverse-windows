# Laplace 8: la identidad que el procesador le declara a Windows

Laplace 7 más una cosa: el procesador virtual deja de presentarse siempre como
un Intel Core 2 de 2008 sin nada declarado. La app elige, antes de arrancar,
cuánto le dice a Windows. Siempre se presenta como un procesador físico: nunca
dice que corre bajo un hipervisor, y la tabla de firmware no marca «máquina
virtual».

## Por qué

El perfil compatible con Intel contestaba familia 6, modelo 23, revisión 10
(`CPUID.01H:EAX = 0001067Ah`) y no declaraba nada sobre su reloj, sus
temporizadores ni su comportamiento entre privilegios. Windows trata a un
procesador así como a uno de 2008. En la corrida de Laplace 3 en el teléfono
(3 h 41 min) eso se ve:

- `hal_observed.hpet_mmio_reads`: 2 557 240. Windows le pide la hora a un
  dispositivo externo en vez de leer el contador del procesador.
- `irq.lapic_vectors`: vector 210 (relevo del tic del reloj a otros
  procesadores) 868 384 veces; vector 209 (el tic en el procesador que lleva
  el reloj) 59 943. El tic llega a un procesador y se reparte por
  interrupciones.
- De 1 401 604 interrupciones, 1 258 516 fueron entre procesadores.

En el `ntoskrnl.exe` 19041.2965 de X (análisis local, no se redistribuye) están
las dos comprobaciones: en `1403A11BFh` el kernel pide `CPUID.80000007H` y
prueba el bit 8 de EDX (contador invariante); en `1403B2273h` pide
`CPUID.06H` y prueba el bit 2 de EAX (temporizador APIC siempre activo). El
kernel lee `IA32_ARCH_CAPABILITIES` (10Ah) en dos sitios.

## Qué puede declarar

Mundo X gana `Cpu::Declared`. Cada campo es una promesa al invitado, así que
la máquina tiene que cumplirla:

| Promesa | Cómo se declara | Por qué es verdad aquí |
|---|---|---|
| Contador invariante | `CPUID.80000007H:EDX[8]` | El contador sale del reloj virtual compartido: misma cuenta en todos los procesadores, detenidos o no |
| Temporizador APIC siempre activo | `CPUID.06H:EAX[2]` | Los temporizadores los lleva la placa; un plazo armado vence aunque su procesador esté en HLT |
| Copia y relleno rápidos de bloques | `CPUID.07H:EBX[9]` y `EDX[4]` | `REP MOVSB/STOSB` ya se ejecutan por lotes |
| Sin lecturas entre privilegios por adelantado | `CPUID.07H:EDX[29]` y el registro 10Ah = 171h, de solo lectura | Ningún acceso del invitado se ejecuta antes de su comprobación de permisos |
| Otra firma | `CPUID.01H:EAX` | — |

Sin declarar nada, el perfil es exactamente el de antes. El registro 10Ah
existe solo cuando CPUID lo enumera; sin enumerarlo, leerlo sigue deteniendo la
máquina con su motivo, como cualquier registro no implementado.

## Los niveles

`ProcessorIdentity` ordena las promesas por cuánto cambian el comportamiento de
Windows. Cada nivel conserva los de abajo:

| Nivel | Añade | Qué se espera que cambie en Windows |
|---:|---|---|
| 0 Clásica | Nada: el procesador de todas las versiones anteriores | — |
| 1 | Sin fugas entre privilegios; bloques en una instrucción | No activa la protección que cambia de tabla de páginas al entrar y salir del kernel; los programas pueden copiar con `REP MOVSB` |
| 2 | Contador invariante | Lee la hora con `RDTSC`/`RDTSCP` en vez de HPET |
| 3 | Temporizadores APIC siempre activos | Cada procesador lleva su propio tic; sin relevo por interrupciones |
| 4 Nacido hoy | Firma familia 6, modelo C9h, revisión 6 y firmware fechado 12/09/2026 | Windows no tiene reglas para ese modelo: lo juzga por lo que declara |

La columna de la derecha es hipótesis hasta medirla en el teléfono, salvo que
el kernel consulta esos bits, que está comprobado.

La app arranca en el nivel 4. Si Windows se detiene, se baja un nivel en
«Identidad» y se arranca de nuevo; no hace falta reinstalar.

## Cómo leer el resultado

`processor_identity` en el diagnóstico trae el nivel, la firma y contadores de
uso sumados en todos los procesadores:

- `identity_arch_capabilities_reads`: Windows consultó el registro 10Ah.
- `identity_timestamp_reads`: lecturas del contador (`RDTSC`, `RDTSCP`).
- `identity_address_space_loads`: cargas de CR3.
- `identity_power_leaf_queries`, `identity_advanced_power_leaf_queries`:
  consultas de las hojas 06H y 80000007H.

Y los que ya existían, que son los que deben moverse:

- `hal_observed.hpet_mmio_reads` debería bajar desde el nivel 2.
- `irq.lapic_vectors` vector 210 debería bajar desde el nivel 3, y las
  expiraciones de plazo del temporizador (`tsc_deadline`) subir.

La pantalla de CPU muestra «Identidad ante Windows» y «Lecturas del reloj del
procesador».

## Pruebas

- `reverse_windows_declared_identity` (Mundo X): cada promesa cambia solo sus
  bits de CPUID en un barrido de todas las hojas; el registro 10Ah lee su
  valor, rechaza escrituras con #GP y no existe sin declararse; el procesador
  nunca declara hipervisor; lo declarado no cambia lo que hace una instrucción.
- `reverse_windows_processor_identity`: qué promete cada nivel; los dieciséis
  procesadores declaran lo mismo que el de arranque; el firmware lleva la
  fecha del nivel; y las dos promesas de tiempo sobre la placa: el contador
  avanza igual con el procesador detenido, es el mismo en todos, y un plazo
  armado vence una sola vez con su procesador en HLT.
- `reverse_windows_diagnostic_session_snapshot`: una sesión reporta la
  identidad pedida en cada nivel; sin pedir ninguna, la clásica.
- `VmBootOptionsTest` (Java): el nivel llega intacto; un valor guardado que
  esta versión no conoce vuelve a la clásica.

## Qué no se sabe

- **Si Windows arranca con cada nivel.** Aquí no hay ISO de Windows; el
  arranque solo se prueba en el teléfono. Si Windows usa un registro del
  procesador que la máquina no implementa, la máquina se detiene y el
  diagnóstico dice cuál.
- **Cuánto cambia la velocidad.** No está medido.
- **Qué hace Windows 10 con un modelo que no conoce** más allá de juzgarlo por
  sus bits. Por eso es el último nivel.
- El nivel 1 apaga, dentro de Windows, una protección de seguridad contra una
  falla del procesador físico. Es lo que reporta cualquier procesador moderno
  que no la tiene.

## Qué se pierde por presentarse como físico

Tres cosas existen solo en el idioma que Microsoft definió para máquinas
virtuales, y no se usan: apagar las alarmas de tiempo de Windows, avisar de la
espera en un candado, y limpiar direcciones en todos los procesadores con una
sola petición (las 390 132 interrupciones del vector 225 se quedan). Para lo
segundo, la máquina ya cede el turno en cada `PAUSE`.
