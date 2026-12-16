#requires -Version 5.1
[CmdletBinding()]
param(
    [ValidateSet('Render', 'Display', 'Transport')]
    [string]$Profile = 'Render',
    [string]$PackageRoot = $PSScriptRoot,
    [ValidatePattern('^[A-Fa-f0-9]{40}$')]
    [string]$ExpectedCertificateThumbprint
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if ([Environment]::OSVersion.Platform -ne [PlatformID]::Win32NT -or
    ![Environment]::Is64BitProcess) {
    throw 'Run the x64 PowerShell in the Windows x64 guest.'
}
$principal = New-Object System.Security.Principal.WindowsPrincipal([System.Security.Principal.WindowsIdentity]::GetCurrent())
if (!$principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'Administrator PowerShell is required to install the selected Prime GPU driver.'
}

# Read the current kernel policy, not a BCD setting awaiting a reboot.
# Microsoft: NtQuerySystemInformation / SYSTEM_CODEINTEGRITY_INFORMATION.
if (!('PrimeGpuInstall.CodeIntegrity' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
namespace PrimeGpuInstall {
    public static class CodeIntegrity {
        [StructLayout(LayoutKind.Sequential)]
        private struct Info { public uint Length; public uint Options; }
        [DllImport("ntdll.dll")]
        private static extern int NtQuerySystemInformation(int kind, ref Info value, uint size, out uint returned);
        public static uint Options() {
            var value = new Info { Length = 8 };
            uint returned;
            int status = NtQuerySystemInformation(103, ref value, 8, out returned);
            if (status < 0 || returned != 8)
                throw new InvalidOperationException("Code Integrity query failed: NTSTATUS 0x" + ((uint)status).ToString("X8"));
            return value.Options;
        }
    }
}
'@
}
$ciOptions = [PrimeGpuInstall.CodeIntegrity]::Options()
if (($ciOptions -band 2) -eq 0) {
    Write-Output 'PRIME_GPU_TESTSIGNING_REQUIRED: this boot does not allow test-signed drivers.'
    Write-Output 'In the installed Windows guest, enable the next test boot separately:'
    Write-Output '  bcdedit.exe /set "{current}" testsigning on'
    Write-Output 'Then restart the guest when ready and run this installer again. This script changes neither BCD nor Code Integrity policy and does not restart Windows.'
    throw 'Installation stopped before changing the certificate stores or driver store.'
}
if (($ciOptions -band 1) -eq 0) {
    throw 'Code Integrity enforcement is disabled in this boot. Restore it; this package requires signed drivers, not disabled integrity checks.'
}

$profiles = @{
    Render = @{ Folder = 'wddm-package'; Service = 'ReversePrimeRender'; Inf = 'ReversePrimeRender.inf'; Catalog = 'ReversePrimeRender.cat' }
    Display = @{ Folder = 'display-package'; Service = 'ReversePrimeDisplay'; Inf = 'ReversePrimeDisplay.inf'; Catalog = 'ReversePrimeDisplay.cat' }
    Transport = @{ Folder = 'wdm-package'; Service = 'ReversePrimeGpu'; Inf = 'ReversePrimeGpu.inf'; Catalog = 'ReversePrimeGpu.cat' }
}
$selected = $profiles[$Profile]
$folder = [IO.Path]::GetFullPath($PackageRoot)
if (!(Test-Path -LiteralPath (Join-Path $folder 'PrimeGpu-Package.json'))) {
    $folder = Join-Path $folder $selected.Folder
}
$devices = @(Get-CimInstance -ClassName Win32_PnPEntity |
    Where-Object { $_.PNPDeviceID -match '^PCI\\VEN_1B36&DEV_C083(?:&|\\)' })
if ($devices.Count -ne 1) {
    throw "PRIME_GPU_DEVICE_COUNT expected=1 actual=$($devices.Count) pci=1b36:c083. No driver was installed."
}
$device = $devices[0]
$otherPrimeServices = @('ReversePrimeGpu', 'ReversePrimeRender', 'ReversePrimeDisplay') |
    Where-Object { $_ -ne $selected.Service }
if ($device.Service -in $otherPrimeServices) {
    $oldDriver = @(Get-CimInstance -ClassName Win32_PnPSignedDriver |
        Where-Object { $_.DeviceID -eq $device.PNPDeviceID } | Select-Object -ExpandProperty InfName)
    Write-Output "PRIME_GPU_PROFILE_CONFLICT current=$($device.Service) requested=$($selected.Service) inf=$($oldDriver -join ',')"
    if ($oldDriver.Count -eq 1 -and $oldDriver[0] -match '^oem[0-9]+\.inf$') {
        Write-Output "To switch this adapter, remove that package explicitly and then rerun this installer: pnputil.exe /delete-driver $($oldDriver[0]) /uninstall"
    }
    throw 'Render, Display and Transport are alternative drivers for the same PCI device. Only one profile can own it.'
}

$manifestPath = Join-Path $folder 'PrimeGpu-Package.json'
$manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
if ($manifest.schema -ne 'reverse-prime-gpu-package-v1' -or $manifest.profile -ne $Profile -or
    !$manifest.test_signed -or $manifest.hardware_id -ne 'PCI\VEN_1B36&DEV_C083' -or
    $manifest.inf -ne $selected.Inf -or $manifest.driver_catalog -ne $selected.Catalog) {
    throw 'The selected directory does not contain the expected test-signed Prime GPU package.'
}
$certPath = Join-Path $folder 'PrimeVGC-Development-Test.cer'
$cert = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2($certPath)
if ($cert.Subject -ne 'CN=REVERSE PrimeVGC Development Test' -or $cert.Issuer -ne $cert.Subject -or
    $cert.Thumbprint -ne $manifest.certificate_thumbprint -or
    (Get-FileHash -LiteralPath $certPath -Algorithm SHA256).Hash -ne $manifest.certificate_sha256 -or
    $cert.HasPrivateKey -or (Get-Date) -lt $cert.NotBefore -or (Get-Date) -gt $cert.NotAfter) {
    throw 'The package development certificate is mismatched, expired, or contains a private key.'
}
if ($ExpectedCertificateThumbprint -and $cert.Thumbprint -ne $ExpectedCertificateThumbprint) {
    throw 'The certificate does not match the fingerprint supplied from the build receipt.'
}
foreach ($entry in $manifest.files) {
    if ([IO.Path]::GetFileName([string]$entry.name) -ne $entry.name -or $entry.name -in @('.', '..')) {
        throw 'The package manifest contains an invalid member path.'
    }
    $member = Join-Path $folder $entry.name
    if ((Get-FileHash -LiteralPath $member -Algorithm SHA256).Hash -ne $entry.sha256) {
        throw "Package hash mismatch: $($entry.name)"
    }
}

# CAT is PKCS#7 SignedData. Validate its cryptographic signature against the
# exact exported certificate before trusting any certificate on this guest.
try { Add-Type -AssemblyName System.Security.Cryptography.Pkcs } catch { Add-Type -AssemblyName System.Security }
function Assert-CatalogSignature([string]$Path) {
    $cms = New-Object System.Security.Cryptography.Pkcs.SignedCms
    $cms.Decode([IO.File]::ReadAllBytes($Path))
    if ($cms.SignerInfos.Count -ne 1 -or !$cms.SignerInfos[0].Certificate -or
        $cms.SignerInfos[0].Certificate.Thumbprint -ne $cert.Thumbprint) {
        throw "Unexpected catalog signer: $Path"
    }
    $cms.CheckSignature($true)
}
$contents = Join-Path $folder 'PrimeGpu-Contents.cat'
Assert-CatalogSignature $contents
Assert-CatalogSignature (Join-Path $folder $selected.Catalog)
$validation = Test-FileCatalog -Path $folder -CatalogFilePath $contents -Detailed -FilesToSkip 'PrimeGpu-Contents.cat'
if ($validation.Status -ne 'Valid' -or $validation.HashAlgorithm -ne 'SHA256') {
    throw 'The signed package-content catalog does not match the exact files being installed.'
}

$addedStores = New-Object 'System.Collections.Generic.List[string]'
try {
    foreach ($store in @('Cert:\LocalMachine\Root', 'Cert:\LocalMachine\TrustedPublisher')) {
        $certificateEntry = Join-Path $store $cert.Thumbprint
        if (!(Test-Path $certificateEntry)) {
            Import-Certificate -FilePath $certPath -CertStoreLocation $store -Confirm:$false | Out-Null
            $addedStores.Add($certificateEntry)
        }
    }
    foreach ($catalog in @($contents, (Join-Path $folder $selected.Catalog))) {
        $signature = Get-AuthenticodeSignature -LiteralPath $catalog
        if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Thumbprint -ne $cert.Thumbprint) {
            throw "Catalog trust verification failed: $catalog ($($signature.Status))"
        }
    }
    Write-Output "Installing profile=$Profile pci=1b36:c083 certificate=$($cert.Thumbprint)"
    & "$env:WINDIR\System32\pnputil.exe" /add-driver (Join-Path $folder $selected.Inf) /install
    $installCode = $LASTEXITCODE
    if ($installCode -notin @(0, 3010)) { throw "PnPUtil failed with exit code $installCode" }
} catch {
    # Undo only trust entries this invocation added; keep pre-existing stores.
    foreach ($entry in $addedStores) { Remove-Item $entry -ErrorAction Continue }
    throw
}
if ($installCode -eq 3010) {
    Write-Output 'PRIME_GPU_REBOOT_REQUIRED: the package was staged but activation requires a guest restart. No restart was performed; run Verify-PrimeGpu.ps1 after restarting.'
    exit 3010
}
# PnPUtil can stage a lower-ranked driver without selecting it. Always verify
# the actual service and CM problem code; never print success for staging alone.
& (Join-Path $folder 'Verify-PrimeGpu.ps1') -Profile $Profile -PackageRoot $folder
