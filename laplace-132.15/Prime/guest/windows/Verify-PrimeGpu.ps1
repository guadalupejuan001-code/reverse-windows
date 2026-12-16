#requires -Version 5.1
[CmdletBinding()]
param(
    [ValidateSet('Render', 'Display', 'Transport')]
    [string]$Profile = 'Render',
    [string]$PackageRoot = $PSScriptRoot,
    [switch]$Present
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if ([Environment]::OSVersion.Platform -ne [PlatformID]::Win32NT -or
    ![Environment]::Is64BitProcess) {
    throw 'Run the x64 PowerShell in the Windows x64 guest.'
}
if ($Present -and $Profile -ne 'Render') {
    throw '-Present is a Render-profile test. A display-only driver does not implement Direct3D rendering.'
}
$profiles = @{
    Render = @{ Folder = 'wddm-package'; Service = 'ReversePrimeRender' }
    Display = @{ Folder = 'display-package'; Service = 'ReversePrimeDisplay' }
    Transport = @{ Folder = 'wdm-package'; Service = 'ReversePrimeGpu' }
}
$selected = $profiles[$Profile]
$folder = [IO.Path]::GetFullPath($PackageRoot)
if (!(Test-Path -LiteralPath (Join-Path $folder 'PrimeGpu-Package.json'))) {
    $folder = Join-Path $folder $selected.Folder
}
$manifest = Get-Content -LiteralPath (Join-Path $folder 'PrimeGpu-Package.json') -Raw | ConvertFrom-Json
if ($manifest.schema -ne 'reverse-prime-gpu-package-v1' -or $manifest.profile -ne $Profile -or
    $manifest.hardware_id -ne 'PCI\VEN_1B36&DEV_C083' -or !$manifest.test_signed) {
    throw 'The selected package manifest does not match the requested profile.'
}
$contents = Join-Path $folder 'PrimeGpu-Contents.cat'
$catalogSignature = Get-AuthenticodeSignature -LiteralPath $contents
if ($catalogSignature.Status -ne 'Valid' -or !$catalogSignature.SignerCertificate -or
    $catalogSignature.SignerCertificate.Thumbprint -ne $manifest.certificate_thumbprint) {
    throw 'The package-content signature is not trusted or does not match the package certificate. Run the installer for this exact build first.'
}
$catalogResult = Test-FileCatalog -Path $folder -CatalogFilePath $contents -Detailed -FilesToSkip 'PrimeGpu-Contents.cat'
if ($catalogResult.Status -ne 'Valid' -or $catalogResult.HashAlgorithm -ne 'SHA256') {
    throw 'The verification tools or driver package differ from their signed catalog.'
}
$devices = @(Get-CimInstance -ClassName Win32_PnPEntity |
    Where-Object { $_.PNPDeviceID -match '^PCI\\VEN_1B36&DEV_C083(?:&|\\)' })
if ($devices.Count -ne 1) {
    throw "PRIME_GPU_DEVICE_COUNT expected=1 actual=$($devices.Count) pci=1b36:c083"
}
$device = $devices[0]
$signedDrivers = @(Get-CimInstance -ClassName Win32_PnPSignedDriver |
    Where-Object { $_.DeviceID -eq $device.PNPDeviceID })
$controllers = @(Get-CimInstance -ClassName Win32_VideoController |
    Where-Object { $_.PNPDeviceID -eq $device.PNPDeviceID } |
    Select-Object Name, PNPDeviceID, DriverVersion, VideoModeDescription,
        CurrentHorizontalResolution, CurrentVerticalResolution, Status)
$driverInfo = @($signedDrivers | Select-Object InfName, DriverVersion, DriverProviderName, IsSigned)
$installedFiles = @()
foreach ($member in $manifest.files) {
    if ($member.name -notmatch '^ReversePrime(?:Gpu|Render|Display)(?:Umd)?\.(?:sys|dll)$') { continue }
    $installedPath = Join-Path "$env:WINDIR\System32" $member.name
    if ($member.name.EndsWith('.sys')) { $installedPath = Join-Path "$env:WINDIR\System32\drivers" $member.name }
    $actualHash = $null
    if (Test-Path -LiteralPath $installedPath -PathType Leaf) {
        $actualHash = (Get-FileHash -LiteralPath $installedPath -Algorithm SHA256).Hash
    }
    $installedFiles += [ordered]@{ name = $member.name; sha256 = $actualHash; matches_package = ($actualHash -eq $member.sha256) }
}
$displayDmaRequested = $null
if ($Profile -eq 'Display' -and $manifest.PSObject.Properties['display_dma_present']) {
    $displayDmaRequested = [bool]$manifest.display_dma_present
}
$report = [ordered]@{
    schema = 'reverse-prime-gpu-verification-v1'
    phase = 'device-inspection'
    profile = $Profile
    pci = '1b36:c083'
    device_instance = $device.PNPDeviceID
    device_name = $device.Name
    pnp_status = $device.Status
    problem_code = $device.ConfigManagerErrorCode
    service = $device.Service
    expected_service = $selected.Service
    installed_drivers = $driverInfo
    installed_files = $installedFiles
    video_controllers = $controllers
    direct3d_test = 'not_run'
    transport_test = 'not_run'
    display_presentation = 'not_measured'
    display_dma_requested_by_build = $displayDmaRequested
    display_dma_runtime_verified = $false
}
# Publish readable device state before any failing assertion or rendering test.
$report | ConvertTo-Json -Depth 5 | Write-Output
if ($null -eq $device.ConfigManagerErrorCode -or $device.ConfigManagerErrorCode -ne 0) {
    throw "PRIME_GPU_PNP_NOT_STARTED problem=$($device.ConfigManagerErrorCode). Inspect setupapi.dev.log and the matching Android guest_gpu/windows_pnp.gpu diagnostic."
}
if ($device.Service -ne $selected.Service) {
    throw "PRIME_GPU_WRONG_DRIVER expected=$($selected.Service) actual=$($device.Service). Staging an INF is not proof that Windows selected it."
}
if (!$installedFiles.Count -or @($installedFiles | Where-Object { !$_.matches_package }).Count) {
    throw 'PRIME_GPU_BUILD_MISMATCH: the installed driver bytes do not match this package. A previous build may still be selected.'
}

function Invoke-PrimeTest([string]$Name, [string[]]$Arguments, [string]$Marker) {
    $exe = Join-Path $folder $Name
    if (!(Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Missing diagnostic executable: $exe" }
    $lines = @(& $exe @Arguments 2>&1)
    $exitCode = $LASTEXITCODE
    $lines | ForEach-Object { Write-Output "$_" }
    if ($exitCode -ne 0 -or ($lines -join "`n") -notmatch [regex]::Escape($Marker)) {
        throw "PRIME_GPU_TEST_FAILED executable=$Name exit=$exitCode expected_marker=$Marker"
    }
}

if ($Profile -eq 'Render') {
    Invoke-PrimeTest 'prime_wddm_probe.exe' @() 'PRIME_C08_WDDM_DISCOVERED'
    Invoke-PrimeTest 'prime_gpu_scene.exe' @('--wddm') 'PRIME_C08_WDDM_SCENE_PASS'
    $report.direct3d_test = 'passed'
    if ($Present) {
        Invoke-PrimeTest 'prime_gpu_scene.exe' @('--wddm-present') 'PRIME_C08_WDDM_PRESENT_PASS'
        $report.display_presentation = 'window_test_passed'
    }
    Write-Output 'PRIME_GPU_RENDER_VERIFIED pnp=started scene=passed. Match the scene ticket to Android guest_gpu.scheduler_draw_ticket; measure host GPU time there.'
} elseif ($Profile -eq 'Transport') {
    Invoke-PrimeTest 'prime_gpu_scene.exe' @('--primevgc') 'PRIME_C08_WINDOWS_PRIMEVGC_PASS'
    $report.transport_test = 'passed'
    Write-Output 'PRIME_GPU_TRANSPORT_VERIFIED pnp=started transfer_and_draw=passed. This is the private PCI transport, not a WDDM desktop adapter.'
} else {
    Write-Output 'PRIME_GPU_DISPLAY_PNP_VERIFIED pnp=started. This confirms device activation only. Check the visible screen and increasing Android scanout/present counters. Direct3D acceleration is not claimed for the display-only profile.'
}
$report.phase = 'completed'
$report | ConvertTo-Json -Depth 5 | Write-Output
