# Depurar el invitado de REVERSE Windows desde un PC

Necesitas Windows x64, WinDbg de Microsoft, Android SDK Platform-Tools y un teléfono con depuración USB autorizada. El puente transporta los bytes de COM1. WinDbg interpreta el protocolo de depuración del invitado.

1. En REVERSE Windows abre «Depuración del kernel NT» antes del arranque y pulsa «Activar próximo arranque». Inicia la máquina y déjala en pausa. El medio debe permitir arrancar el invitado con depuración serie en COM1 a 115200.
2. Conecta el teléfono. En PowerShell, desde la carpeta que contiene el script y el ejecutable, ejecuta lo siguiente.

   ```powershell
   .\conectar-kd.ps1
   ```

   Con varios teléfonos, identifica el número de serie mediante `adb devices` y pasa `-Serial NUMERO`. Si ADB está fuera de PATH, pasa `-Adb C:\ruta\adb.exe`.
3. Espera «Canal listo». Abre otra consola como administrador con la misma cuenta de Windows y lanza WinDbg.

   ```powershell
   windbg -k com:pipe,port=\\.\pipe\ReverseWindowsKD,resets=0,reconnect
   ```

4. Pulsa «Reanudar» en la aplicación. «Canal de bytes abierto» significa que el adaptador local conectó la tubería al puerto ADB. La conexión con Windows se confirma cuando WinDbg identifica el destino y permite interrumpirlo.
5. En WinDbg, usa **Debug → Break**. En el prompt `kd>`, `vertarget` identifica el destino, `r rip` muestra el puntero de instrucción y `lm m nt` enumera el módulo del kernel cuando está cargado. Para cargar símbolos de Microsoft, usa `.symfix` y luego `.reload /f nt`. `g` reanuda la ejecución.
6. Cierra WinDbg y pulsa Ctrl+C en la consola del puente. El script quita el reenvío ADB que creó para ese teléfono.

La tubería local acepta una sesión de la cuenta que la creó. El puerto TCP se asigna con `adb forward tcp:0`. Si se interrumpe el flujo, el puente cierra esa sesión de bytes y acepta una nueva conexión de WinDbg. Los bloques pendientes pertenecen a su conexión original. Si ADB pierde el dispositivo, vuelve a ejecutar el script después de autorizar la conexión.

## Compilar y probar el puente

En un **x64 Native Tools Command Prompt** de Visual Studio con el SDK de Windows, ejecuta `compilar.cmd`. Construye el puente y el cliente de prueba. Deja libre la tubería ReverseWindowsKD mientras ejecutas la prueba. El cliente abre tres conexiones sucesivas y compara los 262.147 bytes enviados en cada sentido en cada una. Comprueba el cierre desde ambos extremos y la reconexión con nuevos datos. Este resultado prueba el transporte local. Para comprobar el protocolo KD y el estado de tu Windows, usa el paso 5.

También se puede generar el ejecutable para Windows desde Linux con MinGW-w64.

```sh
x86_64-w64-mingw32-gcc -std=c11 -O2 -Wall -Wextra -Werror -s \
  -Wl,--no-insert-timestamp -o reverse-kd-pipe.exe pipe_bridge.c -lws2_32 -ladvapi32
```

[Microsoft Learn · Depuración de una máquina virtual por canalización serie](https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/attaching-to-a-virtual-machine--kernel-mode-)

[Android Developers · Android Debug Bridge](https://developer.android.com/tools/adb)
