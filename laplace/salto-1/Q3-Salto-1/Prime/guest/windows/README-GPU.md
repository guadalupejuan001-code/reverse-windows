# Prime C08: paquetes de desarrollo para Windows x64

Los tres paquetes son **alternativos para el mismo dispositivo** `PCI\VEN_1B36&DEV_C083`:

| Perfil | Directorio | Función |
|---|---|---|
| `Render` | `wddm-package` | UMD/KMD WDDM para la escena Direct3D admitida. Se comprueban píxeles y un ticket nuevo del planificador. |
| `Display` | `display-package` | Miniport WDDM de pantalla: un monitor y el modo de framebuffer disponible. Presentación por copia; no incorpora un UMD 3D. |
| `Transport` | `wdm-package` | Transporte PCI privado para transferencias y la escena PrimeVGC. No es un adaptador WDDM. |

**Display requiere la APK nueva con las operaciones de adquisición/liberación de scanout. La v82 preservada no anuncia esa capacidad.** Un driver instalado no añade por sí solo las operaciones que faltan en el dispositivo anfitrión. El modo GOP/VBE continúa siendo la referencia de arranque.

## Compilar y verificar el paquete

En un Developer PowerShell x64 de Visual Studio, con Windows SDK, NuGet y permisos de administrador para el almacén temporal de certificados:

```powershell
.\build.ps1 -OutDir .\out -TestSignDrivers
```

`-TestSignWddm` sigue aceptado por los flujos anteriores y firma ahora los tres perfiles. Sin una de esas opciones se generan paquetes sin firma de prueba; el instalador los rechaza.

La ruta opcional de Display por páginas físicas se construye con
`-DisplayDmaPresent`. Para compilar las variantes BAR y DMA, verificar sus
importaciones y producir el paquete Display DMA con firma de prueba, ejecutar
`.\validate-display.ps1 -OutDir .\out-display-validation`. El manifiesto del
paquete identifica `display_dma_present`; la compilación de ambas variantes
no acredita que el dispositivo del invitado haya usado DMA. Las condiciones de
ejecución y los contadores que lo confirman están en `PRESENT-RAM.md`.

La compilación usa el WDK fijado en `build.ps1`. Firma los binarios antes de generar cada catálogo de controlador, firma el catálogo y comprueba los miembros con SignTool. Cada directorio contiene el certificado público de esa compilación, un manifiesto SHA-256 y un segundo catálogo SHA-256 firmado que incluye el paquete completo y sus herramientas. No se exporta la clave privada. La salida de CI identifica la huella del certificado y los hashes de los catálogos.

## Instalar un perfil

Copiar **todo** el directorio elegido a Windows invitado. Se necesita Windows x64 con PowerShell 5.1 y módulos CIM/PnP; la imagen WinPE estándar puede no incluirlos. Abrir PowerShell como administrador en ese directorio:

```powershell
.\Install-PrimeGpu.ps1 -Profile Render
```

Para `Display` o `Transport`, cambiar el nombre del perfil y usar su directorio correspondiente. También se puede ejecutar el script desde las fuentes con `-PackageRoot .\out`, que selecciona el subdirectorio correcto. La huella publicada por CI puede fijarse mediante `-ExpectedCertificateThumbprint <huella-de-40-digitos>`.

El instalador exige test-signing **activo en el arranque actual**. Si falta, se detiene antes de modificar certificados o controladores. La preparación de otro arranque se realiza por separado dentro del Windows instalado:

```powershell
bcdedit.exe /set "{current}" testsigning on
```

Reiniciar el invitado cuando corresponda y volver a ejecutar el instalador. El script no modifica BCD, no desactiva Code Integrity ni reinicia. Secure Boot debe permitir esa configuración de desarrollo. Los controladores continúan llevando firma digital.

El script comprueba el ID PCI exacto, la firma criptográfica con el certificado de la compilación y todos los archivos antes de importar ese certificado público a Root/TrustedPublisher e invocar PnPUtil. Si otro perfil Prime ocupa el dispositivo, muestra el INF publicado y el comando preciso para retirarlo antes de cambiar de perfil. No intenta instalar los tres controladores a la vez.

## Verificar el resultado

```powershell
.\Verify-PrimeGpu.ps1 -Profile Render
```

Se informa del código de problema PnP, servicio activo, INF y adaptador de vídeo. Se verifica el catálogo del paquete y los SHA-256 de los binarios instalados para no confundir un controlador anterior con esta compilación. Para Render se ejecutan `prime_wddm_probe.exe` y `prime_gpu_scene.exe --wddm`; `-Present` añade la prueba de presentación de una ventana. El ticket debe coincidir con `guest_gpu.scheduler_draw_ticket` en Android. Para Transport se ejecuta `--primevgc`.

Para Display, la verificación solo afirma que el dispositivo está iniciado. Se debe comprobar la pantalla y el avance de los contadores scanout/present en Android. **La carga del miniport de pantalla no demuestra aceleración Direct3D del escritorio.** Un exit code3010 del instalador exige reinicio pendiente; no equivale a dispositivo funcionando. Un driver que solo quedó almacenado o mantiene problemas devuelve error.

Referencias: [test-signing de Windows](https://learn.microsoft.com/windows-hardware/drivers/install/the-testsigning-boot-configuration-option), [PnPUtil](https://learn.microsoft.com/windows-hardware/drivers/devtest/pnputil-command-syntax), [KMDOD de Microsoft](https://github.com/microsoft/Windows-driver-samples/tree/main/video/KMDOD), [política Code Integrity activa](https://learn.microsoft.com/windows/win32/api/winternl/nf-winternl-ntquerysysteminformation).
