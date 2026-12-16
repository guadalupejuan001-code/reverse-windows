param(
    [string]$OutDir = "$PSScriptRoot\out-display-validation"
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

# Run from an x64 Visual Studio developer shell. The normal build bootstraps
# its pinned WDK, validates the UMD callbacks and reference rendering, and
# produces a signed DMA-enabled Display package. Its two additional Display
# builds use the same compile/link function and independently check PE headers
# and DMA-specific imports. This never installs a driver on the runner.
& (Join-Path $PSScriptRoot 'build.ps1') -OutDir $OutDir -TestSignDrivers `
    -DisplayDmaPresent -ValidateDisplayVariants

$out = [IO.Path]::GetFullPath($OutDir)
$reportPath = Join-Path $out 'display-build-validation.json'
$report = Get-Content -LiteralPath $reportPath -Raw | ConvertFrom-Json
if ($report.schema -ne 'reverse-prime-display-build-validation-v1' -or
    !$report.selected_dma_present -or $report.guest_runtime_validated -or
    @($report.variants).Count -ne 2) {
    throw 'Display compile validation report does not describe the requested variants'
}
foreach ($variant in $report.variants) {
    $binary = Join-Path $out $variant.path
    if (!$variant.compiled -or !$variant.linked -or $variant.guest_runtime_validated -or
        (Get-FileHash -LiteralPath $binary -Algorithm SHA256).Hash -ne $variant.sha256) {
        throw "Invalid display binary evidence: $($variant.variant)"
    }
}
if (@($report.variants | Where-Object { $_.variant -eq 'bar' -and $_.prime_display_dma_present -eq 0 -and !$_.dma_imports_present }).Count -ne 1 -or
    @($report.variants | Where-Object { $_.variant -eq 'dma' -and $_.prime_display_dma_present -eq 1 -and $_.dma_imports_present }).Count -ne 1) {
    throw 'Both independent BAR and DMA compile variants are required'
}

$package = Join-Path $out 'display-package'
$manifestPath = Join-Path $package 'PrimeGpu-Package.json'
$manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
if ($manifest.profile -ne 'Display' -or !$manifest.test_signed -or !$manifest.display_dma_present) {
    throw 'The signed Display package does not record the DMA-enabled build'
}
foreach ($entry in $manifest.files) {
    $member = Join-Path $package $entry.name
    if ((Get-FileHash -LiteralPath $member -Algorithm SHA256).Hash -ne $entry.sha256) {
        throw "Signed Display package hash mismatch: $($entry.name)"
    }
}
$driver = Join-Path $package 'ReversePrimeDisplay.sys'
$signature = Get-AuthenticodeSignature -LiteralPath $driver
# build.ps1 already verified trust/catalog membership before removing the
# ephemeral runner trust anchor. Here confirm the shipped signer identity,
# without importing that anchor again or accepting a signature as runtime proof.
if (!$signature.SignerCertificate -or $signature.SignerCertificate.Thumbprint -ne $manifest.certificate_thumbprint) {
    throw 'The signed Display driver certificate differs from its package manifest'
}
[ordered]@{
    schema = 'reverse-prime-display-ci-validation-v1'
    source_commit = $manifest.source_commit
    compile_report_sha256 = (Get-FileHash -LiteralPath $reportPath -Algorithm SHA256).Hash
    package_manifest_sha256 = (Get-FileHash -LiteralPath $manifestPath -Algorithm SHA256).Hash
    driver_sha256 = (Get-FileHash -LiteralPath $driver -Algorithm SHA256).Hash
    display_dma_present = $true
    bar_and_dma_compiled = $true
    test_signed = $true
    installed_on_runner = $false
    guest_runtime_validated = $false
} | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $out 'display-ci-validation.json') -Encoding UTF8
Write-Output 'PRIME_DISPLAY_CI_PASS variants=2 signed_dma_package=1 installed=0 guest_runtime=0'
