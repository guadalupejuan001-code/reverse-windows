# Oráculo de CPU y captura del 0xC0000005 (alpha v1 Laplace 3)

Setup se detuvo al empezar a copiar archivos («Copiando archivos de Windows
(0%)») con «Código de error: 0xC0000005». No hay un informe de esa corrida, así
que la causa no está confirmada. Esta entrega hace dos cosas: compara la CPU
virtual contra un procesador real y contra sí misma, y prepara la próxima
corrida para que, si el error vuelve, el informe diga dónde y por qué.

Paquete `com.reversewindows.android.eter.alpha1.laplace`, versión
`1.0.0-alpha.1-laplace.3` (código 92). Encima de Laplace 2 (Prime `c0fa2ca`,
Mundo X `83a9a30`).

## Comparaciones

| Prueba | Qué compara | Dónde corre |
|---|---|---|
| `x86_native_fuzz` | Una instrucción al azar por caso, en el procesador x86-64 del anfitrión y en el intérprete, desde los mismos registros, flags, XMM, MXCSR y 8 KiB de datos en la misma dirección | Linux x86-64 (77 en otro anfitrión) |
| `x86_ether_fuzz` | Programas al azar (saltos, bucles anidados, la forma SUB/INC/CMP/JG que se proyecta, cargas, almacenamientos, lectura-modificación-escritura, SSE2 entero, lectores de flags) paso a paso contra `PcMachine::run` con lo que producción activa: bloques ARM64, Ether-next, lotes de bucles, Laplace Act, preparación y ejecución conjunta de ramas, y con el bus tomado como en la placa con hilos | ARM64 (bloques traducidos) y x86 (lotes portables) |
| `smp_memory_order` | 2 y 4 vCPU en la placa C06, en serie y con hilos, Laplace apagado y activo: contador con LOCK XADD, contador dentro de un spinlock XCHG con MOV/ADD/MOV traducibles, contador con LOCK CMPXCHG y un contador propio por vCPU en su línea | ARM64 y x86 |

Las flags que el SDM deja indefinidas y los destinos indefinidos (BSF/BSR de
cero) se enmascaran por caso. Las codificaciones de funciones que la CPUID del
invitado no anuncia (SSE4.1, BMI1) deben rechazarse; F3 0F BC/BD deben comportarse
como BSF/BSR, que es lo que hace un procesador sin BMI1/LZCNT.

Resultado antes de entregar: cuatro millones de instrucciones sin diferencia,
salvo MOVSXD sin REX.W, que detenía la máquina; ahora copia un dword o un word
como el procesador real. Tres mil comparaciones de programas en ARM64 (qemu)
sin diferencia. Los contadores SMP exactos en todas las variantes.

## Captura

- **Excepciones graves aparte.** `WindowsUserExceptionLog` guarda las primeras
  16 y las últimas 16 excepciones graves (códigos 0xC000xxxx y 0x80000001-4) en
  `severe`, con `severe_total`; las C++ (0xE06D7363) no las desplazan. Su módulo
  y su imagen se resuelven siempre, también después de las 512 primeras.
- **Llamadas al sistema que devuelven 0xC0000005.** `Cpu::user_status_watch`
  observa SYSRET a ring 3 de 64 bits con ese estado en EAX. El informe
  `windows_service_failures` da el número de servicio leído del stub de ntdll,
  quién llamó (`[RSP]`, con módulo y desplazamiento), la imagen, los registros,
  64 bytes de pila y los últimos ocho fallos de página de esa vCPU (RIP,
  dirección, código de error, CR3). La línea de tiempo suma la columna
  `user_service_failures`.
- **Panel.** «Excepciones de usuario» muestra también las graves; «Último error
  de usuario» sale de la lista grave; «Llamadas al sistema con 0xC0000005»
  aparece cuando hay alguna.

## Lo que no sé

Ninguna prueba reprodujo el error. El fallo puede estar en algo que estas
pruebas no recorren (la RAM QRAM bajo presión, referencias a la ISO, un
acelerador de patrón exacto, un dispositivo) o en Windows mismo. El informe de
la próxima corrida debe decirlo.
